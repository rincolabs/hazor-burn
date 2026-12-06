#pragma once

#include "Path.hpp"

namespace geometry {

// Reduces every QuadTo/CubicTo in `path` to a run of LineTo commands, each
// within `toleranceUm` of the true curve (adaptive recursive subdivision,
// flatness measured as the control points' perpendicular distance from the
// chord — not a fixed step count). MoveTo/LineTo/ClosePath pass through
// unchanged.
//
// Flattens unconditionally rather than asking a backend first (contrast
// with arcs, which GRBL's G2/G3 can take natively, §C.7): no backend in
// this plan has native quadratic/cubic curve support, and this editor's
// shapes have no arc command to begin with (§A.3.2), so there is no
// scenario yet where a QuadTo/CubicTo should survive stage 2.
Path flattenCurves(const Path& path, units::Micron toleranceUm);

} // namespace geometry
