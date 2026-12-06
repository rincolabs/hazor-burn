// Hierarchy, organization and vector-path operations.
//
// Split out of ImageController.cpp (already ~7k lines) because it is one
// coherent subsystem with one shared contract: every public entry point here
// is ONE history step, built the same way —
//
//   1. snapshot the tree (shallowClone: copy-on-write, no pixel copies),
//   2. mutate the live tree through raw node pointers, never flat indices,
//      because every insertion and removal reshuffles the flat index space,
//   3. recompute the selection from the surviving node pointers,
//   4. push one LayerTreeStateCommand (plus an OperationsStateCommand when
//      CAM object references moved with the geometry).
//
// Mutating through pointers rather than indices is not a style choice: a loop
// that groups four selected layers by flat index is wrong by its second
// iteration.

#include "ImageController.hpp"

#include "Commands.hpp"
#include "StructuralEdit.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "engine/ShapeRenderer.hpp"
#include "geometry/Contour.hpp"
#include "geometry/Flatten.hpp"
#include "geometry/PathConvert.hpp"
#include "geometry/Units.hpp"
#include "shape/PathDedup.hpp"
#include "shape/PathEditor.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeDataUtils.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "io/VectorImportManager.hpp"
#include "text/TextGeometry.hpp"
#include "transform/NodeReparent.hpp"
#include "transform/ObjectBounds.hpp"

#include <QDebug>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>
#include <set>
#include <unordered_set>

