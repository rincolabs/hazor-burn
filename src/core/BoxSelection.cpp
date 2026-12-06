#include "BoxSelection.hpp"
#include "Document.hpp"
#include "LayerTreeNode.hpp"
#include "transform/TransformController.hpp"

#include <QPolygonF>

namespace BoxSelection {

std::set<int> findLayersInRect(const Document* doc, const QRectF& canvasRect,
                               Mode mode)
{
    std::set<int> candidates;

    if (!doc) return candidates;

    const QPolygonF bandPoly(canvasRect);

    auto flat = doc->flatten();
    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
        auto* node = flat[i];
        // Effective visibility, not node->visible: an object inside a hidden
        // group is not on screen, and the hit-test already refuses to click
        // it, so the band must not hand back something the user cannot see.
        if (!node->isEffectivelyVisible()) continue;
        if (node->type != LayerTreeNode::Type::Layer) continue;
        if (!node->layer) continue;
        if (node->isPositionLocked()) continue;

        // The frame is an ORIENTED quad, so both tests run against the
        // polygon. Testing the quad's AABB instead would claim a rotated
        // object whose empty corner is the only thing the band overlaps.
        const QPolygonF corners = TransformController::cornersFromNode(node, doc->size);
        if (corners.isEmpty()) continue;

        bool claimed = false;
        if (mode == Mode::Contain) {
            // The band is convex, so a convex quad lies inside it exactly
            // when all four vertices do.
            claimed = true;
            for (const QPointF& corner : corners) {
                if (!canvasRect.contains(corner)) {
                    claimed = false;
                    break;
                }
            }
        } else {
            claimed = bandPoly.intersects(corners);
        }

        if (claimed)
            candidates.insert(i);
    }

    return candidates;
}

} // namespace BoxSelection
