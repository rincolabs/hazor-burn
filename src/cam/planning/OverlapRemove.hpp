#pragma once

#include "../Toolpath.hpp"

// Shared-edge removal (The cut
// planner's counterpart to Delete Duplicates): the SAME line asked for twice
// is burned once.
//
// This is not deduplication and does not overlap with shape/PathDedup. That
// one compares whole SHAPES in the DOCUMENT and deletes an object; two
// adjacent parts touching along one edge are not duplicates of each other --
// position is part of a shape's identity -- so it leaves both alone, exactly
// as it should. The shared edge between them is still cut twice, which is the
// whole point of butting parts together to save material: every common line
// gets two passes, scorching it and paying for it twice in job time.
//
// So this works one level down -- on SEGMENTS of a built Toolpath, as a stage
// 4 pass next to InnerFirst/TravelOptimize -- and nothing is deleted from the
// project. It is an execution decision: the geometry the user drew is intact,
// and turning the option off puts the second pass straight back.
namespace cam {

struct OverlapRemovalSettings {
    // Off by default, and the only reason is consent: this changes what the
    // machine burns compared to what the document says, and a user who has
    // deliberately stacked two cuts on one line has to be the one who turns
    // it on.
    bool enabled = false;

    // How far apart two lines may be and still be "the same line", in
    // MILLIMETRES (like every other user-facing distance in the app). A
    // shared edge normally comes out of CAD bit-identical, so this exists for
    // files that arrived through a lossy conversion rather than to merge lines
    // the user meant to keep apart -- which is why the default is tight.
    double toleranceMm = 0.05;

    // Overlaps shorter than this are left alone. Without it, two curves
    // meeting tangentially would have their touching hundredth of a
    // millimetre cut out of one of them, which splits a contour into two
    // blocks and adds a rapid move longer than the cut it saved. The
    // threshold is what keeps this pass a saving instead of a trade.
    double minOverlapMm = 0.5;

    // What is left of a trimmed segment is dropped if it is shorter than
    // this, for the same reason: a 20µm stub between two removed spans costs
    // a travel move at both ends and burns nothing anyone can see.
    double minFragmentMm = 0.1;

    bool operator==(const OverlapRemovalSettings& o) const
    {
        return enabled == o.enabled && toleranceMm == o.toleranceMm
            && minOverlapMm == o.minOverlapMm && minFragmentMm == o.minFragmentMm;
    }
    bool operator!=(const OverlapRemovalSettings& o) const { return !(*this == o); }
};

// Trims every LineSeg in `toolpath` down to the part of it no earlier segment
// already burns, in place, and records what it did in
// `Toolpath::overlapRemoval`. A no-op when `settings.enabled` is false.
//
// WITHIN ONE OPERATION AND ONE PASS, never across either. Both limits are
// about not undoing something deliberate:
//
//   - across operations, two coincident lines are the score-then-cut idiom
//     (mark the fold, then cut the outline) -- different power, different
//     speed, two passes on purpose. The same reasoning TravelOptimize uses
//     for refusing to reorder across operations;
//   - across passes, the second pass IS the repeat the user asked for;
//     `passes = 3` on a 6 mm cut means three passes, not one.
//
// Order within a group is preserved, so this composes with the rest of stage
// 4: run it AFTER computeInnerFirst(), which needs each closed contour whole
// to judge what contains what, and BEFORE optimizeTravel(), which must
// sequence the segments that will actually burn (and whose
// `SegmentRecord::reversed` this pass does not interpret -- it reads `a`->`b`
// as emitted).
//
// `Toolpath::bounds` and `outline` are deliberately NOT recomputed. They are
// what the bed has to fit and what framing traces, machine::planJob() has
// already placed the job from them, and a frame slightly larger than the
// shortened cut is harmless where a frame that disagrees with the placement
// would not be.
void removeOverlappingLines(Toolpath& toolpath, const OverlapRemovalSettings& settings);

} // namespace cam
