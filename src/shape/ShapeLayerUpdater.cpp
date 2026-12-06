#include "ShapeLayerUpdater.hpp"

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "engine/ShapeRenderer.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "transform/ObjectBounds.hpp"

#include <QDebug>
#include <algorithm>

// This writes node->transform on every raster rebuild, so it IS the shape's
// natural base by definition — and shapegeom::naturalBase is the formula every
// consumer cancels against. Computing it twice (here in float, there in double)
// left a sub-pixel residue in every "how far has the user moved this" delta, so
// there is one computation: this function is the writer, shapegeom is the
// formula.
QTransform ShapeLayerUpdater::rasterTransformForShape(const ShapeData& data,
                                                      const QSize& footprintPx,
                                                      const QSize& documentSize)
{
    return shapegeom::naturalBase(objbounds::shapeNdcCentre(data),
                                  footprintPx, documentSize);
}

bool ShapeLayerUpdater::rebuildShapeRaster(Document& document, LayerTreeNode& node)
{
    if (!node.layer || !node.layer->shapeData)
        return false;

    QSize footprint;
    QImage rendered = ShapeRenderer::render(*node.layer->shapeData, document.size,
                                           node.isCompoundContour(), &footprint);
    // Null only for geometry with nothing to draw now that a sprite past the
    // caps is downscaled rather than refused (engine/ShapeRenderer.cpp).
    if (rendered.isNull())
        return false;

    rendered = rendered.convertToFormat(QImage::Format_RGBA8888);
    node.layer->cpuImage = rendered;
    node.layer->shapeSpriteFootprint =
        (footprint == rendered.size()) ? QSize() : footprint;
    node.transform = rasterTransformForShape(*node.layer->shapeData,
                                             node.layer->spriteFootprintPx(),
                                             document.size);
    node.layer->textureOutdated = true;
    node.layer->shapeCache.dirty = true;
    node.invalidateEffects();
    node.thumbnailDirty = true;
    return true;
}
