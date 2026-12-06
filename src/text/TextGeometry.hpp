#pragma once

#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"

#include <QPainterPath>
#include <QTransform>

// "Where is this text layer's geometry, really" — the text counterpart of
// shape/ShapeNodeGeometry.hpp, and for the same reason: the answer must be
// derived in ONE place or the glyphs render in one spot and are cut in
// another.
//
// A text layer is placed exactly like a raster sprite: `node->transform`
// (times its parents') maps the layer's [-1,1]² quad onto the cpuImage
// TextRenderer produced, 1:1 in document pixels — CanvasView::
// fitTextLayerTransformToImage keeps it that way after every re-render, and
// bakeTextLayerResolution folds a resize into the FONT SIZE rather than
// scaling the sprite. So there is no baked `localToCanvas` to cancel the way
// a shape layer has (no shapegeom::visualDelta here): the glyph outlines are
// expressed in that same quad, and the node's accumulated transform places
// them. One formula, and it is the one the canvas already draws the text
// with.
namespace textgeom {

// The derived glyph geometry of `node`, rebuilt only when a property that
// changes the outlines moved (Layer::TextVectorCache's own key). Returns
// nullptr when `node` is not a text layer, or when its text yields no
// outlines at all (empty, or nothing but spaces) — which the CAM resolve
// reports as an unresolved object rather than cutting nothing silently.
//
// UI-thread only: it populates the layer's derived cache. The off-thread CPU
// projection never calls this — it reads the sprite the UI thread already
// baked, exactly as it does for a compound part's fill.
const Layer::TextVectorCache* derivedOf(const LayerTreeNode& node);

// local-text-space -> canvas-NDC for `node`. Trivial by construction (see the
// namespace comment), named anyway so every consumer goes through the same
// statement of it instead of reaching for accumulatedTransform() and leaving
// the next reader to wonder whether something is missing.
inline QTransform localToNdc(const LayerTreeNode& node)
{
    return node.accumulatedTransform();
}

// The glyph outlines in canvas NDC: what the CAM-mode sprite strokes and
// stipples, and what Convert to Path emits. Empty when there is no geometry.
QPainterPath visualPath(const LayerTreeNode& node);

} // namespace textgeom
