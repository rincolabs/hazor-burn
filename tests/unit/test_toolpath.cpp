#define BOOST_TEST_MODULE toolpath
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"

#include <variant>
#include <vector>

namespace {

// A 10x10mm square, as a shape layer would store it: local unit-square
// commands plus a localToCanvas transform that places it on the canvas.
// Mirrors ShapePresetFactory::createRectangle()'s command shape (MoveTo +
// 3 LineTo + ClosePath) without depending on src/shape/.
LayerTreeNode* addSquareLayer(Document& doc, double dpi)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();

    auto shapeData = std::make_shared<ShapeData>();
    VectorPath& path = shapeData->path;
    path.commands.push_back({PathCommandType::MoveTo, {0, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 1}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {0, 1}, {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
    path.closed = true;

    // Identity localToCanvas: the unit square spans the WHOLE canvas NDC
    // [-1,1]^2, i.e. the whole document. Keeps the expected work-space
    // bounds trivial to state (0,0) to (docWidthMm, docHeightMm) without
    // reproducing ShapePresetFactory's placement math here.
    shapeData->transform.localToCanvas = QTransform(2, 0, 0, -2, -1, 1);
    node->layer->shapeData = shapeData;

    auto* raw = node.get();
    doc.insertNodeAt(-1, std::move(node));
    doc.resolutionDpi = dpi;
    return raw;
}

// Puts a square layer into the state the app always leaves a shape layer
// in: a baked raster plus node->transform == that raster's NATURAL
// placement (ShapeLayerUpdater::rasterTransformForShape — half-extents
// raster/document, centred on the shape's own canvas-NDC bounds). 1011px
// because ShapeRenderer pads the shape's NDC bounds by strokeWidth/2 + 0.01
// before rasterizing and this square spans the whole 1000px canvas; the
// exact figure is irrelevant to the assertions, what matters is that
// cpuImage and node->transform agree, which is what the app guarantees.
// Returns that natural base so a test can displace the layer from it.
QTransform restSquareLayer(LayerTreeNode* node, const Document& doc)
{
    node->layer->cpuImage = QImage(1011, 1011, QImage::Format_RGBA8888);
    QTransform base;
    base.setMatrix(1011.0 / doc.size.width(), 0.0, 0.0,
                   0.0, 1011.0 / doc.size.height(), 0.0,
                   0.0, 0.0, 1.0); // the square is centred on the canvas
    node->transform = base;
    return base;
}

// A compound shape layer: one CLOSED square outline plus one OPEN line, in a
// single VectorPath — exactly what Combine produces from a cut outline and an
// engraving stroke, and what Break Apart reverses.
LayerTreeNode* addMixedCompoundLayer(Document& doc, double dpi)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();

    auto shapeData = std::make_shared<ShapeData>();
    VectorPath& path = shapeData->path;
    // Subpath 1: closed square.
    path.commands.push_back({PathCommandType::MoveTo, {0, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 1}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {0, 1}, {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
    // Subpath 2: open two-point line, NO ClosePath.
    path.commands.push_back({PathCommandType::MoveTo, {0.2, 0.5}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {0.8, 0.5}, {}, {}});
    // The aggregate flag can only say one thing about the whole path, and for
    // a path with any closed contour it says "closed".
    path.closed = true;

    shapeData->transform.localToCanvas = QTransform(2, 0, 0, -2, -1, 1);
    node->layer->shapeData = shapeData;

    auto* raw = node.get();
    doc.insertNodeAt(-1, std::move(node));
    doc.resolutionDpi = dpi;
    return raw;
}

} // namespace

BOOST_AUTO_TEST_CASE(resolve_skips_disabled_and_objectless_operations)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    addSquareLayer(doc, 96.0);

    Operation disabled;
    disabled.id = doc.allocateOperationId();
    disabled.enabled = false;
    disabled.objects.push_back(ObjectRef{doc.nodeAt(0)->id});
    doc.operations.push_back(disabled);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_TEST(snapshot.operations.empty());
}

BOOST_AUTO_TEST_CASE(resolve_and_build_produce_one_closed_group_per_shape)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.physicalSizeMm = QSizeF(264.583, 264.583); // 1000px at 96dpi, for reference only
    auto* node = addSquareLayer(doc, 96.0);

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.passes = 1;
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_TEST(snapshot.operations.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects[0].closed);

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    BOOST_TEST(toolpath.groups.size() == 1u);
    BOOST_TEST(toolpath.groups[0].closed);
    // MoveTo + 3 LineTo + ClosePath => 4 line segments: 3 from the LineTos
    // (MoveTo contributes none) plus the closing edge back to the start.
    BOOST_TEST(toolpath.segments.size() == 4u);
    BOOST_TEST(!toolpath.bounds.isEmpty());
}

BOOST_AUTO_TEST_CASE(pass_accounting_multiplies_segment_count)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);

