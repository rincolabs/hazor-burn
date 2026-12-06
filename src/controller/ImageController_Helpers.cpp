// Day-to-day production helpers: the work between "the part is drawn" and "the
// sheet is full and ready to burn".
//
// Split out of ImageController.cpp for the same reason the vector operations
// were: one coherent subsystem with one shared contract. Every entry point
// here is ONE history step and is built from controller/StructuralEdit.hpp,
// mutating the tree through raw node pointers rather than flat indices —
// every insertion reshuffles the flat index space, so a loop that works by
// index is wrong by its second iteration.

#include "ImageController.hpp"

#include "Commands.hpp"
#include "StructuralEdit.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "geometry/Units.hpp"
#include "operations/OperationSemanticColors.hpp"
#include "operations/OperationStore.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeDataUtils.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "text/TextRenderer.hpp"
#include "transform/NodePlacement.hpp"
#include "transform/NodeReparent.hpp"
#include "transform/ObjectBounds.hpp"

#include <QRegularExpression>

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace {

using structedit::NodeList;
using structedit::StructuralEdit;
using structedit::selectionRoots;
using hierarchy::positionInParent;
using hierarchy::siblingsOf;

// The document as a sheet of material: its size in millimetres, which is the
// only thing the array arithmetic needs to know about it.
//
// Canvas NDC spans -1..1 on BOTH axes regardless of the document's aspect
// ratio, so NDC-per-millimetre differs between X and Y on anything that is not
// square (§A.3.2). Carrying the two extents separately is what keeps a 5 mm
// gap 5 mm wide in both directions; one shared scale factor would make the
// vertical gaps wrong on every non-square document.
struct Sheet {
    double widthMm = 0.0;
    double heightMm = 0.0;

    bool isValid() const { return widthMm > 0.0 && heightMm > 0.0; }

    // The UI's millimetre frame: origin at the document's TOP-LEFT, Y growing
    // DOWNWARD, which is how the Transform panel reads and how the user thinks
    // about a sheet. NDC is Y-up, hence the flip.
    QPointF ndcToMm(QPointF ndc) const
    {
        return QPointF((ndc.x() + 1.0) * 0.5 * widthMm,
                       (1.0 - ndc.y()) * 0.5 * heightMm);
    }

    QPointF mmToNdc(QPointF mm) const
    {
        return QPointF(mm.x() * 2.0 / widthMm - 1.0,
                       1.0 - mm.y() * 2.0 / heightMm);
    }

    // mmToNdc(), as a matrix rather than a single point mapping -- the Test
    // Generator builds a node's whole local->canvas transform by composing
    // this as the LAST step (ImageController_Helpers.cpp's makeLabelNode), so
    // every rotation it carries happens in the isotropic mm frame and only
    // this one anisotropic scale is applied, instead of shearing a rotated
    // title on a non-square sheet.
    QTransform mmToNdcTransform() const
    {
        return QTransform(2.0 / widthMm, 0.0, 0.0, -2.0 / heightMm, -1.0, 1.0);
    }

    // A millimetre-space affine re-expressed in canvas NDC.
    //
    // Conjugating the WHOLE matrix rather than scaling a displacement is what
    // makes a rotation survive the trip. NDC-per-millimetre differs between the
    // axes on a non-square document, so a rotation matrix written straight into
    // NDC would come out sheared — 45° on a 600x300 mm sheet would not be 45°
    // in the material, and the parts of a ring would each be a different shape.
    // For a pure translation this reduces exactly to scaling the displacement
    // and flipping Y, which is all the grid ever needs.
    QTransform mmTransformToNdc(const QTransform& inMm) const
    {
        const QTransform ndcToMmXf(widthMm * 0.5, 0.0,
                                   0.0, -heightMm * 0.5,
                                   widthMm * 0.5, heightMm * 0.5);
        const QTransform mmToNdcXf(2.0 / widthMm, 0.0,
                                   0.0, -2.0 / heightMm,
                                   -1.0, 1.0);
        return ndcToMmXf * inMm * mmToNdcXf;
    }
};

Sheet sheetOf(const Document& doc)
{
    Sheet sheet;
    const double dpi = doc.resolutionDpi > 0.0 ? doc.resolutionDpi : 96.0;
    if (doc.size.isEmpty())
        return sheet;
    sheet.widthMm = units::pxToMm(doc.size.width(), dpi);
    sheet.heightMm = units::pxToMm(doc.size.height(), dpi);
    return sheet;
}

// What the array is repeating, measured once.
struct Cell {
    QRectF ndc;          // union bounds of the whole selection, canvas NDC
    QSizeF sizeMm;
    QPointF topLeftMm;   // where the selection sits on the sheet
    QPointF centreMm;    // the point a radial plan's rotations turn about
    bool valid = false;
};

// The whole selection as ONE unit. A keychain is artwork plus the cut outline
// around it, often more; measuring the union (and cloning every member with
// the same displacement) is what preserves the layout inside a part instead of
// scattering its pieces.
Cell measureCell(const Document& doc, const std::vector<LayerTreeNode*>& nodes,
                 const Sheet& sheet)
{
    Cell cell;
    if (nodes.empty() || !sheet.isValid())
        return cell;

    for (LayerTreeNode* node : nodes) {
        // objbounds is the ONE answer to "what is the box of this object", and
        // kUiBBox is Geometric on purpose: a 2 mm stroke is a line weight for
        // drawing a cut, not material, so it must not inflate the pitch of
        // the array by 2 mm.
        const QRectF b = objbounds::ndcBounds(doc, node, objbounds::kUiBBox);
        if (b.isNull())
            continue;
        cell.ndc = cell.ndc.isNull() ? b : cell.ndc.united(b);
    }
    if (cell.ndc.isNull())
        return cell;

    // Read through min/max rather than top()/bottom(): the rect is in a Y-up
    // space, where QRectF's own notion of which edge is "top" is upside down.
    const double minX = std::min(cell.ndc.left(), cell.ndc.right());
    const double maxX = std::max(cell.ndc.left(), cell.ndc.right());
    const double minY = std::min(cell.ndc.top(), cell.ndc.bottom());
    const double maxY = std::max(cell.ndc.top(), cell.ndc.bottom());

    cell.sizeMm = QSizeF((maxX - minX) * 0.5 * sheet.widthMm,
                         (maxY - minY) * 0.5 * sheet.heightMm);

    // (minX, maxY) is the visual TOP-left: maxY is the top edge in this Y-up
    // space. The generators need where the part sits on the sheet because the
    // source does not move — the honest answer to "how many fit" is "how many
    // fit from where you put it".
    cell.topLeftMm = sheet.ndcToMm(QPointF(minX, maxY));
    cell.centreMm = cell.topLeftMm + QPointF(cell.sizeMm.width() * 0.5,
                                             cell.sizeMm.height() * 0.5);
    cell.valid = cell.sizeMm.width() > 0.0 && cell.sizeMm.height() > 0.0;
    return cell;
}

// Where ONE part of a plan goes, as a displacement in canvas NDC.
//
// The plan's rotation is about the part's own centre and its offset moves that
// centre (objarray::Placement), so the two compose as "turn in place, then
// travel" — which is the decomposition that lets a ring and a grid share this
// one formula and the whole apply path below.
QTransform partDeltaNdc(const Sheet& sheet, const objarray::Placement& part,
                        QPointF cellCentreMm)
{
    QTransform inMm;
    if (part.rotationDeg != 0.0) {
        inMm.translate(cellCentreMm.x(), cellCentreMm.y());
        inMm.rotate(part.rotationDeg);
        inMm.translate(-cellCentreMm.x(), -cellCentreMm.y());
    }
    inMm *= QTransform::fromTranslate(part.offsetMm.x(), part.offsetMm.y());
    return sheet.mmTransformToNdc(inMm);
}

// A rectangle carried through `xf`, as a closed quad in canvas NDC.
//
// The four CORNERS are mapped rather than QTransform::mapRect(): mapRect
// returns the axis-aligned bounds, so every rotated copy in a radial preview
// would be drawn as an upright box larger than the part it stands for.
VectorPath ndcQuadPath(const QRectF& rect, const QTransform& xf)
{
    const QPointF corners[4] = {
        xf.map(rect.topLeft()), xf.map(rect.topRight()),
        xf.map(rect.bottomRight()), xf.map(rect.bottomLeft())
    };
    QRectF bounds(corners[0], QSizeF());
    for (int i = 1; i < 4; ++i) {
        bounds.setLeft(std::min(bounds.left(), corners[i].x()));
        bounds.setRight(std::max(bounds.right(), corners[i].x()));
        bounds.setTop(std::min(bounds.top(), corners[i].y()));
        bounds.setBottom(std::max(bounds.bottom(), corners[i].y()));
    }

    VectorPath path;
    path.closed = true;
    path.fillRule = Qt::WindingFill;
    path.localBounds = bounds;
    for (int i = 0; i < 4; ++i) {
        PathCommand cmd;
        cmd.type = i == 0 ? PathCommandType::MoveTo : PathCommandType::LineTo;
        cmd.p1 = corners[i];
        path.commands.push_back(cmd);
    }
    PathCommand close;
    close.type = PathCommandType::ClosePath;
    path.commands.push_back(close);
    return path;
}

// An open segment in canvas NDC. The preview overlay strokes what it is given
// and fills nothing, so an unclosed path draws as the plain line it is.
VectorPath ndcLinePath(QPointF a, QPointF b)
{
    VectorPath path;
    path.closed = false;
    path.localBounds = QRectF(a, b).normalized();
    PathCommand move;
    move.type = PathCommandType::MoveTo;
    move.p1 = a;
    path.commands.push_back(move);
    PathCommand line;
    line.type = PathCommandType::LineTo;
    line.p1 = b;
    path.commands.push_back(line);
    return path;
}

// The next free "Material Test N" index, scanned from every Group and
// Operation name already in the document, so generating a second test
// cannot collide names with the first (feat-test-generator.md §7).
int nextTestGridIndex(const Document& doc)
{
    static const QRegularExpression groupPattern(QStringLiteral("^Material Test (\\d+)$"));
    static const QRegularExpression opPattern(
        QStringLiteral("^(?:\\d+\\s*·\\s*)?Test (\\d+)(?:\\s|$)"));
    int maxIndex = 0;
    for (const auto* node : doc.flatten()) {
        if (!node || node->type != LayerTreeNode::Type::Group) continue;
        const QRegularExpressionMatch m = groupPattern.match(node->name);
        if (m.hasMatch()) maxIndex = std::max(maxIndex, m.captured(1).toInt());
    }
    for (const Operation& op : doc.operations) {
        const QRegularExpressionMatch m = opPattern.match(op.name);
        if (m.hasMatch()) maxIndex = std::max(maxIndex, m.captured(1).toInt());
    }
    return maxIndex + 1;
}

// A fresh closed-rectangle shape node for one test cell: unfilled, a
// hairline stroke, same convention as importTracedPaths()'s traced outlines
// (ImageController_Vector.cpp) -- the colour that reads in CAM view is the
// operation's, never the shape's own style.
std::unique_ptr<LayerTreeNode> makeCellRectNode(Document& doc, const VectorPath& ndcPath,
                                                const ShapeData& styleSource,
                                                const QString& name)
{
    ShapeData data;
    data.style = styleSource.style;
    data.metadata.presetId = QStringLiteral("path");
    data.path = ndcPath;
    data.path.localBounds = pathops::toPainterPath(data.path).boundingRect();
    data = shapeutil::normalized(std::move(data));
    if (!shapeutil::hasGeometry(data))
        return {};

    auto layer = std::make_shared<Layer>();
    layer->name = name;
    layer->shapeData = std::make_shared<ShapeData>(data);

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->nameIsAuto = true;
    node->layer = layer;
    node->layer->owner = node.get();
    // A failed raster leaves the geometry intact, same reasoning as
    // makeVectorNode: the CAM job and the Operation Flow card read the path,
    // never the preview sprite.
    ShapeLayerUpdater::rebuildShapeRaster(doc, *node);
    node->layer->resetTransform = node->transform;
    node->layer->hasResetTransform = true;
    return node;
}

// A fresh text node for one burned label, placed directly in millimetres and
// converted to canvas NDC only as the LAST step (Sheet::mmToNdcTransform()),
// so a rotated label (the Y axis title, at -90 degrees) rotates in the
// isotropic mm frame instead of shearing under the sheet's anisotropic
// NDC-per-mm scale. The local-quad-to-canvas shape mirrors
// ImageController::createTextLayer; not called directly because that method
// inserts relative to the active node, turns editing on and emits signals
// per call -- none of which a batch of up to a hundred labels wants.
std::unique_ptr<LayerTreeNode> makeLabelNode(Document& doc, const testgrid::Label& label,
                                             const Sheet& sheet)
{
    // TextLayoutEngine::kPad (text/TextLayoutEngine.hpp) and the cap-height
    // assumption feat-test-generator.md §7 states -- named here because this
    // is the one place outside text/ that has to agree with them.
    constexpr double kTextPadPx = 6.0;
    constexpr double kCapHeightRatio = 0.72;

    const double dpi = doc.resolutionDpi > 0.0 ? doc.resolutionDpi : 96.0;

    auto textData = std::make_shared<TextLayerData>();
    textData->text = label.text;
    textData->flowMode = TextFlowMode::Point;
    textData->align = TextAlign::Left;
    TextSpan span;
    span.start = 0;
    span.end = static_cast<int>(label.text.size());
    span.fontFamily = QStringLiteral("Sans Serif");
    span.fontSize = static_cast<float>(units::mmToPx(label.heightMm / kCapHeightRatio, dpi));
    span.color = QColor(Qt::black);
    textData->spans.push_back(span);
    normalizeParagraphs(*textData);
    textData->dirty = true;

    auto layer = std::make_shared<Layer>();
    layer->name = label.text;
    layer->textData = textData;

    TextRenderer renderer;
    renderer.setEditing(false);
    renderer.render(*textData, layer->cpuImage);
    if (layer->cpuImage.width() <= 1 || layer->cpuImage.height() <= 1)
        return {}; // empty text -- nothing to place

    const double imgWmm = units::pxToMm(layer->cpuImage.width(), dpi);
    const double imgHmm = units::pxToMm(layer->cpuImage.height(), dpi);
    const double padMm = units::pxToMm(kTextPadPx, dpi);

    // Discount the render's own padding so the INK -- not the full sprite --
    // lands exactly on anchorMm per Label::align.
    double leftMm = label.anchorMm.x();
    if (label.align.testFlag(Qt::AlignHCenter))     leftMm -= imgWmm * 0.5;
    else if (label.align.testFlag(Qt::AlignRight))  leftMm -= imgWmm - padMm;
    else                                             leftMm -= padMm; // AlignLeft

    double topMm = label.anchorMm.y();
    if (label.align.testFlag(Qt::AlignVCenter))      topMm -= imgHmm * 0.5;
    else if (label.align.testFlag(Qt::AlignBottom))  topMm -= imgHmm - padMm;
    else                                              topMm -= padMm; // AlignTop

    // Local [-1,1]^2 -> millimetres (Y DOWN), unrotated: the same
    // halfW/halfH-plus-corner-offset shape createTextLayer builds straight
    // into NDC, with mm as the target frame instead.
    QTransform placement;
    placement.setMatrix(imgWmm * 0.5, 0.0, 0.0,
                        0.0, -imgHmm * 0.5, 0.0,
                        leftMm + imgWmm * 0.5, topMm + imgHmm * 0.5, 1.0);
    if (label.rotationDeg != 0.0) {
        // Anchored at its own centre for a rotated title (Qt::AlignHCenter |
        // Qt::AlignVCenter), so this turns the box in place without having
        // to re-derive leftMm/topMm per angle.
        QTransform rotateAboutAnchor;
        rotateAboutAnchor.translate(label.anchorMm.x(), label.anchorMm.y());
        rotateAboutAnchor.rotate(label.rotationDeg);
        rotateAboutAnchor.translate(-label.anchorMm.x(), -label.anchorMm.y());
        placement = placement * rotateAboutAnchor;
    }

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = label.text;
    node->nameIsAuto = true;
    node->layer = layer;
    node->layer->owner = node.get();
    node->transform = placement * sheet.mmToNdcTransform();
    node->layer->resetTransform = node->transform;
    node->layer->hasResetTransform = true;
    return node;
}

} // namespace

