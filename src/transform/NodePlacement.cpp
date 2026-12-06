#include "NodePlacement.hpp"

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeRenderer.hpp"
#include "shape/ShapeDataUtils.hpp"
#include "shape/ShapeLayerUpdater.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "shape/ShapePresetFactory.hpp"
#include "transform/ObjectBounds.hpp"

#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace placement {

namespace {

// Below this a scale is treated as collapsed: dividing a local extent by it
// would blow the geometry up.
constexpr double kMinScale = 1e-9;

// Factors `m` as diag(sx, sy) * residue with sx, sy > 0 and the translation
// left entirely in `residue`.
//
// Such a factorisation exists exactly when m's two row vectors are orthogonal —
// i.e. the transform scales and rotates (and may mirror) but does not SHEAR, so
// the object's own axes stay perpendicular. That covers every gesture the
// transform tools produce; Distort/Perspective do not, and get `false`.
bool factorAxisScale(const QTransform& m, QPointF& outScale, QTransform& outResidue)
{
    const QPointF row0(m.m11(), m.m12());
    const QPointF row1(m.m21(), m.m22());
    const double sx = std::hypot(row0.x(), row0.y());
    const double sy = std::hypot(row1.x(), row1.y());
    if (sx < kMinScale || sy < kMinScale)
        return false;

    const double dot = row0.x() * row1.x() + row0.y() * row1.y();
    if (std::abs(dot) > 1e-9 * sx * sy)
        return false;   // sheared: no diagonal factor

    outScale = QPointF(sx, sy);
    // residue = diag(sx,sy)^-1 * m, which is a rotation (possibly mirrored)
    // plus m's own translation.
    outResidue.setMatrix(row0.x() / sx, row0.y() / sx, 0.0,
                         row1.x() / sy, row1.y() / sy, 0.0,
                         m.m31(), m.m32(), 1.0);
    return true;
}

// `rect` scaled about the LOCAL ORIGIN — the operation the preset factories are
// equivariant under, which is what makes the absorption below exact.
QRectF scaledAboutOrigin(const QRectF& rect, const QPointF& s)
{
    return QRectF(rect.x() * s.x(), rect.y() * s.y(),
                  rect.width() * s.x(), rect.height() * s.y()).normalized();
}

// `bounds` + the stored parameters through the matching factory. False when the
// preset is not one of the four whose geometry is a pure function of its
// bounds and its parameters (a path, a line, an imported SVG icon, or a
// rounded rectangle, which has its own rebuild in placedShapeData below).
bool buildPresetPath(const ShapeData& data, const QRectF& bounds, VectorPath& out)
{
    const QString& id = data.metadata.presetId;
    const QVariantMap& p = data.metadata.parameters;

    if (id == QLatin1String("ellipse")) {
        out = ShapePresetFactory::createEllipse(bounds);
        return true;
    }
    if (id == QLatin1String("polygon")) {
        out = ShapePresetFactory::createPolygon(
            bounds, p.value(QStringLiteral("sides"), 6).toInt());
        return true;
    }
    if (id == QLatin1String("star")) {
        StarOptions options;
        options.points = p.value(QStringLiteral("points"), 5).toInt();
        options.innerRadiusRatio =
            p.value(QStringLiteral("innerRadiusRatio"), 0.45).toDouble();
        out = ShapePresetFactory::createStar(bounds, options);
        return true;
    }
    if (id == QLatin1String("arrow")) {
        ArrowOptions options;
        options.headLengthRatio =
            p.value(QStringLiteral("headLengthRatio"), 0.30).toDouble();
        options.headWidthRatio =
            p.value(QStringLiteral("headWidthRatio"), 0.60).toDouble();
        options.bodyWidthRatio =
            p.value(QStringLiteral("bodyWidthRatio"), 0.25).toDouble();
        options.doubleHead =
            p.value(QStringLiteral("doubleHead"), false).toBool();
        out = ShapePresetFactory::createArrow(bounds, options);
        return true;
    }
    return false;
}

bool samePoint(const QPointF& a, const QPointF& b, double tol)
{
    return std::abs(a.x() - b.x()) <= tol && std::abs(a.y() - b.y()) <= tol;
}

// Command-for-command equality. Used as a precondition, not as an assertion
// after the fact: see absorbAxisAlignedScale.
bool samePath(const VectorPath& a, const VectorPath& b, double tol)
{
    if (a.commands.size() != b.commands.size())
        return false;
    for (size_t i = 0; i < a.commands.size(); ++i) {
        const PathCommand& ca = a.commands[i];
        const PathCommand& cb = b.commands[i];
        if (ca.type != cb.type)
            return false;
        if (!samePoint(ca.p1, cb.p1, tol) || !samePoint(ca.p2, cb.p2, tol)
            || !samePoint(ca.p3, cb.p3, tol)) {
            return false;
        }
    }
    return true;
}

// Moves the axis-aligned part of `data.transform.localToCanvas` into the
// primitive's own local bounds, rebuilding the path there and keeping only the
// rotational residue in the matrix.
//
// This is Inkscape's SPRect::set_transform, which absorbs translation and scale
// into x/y/width/height/rx/ry and returns the residue, so a <rect> stays a
// genuine parametric rect however it is dragged. Here the four factory presets
// build every point as `centre ± (rx·cos a, ry·sin a)` out of `localBounds`,
// which makes them exactly equivariant under a scale about the local origin:
// rebuilding in scaled bounds produces the same geometry the matrix would have,
// to the last bit, while `sides`, `points` and the arrow ratios go back to
// describing the shape on screen.
//
// Two guards keep that claim honest rather than merely likely:
//
//   1. the factorisation must exist (no shear) and not collapse an axis;
//   2. the CURRENT path must be reproducible from the CURRENT bounds and
//      parameters. If it is not, the metadata does not describe the geometry —
//      an old file, a preset grown a parameter — and rebuilding would silently
//      replace the user's object with a different one. The matrix-only
//      behaviour is the safe answer there.
//
// Returns whether anything was absorbed.
bool absorbAxisAlignedScale(ShapeData& data)
{
    const QRectF bounds = data.path.localBounds;
    if (bounds.isEmpty())
        return false;

    VectorPath reference;
    if (!buildPresetPath(data, bounds, reference))
        return false;
    // Tolerance in LOCAL units; the factories are exact, so this only absorbs
    // the double-precision residue of however the path was last written.
    if (!samePath(data.path, reference, 1e-9))
        return false;

    QPointF scale;
    QTransform residue;
    if (!factorAxisScale(data.transform.localToCanvas, scale, residue))
        return false;
    if (std::abs(scale.x() - 1.0) < 1e-12 && std::abs(scale.y() - 1.0) < 1e-12)
        return false;   // nothing to absorb

    const QRectF scaledBounds = scaledAboutOrigin(bounds, scale);
    VectorPath rebuilt;
    if (!buildPresetPath(data, scaledBounds, rebuilt))
        return false;

    data.path.commands = std::move(rebuilt.commands);
    data.path.localBounds = scaledBounds;
    data.path.nodeTypes.clear();   // the factories emit corner nodes only
    data.transform.localToCanvas = residue;
    return true;
}

// Folds `delta` into the shape's geometry: the matrix accumulates in
// localToCanvas, parametric primitives absorb what they can express, and a
// parametric rounded rectangle rebuilds its corners so they stay circular under
// the new matrix.
//
// style.strokeWidth is untouched on purpose — see the header: it is the width
// the cut line is DRAWN at, so a resize must leave it where the user set it.
ShapeData placedShapeData(const ShapeData& data, const QTransform& delta,
                          const QSize& docPx, const Policy& policy)
{
    ShapeData out = data;
    out.transform.localToCanvas = data.transform.localToCanvas * delta;

    if (policy.absorbParametric)
        absorbAxisAlignedScale(out);

    // A parametric rounded rectangle must keep its options-bar radius after a
    // (possibly non-uniform) transform instead of letting the affine distort or
    // scale the baked arcs. Rebuild only the local control points against the
    // new transform; the stored radius remains the user-defined value.
    if (ShapePresetFactory::isParametricRoundedRect(out)) {
        // (docW/2, docH/2): canvas [-1,1] spans the whole document, so this is
        // the canvas->pixel scale that keeps the corners circular in PIXELS
        // regardless of the document's aspect ratio.
        const QPointF canvasToPixelScale(std::max(1, docPx.width()) * 0.5,
                                         std::max(1, docPx.height()) * 0.5);
        out.path = ShapePresetFactory::roundedRectPathFor(
            out, out.transform.localToCanvas, canvasToPixelScale);
    }

    return shapeutil::normalized(std::move(out));
}

// The bake: re-resolve a shape layer at its new world placement.
//
// The delta is taken from the ACCUMULATED transform, so a shape inside a
// rotated or scaled group bakes at the scale it is actually displayed at; the
// natural base cancels exactly the part of it localToCanvas already carries
// (shape/ShapeNodeGeometry.hpp).
bool bakeShapePlacement(Document& doc, LayerTreeNode& node, const Policy& policy)
{
    Layer* layer = node.layer.get();
    const ShapeData& before = *layer->shapeData;

    const QPointF centre = objbounds::shapeNdcCentre(before);
    const QSize rasterPx = layer->spriteFootprintPx();

    // A degenerate natural base has nothing to cancel, and shapegeom's fallback
    // (compose the parent chain alone) would bake the ancestors' placement into
    // this node's geometry. Refuse instead: the caller keeps the raster it has.
    if (!shapegeom::naturalBase(centre, rasterPx, doc.size).isInvertible())
        return false;

    const QTransform delta =
        shapegeom::visualDelta(node, centre, rasterPx, doc.size);

    ShapeData after = placedShapeData(before, delta, doc.size, policy);
    if (!shapeutil::hasGeometry(after))
        return false;

    // Rasterize off to the side first: a shape whose geometry was rewritten but
    // whose raster was not would be worse off than one left alone.
    QSize footprint;
    QImage rendered = ShapeRenderer::render(after, doc.size, node.isCompoundContour(),
                                            &footprint);
    if (rendered.isNull())
        return false;
    rendered = rendered.convertToFormat(QImage::Format_RGBA8888);

    *layer->shapeData = std::move(after);
    layer->cpuImage = std::move(rendered);
    layer->shapeSpriteFootprint =
        (footprint == layer->cpuImage.size()) ? QSize() : footprint;

    // node->transform goes back to the natural base of the NEW raster, factored
    // out of the parent chain so the shape keeps its world position inside its
    // group.
    const QTransform naturalWorld = ShapeLayerUpdater::rasterTransformForShape(
        *layer->shapeData, layer->spriteFootprintPx(), doc.size);
    bool parentInvOk = false;
    const QTransform parentInv =
        node.parentAccumulatedTransform().inverted(&parentInvOk);
    node.transform = parentInvOk ? (naturalWorld * parentInv) : naturalWorld;

    layer->textureOutdated = true;
    layer->shapeCache.dirty = true;
    node.invalidateEffects();
    node.thumbnailDirty = true;
    ++doc.compositionGeneration;
    return true;
}

} // namespace

bool writeNodePlacement(Document& doc, LayerTreeNode& node,
                        const QTransform& newLocalTransform,
                        const Policy& policy)
{
    node.transform = newLocalTransform;

    if (policy.mode != Mode::Bake)
        return false;
    if (!node.layer || !node.layer->shapeData)
        return false;   // nothing to re-resolve
    if (doc.size.isEmpty() || node.layer->cpuImage.isNull())
        return false;   // never rasterized: there is no natural base to cancel

    return bakeShapePlacement(doc, node, policy);
}

} // namespace placement
