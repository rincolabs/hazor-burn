#define BOOST_TEST_MODULE object_placement
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeRenderer.hpp"
#include "engine/ShapeVectorRenderer.hpp"
#include "operations/Operation.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "shape/ShapePresetFactory.hpp"
#include "transform/NodePlacement.hpp"
#include "transform/ObjectBounds.hpp"

#include <QTransform>

// The geometric half of the vector document: one bounding box (objbounds), one
// placement (shapegeom) and one placement WRITER (placement::writeNodePlacement).
//
// These pin the invariants phase 2 of the 2026-11 layer/group/path study asks
// for. The headline one is "one question, one answer": the matrix the renderer
// draws through, the one the hit test clicks through and the one CAM cuts
// through must be the SAME matrix, not three that agree to within rasterization
// rounding.
//
// SCOPE: ImageController is not linkable here (OpenGL, Widgets, the async job
// system), but placement::writeNodePlacement is — which is the point of having
// moved the bake out of the controller.

namespace {

constexpr double kNdcTol = 1e-9;
constexpr double kLooseTol = 1e-6;

Document makeDocument(QSize size = QSize(1000, 600))
{
    Document doc;
    doc.size = size;          // deliberately NON-square: canvas NDC is
    doc.resolutionDpi = 254.0;  // anisotropic, and that is where copies diverge
    return doc;
}

// A unit square in local shape space, so localToCanvas alone decides placement.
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

// A baked shape-layer node: raster rendered against `doc`, node->transform set
// to the matching natural base. That is the state every shape layer rests in.
std::unique_ptr<LayerTreeNode> makeShapeNode(Document& doc,
                                             const VectorPath& path,
                                             const QTransform& localToCanvas,
                                             double strokeWidth = 0.0)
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
    data.style.strokeEnabled = strokeWidth > 0.0;
    data.style.strokeWidth = strokeWidth;

    QImage rendered = ShapeRenderer::render(data, doc.size);
    BOOST_REQUIRE(!rendered.isNull());
    node->layer->cpuImage = rendered.convertToFormat(QImage::Format_RGBA8888);
    node->transform =
        ShapeLayerUpdater::rasterTransformForShape(
            data, node->layer->spriteFootprintPx(), doc.size);
    return node;
}

// Canvas-NDC extent of the node's actual curve, through objbounds' matrix.
QRectF curveNdcBounds(const Document& doc, const LayerTreeNode& node)
{
    const QPainterPath local =
        ShapeVectorRenderer::buildPath(node.layer->shapeData->path);
    return objbounds::geometryToNdc(&node, doc.size).map(local).boundingRect();
}

bool nearly(double a, double b, double tol = kNdcTol)
{
    return std::abs(a - b) <= tol;
}

bool nearlyRect(const QRectF& a, const QRectF& b, double tol = kNdcTol)
{
    return nearly(a.left(), b.left(), tol) && nearly(a.top(), b.top(), tol)
        && nearly(a.width(), b.width(), tol) && nearly(a.height(), b.height(), tol);
}

bool nearlyTransform(const QTransform& a, const QTransform& b, double tol = kNdcTol)
{
    return nearly(a.m11(), b.m11(), tol) && nearly(a.m12(), b.m12(), tol)
        && nearly(a.m21(), b.m21(), tol) && nearly(a.m22(), b.m22(), tol)
        && nearly(a.m31(), b.m31(), tol) && nearly(a.m32(), b.m32(), tol);
}

// The unit quad through a frame — what the canvas box and the handles use.
QRectF frameQuadBounds(const QTransform& frame)
{
    return frame.map(QPolygonF(QRectF(-1, -1, 2, 2))).boundingRect();
}

} // namespace

// ────────────────────────────────────────────────────────────────────────────
// P-05 — one bounding box
// ────────────────────────────────────────────────────────────────────────────