// ── Array ───────────────────────────────────────────────────────────────────

bool ImageController::canArraySelection() const
{
    if (!m_doc) return false;
    const auto nodes = selectionRoots(m_doc, /*transformableOnly=*/true);
    if (nodes.empty()) return false;
    return measureCell(*m_doc, nodes, sheetOf(*m_doc)).valid;
}

objarray::Plan ImageController::previewSelectedObjectArray(
    const objarray::Params& params) const
{
    if (!m_doc) return {};
    const Sheet sheet = sheetOf(*m_doc);
    const Cell cell = measureCell(*m_doc,
                                  selectionRoots(m_doc, /*transformableOnly=*/true),
                                  sheet);
    if (!cell.valid) return {};
    return objarray::buildPlan(params, cell.sizeMm,
                               QSizeF(sheet.widthMm, sheet.heightMm),
                               cell.topLeftMm);
}

std::vector<VectorPath> ImageController::objectArrayPreviewPaths(
    const objarray::Params& params) const
{
    std::vector<VectorPath> paths;
    if (!m_doc) return paths;

    const Sheet sheet = sheetOf(*m_doc);
    const Cell cell = measureCell(*m_doc,
                                  selectionRoots(m_doc, /*transformableOnly=*/true),
                                  sheet);
    if (!cell.valid) return paths;

    const objarray::Plan plan = objarray::buildPlan(
        params, cell.sizeMm, QSizeF(sheet.widthMm, sheet.heightMm), cell.topLeftMm);
    // The CELL boxes, not the artwork re-drawn: a selection can hold an image
    // or a text object, neither of which has a contour to transform, and the
    // source itself is already on the canvas in cell 0 — so the box grid reads
    // as "the part is here, the copies go in these slots" for every object
    // type, at the same cost for 20 copies as for 500.
    paths.reserve(plan.parts.size() + 1);
    for (std::size_t i = 1; i < plan.parts.size(); ++i) {
        paths.push_back(ndcQuadPath(
            cell.ndc, partDeltaNdc(sheet, plan.parts[i], cell.centreMm)));
    }

    // A cross at the ring's centre. Without it the radius is a number with
    // nothing on screen to check it against: the parts themselves never pass
    // through the pivot, so "is the centre where I want the hole" is otherwise
    // unanswerable until after the array is applied.
    if (plan.kind == objarray::Kind::Radial && !plan.isEmpty()) {
        const QPointF pivot = sheet.mmToNdc(cell.centreMm + plan.pivotMm);
        // Sized from the part rather than fixed, so it stays legible on a
        // 5 mm inlay and does not swamp a 300 mm panel; the bounds keep it
        // from vanishing on either extreme.
        const double armMm = std::clamp(
            0.25 * std::min(cell.sizeMm.width(), cell.sizeMm.height()), 2.0, 10.0);
        const double armX = armMm * 2.0 / sheet.widthMm;
        const double armY = armMm * 2.0 / sheet.heightMm;
        paths.push_back(ndcLinePath(pivot - QPointF(armX, 0.0),
                                    pivot + QPointF(armX, 0.0)));
        paths.push_back(ndcLinePath(pivot - QPointF(0.0, armY),
                                    pivot + QPointF(0.0, armY)));
    }
    return paths;
}

