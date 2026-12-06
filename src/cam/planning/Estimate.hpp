#pragma once

#include "../Toolpath.hpp"

// Job time/distance estimation (CAM-ARCHITECTURE.md §B.2's
// provide_statistics(), §F phase 2). Pure: walks a Toolpath, touches no
// machine connection.
namespace cam {

// Fills and returns a JobEstimate by walking every segment in traversal
// order (so travel distance reflects whatever TravelOptimize.hpp already
// did, if it ran first -- this stage does not reorder anything itself).
// `travelMmPerSec` has no MachineProfile to read a real rapid speed from
// at this stage of the pipeline (buildToolpath() takes only a JobSnapshot,
// §F's own documented gap for MachineProfile threading) -- callers that
// DO have one may pass `profile.hardware.maxTravelMmPerSec`; the default
// is a generic placeholder, not a measured value.
JobEstimate estimateJob(const Toolpath& toolpath, double travelMmPerSec = 100.0);

} // namespace cam