// The numbers the user reads are GEOMETRIC: a stroke is how thickly the cut
// line was drawn, not part of the part's width. A 2 mm stroke must not add
// 2 mm to the reported size — the whole reason the type is fixed rather than a
// preference the way Inkscape's /tools/bounding_box is.
BOOST_AUTO_TEST_CASE(geometric_bounds_exclude_the_stroke)
{
    Document doc = makeDocument();
    // 0.1 NDC of stroke: wide enough that half of it would be unmistakable.
    auto node = makeShapeNode(doc, unitSquare(),
                              QTransform(0.5, 0, 0, 0.5, -0.25, -0.25), 0.1);

    const QRectF geometric = objbounds::ndcBounds(doc, node.get(), objbounds::BBoxType::Geometric);
    const QRectF visual = objbounds::ndcBounds(doc, node.get(), objbounds::BBoxType::Visual);

    BOOST_CHECK(nearlyRect(geometric, QRectF(-0.25, -0.25, 0.5, 0.5), kLooseTol));
    BOOST_CHECK(nearlyRect(visual, geometric.adjusted(-0.05, -0.05, 0.05, 0.05), kLooseTol));
    BOOST_CHECK(objbounds::kUiBBox == objbounds::BBoxType::Geometric);
}

// The sprite's padding is the texture's business. It must not leak into the
// anchor the placement formula is defined about, or every consumer of "how far
// has the user moved this" inherits the padding as an offset.
BOOST_AUTO_TEST_CASE(sprite_padding_does_not_move_the_placement_anchor)
{
    Document doc = makeDocument();
    ShapeData data;
    data.path = unitSquare();
    data.transform.localToCanvas = QTransform(0.5, 0, 0, 0.5, -0.1, 0.2);
    data.style.strokeEnabled = true;
    data.style.strokeWidth = 0.08;

    const QPointF anchor = objbounds::shapeNdcCentre(data);
    const QRectF padded = ShapeRenderer::spritePaddedBounds(data, doc.size);
    BOOST_CHECK(nearly(padded.center().x(), anchor.x(), kLooseTol));
    BOOST_CHECK(nearly(padded.center().y(), anchor.y(), kLooseTol));

    // ... and past half a stroke the slack is exactly two PIXELS per axis, not
    // a slice of the document. The old 0.01 NDC constant was 5 px in x and 3 in
    // y on this 1000x600 document, and 1.5 mm per side on a 300 mm sheet.
    const QRectF geometry = ShapeRenderer::shapeBounds(data);
    const double halfStroke = data.style.strokeWidth * 0.5;
    const double marginX = (padded.width() - geometry.width()) * 0.5;
    const double marginY = (padded.height() - geometry.height()) * 0.5;
    BOOST_CHECK_CLOSE((marginX - halfStroke) * 0.5 * doc.size.width(), 2.0, 1e-6);
    BOOST_CHECK_CLOSE((marginY - halfStroke) * 0.5 * doc.size.height(), 2.0, 1e-6);
}

// At rest the oriented frame IS the geometry box mapped out by localToCanvas:
// the resting delta cancels EXACTLY, with no floor/ceil residue. This is what
// used to need a second, "pixel-exact" overload of visualFrameForNode, and the
// gap between the two overloads is what made W/H/X/Y twitch on commit.
//
// Swept over a sample rather than asserted on one shape: the residue the old
// geometry-AABB base left depends on where the sprite's padded width falls
// between two whole pixels, so a single case can be accidentally exact. The
// second half of this case is the negative control — it asserts that the old
// base really was inexact for at least one member of the same sample.
BOOST_AUTO_TEST_CASE(resting_frame_has_no_rasterization_residue)
{
    Document doc = makeDocument();
    const double scales[] = {0.37, 0.3717, 0.2503, 0.1111, 0.8};
    const double strokes[] = {0.0, 0.02};
    const double rotations[] = {0.0, 31.0};

    bool anyApproximationInexact = false;
    for (double sx : scales) {
        for (double stroke : strokes) {
            for (double degrees : rotations) {
                const QTransform localToCanvas =
                    QTransform::fromScale(sx, sx * 0.57)
                    * QTransform().rotate(degrees)
                    * QTransform::fromTranslate(-0.13, 0.07);
                auto node = makeShapeNode(doc, unitSquare(), localToCanvas, stroke);

                // The one answer, exact.
                const QRectF expected =
                    localToCanvas.map(QPolygonF(QRectF(0, 0, 1, 1))).boundingRect();
                const QTransform frame =
                    objbounds::ndcFrame(node.get(), doc.size, objbounds::kUiBBox);
                BOOST_CHECK(nearlyRect(frameQuadBounds(frame), expected, kNdcTol));

                // Negative control: the deleted overload's base — the padded
                // sprite rect read as a frame, instead of rasterPx/docPx.
                const QRectF padded =
                    ShapeRenderer::spritePaddedBounds(*node->layer->shapeData, doc.size);
                QTransform approxBase;
                approxBase.setMatrix(padded.width() * 0.5, 0.0, 0.0,
                                     0.0, padded.height() * 0.5, 0.0,
                                     padded.center().x(), padded.center().y(), 1.0);
                bool ok = false;
                const QTransform inverse = approxBase.inverted(&ok);
                if (ok && !nearlyTransform(inverse * node->accumulatedTransform(),
                                           QTransform(), 1e-7)) {
                    anyApproximationInexact = true;
                }
            }
        }
    }
    BOOST_CHECK(anyApproximationInexact);
}

