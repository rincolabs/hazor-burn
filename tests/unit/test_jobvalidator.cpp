#define BOOST_TEST_MODULE job_validator
#include <boost/test/included/unit_test.hpp>

#include "cam/raster/DitheredRaster.hpp"
#include "machine/jobs/JobValidator.hpp"
#include <memory>

// JobValidator (CAM-ARCHITECTURE.md §C.9) -- pure data in, data out, so
// every check is testable without a connected machine (pins the
// `job_validator_rejects` entry in §G.5).

namespace {

cam::Toolpath makeToolpath(OperationParams params, geometry::PointUm a, geometry::PointUm b)
{
    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::SegmentRecord rec;
    rec.geom = cam::LineSeg{a, b};
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    tp.bounds = geometry::RectUm::fromPoints(a, b);
    return tp;
}

MachineProfile makeProfile(units::Micron bedW, units::Micron bedH, double maxSpeedMmPerSec = 0.0)
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = bedW;
    profile.hardware.bed.heightUm = bedH;
    profile.hardware.maxSpeedMmPerSec = maxSpeedMmPerSec;
    // Stated, not inherited from MachineHardware's default (BottomLeft, the
    // common diode laser): every case below that is not ABOUT orientation
    // wants the identity transform, and silently tracking the default would
    // make those cases change meaning the next time it does.
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    return profile;
}

ValidationContext readyContext()
{
    ValidationContext ctx;
    ctx.connected = true;
    ctx.firmwareValidated = true;
    ctx.detectedMaxSpindleSpeed = 1000.0; // a resolved $30 -- see job_validator_rejects' new cases for its absence
    ctx.laserModeEnabled = true;
    return ctx;
}

} // namespace

BOOST_AUTO_TEST_CASE(empty_toolpath_is_rejected)
{
    const cam::Toolpath tp;
    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext());
    BOOST_TEST(!result.isValid());
}

BOOST_AUTO_TEST_CASE(a_well_formed_job_is_accepted)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext());
    BOOST_TEST(result.isValid());
    BOOST_TEST(result.issues.empty());
}

BOOST_AUTO_TEST_CASE(job_bounds_exceeding_the_bed_are_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    // 400mm long on a 300mm bed.
    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {400000, 0});
    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext());
    BOOST_TEST(!result.isValid());
}

// CAM audit (2026-11) rec 6: a lower bound, which never existed.
// OperationParams defaults speedMmPerSec to 0 and createOperation() never
// overwrites it, so an operation the user never opened compiled to F0 --
// which grbl answers with error:22 on every line of the job.
BOOST_AUTO_TEST_CASE(zero_or_negative_speed_is_rejected)
{
    for (double speed : {0.0, -50.0}) {
        OperationParams params;
        params.speedMmPerSec = speed;
        const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
        BOOST_TEST(!JobValidator::validate(tp, makeProfile(300000, 300000),
                                           ControllerCapabilities{}, readyContext()).isValid());
    }
}

// rec 6: power01 is documented as normalized 0..1 and was never checked, so
// 2.5 asked a controller for 250% (which grbl clamps internally, diverging
// from the app's own number) and a negative one emitted a negative S.
BOOST_AUTO_TEST_CASE(power_outside_zero_to_one_is_rejected)
{
    for (double power : {-0.5, 1.5}) {
        OperationParams params;
        params.speedMmPerSec = 10.0;
        params.power01 = power;
        const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
        const ValidationResult result = JobValidator::validate(
            tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext());
        BOOST_TEST(!result.isValid());
        // The offending value reaches the message -- the literal '%' next to
        // the place marker must not swallow it.
        bool namesTheValue = false;
        for (const ValidationIssue& issue : result.issues)
            namesTheValue = namesTheValue || issue.message.contains(QString::number(power * 100.0, 'f', 1));
        BOOST_TEST(namesTheValue);
    }
}

