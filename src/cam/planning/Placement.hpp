#pragma once

#include "geometry/PointUm.hpp"
#include "geometry/RectUm.hpp"

// Job placement (feat-audid-origin.md §1-2): WHERE a generated job lands in
// work space, as is done in industry-standard laser software. Stage 4's last step,
// applied once to the built Toolpath -- never a second time in the compiler,
// the simulator or a viewport (§7's single-interpretation rule).
//
// Only the geometry half lives here, because cam_lib knows nothing about
// machines or sessions (§C.1): which point of the job's bounding box is the
// anchor, and how to shift a whole Toolpath. Deciding what the anchor is
// placed AT (the machine origin, a stored user origin, the head's reported
// position) is machine::JobPlacement's, in machine_lib.
namespace cam {

struct Toolpath;

// Nine-dot Job Origin selector (common in popular laser software), named in the CANVAS frame the
// user points at (work space is top-left-origin, Y down, like the document).
// Persisted as an int by MachineStore, so the order is part of the file
// format: TopLeft is 0 and BottomRight is 8, reading the grid left to right,
// top to bottom.
enum class JobOrigin {
    TopLeft, TopCenter, TopRight,
    CenterLeft, Center, CenterRight,
    BottomLeft, BottomCenter, BottomRight
};

// The point of `bounds` the selector names. For an empty rect this is
// whatever the sentinel edges say -- callers check Toolpath::bounds first.
geometry::PointUm jobOriginPoint(const geometry::RectUm& bounds, JobOrigin origin);

// Shifts EVERY coordinate the toolpath carries -- each segment kind's points,
// a raster's origin, the bounds and the framing outline -- by `delta`, so the
// result is the same job somewhere else and nothing downstream can tell the
// difference. Order, settings, groups and the planning DAG are untouched.
void translateToolpath(Toolpath& toolpath, geometry::PointUm delta);

// The full physical excursion the head will actually travel to execute
// `toolpath` in work space. Starts from `toolpath.bounds` (the artwork bounds
// that JobOrigin and Frame use) and extends it by any raster overscan /
// turnaround margin (`RasterScan` visits `-1 px - overscan` on the low edge
// and `+overscan` past the far pixel edge along its scan axis) and any
// explicit `ControlOp::Goto` targets. JobValidator and SimulationBuilder judge
// this rect so a raster with overscan can never validate clean and then emit
// out-of-bounds G-code.
geometry::RectUm motionBounds(const Toolpath& toolpath);

} // namespace cam