    Operation op;
    op.id = doc.allocateOperationId();
    op.params.passes = 3;
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_TEST(toolpath.groups.size() == 1u);
    BOOST_TEST(toolpath.groups[0].passes == 3);
    BOOST_TEST(toolpath.segments.size() == 12u); // 4 segments/pass x 3 passes

    int countPerPass[3] = {0, 0, 0};
    for (const auto& seg : toolpath.segments) {
        BOOST_TEST(seg.passIndex < 3);
        ++countPerPass[seg.passIndex];
    }
    for (int count : countPerPass)
        BOOST_TEST(count == 4);
}

// The two halves of a shape layer's placement, and why exactly one
// formula covers both. `localToCanvas` holds where the shape was last
// BAKED; `node->transform` holds the raster's natural placement plus
// whatever the user has moved it by since. ShapeVectorRenderer::
// renderSprite() draws `localToCanvas * (naturalBase^-1 *
// accumulatedTransform())`, and resolveJobSnapshot() must match it — this
// case pins the resting half: a node->transform that IS the natural base
// is a no-op, never a second application of a placement localToCanvas
// already carries (placement::writeNodePlacement with Mode::Bake).
BOOST_AUTO_TEST_CASE(baked_node_transform_is_not_reapplied)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);
    restSquareLayer(node, doc);

    Operation op;
    op.id = doc.allocateOperationId();
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_TEST(toolpath.segments.size() == 4u);
    // The whole 1000x1000px canvas at 96dpi — the natural base, though far
    // from identity (1.011 scale), displaced nothing.
    const units::Micron expectedSide = units::pxToUm(1000.0, 96.0);
    BOOST_TEST(toolpath.bounds.width() == expectedSide);
    BOOST_TEST(toolpath.bounds.height() == expectedSide);
    BOOST_TEST(toolpath.bounds.left == 0);
}

// ...and the moving half, which is the bug the user hit on screen: the
// overlay stayed where the shape used to be. A pure MOVE is the one
// transform CanvasView does NOT bake into localToCanvas (it keeps the
// raster and only writes node->transform, CanvasView.cpp's transform
// commit), so a CAM pipeline that skips node->transform never sees the
// displacement at all and plans the cut at the old position.
BOOST_AUTO_TEST_CASE(pure_move_of_shape_layer_moves_the_toolpath)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);
    const QTransform base = restSquareLayer(node, doc);

    // 0.2 in canvas NDC = a tenth of the canvas = +100px, right and down.
    QTransform move;
    move.translate(0.2, -0.2); // NDC y is up, document y is down
    node->transform = base * move;

    Operation op;
    op.id = doc.allocateOperationId();
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_TEST(toolpath.segments.size() == 4u);

    const units::Micron expectedSide = units::pxToUm(1000.0, 96.0);
    const units::Micron expectedShift = units::pxToUm(100.0, 96.0);
    // Same square, shifted — not resized, not left behind. Tolerance of 1
    // micron for the same reason parent_group_transform_still_applies below
    // needs one: pxToUm() rounds each side independently (§Units.hpp), so a
    // translated side can land a unit away from the untranslated one.
    BOOST_TEST(std::abs(toolpath.bounds.width() - expectedSide) <= 1);
    BOOST_TEST(std::abs(toolpath.bounds.height() - expectedSide) <= 1);
    BOOST_TEST(std::abs(toolpath.bounds.left - expectedShift) <= 1);
    BOOST_TEST(std::abs(toolpath.bounds.top - expectedShift) <= 1);
}

