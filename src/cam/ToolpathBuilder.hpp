#pragma once

#include "Toolpath.hpp"
#include "JobSnapshot.hpp"

#include <atomic>

namespace cam {

// Stages 3 (generate — vector contours plus, as of phase 2 (§F), raster/
// dither via cam/raster/; hatch/fill is still phase 2 scope but not yet
// wired in here) and 4 (pass expansion; inner-first/travel optimization
// live in cam/planning/ as a separate stage applied to the Toolpath this
// returns, not inline here).
//
// `cancel`, when given, is polled between operations and between the objects
// of one operation -- the granularity that matters, because what takes the
// time in here is per-object (a photograph dithered at 254 dpi, a hatch of a
// dense outline, a kerf offset of a compound path) and the whole stage used to
// run past a Cancel the user had already pressed. A cancelled call returns
// whatever it had, which the caller must not use; the same contract
// machine::planJob() and IJobCompiler::compile() state.
Toolpath buildToolpath(const JobSnapshot& snapshot,
                       const std::atomic<bool>* cancel = nullptr);

} // namespace cam