// rec 6: with no maxSpeedMmPerSec on the profile -- which is every profile
// the Add Machine wizard makes, since no widget writes that field -- the
// ceiling comes from the controller's own detected $110/$111 instead of the
// check simply being skipped.
BOOST_AUTO_TEST_CASE(a_detected_feed_rate_bounds_the_speed_when_the_profile_does_not)
{
    OperationParams params;
    params.speedMmPerSec = 500.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ValidationContext ctx = readyContext();
    ctx.detectedMaxSpeedMmPerSec = 100.0; // e.g. $110 = 6000 mm/min

    BOOST_TEST(!JobValidator::validate(tp, makeProfile(300000, 300000),
                                       ControllerCapabilities{}, ctx).isValid());
    // Under the ceiling the same job is fine.
    params.speedMmPerSec = 50.0;
    const cam::Toolpath ok = makeToolpath(params, {0, 0}, {1000, 0});
    BOOST_TEST(JobValidator::validate(ok, makeProfile(300000, 300000),
                                      ControllerCapabilities{}, ctx).isValid());
}

// rec 10: grbl answers error:9 to every line while alarm-locked, so a job
// submitted then is rejected line by line without cutting anything.
BOOST_AUTO_TEST_CASE(an_alarmed_controller_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ValidationContext ctx = readyContext();
    ctx.machineAlarmed = true;

    BOOST_TEST(!JobValidator::validate(tp, makeProfile(300000, 300000),
                                       ControllerCapabilities{}, ctx).isValid());
}

// rec 8: an ObjectRef that resolved to nothing (an empty group, an
// operation type that does not match the object kind, a deleted object)
// warns instead of being silently dropped -- the dangerous case being a
// group assigned BESIDE a real shape, where the job is non-empty and used
// to validate clean while missing half its artwork.
BOOST_AUTO_TEST_CASE(unresolved_objects_produce_a_warning)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    tp.unresolvedObjects.push_back(42);

    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext());
    BOOST_TEST(result.isValid()); // a warning alone must not block submission

    bool sawWarning = false;
    for (const ValidationIssue& issue : result.issues)
        sawWarning = sawWarning || issue.severity == ValidationSeverity::Warning;
    BOOST_TEST(sawWarning);
}

BOOST_AUTO_TEST_CASE(speed_over_the_machine_maximum_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 500.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    const ValidationResult result = JobValidator::validate(
        tp, makeProfile(300000, 300000, /*maxSpeedMmPerSec=*/100.0), ControllerCapabilities{}, readyContext());
    BOOST_TEST(!result.isValid());
}

BOOST_AUTO_TEST_CASE(dynamic_power_mode_without_capability_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.powerMode = PowerMode::Dynamic;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ControllerCapabilities caps;
    caps.dynamicPowerMode = false;
    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), caps, readyContext());
    BOOST_TEST(!result.isValid());
}

// OperationParams::zStepMm used to live here and this case checked it
// against caps.zAxis. The field is gone (OperationParams.hpp says why: it
// was validated and then never emitted, so a multi-pass job with a Z step
// ran every pass at the same height), and with it the check -- a validation
// rule for a parameter nothing can set is not a rule.

BOOST_AUTO_TEST_CASE(disconnected_machine_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, ValidationContext{});
    BOOST_TEST(!result.isValid());
}

BOOST_AUTO_TEST_CASE(power_without_a_resolved_max_spindle_speed_is_rejected)
{
    // feat-discovery-machine.md §5/§11: a job with power must never run
    // against GrblCompiler's guessed default -- unknown $30 blocks submission.
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ValidationContext ctx = readyContext();
    ctx.detectedMaxSpindleSpeed.reset();

    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, ctx);
    BOOST_TEST(!result.isValid());
}

BOOST_AUTO_TEST_CASE(zero_power_job_does_not_need_a_resolved_max_spindle_speed)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ValidationContext ctx = readyContext();
    ctx.detectedMaxSpindleSpeed.reset();

    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, ctx);
    BOOST_TEST(result.isValid());
}

BOOST_AUTO_TEST_CASE(disabled_laser_mode_with_dynamic_power_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Dynamic;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ControllerCapabilities caps;
    caps.dynamicPowerMode = true;
    ValidationContext ctx = readyContext();
    ctx.laserModeEnabled = false;

    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), caps, ctx);
    BOOST_TEST(!result.isValid());
}

// Promoted from a warning to an Error by the CAM audit (rec 9): with $32=0
// grbl does not shut the spindle output off for a G0 rapid, so a job whose
// modal state is M3/S!=0 traverses the material firing. A warning next to a
// laser that may already be on is not a guard.
BOOST_AUTO_TEST_CASE(disabled_laser_mode_with_constant_power_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ValidationContext ctx = readyContext();
    ctx.laserModeEnabled = false;

    const ValidationResult result =
        JobValidator::validate(tp, makeProfile(300000, 300000), ControllerCapabilities{}, ctx);
    BOOST_TEST(!result.isValid());
}

