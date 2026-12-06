#define BOOST_TEST_MODULE compound_path
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeRenderer.hpp"
#include "geometry/Contour.hpp"
#include "geometry/Flatten.hpp"
#include "geometry/Offset.hpp"
#include "geometry/PathConvert.hpp"
#include "operations/Operation.hpp"
#include "shape/CompoundFill.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeLayerUpdater.hpp"

#include <QTransform>
#include <algorithm>
#include <string>

// A part whose contours are separate children: GroupRole::CompoundPath, phase
// 4 of the 2026-11 layer/group/path study (§6.13 Alternative C, items 24-27).
//
// The five requirements the representation exists to satisfy, and where each
// is pinned below:
//
//   1. every contour identified on import          -> contour_roles_*
//   2. every contour selectable and manipulable    -> they are real nodes;
//                                                     covered by the model
//                                                     tests in
//                                                     test_layer_hierarchy
//   3. the set grouped, to move the part as one    -> compound_path_is_an_
//                                                     ordinary_selection_group
//   4. each contour assignable to its own operation-> holes_and_outline_can_
//                                                     go_to_different_operations
//   5. the hole interpretation preserved in fills  -> a_compound_path_resolves_
//                                                     to_one_merged_object
//
// And the invariant that makes a part's TWO possible states safe -- one
// compound object, or a CompoundPath group, which is what
// kCompoundSplitLimit's existence implies: separating a part's contours and
// regrouping them must not change a single Toolpath segment. That is
// separating_contours_does_not_change_the_toolpath.
//
// SCOPE: ImageController is not linkable here (OpenGL, Widgets, the async job
// system -- see test_vector_structure.cpp's own note), so the tree is built
// directly and the controller's splitting is reproduced with the same
// pathops/geometry calls it makes. What is driven for real is the part that
// matters: cam::resolveJobSnapshot and cam::buildToolpath.

namespace {

Document makeDocument()
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 254.0;   // 10 px/mm, so a document pixel is 0.1 mm
    return doc;
}

