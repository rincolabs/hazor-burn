#include "JobPlacement.hpp"

#include "cam/ToolpathBuilder.hpp"
#include "cam/planning/Estimate.hpp"
#include "cam/planning/InnerFirst.hpp"
#include "cam/planning/OverlapRemove.hpp"
#include "cam/planning/TravelOptimize.hpp"

#include <algorithm>
#include <limits>
#include <optional>

namespace machine {

namespace {

double estimateTravelMmPerSec(const MachineProfile& profile)
{
    if (profile.hardware.maxTravelMmPerSec > 0.0)
        return profile.hardware.maxTravelMmPerSec;

    std::optional<double> feedMmPerMin;
    const auto considerMmPerMin = [&feedMmPerMin](double v) {
        if (v > 0.0)
            feedMmPerMin = feedMmPerMin ? std::min(*feedMmPerMin, v) : v;
    };
    if (profile.controllerSettings.maxFeedXMmPerMin.isUsableForGcode())
        considerMmPerMin(*profile.controllerSettings.maxFeedXMmPerMin.value);
    if (profile.controllerSettings.maxFeedYMmPerMin.isUsableForGcode())
        considerMmPerMin(*profile.controllerSettings.maxFeedYMmPerMin.value);
    if (!feedMmPerMin) {
        if (const auto it = profile.firmwareValues.constFind(110); it != profile.firmwareValues.constEnd())
            considerMmPerMin(it.value());
        if (const auto it = profile.firmwareValues.constFind(111); it != profile.firmwareValues.constEnd())
            considerMmPerMin(it.value());
    }
    if (feedMmPerMin)
        return *feedMmPerMin / 60.0;

    if (profile.hardware.maxSpeedMmPerSec > 0.0)
        return profile.hardware.maxSpeedMmPerSec;

    return 100.0;
}

} // namespace

geometry::PointUm placementDelta(const geometry::RectUm& bounds, const JobPlacement& placement)
{
    if (placement.startFrom == StartFrom::AbsoluteCoords || bounds.isEmpty())
        return {0, 0};
    return placement.reference - cam::jobOriginPoint(bounds, placement.jobOrigin);
}

cam::Toolpath planJob(const cam::JobSnapshot& snapshot, const MachineProfile& profile,
                      const JobPlacement& placement,
                      const cam::OverlapRemovalSettings& overlapRemoval,
                      const std::atomic<bool>* cancel, geometry::PointUm* appliedDelta)
{
    const auto cancelled = [cancel]() {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    if (appliedDelta) *appliedDelta = geometry::PointUm{};

    // Generation takes the abort flag too, not only the stages after it: a
    // dithered photograph or a dense hatch spends most of a plan inside here,
    // and a Cancel that was only looked at between stages meant waiting for
    // the longest one of them to finish first.
    cam::Toolpath toolpath = cam::buildToolpath(snapshot, cancel);
    if (toolpath.segments.empty() || cancelled())
        return toolpath;

    // Placed BEFORE sequencing: the anchor is a property of the whole job's
    // bounds, which no reordering changes, and the head's start point has to
    // be compared against the geometry where it will actually be cut.
    const geometry::PointUm delta = placementDelta(toolpath.bounds, placement);
    cam::translateToolpath(toolpath, delta);
    if (appliedDelta) *appliedDelta = delta;

    // Stage 4's optimization sub-steps (§F phase 2): identify inner/outer
    // nesting first, THEN sequence by it -- optimizeTravel() reads
    // ToolpathGroup::contains/inside, so order between these two matters.
    // Estimation reads the FINAL segment order, so it runs last.
    cam::computeInnerFirst(toolpath);
    if (cancelled())
        return toolpath;
    // Between the two for a reason of its own: inner-first needs each closed
    // contour whole to judge what contains what, and travel sequencing needs
    // the segments that will actually burn (and must not have stamped a
    // `reversed` flag on them yet, which this pass does not interpret).
    cam::removeOverlappingLines(toolpath, overlapRemoval);
    if (cancelled())
        return toolpath;
    cam::optimizeTravel(toolpath, placement.headStart);
    if (cancelled())
        return toolpath;

    // In Current Position mode, return the head (beam off) to the job's start
    // reference when the cut finishes (standard "Return to Start Position"
    // convention) so the head does not stay parked at the last cut segment and
    // shift a repeat pass ("Start again").
    if (placement.startFrom == StartFrom::CurrentPosition && !toolpath.segments.empty()) {
        cam::SegmentRecord ret;
        cam::ControlOp go;
        go.kind = cam::ControlOp::Goto;
        go.at = placement.reference;
        ret.geom = go;
        // ControlOp::Goto uses no operation settings; a sentinel index ensures
        // JobValidator::referencedSettings() never pulls in an unused op[0].
        ret.settings = cam::SettingsIndex{std::numeric_limits<std::uint32_t>::max()};
        toolpath.segments.push_back(ret);
    }

    const double travelMmPerSec = estimateTravelMmPerSec(profile);
    toolpath.estimate = cam::estimateJob(toolpath, travelMmPerSec);
    return toolpath;
}

} // namespace machine