BOOST_AUTO_TEST_CASE(unhomed_machine_warns_but_does_not_block)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ControllerCapabilities caps;
    caps.physicalHoming = true;
    ValidationContext ctx = readyContext();
    ctx.homed = false;

    const ValidationResult result = JobValidator::validate(tp, makeProfile(300000, 300000), caps, ctx);
    BOOST_TEST(result.isValid()); // a warning alone must not block submission

    bool sawWarning = false;
    for (const ValidationIssue& issue : result.issues)
        sawWarning = sawWarning || issue.severity == ValidationSeverity::Warning;
    BOOST_TEST(sawWarning);
}

// ─────────────────────────────────────────────────────────────────────
// Rec 15 (audit finding M19): the profile is cross-checked against what
// the controller itself reports.
//
// $130/$131 (maximum travel per axis) were read at handshake time and never
// compared with anything, so a profile claiming a 400 mm bed validated
// clean against a controller that refuses to move past 300 mm: every job
// using that width either stopped at a soft limit mid-cut or drove into the
// frame on a machine without one.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_bed_wider_than_the_controllers_travel_is_rejected)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    ValidationContext ctx = readyContext();
    ctx.detectedMaxTravelXMm = 300.0; // $130
    ctx.detectedMaxTravelYMm = 300.0; // $131

    // A 400 x 300 mm profile on that controller: the X axis cannot reach.
    BOOST_TEST(!JobValidator::validate(
        tp, makeProfile(400000, 300000), ControllerCapabilities{}, ctx).isValid());

    // Exactly the controller's own travel is fine, including the mm -> µm
    // round trip a bed prefilled FROM $130 goes through.
    BOOST_TEST(JobValidator::validate(
        tp, makeProfile(300000, 300000), ControllerCapabilities{}, ctx).isValid());
}

// $23, the homing-direction invert mask, and how NARROW the one thing it can
// decide is. The job's coordinates are MachineView's device frame -- 0..travel
// POSITIVE from the profile's origin corner -- so a machine that homes an axis
// to the far end leaves the bed at negative machine coordinates. That is only
// a FAULT when nothing absorbs the sign, i.e. when work zero sits on machine
// zero: a controller in all-negative space with a work offset placing zero at
// a bed corner is grbl's own default commissioning, and warning there would
// tell the operator to change a correct setting.
//
// Two things are deliberately NOT part of this. The profile's origin/invert
// fields, which say where device (0,0) sits ON the bed and nothing about which
// end of travel an axis homes to -- the common BottomLeft laser homing both
// axes to their minimum must not warn. And the virtual machine's own settings:
// Hazor provisions its simulator with $23=3 because the emulated switches are
// at the min end, which is a fact about the simulator, not a bar real hardware
// has to clear.
BOOST_AUTO_TEST_CASE(a_homing_mask_that_strands_the_bed_in_negative_space_warns)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});

    ControllerCapabilities homing;
    homing.physicalHoming = true;

    const auto warnings = [&](double mask, const MachineProfile& profile,
                              const ControllerCapabilities& caps,
                              std::optional<geometry::PointUm> offset = geometry::PointUm{0, 0}) {
        ValidationContext ctx = readyContext();
        ctx.detectedHomingDirectionMask = mask;
        ctx.detectedWorkOffset = offset;
        int n = 0;
        for (const ValidationIssue& issue :
             JobValidator::validate(tp, profile, caps, ctx).issues) {
            if (issue.severity == ValidationSeverity::Warning
                && issue.message.contains(QStringLiteral("$23")))
                ++n;
        }
        return n;
    };

    MachineProfile plain = makeProfile(300000, 300000); // TopLeft, no inversion
    BOOST_TEST(warnings(3.0, plain, homing) == 0); // both axes home to their minimum
    BOOST_TEST(warnings(0.0, plain, homing) == 1); // neither does -> bed in negative space
    BOOST_TEST(warnings(1.0, plain, homing) == 1); // X only -> Y is the wrong way round
    BOOST_TEST(warnings(2.0, plain, homing) == 1); // Y only -> likewise

    // THE REAL-MACHINE CASE THIS MUST STAY QUIET ABOUT: negative machine
    // space is what grbl ships, and an offset is how work zero gets placed on
    // the bed. Whether the bed still FITS there is checkWorkOffset()'s
    // question, asked against $13x -- not this one's.
    BOOST_TEST(warnings(0.0, plain, homing, geometry::PointUm{-300000, -300000}) == 0);
    // Evaluated per axis: shifting only X still leaves Y stranded at zero.
    BOOST_TEST(warnings(0.0, plain, homing, geometry::PointUm{-300000, 0}) == 1);
    BOOST_TEST(warnings(1.0, plain, homing, geometry::PointUm{10000, 0}) == 1);
    BOOST_TEST(warnings(1.0, plain, homing, geometry::PointUm{0, -300000}) == 0);
    // And an offset nothing has reported is never assumed to be zero.
    BOOST_TEST(warnings(0.0, plain, homing, std::nullopt) == 0);

    // The physical corner is not part of this: the origin corner and the
    // invert flags say WHERE device (0,0) is on the bed, never which end of
    // travel an axis homes to. A BottomLeft profile (the default) and a
    // mirrored-X one both agree with $23=3 and both disagree with $23=0.
    MachineProfile bottomLeft = makeProfile(300000, 300000);
    bottomLeft.hardware.origin = machine::OriginCorner::BottomLeft;
    BOOST_TEST(warnings(3.0, bottomLeft, homing) == 0);
    BOOST_TEST(warnings(0.0, bottomLeft, homing) == 1);
    MachineProfile mirroredX = makeProfile(300000, 300000);
    mirroredX.hardware.invertX = true;
    BOOST_TEST(warnings(3.0, mirroredX, homing) == 0);
    BOOST_TEST(warnings(1.0, mirroredX, homing) == 1);

    // A controller that does not home at all still reports a $23, and on
    // that machine it decides nothing.
    BOOST_TEST(warnings(0.0, plain, ControllerCapabilities{}) == 0);

    // It stays a warning, never a block: the absolute convention is still
    // the operator's to confirm with a test cut.
    ValidationContext ctx = readyContext();
    ctx.detectedHomingDirectionMask = 0.0;
    ctx.detectedWorkOffset = geometry::PointUm{0, 0};
    BOOST_TEST(JobValidator::validate(tp, plain, homing, ctx).isValid());
}

