#include "SafetyEnvelope.hpp"

#include "geometry/Units.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <algorithm>

namespace machine::safety {

namespace {

// Live reading first, the profile's last-verified value second, nothing
// third -- the same preference MachineController::resolveTracked() applies
// for JobValidator, so the two layers never disagree about a number.
std::optional<double> resolve(const TrackedValue<double>& live, const TrackedValue<double>& saved)
{
    if (live.isUsableForGcode()) return live.value;
    if (saved.isUsableForGcode()) return saved.value;
    return std::nullopt;
}

std::optional<bool> resolve(const TrackedValue<bool>& live, const TrackedValue<bool>& saved)
{
    if (live.isUsableForGcode()) return live.value;
    if (saved.isUsableForGcode()) return saved.value;
    return std::nullopt;
}

} // namespace

SafetyEnvelope makeSafetyEnvelope(const MachineProfile& profile, const ControllerSettingsSnapshot& live)
{
    SafetyEnvelope envelope;
    const ControllerSettingsSnapshot& saved = profile.controllerSettings;

    // The bed's extent along each DEVICE axis: swapXY decides which bed
    // dimension backs which axis (the same rule MachineView::toDevice()
    // applies). Flips and the origin corner do not change the extent, and
    // the margin does not either -- it insets the usable area at the home
    // corner, but the bed is still physically there (see the header).
    const double bedX = units::umToMm(profile.hardware.swapXY ? profile.hardware.bed.heightUm
                                                              : profile.hardware.bed.widthUm);
    const double bedY = units::umToMm(profile.hardware.swapXY ? profile.hardware.bed.widthUm
                                                              : profile.hardware.bed.heightUm);
    // A profile with no bed yet (the wizard mid-way) has no bounds to
    // enforce rather than a zero-sized one every move would violate.
    const auto axisRange = [](double bedMm, std::optional<double> travelMm) -> std::optional<AxisRange> {
        double max = bedMm > 0.0 ? bedMm : 0.0;
        // The controller's own travel limit is a hard fact about the
        // hardware; where it is tighter than the profile it wins.
        if (travelMm && *travelMm > 0.0) max = max > 0.0 ? std::min(max, *travelMm) : *travelMm;
        if (max <= 0.0) return std::nullopt;
        return AxisRange{0.0, max};
    };
    envelope.x = axisRange(bedX, resolve(live.maxTravelXMm, saved.maxTravelXMm));
    envelope.y = axisRange(bedY, resolve(live.maxTravelYMm, saved.maxTravelYMm));

    // The profile's own speed figure wins where it exists; the detected
    // $110/$111 ceiling (the slower axis, which bounds a diagonal move) is
    // the fallback -- JobValidator::checkSpeedAndPower's precedence.
    if (profile.hardware.maxSpeedMmPerSec > 0.0) {
        envelope.maxFeedMmPerMin = profile.hardware.maxSpeedMmPerSec * 60.0;
    } else {
        std::optional<double> ceiling;
        if (const auto x = resolve(live.maxFeedXMmPerMin, saved.maxFeedXMmPerMin); x && *x > 0.0)
            ceiling = *x;
        if (const auto y = resolve(live.maxFeedYMmPerMin, saved.maxFeedYMmPerMin); y && *y > 0.0)
            ceiling = ceiling ? std::min(*ceiling, *y) : *y;
        envelope.maxFeedMmPerMin = ceiling;
    }

    if (const auto power = resolve(live.maxSpindleSpeed, saved.maxSpindleSpeed); power && *power > 0.0)
        envelope.maxPower = power;
    envelope.laserModeEnabled = resolve(live.laserMode, saved.laserMode);

    return envelope;
}

} // namespace machine::safety
