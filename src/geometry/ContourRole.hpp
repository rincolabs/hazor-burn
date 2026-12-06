#pragma once

// Which side of a closed contour the finished workpiece is on.
//
// This is the one fact about a contour that geometry alone cannot recover once
// the contours of a part have been split up, and the one kerf compensation
// cannot do without (CAM-ARCHITECTURE.md §B.7, and P-19 of the 2026-11
// layer/group/path study): the correct compensation is OPPOSITE for the two.
// An outer contour has to GROW by half the kerf, because the beam eats inward
// from the cut line and what is kept is inside it. A hole has to SHRINK,
// because what is kept is outside it. Get it backwards and the hole is one
// whole kerf wrong in diameter -- tolerable on a 0.1 mm diode, an M4 hole out
// of tolerance on a 0.3 mm CO2.
//
// Why it has to be STORED and not just derived: `deriveContourRoles` below
// recovers it from containment while the contours are still in one path, but
// the whole point of the contour work is that a hole can be assigned to a
// DIFFERENT operation than its outer contour. A hole alone in its own
// operation has nothing left to be inside of, so by the time the toolpath is
// built the geometric signal is gone. The role is therefore derived once, when
// the structure is known, and carried on the node
// (LayerTreeNode::contourRole).
//
// Lives in geometry/ rather than core/ or cam/ because all three need it and
// this is the layer the other two already depend on. The header is
// deliberately dependency-free so including it costs nothing.
namespace geometry {

enum class ContourRole { Outer, Hole };

} // namespace geometry
