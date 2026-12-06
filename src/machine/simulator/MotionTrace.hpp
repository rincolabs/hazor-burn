#pragma once

#include "machine/execution/MotionSample.hpp"
#include "machine/profile/MachineView.hpp"

#include <vector>

namespace machine {

// Motion the firmware has produced since the last call, converted out of steps
// and back into work space.
//
// The step counters are DEVICE space -- the axes GrblCompiler emitted the job
// in, already net of any work offset the controller applies (sim_trace.h) --
// so they have to come back through the same MachineView, exactly as
// GrblSession does with a status report. Without it the firmware's own run is
// drawn mirrored across the home corner on every machine that does not home at
// work-space (0,0): the whole animation flips top-to-bottom on the BottomLeft
// default, over a planned path that is correct.
//
// Costs the running machine nothing: the samples come from the stepper ISR
// rather than from a status query, which is what lets the virtual machine's
// window animate smoothly while the controller is polled once a second.
std::vector<MotionSample> drainMotionTrace(const MachineView& view);

} // namespace machine
