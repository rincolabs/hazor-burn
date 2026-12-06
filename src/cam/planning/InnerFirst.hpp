#pragma once

#include "../Toolpath.hpp"

// Inner-first identification (CAM-ARCHITECTURE.md §B.3, §F phase 2): which
// closed groups contain which others. A nested ring (a hole's own cut
// inside an outer outline) must burn before the outline that would
// otherwise let the inner piece drift once freed, if the outer one goes
// first.
namespace cam {

// Populates `ToolpathGroup::contains`/`inside` for every pair of CLOSED
// groups in `toolpath.groups`, in place. Does NOT reorder `toolpath.segments`
// -- identification is deliberately separate from sequencing (§B.3's own
// point: this is what lets inner-first, travel optimization and the
// no-optimization fallback compose instead of needing three lowering
// paths). Safe to call more than once; it overwrites rather than appends.
void computeInnerFirst(Toolpath& toolpath);

} // namespace cam
