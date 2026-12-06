#include "ShapeVectorRenderer.hpp"
#include "ShapeRenderer.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "shape/CompoundFill.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "shape/VectorPathPainter.hpp"
#include "shape/ShapePresetFactory.hpp"
#include "transform/ObjectBounds.hpp"
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <functional>

namespace {

bool fuzzyPointEquals(const QPointF& a, const QPointF& b)
{
    return std::abs(a.x() - b.x()) < 0.0001
        && std::abs(a.y() - b.y()) < 0.0001;
}

bool fuzzyTransformEquals(const QTransform& a, const QTransform& b)
{
    return std::abs(a.m11() - b.m11()) < 0.0001
        && std::abs(a.m12() - b.m12()) < 0.0001
        && std::abs(a.m13() - b.m13()) < 0.0001
        && std::abs(a.m21() - b.m21()) < 0.0001
        && std::abs(a.m22() - b.m22()) < 0.0001
        && std::abs(a.m23() - b.m23()) < 0.0001
        && std::abs(a.m31() - b.m31()) < 0.0001
        && std::abs(a.m32() - b.m32()) < 0.0001
        && std::abs(a.m33() - b.m33()) < 0.0001;
}

// NDC bounds -> sprite pixels, at the zoom the viewport is heading for. Shared
// so a part's fill lands where its contours' own sprites do.
ShapeSprite rasterizeNdc(const QRectF& ndcBounds, QSize documentSize, float zoom,
                         const QPointF& canvasHalfExtents, bool antiAlias,
                         const std::function<void(QPainter&)>& paint)
{
    ShapeSprite result;
    if (ndcBounds.width() <= 0.0 || ndcBounds.height() <= 0.0)
        return result;

    const double pixelsPerNdcX = documentSize.width() / (2.0 * canvasHalfExtents.x());
    const double pixelsPerNdcY = documentSize.height() / (2.0 * canvasHalfExtents.y());
    const double basePPNdc = std::max(pixelsPerNdcX, pixelsPerNdcY);
    const float maxRenderScale = std::max(1.0f, zoom);

    int spriteW = static_cast<int>(std::ceil(ndcBounds.width() * basePPNdc * maxRenderScale));
    int spriteH = static_cast<int>(std::ceil(ndcBounds.height() * basePPNdc * maxRenderScale));

    constexpr int kMaxSpriteDim = 4096;
    spriteW = std::clamp(spriteW, 1, kMaxSpriteDim);
    spriteH = std::clamp(spriteH, 1, kMaxSpriteDim);

    QImage img(spriteW, spriteH, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, antiAlias);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    QTransform ndcToPixels;
    ndcToPixels.setMatrix(
        spriteW / ndcBounds.width(), 0, 0,
        0, -spriteH / ndcBounds.height(), 0,
        -ndcBounds.left() * spriteW / ndcBounds.width(),
        spriteH + ndcBounds.top() * spriteH / ndcBounds.height(),
        1.0);
    p.setTransform(ndcToPixels);

    paint(p);
    p.end();

    result.image = img.convertToFormat(QImage::Format_RGBA8888);
    QTransform spriteXf;
    const float halfW = static_cast<float>(ndcBounds.width()) * 0.5f;
    const float halfH = static_cast<float>(ndcBounds.height()) * 0.5f;
    spriteXf.setMatrix(
        halfW, 0.0, 0.0,
        0.0, halfH, 0.0,
        static_cast<float>(ndcBounds.center().x()),
        static_cast<float>(ndcBounds.center().y()),
        1.0);
    result.spriteTransform = spriteXf;
    return result;
}

} // namespace

QPainterPath ShapeVectorRenderer::buildPath(const VectorPath& vectorPath)
{
    return vectorpath::toPainterPath(vectorPath);
}

QPainterPath ShapeVectorRenderer::buildPath(const ShapeData& data)
{
    return data.transform.localToCanvas.map(buildPath(data.path));
}

