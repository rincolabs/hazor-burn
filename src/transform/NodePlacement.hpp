#pragma once

#include <QTransform>

class Document;
class LayerTreeNode;

// The one gate for "this object is now HERE".
//
// A node's placement is not one field. A raster or a group carries it entirely
// in LayerTreeNode::transform; a shape layer splits it between that transform
// (the sprite's placement) and ShapeData::transform::localToCanvas (where the
// geometry was last baked). Three sites used to write it, and each forgot a
// different thing: a resize folded the matrix into the geometry but left
// ShapeStyle::strokeWidth at its old absolute thickness, and left `sides`,
// `points` and the arrow ratios describing a shape the user no longer sees.
//
// This is the equivalent of Inkscape's SPItem::doWriteTransform + the per-type
// set_transform() overrides: one entry point that knows, per node type, which
// fields a new placement touches and what else has to move with it.
//
// What deliberately does NOT move with a placement here: ShapeStyle::strokeWidth.
// Inkscape scales it by the transform's descrim() under /options/transform/stroke,
// because there a stroke is artwork. In Hazor Burn it is the width the CUT LINE
// is drawn at — a line weight, not geometry — so resizing a part must not
// thicken it. (The unrelated half of that problem stands: strokeWidth is a
// canvas-NDC scalar, so it has no defined millimetre value on a non-square
// document and its physical thickness still follows Document::size. Only moving
// geometry to microns fixes that, and nothing here pretends otherwise.)
//
// Undo/redo does NOT come through here either. A command restores a RECORDED
// state rather than deciding a placement, and re-baking on the way back would
// make undo lossy.
namespace placement {

enum class Mode {
    // The matrix IS the placement: nothing is re-resolved. Raster layers,
    // groups, text, and a shape layer that was only MOVED (a pure translation
    // needs no new raster and must not disturb the geometry).
    Store,
    // A shape layer that was resized or rotated: fold the gesture into the
    // geometry, re-rasterize at the new scale so it stays crisp, and reset
    // node->transform to the matching natural base. A no-op for other types,
    // which have nothing to re-resolve.
    Bake
};

struct Policy {
    Mode mode = Mode::Store;

    // Absorb the axis-aligned part of the gesture into the primitive's own
    // local bounds, so a parametric ellipse/polygon/star/arrow keeps being
    // described by its parameters instead of by a matrix they cannot see.
    // Geometry-preserving by construction, and skipped unless provably so.
    bool absorbParametric = true;
};

// Writes `newLocalTransform` as `node`'s local placement and applies whatever
// else `policy` says moves with it. Returns true when the geometry was
// re-resolved (a Bake that did work) — the caller then has a new ShapeData and
// a new cpuImage to put in its undo command. Store always succeeds silently and
// returns false.
bool writeNodePlacement(Document& doc, LayerTreeNode& node,
                        const QTransform& newLocalTransform,
                        const Policy& policy);

} // namespace placement
