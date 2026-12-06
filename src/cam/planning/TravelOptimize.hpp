#pragma once

#include "../Toolpath.hpp"

// Greedy nearest-neighbour travel sequencing (CAM-ARCHITECTURE.md §B.3's
// short_travel_cutcode, simplified to the greedy case -- 2-opt is phase 5,
// §F's own roadmap). Honors inner-first (InnerFirst.hpp's contains/inside):
// a group that CONTAINS others is never offered as a candidate until every
// group it contains has already been placed.
namespace cam {

// Reorders `toolpath.segments` in place WITHIN each operation, never across
// two: Document::operations order (the Operation Flow's card order) is the
// execution order, and no travel saving may reorder it. A group is
// sequenced only against the others carrying the same
// ToolpathGroup::sourceOperation, and the operations themselves stay in the
// order ToolpathBuilder emitted them.
//
// Groups are moved by `groupIndex` (a whole group -- including every one of
// its passes -- moves as one atomic block,
// §B.1's "each component finished before the next" shape) and may reverse
// a block's internal traversal (toggling SegmentRecord::reversed, §B.2's
// O(1) reversal) when its FAR end is closer to the current head position
// than its near end. Does not change which segments exist or add any.
//
// `startAt` is where the head is assumed to be before the first move, in
// WORK space -- i.e. the machine's own origin as the canvas marker draws it
// (machineOriginMarker().home), which MachineController passes in. It
// decides only which group goes FIRST; the default (0,0) is the work-space
// top-left, which is the right answer for a TopLeft machine and the
// diagonally opposite corner for a BottomRight one. A PointUm rather than a
// MachineProfile on purpose: cam_lib knows nothing about machine_lib (§C.1).
void optimizeTravel(Toolpath& toolpath, geometry::PointUm startAt = geometry::PointUm{0, 0});

} // namespace cam