// A square in canvas NDC, centred, `halfSize` in NDC half-extents.
// `positive` selects the winding, which is the axis the kerf defect used to
// turn on.
void appendSquare(VectorPath& path, double halfSize, bool positive)
{
    std::vector<QPointF> corners = {
        {-halfSize, -halfSize}, {halfSize, -halfSize},
        {halfSize, halfSize}, {-halfSize, halfSize},
    };
    if (!positive)
        std::reverse(corners.begin(), corners.end());
    path.commands.push_back({PathCommandType::MoveTo, corners[0], {}, {}});
    for (std::size_t i = 1; i < corners.size(); ++i)
        path.commands.push_back({PathCommandType::LineTo, corners[i], {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
}

// A ring: a 0.8-NDC outline with a 0.4-NDC hole, as ONE compound path.
VectorPath ringPath(bool holePositive = false)
{
    VectorPath path;
    appendSquare(path, 0.8, /*positive=*/true);
    appendSquare(path, 0.4, holePositive);
    path.nodeTypes.resize(path.commands.size(), PathNodeType::Corner);
    path.fillRule = Qt::OddEvenFill;
    pathops::refreshClosedFlag(path);
    path.localBounds = pathops::toPainterPath(path).boundingRect();
    return path;
}

// A baked shape-layer node: the raster is rendered against `doc` and
// node->transform is the matching natural base, which is the resting state
// every shape layer is in (ShapeLayerUpdater::rebuildShapeRaster).
std::unique_ptr<LayerTreeNode> makeShapeNode(Document& doc, const VectorPath& ndcPath,
                                             const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->shapeData = std::make_shared<ShapeData>();
    node->layer->shapeData->path = ndcPath;
    node->layer->shapeData->transform.localToCanvas = QTransform();
    node->layer->shapeData->style.fillEnabled = true;
    node->layer->shapeData->style.strokeEnabled = false;
    node->layer->shapeData->style.strokeWidth = 0.0;

    QImage rendered = ShapeRenderer::render(*node->layer->shapeData, doc.size);
    BOOST_REQUIRE(!rendered.isNull());
    node->layer->cpuImage = rendered.convertToFormat(QImage::Format_RGBA8888);
    node->transform = ShapeLayerUpdater::rasterTransformForShape(
        *node->layer->shapeData, node->layer->spriteFootprintPx(), doc.size);
    return node;
}

LayerTreeNode* adopt(Document& doc, LayerTreeNode* parent,
                     std::unique_ptr<LayerTreeNode> child)
{
    LayerTreeNode* raw = child.get();
    raw->parent = parent;
    raw->id = doc.allocateObjectId();
    (parent ? parent->children : doc.roots).push_back(std::move(child));
    return raw;
}

// The part as ONE compound object -- the state a file over
// kCompoundSplitLimit stays in, and the state every import produced before
// phase 4.
LayerTreeNode* buildWholePart(Document& doc, bool holePositive = false)
{
    return adopt(doc, nullptr,
                 makeShapeNode(doc, ringPath(holePositive), QStringLiteral("Part")));
}

// The same part as a CompoundPath group, built the way
// ImageController::makeCompoundPathGroup does: contours separated with
// pathops::breakApart, roles derived from the WHOLE part's geometry, children
// in subpath order.
LayerTreeNode* buildSeparatedPart(Document& doc, bool holePositive = false)
{
    const VectorPath whole = ringPath(holePositive);
    const std::vector<VectorPath> pieces = pathops::breakApart(whole);
    BOOST_REQUIRE_EQUAL(pieces.size(), 2u);

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->groupRole = LayerTreeNode::GroupRole::CompoundPath;
    group->name = QStringLiteral("Part");
    LayerTreeNode* raw = adopt(doc, nullptr, std::move(group));

    // The roles the controller derives: over the whole part, in work-space µm,
    // which is the same derivation cam::resolveJobSnapshot performs for the
    // unsplit object -- that agreement is what the equivalence rests on.
    const geometry::Path flattened = geometry::flattenCurves(
        geometry::convertVectorPath(whole, QTransform(), doc.size, doc.resolutionDpi), 50);
    const auto roles = geometry::deriveContourRoles(flattened, /*evenOdd=*/true);
    BOOST_REQUIRE_EQUAL(roles.size(), 2u);

    for (std::size_t i = 0; i < pieces.size(); ++i) {
        VectorPath piece = pieces[i];
        piece.fillRule = whole.fillRule;
        auto child = makeShapeNode(doc, piece,
                                   roles[i] == geometry::ContourRole::Hole
                                       ? QStringLiteral("Hole")
                                       : QStringLiteral("Contour"));
        child->contourRole = roles[i];
        adopt(doc, raw, std::move(child));
    }
    return raw;
}

OperationId addCutOperation(Document& doc, const std::vector<ObjectId>& objects,
                            double kerfMm = 0.0)
{
    Operation op;
    op.id = static_cast<OperationId>(doc.operations.size() + 1);
    op.process = OperationProcess::Cut;
    op.enabled = true;
    op.params.kerfMm = kerfMm;
    for (ObjectId id : objects)
        op.objects.push_back(ObjectRef{id});
    doc.operations.push_back(op);
    return op.id;
}

// Every segment of a toolpath, as comparable text. Group index and pass are
// included deliberately: "not a single segment changes" is a statement about
// the emitted cut, and which group a segment belongs to is what decides
// lead-ins, ordering and inner-first. Text rather than a tuple so a mismatch
// prints the two segments instead of "false".
std::vector<std::string> segmentsOf(const cam::Toolpath& toolpath)
{
    std::vector<std::string> out;
    for (const cam::SegmentRecord& record : toolpath.segments) {
        const auto* line = std::get_if<cam::LineSeg>(&record.geom);
        if (!line) continue;
        out.push_back("g" + std::to_string(record.groupIndex)
                      + " p" + std::to_string(record.passIndex)
                      + " (" + std::to_string(line->a.x) + "," + std::to_string(line->a.y)
                      + ")->(" + std::to_string(line->b.x) + "," + std::to_string(line->b.y) + ")");
    }
    return out;
}

const cam::JobObjectSnapshot* onlyObject(const cam::JobSnapshot& snapshot)
{
    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 1u);
    const auto& objects = snapshot.operations.front().objects;
    BOOST_REQUIRE_EQUAL(objects.size(), 1u);
    return &objects.front();
}

units::Micron smallestLoopWidth(const geometry::Path& path)
{
    units::Micron smallest = 0;
    for (const auto& range : path.subpaths()) {
        geometry::RectUm bounds;
        for (std::size_t i = range.begin; i < range.end; ++i) {
            const auto& command = path.commands()[i];
            if (command.type != geometry::PathElementType::MoveTo
                && command.type != geometry::PathElementType::LineTo)
                continue;
            const auto vertex = geometry::RectUm::fromPoints(command.point, command.point);
            bounds = bounds.isEmpty() ? vertex : bounds.united(vertex);
        }
        if (bounds.isEmpty()) continue;
        if (smallest == 0 || bounds.width() < smallest) smallest = bounds.width();
    }
    return smallest;
}

} // namespace

// ── Requirement 5 / item 24: the part stays one even-odd unit ──────────────

// A CompoundPath group resolves to ONE JobObjectSnapshot carrying every
// contour, not one per child.
//
// This is the requirement that decided the whole representation. cam_lib's
// even-odd unit is the object -- generateHatch's own comment says every closed
// subpath of the OBJECT shares one even-odd test -- so emitting a snapshot per
// contour would hatch each hole as its own disc instead of hatching the ring.
BOOST_AUTO_TEST_CASE(a_compound_path_resolves_to_one_merged_object)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);
    addCutOperation(doc, {part->id});

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    const cam::JobObjectSnapshot* object = onlyObject(snapshot);

    // Both contours, in one object, attributed to the GROUP.
    BOOST_TEST(object->sourceObject == part->id);
    BOOST_TEST(object->path.subpaths().size() == 2u);
    BOOST_TEST(snapshot.unresolvedObjects.empty());

    // The negative control: a plain Group over the same children emits one
    // object per contour, which is what loses the hole.
    part->groupRole = LayerTreeNode::GroupRole::Group;
    const cam::JobSnapshot plain = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(plain.operations.size(), 1u);
    BOOST_TEST(plain.operations.front().objects.size() == 2u);
}