QPainterPath ShapeVectorRenderer::visualPath(const LayerTreeNode& node,
                                              const ShapeData& data,
                                              QSize documentSize)
{
    if (documentSize.isEmpty() || data.path.commands.empty())
        return {};

    const QTransform userTransform = shapegeom::visualDelta(
        node, objbounds::shapeNdcCentre(data),
        node.layer ? node.layer->spriteFootprintPx() : QSize(), documentSize);
    const QTransform effective = data.transform.localToCanvas * userTransform;
    const QPointF canvasToPixelScale(
        std::max(1, documentSize.width()) * 0.5,
        std::max(1, documentSize.height()) * 0.5);
    const VectorPath localPath = ShapePresetFactory::isParametricRoundedRect(data)
        ? ShapePresetFactory::roundedRectPathFor(data, effective, canvasToPixelScale)
        : data.path;

    return userTransform.map(
        data.transform.localToCanvas.map(buildPath(localPath)));
}

QRectF ShapeVectorRenderer::transformedBounds(const ShapeData& data,
                                               const QTransform& accumulatedTransform)
{
    QPainterPath path = buildPath(data);
    return accumulatedTransform.map(path).boundingRect();
}

ShapeSprite ShapeVectorRenderer::renderSprite(const LayerTreeNode& node,
                                               const ShapeData& data,
                                               QSize documentSize,
                                               float zoom,
                                               const QPointF& canvasHalfExtents,
                                               int viewportW,
                                               int viewportH,
                                               const camstyle::Style* cam)
{
    ShapeSprite result;
    Q_UNUSED(viewportW);
    Q_UNUSED(viewportH);

    if (documentSize.isEmpty())
        return result;

    const QPainterPath renderPath = visualPath(node, data, documentSize);
    QRectF renderBounds = renderPath.boundingRect();
    if (renderPath.isEmpty())
        return result;

    const camstyle::Metrics camMetrics = camstyle::metricsFor(zoom);
    const double camNdcPerPx = camstyle::ndcPerDocPx(documentSize);
    const double camStrokeNdc = cam
        ? camMetrics.strokeDocPx * cam->contourWeight * camNdcPerPx : 0.0;

    // Keep sprite bounds aligned with ShapeRenderer::render()/shapeLayerTransform
    // so cached shape textures map 1:1 with the layer transform. The margin is
    // ShapeRenderer's, not a second copy of it — but applied to the bounds of
    // the path AFTER the in-flight gesture, which is what this sprite draws.
    QPointF pad = ShapeRenderer::spriteMarginNdc(data, documentSize);
    if (cam) {
        pad = QPointF(camStrokeNdc * 0.5 + 4.0 / std::max(1, documentSize.width()),
                      camStrokeNdc * 0.5 + 4.0 / std::max(1, documentSize.height()));
    }
    QRectF ndcBounds = renderBounds.adjusted(-pad.x(), -pad.y(), pad.x(), pad.y());

    // A contour paints no fill of its own; the part paints it once.
    const bool fills = data.path.closed && data.style.fillEnabled
                    && !node.isCompoundContour();
    const bool camStipple = cam && cam->hasStipple && data.path.closed
                         && !node.isCompoundContour();

    return rasterizeNdc(ndcBounds, documentSize, zoom, canvasHalfExtents,
                        cam ? true : data.style.antiAlias, [&](QPainter& p) {
        if (cam) {
            if (camStipple) {
                camstyle::fillStipple(p, renderPath, cam->stipple,
                                      camMetrics.pitchDocPx * camNdcPerPx,
                                      camMetrics.dotDocPx * camNdcPerPx);
            }
            if (cam->hasContour) {
                camstyle::strokeContour(p, renderPath, cam->contour,
                                        camStrokeNdc, cam->dashed);
            }
            return;
        }
        if (fills)
            p.fillPath(renderPath, data.style.fillColor);
        if (data.style.strokeEnabled && data.style.strokeWidth > 0.0) {
            QPen pen(data.style.strokeColor);
            pen.setWidthF(data.style.strokeWidth);
            pen.setJoinStyle(Qt::RoundJoin);
            pen.setCapStyle(data.path.closed ? Qt::SquareCap : Qt::RoundCap);
            p.strokePath(renderPath, pen);
        }
    });
}