// A parent GROUP's transform is a real placement overlay (unlike a shape
// node's own, see above) and must still compose with localToCanvas —
// LayerTreeNode::parentAccumulatedTransform() walks parents only, so this
// pins that the walk itself, not just the "skip this node" part, is correct.
BOOST_AUTO_TEST_CASE(parent_group_transform_still_applies)
{
    Document doc;
    doc.size = QSize(1000, 1000);

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->transform = QTransform().scale(0.5, 1.0); // halves width in NDC space

    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    auto shapeData = std::make_shared<ShapeData>();
    VectorPath& path = shapeData->path;
    path.commands.push_back({PathCommandType::MoveTo, {0, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 0}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {1, 1}, {}, {}});
    path.commands.push_back({PathCommandType::LineTo, {0, 1}, {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
    path.closed = true;
    shapeData->transform.localToCanvas = QTransform(2, 0, 0, -2, -1, 1);
    node->layer->shapeData = shapeData;
    node->parent = group.get();
    group->children.push_back(std::move(node));

    doc.insertNodeAt(-1, std::move(group));
    doc.resolutionDpi = 96.0;
    LayerTreeNode* childNode = doc.nodeAt(0)->children[0].get();

    Operation op;
    op.id = doc.allocateOperationId();
    op.objects.push_back(ObjectRef{childNode->id});
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_TEST(toolpath.segments.size() == 4u);
    const units::Micron expectedSide = units::pxToUm(1000.0, 96.0);
    BOOST_TEST(toolpath.bounds.height() == expectedSide); // untouched axis
    // The group's scale(0.5, 1) halved the square's width in NDC space, so
    // its bounds no longer span the full canvas width. Tolerance of 1
    // micron: pxToUm() rounds each side independently (§Units.hpp), so
    // halving before vs. after that rounding can differ by a unit.
    BOOST_TEST(std::abs(toolpath.bounds.width() - expectedSide / 2) <= 1);
}

BOOST_AUTO_TEST_CASE(dangling_object_reference_is_skipped_not_fatal)
{
    Document doc;
    doc.size = QSize(1000, 1000);

    Operation op;
    op.id = doc.allocateOperationId();
    op.objects.push_back(ObjectRef{999999}); // never inserted
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc);
    BOOST_TEST(snapshot.operations.size() == 1u);
    BOOST_TEST(snapshot.operations[0].objects.empty());

    const cam::Toolpath toolpath = cam::buildToolpath(snapshot);
    BOOST_TEST(toolpath.segments.empty());
    BOOST_TEST(toolpath.groups.empty());
}

// A compound path whose subpaths disagree about closure must not have the
// aggregate flag forced onto all of them. Before the per-subpath rule, the
// open subpath inherited obj.closed == true and the builder emitted a closing
// edge back to its start — a cut line the user never drew, which a laser
// would happily burn into the material.
BOOST_AUTO_TEST_CASE(compound_path_keeps_open_and_closed_subpaths_apart)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addMixedCompoundLayer(doc, 96.0);

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.passes = 1;
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));

    BOOST_TEST_REQUIRE(toolpath.groups.size() == 2u);
    BOOST_TEST(toolpath.groups[0].closed);    // the square
    BOOST_TEST(!toolpath.groups[1].closed);   // the line

    // 4 segments for the square (3 LineTo + the closing edge) and exactly 1
    // for the line — not 2, which is what an unwanted closing edge would add.
    BOOST_TEST(toolpath.segments.size() == 5u);
}

// The aggregate flag still decides for geometry that states closure nowhere
// else, so a path authored closed without ever emitting a ClosePath command
// keeps cutting a closed contour.
BOOST_AUTO_TEST_CASE(authored_closed_flag_applies_when_no_close_command_exists)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);
    VectorPath& path = node->layer->shapeData->path;
    path.commands.pop_back();   // drop the ClosePath, keep path.closed == true
    BOOST_TEST_REQUIRE(path.closed);

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.params.passes = 1;
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    BOOST_TEST_REQUIRE(toolpath.groups.size() == 1u);
    BOOST_TEST(toolpath.groups[0].closed);
    BOOST_TEST(toolpath.segments.size() == 4u);
}

// ----------------------------------------- the Line-mode contour treatments

namespace {

// Counts the IR's dwells, which is what a start/end pause becomes.
std::vector<const cam::DwellSeg*> dwellsOf(const cam::Toolpath& toolpath)
{
    std::vector<const cam::DwellSeg*> out;
    for (const cam::SegmentRecord& rec : toolpath.segments)
        if (const auto* d = std::get_if<cam::DwellSeg>(&rec.geom)) out.push_back(d);
    return out;
}

Operation lineOperation(Document& doc, LayerTreeNode* node)
{
    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Cut;
    op.objects.push_back(ObjectRef{node->id});
    return op;
}

} // namespace

