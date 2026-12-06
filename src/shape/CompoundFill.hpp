#pragma once

#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "shape/ShapeNodeGeometry.hpp"
#include "shape/VectorPathPainter.hpp"

#include <QPainterPath>
#include <QSize>
#include <functional>

// The fill of a CompoundPath group: painted once from the merged geometry of
// every contour, so a hole stays a hole. Header-only -- cam-tests links the
// CPU compositor and must not pull in the engine.
namespace compoundfill {

using NodeFilter = std::function<bool(const LayerTreeNode*)>;

// Where a contour is DRAWN, in canvas NDC (shapegeom::visualDelta owns the
// formula). Empty when the node is not a shape.
inline QPainterPath contourNdcPath(const LayerTreeNode& node, QSize docPx)
{
    const Layer* layer = node.layer.get();
    if (!layer || !layer->shapeData)
        return {};
    const ShapeData& data = *layer->shapeData;
    const QPainterPath resting =
        data.transform.localToCanvas.map(vectorpath::toPainterPath(data.path));
    if (resting.isEmpty())
        return resting;
    const QTransform delta = shapegeom::visualDelta(
        node, resting.boundingRect().center(), layer->spriteFootprintPx(), docPx);
    return delta.map(resting);
}

// The contour whose paint is the part's: its outline. Toggling a hole's fill
// therefore does nothing, which is what a hole means.
inline const LayerTreeNode* paintOwner(const LayerTreeNode& group)
{
    const LayerTreeNode* outer = nullptr;
    const LayerTreeNode* any = nullptr;
    const std::function<void(const LayerTreeNode&)> walk =
        [&](const LayerTreeNode& node) {
            for (const auto& child : node.children) {
                if (!child) continue;
                if (child->type == LayerTreeNode::Type::Group) {
                    walk(*child);
                    continue;
                }
                if (!child->layer || !child->layer->shapeData) continue;
                if (!any) any = child.get();
                if (!outer && child->contourRole == geometry::ContourRole::Outer)
                    outer = child.get();
            }
        };
    walk(group);
    return outer ? outer : any;
}

struct Paint {
    bool enabled = false;
    QColor color;
    bool antiAlias = true;
    Qt::FillRule fillRule = Qt::WindingFill;
};

inline Paint paintOf(const LayerTreeNode& group)
{
    Paint paint;
    const LayerTreeNode* owner = paintOwner(group);
    if (!owner) return paint;
    const ShapeData& data = *owner->layer->shapeData;
    paint.enabled = data.style.fillEnabled;
    paint.color = data.style.fillColor;
    paint.antiAlias = data.style.antiAlias;
    paint.fillRule = data.path.fillRule;
    return paint;
}

// The part's merged geometry in canvas NDC, in child order, as
// cam::appendCompoundPath merges it. Only closed contours contribute.
inline QPainterPath mergedNdcPath(const LayerTreeNode& group, QSize docPx,
                                  const NodeFilter& include = {})
{
    QPainterPath merged;
    merged.setFillRule(paintOf(group).fillRule);

    const std::function<void(const LayerTreeNode&)> collect =
        [&](const LayerTreeNode& node) {
            for (const auto& child : node.children) {
                if (!child || !child->visible) continue;
                if (child->type == LayerTreeNode::Type::Group) {
                    collect(*child);
                    continue;
                }
                if (include && !include(child.get())) continue;
                if (!child->layer || !child->layer->shapeData) continue;
                if (!child->layer->shapeData->path.closed) continue;
                const QPainterPath contour = contourNdcPath(*child, docPx);
                if (!contour.isEmpty())
                    merged.addPath(contour);
            }
        };
    collect(group);
    return merged;
}

// What changes the fill without rebuilding any child's own sprite: a contour
// appearing, vanishing, reordered, hidden or repainted.
inline quint64 structureKey(const LayerTreeNode& group)
{
    quint64 key = 1469598103934665603ull;
    const auto mix = [&key](quint64 value) {
        key = (key ^ value) * 1099511628211ull;
    };
    mix(group.children.size());
    for (const auto& child : group.children) {
        if (!child) { mix(0); continue; }
        mix(static_cast<quint64>(child->id));
        mix(child->visible ? 1u : 0u);
        const Layer* layer = child->layer.get();
        const ShapeData* data = layer ? layer->shapeData.get() : nullptr;
        if (!data) { mix(0); continue; }
        mix(data->style.fillEnabled ? 1u : 0u);
        mix(data->style.fillColor.rgba());
        mix(static_cast<quint64>(data->path.fillRule));
        mix(data->path.closed ? 1u : 0u);
        mix(data->path.commands.size());
    }
    return key;
}

} // namespace compoundfill