namespace {

// The snapshot/mutate/reselect/push scaffolding, shared with the Array helper
// since that became the second file doing tree surgery (controller/
// StructuralEdit.hpp). Pulled in unqualified because it reads as local
// vocabulary here, the same way hierarchy::detach does below.
using structedit::NodeList;
using structedit::StructuralEdit;
using structedit::cloneRoots;
using structedit::flatIndexOf;
using structedit::selectionRoots;

// Tree surgery and the frame change that must accompany it live in
// transform/NodeReparent.hpp — one gate, so the five paths below cannot drift
// apart again. Pulled into this file's scope unqualified because they read as
// local vocabulary here.
using hierarchy::detach;
using hierarchy::kAppend;
using hierarchy::positionInParent;
using hierarchy::reparent;
using hierarchy::siblingsOf;

bool isVectorNode(const LayerTreeNode* node)
{
    return node && node->type == LayerTreeNode::Type::Layer
        && node->layer && node->layer->shapeData;
}

// The vector objects an operation should act on, BOTTOM-most first.
//
// Bottom-most first is the operand order: Difference subtracts everything
// above from the bottom object, and Division/Cut Path use the top object as
// the knife. Flat index 0 is the TOP of the stack, so "bottom-most first"
// is descending flat index — matching what the layer panel shows, which is
// what makes "which shape gets subtracted" answerable by looking at it.
std::vector<LayerTreeNode*> vectorOperands(const Document* doc)
{
    std::vector<LayerTreeNode*> out;
    for (auto* node : selectionRoots(doc, /*transformableOnly=*/false)) {
        if (isVectorNode(node) && node->canEditContent())
            out.push_back(node);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

// ── Contour granularity (§6.13 of the 2026-11 layer/group/path study) ──────
//
// Above this many contours in a single object, the importer keeps the part as
// ONE compound object instead of separating its contours into a CompoundPath
// group. The cost being capped is a QImage plus a GPU texture PER CONTOUR
// (§1.9) and a layer-panel row per contour, both linear in the count; the
// benefit given up is per-contour selection and per-contour operation
// assignment on a part that has too many contours to address by hand anyway.
//
// A part may therefore exist in two states, and the two MUST cut identically.
// That is not a hope: cam::appendCompoundPath merges a CompoundPath group's
// children back into exactly the geometry::Path the single object produces,
// and resolveJobSnapshot derives the same contour roles from either form. It
// is asserted in tests/unit/test_compound_path.cpp, and it is what makes this
// ceiling safe to move.
//
// The measurement §6.13 left pending has arrived, and it did NOT say what it
// first appeared to. A real file (a 9281-entity DXF) looked like ~8900 vector
// objects, which read as "the density is thousands, not dozens" -- but that
// count was an artefact of the DXF side, not a fact about contours: the
// exporter had written one SPLINE per Bezier span, and stitching those back
// into the contours they describe turns the same file into 836 objects
// (io/import/DxfVectorImportAdapter.cpp). The SVG of that same drawing holds
// 835. So the real density of this workflow is HUNDREDS, and the per-element
// contour count is single digits -- the ceiling is nowhere near being the
// thing deciding.
//
// That still does not move the number, for the same reason as before: the
// per-contour QImage/GPU texture is out of the vector render path already
// (render::VectorRasterPass draws every vector node in one walk, and both
// compositors skip those nodes), so the cost this caps is near zero. What
// remains is the layer-panel ROW per contour, a UI scaling question and the
// only reason the ceiling still stands.
//
// So: keep it, and let the UI's own scaling work decide its fate. The
// instrumentation at the end of importVectorDocument() stays -- it is the
// evidence for this paragraph and for whatever replaces the number.
constexpr int kCompoundSplitLimit = 64;

// Flattening tolerance for role derivation only. Contour roles are a
// containment question, not a cut, so this is deliberately coarser than the
// toolpath's own tolerance: 50 µm of chord error cannot move a hole's
// centroid outside its outline, and a tight tolerance here would cost a
// subdivision pass per import for no change in answer.
constexpr units::Micron kRoleFlattenToleranceUm = 50;

// The contour roles of a canvas-NDC path, derived in the same work-space µm
// the toolpath is built in -- so the role stored on a node is the role CAM
// would have derived for the unsplit object, which is the equivalence
// invariant above.
std::vector<geometry::ContourRole> contourRolesFor(const Document& doc,
                                                   const VectorPath& ndcPath)
{
    const geometry::Path flattened = geometry::flattenCurves(
        geometry::convertVectorPath(ndcPath, QTransform(), doc.size, doc.resolutionDpi),
        kRoleFlattenToleranceUm);
    return geometry::deriveContourRoles(flattened,
                                        ndcPath.fillRule == Qt::OddEvenFill);
}

// One role per ENTRY of `parts`, where the parts together form one part's
// contours.
//
// Derived from the whole part rather than per piece, because "is this a hole"
// is a question about a contour's place IN the part: a hole on its own is just
// a closed loop, and asking it in isolation always answers Outer. The pieces
// are concatenated back into the geometry they came from, the roles are
// derived there, and each piece takes the role of its first subpath.
std::vector<geometry::ContourRole> contourRolesForParts(
    const Document& doc, const std::vector<VectorPath>& parts)
{
    VectorPath whole;
    std::vector<std::size_t> firstSubpath;
    firstSubpath.reserve(parts.size());
    std::size_t subpathCount = 0;
    for (const VectorPath& part : parts) {
        firstSubpath.push_back(subpathCount);
        subpathCount += pathops::subpaths(part).size();
        whole.commands.insert(whole.commands.end(),
                              part.commands.begin(), part.commands.end());
        // The fill rule is the PART's, and every piece carries the same one
        // (breakApart copies it), so the last writer is as good as the first.
        whole.fillRule = part.fillRule;
    }
    whole.nodeTypes.resize(whole.commands.size(), PathNodeType::Corner);

    const std::vector<geometry::ContourRole> roles = contourRolesFor(doc, whole);
    std::vector<geometry::ContourRole> out(parts.size(), geometry::ContourRole::Outer);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (firstSubpath[i] < roles.size())
            out[i] = roles[firstSubpath[i]];
    }
    return out;
}

// A pathops operand: the shape's own geometry plus the full transform that
// places it in canvas NDC, so operands from different groups and different
// nesting depths meet in one space.
pathops::Operand operandFor(const Document& doc, const LayerTreeNode& node)
{
    const ShapeData& data = *node.layer->shapeData;
    pathops::Operand operand;
    operand.path = data.path;
    operand.localToNdc = shapegeom::localToNdc(
        node, data.transform.localToCanvas, objbounds::shapeNdcCentre(data),
        node.layer->spriteFootprintPx(), doc.size);
    return operand;
}

// Forward declaration: defined with the subtree helpers below.
void collectVectorLeaves(LayerTreeNode* node, std::vector<LayerTreeNode*>& out);

// The vector objects Offset Shapes can act on, bottom-most first. Unlike the
// binary booleans' vectorOperands(), a selected CompoundPath group (such as
// the output of Convert to Path on a name or an imported SVG part with holes)
// IS a single operand here — matching selectedVectorPathCount() so the Path
// menu and the Selection toolbar never disagree.
std::vector<LayerTreeNode*> offsetOperandNodes(const Document* doc)
{
    std::vector<LayerTreeNode*> out;
    for (auto* node : selectionRoots(doc, /*transformableOnly=*/false)) {
        if (isVectorNode(node) && node->canEditContent()) {
            out.push_back(node);
            continue;
        }
        if (!node->isCompoundPath() || node->isFullyLocked())
            continue;
        std::vector<LayerTreeNode*> leaves;
        collectVectorLeaves(node, leaves);
        if (!leaves.empty())
            out.push_back(node);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

// operandFor() over a node list, order preserved. A CompoundPath group's
// leaves are merged into ONE canvas-NDC operand so Clipper2 resolves its
// outer and hole contours together under its fill rule rather than turning
// each separated hole into a solid disc.
std::vector<pathops::Operand> operandsFor(const Document& doc,
                                          const std::vector<LayerTreeNode*>& nodes)
{
    std::vector<pathops::Operand> out;
    out.reserve(nodes.size());
    for (LayerTreeNode* node : nodes) {
        if (node->isCompoundPath()) {
            std::vector<LayerTreeNode*> leaves;
            collectVectorLeaves(node, leaves);
            if (leaves.empty()) continue;
            pathops::Operand combined;
            // Leaves are already baked into canvas NDC below, so localToNdc
            // stays identity.
            combined.localToNdc = QTransform();
            bool anyClosed = false;
            for (const LayerTreeNode* leaf : leaves) {
                const pathops::Operand leafOp = operandFor(doc, *leaf);
                const VectorPath piece = pathops::transformed(leafOp.path, leafOp.localToNdc);
                combined.path.commands.insert(combined.path.commands.end(),
                                              piece.commands.begin(),
                                              piece.commands.end());
                combined.path.fillRule = piece.fillRule;
                anyClosed = anyClosed || piece.closed;
            }
            combined.path.closed = anyClosed;
            combined.path.nodeTypes.resize(combined.path.commands.size(), PathNodeType::Corner);
            out.push_back(std::move(combined));
            continue;
        }
        out.push_back(operandFor(doc, *node));
    }
    return out;
}

// Rebuilds a shape layer's raster after its PATH changed, keeping the object
// visually where the user had dragged it.
//
// rebuildShapeRaster() resets node->transform to the new geometry's natural
// base, which is right for a brand-new layer and wrong for an existing one:
// the old transform also encoded however far the user had moved the layer
// since its last bake, and that part has to survive. Restoring it is
//
//     T_new = B_new * (B_old^-1 * T_old)
//
// since what has to stay constant is B^-1 * T — the "visual delta" every
// consumer of a shape layer's placement reads (shape/ShapeNodeGeometry.hpp).
bool rebuildShapeRasterKeepingPlacement(Document& doc, LayerTreeNode& node,
                                        const ShapeData& previousData,
                                        QSize previousRasterPx)
{
    QTransform userDelta;
    if (!previousRasterPx.isEmpty() && !doc.size.isEmpty()) {
        const QTransform bOld = shapegeom::naturalBase(
            objbounds::shapeNdcCentre(previousData), previousRasterPx, doc.size);
        bool invertible = false;
        const QTransform invOld = bOld.inverted(&invertible);
        if (invertible)
            userDelta = invOld * node.transform;
    }
    if (!ShapeLayerUpdater::rebuildShapeRaster(doc, node))
        return false;
    if (!userDelta.isIdentity())
        node.transform = node.transform * userDelta;
    return true;
}

// A fresh shape-layer node holding `path` in CANVAS-NDC coordinates, styled
// after `styleSource`, ready to be inserted under `newParent`.
//
// The path arrives in canvas NDC (that is the space the operations resolve
// in), so it is pre-multiplied by the inverse of the destination parent's
// accumulated transform: the parent will re-apply that transform, and without
// the cancellation the result would land displaced by it. Exact — an affine
// map of Bézier control points, no re-flattening.
std::unique_ptr<LayerTreeNode> makeVectorNode(Document& doc,
                                              const VectorPath& ndcPath,
                                              const ShapeData& styleSource,
                                              const LayerTreeNode* newParent,
                                              const QString& name)
{
    ShapeData data;
    data.style = styleSource.style;
    data.metadata.presetId = QStringLiteral("path");
    data.transform.localToCanvas = QTransform();
    data.path = ndcPath;

    if (newParent) {
        bool invertible = false;
        const QTransform inv = newParent->accumulatedTransform().inverted(&invertible);
        if (invertible && !inv.isIdentity())
            data.path = pathops::transformed(data.path, inv);
    }
    data.path.localBounds = pathops::toPainterPath(data.path).boundingRect();

    data = shapeutil::normalized(std::move(data));
    if (!shapeutil::hasGeometry(data))
        return {};

    auto layer = std::make_shared<Layer>();
    layer->name = name.isEmpty() ? shapeutil::nextLayerName(&doc, data) : name;
    layer->shapeData = std::make_shared<ShapeData>(data);

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = layer->name;
    node->layer = layer;
    node->layer->owner = node.get();
    node->parent = const_cast<LayerTreeNode*>(newParent);
    // A failed raster is NOT a reason to drop the object. The geometry above is
    // what gets cut and what the panel lists; the raster is a preview, and this
    // return used to delete the whole node when ShapeRenderer refused a sprite
    // past its caps — a silent "my path vanished on import" with the path
    // intact. ShapeRenderer downscales instead now, so what is left here is
    // geometry with nothing to draw, and that node still belongs to the user.
    // Without a raster node->transform stays identity, which is exactly the
    // placement shapegeom::visualDelta's no-raster fallback assumes.
    ShapeLayerUpdater::rebuildShapeRaster(doc, *node);
    node->layer->resetTransform = node->transform;
    node->layer->hasResetTransform = true;
    node->parent = nullptr;   // the caller's insertion sets the real parent
    return node;
}

// Every vector leaf in a subtree, depth-first in child order -- the order a
// CompoundPath group's contours were separated in, which is the order the
// merged geometry reproduces.
void collectVectorLeaves(LayerTreeNode* node, std::vector<LayerTreeNode*>& out)
{
    if (!node) return;
    if (isVectorNode(node)) {
        out.push_back(node);
        return;
    }
    for (const auto& child : node->children)
        collectVectorLeaves(child.get(), out);
}

// The style a replacement should inherit. Normally the consumed node's own,
// but a consumed CompoundPath group has none -- its contours do -- so the
// subtree is walked for the first one.
const ShapeData* firstVectorStyle(const LayerTreeNode* node)
{
    if (!node) return nullptr;
    if (node->layer && node->layer->shapeData) return node->layer->shapeData.get();
    for (const auto& child : node->children) {
        if (const ShapeData* found = firstVectorStyle(child.get()))
            return found;
    }
    return nullptr;
}

// Every allocated id in a subtree. CAM membership is held by id
// (AGENTS.md §5 invariant 11), so a structural edit that removes a container
// has to account for its descendants' ids too -- the lesson of P-02/P-03.
void collectSubtreeIds(const LayerTreeNode* node, QSet<ObjectId>& out)
{
    if (!node) return;
    if (node->id != kInvalidObjectId) out.insert(node->id);
    for (const auto& child : node->children)
        collectSubtreeIds(child.get(), out);
}

// ── Duplicate detection: what gets compared ─────────────────────────────────
//
// One object the dedup compares, with its geometry already resolved into the
// one space every path operation meets in (canvas NDC).
//
// A candidate is a PART, not a contour. A CompoundPath group is therefore ONE
// candidate whose geometry is its children concatenated, because that is the
// unit the importer creates from one <path> — so a file that holds the same
// <path> twice arrives as two of these, and comparing their contours
// individually would instead answer "is this hole a copy of that hole", which
// is a different question and a useless one: it would delete one part's hole
// and leave the part broken.
struct DedupCandidate {
    LayerTreeNode* node = nullptr;
    VectorPath ndcPath;
};

// True when `node` is visible AND every ancestor is -- "is this one of the
// copies the user can actually see". ImageController.cpp has its own static
// copy of this for the merge paths; this file cannot reach it, and the
// predicate is three lines.
bool dedupNodeVisible(const LayerTreeNode* node)
{
    for (const LayerTreeNode* n = node; n; n = n->parent) {
        if (!n->visible) return false;
    }
    return true;
}

// `withGeometry` false collects the same candidates with `ndcPath` left empty.
// One walk for both so the cheap count the UI gates its menu entry on cannot
// drift from the set the operation would actually compare -- a greyed entry
// that would have found something, or an offered one that cannot, are both
// bugs that two parallel walks invite.
void collectDedupCandidates(const Document& doc, LayerTreeNode* node,
                            bool withGeometry,
                            std::vector<DedupCandidate>& out)
{
    if (!node) return;

    if (node->isCompoundPath()) {
        // A locked part is not deleted and does not absorb another part's
        // operations either, so it stays out of the comparison entirely --
        // the same gate vectorOperands() applies to shapes.
        if (node->isFullyLocked()) return;
        std::vector<LayerTreeNode*> leaves;
        collectVectorLeaves(node, leaves);
        if (leaves.empty()) return;
        DedupCandidate candidate;
        candidate.node = node;
        if (withGeometry) {
            for (LayerTreeNode* leaf : leaves) {
                const VectorPath piece = pathops::transformed(
                    leaf->layer->shapeData->path, operandFor(doc, *leaf).localToNdc);
                candidate.ndcPath.commands.insert(candidate.ndcPath.commands.end(),
                                                  piece.commands.begin(),
                                                  piece.commands.end());
                // Every contour of one part carries the same rule, so the last
                // writer is as good as the first (contourRolesForParts above
                // merges a part the same way for the same reason).
                candidate.ndcPath.fillRule = piece.fillRule;
            }
        }
        out.push_back(std::move(candidate));
        return;
    }

    if (isVectorNode(node)) {
        if (!node->canEditContent()) return;
        DedupCandidate candidate;
        candidate.node = node;
        if (withGeometry) {
            candidate.ndcPath = pathops::transformed(
                node->layer->shapeData->path, operandFor(doc, *node).localToNdc);
        }
        out.push_back(std::move(candidate));
        return;
    }

    for (const auto& child : node->children)
        collectDedupCandidates(doc, child.get(), withGeometry, out);
}

// The candidate set a dedup gesture acts on, in KEEPER PREFERENCE order --
// pathdedup keeps the lowest key in each group, so the order built here IS
// the policy for which copy survives.
//
// Visible copies first, then hidden ones, each half topmost-first (the order
// both walks below produce). Keeping a hidden copy and deleting the one on
// screen is indistinguishable from the tool having deleted the wrong object.
//
// Scope: the selection, falling back to the whole document only when the
// selection yields NOTHING. Falling back on an empty result rather than on a
// thin one is deliberate -- "nothing selected" means the whole job, but a
// selection of one object means the user pointed at one thing, and widening
// that to the document would delete geometry they never looked at.
std::vector<DedupCandidate> dedupCandidates(const Document* doc, bool withGeometry)
{
    std::vector<DedupCandidate> out;
    if (!doc) return out;

    for (auto* node : selectionRoots(doc, /*transformableOnly=*/false))
        collectDedupCandidates(*doc, node, withGeometry, out);
    if (out.empty()) {
        for (const auto& root : doc->roots)
            collectDedupCandidates(*doc, root.get(), withGeometry, out);
    }

    std::stable_partition(out.begin(), out.end(), [](const DedupCandidate& c) {
        return dedupNodeVisible(c.node);
    });
    return out;
}

// Collects the candidates and the duplicate groups among them. Shared by the
// query the UI asks before it prompts and the removal it runs afterwards, so
// the count the user agreed to is the count that gets deleted.
bool findDedupGroups(const Document* doc, std::vector<DedupCandidate>& candidates,
                     pathdedup::Report& report)
{
    candidates.clear();
    report = pathdedup::Report();
    if (!doc) return false;

    candidates = dedupCandidates(doc, /*withGeometry=*/true);
    if (candidates.size() < 2) return false;

    // Millimetres, because that is where the tolerance means something: a
    // match budget in canvas NDC would be a different physical distance on
    // every document size, and on a non-square one a different distance per
    // axis.
    const pathops::ClipSpace space(doc->size, doc->resolutionDpi);
    if (!space.isValid()) return false;

    std::vector<pathdedup::Candidate> geometry;
    geometry.reserve(candidates.size());
    for (int i = 0; i < static_cast<int>(candidates.size()); ++i) {
        pathdedup::Candidate entry;
        entry.key = i;
        entry.path = candidates[i].ndcPath;
        entry.localToMm = space.ndcToMm();
        geometry.push_back(std::move(entry));
    }

    report = pathdedup::findDuplicates(geometry);
    return !report.isEmpty();
}

// Drops repeated object references inside one operation.
//
// The re-target that follows a dedup points a deleted copy's references at the
// keeper, and the keeper is frequently already in that same operation -- two
// copies of one shape usually got assigned together. Left alone, the keeper
// would be listed twice and its contour cut twice, which is precisely the
// defect "delete duplicates" exists to remove.
void dedupeOperationObjects(std::vector<Operation>& operations, bool* outChanged)
{
    bool changed = false;
    for (Operation& op : operations) {
        std::unordered_set<ObjectId> seen;
        std::vector<ObjectRef> unique;
        unique.reserve(op.objects.size());
        for (const ObjectRef& ref : op.objects) {
            if (!seen.insert(ref.id).second) {
                changed = true;
                continue;
            }
            unique.push_back(ref);
        }
        op.objects = std::move(unique);
    }
    if (outChanged && changed) *outChanged = true;
}

// Mints an id for every node in a freshly built subtree that does not have
// one yet. Assign-once: an id already present is preserved, which is what
// keeps undo and paste working (Document::insertNodeAt's contract).
void mintSubtreeIds(Document& doc, LayerTreeNode& node)
{
    if (node.id == kInvalidObjectId)
        node.id = doc.allocateObjectId();
    for (const auto& child : node.children) {
        if (child) mintSubtreeIds(doc, *child);
    }
}

// A CompoundPath group holding `parts` as its contour children -- the
// representation of "one part, several contours" (§6.13 Alternative C).
//
// `parts` are canvas-NDC paths, in the order they appeared in the part. The
// children are APPENDED rather than inserted at the front, unlike the rest of
// the importer: there is no meaningful z-order among the contours of one part
// (they are one part), and preserving their order is what makes the merged
// geometry cam::appendCompoundPath rebuilds identical, subpath for subpath, to
// the unsplit object's -- which is the equivalence invariant.
//
// Children keep the part's own paint: the fill is painted once at the GROUP
// level (shape/CompoundFill.hpp), so a contour cannot cover its own holes.
std::unique_ptr<LayerTreeNode> makeCompoundPathGroup(
    Document& doc, const std::vector<VectorPath>& parts,
    const ShapeData& styleSource, const LayerTreeNode* newParent,
    const QString& name)
{
    if (parts.size() < 2) return {};

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->groupRole = LayerTreeNode::GroupRole::CompoundPath;
    group->name = name.isEmpty() ? styleSource.autoName() : name;
    group->nameIsAuto = name.isEmpty();
    // Parented for the duration of the build only: makeVectorNode() needs the
    // destination's accumulated transform to cancel it out of the child's
    // geometry, and the group contributes identity until it is placed.
    group->parent = const_cast<LayerTreeNode*>(newParent);

    const ShapeData& childStyle = styleSource;

    const std::vector<geometry::ContourRole> roles = contourRolesForParts(doc, parts);

    // Numbered per KIND, so the first hole is "Hole 1" however many outer
    // contours came before it -- the panel is read to find a hole, not to
    // count children.
    int outerCount = 0;
    int holeCount = 0;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto child = makeVectorNode(doc, parts[i], childStyle, group.get(), QString());
        if (!child) continue;
        child->contourRole = i < roles.size() ? roles[i]
                                              : geometry::ContourRole::Outer;
        child->name = child->contourRole == geometry::ContourRole::Hole
            ? ImageController::tr("Hole %1").arg(++holeCount)
            : ImageController::tr("Contour %1").arg(++outerCount);
        child->layer->name = child->name;
        child->nameIsAuto = true;
        child->parent = group.get();
        group->children.push_back(std::move(child));
    }

    group->parent = nullptr;   // the caller's insertion sets the real parent
    if (group->children.size() < 2) return {};
    return group;
}

bool isTextNode(const LayerTreeNode* node)
{
    return node && node->type == LayerTreeNode::Type::Layer
        && node->layer && node->layer->textData && !node->layer->shapeData;
}

// The text objects Convert to Path can act on, bottom-most first -- the same
// order and the same lock gates vectorOperands() applies to shapes.
std::vector<LayerTreeNode*> textOperands(const Document* doc)
{
    std::vector<LayerTreeNode*> out;
    for (auto* node : selectionRoots(doc, /*transformableOnly=*/false)) {
        if (isTextNode(node) && node->canEditContent())
            out.push_back(node);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

// "Layer 1", "Layer 2", … — one past the highest number already in use, and
// counting only the containers that still carry the generated name. A layer
// the user renamed is theirs and does not participate in the numbering, so
// renaming "Layer 1" to "Peças 3 mm" does not push the next one to "Layer 3".
QString uniqueLayerContainerName(const Document& doc)
{
    static const QRegularExpression numbered(QStringLiteral("^Layer\\s+(\\d+)$"));
    int highest = 0;
    for (const auto* node : doc.flatten()) {
        if (!node || !node->isSelectionTransparent()) continue;
        const auto match = numbered.match(node->name);
        if (match.hasMatch())
            highest = std::max(highest, match.captured(1).toInt());
    }
    return ImageController::tr("Layer %1").arg(highest + 1);
}

} // namespace

// ── Hierarchical selection context ──────────────────────────────────────────

void ImageController::enterGroup(int groupFlatIndex)
{
    if (!m_doc) return;
    auto* node = m_doc->nodeAt(groupFlatIndex);
    if (!node || !node->isSelectionContainer()) return;
    if (node->isFullyLocked()) {
        emit operationBlocked(tr("This group is locked."));
        return;
    }
    m_doc->setEditingGroup(node);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::exitGroup()
{
    if (!m_doc) return;
    // Leaving a group re-selects the group itself, which is the level the user
    // just stepped back out to — the same thing Esc does in Illustrator, and
    // the reason Esc does not simply clear: the selection follows the context.
    auto* leaving = m_doc->editingGroup();
    if (!m_doc->exitEditingGroup()) {
        m_doc->deselectAll();
        emit activeLayerChanged(-1);
        emit selectionChanged();
        emit imageChanged();
        return;
    }
    // ...unless what was left is a Layer container, which is never a
    // selection target. Step out to the nearest enclosing thing that is one.
    while (leaving && leaving->isSelectionTransparent())
        leaving = leaving->parent;
    const int idx = flatIndexOf(m_doc, leaving);
    if (idx >= 0) {
        m_doc->selectNode(idx, false);
        emit layerChanged(idx);
        emit activeLayerChanged(idx);
    } else {
        m_doc->deselectAll();
        emit activeLayerChanged(-1);
    }
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::syncEditingGroupToSelection()
{
    if (!m_doc) return;
    const ObjectId before = m_doc->editingGroupId;
    m_doc->syncEditingGroupTo(m_doc->activeNode());
    if (m_doc->editingGroupId != before)
        emit selectionChanged();
}

int ImageController::editingGroupFlatIndex() const
{
    if (!m_doc) return -1;
    return flatIndexOf(m_doc, m_doc->editingGroup());
}

// ── Organization ────────────────────────────────────────────────────────────

namespace {

// Re-points the operations that referenced the consumed objects at the
// results, so CAM membership follows the geometry instead of silently dropping
// out of the job. Used by the path operations (one id consumed, one produced)
// and by Ungroup (one id consumed, N produced). Returns whether anything
// changed — Operation has no equality operator, and comparing the vectors is
// not how to find out.
bool retargetOperations(std::vector<Operation>& operations,
                        const QSet<ObjectId>& consumed,
                        const std::vector<ObjectId>& produced,
                        bool* outChanged)
{
    bool changed = false;
    for (Operation& op : operations) {
        std::vector<ObjectRef> rebuilt;
        rebuilt.reserve(op.objects.size());
        bool substituted = false;
        for (const ObjectRef& ref : op.objects) {
            if (!consumed.contains(ref.id)) {
                rebuilt.push_back(ref);
                continue;
            }
            changed = true;
            // The first consumed reference becomes the results, at that same
            // position so execution order survives; later ones just drop.
            if (substituted) continue;
            substituted = true;
            for (ObjectId id : produced)
                rebuilt.push_back(ObjectRef{id});
        }
        if (changed)
            op.objects = std::move(rebuilt);
    }
    if (outChanged) *outChanged = changed;
    return changed;
}

} // namespace

// A fresh Layer container, at the top of the document root.
//
// Empty, and not built from the selection: a Layer is where work is PUT, so
// Inkscape's Layer > Add Layer creates an empty one and makes it current.
// Building it from the selection is what Group already does, and the two are
// different gestures.
void ImageController::newLayerContainer()
{
    if (!m_doc) return;

    StructuralEdit edit(m_doc);

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Group;
    node->groupRole = LayerTreeNode::GroupRole::Layer;
    node->name = uniqueLayerContainerName(*m_doc);
    node->nameIsAuto = true;
    node->id = m_doc->allocateObjectId();
    LayerTreeNode* raw = node.get();
    m_doc->roots.insert(m_doc->roots.begin(), std::move(node));

    // The new Layer becomes the editing context, so the next canvas click is
    // answered inside it rather than at the root — Inkscape's "current layer".
    m_doc->setEditingGroup(raw);
    m_history.push(edit.finish({raw}, raw, tr("New Layer")));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::groupSelectedNodes()
{
    if (!m_doc) return;

    // Groups are legitimate members — nesting is the point — so unlike the
    // older newGroup() path this does not filter to Type::Layer. What it does
    // filter out is a node whose ancestor is also selected (it travels with
    // that ancestor) and an Adjustment node (not a spatial object).
    std::vector<LayerTreeNode*> members;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (node->type == LayerTreeNode::Type::Adjustment) continue;
        if (node->isFullyLocked()) continue;
        members.push_back(node);
    }
    if (members.empty()) return;

    StructuralEdit edit(m_doc);

    // The new group takes the slot of the topmost member, inside that member's
    // parent — so grouping never changes where the collection sits in the
    // stack, and grouping across parents resolves to the topmost one.
    LayerTreeNode* anchor = members.front();
    LayerTreeNode* newParent = anchor->parent;
    const int insertPos = std::max(0, positionInParent(*m_doc, anchor));

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->name = tr("Group");
    group->nameIsAuto = true;
    LayerTreeNode* groupPtr = group.get();

    NodeList& anchorSibs = siblingsOf(*m_doc, newParent);
    group->parent = newParent;
    anchorSibs.insert(anchorSibs.begin() + std::min<int>(insertPos, anchorSibs.size()),
                      std::move(group));

    // Members move in top-to-bottom so their relative stacking survives:
    // appending in selection order reproduces it inside the new group.
    for (auto* member : members)
        reparent(*m_doc, member, groupPtr, kAppend);
    if (groupPtr->children.empty()) {
        // Nothing actually moved — unwind rather than leaving an empty group.
        detach(*m_doc, groupPtr);
        return;
    }

    if (groupPtr->id == kInvalidObjectId)
        groupPtr->id = m_doc->allocateObjectId();

    // A freshly created group becomes the selection, and the editing context
    // stays OUTSIDE it: the user just built a unit, so the next click should
    // move that unit, not reach back into it.
    m_doc->setEditingGroup(groupPtr->parent);
    auto cmd = edit.finish({groupPtr}, groupPtr, tr("Group"));
    m_history.push(std::move(cmd));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

// The inverse of groupSelectedNodes, and it has to undo both halves of what
// grouping did: the frame change AND the CAM membership.
//
// Lived in ImageController.cpp until it was found to do neither — a scaled
// group's contents jumped back to their pre-scale positions, and a group
// assigned to a cut operation vanished from the job on dissolve. Both helpers
// it needed were already here; it is now one of the structural edits that
// follow this file's contract, built from the same scaffolding as the other
// four reparenting paths.
void ImageController::ungroupSelectedNodes()
{
    if (!m_doc) return;

    // Resolve the group nodes to dissolve. Work on raw pointers so the flat
    // indices shifting under the mutation never invalidate the work list.
    // Selection is processed ancestor-first (ascending flat index), so a
    // dissolved descendant group is always promoted (survives) before it is
    // itself revisited — and by then its parent pointer already names its new
    // home, which is what lets each step compute its own frame change from
    // live state.
    std::vector<LayerTreeNode*> groups;
    {
        auto flat = m_doc->flatten();
        auto collect = [&](int idx) {
            if (idx < 0 || idx >= static_cast<int>(flat.size())) return;
            auto* n = flat[idx];
            if (n && n->type == LayerTreeNode::Type::Group)
                groups.push_back(n);
        };
        if (!m_doc->selectedFlatIndices.empty()) {
            for (int idx : m_doc->selectedFlatIndices)
                collect(idx);
        }
        if (groups.empty())
            collect(m_doc->activeFlatIndex);
    }
    if (groups.empty()) return;

    const std::vector<Operation> operationsBefore = m_doc->operations;
    StructuralEdit edit(m_doc);

    std::vector<LayerTreeNode*> promoted;   // children moved out — reselected after
    QSet<ObjectId> dissolvedIds;            // the group ids operations must stop naming
    std::vector<ObjectId> promotedIds;      // ...and the ids they inherit instead

    for (auto* group : groups) {
        const int pos = positionInParent(*m_doc, group);
        if (pos < 0) continue;

        LayerTreeNode* newParent = group->parent;   // null for a root group

        // Each child crosses a frame boundary here: it was placed relative to
        // the group, and from now on it is placed relative to the group's
        // parent. reparent() absorbs the difference, which is the whole reason
        // dissolving a moved/scaled/rotated group must not move its contents.
        //
        // The children are promoted INTO the group's own slot, in order, so
        // the collection keeps its place in the stack. Each insertion pushes
        // the still-present group down by one, which is why it is erased only
        // after the last child has landed.
        std::vector<LayerTreeNode*> members;
        members.reserve(group->children.size());
        for (const auto& child : group->children) {
            if (child) members.push_back(child.get());
        }
        for (int i = 0; i < static_cast<int>(members.size()); ++i) {
            LayerTreeNode* child = members[i];
            if (!reparent(*m_doc, child, newParent, pos + i)) continue;
            promoted.push_back(child);
            if (child->id != kInvalidObjectId)
                promotedIds.push_back(child->id);
        }

        if (group->id != kInvalidObjectId)
            dissolvedIds.insert(group->id);

        detach(*m_doc, group);
    }
    if (promoted.empty() && dissolvedIds.isEmpty()) return;

    auto composite = std::make_unique<CompositeCommand>(tr("Ungroup"));
    composite->add(edit.finish(promoted, promoted.empty() ? nullptr : promoted.front(),
                               tr("Ungroup")));

    // CAM membership follows the geometry, exactly as it does for a boolean:
    // an operation that was cutting the group now cuts what the group held.
    // Stripping the id instead would drop the drawing out of the job while
    // leaving the operation listed, which reads as nothing having happened.
    bool operationsChanged = false;
    retargetOperations(m_doc->operations, dissolvedIds, promotedIds, &operationsChanged);
    if (operationsChanged) {
        m_doc->bumpCamViewGeneration();
        composite->add(std::make_unique<OperationsStateCommand>(
            m_doc, operationsBefore, m_doc->operations, tr("Ungroup")));
    }
    m_history.push(std::move(composite));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::moveSelectedNodesToParent(int targetFlatIndex)
{
    if (!m_doc) return;

    LayerTreeNode* target = targetFlatIndex >= 0 ? m_doc->nodeAt(targetFlatIndex)
                                                 : nullptr;
    if (targetFlatIndex >= 0 && (!target || !target->isSelectionContainer())) {
        emit operationBlocked(tr("The destination is not a group."));
        return;
    }
    if (target && target->isFullyLocked()) {
        emit operationBlocked(tr("The destination group is locked."));
        return;
    }

    std::vector<LayerTreeNode*> movers;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (node->type == LayerTreeNode::Type::Adjustment) continue;
        if (node == target) continue;
        // A container cannot be moved inside itself — that would detach the
        // whole subtree from the document and leak it.
        if (target && (target == node || target->isDescendantOf(node))) {
            emit operationBlocked(tr("A group cannot be moved into itself."));
            return;
        }
        if (node->parent == target) continue;   // already there
        movers.push_back(node);
    }
    if (movers.empty()) return;

    StructuralEdit edit(m_doc);
    for (auto* mover : movers)
        reparent(*m_doc, mover, target, 0);

    m_doc->setEditingGroup(target);
    m_history.push(edit.finish(movers, movers.front(), tr("Move to Group")));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::moveSelectedNodesOutOfGroup()
{
    if (!m_doc) return;

    std::vector<LayerTreeNode*> movers;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (node->parent)
            movers.push_back(node);
    }
    if (movers.empty()) return;

    StructuralEdit edit(m_doc);
    for (auto* mover : movers) {
        LayerTreeNode* oldParent = mover->parent;
        if (!oldParent) continue;
        // Land just above the group it came out of, so the object stays where
        // it was in reading order instead of jumping to the top of the stack.
        const int at = std::max(0, positionInParent(*m_doc, oldParent));
        reparent(*m_doc, mover, oldParent->parent, at);
    }

    m_doc->syncEditingGroupTo(movers.front());
    m_history.push(edit.finish(movers, movers.front(), tr("Move Out of Group")));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::reorderSelectedNodes(OrderCommand command)
{
    if (!m_doc) return;

    std::vector<LayerTreeNode*> movers = selectionRoots(m_doc, /*transformableOnly=*/false);
    if (movers.empty()) return;

    StructuralEdit edit(m_doc);
    bool changed = false;

    // Each node reorders within its OWN parent. Reordering is a sibling
    // relationship, so a selection spanning two groups moves each part to the
    // front/back of its own group rather than silently reparenting anything.
    //
    // Position 0 of a sibling list is the FRONT (drawn last, on top) — the
    // same orientation the flat index space uses, where 0 is the topmost row.
    const bool towardFront = command == OrderCommand::BringToFront
                          || command == OrderCommand::BringForward;
    // Front-ward moves are applied bottom-most first so two selected siblings
    // keep their relative order; back-ward moves, top-most first.
    if (towardFront)
        std::reverse(movers.begin(), movers.end());

    for (auto* mover : movers) {
        const int pos = positionInParent(*m_doc, mover);
        if (pos < 0) continue;
        NodeList& sibs = siblingsOf(*m_doc, mover->parent);
        const int last = static_cast<int>(sibs.size()) - 1;
        int target = pos;
        switch (command) {
        case OrderCommand::BringToFront: target = 0; break;
        case OrderCommand::BringForward: target = std::max(0, pos - 1); break;
        case OrderCommand::SendBackward: target = std::min(last, pos + 1); break;
        case OrderCommand::SendToBack:   target = last; break;
        }
        if (target == pos) continue;
        // Same parent, so reparent()'s frame change is the identity — it is
        // used anyway because there is one gate for a node changing place in
        // the tree, and "reorder" is a move whose destination happens to be
        // where it already is.
        if (reparent(*m_doc, mover, mover->parent, target))
            changed = true;
    }
    if (!changed) return;

    QString label;
    switch (command) {
    case OrderCommand::BringToFront: label = tr("Bring to Front"); break;
    case OrderCommand::BringForward: label = tr("Bring Forward"); break;
    case OrderCommand::SendBackward: label = tr("Send Backward"); break;
    case OrderCommand::SendToBack:   label = tr("Send to Back"); break;
    }
    m_history.push(edit.finish(movers, m_doc->activeNode(), label));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

// ── Distribute ──────────────────────────────────────────────────────────────

void ImageController::distributeSelectedNodes(DistributeMode mode)
{
    if (!m_doc || m_doc->size.isEmpty()) return;

    struct Target {
        LayerTreeNode* node = nullptr;
        QRectF bounds;      // canvas NDC, geometric
    };
    std::vector<Target> targets;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/true)) {
        const QRectF bounds = objbounds::ndcBounds(*m_doc, node, objbounds::kUiBBox);
        if (bounds.isEmpty()) continue;
        targets.push_back({node, bounds});
    }
    // Distribution needs a first and a last object to hold the extent plus at
    // least one to move between them.
    if (targets.size() < 3) return;

    const bool horizontal = mode == DistributeMode::HorizontalCentres
                         || mode == DistributeMode::HorizontalGaps;
    const bool byGaps = mode == DistributeMode::HorizontalGaps
                     || mode == DistributeMode::VerticalGaps;

    auto lowEdge  = [&](const Target& t) { return horizontal ? t.bounds.left() : t.bounds.top(); };
    auto highEdge = [&](const Target& t) { return horizontal ? t.bounds.right() : t.bounds.bottom(); };
    auto extent   = [&](const Target& t) { return horizontal ? t.bounds.width() : t.bounds.height(); };
    auto centre   = [&](const Target& t) {
        return horizontal ? t.bounds.center().x() : t.bounds.center().y();
    };

    std::sort(targets.begin(), targets.end(),
              [&](const Target& a, const Target& b) { return centre(a) < centre(b); });

    const int n = static_cast<int>(targets.size());
    std::vector<double> deltas(n, 0.0);

    if (byGaps) {
        // Equalise the EMPTY SPACE between edges. The two outermost objects
        // stay put and define the span; what gets shared out is the span minus
        // the total width of everything in it, which is why this is the mode
        // that looks right when the objects differ in size.
        double span = highEdge(targets.back()) - lowEdge(targets.front());
        double occupied = 0.0;
        for (const Target& t : targets)
            occupied += extent(t);
        const double gap = (span - occupied) / static_cast<double>(n - 1);
        double cursor = lowEdge(targets.front());
        for (int i = 0; i < n; ++i) {
            deltas[i] = cursor - lowEdge(targets[i]);
            cursor += extent(targets[i]) + gap;
        }
    } else {
        // Equalise the distance between CENTRES, outermost two fixed.
        const double first = centre(targets.front());
        const double last = centre(targets.back());
        const double step = (last - first) / static_cast<double>(n - 1);
        for (int i = 0; i < n; ++i)
            deltas[i] = (first + step * i) - centre(targets[i]);
    }

    std::vector<int> indices;
    std::vector<QTransform> before;
    std::vector<QTransform> after;
    for (int i = 0; i < n; ++i) {
        if (std::abs(deltas[i]) < 1e-12) continue;
        const int idx = flatIndexOf(m_doc, targets[i].node);
        if (idx < 0) continue;
        // The delta is a canvas-NDC translation, so it has to be expressed in
        // the node's PARENT frame before it can be folded into the node's own
        // transform — otherwise a distributed object inside a scaled group
        // moves by the wrong amount.
        QPointF shift = horizontal ? QPointF(deltas[i], 0.0) : QPointF(0.0, deltas[i]);
        bool invertible = false;
        const QTransform invParent =
            targets[i].node->parentAccumulatedTransform().inverted(&invertible);
        if (invertible) {
            const QPointF origin = invParent.map(QPointF(0.0, 0.0));
            shift = invParent.map(shift) - origin;
        }
        QTransform t = targets[i].node->transform;
        t *= QTransform::fromTranslate(shift.x(), shift.y());
        indices.push_back(idx);
        before.push_back(targets[i].node->transform);
        after.push_back(t);
    }
    if (indices.empty()) return;

    QString label;
    switch (mode) {
    case DistributeMode::HorizontalCentres: label = tr("Distribute Horizontal Centers"); break;
    case DistributeMode::VerticalCentres:   label = tr("Distribute Vertical Centers"); break;
    case DistributeMode::HorizontalGaps:    label = tr("Distribute Horizontal Spacing"); break;
    case DistributeMode::VerticalGaps:      label = tr("Distribute Vertical Spacing"); break;
    }
    // (newTransforms, oldTransforms) — see the declaration; new comes first.
    setNodeTransforms(indices, after, before, label);
}

// ── Vector path operations ──────────────────────────────────────────

// One place where every path operation lands its outcome, so Combine, the four
// booleans, Division and Cut Path cannot drift apart on undo granularity,
// z-order, CAM re-targeting or selection.
//
// `results` are canvas-NDC paths. `consumed` nodes are removed; the results are
// inserted at the bottom-most consumed node's slot, inside its parent, so the
// outcome occupies the stack position the operation's subject had.
bool ImageController::replaceVectorNodes(const std::vector<LayerTreeNode*>& consumed,
                                         const std::vector<VectorPath>& results,
                                         const QString& label,
                                         ResultGrouping grouping,
                                         const ShapeData* styleOverride)
{
    if (!m_doc || consumed.empty() || results.empty()) return false;

    // `consumed` is bottom-most first, so its FRONT is the subject.
    LayerTreeNode* subject = consumed.front();
    // A consumed node may be a CompoundPath GROUP rather than a leaf (that is
    // how Combine undoes a contour separation), and a group carries no
    // shapeData of its own -- so the style comes from the first vector leaf in
    // its subtree. A text object has no leaf to ask either, and supplies the
    // style directly.
    const ShapeData* style = styleOverride ? styleOverride : firstVectorStyle(subject);
    if (!style) return false;
    const ShapeData styleSource = *style;
    LayerTreeNode* newParent = subject->parent;

    // Every id in every consumed SUBTREE, not just the consumed roots: an
    // operation may have been assigned a single contour of a part that is now
    // being combined away, and leaving that id behind is P-02/P-03/P-18's
    // failure -- a dangling reference that validates clean and burns nothing.
    QSet<ObjectId> consumedIds;
    for (auto* node : consumed)
        collectSubtreeIds(node, consumedIds);
    const std::vector<Operation> operationsBefore = m_doc->operations;

    StructuralEdit edit(m_doc);

    // Build the replacements before anything is removed: makeVectorNode()
    // needs the destination parent's accumulated transform, and a failure here
    // must leave the document untouched.
    std::vector<std::unique_ptr<LayerTreeNode>> created;
    if (grouping == ResultGrouping::CompoundPath) {
        auto group = makeCompoundPathGroup(*m_doc, results, styleSource, newParent,
                                           subject->name);
        if (!group) return false;
        created.push_back(std::move(group));
    } else {
        for (const VectorPath& path : results) {
            auto node = makeVectorNode(*m_doc, path, styleSource, newParent, QString());
            if (node)
                created.push_back(std::move(node));
        }
    }
    if (created.empty())
        return false;

    const int insertPos = std::max(0, positionInParent(*m_doc, subject));

    for (auto* node : consumed) {
        auto owned = detach(*m_doc, node);
        if (owned)
            m_doc->retiredNodes.push_back(std::move(owned));
    }

    std::vector<LayerTreeNode*> inserted;
    std::vector<ObjectId> producedIds;
    NodeList& dest = siblingsOf(*m_doc, newParent);
    const int at = std::min<int>(insertPos, dest.size());
    for (int i = 0; i < static_cast<int>(created.size()); ++i) {
        LayerTreeNode* raw = created[i].get();
        created[i]->parent = newParent;
        mintSubtreeIds(*m_doc, *raw);
        dest.insert(dest.begin() + at + i, std::move(created[i]));
        inserted.push_back(raw);
        // The CompoundPath GROUP is what an operation follows, not its
        // contours: it resolves to the merged geometry the consumed object
        // produced, so the toolpath is unchanged. A user who wants the holes
        // on their own operation then assigns the children, which is the
        // point of the separation.
        producedIds.push_back(raw->id);
    }

    auto composite = std::make_unique<CompositeCommand>(label);
    composite->add(edit.finish(inserted, inserted.front(), label));

    // CAM membership follows the geometry: an operation that was cutting the
    // operands now cuts the result. Without this, a boolean would quietly
    // remove the shape from the job.
    bool operationsChanged = false;
    retargetOperations(m_doc->operations, consumedIds, producedIds, &operationsChanged);
    if (operationsChanged) {
        m_doc->bumpCamViewGeneration();
        composite->add(std::make_unique<OperationsStateCommand>(
            m_doc, operationsBefore, m_doc->operations, label));
    }
    m_history.push(std::move(composite));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    return true;
}

bool ImageController::insertVectorNodes(LayerTreeNode* anchor,
                                       const std::vector<VectorPath>& results,
                                       const std::vector<QString>& names,
                                       const QString& label)
{
    if (!m_doc || !anchor || results.empty()) return false;

    const ShapeData* style = firstVectorStyle(anchor);
    if (!style) return false;
    const ShapeData styleSource = *style;
    // Never insert an independent path inside a CompoundPath group: CAM merges
    // a CompoundPath's children into one geometry::Path, so dropping a new
    // outline inside it would corrupt that part and silently alter whatever
    // operation is assigned to the group.
    LayerTreeNode* slotAnchor = anchor;
    while (slotAnchor->parent && slotAnchor->parent->isCompoundPath())
        slotAnchor = slotAnchor->parent;
    LayerTreeNode* newParent = slotAnchor->parent;

    StructuralEdit edit(m_doc);

    // Built before anything is inserted, for the same reason
    // replaceVectorNodes builds first: makeVectorNode() needs the destination
    // parent's accumulated transform, and a failure must leave the document
    // exactly as it was.
    std::vector<std::unique_ptr<LayerTreeNode>> created;
    for (std::size_t i = 0; i < results.size(); ++i) {
        QString name;
        if (!names.empty())
            name = names[std::min(i, names.size() - 1)];
        auto node = makeVectorNode(*m_doc, results[i], styleSource, newParent, name);
        if (node)
            created.push_back(std::move(node));
    }
    if (created.empty())
        return false;

    // One slot BELOW the anchor, not in its place: index 0 is the top of a
    // sibling list, so anchor + 1 puts the new geometry behind the artwork it
    // was derived from. That is the right way round for the gesture this
    // exists for — the offset outline is the body of the part and the artwork
    // sits on top of it, so neither hides the other on the canvas.
    NodeList& dest = siblingsOf(*m_doc, newParent);
    const int at = std::min<int>(std::max(0, positionInParent(*m_doc, slotAnchor) + 1),
                                 static_cast<int>(dest.size()));

    std::vector<LayerTreeNode*> inserted;
    for (int i = 0; i < static_cast<int>(created.size()); ++i) {
        LayerTreeNode* raw = created[i].get();
        created[i]->parent = newParent;
        mintSubtreeIds(*m_doc, *raw);
        dest.insert(dest.begin() + at + i, std::move(created[i]));
        inserted.push_back(raw);
    }

    // No operation re-target and no camGeneration bump, unlike
    // replaceVectorNodes: nothing was consumed, so no Operation::objects entry
    // went stale and Document::operations is untouched. The new outline
    // belongs to no operation yet ON PURPOSE -- assigning it is the user's
    // next move, and it is a different one from what the artwork is assigned
    // to (the outline cuts, the artwork engraves).
    m_history.push(edit.finish(inserted, inserted.front(), label));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    return true;
}

void ImageController::reorderSelectedNodesTo(int toFlat)
{
    if (!m_doc) return;

    std::vector<LayerTreeNode*> movers;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        // An adjustment's destination decides its MODE (stack vs nested under
        // a layer) and its mask space with it, which is reorderNode()'s
        // rebindAdjustmentSpace() job. The layer panel keeps routing those
        // through reorderNode for exactly that reason, so one arriving here
        // would be a caller bug rather than something to half-handle.
        if (node->type == LayerTreeNode::Type::Adjustment) continue;
        movers.push_back(node);
    }
    if (movers.empty()) return;

    // ── Resolve the drop point BEFORE anything moves ────────────────────
    // A flat index is a cursor into a tree that every detach below reshuffles,
    // so it is read exactly once. `anchor` is the node the selection lands
    // above; null means "past the end of the document".
    LayerTreeNode* anchor = (toFlat >= 0 && toFlat < m_doc->flatCount())
        ? m_doc->nodeAt(toFlat) : nullptr;
    // Only adjustments may live in a Layer's own child list, so a drop aimed
    // inside one lands above that layer instead — the same redirection
    // Document::insertNodeAt performs, repeated here so the two agree.
    while (anchor && anchor->parent
           && anchor->parent->type == LayerTreeNode::Type::Layer)
        anchor = anchor->parent;

    LayerTreeNode* const newParent = anchor ? anchor->parent : nullptr;

    for (auto* mover : movers) {
        // Moving a container into its own subtree would detach that subtree
        // from the document and leak it.
        if (newParent && (newParent == mover || newParent->isDescendantOf(mover))) {
            emit operationBlocked(tr("A group cannot be moved into itself."));
            return;
        }
    }
    if (newParent && newParent->isFullyLocked()) {
        emit operationBlocked(tr("The destination group is locked."));
        return;
    }

    // The anchor may itself be on the move. The insertion point is then the
    // first sibling at or below it that is staying put, and the end of the
    // list when there is none — picked by POINTER, since the index it sits at
    // changes as the movers are detached.
    const std::set<LayerTreeNode*> moverSet(movers.begin(), movers.end());
    LayerTreeNode* before = nullptr;
    {
        NodeList& dest = siblingsOf(*m_doc, newParent);
        bool past = false;
        for (const auto& sibling : dest) {
            if (sibling.get() == anchor) past = true;
            if (!past) continue;
            if (moverSet.count(sibling.get()) == 0) {
                before = sibling.get();
                break;
            }
        }
    }

    // A drag that lands everything exactly where it already was is a common
    // near-miss gesture, and it must not leave a history entry whose undo
    // produces the identical document.
    std::vector<std::pair<LayerTreeNode*, int>> placementBefore;
    placementBefore.reserve(movers.size());
    for (auto* mover : movers)
        placementBefore.emplace_back(mover->parent, positionInParent(*m_doc, mover));

    StructuralEdit edit(m_doc);

    // The movers are inserted one at a time, each just above `before`, so the
    // drop order matches the order they were picked up in. `before` is a
    // POINTER so the index it sits at is re-read after every insertion rather
    // than assumed to be stable.
    bool anyMoved = false;
    for (auto* mover : movers) {
        NodeList& dest = siblingsOf(*m_doc, newParent);
        int at = static_cast<int>(dest.size());
        if (before) {
            for (std::size_t i = 0; i < dest.size(); ++i) {
                if (dest[i].get() == before) { at = static_cast<int>(i); break; }
            }
        }
        // The anchor's own slot is counted before the detach, so a node moving
        // DOWN past `before` inside its current parent would otherwise land
        // one position too high.
        if (mover->parent == newParent && positionInParent(*m_doc, mover) < at)
            --at;
        if (reparent(*m_doc, mover, newParent, at))
            anyMoved = true;
    }
    if (!anyMoved) return;

    bool moved = false;
    for (std::size_t i = 0; i < movers.size() && !moved; ++i) {
        moved = movers[i]->parent != placementBefore[i].first
             || positionInParent(*m_doc, movers[i]) != placementBefore[i].second;
    }
    if (!moved) return;

    m_doc->setEditingGroup(newParent);
    m_history.push(edit.finish(movers, movers.front(), tr("Reorder")));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::combineSelectedPaths()
{
    if (!m_doc) return;

    // Combine is Break Apart's inverse, so a selected CompoundPath GROUP is a
    // valid operand: the group is what gets consumed and its contours are
    // what get concatenated. Without this, selecting a separated part and
    // asking to combine it did nothing at all — the group is not a vector
    // leaf, so vectorOperands() never saw it.
    std::vector<LayerTreeNode*> consumed;
    std::vector<pathops::Operand> geometry;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (isVectorNode(node) && node->canEditContent()) {
            consumed.push_back(node);
            geometry.push_back(operandFor(*m_doc, *node));
            continue;
        }
        if (!node->isCompoundPath() || node->isFullyLocked()) continue;
        std::vector<LayerTreeNode*> leaves;
        collectVectorLeaves(node, leaves);
        if (leaves.empty()) continue;
        for (auto* leaf : leaves)
            geometry.push_back(operandFor(*m_doc, *leaf));
        consumed.push_back(node);
    }
    // Bottom-most first is the operand order every path operation uses; flat
    // index 0 is the TOP of the stack, so selectionRoots' ascending order is
    // reversed here the same way vectorOperands() reverses it.
    std::reverse(consumed.begin(), consumed.end());

    // Counted in CONTOURS, not in selected nodes: one separated part already
    // has two or more contours to put back together, and refusing that would
    // make the inverse unreachable from the selection that produced it.
    if (geometry.size() < 2) {
        emit operationBlocked(tr("Select two or more paths to combine."));
        return;
    }

    // Even-odd so an inner contour reads as a hole — which is what makes
    // Combine the way to build a letter 'O' out of two circles without
    // destroying either one. Exact: no flattening anywhere in this path.
    const VectorPath combined = pathops::combine(geometry, Qt::OddEvenFill);
    if (combined.commands.empty()) return;

    replaceVectorNodes(consumed, {combined}, tr("Combine"));
}

// Separates a compound path's contours into a CompoundPath group: one part,
// several individually selectable and individually assignable contours.
//
// This is P-18 closed, and it had three defects at once:
//
//   1. it did not go through replaceVectorNodes, so the source object's
//      ObjectId stayed in Operation::objects as a dangling reference — the
//      third instance of P-02/P-03, and the most ironic, since
//      replaceVectorNodes exists for exactly this and every other path
//      operation already used it;
//   2. the pieces were inserted as FLAT SIBLINGS, so the part stopped being a
//      part: nothing held its contours together and the even-odd
//      interpretation that makes a hole a hole was gone, which meant a Fill
//      hatched each hole as its own disc;
//   3. every piece inherited the whole style including fillEnabled, so each
//      hole became a filled shape — the Inkscape wart, reproduced.
//
// Routing through replaceVectorNodes with ResultGrouping::CompoundPath fixes
// all three, and the CAM re-target comes free with it.
void ImageController::breakApartSelectedPaths()
{
    if (!m_doc) return;
    const auto operands = vectorOperands(m_doc);
    if (operands.empty()) return;

    // One part at a time: replaceVectorNodes replaces ONE consumed set with
    // ONE result set, and a multi-selection of compound paths is N
    // independent separations. Each is its own history entry, which is also
    // the honest granularity — undoing "separate contours" on one part should
    // not undo it on another.
    bool any = false;
    for (auto* node : operands) {
        const auto pieces = pathops::breakApart(node->layer->shapeData->path);
        if (pieces.size() < 2)
            continue;   // a single-contour path has nothing to separate

        // The pieces come out in the source's LOCAL coordinates, and
        // replaceVectorNodes takes canvas NDC -- the space every path
        // operation resolves in -- so they travel through the same
        // placement the operands do.
        const pathops::Operand operand = operandFor(*m_doc, *node);
        std::vector<VectorPath> ndcPieces;
        ndcPieces.reserve(pieces.size());
        for (const VectorPath& piece : pieces)
            ndcPieces.push_back(pathops::transformed(piece, operand.localToNdc));

        if (replaceVectorNodes({node}, ndcPieces, tr("Separate Contours"),
                               ResultGrouping::CompoundPath))
            any = true;
    }

    if (!any) {
        emit operationBlocked(tr("The selected paths have no contours to separate."));
        return;
    }
}
void ImageController::applyBooleanOperation(pathops::BooleanOp op)
{
    if (!m_doc) return;
    const auto operands = vectorOperands(m_doc);
    if (operands.size() < 2) {
        emit operationBlocked(tr("Select two or more shapes for a boolean operation."));
        return;
    }

    std::vector<pathops::Operand> geometry;
    geometry.reserve(operands.size());
    for (auto* node : operands)
        geometry.push_back(operandFor(*m_doc, *node));

    const pathops::ClipSpace space(m_doc->size, m_doc->resolutionDpi);
    VectorPath result;
    if (!pathops::boolean(op, geometry, space, pathops::Tolerance(), result)) {
        emit operationBlocked(tr("The boolean operation produced no geometry."));
        return;
    }

    QString label;
    switch (op) {
    case pathops::BooleanOp::Union:        label = tr("Union"); break;
    case pathops::BooleanOp::Difference:   label = tr("Difference"); break;
    case pathops::BooleanOp::Intersection: label = tr("Intersection"); break;
    case pathops::BooleanOp::Exclusion:    label = tr("Exclusion"); break;
    }
    replaceVectorNodes(operands, {result}, label);
}

void ImageController::divideSelectedPaths()
{
    if (!m_doc) return;
    const auto operands = vectorOperands(m_doc);
    if (operands.size() < 2) {
        emit operationBlocked(tr("Select a shape and at least one shape above it to divide it."));
        return;
    }

    // Bottom-most is the subject; everything above it is a knife.
    const pathops::Operand subject = operandFor(*m_doc, *operands.front());
    std::vector<pathops::Operand> knives;
    for (std::size_t i = 1; i < operands.size(); ++i)
        knives.push_back(operandFor(*m_doc, *operands[i]));

    const pathops::ClipSpace space(m_doc->size, m_doc->resolutionDpi);
    const auto pieces = pathops::divide(subject, knives, space, pathops::Tolerance());
    if (pieces.empty()) {
        emit operationBlocked(tr("The shapes do not divide the bottom shape."));
        return;
    }
    replaceVectorNodes(operands, pieces, tr("Division"));
}

void ImageController::cutSelectedPaths()
{
    if (!m_doc) return;
    const auto operands = vectorOperands(m_doc);
    if (operands.size() < 2) {
        emit operationBlocked(tr("Select a path and at least one path above it to cut it."));
        return;
    }

    const pathops::Operand subject = operandFor(*m_doc, *operands.front());
    std::vector<pathops::Operand> knives;
    for (std::size_t i = 1; i < operands.size(); ++i)
        knives.push_back(operandFor(*m_doc, *operands[i]));

    const pathops::ClipSpace space(m_doc->size, m_doc->resolutionDpi);
    const auto pieces = pathops::cutPath(subject, knives, space, pathops::Tolerance());
    if (pieces.empty()) {
        emit operationBlocked(tr("The paths do not cross the bottom path."));
        return;
    }
    replaceVectorNodes(operands, pieces, tr("Cut Path"));
}

// ── Offset Shapes ───────────────────────────────────────────────────────────
//
// The gesture a keychain is made of: select the artwork, grow its silhouette a
// few millimetres with rounded corners, and the result -- already welded into
// one body wherever the letters touch -- is the Cut outline, with the artwork
// engraved inside it.
//
// Three things make this different from every other entry in this file:
//
//   1. ONE shape is enough (the booleans need two), so it is the only path
//      operation offered on a single selected object;
//   2. the operands normally SURVIVE, so it is the only one that adds rather
//      than replaces -- hence insertVectorNodes;
//   3. there is no subject. Nothing here is order-sensitive, and the operands
//      are resolved as one region rather than accumulated pairwise, which is
//      what makes overlapping offsets merge.

pathops::OffsetResult ImageController::previewSelectedPathOffset(
    const pathops::OffsetParams& params) const
{
    if (!m_doc) return {};
    const auto operands = offsetOperandNodes(m_doc);
    if (operands.empty()) return {};
    const pathops::ClipSpace space(m_doc->size, m_doc->resolutionDpi);
    return pathops::offsetShapes(operandsFor(*m_doc, operands), space,
                                 pathops::Tolerance(), params);
}

bool ImageController::canOffsetSelection() const
{
    return !offsetOperandNodes(m_doc).empty();
}

bool ImageController::offsetSelectedPaths(const OffsetRequest& request)
{
    if (!m_doc) return false;
    const auto operands = offsetOperandNodes(m_doc);
    if (operands.empty()) {
        emit operationBlocked(tr("Select at least one shape to offset."));
        return false;
    }

    const pathops::ClipSpace space(m_doc->size, m_doc->resolutionDpi);
    const pathops::OffsetResult offset = pathops::offsetShapes(
        operandsFor(*m_doc, operands), space, pathops::Tolerance(), request.params);
    if (offset.isEmpty()) {
        // Not an error: an inward offset wider than half the narrowest part of
        // the shape legitimately consumes it. Say which way out there is.
        emit operationBlocked(
            request.params.side == pathops::OffsetSide::Outward
                ? tr("The offset produced no geometry.")
                : tr("The offset produced no geometry — the inward distance is "
                     "wider than the shape."));
        return false;
    }

    // Inward first, then outward: both insertVectorNodes and replaceVectorNodes
    // insert `results[i]` at `at + i` where index 0 is the TOP of the stack, so
    // putting Inset before Offset places the smaller inner line ABOVE the
    // larger outer body (both below the artwork) instead of hiding it behind
    // the outer fill.
    std::vector<VectorPath> results;
    std::vector<QString> names;
    results.reserve(offset.inward.size() + offset.outward.size());
    names.reserve(results.capacity());
    for (const VectorPath& path : offset.inward) {
        results.push_back(path);
        names.push_back(tr("Inset"));
    }
    for (const VectorPath& path : offset.outward) {
        results.push_back(path);
        names.push_back(tr("Offset"));
    }

    const QString label = tr("Offset Shapes");
    if (request.deleteOriginals) {
        // replaceVectorNodes re-points any operation that was cutting an
        // operand at the results, which is what the user asked for by
        // discarding the artwork: the thing being cut is now this outline.
        return replaceVectorNodes(operands, results, label);
    }
    // `operands` is bottom-most first, so its front is the lowest object in
    // the stack and the outline goes below THAT -- behind everything it was
    // derived from.
    return insertVectorNodes(operands.front(), results, names, label);
}

// Convert to Path for ONE text object: the glyph outlines the canvas is
// already drawing, turned into real editable geometry in the object's place.
//
// This is the explicit, destructive counterpart of the derived geometry CAM
// reads (text/TextGeometry.hpp) -- which is why the derived geometry is what
// is converted: the result cuts exactly what the text cut a moment ago, and
// Convert to Path cannot change the job.
//
// Everything structural comes from replaceVectorNodes: the object's place in
// the stack, the CAM membership re-target (an operation that was cutting the
// text now cuts the paths -- §7's "a conversão não pode perder as operações
// atribuídas"), the selection on the result, and one history entry.
bool ImageController::convertTextNodeToPaths(LayerTreeNode* node)
{
    if (!m_doc || !isTextNode(node)) return false;

    const Layer::TextVectorCache* derived = textgeom::derivedOf(*node);
    if (!derived || !derived->shape) return false;

    // Canvas NDC is the space every path operation resolves in, and
    // textgeom::localToNdc is the same placement the sprite is drawn with --
    // so the paths land exactly where the letters were, with no transform
    // applied twice.
    const ShapeData& source = *derived->shape;
    const VectorPath whole = pathops::transformed(source.path,
                                                  textgeom::localToNdc(*node));

    ShapeData style;
    style.style = source.style;
    style.metadata.presetId = QStringLiteral("path");

    // One contour is one path. Several are ONE part with several contours, so
    // a counter stays associated with the letter it belongs to -- which is
    // what makes the converted 'O' still a ring for Fill, and lets each letter
    // be selected and edited on its own inside the group. Over
    // kCompoundSplitLimit the part stays a single compound object, exactly as
    // the SVG importer leaves it: the two forms cut identically (see
    // cam::appendCompoundPath), and a QImage plus a GPU texture per contour is
    // the cost being capped.
    const auto contours = pathops::breakApart(whole);
    const bool split = contours.size() >= 2
                    && contours.size() <= static_cast<std::size_t>(kCompoundSplitLimit);

    return replaceVectorNodes({node},
                              split ? contours : std::vector<VectorPath>{whole},
                              tr("Convert to Path"),
                              split ? ResultGrouping::CompoundPath
                                    : ResultGrouping::Siblings,
                              &style);
}

void ImageController::convertSelectionToPaths()
{
    if (!m_doc) return;

    // ONE history entry for what the user asked for as one action, however
    // many objects the selection holds: the macro accumulates every push
    // below -- replaceVectorNodes' own included -- and commits them as a
    // single step, so one Undo brings every text back as text.
    m_history.beginMacro(tr("Convert to Path"));
    bool changed = false;

    // Text is a REPLACEMENT -- the object stops being text -- so it cannot
    // share the in-place shapeData swap the parametric shapes below use.
    for (auto* node : textOperands(m_doc)) {
        if (convertTextNodeToPaths(node))
            changed = true;
    }

    const auto operands = vectorOperands(m_doc);
    if (!operands.empty()) {
        StructuralEdit edit(m_doc);
        bool shapesChanged = false;
        for (auto* node : operands) {
            ShapeData data = *node->layer->shapeData;
            if (!pathops::convertToPath(data)) continue;
            // Geometry is untouched, so there is nothing to re-rasterize: the
            // raster already shows exactly this path. Replacing the shared_ptr
            // (rather than writing through it) keeps the undo snapshot intact.
            node->layer->shapeData = std::make_shared<ShapeData>(std::move(data));
            shapesChanged = true;
        }
        if (shapesChanged) {
            m_history.push(edit.finish(operands, m_doc->activeNode(),
                                        tr("Convert to Path")));
            changed = true;
        }
    }

    m_history.endMacro();
    if (!changed) {
        emit operationBlocked(tr("The selection is already made of editable paths."));
        return;
    }

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

void ImageController::reverseSelectedPaths()
{
    if (!m_doc) return;
    const auto operands = vectorOperands(m_doc);
    if (operands.empty()) return;

    StructuralEdit edit(m_doc);
    bool changed = false;
    for (auto* node : operands) {
        ShapeData data = *node->layer->shapeData;
        if (!pathedit::reverse(data.path)) continue;
        // Reversal moves no point, so the raster is unchanged; only direction
        // flipped, which is what decides the head's travel direction for CAM.
        node->layer->shapeData = std::make_shared<ShapeData>(std::move(data));
        changed = true;
    }
    if (!changed) return;

    m_history.push(edit.finish(operands, m_doc->activeNode(), tr("Reverse Path")));
    ++m_doc->compositionGeneration;
    ++m_doc->camGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
}

// ── Delete Duplicates ──────────────────────────────────────────────
//
// Two copies of one contour in one place is the most common defect in a file
// arriving from CAD -- the exporter writes the same loop twice, or an operator
// pasted a part onto itself. On a laser it is not cosmetic: the second copy is
// a second pass over the same line, which burns the edge twice, doubles that
// contour's share of the job time, and on thin material or wood is how a cut
// catches fire.
//
// The geometry question -- "is this outline the same outline" -- lives in
// shape/PathDedup.hpp. What belongs HERE is everything that makes the answer
// safe to act on:
//
//   * candidates are PARTS, so a separated part is compared and removed whole
//     (see DedupCandidate);
//   * a removed copy's CAM membership moves to the copy that stayed, so a
//     dedup can never silently take geometry out of the job -- the P-02/P-03
//     failure, and the reason this is not a removeNode() loop. Two coincident
//     contours deliberately assigned to DIFFERENT operations (score the line,
//     then cut it) therefore survive as ONE object in both operations, which
//     is still the two passes the user set up;
//   * groups the removal empties are pruned, or a <g> that held nothing but
//     duplicate copies would stay behind as an empty row in the layer panel;
//   * it is ONE history step, the operations edit included.
int ImageController::removeDuplicatePaths()
{
    if (!m_doc) return 0;

    std::vector<DedupCandidate> candidates;
    pathdedup::Report found;
    if (!findDedupGroups(m_doc, candidates, found))
        return 0;

    // Keys resolved to nodes BEFORE anything moves: `found` indexes
    // `candidates`, and while that vector outlives the surgery, every detach
    // below reshuffles the flat index space (invariant 11).
    std::vector<LayerTreeNode*> doomed;
    for (const pathdedup::DuplicateGroup& group : found.groups) {
        for (int key : group.duplicates)
            doomed.push_back(candidates[key].node);
    }
    if (doomed.empty()) return 0;

    // The selection survives the removal minus whatever it pointed at that is
    // about to go: a cleanup is no reason to lose the user's place. Falls back
    // to whatever edit.finish() resolves when the selection was entirely
    // duplicates.
    const std::unordered_set<const LayerTreeNode*> doomedSet(doomed.begin(), doomed.end());
    std::vector<LayerTreeNode*> keep;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (!doomedSet.count(node))
            keep.push_back(node);
    }

    const std::vector<Operation> operationsBefore = m_doc->operations;

    StructuralEdit edit(m_doc);

    // Retired, not destroyed: a detached subtree still owns live GL names and
    // there is no current context here, so the renderer frees them on its next
    // sync -- the contract removeNode() keeps.
    std::vector<LayerTreeNode*> touchedParents;
    int removed = 0;
    for (auto* node : doomed) {
        LayerTreeNode* parent = node->parent;
        auto owned = detach(*m_doc, node);
        if (!owned) continue;
        m_doc->retiredNodes.push_back(std::move(owned));
        ++removed;
        if (parent) touchedParents.push_back(parent);
    }

    // Prune upward: removing the last child of a group empties its parent too.
    // Only a PLAIN group -- a Layer container is where work is put and an
    // empty one is a legitimate state, and a CompoundPath group is never
    // reached here at all, because its contours are never deleted one by one
    // (the part is a single candidate). detach() returns nothing for a node
    // already gone, which is what makes the repeated parents in this list
    // harmless.
    for (LayerTreeNode* parent : touchedParents) {
        for (LayerTreeNode* g = parent;
             g && g->type == LayerTreeNode::Type::Group
                 && g->groupRole == LayerTreeNode::GroupRole::Group
                 && g->children.empty();) {
            LayerTreeNode* next = g->parent;
            auto owned = detach(*m_doc, g);
            if (!owned) break;
            m_doc->retiredNodes.push_back(std::move(owned));
            g = next;
        }
    }

    // CAM membership follows the geometry. Accumulated per group rather than
    // passed straight through: retargetOperations ASSIGNS through its out
    // parameter, so handing it the same flag for every group would let a last
    // group that changed nothing erase what an earlier one reported.
    bool operationsChanged = false;
    for (const pathdedup::DuplicateGroup& group : found.groups) {
        QSet<ObjectId> consumedIds;
        for (int key : group.duplicates)
            collectSubtreeIds(candidates[key].node, consumedIds);
        bool changed = false;
        retargetOperations(m_doc->operations, consumedIds,
                           {candidates[group.keeper].node->id}, &changed);
        if (changed) operationsChanged = true;
    }
    // Only when a re-target actually ran. A dedup that touched no operation
    // must leave Document::operations bit-identical, or a history step
    // labelled "Delete Duplicates" would be quietly rewriting CAM membership
    // it had no reason to look at.
    if (operationsChanged)
        dedupeOperationObjects(m_doc->operations, &operationsChanged);

    const QString label = tr("Delete Duplicates");
    auto composite = std::make_unique<CompositeCommand>(label);
    composite->add(edit.finish(keep, keep.empty() ? nullptr : keep.front(), label));
    if (operationsChanged) {
        m_doc->bumpCamViewGeneration();
        composite->add(std::make_unique<OperationsStateCommand>(
            m_doc, operationsBefore, m_doc->operations, label));
    }
    m_history.push(std::move(composite));

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    // What was actually detached, not what was planned: the caller reports
    // this number to the user, so it has to be the one that happened.
    return removed;
}

ImageController::DuplicatePathReport ImageController::findDuplicatePaths() const
{
    DuplicatePathReport report;
    std::vector<DedupCandidate> candidates;
    pathdedup::Report found;
    if (!findDedupGroups(m_doc, candidates, found))
        return report;
    report.duplicateObjects = found.duplicateCount();
    report.distinctGeometries = static_cast<int>(found.groups.size());
    return report;
}

int ImageController::duplicateCandidateCount() const
{
    return static_cast<int>(dedupCandidates(m_doc, /*withGeometry=*/false).size());
}

// ── Capability queries ──────────────────────────────────────────────────────

int ImageController::selectedVectorPathCount() const
{
    // Counted in CONTOURS the path operations can act on, which is what the
    // menu's "two or more" gates mean. A selected CompoundPath group counts
    // as its contours, so Combine is offered on a separated part -- the
    // selection that Break Apart just produced.
    int count = 0;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (isVectorNode(node) && node->canEditContent()) {
            ++count;
            continue;
        }
        if (!node->isCompoundPath() || node->isFullyLocked()) continue;
        std::vector<LayerTreeNode*> leaves;
        collectVectorLeaves(node, leaves);
        count += static_cast<int>(leaves.size());
    }
    return count;
}

bool ImageController::canBreakApartSelection() const
{
    // Only an object with more than one contour has contours to separate. A
    // CompoundPath group is deliberately NOT offered: its contours are
    // already separate, and the inverse (Combine) is what applies to it.
    for (auto* node : vectorOperands(m_doc)) {
        if (pathops::subpaths(node->layer->shapeData->path).size() > 1)
            return true;
    }
    return false;
}

bool ImageController::canConvertSelectionToPaths() const
{
    for (auto* node : vectorOperands(m_doc)) {
        if (pathops::isConvertibleToPath(*node->layer->shapeData))
            return true;
    }
    // A text object offers it whenever its font actually has outlines to give.
    // A bitmap-only face yields nothing, and the action stays unavailable
    // rather than inventing a substitute geometry (§10).
    for (auto* node : textOperands(m_doc)) {
        const Layer::TextVectorCache* derived = textgeom::derivedOf(*node);
        if (derived && derived->shape)
            return true;
    }
    return false;
}

bool ImageController::canGroupSelection() const
{
    int count = 0;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (node->type == LayerTreeNode::Type::Adjustment) continue;
        if (node->isFullyLocked()) continue;
        ++count;
    }
    return count >= 1;
}

bool ImageController::canUngroupSelection() const
{
    if (!m_doc) return false;
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (node->isSelectionContainer() && !node->children.empty())
            return true;
    }
    auto* active = m_doc->activeNode();
    return active && active->isSelectionContainer() && !active->children.empty();
}

bool ImageController::canMoveSelectionOutOfGroup() const
{
    for (auto* node : selectionRoots(m_doc, /*transformableOnly=*/false)) {
        if (node->parent) return true;
    }
    return false;
}

// ── Vector document import ──────────────────────────────────────────────────
// Everything below the adapter call works on the neutral IR alone
// (io/VectorImportTypes.hpp): physical anchoring in mm, the user->NDC map,
// group rebuilding, contour splitting, stacking order and undo. That is why a
// new interchange format costs one IVectorImportAdapter and no changes here.

// ── Trace Image ─────────────────────────────────────────────────────────────
// The tracer's result turned into document objects (trace/ImageTracer.hpp).
//
// `sourceRectPx` is the rectangle of the image object's OWN pixel space the
// traced pixels came from, passed in rather than re-derived here: the dialog
// traces the EFFECTED image (adjustments baked, which is what the user was
// looking at and what burns), and that rect is the dialog's to know. Deriving
// it a second time on this side is how the outlines would land half a padding
// off the picture they came from.
//
// Everything else mirrors importVectorDocument: one exact affine map of the
// Bézier control points, the same 2..kCompoundSplitLimit contour-split policy
// so a traced letter's counters become real nodes with their own
// ContourRole, and ONE history step.
bool ImageController::importTracedPaths(ObjectId sourceImage, const QRectF& sourceRectPx,
                                       const std::vector<trace::TracedShape>& shapes,
                                       QString* errorMessage)
{
    // 0.1 mm, the hairline every other importer draws an unfilled contour
    // with (io/import/DxfVectorImportAdapter.cpp).
    constexpr double kTracedHairlineMm = 0.1;

    if (!m_doc || m_doc->size.isEmpty()) return false;

    LayerTreeNode* image = m_doc->nodeById(sourceImage);
    if (!image || !image->layer) {
        if (errorMessage)
            *errorMessage = tr("The traced image is no longer in the document.");
        return false;
    }
    if (shapes.empty()) {
        if (errorMessage)
            *errorMessage = tr("Tracing produced no outlines.");
        return false;
    }

    // ── Where the outlines land ─────────────────────────────────────────
    // Exactly on top of the pixels they were traced from, at the same size:
    // image pixels -> the layer's own local NDC quad (which Layer.hpp maps to
    // the UNPADDED render rect, hence baseRect below and not the effected
    // one) -> canvas NDC through the node's placement. The same three steps
    // cam::placeImageRect takes to put an image on the bed, in the same
    // order, so a traced contour and the raster it came from cannot disagree
    // about where the picture is.
    const QRectF baseRect = image->baseRenderImageBounds();
    const double bw = baseRect.width() > 0.0 ? baseRect.width() : 1.0;
    const double bh = baseRect.height() > 0.0 ? baseRect.height() : 1.0;
    QTransform pixelToNdc;
    pixelToNdc.translate(-1.0, 1.0);
    pixelToNdc.scale(2.0 / bw, -2.0 / bh);
    pixelToNdc.translate(sourceRectPx.left() - baseRect.left(),
                         sourceRectPx.top() - baseRect.top());
    const QTransform pixelToCanvas = pixelToNdc * image->accumulatedTransform();

    // An outline to cut, not a filled shape: a traced region's fill would
    // cover the image underneath it, which is the one thing the user still
    // needs to see to judge the trace.
    const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;
    const double docWmm = units::pxToMm(m_doc->size.width(), dpi);
    ShapeData styleSource;
    styleSource.style.fillEnabled = false;
    styleSource.style.strokeEnabled = true;
    styleSource.style.strokeColor = QColor(0, 0, 0);
    styleSource.style.strokeWidth = docWmm > 0.0
        ? 2.0 * kTracedHairlineMm / docWmm : styleSource.style.strokeWidth;
    styleSource.metadata.presetId = QStringLiteral("path");

    StructuralEdit edit(m_doc);

    // One group for the whole trace, in the image's OWN parent and directly
    // above it. Built detached and inserted only once it has children, so a
    // trace that produces nothing leaves no empty group behind: `group->parent`
    // is set from the start because makeVectorNode needs the destination's
    // accumulated transform to cancel out of the child geometry, and a group
    // contributing identity gives the same answer whether or not it is
    // already in the tree.
    LayerTreeNode* parent = image->parent;
    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->name = tr("Trace of %1").arg(
        image->name.isEmpty() ? tr("Image") : image->name);
    group->nameIsAuto = true;
    group->parent = parent;
    LayerTreeNode* groupRaw = group.get();

    int compounds = 0;
    std::vector<LayerTreeNode*> created;
    for (const trace::TracedShape& shape : shapes) {
        VectorPath path = pathops::transformed(shape.path, pixelToCanvas);
        pathops::refreshClosedFlag(path);
        path.localBounds = pathops::toPainterPath(path).boundingRect();

        // A part with holes becomes a CompoundPath group, for the same reason
        // the importer does it: ObjectRef addresses an object and never a
        // contour, so a counter that is not its own node cannot be assigned
        // to an operation of its own (P-17).
        const auto contours = pathops::subpaths(path);
        if (contours.size() >= 2
            && static_cast<int>(contours.size()) <= kCompoundSplitLimit) {
            const auto pieces = pathops::breakApart(path);
            if (pieces.size() >= 2) {
                auto compound = makeCompoundPathGroup(*m_doc, pieces, styleSource,
                                                      groupRaw, QString());
                if (compound) {
                    compound->parent = groupRaw;
                    LayerTreeNode* raw = compound.get();
                    groupRaw->children.push_back(std::move(compound));
                    created.push_back(raw);
                    ++compounds;
                    continue;
                }
            }
        }

        auto node = makeVectorNode(*m_doc, path, styleSource, groupRaw, QString());
        if (!node) continue;
        node->parent = groupRaw;
        groupRaw->children.push_back(std::move(node));
        created.push_back(groupRaw->children.back().get());
    }

    if (created.empty()) {
        if (errorMessage)
            *errorMessage = tr("Tracing produced no outlines this document can hold.");
        return false;
    }

    {
        NodeList& dest = siblingsOf(*m_doc, parent);
        const int at = std::clamp(positionInParent(*m_doc, image), 0,
                                  static_cast<int>(dest.size()));
        dest.insert(dest.begin() + at, std::move(group));
    }
    // After insertion: an id is minted from the document the subtree now
    // belongs to, in one walk, group included.
    mintSubtreeIds(*m_doc, *groupRaw);

    m_doc->syncEditingGroupTo(groupRaw);
    m_history.push(edit.finish({groupRaw}, groupRaw, tr("Trace Image")));

    qInfo().nospace() << "Trace Image: " << created.size() << " objects ("
                      << compounds << " with holes) from image " << sourceImage;

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    return true;
}

bool ImageController::importVectorDocument(const QString& filePath, QString* errorMessage)
{
    if (!m_doc || m_doc->size.isEmpty()) return false;

    const ImportedVectorDocument imported = vectorImportManager().importFile(filePath);
    if (!imported.success) {
        if (errorMessage) *errorMessage = imported.errorMessage;
        return false;
    }

    // ── Where the file lands ────────────────────────────────────────────
    // A file that states real units (an SVG width="300mm", a DXF with
    // $INSUNITS) is placed at that true physical size, anchored at the
    // document origin: on a laser cutter the
    // whole point of importing a drawing is that the part comes out the size
    // the drawing says. Only a file that asserts no physical size at all gets
    // fitted to the document, because then there is nothing to honour and
    // guessing a DPI would silently rescale the part.
    const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;
    const double docWmm = units::pxToMm(m_doc->size.width(), dpi);
    const double docHmm = units::pxToMm(m_doc->size.height(), dpi);

    QRectF userBox = imported.viewBox;
    if (!imported.hasViewBox || userBox.width() <= 0.0 || userBox.height() <= 0.0) {
        // No viewBox: derive the user-unit extent from the geometry itself.
        QRectF bounds;
        for (const ImportedVectorElement& element : imported.elements) {
            const QRectF r = pathops::toPainterPath(element.path).boundingRect();
            bounds = bounds.isNull() ? r : bounds.united(r);
        }
        if (bounds.isEmpty()) {
            if (errorMessage)
                *errorMessage = tr("This file contains no vector geometry.");
            return false;
        }
        userBox = bounds;
    }

    // Source user units -> millimetres.
    double mmPerUnitX = 1.0;
    double mmPerUnitY = 1.0;
    if (imported.hasPhysicalSize) {
        mmPerUnitX = imported.physicalSizeMm.width() / userBox.width();
        mmPerUnitY = imported.physicalSizeMm.height() / userBox.height();
    } else {
        // Fit inside the document, uniformly, so nothing is distorted.
        const double fit = std::min(docWmm / userBox.width(),
                                    docHmm / userBox.height());
        mmPerUnitX = fit;
        mmPerUnitY = fit;
    }

    // Millimetres -> canvas NDC (Y flips: the IR is Y-down, NDC is Y-up).
    // Composed with the user->mm step and the viewBox origin shift, this is
    // one exact affine map applied to Bézier control points — no flattening,
    // no resampling, so curves survive the import unchanged.
    QTransform userToNdc;
    userToNdc.translate(-1.0, 1.0);
    userToNdc.scale(2.0 / docWmm, -2.0 / docHmm);
    userToNdc.scale(mmPerUnitX, mmPerUnitY);
    userToNdc.translate(-userBox.left(), -userBox.top());

    StructuralEdit edit(m_doc);

    // ── Stacking order ──────────────────────────────────────────────────
    // The IR is in paint order, so its FIRST element is at the bottom;
    // a LayerTreeNode sibling list is the opposite — index 0 is the topmost.
    // Every insertion therefore goes to the FRONT of its sibling list, which
    // both reverses the file's order correctly and lands the whole import on
    // top of whatever the document already held.
    auto insertFront = [&](LayerTreeNode* parent,
                           std::unique_ptr<LayerTreeNode> node) -> LayerTreeNode* {
        LayerTreeNode* raw = node.get();
        node->parent = parent;
        NodeList& dest = siblingsOf(*m_doc, parent);
        dest.insert(dest.begin(), std::move(node));
        return raw;
    };

    // Rebuild the file's group nesting as Group nodes. Keyed on the trail of
    // group SERIALS rather than labels, so the unlabelled groups most files
    // are full of stay as separate groups instead of merging into one.
    QHash<QString, LayerTreeNode*> groupsByTrail;
    auto groupFor = [&](const std::vector<ImportedVectorGroupRef>& trail) -> LayerTreeNode* {
        LayerTreeNode* parent = nullptr;
        QString key;
        for (const ImportedVectorGroupRef& ref : trail) {
            key += QLatin1Char('/') + QString::number(ref.serial);
            auto it = groupsByTrail.constFind(key);
            if (it != groupsByTrail.constEnd()) {
                parent = it.value();
                continue;
            }
            auto group = std::make_unique<LayerTreeNode>();
            group->type = LayerTreeNode::Type::Group;
            // An Inkscape layer, a DXF layer and an HPGL pen all map exactly
            // onto GroupRole::Layer — traversed by clicks, never a transform
            // target. Without this the file's own organization arrives as a
            // stack of selectable groups.
            if (ref.isLayer)
                group->groupRole = LayerTreeNode::GroupRole::Layer;
            group->name = ref.label;
            group->visible = ref.visible;
            group->id = m_doc->allocateObjectId();
            parent = insertFront(parent, std::move(group));
            groupsByTrail.insert(key, parent);
        }
        return parent;
    };

    // ── Instrumentation (§6.13's pending measurement) ───────────────────
    // What §6.13 left undecided is the DENSITY of contours in the real
    // workflow, because that is the only thing that would reverse the choice
    // of representation (a QImage plus a GPU texture per contour, §1.9). It
    // cannot be answered from this side alone -- the other half is texture
    // count and first-frame time, which needs the render path -- so what is
    // recorded here is the half that is knowable: how many contours a real
    // file actually has, and how often the ceiling is the thing deciding.
    int contoursTotal = 0;
    int partsSplit = 0;
    int partsOverLimit = 0;

    std::vector<LayerTreeNode*> created;
    for (const ImportedVectorElement& element : imported.elements) {
        LayerTreeNode* parent = groupFor(element.groupTrail);

        ShapeData data;
        data.path = pathops::transformed(element.path, userToNdc);
        data.style = element.style;
        // Stroke width arrives in the source's user units and travels the same
        // scale the coordinates did, or a 0.1 mm hairline imports as a slab.
        // userToNdc carries no rotation, so m11 IS its x scale.
        data.style.strokeWidth = element.style.strokeWidth * std::abs(userToNdc.m11());
        data.metadata.presetId = QStringLiteral("path");
        data.transform.localToCanvas = QTransform();
        pathops::refreshClosedFlag(data.path);
        data.path.localBounds = pathops::toPainterPath(data.path).boundingRect();

        // ── One <path>, several contours ────────────────────────────────
        // A compound path (an outline plus its holes, or several disjoint
        // pieces in one element) arrives as ONE object, and that is what
        // made per-contour control impossible without taking the file apart
        // by hand: ObjectRef addresses an object, never a contour (P-17).
        // Separating the contours into a CompoundPath group makes each one a
        // real node -- selection, Properties, transform, undo and operation
        // assignment all work on it already -- while the GROUP stays the
        // even-odd unit, so a Fill still hatches the ring and not the holes.
        const auto contours = pathops::subpaths(data.path);
        contoursTotal += static_cast<int>(contours.size());
        if (contours.size() >= 2
            && static_cast<int>(contours.size()) <= kCompoundSplitLimit) {
            const auto pieces = pathops::breakApart(data.path);
            if (pieces.size() >= 2) {
                auto group = makeCompoundPathGroup(
                    *m_doc, pieces, data, parent,
                    element.name.isEmpty() ? data.autoName() : element.name);
                if (group) {
                    group->visible = element.visible;
                    LayerTreeNode* raw = insertFront(parent, std::move(group));
                    mintSubtreeIds(*m_doc, *raw);
                    created.push_back(raw);
                    ++partsSplit;
                    continue;
                }
            }
        } else if (contours.size() > 1) {
            // Over the ceiling: the part stays one object, and "Separate
            // Contours" remains available on it as an explicit action.
            ++partsOverLimit;
        }

        // `data` is also the style source, so the node is rasterized from the
        // imported fill/stroke on its first bake — no second rebuild.
        auto node = makeVectorNode(*m_doc, data.path, data, parent,
                                   element.name.isEmpty() ? QString() : element.name);
        if (!node) continue;
        node->id = m_doc->allocateObjectId();
        node->visible = element.visible;
        created.push_back(insertFront(parent, std::move(node)));
    }

    if (created.empty()) {
        if (errorMessage)
            *errorMessage = tr("This file contains no importable vector geometry.");
        return false;
    }

    // ── What ends up selected ───────────────────────────────────────────
    // The import's TOP-LEVEL nodes, not every object it created. The created
    // nodes are siblings — no one of them is an ancestor of another — so
    // Document::normalizeSelection() has nothing to collapse and a file of
    // nine thousand paths used to select nine thousand objects, in the panel
    // and in the selection overlay. The top ancestor of a created node is
    // always another node of this same import (an element's parent is either a
    // group groupFor() just made or the document root), so walking up is
    // enough to find them.
    //
    // UX change, deliberately: "after importing, everything is selected so I
    // can move it" becomes "the group is selected", which is what Inkscape
    // does and what the group is for.
    std::vector<LayerTreeNode*> selectionRoots;
    {
        std::unordered_set<const LayerTreeNode*> seen;
        for (LayerTreeNode* node : created) {
            LayerTreeNode* top = node;
            while (top->parent)
                top = top->parent;
            if (seen.insert(top).second)
                selectionRoots.push_back(top);
        }
    }

    // The format in the history label rather than a generic "Import Vector":
    // after five imports the undo stack has to say which one is being undone.
    const QString format = QFileInfo(filePath).suffix().toUpper();
    m_doc->setEditingGroup(nullptr);
    m_history.push(edit.finish(selectionRoots, selectionRoots.front(),
                               tr("Import %1").arg(format)));

    qInfo().nospace()
        << qUtf8Printable(format) << " import: " << imported.elements.size()
        << " elements, " << contoursTotal << " contours, " << partsSplit
        << " separated into CompoundPath groups, " << partsOverLimit
        << " left whole over the " << kCompoundSplitLimit << "-contour limit";
    // What the file asked for and did not get. Reported rather than swallowed:
    // a skipped style shows up as geometry painted with the format's initial
    // values, a skipped element as geometry that is simply absent, and on a cut
    // file there is no other way to find out why.
    const ImportedVectorDiagnostics& diag = imported.diagnostics;
    if (diag.anythingSkipped()) {
        qWarning().nospace()
            << qUtf8Printable(format) << " import: " << diag.elementsSkipped
            << " elements skipped, " << diag.stylesSkipped
            << " styles unresolved, " << diag.geometryApproximated
            << " approximated";
        for (const QString& warning : diag.warnings)
            qWarning().noquote() << "  " << warning;
    }

    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    return true;
}
