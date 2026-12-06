#pragma once

#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeRenderer.hpp"

#include <algorithm>

// Small predicates every shape-layer creation path has to agree on. They used
// to be file-static in ImageController.cpp, which was fine while that file was
// the only creator of shape layers; the vector operations (Combine, Break
// Apart, the booleans, Division, Cut Path) are creators too, and a second copy
// of "does this shape have usable geometry" is exactly the kind of drift that
// lets one entry point accept a degenerate path another rejects.
namespace shapeutil {

inline ShapeData normalized(ShapeData data)
{
    data.style.strokeWidth = std::max(0.0, data.style.strokeWidth);
    return data;
}

// Rejects geometry too small to be a real object. A closed shape needs extent
// in BOTH axes (a zero-height rectangle bounds no area); an open path needs it
// in only one, since a straight horizontal line is perfectly valid to engrave.
inline bool hasGeometry(const ShapeData& data)
{
    constexpr qreal kMinShapeExtent = 0.001;
    if (data.path.commands.empty())
        return false;
    const QRectF bounds = ShapeRenderer::shapeBounds(data);
    if (data.path.closed)
        return bounds.width() >= kMinShapeExtent && bounds.height() >= kMinShapeExtent;
    return bounds.width() >= kMinShapeExtent || bounds.height() >= kMinShapeExtent;
}

// "Rectangle", "Rectangle 2", ... — the next free name for a shape of this
// kind in `doc`.
inline QString nextLayerName(const Document* doc, const ShapeData& data)
{
    const QString base = data.autoName();
    int maxSuffix = 0;
    if (doc) {
        for (auto* node : doc->flatten()) {
            if (!node || !node->layer || !node->layer->shapeData) continue;
            const QString name = node->name.isEmpty() ? node->layer->name : node->name;
            if (name == base) {
                maxSuffix = std::max(maxSuffix, 1);
            } else if (name.startsWith(base + QLatin1Char(' '))) {
                bool ok = false;
                const int suffix = name.mid(base.size() + 1).toInt(&ok);
                if (ok) maxSuffix = std::max(maxSuffix, suffix);
            }
        }
    }
    return maxSuffix == 0 ? base
                          : QStringLiteral("%1 %2").arg(base).arg(maxSuffix + 1);
}

} // namespace shapeutil
