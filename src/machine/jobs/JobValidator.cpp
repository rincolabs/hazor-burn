#include "JobValidator.hpp"

#include "cam/planning/Placement.hpp"
#include "cam/raster/RasterScan.hpp"
#include "geometry/Units.hpp"
#include "machine/profile/MachineHardware.hpp"

#include <algorithm>
#include <cmath>
#include <variant>
#include <vector>

namespace {

void addError(ValidationResult& result, QString message)
{
    result.issues.push_back({ValidationSeverity::Error, std::move(message)});
}

void addWarning(ValidationResult& result, QString message)
{
    result.issues.push_back({ValidationSeverity::Warning, std::move(message)});
}

void checkNonEmpty(const cam::Toolpath& toolpath, ValidationResult& result)
{
    if (toolpath.segments.empty() || toolpath.bounds.isEmpty()) {
        if (!toolpath.outOfWorkAreaObjects.empty()) {
            addError(result, QStringLiteral(
                "All assigned objects are outside the work area -- only objects inside the "
                "work area are calculated"));
        } else {
            addError(result, QStringLiteral("Job is empty"));
        }
    }
}

// Job bounds inside the work area, after origin/flip/swap (§C.9 item 1).
// Checked in WORK space, but against the rect MachineView itself derives
// (usableWorkArea()) rather than against a bed-minus-margin subtraction done
// here: a margin is a keep-out at the DEVICE's home corner, so on a mirrored
// or swapped axis it insets the opposite work-space edge. Subtracting it from
// the bed always insets the right/bottom ones, which on a TopRight-style
// origin is the far end of the bed -- that let a job validate clean and then
// compile to coordinates `margin` past the machine's travel while leaving
// 2x the margin unused at the home end. One transform, one answer.
//
// The bounds judged are the PLACED ones: a toolpath reaching here has had
// its Start From / Job Origin shift applied (machine::planJob), so a job that
// fits the bed where it is drawn but not where the head is gets refused here,
// and the message says which of the two it means.
void checkBounds(const cam::Toolpath& toolpath, const MachineProfile& profile, ValidationResult& result)
{
    if (toolpath.bounds.isEmpty()) return; // already flagged by checkNonEmpty

    const WorkArea& bed = profile.hardware.bed;
    const geometry::RectUm usable =
        makeMachineView(profile.hardware, profile.user).usableWorkArea();
    // Check the FULL physical excursion including raster overscan and
    // turnaround steps so a job cannot pass validation and then emit G-code
    // outside [0, bed] (which CommandGuard or soft limits would fault mid-run).
    const geometry::RectUm bounds = cam::motionBounds(toolpath);
    const bool extendedByOverscan = bounds.left != toolpath.bounds.left
        || bounds.right != toolpath.bounds.right
        || bounds.top != toolpath.bounds.top
        || bounds.bottom != toolpath.bounds.bottom;

    if (usable.isEmpty() ||
        bounds.left < usable.left || bounds.top < usable.top ||
        bounds.right > usable.right || bounds.bottom > usable.bottom) {
        const QString placed = profile.user.startFrom == StartFrom::UserOrigin
            ? QStringLiteral(" -- as placed from the user origin")
            : profile.user.startFrom == StartFrom::CurrentPosition
                ? QStringLiteral(" -- as placed from the head's current position")
                : QString();
        const QString overscanNote = extendedByOverscan
            ? QStringLiteral(" (including raster overscan/turnaround)")
            : QString();
        const bool hasMargin = profile.user.marginXMm > 0.0 || profile.user.marginYMm > 0.0;
        // With a margin the usable area is a RANGE, not just a size: it is
        // inset at the home corner, which may be the left/top edges. Saying
        // "280 x 280 exceeds 280 x 280" -- which the size-only wording did
        // on a mirrored axis, where the job is the right SIZE in the wrong
        // PLACE -- is worse than saying nothing.
        addError(result, hasMargin
            ? QStringLiteral("Job bounds%1 (X %2-%3, Y %4-%5 mm) fall outside the usable area "
                             "(X %6-%7, Y %8-%9 mm -- the %10 x %11 mm bed less the machine's "
                             "%12 x %13 mm margin, which is kept clear at the home corner)")
                .arg(overscanNote)
                .arg(units::umToMm(bounds.left), 0, 'f', 1)
                .arg(units::umToMm(bounds.right), 0, 'f', 1)
                .arg(units::umToMm(bounds.top), 0, 'f', 1)
                .arg(units::umToMm(bounds.bottom), 0, 'f', 1)
                .arg(units::umToMm(usable.isEmpty() ? 0 : usable.left), 0, 'f', 1)
                .arg(units::umToMm(usable.isEmpty() ? 0 : usable.right), 0, 'f', 1)
                .arg(units::umToMm(usable.isEmpty() ? 0 : usable.top), 0, 'f', 1)
                .arg(units::umToMm(usable.isEmpty() ? 0 : usable.bottom), 0, 'f', 1)
                .arg(units::umToMm(bed.widthUm), 0, 'f', 1)
                .arg(units::umToMm(bed.heightUm), 0, 'f', 1)
                .arg(profile.user.marginXMm, 0, 'f', 1)
                .arg(profile.user.marginYMm, 0, 'f', 1)
            : QStringLiteral("Job bounds%1 (%2 x %3 mm, X %4-%5, Y %6-%7 mm) exceed the machine's "
                             "work area (%8 x %9 mm)")
                .arg(overscanNote)
                .arg(units::umToMm(bounds.width()), 0, 'f', 1)
                .arg(units::umToMm(bounds.height()), 0, 'f', 1)
                .arg(units::umToMm(bounds.left), 0, 'f', 1)
                .arg(units::umToMm(bounds.right), 0, 'f', 1)
                .arg(units::umToMm(bounds.top), 0, 'f', 1)
                .arg(units::umToMm(bounds.bottom), 0, 'f', 1)
                .arg(units::umToMm(bed.widthUm), 0, 'f', 1)
                .arg(units::umToMm(bed.heightUm), 0, 'f', 1));
        if (!placed.isEmpty()) result.issues.back().message += placed;
    }
}

// Which Toolpath::settings entries the job actually executes. Every
// operation gets an entry whether or not it produced geometry (a disabled
// one, an empty one, one whose objects all failed to resolve), and
// validating those made an operation that cuts NOTHING able to block a job:
// an unreachable entry with speed 9000 mm/s failed the whole run. Segments
// carry their own index, so this is exactly the reachable set.
std::vector<bool> referencedSettings(const cam::Toolpath& toolpath)
{
    std::vector<bool> used(toolpath.settings.size(), false);
    for (const cam::SegmentRecord& record : toolpath.segments) {
        if (record.settings.value < used.size()) used[record.settings.value] = true;
    }
    return used;
}

void checkSpeedAndPower(const cam::Toolpath& toolpath, const MachineProfile& profile,
                        const ControllerCapabilities& caps, const ValidationContext& context,
                        ValidationResult& result)
{
    // The profile's own figure wins where it exists -- a user who typed a
    // number knows their gantry better than the firmware's axis limit does.
    // The detected $110/$111 ceiling is the fallback that keeps this check
    // ALIVE on a wizard-created profile, where maxSpeedMmPerSec is 0 and
    // the test used to be skipped outright.
    const double profileMaxSpeed = profile.hardware.maxSpeedMmPerSec;
    const std::optional<double> speedCeiling = profileMaxSpeed > 0.0
        ? std::make_optional(profileMaxSpeed)
        : context.detectedMaxSpeedMmPerSec;

    bool usesPower = false;
    bool usesDynamicPower = false;
    const std::vector<bool> used = referencedSettings(toolpath);
    for (std::size_t i = 0; i < toolpath.settings.size(); ++i) {
        if (!used[i]) continue; // an operation that contributes no motion cannot break one
        const OperationParams& params = toolpath.settings[i];
        // The LOWER bound matters more than the upper one:
        // OperationParams::speedMmPerSec defaults to 0 and
        // ImageController::createOperation() never overwrites it, so an
        // operation the user never opened compiled to "F0.0000" -- which
        // grbl answers with error:22 (undefined feed rate) on every single
        // line of the job. A negative speed compiled to a negative feed.
        if (!(params.speedMmPerSec > 0.0)) {
            addError(result, QStringLiteral(
                "Operation speed must be greater than zero (%1 mm/s)")
                .arg(params.speedMmPerSec, 0, 'f', 1));
        } else if (speedCeiling && params.speedMmPerSec > *speedCeiling) {
            addError(result, QStringLiteral(
                "Operation speed %1 mm/s exceeds the maximum of %2 mm/s")
                .arg(params.speedMmPerSec, 0, 'f', 1).arg(*speedCeiling, 0, 'f', 1));
        }
        // power01 is "normalized 0..1" by contract and was never checked
        // anywhere: 2.5 asked the controller for 250% power (grbl clamps S
        // internally, so the app's number and the machine's behaviour
        // diverged in silence) and a negative value emitted a negative S,
        // which grbl rejects outright.
        if (params.power01 < 0.0 || params.power01 > 1.0) {
            addError(result, QStringLiteral(
                "Operation power %1% is outside the valid 0-100 range")
                .arg(params.power01 * 100.0, 0, 'f', 1));
        }
        if (params.power01 > 0.0 && !caps.adjustablePower)
            addError(result, QStringLiteral("Controller does not support adjustable power"));
        if (params.powerMode == PowerMode::Dynamic && !caps.dynamicPowerMode)
            addError(result, QStringLiteral("Controller does not support dynamic (M4) power mode"));
        if (params.powerMode == PowerMode::Constant && !caps.constantPowerMode)
            addError(result, QStringLiteral("Controller does not support constant (M3) power mode"));
        if (params.power01 > 0.0) {
            usesPower = true;
            if (params.powerMode == PowerMode::Dynamic
                || (params.powerMode == PowerMode::Default && caps.dynamicPowerMode)) {
                usesDynamicPower = true;
            }
        }
    }

    // §5/§11: never let a job with power run against a guessed S scale --
    // GrblCompiler falling back to its 1000 default would silently
    // mis-power the laser on any controller whose real $30 differs.
    if (usesPower && !context.detectedMaxSpindleSpeed) {
        addError(result, QStringLiteral(
            "Maximum spindle speed ($30) is unknown or unverified for this machine -- "
            "set it in Manage Machines before running a job with power"));
    }

    if (context.laserModeEnabled && !*context.laserModeEnabled) {
        if (usesDynamicPower) {
            addError(result, QStringLiteral(
                "Laser Mode ($32) is disabled on this controller, which dynamic (M4) "
                "power mode requires"));
        } else if (usesPower) {
            // Promoted from a warning: with $32=0 grbl does not shut the
            // spindle output off for a G0 rapid and does not sync the
            // planner on a power change, so a job that starts with the
            // controller's modal state at M3/S!=0 traverses the material
            // firing. A warning sitting next to a laser that may already be
            // on is not a guard, and the preamble's own M5 only covers the
            // state this app set.
            addError(result, QStringLiteral(
                "Laser Mode ($32) is disabled on this controller -- enable it before running "
                "a job with power, or the laser stays on through rapid moves"));
        }
    }
}

// Defensive: by the time a Toolpath reaches here, stage 2 should already
// have flattened any geometry the backend cannot execute natively (§C.6 --
// tolerance is a backend property chosen before generation). A capability
// mismatch surviving to validation means an earlier stage has a bug; this
// still catches it instead of silently mis-cutting.
void checkSegmentCapabilities(const cam::Toolpath& toolpath, const ControllerCapabilities& caps,
                              ValidationResult& result)
{
    bool sawArc = false, sawCubic = false, sawQuad = false;
    bool sawUnsupportedScan = false;
    bool sawModulatedWithoutDynamic = false;
    for (const auto& record : toolpath.segments) {
        if (std::holds_alternative<cam::ArcSeg>(record.geom)) sawArc = true;
        else if (std::holds_alternative<cam::CubicSeg>(record.geom)) sawCubic = true;
        else if (std::holds_alternative<cam::QuadSeg>(record.geom)) sawQuad = true;
        else if (const auto* raster = std::get_if<cam::RasterSeg>(&record.geom)) {
            if (!cam::isScanMethodSupported(raster->method)) sawUnsupportedScan = true;
            if (raster->modulated && record.settings.value < toolpath.settings.size()) {
                const PowerMode pm = toolpath.settings[record.settings.value].powerMode;
                const bool effectiveDynamic =
                    pm == PowerMode::Dynamic
                    || (pm == PowerMode::Default && caps.dynamicPowerMode);
                if (!effectiveDynamic)
                    sawModulatedWithoutDynamic = true;
            }
        }
    }
    if (sawArc && !caps.nativeArcs)
        addError(result, QStringLiteral("Toolpath contains arcs but the controller has no native arc support"));
    if (sawCubic && !caps.nativeCubics)
        addError(result, QStringLiteral("Toolpath contains cubic curves the controller cannot execute natively"));
    if (sawQuad && !caps.nativeCubics)
        addError(result, QStringLiteral("Toolpath contains quadratic curves the controller cannot execute natively"));
    // Crosshatch/Diagonal/Spiral have no traversal yet (RasterScan's own
    // phase-5 boundary). The enum is persisted, so a .hburn file can carry
    // one, and scanRaster() used to assert -- a no-op under NDEBUG, i.e.
    // an empty raster reported as a job that ran fine.
    if (sawUnsupportedScan)
        addError(result, QStringLiteral(
            "A raster operation uses a scan pattern that is not implemented yet "
            "(crosshatch, diagonal and spiral) -- pick horizontal or vertical"));
    // A warning, not an error: it burns, just unevenly. Without M4 the
    // controller holds S through acceleration, so the ends of every scan line
    // -- where the head is slowest -- get more energy per millimetre than the
    // middle, and a photo comes out with dark edges.
    if (sawModulatedWithoutDynamic)
        addWarning(result, QStringLiteral(
            "A grayscale/newsprint image modulates power per pixel but its operation is not "
            "in dynamic (M4) power mode -- the engraving will be uneven where the head "
            "accelerates"));
}

// An operation whose MODE has no generator at all (OperationMode::Dots).
// ToolpathBuilder records these instead of letting them fall through to the
// contour branch, which cut the outline of artwork the user asked to have
// dotted and said nothing about it.
void checkUnsupportedOperations(const cam::Toolpath& toolpath, ValidationResult& result)
{
    if (toolpath.unsupportedOperations.empty()) return;
    addError(result, QStringLiteral(
        "%1 operation(s) use a type this version cannot generate (Dots) -- remove them or "
        "change their type before running the job")
        .arg(toolpath.unsupportedOperations.size()));
}

// Can the bed, where this profile places it, be reached at the work offset
// the controller is ACTUALLY using? The whole origin chain -- the canvas
// marker, MachineView::toDevice(), the emitted G-code -- assumes the frame
// the job commands has its zero at the profile's origin corner with the bed
// in its +X/+Y quadrant. GrblCompiler asserts G54 but cannot zero it, and
// the operator can move that zero at any time (G10 L2, G92), so this is the
// one link in the chain the app cannot establish by itself.
//
// A non-zero WCO is NOT by itself a mistake: on a controller whose machine
// space is negative (homing toward max, grbl's default) an offset is exactly
// how work zero gets placed at a bed corner. What IS checkable without
// knowing the firmware's sign convention is whether the bed, shifted by that
// offset, still fits inside ONE side of the travel the controller reports:
// $13x describes a one-sided range, so a span that crosses machine zero or
// runs past the limit is unreachable whichever way round the convention is.
// A warning, not an error, for the same reason as $23 below -- the absolute
// convention remains the operator's to confirm.
void checkWorkOffset(const MachineProfile& profile, const ValidationContext& context,
                      ValidationResult& result)
{
    if (!context.detectedWorkOffset) return;
    const machine::MachineView view = makeMachineView(profile.hardware, profile.user);
    // The span the USABLE bed occupies in the controller's own axes: mapping
    // usableWorkArea() (rather than deviceCorners(), which adds +margin onto
    // the full bed extent) keeps [margin, bedExtent] inside [0, $13x] when
    // WCO == 0 so a positive margin never triggers a false G54/G92 warning.
    const geometry::RectUm usable = view.usableWorkArea();
    if (usable.isEmpty()) return;
    const std::array<geometry::PointUm, 4> corners = {
        view.toDevice({usable.left, usable.top}),
        view.toDevice({usable.right, usable.top}),
        view.toDevice({usable.right, usable.bottom}),
        view.toDevice({usable.left, usable.bottom}),
    };
    geometry::PointUm low = corners[0], high = corners[0];
    for (const geometry::PointUm& corner : corners) {
        low.x = std::min(low.x, corner.x);
        low.y = std::min(low.y, corner.y);
        high.x = std::max(high.x, corner.x);
        high.y = std::max(high.y, corner.y);
    }

    const auto axis = [&](units::Micron nearUm, units::Micron farUm, units::Micron offset,
                          std::optional<double> travelMm, const QString& name,
                          const QString& setting) {
        if (!travelMm || *travelMm <= 0.0 || farUm <= nearUm) return;
        const double nearMm = units::umToMm(offset + nearUm);
        const double farMm = units::umToMm(offset + farUm);
        const double limit = *travelMm + 0.001; // same 1 um slack as tooWide()
        const bool straddlesZero = nearMm < -0.001 && farMm > 0.001;
        if (!straddlesZero && std::abs(nearMm) <= limit && std::abs(farMm) <= limit) return;
        addWarning(result, QStringLiteral(
            "The controller is working at an offset of %1 mm on %2 (G54/G92), which puts this "
            "machine's bed at machine coordinates %3 to %4 mm -- outside its %5 mm of travel "
            "(%6). The canvas origin marker assumes work zero is at the configured origin "
            "corner: re-zero there, or the job runs offset from where it is drawn")
            .arg(units::umToMm(offset), 0, 'f', 1)
            .arg(name)
            .arg(nearMm, 0, 'f', 1)
            .arg(farMm, 0, 'f', 1)
            .arg(*travelMm, 0, 'f', 1)
            .arg(setting));
    };
    axis(low.x, high.x, context.detectedWorkOffset->x, context.detectedMaxTravelXMm,
         QStringLiteral("X"), QStringLiteral("$130"));
    axis(low.y, high.y, context.detectedWorkOffset->y, context.detectedMaxTravelYMm,
         QStringLiteral("Y"), QStringLiteral("$131"));
}

// Profile versus what the controller itself reports (§5/§11's "never guess a
// device number", applied in the other direction: never let a profile
// contradict one either).
//
// $130/$131 is an Error: a bed wider than the controller's own maximum
// travel cannot be reached, so every job using that width either stops at a
// soft limit mid-cut or drives into the frame on a machine without one.
// Compared against the BED, not the job -- a too-large bed is a profile
// mistake that will keep producing bad jobs, and checkBounds() only sees
// the one job in front of it.
//
// $23 is a Warning, and deliberately only a partial check -- but it is a
// check on the NUMBERS, not on the physical corner. Which corner of the bed
// machine zero lands on depends on wiring ($3, the step-direction mask) and
// cannot be settled without running the machine, and that is precisely what
// the profile's origin/invert fields are for: MachineView maps that corner
// to device (0,0) and the bed to 0..travel POSITIVE from it, which is the
// frame every coordinate this application emits lives in (compile/frame/jog
// all go through toDevice(), and G54 is zeroed onto machine coordinates).
//
// So what $23 can say something about is the SIGN: an axis homing toward its
// negative end is what leaves the bed on the POSITIVE side of machine zero,
// which is the side this application commands. An axis whose $23 bit is
// CLEAR homes to the far end and leaves the bed at negative machine
// coordinates instead.
//
// AND ONLY WHEN THE WORK OFFSET IS KNOWN TO BE ZERO -- which is the whole
// reason this check is as narrow as it is. A machine in all-negative space
// (grbl's own default) is not misconfigured: placing work zero at a bed
// corner with a G54 offset is exactly how such a machine is commissioned,
// and checkWorkOffset() above says so in as many words. Warning about $23
// there would be telling the operator to change a setting that is right.
// With WCO == 0, though, nothing is left to absorb the sign, and every
// absolute move goes out past the end of travel in the wrong direction.
//
// It is NOT a check that the controller matches the virtual machine. Hazor
// provisions its own simulator with $23=3 and origin-at-zero because the
// emulated switches are at the min end (SimProvisioning.cpp) -- that is a
// fact about the simulator, not a requirement a real board has to meet, and
// generalising it would fail every honest grbl CNC out there.
//
// This used to compare the XOR of $23's two bits against the XOR of the
// profile's two axis flips, which conflated two unrelated frames: the origin
// corner's flip describes where work space sits on the bed (the canvas's Y
// runs down, the bed's runs up), not which end of travel an axis homes to.
// The common BottomLeft laser -- origin corner nearest the operator, both
// axes homing to their minimum, $23=3 -- failed that comparison, so the
// warning was on for every job on the default profile AND on the virtual
// machine, which is how a wrong $23 stayed invisible.
//
// Still partial in the other direction: $23=3 does not PROVE machine zero is
// at the home corner, because grblHAL only puts it there when $22's "set
// machine origin to 0" bit is also set. $22's bits past bit 0 are not read
// back from the controller today, so that half stays unchecked.
void checkOrientationAgainstController(const MachineProfile& profile,
                                        const ControllerCapabilities& caps,
                                        const ValidationContext& context,
                                        ValidationResult& result)
{
    const WorkArea& bed = profile.hardware.bed;
    const auto tooWide = [&](std::optional<double> limitMm, units::Micron extentUm,
                             const QString& axis, const QString& setting) {
        if (!limitMm || *limitMm <= 0.0 || extentUm <= 0) return;
        // A 1 µm slack: a bed prefilled FROM $130 round-trips through
        // mm -> µm -> mm and must not fail its own source value.
        if (units::umToMm(extentUm) > *limitMm + 0.001) {
            addError(result, QStringLiteral(
                "Work area %1 (%2 mm) is larger than the controller's maximum travel of %3 mm "
                "(%4) -- the machine cannot reach the whole bed")
                .arg(axis)
                .arg(units::umToMm(extentUm), 0, 'f', 1)
                .arg(*limitMm, 0, 'f', 1)
                .arg(setting));
        }
    };
    // Device axes after swapXY, matching MachineView::toDevice(), SafetyEnvelope
    // and SimProvisioning: $130 is the controller's X travel, which backs bed
    // height when axes are swapped.
    const units::Micron deviceBedX = profile.hardware.swapXY ? bed.heightUm : bed.widthUm;
    const units::Micron deviceBedY = profile.hardware.swapXY ? bed.widthUm : bed.heightUm;
    tooWide(context.detectedMaxTravelXMm, deviceBedX,
            profile.hardware.swapXY ? QStringLiteral("height (controller X)") : QStringLiteral("width"),
            QStringLiteral("$130"));
    tooWide(context.detectedMaxTravelYMm, deviceBedY,
            profile.hardware.swapXY ? QStringLiteral("width (controller Y)") : QStringLiteral("height"),
            QStringLiteral("$131"));

    if (!context.detectedHomingDirectionMask) return;
    // A controller with homing switched off still answers $23, and on that
    // machine the mask decides nothing: machine zero is wherever the board
    // powered up. physicalHoming is the same $22 bit 0 the session reads.
    if (!caps.physicalHoming) return;
    // An unknown offset is never assumed to be zero; a non-zero offset on an
    // axis is a legitimate answer to that axis's negative machine space.
    // Evaluated per axis so a single-axis offset (e.g. X shifted, Y still at
    // zero) does not hide a stranded second axis.
    if (!context.detectedWorkOffset) return;
    const int mask = static_cast<int>(*context.detectedHomingDirectionMask);
    const bool homesNegativeX = (mask & 0x1) != 0;
    const bool homesNegativeY = (mask & 0x2) != 0;
    const bool strandedX = !homesNegativeX && context.detectedWorkOffset->x == 0;
    const bool strandedY = !homesNegativeY && context.detectedWorkOffset->y == 0;
    if (strandedX || strandedY) {
        const QString axes = (strandedX && strandedY)
            ? QStringLiteral("X and Y axes")
            : (strandedX ? QStringLiteral("X axis") : QStringLiteral("Y axis"));
        addWarning(result, QStringLiteral(
            "The controller homes its %1 toward the far end of travel ($23=%2) and its work zero "
            "sits on machine zero, which puts the whole bed at negative machine coordinates -- "
            "this job's moves would be sent in the wrong direction, past the end of travel. "
            "Either home toward the origin corner, or place work zero at that corner with a work "
            "offset. Confirm with a low-power asymmetric test cut")
            .arg(axes)
            .arg(mask));
    }
}

// GRBL answers error:9 ("G-code locked out during alarm or jog") to every
// line while alarmed, so a job submitted in that state is rejected line by
// line without cutting anything. Nothing used to stop it being submitted.
void checkAlarm(const ValidationContext& context, ValidationResult& result)
{
    if (context.machineAlarmed) {
        addError(result, QStringLiteral(
            "Controller is in an alarm state -- clear it (Unlock, or Home the machine) "
            "before running a job"));
    }
}

// Every ObjectRef that dereferenced to no usable geometry: an empty group,
// an operation whose type does not match the object kind (a Cut pointed at
// a raster layer, a Raster pointed at a vector shape), or an id whose
// object has since been deleted. One aggregate warning rather than silence
// -- the dangerous shape of this is a group dropped BESIDE a real shape,
// where the job is non-empty, validation came back clean, and half the
// artwork simply was not cut.
void checkUnresolvedObjects(const cam::Toolpath& toolpath, ValidationResult& result)
{
    if (toolpath.unresolvedObjects.empty()) return;
    addWarning(result, QStringLiteral(
        "%1 assigned object(s) contributed no geometry and will not be cut -- check that "
        "each operation's type matches the objects assigned to it")
        .arg(toolpath.unresolvedObjects.size()));
}

// Text whose font family is not installed here. Qt substituted a face and
// laid the text out with it, so the job is about to cut letters in a shape the
// author never saw -- different widths, different weight, possibly different
// overall size. A file that cuts correctly on the machine it was drawn on and
// silently differently on the next one is the one failure a portable document
// must not have, so this is said out loud BEFORE the job runs rather than
// discovered in the material (feat-font-to-cam.md §9).
void checkSubstitutedFonts(const cam::Toolpath& toolpath, ValidationResult& result)
{
    if (toolpath.substitutedFontObjects.empty()) return;
    addWarning(result, QStringLiteral(
        "%1 text object(s) use a font that is not installed -- the outlines that "
        "will be cut come from a substitute face, not the one the document was "
        "made with")
        .arg(toolpath.substitutedFontObjects.size()));
}

void checkOutOfWorkAreaObjects(const cam::Toolpath& toolpath, ValidationResult& result)
{
    // When every assigned object sat outside the work area, checkNonEmpty()
    // already emitted the error saying so -- avoid repeating the same point.
    if (toolpath.outOfWorkAreaObjects.empty() || toolpath.segments.empty())
        return;

    const std::size_t count = toolpath.outOfWorkAreaObjects.size();
    addWarning(result, count == 1
        ? QStringLiteral("1 assigned object is outside the work area and will not be "
                         "calculated -- only objects inside the work area are included")
        : QStringLiteral("%1 assigned objects are outside the work area and will not be "
                         "calculated -- only objects inside the work area are included")
              .arg(count));
}

void checkConnection(const ValidationContext& context, ValidationResult& result)
{
    if (!context.connected)
        addError(result, QStringLiteral("Machine is not connected"));
    else if (!context.firmwareValidated)
        addError(result, QStringLiteral("Firmware has not been validated yet (handshake incomplete)"));
}

// No profile-level "require home before run" flag exists yet (only
// UserMachineConfig::homeOnConnect, a different thing -- home
// automatically ON connect rather than a run precondition), so this is a
// Warning, not an Error: blocking every run on an inferred requirement
// would be presumptuous without a real setting to back it.
//
// Absolute Coords only. The other two modes exist precisely for a machine
// that does not know where it is -- the job is placed relative to a point
// the operator chose or the head is at, and homing adds nothing to that
// (standard guidance in popular laser software for a machine without switches). The stale
// user-origin check below covers the one way those modes CAN lose their
// reference.
void checkHoming(const MachineProfile& profile, const ControllerCapabilities& caps,
                 const ValidationContext& context, ValidationResult& result)
{
    if (profile.user.startFrom != StartFrom::AbsoluteCoords) return;
    if (caps.physicalHoming && !context.homed)
        addWarning(result, QStringLiteral("Machine has not been homed since connecting"));
}

// The reference point a non-absolute job is placed at has to be a fact.
// User Origin without an origin and Current Position without a reported
// position both fall back to something plausible (the machine's origin
// corner, the user origin) so a plan and a preview still exist -- but a
// job placed on a fallback is not the job the operator asked for, so it is
// said here, before the beam does.
void checkPlacement(const MachineProfile& profile, const ValidationContext& context,
                    ValidationResult& result)
{
    switch (profile.user.startFrom) {
        case StartFrom::AbsoluteCoords:
            break;
        case StartFrom::UserOrigin:
            if (!context.userOriginSet) {
                // An error, not a warning: silently burning at the machine's
                // home corner with an overridden Job Origin anchor when the
                // operator expected User Origin risks cutting the wrong area
                // of the workpiece or hitting clamps/fixtures.
                addError(result, QStringLiteral(
                    "Start From is User Origin but no origin has been set -- jog to where the "
                    "job should start and click Set origin"));
            } else if (context.userOriginStale) {
                // The coordinates were measured in a frame the controller has
                // since lost (a disconnect, a reset, a power cycle on a machine
                // without switches). They may still be right; nothing can say.
                addWarning(result, QStringLiteral(
                    "The user origin was set before the controller was reconnected or reset, "
                    "so its coordinates may no longer point at the same spot on the bed -- home "
                    "the machine, or jog there and set the origin again"));
            }
            break;
        case StartFrom::CurrentPosition:
            // An error, not a warning: with a connection the position is a
            // status report away, and a job placed from a guessed head
            // position is the exact mistake the mode is meant to rule out.
            // Not connected is already an error of its own above.
            if (context.connected && !context.headPositionKnown) {
                addError(result, QStringLiteral(
                    "Start From is Current Position but the controller has not reported where "
                    "the head is yet -- wait for a status report"));
            }
            break;
    }
}

} // namespace

bool ValidationResult::hasErrors() const
{
    for (const ValidationIssue& issue : issues)
        if (issue.severity == ValidationSeverity::Error) return true;
    return false;
}

ValidationResult JobValidator::validate(const cam::Toolpath& toolpath, const MachineProfile& profile,
                                         const ControllerCapabilities& caps, const ValidationContext& context)
{
    ValidationResult result;
    checkNonEmpty(toolpath, result);
    checkBounds(toolpath, profile, result);
    checkSpeedAndPower(toolpath, profile, caps, context, result);
    checkSegmentCapabilities(toolpath, caps, result);
    checkUnsupportedOperations(toolpath, result);
    checkOrientationAgainstController(profile, caps, context, result);
    checkWorkOffset(profile, context, result);
    checkConnection(context, result);
    checkAlarm(context, result);
    checkHoming(profile, caps, context, result);
    checkPlacement(profile, context, result);
    checkUnresolvedObjects(toolpath, result);
    checkSubstitutedFonts(toolpath, result);
    checkOutOfWorkAreaObjects(toolpath, result);
    return result;
}