int ImageController::arraySelectedObjects(const ArrayRequest& request)
{
    if (!m_doc) return 0;

    const auto sources = selectionRoots(m_doc, /*transformableOnly=*/true);
    if (sources.empty()) {
        emit operationBlocked(tr("Select something to array."));
        return 0;
    }

    const Sheet sheet = sheetOf(*m_doc);
    const Cell cell = measureCell(*m_doc, sources, sheet);
    if (!cell.valid) {
        emit operationBlocked(tr("The selection has no size to repeat."));
        return 0;
    }

    const objarray::Plan plan = objarray::buildPlan(
        request.params, cell.sizeMm, QSizeF(sheet.widthMm, sheet.heightMm),
        cell.topLeftMm);
    if (plan.isEmpty()) {
        // Clamped is the only fit that means the sheet ran out; a ring that
        // overflows still places every part (objarray::Fit::Overflows) and so
        // never lands here, which leaves "you asked for one" as the answer.
        emit operationBlocked(
            plan.fit == objarray::Fit::Clamped
                ? tr("There is no room on the sheet for another copy.")
                : tr("An array of one is the document as it already stands."));
        return 0;
    }

    // ── What each copy inherits, indexed BEFORE anything is inserted ────
    // The source's operation memberships across its ENTIRE subtree, verbatim.
    // An object (or group of objects) may belong to several operations at once
    // and which ones is the user's decision, so the helper mirrors the lists
    // and never edits them: three operations in, three out; none in, none out.
    // Building the reverse index once lets collectMirroredMemberships() mirror
    // leaf nodes, plain Groups (whose children hold the memberships —
    // objops::isOperationTarget) and CompoundPaths with per-contour operations
    // alike in O(subtree) time.
    const auto opsByObject = buildObjectToOperationsIndex(m_doc->operations);

    // ONE history entry for what the user asked for as one action: the macro
    // accumulates the tree insert and every membership change below and
    // commits them as a single step, so one Undo takes the whole sheet back
    // out — geometry and assignments together. Two independent lists are being
    // edited (the layer tree and Document::operations) and neither result is
    // meaningful without the other.
    m_history.beginMacro(tr("Array"));
    StructuralEdit edit(m_doc);

    // Each new copy root paired with its source root. Carried as a pair rather
    // than reconstructed by index afterwards: a skipped clone would silently
    // shift an index-based mapping and inscribe copies in the wrong operations,
    // which is the one failure here that would look like success.
    std::vector<std::pair<const LayerTreeNode*, LayerTreeNode*>> created;
    created.reserve(sources.size() * (plan.parts.size() - 1));

    for (std::size_t s = 0; s < sources.size(); ++s) {
        LayerTreeNode* const source = sources[s];
        LayerTreeNode* const parent = source->parent;
        NodeList& dest = siblingsOf(*m_doc, parent);

        // acc(parent) is the part of the accumulated transform the node itself
        // contributes nothing to (transform/NodeReparent.hpp). A displacement
        // D expressed in CANVAS space has to be conjugated into the parent's
        // frame before it can be stored as a local placement:
        //
        //   acc(node) = T_node * acc(parent),  and we want acc(node) * D,
        //   so  T_new = T_node * acc(parent) * D * acc(parent)^-1
        //
        // Both halves are fixed per source, so the inversion happens once here
        // rather than once per copy. A top-level object has an identity parent
        // chain — the common case — and short-circuits to plain D.
        const QTransform parentAcc = source->parentAccumulatedTransform();
        bool parentInvertible = false;
        const QTransform parentInv = parentAcc.inverted(&parentInvertible);
        const bool conjugate = parentInvertible && !parentAcc.isIdentity();

        // Index 0 is the TOP of a sibling list, so inserting at the source's
        // own position puts each copy directly above it — the copies stay next
        // to the part they came from in the Layers panel, and inside the same
        // Layer, so an "all the 3 mm parts" organisation survives an array of
        // twenty. Re-read per source: the previous source's copies have
        // already shifted this list.
        const int at = std::max(0, positionInParent(*m_doc, source));

        for (std::size_t i = 1; i < plan.parts.size(); ++i) {
            auto copy = source->clone(/*preserveName=*/true);
            if (!copy) continue;

            // clone() PRESERVES the id — it is built for snapshots and undo
            // capture, where keeping it is the whole point. A copy is a new
            // object (CAM-ARCHITECTURE.md §C.3), so the subtree's ids are
            // cleared here and minted fresh below. Skipping this would not
            // merely be untidy: the copy would carry the source's id, the
            // explicit inscription below would see it as already a member and
            // do nothing, and the bug would hide behind a correct-looking
            // canvas.
            copy->clearIdsRecursive();
            // The source is part 1, so copies are numbered from 2. Twenty rows
            // reading "Keychain (copy)" say nothing about which is which.
            if (!source->name.isEmpty()) {
                copy->name = tr("%1 %2").arg(source->name).arg(i + 1);
                copy->nameIsAuto = false;
            }

            // The whole selection turns about ONE pivot — the union box's
            // centre — rather than each member about its own, which is what
            // keeps a keychain's artwork inside its outline instead of
            // spinning the two apart.
            const QTransform delta = partDeltaNdc(sheet, plan.parts[i], cell.centreMm);
            const QTransform parentDelta = conjugate
                ? parentAcc * delta * parentInv
                : delta;

            LayerTreeNode* raw = copy.get();
            copy->parent = parent;
            dest.insert(dest.begin() + std::min<int>(at, static_cast<int>(dest.size())),
                        std::move(copy));

            if (raw->layer && raw->layer->shapeData
                && raw->layer->spriteFootprintPx().isEmpty()) {
                // A shape without a raster has no natural base for
                // shapegeom::visualDelta to cancel, so visualDelta falls back
                // to parentAccumulatedTransform() and ignores raw->transform.
                // Move localToCanvas directly so copies do not stack on top of
                // the source.
                raw->layer->shapeData->transform.localToCanvas =
                    raw->layer->shapeData->transform.localToCanvas * parentDelta;
                raw->layer->shapeCache.dirty = true;
            } else {
                // Mode::Store, deliberately, and for a radial array's rotations
                // too. The shape's own ShapeData::transform::localToCanvas stays
                // where it was baked and only node->transform moves — and CAM
                // agrees, because cam::shapeGeometryOf composes exactly this
                // displacement back in through shapegeom::visualDelta, which is a
                // general matrix product and no more troubled by a rotation than
                // by a move. It is also the same formula the renderer draws with,
                // so what is seen and what is cut cannot drift apart.
                //
                // Bake is the other half of that gate and is wrong HERE: it exists
                // to keep an interactively rotated shape's sprite crisp, at the
                // price of re-rasterizing it. One array is up to 2000 copies in a
                // single undo step, and sprites run to 8192x4096 — minutes of
                // rasterizing and gigabytes of QImage to sharpen a preview of
                // geometry that will be cut from the vectors regardless. The copies
                // therefore render through the GPU's resampling of the source
                // sprite, which is marginally softer on screen and identical in
                // the material.
                placement::Policy policy;
                policy.mode = placement::Mode::Store;
                placement::writeNodePlacement(
                    *m_doc, *raw, source->transform * parentDelta, policy);
            }

            created.push_back({source, raw});
        }
    }

    if (created.empty()) {
        m_history.endMacro();
        return 0;
    }

    // Ids are minted after the inserts, in one pass: Document::insertNodeAt is
    // normally the choke point that does this, and a pointer-based insert
    // bypasses it on purpose — a flat index is invalid the moment the first
    // copy lands.
    for (const auto& [srcRoot, dstRoot] : created) {
        std::vector<LayerTreeNode*> pending{dstRoot};
        while (!pending.empty()) {
            LayerTreeNode* n = pending.back();
            pending.pop_back();
            if (n->id == kInvalidObjectId)
                n->id = m_doc->allocateObjectId();
            for (const auto& child : n->children)
                if (child) pending.push_back(child.get());
        }
    }

    // One AssignObjectsCommand per operation, with every new object at once: a
    // source in 3 operations arrayed to 20 parts is 3 commands, not 57.
    std::unordered_map<OperationId, std::vector<ObjectRef>> toAssign;
    std::vector<LayerTreeNode*> keep;
    keep.reserve(created.size() + sources.size());
    for (const auto& [srcRoot, dstRoot] : created) {
        objops::collectMirroredMemberships(*srcRoot, *dstRoot, opsByObject, toAssign);
        keep.push_back(dstRoot);
    }

    // The copies AND the source end up selected: the source is part 1 of the
    // same set, and an array is normally followed by moving or nudging the
    // whole result.
    keep.insert(keep.end(), sources.begin(), sources.end());
    m_history.push(edit.finish(keep, created.front().second, tr("Array")));

    // Walk Document::operations so the commands land in deterministic execution
    // order rather than unordered_map bucket order.
    bool anyMemberships = false;
    for (const Operation& op : m_doc->operations) {
        auto it = toAssign.find(op.id);
        if (it == toAssign.end() || it->second.empty())
            continue;
        auto cmd = std::make_unique<AssignObjectsCommand>(
            m_doc, op.id, std::move(it->second), tr("Assign to Operation"));
        cmd->execute();
        m_history.push(std::move(cmd));
        anyMemberships = true;
    }

    m_history.endMacro();

    // Inserting nodes is a COMPOSITION change; the memberships are a CAM
    // change, and AssignObjectsCommand already bumped camGeneration itself
    // (invariant 4 — bumping compositionGeneration for an assignment would
    // throw away every projection and composite cache for nothing).
    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    if (anyMemberships)
        emit operationsChanged();

    return static_cast<int>(created.size());
}

