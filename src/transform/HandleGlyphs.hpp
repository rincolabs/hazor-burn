#pragma once

#include <QPointF>
#include <QPolygonF>

#include <vector>

// The art of Inkscape's selector handles, as plain geometry.
//
// Ported from inkscape/src/display/control/ctrl-handle-rendering.cpp
// (draw_carrow / draw_darrow, GPL-2.0-or-later — compatible with this
// project's GPL-3.0). The cairo pixel-snapping is dropped: these glyphs are
// drawn at arbitrary angles, where snapping the path to the pixel grid buys
// nothing and distorts the arrowheads.
//
// Geometry rather than a QPainterPath or a texture, because the two consumers
// need different things from the same shape: the GL overlay wants triangles,
// the mouse cursor wants a path. One definition, so they cannot drift.
namespace handleglyphs {

enum class Kind {
    Rotate,   // Inkscape's 'curved-arrow' — the corner handles
    Shear     // Inkscape's 'arrow' — the side handles
};

struct Glyph {
    std::vector<QPointF> fill;   // triangle list (3 vertices per triangle)
    QPolygonF outline;           // the closed boundary, in path order
};

// Centred on the origin, in a `size`×`size` box, rotated `angleRad` CLOCKWISE
// in screen convention (+X right, +Y down).
Glyph build(Kind kind, double size, double angleRad);

// Clockwise screen rotation that aims a Rotate glyph's concave side along
// `toCentre` — the vector from the handle to the frame's centre, in screen
// pixels. Keeping this derived from the actual geometry (rather than a
// per-corner table) is what makes the glyphs follow a rotated or flipped
// frame without a special case for either.
double rotateAngleFor(const QPointF& toCentre);

// Clockwise screen rotation that lays a Shear glyph's double arrow along
// `edgeDirection`, the screen-pixel direction of the side it sits on.
double shearAngleFor(const QPointF& edgeDirection);

} // namespace handleglyphs