// Rec 19 (finding M6): an operation type with no generator blocks the job
// by name, instead of ToolpathBuilder quietly cutting its contours.
BOOST_AUTO_TEST_CASE(an_unsupported_operation_type_blocks_the_job)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});
    BOOST_TEST(JobValidator::validate(
        tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext()).isValid());

    tp.unsupportedOperations.push_back(7);
    const ValidationResult result = JobValidator::validate(
        tp, makeProfile(300000, 300000), ControllerCapabilities{}, readyContext());
    BOOST_TEST(result.hasErrors());
}

// A margin is a keep-out at the DEVICE's home corner, so on a mirrored axis
// it insets the work-space edge nearest THAT corner. checkBounds() used to
// subtract it from the bed instead, which always insets the right/bottom
// edges: on a TopRight origin that forbade 20 mm of material at the home end
// and, worse, passed a job whose far end compiled to 20 mm beyond the
// machine's own travel. Both directions are pinned here.
BOOST_AUTO_TEST_CASE(a_margin_insets_the_work_area_edge_nearest_the_home_corner)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    const auto validate = [&](machine::OriginCorner origin, geometry::PointUm a,
                              geometry::PointUm b) {
        MachineProfile profile = makeProfile(300000, 300000);
        profile.hardware.origin = origin;
        profile.user.marginXMm = 20.0;
        profile.user.marginYMm = 20.0;
        return JobValidator::validate(makeToolpath(params, a, b), profile,
                                      ControllerCapabilities{}, readyContext());
    };

    // Home at the canvas top-left: the usable area is work [0, 280].
    BOOST_TEST(validate(machine::OriginCorner::TopLeft,
                        {0, 0}, {280000, 280000}).isValid());
    BOOST_TEST(!validate(machine::OriginCorner::TopLeft,
                         {0, 0}, {281000, 281000}).isValid());

    // Home at the canvas bottom-right: the SAME keep-out now sits against
    // work (300, 300), so the usable area is work [20, 300].
    BOOST_TEST(validate(machine::OriginCorner::BottomRight,
                        {20000, 20000}, {300000, 300000}).isValid());
    // The old subtraction accepted exactly this job -- and it compiles to
    // device 320 mm on a 300 mm machine.
    BOOST_TEST(!validate(machine::OriginCorner::BottomRight,
                         {0, 0}, {280000, 280000}).isValid());
}