// ── Test Generator ──────────────────────────────────────────────────────────

testgrid::Plan ImageController::previewTestGrid(const testgrid::Params& params) const
{
    if (!m_doc) return {};
    const Sheet sheet = sheetOf(*m_doc);
    return testgrid::buildPlan(params, QSizeF(sheet.widthMm, sheet.heightMm));
}

std::vector<VectorPath> ImageController::testGridPreviewPaths(const testgrid::Params& params) const
{
    std::vector<VectorPath> paths;
    if (!m_doc) return paths;
    const Sheet sheet = sheetOf(*m_doc);
    if (!sheet.isValid()) return paths;

    const testgrid::Plan plan = testgrid::buildPlan(params, QSizeF(sheet.widthMm, sheet.heightMm));
    if (plan.isEmpty()) return paths;

    const QTransform mmToNdc = sheet.mmToNdcTransform();
    paths.reserve(plan.cells.size() + 1);
    for (const testgrid::Cell& cell : plan.cells)
        paths.push_back(ndcQuadPath(cell.rectMm, mmToNdc));

    // The block's own outer edge too, whenever labels or a title put
    // something outside the cells themselves -- the one way the operator
    // sees, before Apply, that a label is about to run past the sheet.
    if (!plan.labels.empty())
        paths.push_back(ndcQuadPath(plan.boundsMm, mmToNdc));
    return paths;
}

