#define BOOST_TEST_MODULE snapping
#include <boost/test/included/unit_test.hpp>

#include "core/Document.hpp"
#include "core/GridTypes.hpp"
#include "core/GuideTypes.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeRenderer.hpp"
#include "geometry/Units.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "transform/ObjectBounds.hpp"
#include "transform/SnapEngine.hpp"
#include "transform/SnapTargets.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QSettings>
#include <QTransform>

#include <cmath>

// Snap to Grid / Snap to Objects (feat-snap-grid-object.md §10).
//
// Everything the spec asks to validate that can be asserted headlessly lives
// here: the grid's physical spacing, the geometric references (edges, centres,
// corners, nodes, curves, intersections), group transforms, the screen-pixel
// tolerance across zoom, the priority rule, persistence, and the spatial
// filtering §7 makes mandatory.
//
// SCOPE, stated up front: CanvasView is not linkable in this project (OpenGL,
// Widgets), so these drive the two modules it delegates to —
// snaptargets::SnapTargetIndex (the candidate supply) and SnapEngine (the one
// resolver) — in document-pixel space, which is exactly the space CanvasView
// hands them. The screen/document conversion CanvasView performs is restated
// in makeContext() below as a pixels-per-document factor, which is the whole
// of what the engine sees of zoom.

namespace {

constexpr double kDpi = 300.0;
constexpr double kTol = 1e-6;

// 10 mm at 300 dpi. Deliberately NOT a whole number of document pixels: that
// is the case a pixel-quantising snap would silently get wrong.
const double kSpacing10mmPx = units::mmToPx(10.0, kDpi);

Document makeDocument(QSize size = QSize(2000, 1400))
{
    Document doc;
    doc.size = size;            // non-square: canvas NDC is anisotropic
    doc.resolutionDpi = kDpi;
    return doc;
}

VectorPath unitSquare()
{
    VectorPath path;
    path.commands.push_back({PathCommandType::MoveTo, QPointF(0, 0), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(1, 0), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(1, 1), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(0, 1), {}, {}});
    path.commands.push_back({PathCommandType::ClosePath, {}, {}, {}});
    path.closed = true;
    path.localBounds = QRectF(0, 0, 1, 1);
    return path;
}

// An open diagonal from (0,0) to (1,1) in local space.
VectorPath diagonal()
{
    VectorPath path;
    path.commands.push_back({PathCommandType::MoveTo, QPointF(0, 0), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(1, 1), {}, {}});
    path.closed = false;
    path.localBounds = QRectF(0, 0, 1, 1);
    return path;
}

// An open anti-diagonal from (0,1) to (1,0): crosses diagonal() at (0.5,0.5).
VectorPath antiDiagonal()
{
    VectorPath path;
    path.commands.push_back({PathCommandType::MoveTo, QPointF(0, 1), {}, {}});
    path.commands.push_back({PathCommandType::LineTo, QPointF(1, 0), {}, {}});
    path.closed = false;
    path.localBounds = QRectF(0, 0, 1, 1);
    return path;
}

// A single cubic bulging away from its chord, so "nearest point on the curve"
// and "nearest point on the chord" are measurably different answers.
VectorPath cubicArc()
{
    VectorPath path;
    path.commands.push_back({PathCommandType::MoveTo, QPointF(0, 0), {}, {}});
    path.commands.push_back({PathCommandType::CubicTo,
                             QPointF(0.0, 1.0), QPointF(1.0, 1.0), QPointF(1.0, 0.0)});
    path.closed = false;
    path.localBounds = QRectF(0, 0, 1, 1);
    return path;
}

// A baked shape-layer node: raster rendered against `doc`, node->transform set
// to the matching natural base — the state every shape layer rests in, and the
// one objbounds::geometryToNdc is defined against.
std::unique_ptr<LayerTreeNode> makeShapeNode(Document& doc,
                                             const VectorPath& path,
                                             const QTransform& localToCanvas)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = QStringLiteral("Shape");
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->shapeData = std::make_shared<ShapeData>();

    ShapeData& data = *node->layer->shapeData;
    data.path = path;
    data.transform.localToCanvas = localToCanvas;
    data.style.fillEnabled = true;
    data.style.strokeEnabled = false;
    data.style.strokeWidth = 0.0;

    QImage rendered = ShapeRenderer::render(data, doc.size);
    BOOST_REQUIRE(!rendered.isNull());
    node->layer->cpuImage = rendered.convertToFormat(QImage::Format_RGBA8888);
    node->transform =
        ShapeLayerUpdater::rasterTransformForShape(
            data, node->layer->spriteFootprintPx(), doc.size);
    return node;
}

// Document pixels -> canvas NDC, for placing geometry at a known document spot.
QTransform docToNdc(const Document& doc)
{
    const double halfW = doc.size.width() * 0.5;
    const double halfH = doc.size.height() * 0.5;
    QTransform t;
    t.setMatrix(1.0 / halfW, 0.0, 0.0,
                0.0, -1.0 / halfH, 0.0,
                -1.0, 1.0,
                1.0);
    return t;
}

// `path` (local 0..1) placed so its local unit square covers `docRect`.
QTransform placeUnitAt(const Document& doc, const QRectF& docRect)
{
    return QTransform::fromScale(docRect.width(), docRect.height())
         * QTransform::fromTranslate(docRect.left(), docRect.top())
         * docToNdc(doc);
}

// All snapping off; each test switches on exactly the references it is about,
// so nothing it did not ask for can produce the answer.
SnapSettings bareSettings()
{
    SnapSettings s;
    s.enabled = true;
    s.snapToCanvasBounds = false;
    s.snapToCanvasCenter = false;
    s.snapToGuides = false;
    s.snapToGrid = false;
    s.snapToObjects = false;
    s.snapToCenters = false;
    s.snapToCorners = false;
    s.snapToEdges = false;
    s.snapToNodes = false;
    s.snapToPaths = false;
    s.snapToIntersections = false;
    s.toleranceScreenPx = 8.0;
    return s;
}