// A start pause brackets the contour's FIRST point and an end pause its last,
// once per pass. DwellSeg already existed in the IR, so the backend's dwell
// command and Estimate's millisecond accounting needed no new concept.
BOOST_AUTO_TEST_CASE(pauses_become_dwells_at_the_contour_ends)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);

    Operation op = lineOperation(doc, node);
    op.params.passes = 2;
    op.params.startPauseMs = 250.0;
    op.params.endPauseMs = 100.0;
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    const auto dwells = dwellsOf(toolpath);
    BOOST_TEST_REQUIRE(dwells.size() == 4u); // one pair per pass
    BOOST_TEST(dwells[0]->milliseconds == 250.0);
    BOOST_TEST(dwells[1]->milliseconds == 100.0);
    BOOST_TEST(dwells[2]->milliseconds == 250.0);
    BOOST_TEST(dwells[3]->milliseconds == 100.0);

    // The dwell sits on a point the contour already contains, so the bounds
    // -- what the bed must fit and what framing traces -- are untouched.
    Operation plain = lineOperation(doc, node);
    Document bare;
    bare.size = QSize(1000, 1000);
    auto* bareNode = addSquareLayer(bare, 96.0);
    plain.objects.clear();
    plain.objects.push_back(ObjectRef{bareNode->id});
    plain.params.passes = 2;
    bare.operations.push_back(plain);
    const cam::Toolpath unpaused = cam::buildToolpath(cam::resolveJobSnapshot(bare));
    BOOST_TEST(toolpath.bounds.left == unpaused.bounds.left);
    BOOST_TEST(toolpath.bounds.right == unpaused.bounds.right);
}

// Both a forced cut direction and asymmetric pauses are decisions a block
// reversal in TravelOptimize would silently undo, so the generator says so.
BOOST_AUTO_TEST_CASE(fixed_order_is_set_only_when_something_fixed_it)
{
    const auto build = [](auto configure) {
        Document doc;
        doc.size = QSize(1000, 1000);
        auto* node = addSquareLayer(doc, 96.0);
        Operation op = lineOperation(doc, node);
        configure(op);
        doc.operations.push_back(op);
        return cam::buildToolpath(cam::resolveJobSnapshot(doc));
    };

    BOOST_TEST(!build([](Operation&) {}).groups.at(0).fixedOrder);
    BOOST_TEST(build([](Operation& op) {
        op.params.cutDirection = CutDirection::Clockwise;
    }).groups.at(0).fixedOrder);
    BOOST_TEST(build([](Operation& op) {
        op.params.startPauseMs = 100.0;
    }).groups.at(0).fixedOrder);
    BOOST_TEST(build([](Operation& op) {
        op.params.overcutMm = 1.0;
    }).groups.at(0).fixedOrder);
}

// Multi-pass closed contours with overcut apply the overcut on the final pass
// only, so intermediate passes continue seamlessly from the closing vertex
// without a rapid retract back over the seam.
BOOST_AUTO_TEST_CASE(overcut_applies_only_on_the_final_pass)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);

    Operation op = lineOperation(doc, node);
    op.params.passes = 2;
    op.params.overcutMm = 5.0;
    doc.operations.push_back(op);

    const cam::Toolpath tp = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    int pass0Count = 0;
    int pass1Count = 0;
    for (const cam::SegmentRecord& rec : tp.segments) {
        if (rec.passIndex == 0) ++pass0Count;
        else if (rec.passIndex == 1) ++pass1Count;
    }
    BOOST_TEST(pass0Count == 4); // plain square without overcut
    BOOST_TEST(pass1Count == 5); // square + 1 overcut segment on the final pass
}

// Kerf applies to any Line operation (Cut, Score, Engrave/Line), not only Cut.
BOOST_AUTO_TEST_CASE(kerf_applies_to_score_and_engrave_line_operations)
{
    const auto widthFor = [](OperationProcess process, double kerfMm) {
        Document doc;
        doc.size = QSize(1000, 1000);
        auto* node = addSquareLayer(doc, 96.0);
        Operation op;
        op.id = doc.allocateOperationId();
        op.process = process;
        op.mode = OperationMode::Line;
        op.params.kerfMm = kerfMm;
        op.objects.push_back(ObjectRef{node->id});
        doc.operations.push_back(op);
        return cam::buildToolpath(cam::resolveJobSnapshot(doc)).bounds.width();
    };

    const units::Micron base = widthFor(OperationProcess::Score, 0.0);
    BOOST_TEST(widthFor(OperationProcess::Score, 2.0) > base);
    BOOST_TEST(widthFor(OperationProcess::Engrave, 2.0) > base);
}

// Perforation turns one contour into several runs, and the gaps between them
// are simply where no segment exists -- travel is inferred from the position
// gap, so a skipped span needs nothing emitted to represent it.
BOOST_AUTO_TEST_CASE(perforation_splits_the_contour_into_dashes)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);

    Operation op = lineOperation(doc, node);
    // The square is the whole 1000px/96dpi document: ~264.6mm a side.
    op.params.perforationEnabled = true;
    op.params.perforationCutMm = 10.0;
    op.params.perforationSkipMm = 10.0;
    doc.operations.push_back(op);

    const cam::Toolpath toolpath = cam::buildToolpath(cam::resolveJobSnapshot(doc));
    // Far more segments than the 4 a solid square produces, and all still in
    // the one group.
    BOOST_TEST(toolpath.groups.size() == 1u);
    BOOST_TEST(toolpath.segments.size() > 4u);
    for (const cam::SegmentRecord& rec : toolpath.segments)
        BOOST_TEST(rec.groupIndex == 0u);
}