// The merged object carries one contour role per subpath, in subpath order --
// what kerf indexes against.
BOOST_AUTO_TEST_CASE(the_merged_object_carries_a_role_per_contour)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);
    addCutOperation(doc, {part->id});

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    const cam::JobObjectSnapshot* object = onlyObject(snapshot);

    BOOST_REQUIRE_EQUAL(object->contourRoles.size(), 2u);
    BOOST_TEST((object->contourRoles[0] == geometry::ContourRole::Outer));
    BOOST_TEST((object->contourRoles[1] == geometry::ContourRole::Hole));
}

// An UNSPLIT compound object derives the same roles from its own geometry, so
// the two states of a part agree before kerf ever runs.
BOOST_AUTO_TEST_CASE(an_unsplit_compound_object_derives_the_same_roles)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildWholePart(doc);
    addCutOperation(doc, {part->id});

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    const cam::JobObjectSnapshot* object = onlyObject(snapshot);

    BOOST_REQUIRE_EQUAL(object->contourRoles.size(), 2u);
    BOOST_TEST((object->contourRoles[0] == geometry::ContourRole::Outer));
    BOOST_TEST((object->contourRoles[1] == geometry::ContourRole::Hole));
}

// ── The equivalence invariant ──────────────────────────────────────────────

// Separating a part's contours and regrouping them does not change a single
// Toolpath segment.
//
// This is what makes kCompoundSplitLimit safe to have at all: above the
// ceiling a part stays one object, below it the part is a CompoundPath group,
// and a user must not be able to tell from the cut which side of the ceiling
// their file fell on.
BOOST_AUTO_TEST_CASE(separating_contours_does_not_change_the_toolpath)
{
    Document whole = makeDocument();
    addCutOperation(whole, {buildWholePart(whole)->id}, /*kerfMm=*/0.2);

    Document separated = makeDocument();
    addCutOperation(separated, {buildSeparatedPart(separated)->id}, /*kerfMm=*/0.2);

    const cam::Toolpath a = cam::buildToolpath(cam::resolveJobSnapshot(whole));
    const cam::Toolpath b = cam::buildToolpath(cam::resolveJobSnapshot(separated));

    BOOST_TEST(a.groups.size() == b.groups.size());
    const auto segmentsA = segmentsOf(a);
    const auto segmentsB = segmentsOf(b);
    BOOST_REQUIRE_EQUAL(segmentsA.size(), segmentsB.size());
    BOOST_TEST(segmentsA == segmentsB, boost::test_tools::per_element());
}