// `pixelsPerDocument` is the ONLY thing the engine knows about zoom: 1.0 is
// 100%, 0.25 is zoomed out to a quarter, 4.0 is zoomed in 4x.
SnapContext makeContext(const Document& doc,
                        const SnapSettings& snap,
                        const snaptargets::SnapTargetIndex* index = nullptr,
                        double pixelsPerDocument = 1.0)
{
    SnapContext ctx;
    ctx.documentSize = QSizeF(doc.size);
    ctx.resolutionDpi = doc.resolutionDpi;
    ctx.snapSettings = snap;
    ctx.objects = index;
    ctx.screenPixelsPerDocumentX = pixelsPerDocument;
    ctx.screenPixelsPerDocumentY = pixelsPerDocument;
    return ctx;
}

GridSettings grid(double spacingXMm, double spacingYMm,
                  double originXMm = 0.0, double originYMm = 0.0)
{
    GridSettings g;
    g.showGrid = true;
    g.spacingXMm = spacingXMm;
    g.spacingYMm = spacingYMm;
    g.originXMm = originXMm;
    g.originYMm = originYMm;
    return g;
}

QPointF snapped(const QPointF& point, const SnapContext& ctx)
{
    return point + SnapEngine::snapPoint(point, ctx).snapOffset;
}

bool nearly(double a, double b, double tol = kTol)
{
    return std::abs(a - b) <= tol;
}

bool nearlyPoint(const QPointF& a, const QPointF& b, double tol = kTol)
{
    return nearly(a.x(), b.x(), tol) && nearly(a.y(), b.y(), tol);
}

SnapReference wonWith(const SnapResult& result)
{
    BOOST_REQUIRE(!result.indicators.isEmpty());
    return result.indicators.front().reference;
}

} // namespace

// ── §10.1 Snap to Grid with different spacings ──────────────────────────────

BOOST_AUTO_TEST_CASE(grid_snaps_to_physical_spacing)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;

    for (const double mm : {5.0, 10.0, 25.4}) {
        SnapContext ctx = makeContext(doc, s);
        ctx.gridSettings = grid(mm, mm);
        const double spacingPx = units::mmToPx(mm, kDpi);

        // Three document pixels past the 4th line: inside an 8 px tolerance.
        const QPointF near(spacingPx * 4.0 + 3.0, spacingPx * 7.0 - 2.0);
        const QPointF out = snapped(near, ctx);
        BOOST_TEST_CONTEXT("spacing " << mm << " mm") {
            BOOST_CHECK(nearly(out.x(), spacingPx * 4.0));
            BOOST_CHECK(nearly(out.y(), spacingPx * 7.0));
        }
    }

    // 25.4 mm at 300 dpi is exactly 300 document px — the one spacing whose
    // arithmetic a px/mm mix-up would still get right, which is why the two
    // non-integer spacings above are the real assertions.
    SnapContext ctx = makeContext(doc, s);
    ctx.gridSettings = grid(25.4, 25.4);
    BOOST_CHECK(nearlyPoint(snapped(QPointF(902.0, 598.0), ctx), QPointF(900.0, 600.0)));
}

BOOST_AUTO_TEST_CASE(grid_spacing_is_per_axis)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    SnapContext ctx = makeContext(doc, s);
    ctx.gridSettings = grid(10.0, 20.0);

    const double sx = units::mmToPx(10.0, kDpi);
    const double sy = units::mmToPx(20.0, kDpi);
    const QPointF out = snapped(QPointF(sx * 3.0 + 2.0, sy * 2.0 - 3.0), ctx);
    BOOST_CHECK(nearly(out.x(), sx * 3.0));
    BOOST_CHECK(nearly(out.y(), sy * 2.0));
}

BOOST_AUTO_TEST_CASE(grid_origin_offsets_the_lattice)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    SnapContext ctx = makeContext(doc, s);
    ctx.gridSettings = grid(10.0, 10.0, 2.0, 3.0);

    const double originX = units::mmToPx(2.0, kDpi);
    const double originY = units::mmToPx(3.0, kDpi);
    const QPointF target(originX + kSpacing10mmPx * 5.0, originY + kSpacing10mmPx * 4.0);
    BOOST_CHECK(nearlyPoint(snapped(target + QPointF(3.0, -3.0), ctx), target));
}

BOOST_AUTO_TEST_CASE(grid_subdivisions_do_not_change_the_snap_interval)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;

    // Subdivisions are a VISUAL hierarchy: a point halfway between two grid
    // lines must not be captured by a subdivision line that only exists on
    // screen.
    SnapContext ctx = makeContext(doc, s);
    ctx.gridSettings = grid(10.0, 10.0);
    ctx.gridSettings.subdivisions = 10;

    const QPointF middle(kSpacing10mmPx * 2.5, kSpacing10mmPx * 2.5);
    BOOST_CHECK(nearlyPoint(snapped(middle, ctx), middle));
}

// ── §10.2 Grid hidden, snapping on ──────────────────────────────────────────

BOOST_AUTO_TEST_CASE(hidden_grid_still_snaps)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;

    SnapContext ctx = makeContext(doc, s);
    ctx.gridSettings = grid(10.0, 10.0);
    ctx.gridSettings.showGrid = false;

    const QPointF target(kSpacing10mmPx * 3.0, kSpacing10mmPx * 3.0);
    BOOST_CHECK(nearlyPoint(snapped(target + QPointF(2.0, 2.0), ctx), target));

    // And the converse: a visible grid with Snap to Grid off must not pull.
    SnapContext visibleOnly = makeContext(doc, bareSettings());
    visibleOnly.gridSettings = grid(10.0, 10.0);
    const QPointF loose = target + QPointF(2.0, 2.0);
    BOOST_CHECK(nearlyPoint(snapped(loose, visibleOnly), loose));
}

// ── §10.3/10.4 Object centres, corners and edges ────────────────────────────

