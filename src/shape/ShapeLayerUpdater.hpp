#pragma once

#include "core/ShapeTypes.hpp"

class Document;
class LayerTreeNode;

class ShapeLayerUpdater {
public:
    // `footprintPx` is the sprite's extent in document pixels — what
    // ShapeRenderer::render reports through its out-param and what
    // Layer::spriteFootprintPx() answers, NOT the raster's own size, which a
    // capped sprite renders smaller.
    static QTransform rasterTransformForShape(const ShapeData& data,
                                              const QSize& footprintPx,
                                              const QSize& documentSize);

    // Does NOT bump Document::compositionGeneration: a batch edit (import,
    // boolean, ungroup) rebuilds thousands of rasters and one bump per object
    // threw away every projection and composite cache thousands of times. The
    // CALLER bumps, once per edit — see AGENTS §5 invariant 4.
    static bool rebuildShapeRaster(Document& document, LayerTreeNode& node);
};
