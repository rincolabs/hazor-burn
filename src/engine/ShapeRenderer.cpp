#include "ShapeRenderer.hpp"
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <cstdint>

// Pixels of slack per side for the antialias fringe. Qt's antialiased raster
// engine spreads coverage about a pixel past the geometric edge; two is that
// plus one for the floor/ceil the NDC->pixel conversion below does.
constexpr double kSpriteAntialiasPaddingPx = 2.0;

QPointF ShapeRenderer::spriteMarginNdc(const ShapeData& data, QSize docPx)
{
    const double strokeMargin =
        data.style.strokeEnabled ? std::max(0.0, data.style.strokeWidth) * 0.5 : 0.0;
    // Canvas NDC spans [-1,1] over the whole document on both axes, so one
    // pixel is 2/docPx of it — different per axis on a non-square document,
    // which is exactly why a single NDC constant could not express "2 px".
    return QPointF(
        strokeMargin + kSpriteAntialiasPaddingPx * 2.0 / std::max(1, docPx.width()),
        strokeMargin + kSpriteAntialiasPaddingPx * 2.0 / std::max(1, docPx.height()));
}

QRectF ShapeRenderer::spritePaddedBounds(const ShapeData& data, QSize docPx)
{
    QPainterPath path = pathForShape(data);
    if (path.isEmpty())
        return QRectF();

    const QPointF m = spriteMarginNdc(data, docPx);
    return path.boundingRect().adjusted(-m.x(), -m.y(), m.x(), m.y());
}

namespace {

// Padded NDC bounds -> pixel rect at the document's own density. `unfloored`
// reports the top-left before the floor, which is what the painter transform
// is anchored to.
QRect pixelRectFor(const QRectF& ndcBounds, QSize canvasSize, QPointF* unfloored)
{
    if (canvasSize.isEmpty() || ndcBounds.isEmpty())
        return {};

    const double cw = canvasSize.width();
    const double ch = canvasSize.height();

    const double pixelLeft   = (ndcBounds.left() + 1.0) * 0.5 * cw;
    const double pixelTop    = (1.0 - ndcBounds.bottom()) * 0.5 * ch;
    const double pixelRight  = (ndcBounds.right() + 1.0) * 0.5 * cw;
    const double pixelBottom = (1.0 - ndcBounds.top()) * 0.5 * ch;

    const int pw = static_cast<int>(std::ceil(pixelRight - pixelLeft));
    const int ph = static_cast<int>(std::ceil(pixelBottom - pixelTop));
    if (pw < 1 || ph < 1)
        return {};

    if (unfloored)
        *unfloored = QPointF(pixelLeft, pixelTop);
    return QRect(static_cast<int>(std::floor(pixelLeft)),
                 static_cast<int>(std::floor(pixelTop)), pw, ph);
}

} // namespace

// One floor/ceil derivation of "where the quad goes", shared by render() and
// the callers that have to answer it without rasterizing. The two differing by
// a pixel would displace every shape a restore puts back (ModifyShapeCommand)
// relative to the one that rasterized it.
QSize ShapeRenderer::spriteFootprintPx(const ShapeData& data, QSize canvasSize)
{
    return pixelRectFor(spritePaddedBounds(data, canvasSize), canvasSize, nullptr)
        .size();
}

QImage ShapeRenderer::render(const ShapeData& data, QSize canvasSize,
                             bool suppressFill, QSize* footprintPx)
{
    if (footprintPx)
        *footprintPx = QSize();

    const double cw = canvasSize.width();
    const double ch = canvasSize.height();

    QPointF unfloored;
    const QRect pixelRect =
        pixelRectFor(spritePaddedBounds(data, canvasSize), canvasSize, &unfloored);
    if (pixelRect.isEmpty())
        return QImage();

    const double pixelLeft = unfloored.x();
    const double pixelTop  = unfloored.y();
    const int pw = pixelRect.width();
    const int ph = pixelRect.height();

    // The FOOTPRINT is what places the quad (shapegeom::naturalBase), so it is
    // reported at full document density even when the raster below is rendered
    // smaller than it.
    if (footprintPx)
        *footprintPx = pixelRect.size();

    // Past these caps this used to return a null image, and every caller read
    // that as "no object": ShapeLayerUpdater::rebuildShapeRaster failed and
    // makeVectorNode dropped the node outright, so a path whose PREVIEW did not
    // fit vanished from the document with its geometry perfectly intact.
    // Downscale the raster instead — a softer preview is correct, a missing
    // object never is. From here the image size and the footprint can differ,
    // which is why only Layer::spriteFootprintPx() may size a shape's quad.
    constexpr int kMaxShapeRenderDim = 8192;
    constexpr int64_t kMaxShapeRenderPixels = 64LL * 1024LL * 1024LL;
    double fit = 1.0;
    if (pw > kMaxShapeRenderDim)
        fit = std::min(fit, static_cast<double>(kMaxShapeRenderDim) / pw);
    if (ph > kMaxShapeRenderDim)
        fit = std::min(fit, static_cast<double>(kMaxShapeRenderDim) / ph);
    const double fittedPixels = static_cast<double>(pw) * ph * fit * fit;
    if (fittedPixels > static_cast<double>(kMaxShapeRenderPixels))
        fit *= std::sqrt(static_cast<double>(kMaxShapeRenderPixels) / fittedPixels);

    int iw = pw;
    int ih = ph;
    if (fit < 1.0) {
        // Floor, never round: the caps are a memory ceiling and rounding up
        // would step back over the one we just fitted under.
        iw = std::clamp(static_cast<int>(std::floor(pw * fit)), 1, pw);
        ih = std::clamp(static_cast<int>(std::floor(ph * fit)), 1, ph);
    }

    QImage img(iw, ih, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);

    QPainter p(&img);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    p.setRenderHint(QPainter::Antialiasing, data.style.antiAlias);

    // Set up transform: canvas NDC -> pixel within this cropped image.
    // Keep this explicit; chained QTransform operations are easy to get
    // subtly wrong and can make the cropped thumbnail look fully filled.
    QTransform xf;
    xf.setMatrix(cw * 0.5, 0.0, 0.0,
                 0.0, -ch * 0.5, 0.0,
                 cw * 0.5 - pixelLeft,
                 ch * 0.5 - pixelTop,
                 1.0);
    // The per-axis ratio rather than `fit`, so the drawn content covers the
    // downscaled image exactly as it covered the full-density one — the quad
    // mapping assumes the raster fills its footprint.
    if (iw != pw || ih != ph) {
        xf *= QTransform::fromScale(static_cast<double>(iw) / pw,
                                    static_cast<double>(ih) / ph);
    }
    p.setTransform(xf);

    QPainterPath path = pathForShape(data);

    if (data.path.closed && data.style.fillEnabled && !suppressFill) {
        p.fillPath(path, data.style.fillColor);
    }

    if (data.style.strokeEnabled && data.style.strokeWidth > 0.0) {
        QPen pen(data.style.strokeColor);
        pen.setWidthF(data.style.strokeWidth);
        pen.setJoinStyle(Qt::RoundJoin);
        pen.setCapStyle(data.path.closed ? Qt::SquareCap : Qt::RoundCap);
        p.strokePath(path, pen);
    }

    p.end();
    return img;
}