// ────────────────────────────────────────────────────────────────────────────
// P-06 — one placement
// ────────────────────────────────────────────────────────────────────────────

// What you SEE, what you CLICK and what gets CUT are one matrix. CAM derives
// the shape's NDC centre from its own flattened geometry (cam_lib cannot
// include the engine), so this also pins that the two derivations agree.
BOOST_AUTO_TEST_CASE(cam_and_ui_resolve_the_same_placement)
{
    Document doc = makeDocument();
    auto group = std::make_unique<LayerTreeNode>();
    group->type = LayerTreeNode::Type::Group;
    group->name = QStringLiteral("Group");
    group->id = 1;
    group->transform = QTransform().rotate(23.0) * QTransform::fromScale(1.4, 0.8);

    auto shape = makeShapeNode(doc, unitSquare(),
                               QTransform(0.3, 0, 0, 0.2, -0.05, 0.11), 0.01);
    shape->id = 2;
    // A live gesture the bake has not swallowed yet, so the delta is non-trivial.
    shape->transform = QTransform::fromTranslate(0.07, -0.03) * shape->transform;
    shape->parent = group.get();
    group->children.push_back(std::move(shape));
    doc.roots.push_back(std::move(group));

    const LayerTreeNode* node = doc.roots.front()->children.front().get();

    Operation op;
    op.id = 1;
    op.process = OperationProcess::Cut;
    op.enabled = true;
    op.objects.push_back(ObjectRef{node->id});
    doc.operations.push_back(op);

    const cam::JobSnapshot snapshot = cam::resolveJobSnapshot(doc, 5);
    BOOST_REQUIRE_EQUAL(snapshot.operations.size(), 1u);
    BOOST_REQUIRE_EQUAL(snapshot.operations.front().objects.size(), 1u);

    const geometry::RectUm cut = snapshot.operations.front().objects.front().path.bounds();
    const QRectF ui = curveNdcBounds(doc, *node);

    // Both back into document millimetres, which is the only space where "the
    // same place" is a physical claim.
    const double wMm = units::pxToMm(doc.size.width(), doc.resolutionDpi);
    const double hMm = units::pxToMm(doc.size.height(), doc.resolutionDpi);
    const double uiLeftMm = (ui.left() + 1.0) * 0.5 * wMm;
    const double uiTopMm = (1.0 - ui.bottom()) * 0.5 * hMm;
    const double uiWidthMm = ui.width() * 0.5 * wMm;
    const double uiHeightMm = ui.height() * 0.5 * hMm;

    // 5 um of flattening tolerance, so agreement is asserted at 20 um.
    constexpr double kMmTol = 0.02;
    BOOST_CHECK(nearly(units::umToMm(cut.left), uiLeftMm, kMmTol));
    BOOST_CHECK(nearly(units::umToMm(cut.top), uiTopMm, kMmTol));
    BOOST_CHECK(nearly(units::umToMm(cut.width()), uiWidthMm, kMmTol));
    BOOST_CHECK(nearly(units::umToMm(cut.height()), uiHeightMm, kMmTol));
}

// ────────────────────────────────────────────────────────────────────────────
// The placement gate
// ────────────────────────────────────────────────────────────────────────────

// Store is a pure placement write: no new raster, no geometry touched. A move
// must not disturb the baked geometry, or every drag would re-flatten curves.
BOOST_AUTO_TEST_CASE(store_writes_only_the_transform)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, unitSquare(),
                              QTransform(0.4, 0, 0, 0.4, 0, 0), 0.03);
    const ShapeData before = *node->layer->shapeData;
    const QImage rasterBefore = node->layer->cpuImage;

    const QTransform moved = QTransform::fromTranslate(0.2, -0.1) * node->transform;
    placement::Policy policy;
    policy.mode = placement::Mode::Store;
    BOOST_CHECK(!placement::writeNodePlacement(doc, *node, moved, policy));

    BOOST_CHECK(node->transform == moved);
    BOOST_CHECK(node->layer->shapeData->transform.localToCanvas
                == before.transform.localToCanvas);
    BOOST_CHECK_EQUAL(node->layer->shapeData->style.strokeWidth, before.style.strokeWidth);
    BOOST_CHECK(node->layer->cpuImage.size() == rasterBefore.size());
}

