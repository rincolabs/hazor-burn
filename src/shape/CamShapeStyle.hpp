#pragma once

#include <QBrush>
#include <QColor>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <algorithm>
#include <cmath>

// How ONE object is drawn in CAM display mode: a contour in its operation's
// semantic colour, plus a dotted interior when a Fill operation owns it.
// Resolved elsewhere (renderer/CamStyleResolver.hpp) and applied here, so the
// rasterizer stays free of Document/Theme/Operation knowledge and cam-tests
// can keep linking it. Header-only for the same reason as CompoundFill.hpp.
namespace camstyle {

struct Style {
    // 0 means "Original mode": nothing below applies. Any other value is a
    // hash of the whole style, which the sprite caches key on.
    quint64 key = 0;
    bool hasContour = false;
    bool hasStipple = false;
    bool dashed = false;
    double contourWeight = 1.0; // multiple of the base line weight
    QColor contour;
    QColor stipple;
};

// Line weights and dot pitch of the CAM look, in DOCUMENT pixels.
struct Metrics {
    double strokeDocPx = 1.0;
    double dotDocPx = 1.0;
    double pitchDocPx = 1.0;
};

// Zoom quantized to octaves, never below 1. Octaves keep the pattern from
// drifting while the zoom eases, and the floor of 1 keeps every line at least
// a document pixel wide — thinner than that the CPU projection, which is
// composited at document resolution, could not represent it and the canvas
// would pop between the live and idle render paths.
inline double lodScale(float zoom)
{
    const double inverse = zoom > 0.0f ? 1.0 / static_cast<double>(zoom) : 1.0;
    return std::clamp(std::pow(2.0, std::round(std::log2(std::max(1.0, inverse)))),
                      1.0, 64.0);
}

inline Metrics metricsFor(float zoom)
{
    const double scale = lodScale(zoom);
    return Metrics{1.1 * scale, 1.8 * scale, 9.0 * scale};
}

// Canvas NDC spans [-1,1] over the whole document, so one document pixel is
// 2/width of it (the x axis, matching how ShapeData::style carries a single
// stroke width for both).
inline double ndcPerDocPx(QSize documentSize)
{
    return 2.0 / std::max(1, documentSize.width());
}

// `painter` must already map canvas NDC to its device.
inline void strokeContour(QPainter& painter, const QPainterPath& ndcPath,
                          const QColor& color, double widthNdc, bool dashed)
{
    QPen pen(color);
    pen.setWidthF(widthNdc);
    pen.setJoinStyle(Qt::RoundJoin);
    // Flat caps on a dash: round ones add half a width at both ends of every
    // dash, which closes the gaps the Score pattern is read by.
    pen.setCapStyle(dashed ? Qt::FlatCap : Qt::RoundCap);
    if (dashed)
        pen.setDashPattern({3.0, 2.4});
    painter.strokePath(ndcPath, pen);
}

// The Fill operation's dotted interior: ONE tile, applied as a texture brush
// through the path as a clip. The dot count follows the painted area instead
// of the document's, nothing is allocated per dot, and the path's own fill
// rule leaves holes empty — which is the whole reason this clips rather than
// walking a grid and testing containment.
inline void fillStipple(QPainter& painter, const QPainterPath& ndcPath,
                        const QColor& color, double pitchNdc, double dotNdc)
{
    if (ndcPath.isEmpty() || !color.isValid() || color.alpha() == 0)
        return;

    const QTransform& ndcToDevice = painter.transform();
    const double deviceScale = std::hypot(ndcToDevice.m11(), ndcToDevice.m12());
    if (deviceScale <= 0.0)
        return;

    const int pitch = std::clamp(static_cast<int>(std::lround(pitchNdc * deviceScale)),
                                 3, 256);
    const double dot = std::clamp(dotNdc * deviceScale, 1.0, pitch * 0.6);

    QImage tile(pitch, pitch, QImage::Format_ARGB32_Premultiplied);
    tile.fill(Qt::transparent);
    {
        QPainter tilePainter(&tile);
        tilePainter.setRenderHint(QPainter::Antialiasing, true);
        tilePainter.setPen(Qt::NoPen);
        tilePainter.setBrush(color);
        tilePainter.drawEllipse(QPointF(pitch * 0.5, pitch * 0.5),
                                dot * 0.5, dot * 0.5);
    }

    QPaintDevice* device = painter.device();
    if (!device)
        return;

    painter.save();
    painter.setClipPath(ndcPath);
    // Device space from here on: the brush then tiles on the sprite's own
    // pixel grid, so the dots cannot shimmer as the object is re-rasterized.
    painter.resetTransform();
    painter.setPen(Qt::NoPen);
    painter.setBrush(QBrush(tile));
    painter.drawRect(QRect(0, 0, device->width(), device->height()));
    painter.restore();
}

} // namespace camstyle
