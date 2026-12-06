#pragma once

#include "core/ShapeTypes.hpp"
#include "shape/CamShapeStyle.hpp"
#include <QImage>
#include <QPainterPath>
#include <QTransform>
#include <QRectF>
#include <QSize>

class LayerTreeNode;

struct ShapeSprite {
    QImage image;
    QTransform spriteTransform;
};

class ShapeVectorRenderer {
public:
    static QPainterPath buildPath(const VectorPath& path);
    static QPainterPath buildPath(const ShapeData& data);

    // The path exactly as the live shape sprite is drawn, in canvas NDC.
    static QPainterPath visualPath(const LayerTreeNode& node,
                                   const ShapeData& data,
                                   QSize documentSize);

    static QRectF transformedBounds(const ShapeData& data,
                                    const QTransform& accumulatedTransform);

    // The live sprite for `node`'s shape layer. Takes the NODE rather than a
    // pre-composed matrix because the placement formula needs the node's own
    // raster size and its parent chain — see shapegeom::visualDelta, which owns
    // that formula for every consumer (hit test, CAM, SVG export, this).
    //
    // `cam` non-null re-styles the sprite for CAM display mode
    // (shape/CamShapeStyle.hpp) instead of drawing the shape's own fill and
    // stroke. The sprite is a render cache, so the layer's own pixels and
    // style stay untouched -- which is what makes the mode non-destructive.
    static ShapeSprite renderSprite(const LayerTreeNode& node,
                                    const ShapeData& data,
                                    QSize documentSize,
                                    float zoom,
                                    const QPointF& canvasHalfExtents,
                                    int viewportW,
                                    int viewportH,
                                    const camstyle::Style* cam = nullptr);

    // The CAM-mode sprite of an already-placed canvas-NDC outline: the
    // operation's semantic contour, with its Fill operation's stipple inside.
    //
    // Takes the PATH rather than a node + data because this is what a TEXT
    // layer needs (text/TextGeometry.hpp has already folded its placement in,
    // and a text layer has no baked localToCanvas for shapegeom::visualDelta
    // to cancel). It lives here, next to renderSprite(), so the two share one
    // rasterizer, one set of CAM metrics and one stipple — there is no second
    // dot mechanism anywhere in the app.
    static ShapeSprite renderCamOutlineSprite(const QPainterPath& ndcPath,
                                              QSize documentSize,
                                              float zoom,
                                              const QPointF& canvasHalfExtents,
                                              const camstyle::Style& cam);

    // A CompoundPath group's fill, as a sprite the live GPU path draws under
    // its contours' strokes. Null when the part has no fill.
    // In CAM mode the part's fill is the Fill operation's stipple, and there
    // is no fill at all when no Fill operation owns it.
    static ShapeSprite renderCompoundFillSprite(const LayerTreeNode& group,
                                                QSize documentSize,
                                                float zoom,
                                                const QPointF& canvasHalfExtents,
                                                const camstyle::Style* cam = nullptr);

    static bool sameShapeData(const ShapeData& a, const ShapeData& b);
};