BOOST_AUTO_TEST_CASE(object_edges_centers_and_corners)
{
    Document doc = makeDocument();
    const QRectF targetRect(400.0, 300.0, 200.0, 100.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, targetRect)));
    snaptargets::SnapTargetIndex index(doc, {});
    BOOST_REQUIRE_EQUAL(index.items().size(), 1u);
    // The box the index offers is the box the canvas draws.
    BOOST_CHECK(nearlyPoint(index.items().front().bounds.topLeft(), targetRect.topLeft(), 1.0));

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToEdges = true;

    // A moving box whose left edge is 3 px short of the target's left edge.
    const QRectF moving(targetRect.left() - 3.0, 900.0, 50.0, 50.0);
    const SnapResult edge = SnapEngine::snapBounds(moving, makeContext(doc, s, &index));
    BOOST_CHECK(edge.snappedX);
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(edge)), static_cast<int>(SnapReference::ObjectEdge));
    BOOST_CHECK(nearly(moving.left() + edge.snapOffset.x(), targetRect.left()));

    // Centres: a moving box whose centre is near the target's centre X.
    SnapSettings centers = bareSettings();
    centers.snapToObjects = true;
    centers.snapToCenters = true;
    QRectF centred(0.0, 900.0, 60.0, 40.0);
    centred.moveCenter(QPointF(targetRect.center().x() + 2.0, 920.0));
    const SnapResult centre = SnapEngine::snapBounds(centred, makeContext(doc, centers, &index));
    BOOST_CHECK(centre.snappedX);
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(centre)),
                      static_cast<int>(SnapReference::ObjectCenter));
    BOOST_CHECK(nearly(centred.center().x() + centre.snapOffset.x(), targetRect.center().x()));

    // Corners are a POINT reference and outrank both of the above: a moving
    // corner near a target corner locks BOTH axes in one go.
    SnapSettings corners = bareSettings();
    corners.snapToObjects = true;
    corners.snapToEdges = true;
    corners.snapToCorners = true;
    const QRectF atCorner(targetRect.left() - 2.0, targetRect.top() - 2.0, 50.0, 50.0);
    const SnapResult corner = SnapEngine::snapBounds(atCorner, makeContext(doc, corners, &index));
    BOOST_CHECK(corner.snappedX);
    BOOST_CHECK(corner.snappedY);
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(corner)), static_cast<int>(SnapReference::Corner));
    BOOST_CHECK(nearlyPoint(atCorner.topLeft() + corner.snapOffset, targetRect.topLeft(), 1.0));
}

BOOST_AUTO_TEST_CASE(edge_alignment_reaches_across_the_document)
{
    // An edge alignment is legitimately long-distance; the index queries it as
    // a band, so a target thousands of pixels away on the free axis must still
    // be found. A 2-D neighbourhood search would miss this.
    Document doc = makeDocument();
    const QRectF targetRect(1500.0, 40.0, 120.0, 80.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, targetRect)));
    snaptargets::SnapTargetIndex index(doc, {});

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToEdges = true;

    const QRectF moving(targetRect.left() - 2.0, 1300.0, 60.0, 60.0);
    const SnapResult result = SnapEngine::snapBounds(moving, makeContext(doc, s, &index));
    BOOST_CHECK(result.snappedX);
    BOOST_CHECK(nearly(moving.left() + result.snapOffset.x(), targetRect.left()));
}

// ── §10.5 Nodes ─────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(nodes_snap_to_real_path_anchors)
{
    Document doc = makeDocument();
    const QRectF rect(500.0, 500.0, 300.0, 200.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, rect)));
    snaptargets::SnapTargetIndex index(doc, {});

    // The anchors are the square's four corners, in document pixels.
    const std::vector<QPointF>& anchors = index.anchors(0);
    BOOST_REQUIRE_GE(anchors.size(), 4u);
    bool sawTopRight = false;
    for (const QPointF& a : anchors)
        sawTopRight = sawTopRight || nearlyPoint(a, rect.topRight(), 1.0);
    BOOST_CHECK(sawTopRight);

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToNodes = true;
    const SnapResult result =
        SnapEngine::snapPoint(rect.topRight() + QPointF(3.0, -3.0), makeContext(doc, s, &index));
    BOOST_CHECK(result.snappedX);
    BOOST_CHECK(result.snappedY);
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(result)), static_cast<int>(SnapReference::Node));
}

// ── §10.6 Lines and Bézier curves ───────────────────────────────────────────

BOOST_AUTO_TEST_CASE(path_snap_projects_onto_a_line)
{
    Document doc = makeDocument();
    const QRectF rect(200.0, 200.0, 400.0, 400.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, diagonal(), placeUnitAt(doc, rect)));
    snaptargets::SnapTargetIndex index(doc, {});

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToPaths = true;

    // Just off the diagonal's midpoint, on the perpendicular.
    const QPointF mid = rect.center();
    const QPointF probe = mid + QPointF(4.0, -4.0);
    const SnapResult result = SnapEngine::snapPoint(probe, makeContext(doc, s, &index));
    BOOST_REQUIRE(result.snapped());
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(result)),
                      static_cast<int>(SnapReference::PathPoint));
    // The captured point is ON the diagonal (x - left == y - top).
    const QPointF landed = probe + result.snapOffset;
    BOOST_CHECK(nearly(landed.x() - rect.left(), landed.y() - rect.top(), 0.5));
}

BOOST_AUTO_TEST_CASE(path_snap_projects_onto_a_bezier)
{
    Document doc = makeDocument();
    const QRectF rect(300.0, 300.0, 400.0, 400.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, cubicArc(), placeUnitAt(doc, rect)));
    snaptargets::SnapTargetIndex index(doc, {});
    BOOST_REQUIRE_EQUAL(index.segments(0).size(), 1u);
    BOOST_REQUIRE(!index.segments(0).front().line);

    // The curve's own apex, at t = 0.5, is 3/4 of the way up the box. The
    // CHORD at that x is at the box top, 100 px away — so a projection that
    // silently flattened to the chord would land somewhere else entirely.
    const snaptargets::Segment& seg = index.segments(0).front();
    const QPointF apex = (seg.p0 + 3.0 * seg.c1 + 3.0 * seg.c2 + seg.p1) / 8.0;

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToPaths = true;
    const snaptargets::Projection projection =
        index.project(0, apex + QPointF(0.0, -5.0), 12.0);
    BOOST_REQUIRE(projection.valid);
    BOOST_CHECK(nearlyPoint(projection.point, apex, 0.2));

    const SnapResult result =
        SnapEngine::snapPoint(apex + QPointF(0.0, -5.0), makeContext(doc, s, &index));
    BOOST_REQUIRE(result.snapped());
    BOOST_CHECK(nearlyPoint(apex + QPointF(0.0, -5.0) + result.snapOffset, apex, 0.3));
}

