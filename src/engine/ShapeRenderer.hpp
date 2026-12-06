#pragma once

#include <QImage>
#include <QPainterPath>
#include <QPointF>
#include "core/ShapeTypes.hpp"
#include "ShapeVectorRenderer.hpp"

class ShapeRenderer {
public:
    // `suppressFill` for a contour of a compound part: the fill is the part's
    // (shape/CompoundFill.hpp), and a contour's own would cover its holes.
    //
    // `footprintPx` reports the sprite's extent in DOCUMENT pixels — the rect
    // its quad maps to, which is what places the layer. It is NOT always the
    // returned image's size: a footprint past the sprite caps is rasterized
    // downscaled rather than refused, so a caller that writes the node's
    // placement must pass this and use it (see Layer::spriteFootprintPx).
    static QImage render(const ShapeData& data, QSize canvasSize,
                         bool suppressFill = false, QSize* footprintPx = nullptr);

    // The canvas-NDC rect the SPRITE has to cover: the geometry, plus half a
    // stroke, plus a couple of pixels for the antialias fringe. This is the
    // texture's footprint and nothing else — it is deliberately NOT "the bounds
    // of the object" (ask objbounds for that; see transform/ObjectBounds.hpp),
    // which is what it used to get read as.
    //
    // The margin is in PIXELS, converted through `docPx`, not a fixed slice of
    // NDC. The old 0.01 NDC was 1% of half the document on both axes — 1.5 mm
    // of padding per side on a 300 mm sheet, paid for in texture memory on
    // every shape layer, and anisotropic in physical terms on a non-square
    // document. Both margins are symmetric, so the rect's CENTRE — the anchor
    // shapegeom::naturalBase is defined about — is unchanged by either.
    static QRectF spritePaddedBounds(const ShapeData& data, QSize docPx);

    // The sprite's extent in DOCUMENT pixels, answered without rasterizing:
    // what Layer::shapeSpriteFootprint has to hold when a raster is RESTORED
    // rather than rebuilt (undo, a cancelled live preview).
    static QSize spriteFootprintPx(const ShapeData& data, QSize canvasSize);

    // The same slack, per axis, for callers that have to pad a rect they
    // derived themselves — the live sprite in ShapeVectorRenderer pads the
    // bounds of the path AFTER the in-flight gesture, not the resting ones.
    static QPointF spriteMarginNdc(const ShapeData& data, QSize docPx);

    static QPainterPath pathForShape(const ShapeData& data) {
        return ShapeVectorRenderer::buildPath(data);
    }
    static QRectF shapeBounds(const ShapeData& data) {
        return pathForShape(data).boundingRect();
    }
};