ShapeSprite ShapeVectorRenderer::renderCamOutlineSprite(
    const QPainterPath& ndcPath, QSize documentSize, float zoom,
    const QPointF& canvasHalfExtents, const camstyle::Style& cam)
{
    ShapeSprite result;
    if (documentSize.isEmpty() || ndcPath.isEmpty() || cam.key == 0)
        return result;

    const camstyle::Metrics metrics = camstyle::metricsFor(zoom);
    const double ndcPerPx = camstyle::ndcPerDocPx(documentSize);
    const double strokeNdc = metrics.strokeDocPx * cam.contourWeight * ndcPerPx;

    // renderSprite()'s own CAM margin: half the stroke, plus two document
    // pixels for the antialias fringe.
    const QPointF pad(strokeNdc * 0.5 + 4.0 / std::max(1, documentSize.width()),
                      strokeNdc * 0.5 + 4.0 / std::max(1, documentSize.height()));
    const QRectF ndcBounds =
        ndcPath.boundingRect().adjusted(-pad.x(), -pad.y(), pad.x(), pad.y());

    return rasterizeNdc(ndcBounds, documentSize, zoom, canvasHalfExtents, true,
                        [&](QPainter& p) {
        // The path's own fill rule decides what the stipple leaves empty, which
        // is what keeps the counter of an 'O' a hole and not a dot field.
        if (cam.hasStipple) {
            camstyle::fillStipple(p, ndcPath, cam.stipple,
                                  metrics.pitchDocPx * ndcPerPx,
                                  metrics.dotDocPx * ndcPerPx);
        }
        if (cam.hasContour)
            camstyle::strokeContour(p, ndcPath, cam.contour, strokeNdc, cam.dashed);
    });
}

ShapeSprite ShapeVectorRenderer::renderCompoundFillSprite(
    const LayerTreeNode& group, QSize documentSize, float zoom,
    const QPointF& canvasHalfExtents, const camstyle::Style* cam)
{
    ShapeSprite result;
    if (documentSize.isEmpty() || !group.isCompoundPath())
        return result;

    const compoundfill::Paint paint = compoundfill::paintOf(group);
    // In CAM mode the operation decides, not the imported fill: a part owned
    // by a Fill operation is stippled whether or not its SVG had a fill.
    if (cam ? !cam->hasStipple : !paint.enabled)
        return result;

    const QPainterPath merged = compoundfill::mergedNdcPath(group, documentSize);
    if (merged.isEmpty())
        return result;

    // Two pixels for the antialias fringe; no stroke at this level.
    const QPointF pad(2.0 * 2.0 / std::max(1, documentSize.width()),
                      2.0 * 2.0 / std::max(1, documentSize.height()));
    const QRectF ndcBounds =
        merged.boundingRect().adjusted(-pad.x(), -pad.y(), pad.x(), pad.y());

    return rasterizeNdc(ndcBounds, documentSize, zoom, canvasHalfExtents,
                        cam ? true : paint.antiAlias, [&](QPainter& p) {
        if (cam) {
            const camstyle::Metrics metrics = camstyle::metricsFor(zoom);
            const double ndcPerPx = camstyle::ndcPerDocPx(documentSize);
            camstyle::fillStipple(p, merged, cam->stipple,
                                  metrics.pitchDocPx * ndcPerPx,
                                  metrics.dotDocPx * ndcPerPx);
            return;
        }
        p.fillPath(merged, paint.color);
    });
}

bool ShapeVectorRenderer::sameShapeData(const ShapeData& a, const ShapeData& b)
{
    if (a.path.closed != b.path.closed) return false;
    if (a.path.fillRule != b.path.fillRule) return false;
    if (a.path.commands.size() != b.path.commands.size()) return false;
    if (a.style.fillEnabled != b.style.fillEnabled) return false;
    if (a.style.strokeEnabled != b.style.strokeEnabled) return false;
    if (a.style.antiAlias != b.style.antiAlias) return false;
    if (a.style.fillColor != b.style.fillColor) return false;
    if (a.style.strokeColor != b.style.strokeColor) return false;
    if (std::abs(a.style.strokeWidth - b.style.strokeWidth) > 0.00001) return false;
    if (!fuzzyTransformEquals(a.transform.localToCanvas, b.transform.localToCanvas)) return false;

    for (size_t i = 0; i < a.path.commands.size(); ++i) {
        const auto& ac = a.path.commands[i];
        const auto& bc = b.path.commands[i];
        if (ac.type != bc.type) return false;
        if (!fuzzyPointEquals(ac.p1, bc.p1)) return false;
        if (!fuzzyPointEquals(ac.p2, bc.p2)) return false;
        if (!fuzzyPointEquals(ac.p3, bc.p3)) return false;
    }
    return true;
}
