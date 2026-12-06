#include "TextGeometry.hpp"

#include "TextRenderer.hpp"
#include "TextVectorizer.hpp"
#include "shape/PathOps.hpp"

#include <algorithm>

namespace textgeom {

namespace {

// The layer-image grid the node's transform is fitted to. The rendered
// cpuImage IS that grid (fitTextLayerTransformToImage), so it wins; the
// renderer's own answer is the fallback for a text layer that has not been
// rasterized yet.
QSize imageGridOf(const LayerTreeNode& node)
{
    if (node.layer && !node.layer->cpuImage.isNull())
        return node.layer->cpuImage.size();
    if (node.layer && node.layer->textData)
        return TextRenderer::imageSizeFor(*node.layer->textData, false);
    return QSize();
}

// Layer-image pixels -> the layer's own [-1,1]² quad. Y flips: image pixels
// are Y-down, the quad is Y-up, which is the same convention
// JobSnapshot::buildRasterPayload maps a raster layer's corners with.
QTransform pixelsToLocalQuad(QSize imagePx)
{
    const double w = std::max(1, imagePx.width());
    const double h = std::max(1, imagePx.height());
    QTransform t;
    t.setMatrix(2.0 / w, 0.0, 0.0,
                0.0, -2.0 / h, 0.0,
                -1.0, 1.0, 1.0);
    return t;
}

ShapeStyle styleForText(const TextLayerData& data)
{
    ShapeStyle style;
    style.fillEnabled = true;
    style.fillColor = data.spans.empty() ? QColor(Qt::black) : data.spans.front().color;
    // Glyph outlines bound filled areas; a stroke on top of them would be a
    // second, thicker letter the text never had.
    style.strokeEnabled = false;
    style.strokeWidth = 0.0;
    style.antiAlias = true;
    return style;
}

} // namespace

const Layer::TextVectorCache* derivedOf(const LayerTreeNode& node)
{
    if (!node.layer || !node.layer->textData)
        return nullptr;

    Layer& layer = *node.layer;
    const TextLayerData& data = *layer.textData;

    const QSize grid = imageGridOf(node);
    if (grid.isEmpty())
        return nullptr;

    const std::uint64_t key = textvec::geometryKey(data);
    Layer::TextVectorCache& cache = layer.textVectorCache;
    if (cache.key == key && cache.imagePx == grid)
        return cache.shape ? &cache : nullptr;

    cache = Layer::TextVectorCache{};
    cache.key = key;
    cache.imagePx = grid;

    const textvec::Outlines outlines = textvec::extract(data);
    if (!outlines.valid)
        return nullptr;

    ShapeData shape;
    // Exact: an affine map of Bézier control points, so the curves the font
    // describes survive into the quad unchanged. Never flattened here — the
    // CAM resolve flattens once, at the final scale, where the tolerance
    // means micrometres of material.
    shape.path = pathops::transformed(outlines.path, pixelsToLocalQuad(grid));
    shape.path.fillRule = outlines.path.fillRule;
    shape.path.closed = outlines.path.closed;
    shape.style = styleForText(data);
    shape.transform.localToCanvas = QTransform();
    shape.metadata.presetId = QStringLiteral("path");

    cache.shape = std::make_shared<const ShapeData>(std::move(shape));
    cache.substitutedFamilies = outlines.substitutedFamilies;
    return &cache;
}

QPainterPath visualPath(const LayerTreeNode& node)
{
    const Layer::TextVectorCache* derived = derivedOf(node);
    if (!derived || !derived->shape)
        return {};
    return localToNdc(node).map(pathops::toPainterPath(derived->shape->path));
}

} // namespace textgeom
