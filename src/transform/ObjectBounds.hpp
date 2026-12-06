#pragma once

#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QTransform>

class Document;
class LayerTreeNode;
struct ShapeData;

// The one answer to "what is the box of this object".
//
// Four implementations used to answer it with four different semantics — the
// geometry AABB (the canvas selection box and the W/H fields), an alpha scan of
// the rasterized sprite (snapping), the sprite's padded bounds (the raster size
// and the natural base) and a recursive geometric walk (fabrication numbers).
// On a shape with a 2 mm stroke the drawn box and the snap targets disagreed by
// half a stroke plus the antialias margin, which is the structural cause of
// "the snap grabs a point that is not the corner of the box".
//
// Two questions are genuinely different and both live here, derived from the
// SAME local geometry and the SAME placement matrix:
//
//   * ndcFrame() — the ORIENTED box: the transform whose unit quad (-1..1) maps
//     onto the object's geometry. Resize/rotate handles need the orientation,
//     which an AABB cannot carry.
//   * ndcBounds() — the TIGHT axis-aligned box in canvas NDC. For a shape this
//     bounds the curve itself, not the corners of the oriented box, so a
//     rotated object does not report the AABB of its own AABB.
//
// Hazor Burn fixes the bbox TYPE instead of exposing it as a preference the way
// Inkscape does (`/tools/bounding_box`): every number the user reads or snaps to
// is Geometric, because this is a machine that cuts material and a 2 mm stroke
// must not inflate the declared width of the part by 2 mm. Visual exists for
// painting and invalidation decisions, which do have to cover the ink.
namespace objbounds {

enum class BBoxType {
    Geometric,   // the path / the layer's content quad. The FABRICATION size.
    Visual       // + half a stroke. What the eye sees.
};

// The type every UI surface must use: W/H/X/Y, snapping, align, distribute.
constexpr BBoxType kUiBBox = BBoxType::Geometric;

// A shape's own canvas-NDC centre: the anchor shapegeom::naturalBase is defined
// about, and therefore the one value that must not be derived twice. Taken from
// the GEOMETRY, not from the padded sprite bounds — the sprite's padding is
// symmetric, so the two agree numerically, but only this one stays correct if
// the padding ever changes.
QPointF shapeNdcCentre(const ShapeData& data);

// The matrix from a node's own geometry space to canvas NDC.
//   * shape  -> shapegeom::localToNdc (path space; needs the document size,
//               because the shape's natural base is rasterPx/docPx)
//   * other  -> accumulatedTransform(), whose geometry space is the layer quad
QTransform geometryToNdc(const LayerTreeNode* node, const QSize& docPx);

// The node's geometry IN that space, as a rect in NDC convention (Y up):
//   * shape  -> the path's local bounds; Visual adds half a stroke. Empty when
//               the path has no geometry at all.
//   * raster -> the content sub-rect expressed in layer NDC (-1..1)
//   * text / group -> the full layer quad (-1..1)
// Text keeps box semantics on purpose: the frame is the text box, not the glyph
// ink, because caret and box editing depend on it.
QRectF localBounds(const LayerTreeNode* node, BBoxType type);

// The oriented frame in canvas NDC: localBounds mapped out by geometryToNdc.
QTransform ndcFrame(const LayerTreeNode* node, const QSize& docPx, BBoxType type);

// Tight AABB in canvas NDC. Recursive through Group, skipping invisible
// subtrees. Empty when nothing visible contributes.
QRectF ndcBounds(const Document& doc, const LayerTreeNode* node, BBoxType type);

} // namespace objbounds