// A bake folds the gesture into the geometry and resets node->transform to the
// new natural base — so doing it twice must be doing it once. If the second
// bake found a non-identity delta it would scale the object again.
BOOST_AUTO_TEST_CASE(bake_is_idempotent_and_keeps_the_object_in_place)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, unitSquare(),
                              QTransform(0.4, 0, 0, 0.3, -0.2, -0.15), 0.02);

    // Scale 2x about the origin, the way a resize handle would.
    node->transform = node->transform * QTransform::fromScale(2.0, 2.0);
    const QRectF wanted = curveNdcBounds(doc, *node);

    placement::Policy policy;
    policy.mode = placement::Mode::Bake;
    BOOST_REQUIRE(placement::writeNodePlacement(doc, *node, node->transform, policy));
    const QRectF baked = curveNdcBounds(doc, *node);
    BOOST_CHECK(nearlyRect(baked, wanted, kLooseTol));

    const QTransform localAfterFirst =
        node->layer->shapeData->transform.localToCanvas;
    BOOST_REQUIRE(placement::writeNodePlacement(doc, *node, node->transform, policy));
    BOOST_CHECK(nearlyRect(curveNdcBounds(doc, *node), wanted, kLooseTol));
    BOOST_CHECK(nearlyTransform(node->layer->shapeData->transform.localToCanvas,
                                localAfterFirst, kLooseTol));
}

// The stroke is the width the CUT LINE is drawn at, not artwork, so resizing a
// part must leave it exactly where the user set it. Inkscape scales it by
// descrim() under /options/transform/stroke; this is a deliberate divergence,
// and it is an invariant rather than an omission — hence a test.
BOOST_AUTO_TEST_CASE(stroke_width_does_not_follow_the_scale)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, unitSquare(),
                              QTransform(0.3, 0, 0, 0.3, -0.15, -0.15), 0.02);

    // Anisotropic on purpose: sqrt(|det|) would be 2 here, so a compensation
    // slipping back in cannot hide behind a unit factor.
    node->transform = node->transform * QTransform::fromScale(4.0, 1.0);
    const QRectF wanted = curveNdcBounds(doc, *node);

    placement::Policy policy;
    policy.mode = placement::Mode::Bake;
    BOOST_REQUIRE(placement::writeNodePlacement(doc, *node, node->transform, policy));

    BOOST_CHECK_CLOSE(node->layer->shapeData->style.strokeWidth, 0.02, 1e-9);
    // ...and the geometry really did grow, so the stroke held still against a
    // scale that actually happened.
    BOOST_CHECK(nearlyRect(curveNdcBounds(doc, *node), wanted, kLooseTol));
    BOOST_CHECK(wanted.width() > 1.1);
}

// A collapsed axis leaves no geometry to re-resolve. The bake refuses outright
// and leaves the layer exactly as it was, so the gesture is recoverable rather
// than having eaten the shape on the way down.
BOOST_AUTO_TEST_CASE(a_collapsed_scale_refuses_the_bake)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, unitSquare(), QTransform(0.3, 0, 0, 0.3, 0, 0), 0.02);
    const ShapeData before = *node->layer->shapeData;

    node->transform = node->transform * QTransform::fromScale(1.0, 0.0);
    placement::Policy policy;
    policy.mode = placement::Mode::Bake;
    BOOST_CHECK(!placement::writeNodePlacement(doc, *node, node->transform, policy));

    BOOST_CHECK(node->layer->shapeData->transform.localToCanvas
                == before.transform.localToCanvas);
    BOOST_CHECK_CLOSE(node->layer->shapeData->style.strokeWidth,
                      before.style.strokeWidth, 1e-9);
}

