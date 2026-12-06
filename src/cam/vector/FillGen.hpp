#pragma once

#include "geometry/Path.hpp"
#include "geometry/PointUm.hpp"
#include <utility>
#include <vector>

// Scanline hatch generation for OperationMode::Fill (CAM-ARCHITECTURE.md
// §B.7/§G.3 phase 2). Proposed approach, per the architecture doc's own
// recommendation for this step ("Use Clipper2 for the containment/clip
// step and a scanline over the flattened path for the lines... the
// Eulerian ordering is then a travel-optimization concern"): a classic
// even-odd scanline fill run directly over the object's own edges, not
// Clipper2 -- every CLOSED subpath of the object contributes its edges to
// ONE shared even-odd test, so a donut-shaped object (outer + inner closed
// subpaths) hatches its ring correctly without a separate boolean step.
// OPEN subpaths contribute no edges (they bound no area). Clipper2 is used
// elsewhere (kerf, geometry::Offset) -- this step did not need it once the
// edges are already flattened line segments.
namespace cam {

// One hatch line's endpoints, in work-space µm. Travel ordering between
// lines is a planning-stage concern (CAM-ARCHITECTURE.md §B.3/§F phase 2's
// inner-first/travel-optimize), not this function's.
using HatchLine = std::pair<geometry::PointUm, geometry::PointUm>;

// `angleDeg` is the hatch direction, 0 = horizontal, measured
// counter-clockwise ON THE CANVAS (work space has y growing downward, so a
// positive angle tips the lines the way the user sees them tip);
// `pitchUm` is the spacing between parallel lines (reuses
// OperationParams::dpi the same way raster does -- a hatch is structurally
// "parallel lines at a pitch", exactly what dpi already encodes for
// raster, so no new OperationParams field was added for it).
//
// 0 and 90 degrees take an axis-aligned fast path that is the ORIGINAL
// implementation, untouched: the scanline's half-open straddle rule and its
// `scan == hi` closing case (see the comment at that loop) are tuned to
// integer µm, and routing the two angles every existing file uses through a
// rotation would perturb them for nothing. Any other angle rotates the edges
// into the hatch frame, runs the same scanline, and rotates the endpoints
// back -- rounding to µm, which is three orders of magnitude below the beam.
std::vector<HatchLine> generateHatch(const geometry::Path& path, units::Micron pitchUm,
                                     double angleDeg);

} // namespace cam