// ── §10.7 Intersections ─────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(intersections_between_two_objects)
{
    Document doc = makeDocument();
    const QRectF rect(400.0, 400.0, 400.0, 400.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, diagonal(), placeUnitAt(doc, rect)));
    doc.insertNodeAt(-1, makeShapeNode(doc, antiDiagonal(), placeUnitAt(doc, rect)));
    snaptargets::SnapTargetIndex index(doc, {});
    BOOST_REQUIRE_EQUAL(index.items().size(), 2u);

    const std::vector<QPointF>& hits = index.intersections(0, 1);
    BOOST_REQUIRE_EQUAL(hits.size(), 1u);
    BOOST_CHECK(nearlyPoint(hits.front(), rect.center(), 1.0));

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToIntersections = true;
    s.snapToNodes = true;
    const SnapResult result =
        SnapEngine::snapPoint(rect.center() + QPointF(3.0, 3.0), makeContext(doc, s, &index));
    BOOST_REQUIRE(result.snapped());
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(result)),
                      static_cast<int>(SnapReference::Intersection));
    BOOST_CHECK(nearlyPoint(rect.center() + QPointF(3.0, 3.0) + result.snapOffset,
                            rect.center(), 1.0));
}

// ── §10.8 Groups and transformed objects ────────────────────────────────────

BOOST_AUTO_TEST_CASE(group_transform_is_folded_into_the_targets)
{
    Document doc = makeDocument();
    const QRectF rect(100.0, 100.0, 200.0, 200.0);

    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->name = QStringLiteral("Group");
    auto child = makeShapeNode(doc, unitSquare(), placeUnitAt(doc, rect));
    child->parent = group.get();
    group->children.push_back(std::move(child));
    // Shift the whole group right by a quarter of the canvas in NDC, which is
    // half the document width in document pixels.
    group->transform = QTransform::fromTranslate(0.5, 0.0);
    doc.insertNodeAt(-1, std::move(group));

    snaptargets::SnapTargetIndex index(doc, {});
    // One item for the child, one for the group as a single object.
    BOOST_REQUIRE_EQUAL(index.items().size(), 2u);

    const double shiftPx = 0.25 * doc.size.width();
    const QRectF expected = rect.translated(shiftPx, 0.0);

    bool sawChildBox = false;
    for (const snaptargets::Item& item : index.items())
        sawChildBox = sawChildBox || nearlyPoint(item.bounds.topLeft(), expected.topLeft(), 1.0);
    BOOST_CHECK(sawChildBox);

    // The NODES must carry the group transform too, not just the box.
    int childItem = -1;
    for (size_t i = 0; i < index.items().size(); ++i) {
        if (index.items()[i].hasGeometry)
            childItem = static_cast<int>(i);
    }
    BOOST_REQUIRE_GE(childItem, 0);
    bool sawShiftedAnchor = false;
    for (const QPointF& a : index.anchors(childItem))
        sawShiftedAnchor = sawShiftedAnchor || nearlyPoint(a, expected.topLeft(), 1.0);
    BOOST_CHECK(sawShiftedAnchor);
}

BOOST_AUTO_TEST_CASE(rotated_object_reports_rotated_nodes)
{
    Document doc = makeDocument(QSize(1000, 1000));
    // A square rotated 45 degrees about the document centre: its anchors are
    // the diamond's tips, and its AABB is the diamond's box.
    const QTransform place = QTransform::fromTranslate(-0.5, -0.5)
                           * QTransform().rotate(45.0)
                           * QTransform::fromScale(200.0, 200.0)
                           * QTransform::fromTranslate(500.0, 500.0)
                           * docToNdc(doc);
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), place));
    snaptargets::SnapTargetIndex index(doc, {});
    BOOST_REQUIRE_EQUAL(index.items().size(), 1u);

    const double halfDiagonal = 200.0 * std::sqrt(2.0) * 0.5;
    const QRectF& box = index.items().front().bounds;
    BOOST_CHECK(nearly(box.width(), halfDiagonal * 2.0, 2.0));
    BOOST_CHECK(nearly(box.center().x(), 500.0, 1.5));

    bool sawLeftTip = false;
    for (const QPointF& a : index.anchors(0))
        sawLeftTip = sawLeftTip || nearlyPoint(a, QPointF(500.0 - halfDiagonal, 500.0), 1.5);
    BOOST_CHECK(sawLeftTip);
}

BOOST_AUTO_TEST_CASE(invisible_objects_are_not_targets)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, unitSquare(), placeUnitAt(doc, QRectF(500, 500, 100, 100)));
    node->visible = false;
    doc.insertNodeAt(-1, std::move(node));
    snaptargets::SnapTargetIndex index(doc, {});
    BOOST_CHECK(index.isEmpty());
}

// ── §10.9 Multiple selection ────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(the_moving_selection_is_excluded)
{
    Document doc = makeDocument();
    const QRectF movingRect(500.0, 500.0, 100.0, 100.0);
    const QRectF otherRect(900.0, 500.0, 100.0, 100.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, movingRect)));
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, otherRect)));
    BOOST_REQUIRE_EQUAL(doc.roots.size(), 2u);

    const LayerTreeNode* moving = doc.roots[0].get();
    const LayerTreeNode* other = doc.roots[1].get();

    snaptargets::SnapTargetIndex full(doc, {});
    BOOST_CHECK_EQUAL(full.items().size(), 2u);

    // Both members of a multi-selection drop out, so a two-object drag cannot
    // snap to itself.
    snaptargets::SnapTargetIndex both(doc, {moving, other});
    BOOST_CHECK(both.isEmpty());

    snaptargets::SnapTargetIndex partial(doc, {moving});
    BOOST_REQUIRE_EQUAL(partial.items().size(), 1u);
    BOOST_CHECK(nearlyPoint(partial.items().front().bounds.topLeft(), otherRect.topLeft(), 1.0));

    // The surviving target still pulls; the excluded one's own left edge (which
    // the moving box is sitting exactly on) does not.
    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToEdges = true;
    const QRectF probe(otherRect.left() - 3.0, 500.0, 100.0, 100.0);
    const SnapResult result = SnapEngine::snapBounds(probe, makeContext(doc, s, &partial));
    BOOST_CHECK(result.snappedX);
    BOOST_CHECK(nearly(probe.left() + result.snapOffset.x(), otherRect.left()));
}

// ── §10.10 Tolerance is a SCREEN distance ───────────────────────────────────