// ── Requirement 4 / per-contour operations ─────────────────────────────────

// The holes in one operation and the outline in another: two operations, each
// with its own settings, each resolving to the contour it was given. This is
// what ObjectRef could not express before the contours were real nodes.
BOOST_AUTO_TEST_CASE(holes_and_outline_can_go_to_different_operations)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);
    BOOST_REQUIRE_EQUAL(part->children.size(), 2u);
    LayerTreeNode* outline = part->children[0].get();
    LayerTreeNode* hole = part->children[1].get();

    // Deliberately holes first, as a real job would order it: inner before
    // outer, so the part is not freed before its holes are cut.
    addCutOperation(doc, {hole->id}, /*kerfMm=*/0.2);
    addCutOperation(doc, {outline->id}, /*kerfMm=*/0.4);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 2u);
    BOOST_TEST(snapshot.unresolvedObjects.empty());

    // Each operation got exactly its own contour...
    BOOST_REQUIRE_EQUAL(snapshot.operations[0].objects.size(), 1u);
    BOOST_REQUIRE_EQUAL(snapshot.operations[1].objects.size(), 1u);
    BOOST_TEST(snapshot.operations[0].objects[0].sourceObject == hole->id);
    BOOST_TEST(snapshot.operations[1].objects[0].sourceObject == outline->id);
    // ...with its own settings, in the Operation Flow's order.
    BOOST_TEST(snapshot.operations[0].params.kerfMm == 0.2);
    BOOST_TEST(snapshot.operations[1].params.kerfMm == 0.4);

    // And this is the case the STORED role exists for: the hole is alone in
    // its operation, with no outline left to be inside of, so the role could
    // not have been re-derived here.
    BOOST_REQUIRE_EQUAL(snapshot.operations[0].objects[0].contourRoles.size(), 1u);
    BOOST_TEST((snapshot.operations[0].objects[0].contourRoles[0]
                == geometry::ContourRole::Hole));
    BOOST_TEST((snapshot.operations[1].objects[0].contourRoles[0]
                == geometry::ContourRole::Outer));
}