// §C.9: the canvas origin marker, MachineView and the emitted G-code all
// assume the frame the job commands has its zero at the profile's origin
// corner. GrblCompiler asserts G54 but cannot zero it, so a work offset is
// the one piece of evidence about whether that assumption holds -- and a
// non-zero one is NOT by itself wrong (on a controller whose machine space
// is negative it is how work zero reaches a bed corner at all).
BOOST_AUTO_TEST_CASE(a_work_offset_that_puts_the_bed_out_of_reach_warns)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    const cam::Toolpath tp = makeToolpath(params, {0, 0}, {1000, 0});

    const auto warnings = [&](std::optional<geometry::PointUm> offset) {
        ValidationContext ctx = readyContext();
        ctx.detectedMaxTravelXMm = 300.0;
        ctx.detectedMaxTravelYMm = 300.0;
        ctx.detectedWorkOffset = offset;
        int n = 0;
        for (const ValidationIssue& issue : JobValidator::validate(
                 tp, makeProfile(300000, 300000), ControllerCapabilities{}, ctx).issues) {
            if (issue.severity == ValidationSeverity::Warning
                && issue.message.contains(QStringLiteral("G54/G92")))
                ++n;
        }
        return n;
    };

    BOOST_TEST(warnings(std::nullopt) == 0);                     // nothing reported yet
    BOOST_TEST(warnings(geometry::PointUm{0, 0}) == 0);          // work zero == machine zero
    BOOST_TEST(warnings(geometry::PointUm{-300000, -300000}) == 0); // negative machine space
    BOOST_TEST(warnings(geometry::PointUm{150000, 0}) == 1);     // runs 150 mm past travel
    BOOST_TEST(warnings(geometry::PointUm{-150000, 0}) == 1);    // zero in the middle of the bed
    BOOST_TEST(warnings(geometry::PointUm{150000, 150000}) == 2);// both axes

    // A warning, never a block: like $23, the absolute convention is the
    // operator's to confirm, and a machine with no homing at all legitimately
    // reports an offset the app cannot interpret.
    ValidationContext ctx = readyContext();
    ctx.detectedMaxTravelXMm = 300.0;
    ctx.detectedWorkOffset = geometry::PointUm{150000, 0};
    BOOST_TEST(JobValidator::validate(tp, makeProfile(300000, 300000),
                                       ControllerCapabilities{}, ctx).isValid());
}

// ─────────────────────────────────────────────────────────────────────
// Job placement (feat-audid-origin.md §1-3): the reference a non-absolute
// job is placed from has to be a fact, and the validator says when it was a
// fallback instead.
// ─────────────────────────────────────────────────────────────────────

namespace {

cam::Toolpath placedToolpath()
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    return makeToolpath(params, {10000, 10000}, {20000, 20000});
}

int issuesMentioning(const ValidationResult& result, const QString& text, ValidationSeverity severity)
{
    int n = 0;
    for (const ValidationIssue& issue : result.issues)
        if (issue.severity == severity && issue.message.contains(text)) ++n;
    return n;
}

} // namespace

BOOST_AUTO_TEST_CASE(user_origin_mode_blocks_until_an_origin_is_set_and_warns_when_stale)
{
    MachineProfile profile = makeProfile(300000, 300000);
    profile.user.startFrom = StartFrom::UserOrigin;

    ValidationContext ctx = readyContext();
    ValidationResult result = JobValidator::validate(placedToolpath(), profile,
                                                     ControllerCapabilities{}, ctx);
    BOOST_TEST(!result.isValid()); // blocking error: never silently burn at the home corner
    BOOST_TEST(issuesMentioning(result, QStringLiteral("no origin has been set"),
                                ValidationSeverity::Error) == 1);

    ctx.userOriginSet = true;
    result = JobValidator::validate(placedToolpath(), profile, ControllerCapabilities{}, ctx);
    BOOST_TEST(result.isValid());
    BOOST_TEST(issuesMentioning(result, QStringLiteral("origin"), ValidationSeverity::Warning) == 0);

    ctx.userOriginStale = true;
    result = JobValidator::validate(placedToolpath(), profile, ControllerCapabilities{}, ctx);
    BOOST_TEST(result.isValid());
    BOOST_TEST(issuesMentioning(result, QStringLiteral("reconnected or reset"),
                                ValidationSeverity::Warning) == 1);

    // Absolute Coords has no use for an origin and never mentions one.
    profile.user.startFrom = StartFrom::AbsoluteCoords;
    ctx.userOriginSet = false;
    result = JobValidator::validate(placedToolpath(), profile, ControllerCapabilities{}, ctx);
    BOOST_TEST(issuesMentioning(result, QStringLiteral("origin has been set"),
                                ValidationSeverity::Error) == 0);
}