BOOST_AUTO_TEST_CASE(tolerance_is_consistent_across_zoom)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;

    const QPointF line(kSpacing10mmPx * 4.0, kSpacing10mmPx * 4.0);
    const QPointF probe = line + QPointF(20.0, 0.0);   // 20 DOCUMENT px away

    // At 100% that is 20 screen px: out of reach.
    SnapContext at100 = makeContext(doc, s, nullptr, 1.0);
    at100.gridSettings = grid(10.0, 10.0);
    BOOST_CHECK(nearly(snapped(probe, at100).x(), probe.x()));

    // Zoomed out to 25% the same gap is 5 screen px: in reach.
    SnapContext at25 = makeContext(doc, s, nullptr, 0.25);
    at25.gridSettings = grid(10.0, 10.0);
    BOOST_CHECK(nearly(snapped(probe, at25).x(), line.x()));

    // Zoomed in 4x, a 1 document px gap is 4 screen px: still in reach, and
    // the capture does not become stronger in document terms than the setting.
    SnapContext at400 = makeContext(doc, s, nullptr, 4.0);
    at400.gridSettings = grid(10.0, 10.0);
    BOOST_CHECK(nearly(snapped(line + QPointF(1.0, 0.0), at400).x(), line.x()));
    BOOST_CHECK(nearly(snapped(line + QPointF(3.0, 0.0), at400).x(), line.x() + 3.0));
}

// ── §10.11 Grid and Objects together, §4 priority ───────────────────────────

BOOST_AUTO_TEST_CASE(object_references_outrank_the_grid)
{
    Document doc = makeDocument();
    // Place the target so its left edge is 6 px off a grid line, with the
    // probe 1 px from the grid line and 5 px from the edge. Distance alone
    // would pick the grid; the priority rule picks the object.
    const double gridLine = kSpacing10mmPx * 6.0;
    const QRectF targetRect(gridLine + 6.0, 300.0, 200.0, 100.0);
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, targetRect)));
    snaptargets::SnapTargetIndex index(doc, {});

    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.snapToObjects = true;
    s.snapToEdges = true;
    SnapContext ctx = makeContext(doc, s, &index);
    ctx.gridSettings = grid(10.0, 10.0);

    const QRectF moving(gridLine + 1.0, 800.0, 50.0, 50.0);
    const SnapResult result = SnapEngine::snapBounds(moving, ctx);
    BOOST_REQUIRE(result.snappedX);
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(result)),
                      static_cast<int>(SnapReference::ObjectEdge));
    BOOST_CHECK(nearly(moving.left() + result.snapOffset.x(), targetRect.left(), 1.0));

    // With Snap to Objects off, the same drag takes the grid line — the two
    // modes are independent and neither needs the other.
    SnapSettings gridOnly = s;
    gridOnly.snapToObjects = false;
    SnapContext gridCtx = makeContext(doc, gridOnly, &index);
    gridCtx.gridSettings = grid(10.0, 10.0);
    const SnapResult onGrid = SnapEngine::snapBounds(moving, gridCtx);
    BOOST_REQUIRE(onGrid.snappedX);
    BOOST_CHECK_EQUAL(static_cast<int>(wonWith(onGrid)), static_cast<int>(SnapReference::Grid));
    BOOST_CHECK(nearly(moving.left() + onGrid.snapOffset.x(), gridLine));
}

BOOST_AUTO_TEST_CASE(resolution_is_deterministic_between_equal_candidates)
{
    Document doc = makeDocument();
    // Two targets whose left edges straddle the probe at the same distance.
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, QRectF(600, 100, 80, 80))));
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, QRectF(610, 900, 80, 80))));
    snaptargets::SnapTargetIndex index(doc, {});

    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToEdges = true;
    const QRectF moving(605.0, 500.0, 40.0, 40.0);

    const SnapResult first = SnapEngine::snapBounds(moving, makeContext(doc, s, &index));
    BOOST_REQUIRE(first.snappedX);
    for (int i = 0; i < 20; ++i) {
        const SnapResult again = SnapEngine::snapBounds(moving, makeContext(doc, s, &index));
        BOOST_CHECK(nearly(again.snapOffset.x(), first.snapOffset.x()));
    }
}

// ── §10.14 Toggling a mode has no side effects ──────────────────────────────

BOOST_AUTO_TEST_CASE(disabled_snapping_returns_the_input_untouched)
{
    Document doc = makeDocument();
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, QRectF(500, 500, 100, 100))));
    snaptargets::SnapTargetIndex index(doc, {});

    SnapSettings off = bareSettings();
    off.enabled = false;
    off.snapToGrid = true;
    off.snapToObjects = true;
    off.snapToEdges = true;
    off.snapToNodes = true;
    SnapContext ctx = makeContext(doc, off, &index);
    ctx.gridSettings = grid(10.0, 10.0);

    const QPointF probe(502.0, 502.0);
    const SnapResult point = SnapEngine::snapPoint(probe, ctx);
    BOOST_CHECK(!point.snapped());
    BOOST_CHECK(point.indicators.isEmpty());
    BOOST_CHECK(nearlyPoint(probe + point.snapOffset, probe));

    // A null index disables object references without touching any toggle,
    // which is how a gesture with no index yet behaves.
    SnapSettings on = bareSettings();
    on.snapToObjects = true;
    on.snapToNodes = true;
    const SnapResult noIndex = SnapEngine::snapPoint(probe, makeContext(doc, on, nullptr));
    BOOST_CHECK(!noIndex.snapped());
}

BOOST_AUTO_TEST_CASE(snap_move_preserves_the_proposed_delta_when_nothing_matches)
{
    Document doc = makeDocument();
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    SnapContext ctx = makeContext(doc, s);
    ctx.gridSettings = grid(10.0, 10.0);

    const QRectF bounds(kSpacing10mmPx * 2.0, kSpacing10mmPx * 2.0, 37.0, 37.0);
    const QPointF delta(kSpacing10mmPx * 0.5, kSpacing10mmPx * 0.5);
    const SnapResult result = SnapEngine::snapMove(bounds, delta, ctx);
    BOOST_CHECK(!result.snapped());
    BOOST_CHECK(nearlyPoint(result.adjustedDelta, delta));

    // And when it does match, adjustedDelta is the delta that lands the box on
    // the reference — never a second, independent correction.
    const QPointF closer(kSpacing10mmPx - 2.0, kSpacing10mmPx - 2.0);
    const SnapResult hit = SnapEngine::snapMove(bounds, closer, ctx);
    BOOST_REQUIRE(hit.snapped());
    BOOST_CHECK(nearly(bounds.left() + hit.adjustedDelta.x(), kSpacing10mmPx * 3.0));
}