int ImageController::generateTestGrid(const TestGridRequest& request)
{
    if (!m_doc) return 0;

    const Sheet sheet = sheetOf(*m_doc);
    if (!sheet.isValid()) {
        emit operationBlocked(tr("The document has no sized sheet to lay the test out on."));
        return 0;
    }

    // Defensive, like ImageController::createOperation(): the dialog only
    // ever offers a valid pair, but a generated Operation must never carry
    // one isOperationIdentityValid() rejects (invariant 13) -- nor
    // ImageRaster, which would need a raster image per cell (§8).
    const OperationMode cellMode =
        isOperationModeSelectable(request.cellProcess, request.cellMode)
            && request.cellMode != OperationMode::ImageRaster
        ? request.cellMode : defaultOperationMode(request.cellProcess);
    const OperationMode labelMode =
        request.labelMode == OperationMode::Fill || request.labelMode == OperationMode::Line
        ? request.labelMode : OperationMode::Fill;

    if (request.params.x.param == request.params.y.param) {
        emit operationBlocked(
            tr("X and Y axes must vary different parameters."));
        return 0;
    }

    // Interval only moves anything on a mode that paints with spaced lines
    // (feat-test-generator.md §2); Cut and Score are Line-only. Silently
    // ignoring the axis would hand back a column or row of identical cells.
    if (cellMode == OperationMode::Line
        && (request.params.x.param == testgrid::Axis::Interval
            || request.params.y.param == testgrid::Axis::Interval)) {
        emit operationBlocked(
            tr("Interval has no effect in Line mode (used by Cut and Score too) "
               "-- use Fill or Fill Offset, or pick a different axis."));
        return 0;
    }

    const testgrid::Plan plan = testgrid::buildPlan(
        request.params, QSizeF(sheet.widthMm, sheet.heightMm));
    if (plan.isEmpty()) {
        emit operationBlocked(
            plan.fit == testgrid::Fit::TooMany
                ? tr("%1 cells asked for -- the limit is %2.")
                      .arg(plan.requested).arg(testgrid::kMaxTestCells)
                : tr("Set at least one step on each axis."));
        return 0;
    }

    // Every cell's resolved params, checked up front: creating two dozen good
    // cells and silently skipping one that would burn at zero speed would
    // hand back a matrix with a hole in it that reads as a missing recipe
    // rather than a rejected one.
    std::vector<OperationParams> resolvedParams;
    resolvedParams.reserve(plan.cells.size());
    for (const testgrid::Cell& cell : plan.cells) {
        OperationParams cellOpParams = request.baseParams;
        testgrid::applyAxisValue(cellOpParams, request.params.x.param, cell.xValue);
        testgrid::applyAxisValue(cellOpParams, request.params.y.param, cell.yValue);
        if (!(cellOpParams.speedMmPerSec > 0.0)) {
            emit operationBlocked(
                tr("Column %1, row %2 would burn at zero speed.")
                    .arg(cell.col + 1).arg(cell.row + 1));
            return 0;
        }
        cellOpParams.power01 = std::clamp(cellOpParams.power01, 0.0, 1.0);
        cellOpParams.passes = std::clamp(cellOpParams.passes, 1, kMaxPasses);
        resolvedParams.push_back(cellOpParams);
    }
    OperationParams labelOpParams = request.labelParams;
    labelOpParams.power01 = std::clamp(labelOpParams.power01, 0.0, 1.0);
    labelOpParams.passes = std::clamp(labelOpParams.passes, 1, kMaxPasses);
    if (!plan.labels.empty() && !(labelOpParams.speedMmPerSec > 0.0)) {
        emit operationBlocked(tr("The label recipe must burn at a speed greater than zero."));
        return 0;
    }

    const int testIndex = nextTestGridIndex(*m_doc);

    // 0.1 mm hairline, same convention importTracedPaths() draws an unfilled
    // outline with -- the colour that reads in CAM view is the operation's.
    constexpr double kCellHairlineMm = 0.1;
    ShapeData cellStyle;
    cellStyle.style.fillEnabled = false;
    cellStyle.style.strokeEnabled = true;
    cellStyle.style.strokeColor = QColor(0, 0, 0);
    cellStyle.style.strokeWidth = 2.0 * kCellHairlineMm / sheet.widthMm;
    cellStyle.metadata.presetId = QStringLiteral("path");

    // ONE history step, two commands (the tree insert, then the operation
    // list): a Material Test is meaningless half-applied, so one Undo must
    // take the geometry and every operation it created back out together.
    m_history.beginMacro(tr("Material Test"));
    StructuralEdit edit(m_doc);

    auto testGroup = std::make_unique<LayerTreeNode>();
    testGroup->type = LayerTreeNode::Type::Group;
    testGroup->name = tr("Material Test %1").arg(testIndex);
    testGroup->nameIsAuto = true;
    LayerTreeNode* testGroupRaw = testGroup.get();

    auto cellsGroup = std::make_unique<LayerTreeNode>();
    cellsGroup->type = LayerTreeNode::Type::Group;
    cellsGroup->name = tr("Cells");
    cellsGroup->nameIsAuto = true;
    cellsGroup->parent = testGroupRaw;
    LayerTreeNode* cellsGroupRaw = cellsGroup.get();

    const QTransform mmToNdc = sheet.mmToNdcTransform();
    // Grows as each operation below is decided, so a batch of cells sharing
    // one process/mode round-robins the three semantic shades instead of
    // every one of them reading back the same single colour.
    std::vector<Operation> colorScratch = m_doc->operations;
    std::vector<Operation> newCellOps;
    std::vector<LayerTreeNode*> cellNodes;
    newCellOps.reserve(plan.cells.size());
    cellNodes.reserve(plan.cells.size());

    for (std::size_t i = 0; i < plan.cells.size(); ++i) {
        const testgrid::Cell& cell = plan.cells[i];
        // Deterministic and legible on the card -- this is how the operator
        // finds the winning recipe after reading the sheet.
        const QString opName = tr("Test %1 · %2 · %3").arg(testIndex)
            .arg(testgrid::axisValueLabel(request.params.x.param, cell.xValue))
            .arg(testgrid::axisValueLabel(request.params.y.param, cell.yValue));

        auto node = makeCellRectNode(*m_doc, ndcQuadPath(cell.rectMm, mmToNdc), cellStyle, opName);
        if (!node) continue;
        node->parent = cellsGroupRaw;
        LayerTreeNode* raw = node.get();
        cellsGroupRaw->children.push_back(std::move(node));
        cellNodes.push_back(raw);

        Operation op;
        op.id = m_doc->allocateOperationId();
        op.process = request.cellProcess;
        op.mode = cellMode;
        op.name = opName;
        op.params = resolvedParams[i];
        op.materialId = request.materialId;
        op.color = nextOperationSemanticColor(op.process, op.mode, colorScratch);
        colorScratch.push_back(op);
        newCellOps.push_back(std::move(op));
    }
    testGroupRaw->children.push_back(std::move(cellsGroup));

    if (cellNodes.empty()) {
        // Every cell's geometry came back degenerate -- nothing to undo.
        m_history.endMacro();
        return 0;
    }

    // Built, but only pushed into the tree once at least one label node
    // survives -- a Labels group with nothing in it is not a thing.
    Operation labelOp;
    std::vector<LayerTreeNode*> labelNodes;
    if (!plan.labels.empty()) {
        auto labelsGroup = std::make_unique<LayerTreeNode>();
        labelsGroup->type = LayerTreeNode::Type::Group;
        labelsGroup->name = tr("Labels");
        labelsGroup->nameIsAuto = true;
        labelsGroup->parent = testGroupRaw;
        LayerTreeNode* labelsGroupRaw = labelsGroup.get();

        labelNodes.reserve(plan.labels.size());
        for (const testgrid::Label& label : plan.labels) {
            auto node = makeLabelNode(*m_doc, label, sheet);
            if (!node) continue;
            node->parent = labelsGroupRaw;
            LayerTreeNode* raw = node.get();
            labelsGroupRaw->children.push_back(std::move(node));
            labelNodes.push_back(raw);
        }

        if (!labelNodes.empty()) {
            testGroupRaw->children.push_back(std::move(labelsGroup));
            labelOp.id = m_doc->allocateOperationId();
            labelOp.process = OperationProcess::Engrave;
            labelOp.mode = labelMode;
            labelOp.name = tr("Test %1 · Labels").arg(testIndex);
            labelOp.params = labelOpParams;
            labelOp.materialId = request.materialId;
            labelOp.color = nextOperationSemanticColor(labelOp.process, labelOp.mode, colorScratch);
        }
    }

    // In the root, ahead of everything: never inside the active layer, which
    // may be a leaf Layer or a Group with a non-identity transform.
    m_doc->roots.insert(m_doc->roots.begin(), std::move(testGroup));

    // Ids after the insert, in one pass, exactly like arraySelectedObjects():
    // inserting by pointer bypasses Document::insertNodeAt(), which is
    // normally what mints these.
    {
        std::vector<LayerTreeNode*> pending{testGroupRaw};
        while (!pending.empty()) {
            LayerTreeNode* n = pending.back();
            pending.pop_back();
            if (n->id == kInvalidObjectId)
                n->id = m_doc->allocateObjectId();
            for (const auto& child : n->children)
                if (child) pending.push_back(child.get());
        }
    }

    std::vector<Operation> beforeOps = m_doc->operations;
    std::vector<Operation> afterOps = m_doc->operations;
    // Leading sequential number on every generated operation (and matching
    // cell node), so narrow Operation Flow cards tell each recipe apart at a
    // glance without eliding every card to "Test 1 · ...".
    const bool hasLabels = (labelOp.id != kInvalidOperationId);
    const int totalOps = static_cast<int>(newCellOps.size()) + (hasLabels ? 1 : 0);
    const int seqWidth = totalOps >= 100 ? 3 : 2;
    auto seqPrefix = [seqWidth](int seq) {
        return QString::number(seq).rightJustified(seqWidth, QLatin1Char('0'));
    };
    int seq = 1;

    // Labels burn before the cells that follow them, so the Labels operation
    // enters the execution order first (feat-test-generator.md §7) -- the
    // sheet is still at full rigidity when its own recipe runs.
    if (hasLabels) {
        labelOp.name = tr("%1 · %2").arg(seqPrefix(seq++), labelOp.name);
        labelOp.objects.reserve(labelNodes.size());
        for (LayerTreeNode* node : labelNodes)
            labelOp.objects.push_back(ObjectRef{node->id});
        afterOps.push_back(std::move(labelOp));
    }
    for (std::size_t i = 0; i < newCellOps.size(); ++i) {
        const QString numberedName = tr("%1 · %2").arg(seqPrefix(seq++), newCellOps[i].name);
        newCellOps[i].name = numberedName;
        cellNodes[i]->name = numberedName;
        if (cellNodes[i]->layer)
            cellNodes[i]->layer->name = numberedName;
        newCellOps[i].objects.push_back(ObjectRef{cellNodes[i]->id});
        afterOps.push_back(std::move(newCellOps[i]));
    }

    m_history.push(edit.finish({testGroupRaw}, testGroupRaw, tr("Material Test")));
    auto opsCmd = std::make_unique<OperationsStateCommand>(
        m_doc, std::move(beforeOps), std::move(afterOps), tr("Material Test"));
    opsCmd->execute();
    m_history.push(std::move(opsCmd));

    m_history.endMacro();

    // The insert is a COMPOSITION change; OperationsStateCommand already
    // bumped camGeneration on its own (invariant 4).
    ++m_doc->compositionGeneration;
    emit layerChanged(m_doc->activeFlatIndex);
    emit activeLayerChanged(m_doc->activeFlatIndex);
    emit selectionChanged();
    emit imageChanged();
    emit operationsChanged();

    return static_cast<int>(cellNodes.size());
}