// P-09: after a non-uniform resize, a polygon's `sides` must still describe the
// geometry on screen. The scale moves into the primitive's own local bounds —
// Inkscape's SPRect::set_transform — and only the rotation stays in the matrix.
// It has to be exactly geometry-preserving, which is the real assertion here.
BOOST_AUTO_TEST_CASE(parametric_primitives_absorb_the_axis_aligned_scale)
{
    Document doc = makeDocument();
    ShapeData seed;
    seed.metadata.presetId = QStringLiteral("polygon");
    seed.metadata.parameters.insert(QStringLiteral("sides"), 6);
    seed.metadata.parametricEditable = true;

    auto node = makeShapeNode(doc, ShapePresetFactory::createPolygon(QRectF(0, 0, 1, 1), 6),
                              QTransform(0.4, 0, 0, 0.4, -0.2, -0.2), 0.0);
    node->layer->shapeData->metadata = seed.metadata;

    node->transform = node->transform * QTransform::fromScale(2.5, 1.0);
    const QRectF wanted = curveNdcBounds(doc, *node);

    placement::Policy policy;
    policy.mode = placement::Mode::Bake;
    BOOST_REQUIRE(placement::writeNodePlacement(doc, *node, node->transform, policy));

    const ShapeData& after = *node->layer->shapeData;
    // Geometry identical...
    BOOST_CHECK(nearlyRect(curveNdcBounds(doc, *node), wanted, kLooseTol));
    // ...the scale now lives in the local bounds, where the `sides` rebuild can
    // see it...
    BOOST_CHECK(after.path.localBounds.width() > after.path.localBounds.height());
    // ...and localToCanvas keeps only the residue (here: no rotation at all).
    BOOST_CHECK(nearlyTransform(
        after.transform.localToCanvas,
        QTransform(1, 0, 0, 1, after.transform.localToCanvas.m31(),
                   after.transform.localToCanvas.m32()),
        kLooseTol));
    // ...so changing the side count rebuilds in the shape the user sees.
    const VectorPath seven =
        ShapePresetFactory::createPolygon(after.path.localBounds, 7);
    const QRectF sevenNdc = after.transform.localToCanvas
        .map(ShapeVectorRenderer::buildPath(seven)).boundingRect();
    BOOST_CHECK(sevenNdc.width() > sevenNdc.height());
}

// The absorption is only safe while the stored parameters really do describe
// the stored path. A hand-edited path that still claims to be a polygon must
// fall back to accumulating the matrix, not be silently replaced by a polygon.
BOOST_AUTO_TEST_CASE(absorption_refuses_geometry_its_parameters_do_not_describe)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, unitSquare(),
                              QTransform(0.4, 0, 0, 0.4, -0.2, -0.2), 0.0);
    // A square that lies about being a hexagon.
    node->layer->shapeData->metadata.presetId = QStringLiteral("polygon");
    node->layer->shapeData->metadata.parameters.insert(QStringLiteral("sides"), 6);

    node->transform = node->transform * QTransform::fromScale(2.0, 1.0);
    const QRectF wanted = curveNdcBounds(doc, *node);
    const size_t commandsBefore = node->layer->shapeData->path.commands.size();

    placement::Policy policy;
    policy.mode = placement::Mode::Bake;
    BOOST_REQUIRE(placement::writeNodePlacement(doc, *node, node->transform, policy));

    BOOST_CHECK_EQUAL(node->layer->shapeData->path.commands.size(), commandsBefore);
    BOOST_CHECK(nearlyRect(curveNdcBounds(doc, *node), wanted, kLooseTol));
}

// A shear has no diag(sx,sy) * rotation factorisation, so there is nothing to
// absorb and the matrix must simply accumulate.
BOOST_AUTO_TEST_CASE(a_sheared_gesture_is_not_absorbed)
{
    Document doc = makeDocument();
    auto node = makeShapeNode(doc, ShapePresetFactory::createEllipse(QRectF(0, 0, 1, 1)),
                              QTransform(0.4, 0, 0, 0.4, -0.2, -0.2), 0.0);
    node->layer->shapeData->metadata.presetId = QStringLiteral("ellipse");
    const QRectF localBefore = node->layer->shapeData->path.localBounds;

    node->transform = node->transform * QTransform(1.0, 0.0, 0.5, 1.0, 0.0, 0.0);
    const QRectF wanted = curveNdcBounds(doc, *node);

    placement::Policy policy;
    policy.mode = placement::Mode::Bake;
    BOOST_REQUIRE(placement::writeNodePlacement(doc, *node, node->transform, policy));

    BOOST_CHECK(nearlyRect(node->layer->shapeData->path.localBounds, localBefore, kNdcTol));
    BOOST_CHECK(nearlyRect(curveNdcBounds(doc, *node), wanted, kLooseTol));
}