// ── §10.13 Persistence ──────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(settings_round_trip)
{
    QCoreApplication::setOrganizationName(QStringLiteral("HazorTest"));
    QCoreApplication::setApplicationName(QStringLiteral("SnapSettingsRoundTrip"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       QDir::tempPath() + QStringLiteral("/hazor-snap-test"));
    QSettings().clear();

    // Defaults for a profile that has never seen these keys. A brand-new
    // install starts with the grid shown and Snap to Grid on (the laser
    // workflow's expectation), so these are the struct's own defaults, not
    // anything read back from disk.
    const RulerGuideSettings fresh = RulerGuideSettings::load();
    BOOST_CHECK(fresh.snap.snapToGrid);
    BOOST_CHECK(fresh.snap.snapToObjects);
    BOOST_CHECK(nearly(fresh.snap.toleranceScreenPx, 8.0));
    BOOST_CHECK(fresh.snap.snapToCenters && fresh.snap.snapToCorners
                && fresh.snap.snapToEdges && fresh.snap.snapToNodes
                && fresh.snap.snapToPaths && fresh.snap.snapToIntersections);
    BOOST_CHECK(fresh.snap.showIndicators);

    const GridSettings freshGrid = GridSettings::load();
    BOOST_CHECK(freshGrid.showGrid);
    BOOST_CHECK(nearly(freshGrid.spacingXMm, 10.0));
    BOOST_CHECK(nearly(freshGrid.spacingYMm, 10.0));
    BOOST_CHECK_EQUAL(freshGrid.subdivisions, 5);

    RulerGuideSettings written = fresh;
    written.snap.snapToGrid = true;
    written.snap.snapToObjects = false;
    written.snap.snapToPaths = false;
    written.snap.snapToIntersections = false;
    written.snap.toleranceScreenPx = 14.0;
    written.snap.showIndicators = false;
    RulerGuideSettings::save(written);

    GridSettings writtenGrid = freshGrid;
    writtenGrid.spacingXMm = 2.5;
    writtenGrid.spacingYMm = 7.5;
    writtenGrid.subdivisions = 4;
    writtenGrid.originXMm = 1.25;
    writtenGrid.originYMm = -3.5;
    GridSettings::save(writtenGrid);

    const RulerGuideSettings reread = RulerGuideSettings::load();
    BOOST_CHECK(reread.snap.snapToGrid);
    BOOST_CHECK(!reread.snap.snapToObjects);
    BOOST_CHECK(!reread.snap.snapToPaths);
    BOOST_CHECK(!reread.snap.snapToIntersections);
    BOOST_CHECK(reread.snap.snapToNodes);
    BOOST_CHECK(nearly(reread.snap.toleranceScreenPx, 14.0));
    BOOST_CHECK(!reread.snap.showIndicators);

    const GridSettings rereadGrid = GridSettings::load();
    BOOST_CHECK(nearly(rereadGrid.spacingXMm, 2.5));
    BOOST_CHECK(nearly(rereadGrid.spacingYMm, 7.5));
    BOOST_CHECK_EQUAL(rereadGrid.subdivisions, 4);
    BOOST_CHECK(nearly(rereadGrid.originXMm, 1.25));
    BOOST_CHECK(nearly(rereadGrid.originYMm, -3.5));
    // Grid visibility is the Properties panel's field and must survive a
    // Snapping-page save untouched.
    BOOST_CHECK_EQUAL(rereadGrid.showGrid, freshGrid.showGrid);

    // Out-of-range values are clamped on the way in, not accepted.
    RulerGuideSettings extreme = reread;
    extreme.snap.toleranceScreenPx = 500.0;
    RulerGuideSettings::save(extreme);
    BOOST_CHECK(nearly(RulerGuideSettings::load().snap.toleranceScreenPx,
                       SnapSettings::kMaxToleranceScreenPx));

    QSettings().clear();
}

// ── §10.15 Performance: spatial filtering, not a full traversal ─────────────

BOOST_AUTO_TEST_CASE(dense_document_is_spatially_filtered)
{
    Document doc = makeDocument(QSize(4000, 4000));
    // 40x40 = 1600 objects spread over the canvas. Each is a real baked shape
    // node, so this is the honest cost of the index, not a fabricated one.
    constexpr int kSide = 40;
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const QRectF rect(x * 100.0 + 10.0, y * 100.0 + 10.0, 40.0, 40.0);
            doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, rect)));
        }
    }

    QElapsedTimer timer;
    timer.start();
    snaptargets::SnapTargetIndex index(doc, {});
    const qint64 buildMs = timer.elapsed();
    BOOST_REQUIRE_EQUAL(index.items().size(), static_cast<size_t>(kSide * kSide));
    BOOST_CHECK(!index.truncated());

    // A tolerance-sized window must return a HANDFUL of candidates, not all
    // 1600 — this is the claim §7 makes, stated as an assertion.
    std::vector<int> hits;
    index.query(QRectF(1000.0, 1000.0, 20.0, 20.0), hits);
    BOOST_CHECK_LT(hits.size(), 8u);

    // A band (what an edge alignment queries) stays a column of the index.
    hits.clear();
    index.query(QRectF(1000.0, index.extent().top(), 20.0, index.extent().height()), hits);
    BOOST_CHECK_LT(hits.size(), static_cast<size_t>(kSide * 3));

    // And the resolver itself: 600 mouse moves' worth of the heaviest query
    // (every reference on) over this document. The bound is deliberately loose
    // — this is a "did a full traversal sneak back in" guard, not a benchmark.
    SnapSettings s;
    s.enabled = true;
    s.snapToGrid = true;
    s.snapToObjects = true;
    SnapContext ctx = makeContext(doc, s, &index);
    ctx.gridSettings = grid(10.0, 10.0);

    timer.restart();
    int snaps = 0;
    for (int i = 0; i < 600; ++i) {
        const QRectF moving(1000.0 + i * 0.37, 1000.0 + i * 0.11, 60.0, 60.0);
        if (SnapEngine::snapBounds(moving, ctx).snapped())
            ++snaps;
    }
    const qint64 queryMs = timer.elapsed();
    BOOST_CHECK_GT(snaps, 0);
    BOOST_TEST_MESSAGE("index build " << buildMs << " ms, 600 resolves " << queryMs << " ms");
    BOOST_CHECK_LT(queryMs, 3000);
}

