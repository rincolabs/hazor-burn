#pragma once

#include "core/LayerTreeNode.hpp"

#include <algorithm>

#include <QPointF>
#include <QSize>
#include <QTransform>

// The one derivation of "where is this shape layer's geometry, really".
//
// A shape layer carries its placement in TWO fields that each hold part of the
// answer, and getting the composition wrong is silent: the shape renders in one
// place and is cut in another.
//
//   * ShapeData::transform.localToCanvas is where the shape was last BAKED.
//     A resize/rotate folds into it (placement::writeNodePlacement with
//     Mode::Bake, transform/NodePlacement.hpp), which also resets
//     node->transform to the matching natural base.
//   * LayerTreeNode::transform is the raster sprite's placement. A plain MOVE
//     only writes this one and never touches localToCanvas.
//
// So neither field alone places the geometry, and naively composing both
// double-applies the baked part. `naturalBase()^-1` cancels exactly the part of
// accumulatedTransform() that localToCanvas already carries, which is what
// makes one formula correct both at rest and mid-gesture.
//
// This used to be re-derived independently in ShapeVectorRenderer::renderSprite
// (what you see), cam::resolveJobSnapshot (what gets cut) and
// CanvasView::pickLayerAtScreenPos (what you can click) — three chances for the
// three to disagree. It lives here instead, as a header-only helper, because
// cam_lib may not link the renderer or the engine.
//
// `shapeNdcCentre` is the centre of the shape's own canvas-NDC geometry —
// objbounds::shapeNdcCentre(data) for callers that can include the engine, and
// the centre of the converted on-curve geometry for cam_lib, which cannot. The
// two agree: both are the centre of the same path's bounding rect.
namespace shapegeom {

// A shape layer's RESTING placement: the [-1,1]² layer quad mapped onto the
// shape's canvas-NDC bounds. ShapeLayerUpdater::rasterTransformForShape() — the
// code that actually writes node->transform on every raster rebuild — calls
// THIS, so at rest the two are bit-identical rather than merely close.
inline QTransform naturalBase(QPointF shapeNdcCentre, QSize rasterPx, QSize docPx)
{
    QTransform t;
    t.setMatrix(static_cast<double>(rasterPx.width()) / std::max(1, docPx.width()), 0.0, 0.0,
                0.0, static_cast<double>(rasterPx.height()) / std::max(1, docPx.height()), 0.0,
                shapeNdcCentre.x(), shapeNdcCentre.y(),
                1.0);
    return t;
}

// How far the user has displaced the layer since its last bake, including
// everything its parent groups contribute.
//
// Falls back to parentAccumulatedTransform() when there is no raster to derive
// a natural base from (a shape layer created but not yet rendered): there is
// then nothing of this node's own placement inside localToCanvas to cancel, so
// only what the ancestors add may be composed on top.
inline QTransform visualDelta(const LayerTreeNode& node,
                              QPointF shapeNdcCentre,
                              QSize rasterPx,
                              QSize docPx)
{
    if (rasterPx.isEmpty() || docPx.isEmpty())
        return node.parentAccumulatedTransform();
    const QTransform base = naturalBase(shapeNdcCentre, rasterPx, docPx);
    bool invertible = false;
    const QTransform invBase = base.inverted(&invertible);
    if (!invertible)
        return node.parentAccumulatedTransform();
    return invBase * node.accumulatedTransform();
}

// The FULL local-shape-space -> canvas-NDC transform: what pathops::Operand,
// geometry::convertVectorPath and any hit test need.
inline QTransform localToNdc(const LayerTreeNode& node,
                             const QTransform& localToCanvas,
                             QPointF shapeNdcCentre,
                             QSize rasterPx,
                             QSize docPx)
{
    return localToCanvas * visualDelta(node, shapeNdcCentre, rasterPx, docPx);
}

} // namespace shapegeom