// A hole cut on its own still SHRINKS. Without the stored role it would be
// read as a lone outer contour and grown -- the defect, surviving the fix in
// exactly the place the fix was for.
BOOST_AUTO_TEST_CASE(a_hole_cut_alone_is_still_compensated_inward)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);
    LayerTreeNode* hole = part->children[1].get();
    BOOST_REQUIRE(hole->contourRole == geometry::ContourRole::Hole);
    addCutOperation(doc, {hole->id}, /*kerfMm=*/0.2);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    const units::Micron drawn = smallestLoopWidth(onlyObject(snapshot)->path);

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    geometry::Path cut;
    for (const cam::SegmentRecord& record : toolpath.segments) {
        if (const auto* line = std::get_if<cam::LineSeg>(&record.geom)) {
            if (cut.isEmpty()) cut.moveTo(line->a);
            cut.lineTo(line->b);
        }
    }
    // A 0.2 mm kerf moves each edge 0.1 mm = 100 µm inward, so the cut loop
    // is 200 µm narrower than the drawn hole.
    BOOST_TEST(smallestLoopWidth(cut) == drawn - 200);

    // The negative control: the pre-fix policy, one Outward for every closed
    // contour, grows it instead -- 200 µm the wrong way, which is 400 µm on
    // the finished diameter.
    const geometry::Path grown = geometry::offsetPath(
        onlyObject(snapshot)->path, 100, geometry::OffsetDirection::Outward);
    BOOST_TEST(smallestLoopWidth(grown) == drawn + 200);
}

// ── Requirement 3 / selection ──────────────────────────────────────────────

// A CompoundPath is an ordinary selection group: a click takes the whole part
// (so it moves as one) and you descend into it to reach a contour (so a hole
// is addressable). Spelled out because it is the one behaviour that is
// correct by NOT being special-cased, which is easy to break by adding a
// case.
BOOST_AUTO_TEST_CASE(compound_path_is_an_ordinary_selection_group)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);

    BOOST_TEST(part->isCompoundPath());
    BOOST_TEST(part->isSelectionContainer());      // descend into it
    BOOST_TEST(!part->isSelectionTransparent());   // a click takes the part
    BOOST_TEST(part->canTransform());              // move it as one

    BOOST_TEST(part->children[0]->isCompoundContour());
    BOOST_TEST(part->children[1]->isCompoundContour());
    // A loose object is not a contour of anything, so its role means nothing.
    LayerTreeNode* loose = buildWholePart(doc);
    BOOST_TEST(!loose->isCompoundContour());
}

// ── Preview: the fill belongs to the part (stage C.2) ──────────────────────

// The hole stays a hole: the fill is one path over every contour, read with
// the part's fill rule, so the ring is painted and the hole is not.
BOOST_AUTO_TEST_CASE(the_parts_fill_leaves_its_holes_empty)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);

    const compoundfill::Paint paint = compoundfill::paintOf(*part);
    BOOST_TEST(paint.enabled);
    BOOST_TEST((paint.fillRule == Qt::OddEvenFill));

    const QPainterPath merged = compoundfill::mergedNdcPath(*part, doc.size);
    BOOST_TEST(merged.contains(QPointF(0.6, 0.0)));    // the ring
    BOOST_TEST(!merged.contains(QPointF(0.0, 0.0)));   // the hole
}

// The preview analogue of the toolpath equivalence invariant: a part's two
// states must paint the same pixels.
BOOST_AUTO_TEST_CASE(separating_contours_does_not_change_the_fill)
{
    Document doc = makeDocument();
    LayerTreeNode* whole = buildWholePart(doc);
    LayerTreeNode* separated = buildSeparatedPart(doc);

    const QPainterPath mergedFill = compoundfill::mergedNdcPath(*separated, doc.size);
    const QPainterPath wholeFill = compoundfill::contourNdcPath(*whole, doc.size);

    BOOST_TEST(mergedFill.elementCount() == wholeFill.elementCount());
    BOOST_TEST((mergedFill.boundingRect() == wholeFill.boundingRect()));
    for (const QPointF probe : {QPointF(0.6, 0.0), QPointF(0.0, 0.0), QPointF(0.9, 0.9)})
        BOOST_TEST((mergedFill.contains(probe) == wholeFill.contains(probe)));
}