BOOST_AUTO_TEST_CASE(geometry_is_flattened_lazily)
{
    Document doc = makeDocument();
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, QRectF(100, 100, 50, 50))));
    doc.insertNodeAt(-1, makeShapeNode(doc, unitSquare(), placeUnitAt(doc, QRectF(1800, 1200, 50, 50))));
    snaptargets::SnapTargetIndex index(doc, {});
    BOOST_REQUIRE_EQUAL(index.items().size(), 2u);

    // Only bbox references asked for: the far object's curves are never built,
    // so a point snap near the first one must not depend on the second. The
    // observable form of that claim is that both answers stay identical
    // whether or not the far item was ever touched.
    SnapSettings s = bareSettings();
    s.snapToObjects = true;
    s.snapToNodes = true;
    const QPointF probe(102.0, 102.0);
    const SnapResult before = SnapEngine::snapPoint(probe, makeContext(doc, s, &index));
    BOOST_REQUIRE(before.snapped());
    (void)index.segments(1);   // force the far item's geometry
    const SnapResult after = SnapEngine::snapPoint(probe, makeContext(doc, s, &index));
    BOOST_CHECK(nearlyPoint(after.snapOffset, before.snapOffset));
}

// ── §10.16 Resize snapping: monotonicity, side handles, flips & rotation ────

BOOST_AUTO_TEST_CASE(proportional_grid_resize_is_monotonic_without_flickering)
{
    Document doc = makeDocument(QSize(4000, 4000));
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;

    // Non-square aspect ratios (wide, moderate, off-grid square) at multiple
    // zoom levels — previously, comparing raw |dx| vs |dy| gave the short axis
    // an aspect-amplified capture zone that jumped the long axis past the next
    // grid line and then backwards, causing size flickering mid-drag.
    struct Case {
        double anchorXMm, anchorYMm, startWMm, startHMm, gridMm, zoomPxPerDoc;
    };
    const Case cases[] = {
        { 0.0,  0.0, 100.0, 30.0, 10.0, 0.20 },
        {10.0, 10.0, 100.0, 60.0, 10.0, 0.25 },
        {10.0, 14.0,  50.0, 50.0, 10.0, 0.15 },
        { 3.0,  7.0,  80.0, 20.0,  5.0, 0.30 },
    };

    for (const Case& c : cases) {
        SnapContext ctx = makeContext(doc, s, nullptr, c.zoomPxPerDoc);
        ctx.gridSettings = grid(c.gridMm, c.gridMm);

        const QPointF anchor(units::mmToPx(c.anchorXMm, kDpi),
                             units::mmToPx(c.anchorYMm, kDpi));
        const double startW = units::mmToPx(c.startWMm, kDpi);
        const double startH = units::mmToPx(c.startHMm, kDpi);
        const QRectF startBounds(anchor, QSizeF(startW, startH));

        double prevSnappedW = 0.0;
        for (int step = 0; step <= 200; ++step) {
            const double k = 0.8 + step * 0.005; // smooth monotonic drag 0.8x -> 1.8x
            const double curW = startW * k;
            const double curH = startH * k;
            const QRectF curBounds(anchor, QSizeF(curW, curH));
            const QPointF handle(anchor.x() + curW, anchor.y() + curH);

            ResizeSnapRequest req;
            req.bounds = curBounds;
            req.anchorDoc = anchor;
            req.handleDoc = handle;
            req.startBounds = startBounds;
            req.axisAligned = true;
            req.proportional = true;

            const ResizeSnapResult res = SnapEngine::snapResize(req, ctx);
            const double snappedW = res.snapped ? curW * res.scaleX : curW;
            const double snappedH = res.snapped ? curH * res.scaleY : curH;

            if (res.snapped) {
                // Uniform scale and bounded jump on both axes (<= toleranceScreenPx).
                BOOST_CHECK(nearly(res.scaleX, res.scaleY));
                BOOST_CHECK_LE(std::abs(snappedW - curW) * c.zoomPxPerDoc,
                               s.toleranceScreenPx + 1e-4);
                BOOST_CHECK_LE(std::abs(snappedH - curH) * c.zoomPxPerDoc,
                               s.toleranceScreenPx + 1e-4);
            }
            if (step > 0) {
                BOOST_CHECK_GE(snappedW + 1e-6, prevSnappedW);
            }
            prevSnappedW = snappedW;
        }
    }
}

BOOST_AUTO_TEST_CASE(side_handle_proportional_resize_snaps_only_dragged_edge)
{
    Document doc = makeDocument(QSize(4000, 4000));
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;
    SnapContext ctx = makeContext(doc, s, nullptr, 0.25);
    ctx.gridSettings = grid(10.0, 10.0);

    // Dragging the Right handle proportionally moves top and bottom passively
    // around centerY. Place right far from any vertical grid line (mid-cell),
    // while top sits 1 px from a horizontal grid line: passive top/bottom must
    // NOT hijack the right handle.
    const double gridPx = kSpacing10mmPx;
    const double left = gridPx * 2.0;
    const double right = gridPx * 5.5; // halfway between 50 mm and 60 mm -> > tolerance
    const double top = gridPx * 3.0 + 1.0; // 1 doc px from 30 mm grid line
    const double bottom = gridPx * 4.0 + 3.0;
    const QRectF bounds(QPointF(left, top), QPointF(right, bottom));
    const QPointF anchor(left, bounds.center().y());
    const QPointF handle(right, bounds.center().y());

    ResizeSnapRequest req;
    req.bounds = bounds;
    req.anchorDoc = anchor;
    req.handleDoc = handle;
    req.axisAligned = true;
    req.proportional = true;

    const ResizeSnapResult midCell = SnapEngine::snapResize(req, ctx);
    BOOST_CHECK(!midCell.snapped);

    // Move right close to the 60 mm grid line: now right snaps cleanly and
    // emits ONLY the X indicator.
    const double nearRight = gridPx * 6.0 - 4.0;
    req.bounds = QRectF(QPointF(left, top), QPointF(nearRight, bottom));
    req.handleDoc = QPointF(nearRight, req.bounds.center().y());
    const ResizeSnapResult snapped = SnapEngine::snapResize(req, ctx);
    BOOST_REQUIRE(snapped.snapped);
    BOOST_CHECK(nearly(snapped.scaleX, snapped.scaleY));
    BOOST_CHECK(nearly(anchor.x() + (nearRight - anchor.x()) * snapped.scaleX, gridPx * 6.0));
    BOOST_REQUIRE_EQUAL(snapped.indicators.size(), 1);
    BOOST_CHECK(snapped.indicators.front().axis == SnapAxis::X);
}

