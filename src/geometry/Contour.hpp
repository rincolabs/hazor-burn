#pragma once

#include "ContourRole.hpp"
#include "Path.hpp"

#include <vector>

// Recovering a compound path's contour roles from its geometry, backed by
// Clipper2's PointInPolygon (the same primitive, and the same nesting
// simplification, as cam/planning/InnerFirst.cpp -- the two have to agree,
// since inner-first is the safety net that validates containment again at
// stage 4).
namespace geometry {

// One role per subpath of `path`, in subpath order -- so `result[i]`
// corresponds to `path.subpaths()[i]` and the vector is always exactly that
// long.
//
// `evenOdd` is the path's own fill rule (ShapeTypes::VectorPath::fillRule).
// It matters because "is this contour a hole" is the same question as "is the
// region it bounds unfilled", and the two fill rules answer that differently:
//
//   * even-odd ignores winding entirely, so nesting depth alone decides: odd
//     depth is a hole. This is the case an SVG with fill-rule="evenodd"
//     gives, and it is why orientation cannot be the only test -- such a file
//     makes no promise at all about how its holes are wound.
//   * nonzero needs the inner loop to run AGAINST its container, which is how
//     every authoring tool writes a hole under that rule. A nested loop wound
//     the SAME way is not a hole: it adds winding to an already-filled
//     region, so the material continues through it, and the contour has kept
//     material on both sides. There is no correct kerf direction for that, so
//     it reads as Outer -- the direction that keeps the enclosing part at its
//     drawn size.
//
// OPEN subpaths get Outer and mean nothing by it: they bound no area, and
// `offsetContours` passes them through untouched whatever their role says.
//
// `path` is expected FLATTENED (stage 1 has already run, so no QuadTo/CubicTo
// survive); a curve's control points would otherwise be read as polygon
// vertices. Over-approximating a contour's polygon that way is harmless for
// bounds but can flip a containment test on a tightly nested hole.
std::vector<ContourRole> deriveContourRoles(const Path& path, bool evenOdd);

} // namespace geometry