BOOST_AUTO_TEST_CASE(current_position_mode_blocks_a_connected_machine_with_no_reported_position)
{
    MachineProfile profile = makeProfile(300000, 300000);
    profile.user.startFrom = StartFrom::CurrentPosition;

    ValidationContext ctx = readyContext();
    ValidationResult result = JobValidator::validate(placedToolpath(), profile,
                                                     ControllerCapabilities{}, ctx);
    BOOST_TEST(!result.isValid());
    BOOST_TEST(issuesMentioning(result, QStringLiteral("has not reported where the head is"),
                                ValidationSeverity::Error) == 1);

    ctx.headPositionKnown = true;
    result = JobValidator::validate(placedToolpath(), profile, ControllerCapabilities{}, ctx);
    BOOST_TEST(result.isValid());

    // Disconnected is already its own error; a second one about the
    // position would only repeat it.
    ctx.headPositionKnown = false;
    ctx.connected = false;
    result = JobValidator::validate(placedToolpath(), profile, ControllerCapabilities{}, ctx);
    BOOST_TEST(issuesMentioning(result, QStringLiteral("has not reported where the head is"),
                                ValidationSeverity::Error) == 0);
}

// Homing is an Absolute Coords concern: the other two modes exist for a
// machine that does not know where it is.
BOOST_AUTO_TEST_CASE(the_not_homed_warning_only_applies_to_absolute_coords)
{
    MachineProfile profile = makeProfile(300000, 300000);
    ControllerCapabilities caps;
    caps.physicalHoming = true;
    ValidationContext ctx = readyContext();
    ctx.headPositionKnown = true;
    ctx.userOriginSet = true;

    profile.user.startFrom = StartFrom::AbsoluteCoords;
    BOOST_TEST(issuesMentioning(JobValidator::validate(placedToolpath(), profile, caps, ctx),
                                QStringLiteral("homed"), ValidationSeverity::Warning) == 1);
    profile.user.startFrom = StartFrom::UserOrigin;
    BOOST_TEST(issuesMentioning(JobValidator::validate(placedToolpath(), profile, caps, ctx),
                                QStringLiteral("homed"), ValidationSeverity::Warning) == 0);
    profile.user.startFrom = StartFrom::CurrentPosition;
    BOOST_TEST(issuesMentioning(JobValidator::validate(placedToolpath(), profile, caps, ctx),
                                QStringLiteral("homed"), ValidationSeverity::Warning) == 0);
}

// Raster overscan / turnaround moves past the image edge must be caught by
// JobValidator before a single line is compiled or streamed to the machine.
BOOST_AUTO_TEST_CASE(raster_overscan_past_bed_edge_blocks_validation)
{
    auto dithered = std::make_shared<cam::DitheredRaster>();
    dithered->width = 50;
    dithered->height = 20;
    dithered->pixels.assign(50 * 20, 255);

    OperationParams params;
    params.speedMmPerSec = 50.0;
    params.power01 = 0.5;

    cam::Toolpath tp;
    tp.settings.push_back(params);
    cam::RasterSeg seg;
    seg.source = dithered;
    seg.origin = {1000, 10000}; // X = 1 mm
    seg.stepX = 100;
    seg.stepY = 100;
    seg.overscan = 3000; // 3 mm overscan -> reaches X = -2.1 mm
    seg.method = ScanMethod::HorizontalBidirectional;
    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);
    tp.bounds = {1000, 10000, 6000, 12000};

    const MachineProfile profile = makeProfile(100000, 100000);
    const ValidationResult bad =
        JobValidator::validate(tp, profile, ControllerCapabilities{}, readyContext());
    BOOST_TEST(!bad.isValid());
    BOOST_TEST(issuesMentioning(bad, QStringLiteral("overscan"), ValidationSeverity::Error) == 1);

    // Move clear of the edge (X = 10 mm): now overscan fits inside [0, 100].
    std::get<cam::RasterSeg>(tp.segments[0].geom).origin = {10000, 10000};
    tp.bounds = {10000, 10000, 15000, 12000};
    const ValidationResult ok =
        JobValidator::validate(tp, profile, ControllerCapabilities{}, readyContext());
    BOOST_TEST(ok.isValid());
}