BOOST_AUTO_TEST_CASE(free_corner_resize_snaps_axes_independently)
{
    Document doc = makeDocument(QSize(4000, 4000));
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;
    SnapContext ctx = makeContext(doc, s, nullptr, 1.0);
    ctx.gridSettings = grid(10.0, 10.0);

    const double g = kSpacing10mmPx;
    const QPointF anchor(g * 1.0, g * 1.0);
    const QPointF handle(g * 3.0 + 3.0, g * 2.0 - 4.0);
    ResizeSnapRequest req;
    req.bounds = QRectF(anchor, handle);
    req.anchorDoc = anchor;
    req.handleDoc = handle;
    req.axisAligned = true;
    req.proportional = false;

    const ResizeSnapResult res = SnapEngine::snapResize(req, ctx);
    BOOST_REQUIRE(res.snapped);
    BOOST_CHECK(nearly(anchor.x() + (handle.x() - anchor.x()) * res.scaleX, g * 3.0));
    BOOST_CHECK(nearly(anchor.y() + (handle.y() - anchor.y()) * res.scaleY, g * 2.0));
    BOOST_CHECK_EQUAL(res.indicators.size(), 2);
}

BOOST_AUTO_TEST_CASE(flipped_resize_never_snaps_anchor_edge)
{
    Document doc = makeDocument(QSize(4000, 4000));
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;
    SnapContext ctx = makeContext(doc, s, nullptr, 1.0);
    ctx.gridSettings = grid(10.0, 10.0);

    // Anchor sits 1 px off a grid line; the user flipped the Right handle past
    // the anchor so the dragged edge is now `left` and the fixed anchor is
    // `right`. The dragged edge is mid-cell (no snap); the anchor edge must
    // never win and explode the scale.
    const double g = kSpacing10mmPx;
    const double anchorX = g * 5.0 + 1.0;
    const double draggedLeft = g * 2.5; // mid-cell
    const QRectF bounds(QPointF(draggedLeft, g * 2.0), QPointF(anchorX, g * 4.0));

    ResizeSnapRequest req;
    req.bounds = bounds;
    req.anchorDoc = QPointF(anchorX, bounds.center().y());
    req.handleDoc = QPointF(draggedLeft, bounds.center().y());
    req.startBounds = QRectF(QPointF(anchorX, g * 2.0), QPointF(g * 8.0, g * 4.0));
    req.axisAligned = true;
    req.proportional = true;

    const ResizeSnapResult noSnap = SnapEngine::snapResize(req, ctx);
    BOOST_CHECK(!noSnap.snapped);

    // When the flipped dragged edge approaches a grid line, it snaps cleanly.
    const double nearLeft = g * 2.0 + 3.0;
    req.bounds = QRectF(QPointF(nearLeft, g * 2.0), QPointF(anchorX, g * 4.0));
    req.handleDoc = QPointF(nearLeft, req.bounds.center().y());
    const ResizeSnapResult snapped = SnapEngine::snapResize(req, ctx);
    BOOST_REQUIRE(snapped.snapped);
    BOOST_CHECK(nearly(anchorX + (nearLeft - anchorX) * snapped.scaleX, g * 2.0));
}

BOOST_AUTO_TEST_CASE(rotated_resize_rejects_tiny_span_explosion)
{
    Document doc = makeDocument(QSize(4000, 4000));
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;
    SnapContext ctx = makeContext(doc, s, nullptr, 1.0);
    ctx.gridSettings = grid(10.0, 10.0);

    // Rotated box whose AABB left edge sits only 2 px from anchorDoc.x() and
    // 3 px from a grid line, while the far right edge is 300 px away and
    // mid-cell. Snapping the near-anchor edge would scale the whole box by
    // 2.5x (+450 px jump) and must be rejected.
    const double g = kSpacing10mmPx;
    const double left = g * 2.0 + 3.0;
    const double anchorX = left + 2.0;
    const double right = anchorX + g * 2.5;
    const QRectF bounds(QPointF(left, g * 2.5), QPointF(right, g * 4.5));

    ResizeSnapRequest req;
    req.bounds = bounds;
    req.anchorDoc = QPointF(anchorX, g * 2.5 + 2.0);
    req.handleDoc = QPointF(right, g * 4.5);
    req.startBounds = bounds.adjusted(5.0, 5.0, -5.0, -5.0);
    req.axisAligned = false;
    req.proportional = true;

    const ResizeSnapResult res = SnapEngine::snapResize(req, ctx);
    BOOST_CHECK(!res.snapped);
}

BOOST_AUTO_TEST_CASE(proportional_resize_indicators_match_snapped_axis)
{
    Document doc = makeDocument(QSize(4000, 4000));
    SnapSettings s = bareSettings();
    s.snapToGrid = true;
    s.toleranceScreenPx = 8.0;
    SnapContext ctx = makeContext(doc, s, nullptr, 1.0);
    ctx.gridSettings = grid(10.0, 10.0);

    // X is 1 px from grid, Y is 4 px from grid (both inside 8 px tolerance,
    // different scale factors): only X's indicator should be emitted.
    const double g = kSpacing10mmPx;
    const QPointF anchor(g * 1.0, g * 1.0);
    const QPointF handle(g * 4.0 + 1.0, g * 4.0 - 4.0);

    ResizeSnapRequest req;
    req.bounds = QRectF(anchor, handle);
    req.anchorDoc = anchor;
    req.handleDoc = handle;
    req.axisAligned = true;
    req.proportional = true;

    const ResizeSnapResult res = SnapEngine::snapResize(req, ctx);
    BOOST_REQUIRE(res.snapped);
    BOOST_REQUIRE_EQUAL(res.indicators.size(), 1);
    BOOST_CHECK(res.indicators.front().axis == SnapAxis::X);
}
