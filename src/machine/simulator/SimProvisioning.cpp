#include "SimProvisioning.hpp"

#include "geometry/Units.hpp"
#include "machine/profile/VirtualMachine.hpp"

#include <algorithm>
#include <optional>

namespace machine {

namespace {

constexpr double kDefaultMaxSpindleSpeed = 1000.0;
constexpr double kDefaultMinSpindleSpeed = 0.0;
constexpr double kDefaultJunctionDeviationMm = 0.010;
constexpr double kDefaultArcToleranceMm = 0.002;

std::optional<double> positiveFirmwareValue(const MachineProfile& profile, int code)
{
    const auto it = profile.firmwareValues.constFind(code);
    if (it == profile.firmwareValues.constEnd() || !(it.value() > 0.0))
        return std::nullopt;
    return it.value();
}

std::optional<double> nonNegativeFirmwareValue(const MachineProfile& profile, int code)
{
    const auto it = profile.firmwareValues.constFind(code);
    if (it == profile.firmwareValues.constEnd() || it.value() < 0.0)
        return std::nullopt;
    return it.value();
}

double resolveAxisRateMmPerMin(const MachineProfile& profile,
                               const TrackedValue<double>& tracked, int firmwareCode,
                               double fallbackMmPerMin, bool& fromMachine)
{
    if (tracked.isUsableForGcode() && *tracked.value > 0.0) {
        fromMachine = true;
        return std::clamp(*tracked.value, 1.0, 120000.0);
    }
    if (const auto fw = positiveFirmwareValue(profile, firmwareCode)) {
        fromMachine = true;
        return std::clamp(*fw, 1.0, 120000.0);
    }
    if (profile.hardware.maxTravelMmPerSec > 0.0) {
        fromMachine = true;
        return std::clamp(profile.hardware.maxTravelMmPerSec * 60.0, 1.0, 120000.0);
    }
    if (profile.hardware.maxSpeedMmPerSec > 0.0) {
        fromMachine = true;
        return std::clamp(profile.hardware.maxSpeedMmPerSec * 60.0, 1.0, 120000.0);
    }
    return fallbackMmPerMin;
}

double resolveAxisAccelMmPerSec2(const MachineProfile& profile, int firmwareCode,
                                 double fallbackMmPerSec2, bool& fromMachine)
{
    if (const auto fw = positiveFirmwareValue(profile, firmwareCode)) {
        fromMachine = true;
        return std::clamp(*fw, 1.0, 50000.0);
    }
    if (profile.hardware.accelerationMmPerSec2 > 0.0) {
        fromMachine = true;
        return std::clamp(profile.hardware.accelerationMmPerSec2, 1.0, 50000.0);
    }
    return fallbackMmPerSec2;
}

double resolveAxisTravelMm(double bedAxisMm, const TrackedValue<double>& tracked,
                           int firmwareCode, const MachineProfile& profile,
                           double fallbackMm)
{
    double controllerTravel = 0.0;
    if (tracked.isUsableForGcode() && *tracked.value > 0.0)
        controllerTravel = *tracked.value;
    else if (const auto fw = positiveFirmwareValue(profile, firmwareCode))
        controllerTravel = *fw;

    // A configured bed is the minimum travel this machine needs; a controller
    // reporting a larger physical travel ($130/$131, e.g. extra parking room)
    // is honoured so head positions inside physical travel remain reachable.
    double travel = bedAxisMm;
    if (controllerTravel > 0.0)
        travel = travel > 0.0 ? std::max(travel, controllerTravel) : controllerTravel;
    return travel > 0.0 ? travel : fallbackMm;
}

} // namespace

SimParameters resolveSimParameters(const MachineProfile& profile)
{
    const MachineProfile fallback = virtualMachineProfile();
    const double fallbackRateMmPerMin = fallback.hardware.maxTravelMmPerSec * 60.0;
    const double fallbackAccel = fallback.hardware.accelerationMmPerSec2;
    const double fallbackTravelXMm = units::umToMm(fallback.hardware.bed.widthUm);
    const double fallbackTravelYMm = units::umToMm(fallback.hardware.bed.heightUm);

    SimParameters params;

    // Virtual machine: keep the exact built-in virtual machine parameters
    // unchanged -- the Preview's embedded firmware IS this machine.
    if (isVirtualMachine(profile.id)) {
        params.maxRateXMmPerMin = fallbackRateMmPerMin;
        params.maxRateYMmPerMin = fallbackRateMmPerMin;
        params.accelXMmPerSec2 = fallbackAccel;
        params.accelYMmPerSec2 = fallbackAccel;
        params.travelXMm = fallbackTravelXMm;
        params.travelYMm = fallbackTravelYMm;
        params.maxSpindleSpeed = kDefaultMaxSpindleSpeed;
        params.minSpindleSpeed = kDefaultMinSpindleSpeed;
        params.junctionDeviationMm = kDefaultJunctionDeviationMm;
        params.arcToleranceMm = kDefaultArcToleranceMm;
        params.usesMachineMotionParams = true;
        return params;
    }

    bool fromMachine = false;
    params.maxRateXMmPerMin = resolveAxisRateMmPerMin(
        profile, profile.controllerSettings.maxFeedXMmPerMin, 110, fallbackRateMmPerMin, fromMachine);
    params.maxRateYMmPerMin = resolveAxisRateMmPerMin(
        profile, profile.controllerSettings.maxFeedYMmPerMin, 111, fallbackRateMmPerMin, fromMachine);
    params.accelXMmPerSec2 = resolveAxisAccelMmPerSec2(profile, 120, fallbackAccel, fromMachine);
    params.accelYMmPerSec2 = resolveAxisAccelMmPerSec2(profile, 121, fallbackAccel, fromMachine);
    params.usesMachineMotionParams = fromMachine;

    // Device axes after swapXY, matching MachineView::toDevice() and SafetyEnvelope.
    const double bedDeviceXMm = units::umToMm(
        profile.hardware.swapXY ? profile.hardware.bed.heightUm : profile.hardware.bed.widthUm);
    const double bedDeviceYMm = units::umToMm(
        profile.hardware.swapXY ? profile.hardware.bed.widthUm : profile.hardware.bed.heightUm);
    params.travelXMm = resolveAxisTravelMm(
        bedDeviceXMm, profile.controllerSettings.maxTravelXMm, 130, profile, fallbackTravelXMm);
    params.travelYMm = resolveAxisTravelMm(
        bedDeviceYMm, profile.controllerSettings.maxTravelYMm, 131, profile, fallbackTravelYMm);

    // $30 MUST follow the exact same rule as GrblCompiler::compile() so the
    // firmware's spindle_power_fraction(rpm / $30) matches the S words the
    // compiler emitted (e.g. $30=255 or $30=10000 rather than hardcoded 1000).
    if (profile.controllerSettings.maxSpindleSpeed.isUsableForGcode()
        && *profile.controllerSettings.maxSpindleSpeed.value > 0.0) {
        params.maxSpindleSpeed = *profile.controllerSettings.maxSpindleSpeed.value;
    } else {
        params.maxSpindleSpeed = kDefaultMaxSpindleSpeed;
    }

    double minSpindle = kDefaultMinSpindleSpeed;
    if (profile.controllerSettings.minSpindleSpeed.isUsableForGcode()
        && *profile.controllerSettings.minSpindleSpeed.value >= 0.0) {
        minSpindle = *profile.controllerSettings.minSpindleSpeed.value;
    } else if (const auto fw = nonNegativeFirmwareValue(profile, 31)) {
        minSpindle = *fw;
    }
    params.minSpindleSpeed = minSpindle < params.maxSpindleSpeed ? minSpindle : kDefaultMinSpindleSpeed;

    if (const auto jd = positiveFirmwareValue(profile, 11))
        params.junctionDeviationMm = std::clamp(*jd, 0.001, 10.0);
    if (const auto arc = positiveFirmwareValue(profile, 12))
        params.arcToleranceMm = std::clamp(*arc, 0.001, 1.0);

    return params;
}

QList<QByteArray> simProvisioningLines(const MachineProfile& profile)
{
    const SimParameters params = resolveSimParameters(profile);

    // Every setting that can vary between machines ($11, $12, $30, $31,
    // $110-$131) is written unconditionally on every boot: OfflineSimulator
    // reuses one preview-sim/EEPROM.DAT across runs, so omitting a setting on
    // a later machine (including the virtual machine) would inherit whatever
    // value an earlier physical machine left in EEPROM.
    return {
        // Explicit power scale matching GrblCompiler's S words.
        "$30=" + QByteArray::number(params.maxSpindleSpeed, 'f', 0),
        "$31=" + QByteArray::number(params.minSpindleSpeed, 'f', 0),
        // Laser mode: makes M4 dynamic power behave as a laser's, and is what
        // JobValidator reads before it will pass a laser job.
        QByteArrayLiteral("$32=1"),
        // Soft and hard limits stay off inside the simulator: workspace and
        // carriage bounds are validated explicitly before simulating so the
        // user gets an actionable message instead of a generic firmware alarm.
        QByteArrayLiteral("$20=0"),
        QByteArrayLiteral("$21=0"),
        // Homing, so Home is a control that answers. Bit 0 enables the cycle
        // and bit 3 ("set machine origin to 0") puts machine zero AT the
        // corner the switches are on; the init-lock bit stays clear, so the
        // controller does not boot into the "please home first" alarm that
        // would meet the operator before anything else.
        //
        // Bit 3 is not cosmetic: without it grblHAL leaves the machine in
        // all-negative space (limits_set_machine_positions(), the CNC
        // convention), so the bed would sit at MPos -travel..0 while every
        // coordinate this application commands is MachineView's device frame,
        // 0..travel POSITIVE from the origin corner. Every job would then be
        // ordered past the far end of travel.
        QByteArrayLiteral("$22=9"),
        // Home toward the NEGATIVE end of both axes, which is where the
        // emulated switches are (driver_update_limit_switches(): one per
        // axis, just below machine zero) and the only direction that agrees
        // with the device frame above -- the head has to end up AT device
        // (0,0), not at the opposite corner.
        //
        // This is the whole reason `$H` ran away: grblHAL's default is
        // $23=0, which seeks the POSITIVE end, and nothing here used to say
        // otherwise. The cycle drove X and Y 1.5x the configured travel away
        // from the switches (450 mm on the 300 mm virtual bed, soft limits
        // off), never found one, and ended in ALARM:9 "homing fail approach"
        // a minute later -- a carriage that just leaves, as far as the
        // operator is concerned.
        QByteArrayLiteral("$23=3"),
        // Home X and Y together, in one cycle, and nothing else: the firmware
        // is built 3-axis and homes Z first ($44=4), but this machine has no
        // Z -- so cycle 0 hunted a switch that cannot trip and failed the
        // whole homing with ALARM:9 before X or Y ever moved.
        QByteArrayLiteral("$44=3"),
        QByteArrayLiteral("$45=0"),
        QByteArrayLiteral("$46=0"),
        // Planner cornering / arc fidelity from the selected machine.
        "$11=" + QByteArray::number(params.junctionDeviationMm, 'f', 3),
        "$12=" + QByteArray::number(params.arcToleranceMm, 'f', 3),
        "$110=" + QByteArray::number(params.maxRateXMmPerMin, 'f', 0),
        "$111=" + QByteArray::number(params.maxRateYMmPerMin, 'f', 0),
        "$120=" + QByteArray::number(params.accelXMmPerSec2, 'f', 0),
        "$121=" + QByteArray::number(params.accelYMmPerSec2, 'f', 0),
        "$100=" + QByteArray::number(kSimStepsPerMm, 'f', 3),
        "$101=" + QByteArray::number(kSimStepsPerMm, 'f', 3),
        "$130=" + QByteArray::number(params.travelXMm, 'f', 3),
        "$131=" + QByteArray::number(params.travelYMm, 'f', 3),
        // No work offset, ever: the frame a compiled job commands (G54) has
        // its zero at the machine's origin corner, which is the one thing
        // the canvas marker, the validator and the motion trace all assume.
        // The firmware persists G54 (and may persist G92) in its EEPROM, and
        // an earlier version of this application wrote it there with G10 L20
        // -- so without this a virtual machine could boot with every job
        // shifted by a "set origin" clicked weeks ago.
        QByteArrayLiteral("G10 L2 P1 X0 Y0 Z0"),
        QByteArrayLiteral("G92.1"),
    };
}

} // namespace machine