// With swapXY enabled, controller X ($130) backs bed height and controller Y
// ($131) backs bed width.
BOOST_AUTO_TEST_CASE(swap_xy_compares_controller_travel_against_swapped_bed_axes)
{
    MachineProfile profile = makeProfile(400000, 200000); // 400 x 200 mm bed
    profile.hardware.swapXY = true;

    ValidationContext matching = readyContext();
    matching.detectedMaxTravelXMm = 200.0; // $130 matches bed height (200)
    matching.detectedMaxTravelYMm = 400.0; // $131 matches bed width (400)
    BOOST_TEST(JobValidator::validate(placedToolpath(), profile,
                                      ControllerCapabilities{}, matching).isValid());

    ValidationContext swappedWrong = readyContext();
    swappedWrong.detectedMaxTravelXMm = 400.0;
    swappedWrong.detectedMaxTravelYMm = 200.0; // $131 too small for 400 mm width
    const ValidationResult result = JobValidator::validate(
        placedToolpath(), profile, ControllerCapabilities{}, swappedWrong);
    BOOST_TEST(!result.isValid());
    BOOST_TEST(issuesMentioning(result, QStringLiteral("$131"), ValidationSeverity::Error) == 1);
}

// A keep-out margin insets the usable area at the home corner and must not
// cause a false G54/G92 work-offset warning when WCO is zero.
BOOST_AUTO_TEST_CASE(work_offset_zero_with_margins_does_not_false_warn)
{
    MachineProfile profile = makeProfile(300000, 300000);
    profile.hardware.origin = machine::OriginCorner::BottomLeft;
    profile.user.marginXMm = 10.0;
    profile.user.marginYMm = 10.0;

    ValidationContext ctx = readyContext();
    ctx.detectedMaxTravelXMm = 300.0;
    ctx.detectedMaxTravelYMm = 300.0;
    ctx.detectedWorkOffset = geometry::PointUm{0, 0};

    const ValidationResult result = JobValidator::validate(
        placedToolpath(), profile, ControllerCapabilities{}, ctx);
    BOOST_TEST(result.isValid());
    BOOST_TEST(issuesMentioning(result, QStringLiteral("G54/G92"), ValidationSeverity::Warning) == 0);
}

// PowerMode::Default resolves to Dynamic (M4) on controllers that support it,
// so a modulated Grayscale/Halftone raster using Default must not produce a
// false "not in dynamic (M4) power mode" warning, while Constant (M3) does.
BOOST_AUTO_TEST_CASE(default_power_mode_does_not_false_warn_on_modulated_raster)
{
    auto dithered = std::make_shared<cam::DitheredRaster>();
    dithered->width = 10;
    dithered->height = 10;
    dithered->pixels.assign(100, 128);

    const auto runWith = [&](PowerMode mode) {
        OperationParams params;
        params.speedMmPerSec = 50.0;
        params.power01 = 0.5;
        params.powerMode = mode;

        cam::Toolpath tp;
        tp.settings.push_back(params);
        cam::RasterSeg seg;
        seg.source = dithered;
        seg.origin = {10000, 10000};
        seg.stepX = 100;
        seg.stepY = 100;
        seg.modulated = true;
        seg.method = ScanMethod::HorizontalBidirectional;
        cam::SegmentRecord rec;
        rec.geom = seg;
        rec.settings = cam::SettingsIndex{0};
        tp.segments.push_back(rec);
        tp.bounds = {10000, 10000, 11000, 11000};

        ControllerCapabilities caps;
        caps.dynamicPowerMode = true;
        return JobValidator::validate(tp, makeProfile(100000, 100000), caps, readyContext());
    };

    BOOST_TEST(issuesMentioning(runWith(PowerMode::Default),
                                QStringLiteral("dynamic (M4)"), ValidationSeverity::Warning) == 0);
    BOOST_TEST(issuesMentioning(runWith(PowerMode::Constant),
                                QStringLiteral("dynamic (M4)"), ValidationSeverity::Warning) == 1);
}