// The outline carries the part's paint, so toggling a hole's fill does
// nothing -- which is what a hole means.
BOOST_AUTO_TEST_CASE(the_outline_carries_the_parts_paint)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);

    LayerTreeNode* outline = nullptr;
    LayerTreeNode* hole = nullptr;
    for (const auto& child : part->children) {
        if (child->contourRole == geometry::ContourRole::Hole) hole = child.get();
        else outline = child.get();
    }
    BOOST_REQUIRE(outline != nullptr);
    BOOST_REQUIRE(hole != nullptr);

    hole->layer->shapeData->style.fillEnabled = false;
    BOOST_TEST(compoundfill::paintOf(*part).enabled);

    outline->layer->shapeData->style.fillEnabled = false;
    BOOST_TEST(!compoundfill::paintOf(*part).enabled);
}

// A hidden contour reopens the shape it was closing, and the cache key is what
// tells the GPU sprite to follow.
BOOST_AUTO_TEST_CASE(hiding_a_contour_changes_the_fill_and_its_key)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);
    const quint64 before = compoundfill::structureKey(*part);

    for (const auto& child : part->children) {
        if (child->contourRole == geometry::ContourRole::Hole)
            child->visible = false;
    }

    BOOST_TEST(compoundfill::structureKey(*part) != before);
    BOOST_TEST(compoundfill::mergedNdcPath(*part, doc.size).contains(QPointF(0.0, 0.0)));
}

// ── De-duplication ─────────────────────────────────────────────────────────

// A part and one of its own contours referenced by the SAME operation must
// not burn that contour twice. The part is emitted whole -- a part's geometry
// is not decomposable, and dropping a contour from it would cut a part with a
// hole missing -- and the contour's own reference is then absorbed.
BOOST_AUTO_TEST_CASE(a_part_and_its_own_contour_in_one_operation_burn_once)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);
    LayerTreeNode* hole = part->children[1].get();
    addCutOperation(doc, {part->id, hole->id});

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 1u);
    BOOST_TEST(snapshot.operations.front().objects.size() == 1u);
    BOOST_TEST(snapshot.operations.front().objects.front().path.subpaths().size() == 2u);
    // The absorbed reference is reported, so the Operation Flow can show the
    // conflict rather than hiding it.
    BOOST_TEST(snapshot.unresolvedObjects.size() == 1u);
}

// A Raster operation reads pixels, so a CompoundPath stays a plain container
// there: merged vector geometry is of no use to a raster payload.
BOOST_AUTO_TEST_CASE(a_raster_operation_treats_a_compound_path_as_a_container)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);

    Operation op;
    op.id = 1;
    op.process = OperationProcess::Engrave;
    op.mode = OperationMode::ImageRaster;
    op.enabled = true;
    op.objects.push_back(ObjectRef{part->id});
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 1u);
    // One raster payload per contour child, as for any other group.
    BOOST_TEST(snapshot.operations.front().objects.size() == 2u);
    for (const auto& object : snapshot.operations.front().objects)
        BOOST_TEST(object.raster.has_value());
}

// ── Undo safety ────────────────────────────────────────────────────────────

// shallowClone() is what every history snapshot is made of, so a role that
// did not survive it would be silently reverted by the first undo -- and the
// geometry would stay, so the part would cut wrong with nothing to see.
BOOST_AUTO_TEST_CASE(clone_preserves_the_group_and_contour_roles)
{
    Document doc = makeDocument();
    LayerTreeNode* part = buildSeparatedPart(doc);

    const std::unique_ptr<LayerTreeNode> clone = part->shallowClone();
    BOOST_REQUIRE(clone != nullptr);
    BOOST_TEST(clone->isCompoundPath());
    BOOST_REQUIRE_EQUAL(clone->children.size(), part->children.size());
    for (std::size_t i = 0; i < clone->children.size(); ++i) {
        BOOST_TEST((clone->children[i]->contourRole == part->children[i]->contourRole));
    }
}
