#include "ObjectBounds.hpp"

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeVectorRenderer.hpp"
#include "shape/PathOps.hpp"
#include "shape/ShapeNodeGeometry.hpp"

#include <QPolygonF>

#include <algorithm>
#include <functional>

namespace objbounds {

namespace {

// The unit quad in layer NDC — the geometry space of everything that is not a
// shape, and the fall-back for a shape with no usable path.
const QRectF kLayerQuad(-1.0, -1.0, 2.0, 2.0);

// `rect` as the transform that maps the unit quad (-1..1) onto it. No Y flip:
// both sides are already in NDC, where Y grows upward.
QTransform rectFrame(const QRectF& rect)
{
    QTransform t;
    t.setMatrix(rect.width() * 0.5, 0.0, 0.0,
                0.0, rect.height() * 0.5, 0.0,
                rect.center().x(), rect.center().y(),
                1.0);
    return t;
}

// A raster layer's content pixels as a rect in layer NDC. Tile-tracked for
// rasterStorage (dab) layers and a cached alpha scan for flat ones, so a flat
// layer with transparency (pasted pixels, erased regions) hugs its content the
// way a dab layer does. Returns the full quad when the content covers the layer
// or when there is nothing to measure.
QRectF rasterContentQuad(const Layer* layer)
{
    QRectF bounds;
    QSizeF baseSize;
    if (layer->usesRasterStorage()) {
        bounds = layer->contentImageBounds();
        baseSize = QSizeF(layer->rasterBaseSize());
    } else {
        bounds = QRectF(layer->cpuContentBounds());
        baseSize = QSizeF(layer->cpuImage.size());
    }
    if (bounds.isEmpty() || baseSize.width() <= 0.0 || baseSize.height() <= 0.0)
        return kLayerQuad;
    if (bounds == QRectF(QPointF(0, 0), baseSize))
        return kLayerQuad;

    const qreal left = (bounds.left() / baseSize.width()) * 2.0 - 1.0;
    const qreal right = (bounds.right() / baseSize.width()) * 2.0 - 1.0;
    // Image Y grows downward, NDC Y upward, so the image top is the NDC top.
    const qreal top = 1.0 - (bounds.top() / baseSize.height()) * 2.0;
    const qreal bottom = 1.0 - (bounds.bottom() / baseSize.height()) * 2.0;
    return QRectF(QPointF(left, bottom), QPointF(right, top)).normalized();
}

qreal strokeMargin(const ShapeData& data, BBoxType type)
{
    if (type != BBoxType::Visual || !data.style.strokeEnabled)
        return 0.0;
    return std::max(0.0, data.style.strokeWidth) * 0.5;
}

} // namespace

QPointF shapeNdcCentre(const ShapeData& data)
{
    return ShapeVectorRenderer::buildPath(data).boundingRect().center();
}

QTransform geometryToNdc(const LayerTreeNode* node, const QSize& docPx)
{
    if (!node)
        return {};
    const Layer* layer = node->layer.get();
    if (!layer || !layer->shapeData)
        return node->accumulatedTransform();

    const ShapeData& data = *layer->shapeData;
    return shapegeom::localToNdc(*node, data.transform.localToCanvas,
                                 shapeNdcCentre(data),
                                 layer->spriteFootprintPx(), docPx);
}

QRectF localBounds(const LayerTreeNode* node, BBoxType type)
{
    if (!node || !node->layer)
        return kLayerQuad;
    const Layer* layer = node->layer.get();

    if (layer->shapeData) {
        const ShapeData& data = *layer->shapeData;
        QRectF bounds = data.path.localBounds;
        if (bounds.isEmpty())
            bounds = ShapeVectorRenderer::buildPath(data.path).boundingRect();
        if (bounds.isEmpty())
            return {};   // no geometry to measure — see ndcFrame's fall-back
        // The stroke is painted in canvas NDC, after localToCanvas, so half a
        // stroke is not a LOCAL margin. Converting it here would need the
        // matrix' axis scales; the Visual frame of a shape is therefore only as
        // honest as an isotropic placement makes it, which is why nothing that
        // reports a number asks for it (kUiBBox is Geometric).
        const qreal m = strokeMargin(data, type);
        return m > 0.0 ? bounds.adjusted(-m, -m, m, m) : bounds;
    }

    // Text keeps box semantics: the frame is the text box, not the glyph ink.
    if (layer->textData)
        return kLayerQuad;

    return rasterContentQuad(layer);
}

QTransform ndcFrame(const LayerTreeNode* node, const QSize& docPx, BBoxType type)
{
    if (!node)
        return {};
    const QRectF local = localBounds(node, type);
    // Nothing measurable (a shape layer with an empty path): the node's raw
    // placement is the only honest frame left.
    if (local.isEmpty())
        return node->accumulatedTransform();
    return rectFrame(local) * geometryToNdc(node, docPx);
}

QRectF ndcBounds(const Document& doc, const LayerTreeNode* node, BBoxType type)
{
    if (!node)
        return {};

    QRectF acc;
    bool have = false;
    // `visible`, not isEffectivelyVisible(): the question asked is about this
    // subtree, so an ancestor of `node` being hidden must not empty the answer
    // the caller asked for — but a hidden child inside it contributes nothing.
    const std::function<void(const LayerTreeNode*)> visit = [&](const LayerTreeNode* n) {
        if (!n || !n->visible) return;
        if (n->type == LayerTreeNode::Type::Layer && n->layer) {
            QRectF r;
            const Layer* layer = n->layer.get();
            if (layer->shapeData) {
                // The CURVE's extent, not the oriented box's corners: a
                // rotated object must not report the AABB of its own AABB.
                const ShapeData& data = *layer->shapeData;
                const QTransform xf = geometryToNdc(n, doc.size);
                r = xf.map(pathops::toPainterPath(data.path)).boundingRect();
                const qreal m = strokeMargin(data, type);
                if (!r.isEmpty() && m > 0.0)
                    r = r.adjusted(-m, -m, m, m);
            } else {
                r = ndcFrame(n, doc.size, type).map(QPolygonF(kLayerQuad)).boundingRect();
            }
            if (!r.isEmpty()) {
                acc = have ? acc.united(r) : r;
                have = true;
            }
            return;
        }
        for (const auto& child : n->children)
            visit(child.get());
    };
    visit(node);
    return have ? acc : QRectF();
}

} // namespace objbounds