// KerfDirection is the manual override for the one thing that can be wrong:
// the contour ROLE. `Auto` reads it (outer grows, hole shrinks); the explicit
// values bypass roles entirely, which is what geometry::offsetPath means by
// contract -- ONE direction for every closed subpath.
BOOST_AUTO_TEST_CASE(forced_kerf_direction_moves_every_contour_the_same_way)
{
    const auto widthOf = [](KerfDirection direction) {
        Document doc;
        doc.size = QSize(1000, 1000);
        auto* node = addSquareLayer(doc, 96.0);
        Operation op = lineOperation(doc, node);
        op.params.kerfMm = 2.0;
        op.params.kerfDirection = direction;
        doc.operations.push_back(op);
        return cam::buildToolpath(cam::resolveJobSnapshot(doc)).bounds.width();
    };

    // A lone outer square: Auto grows it, and so does an explicit Outward.
    BOOST_TEST(widthOf(KerfDirection::Outward) == widthOf(KerfDirection::Auto));
    // Inward is the opposite move, so it must come out two full kerfs
    // narrower than Outward (half a kerf per side, each way).
    BOOST_TEST(widthOf(KerfDirection::Inward) < widthOf(KerfDirection::Outward));
}

// ------------------------------------------------------------- the Fill hatch

namespace {

cam::Toolpath buildFill(double dpi, double angleDeg, bool crossHatch)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    auto* node = addSquareLayer(doc, 96.0);

    Operation op;
    op.id = doc.allocateOperationId();
    op.process = OperationProcess::Engrave;
    op.mode = OperationMode::Fill;
    op.params.dpi = dpi;
    op.params.scanAngleDeg = angleDeg;
    op.params.crossHatch = crossHatch;
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    return cam::buildToolpath(cam::resolveJobSnapshot(doc));
}

} // namespace

// The hatch direction is scanAngleDeg and no longer ScanMethod: 0 is
// horizontal, 90 is vertical, and anything between is now reachable at all,
// which it was not while the two shared one enum.
BOOST_AUTO_TEST_CASE(fill_hatches_at_the_requested_angle)
{
    for (const cam::SegmentRecord& rec : buildFill(25.4, 0.0, false).segments) {
        const auto& line = std::get<cam::LineSeg>(rec.geom);
        BOOST_TEST(line.a.y == line.b.y); // horizontal: constant Y
    }
    for (const cam::SegmentRecord& rec : buildFill(25.4, 90.0, false).segments) {
        const auto& line = std::get<cam::LineSeg>(rec.geom);
        BOOST_TEST(line.a.x == line.b.x); // vertical: constant X
    }

    const cam::Toolpath diagonal = buildFill(25.4, 45.0, false);
    BOOST_TEST_REQUIRE(!diagonal.segments.empty());
    for (const cam::SegmentRecord& rec : diagonal.segments) {
        const auto& line = std::get<cam::LineSeg>(rec.geom);
        BOOST_TEST(line.a.y != line.b.y);
        BOOST_TEST(line.a.x != line.b.x);
    }
}

// Cross-hatch is the same generator run again, perpendicular, into the SAME
// group: the two families are one engraving, and splitting them would let
// the sequencer put an unrelated shape between a fill and its own second
// direction.
BOOST_AUTO_TEST_CASE(cross_hatch_adds_a_perpendicular_family_to_one_group)
{
    const cam::Toolpath single = buildFill(25.4, 0.0, false);
    const cam::Toolpath crossed = buildFill(25.4, 0.0, true);

    BOOST_TEST_REQUIRE(!single.segments.empty());
    BOOST_TEST(crossed.groups.size() == single.groups.size());
    BOOST_TEST(crossed.segments.size() > single.segments.size());

    int horizontal = 0;
    int vertical = 0;
    for (const cam::SegmentRecord& rec : crossed.segments) {
        BOOST_TEST(rec.groupIndex == 0u);
        const auto& line = std::get<cam::LineSeg>(rec.geom);
        if (line.a.y == line.b.y) ++horizontal;
        if (line.a.x == line.b.x) ++vertical;
    }
    BOOST_TEST(horizontal > 0);
    BOOST_TEST(vertical > 0);
}
