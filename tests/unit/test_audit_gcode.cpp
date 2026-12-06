#define BOOST_TEST_MODULE audit_gcode
#include <boost/test/included/unit_test.hpp>

#include "cam/JobSnapshot.hpp"
#include "cam/ToolpathBuilder.hpp"
#include "cam/raster/DitheredRaster.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"
#include "cam/raster/Dither.hpp"
#include "cam/raster/GraySource.hpp"
#include "cam/vector/FillGen.hpp"
#include "geometry/Offset.hpp"
#include "machine/jobs/JobValidator.hpp"

#include <QByteArrayList>

// CAM audit (2026-11): tests for the GENERATE -> VALIDATE -> COMPILE half
// of the pipeline. Every case here documents behaviour the audit found and
// judged wrong or unguarded.
//
// The phase 0/1 fixes (§6 recs 1-10) landed, so the cases those recs cover
// now assert the CORRECTED behaviour and name the defect they replaced; the
// rest still pin current behaviour and say which phase owns them.
//
// Pure stages only (§C.8): no transport, no session, no hardware
// (AGENTS.md §1). Session-side findings live in test_audit_session.cpp.

namespace {

// TopLeft + no flips/swap + zero margin => toDevice() is the identity,
// same convention test_grblcompiler.cpp uses so expected G-code can be
// predicted by hand.
MachineProfile identityProfile()
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = 100000;  // 100 x 100 mm
    profile.hardware.bed.heightUm = 100000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    profile.hardware.maxSpeedMmPerSec = 200.0;
    // A $30 the validator will accept, so cases about OTHER parameters are
    // not masked by the "max spindle speed unknown" error.
    profile.controllerSettings.maxSpindleSpeed.value = 1000.0;
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Manual;
    return profile;
}

// Connected + validated + homed, so connection/homing checks never mask
// the parameter findings under test.
ValidationContext readyContext()
{
    ValidationContext ctx;
    ctx.connected = true;
    ctx.firmwareValidated = true;
    ctx.homed = true;
    ctx.detectedMaxSpindleSpeed = 1000.0;
    ctx.laserModeEnabled = true;
    return ctx;
}

cam::Toolpath oneLineToolpath(OperationParams params, geometry::PointUm a, geometry::PointUm b)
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

OperationParams sane()
{
    OperationParams p;
    p.speedMmPerSec = 10.0;
    p.power01 = 0.5;
    p.powerMode = PowerMode::Constant;
    return p;
}

QByteArrayList compileLines(const cam::Toolpath& tp, const MachineProfile& profile)
{
    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, profile);
    BOOST_REQUIRE(result.ok());
    QByteArrayList lines;
    while (result.job->stream->hasNext()) {
        QByteArray line = result.job->stream->next();
        lines.push_back(line.trimmed());
    }
    return lines;
}

QString joined(const QByteArrayList& lines)
{
    QString out;
    for (const QByteArray& l : lines) out += QString::fromUtf8(l) + QLatin1Char('\n');
    return out;
}

int countLinesStartingWith(const QByteArrayList& lines, const char* prefix)
{
    int n = 0;
    for (const QByteArray& l : lines)
        if (l.startsWith(prefix)) ++n;
    return n;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 1 (M14), rec 20: a margin INSETS the usable area.
//
// JobValidator::checkBounds() checks the toolpath against the work area in
// WORK space, justified by a comment asserting MachineView::toDevice() is
// "a bijection whose domain is [0,bedWidth]x[0,bedHeight]". But toDevice()
// ends with `return {ax + m_marginX, ay + m_marginY}` and makeMachineView()
// feeds it user.marginXMm/YMm -- so with a margin the device RANGE is
// [margin, bed+margin], and a job that validated clean still compiled to
// coordinates beyond the bed.
//
// The margin is a keep-out at the home corner, so the honest reading is
// that it SHRINKS what a job may use: the validator now compares against
// bed - margin, which makes the bed guarantee true again in device space.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_margin_shrinks_the_area_a_job_may_use)
{
    MachineProfile profile = identityProfile();
    profile.user.marginXMm = 20.0; // 20 mm keep-out from the home corner
    profile.user.marginYMm = 20.0;

    // A line that ends exactly ON the far bed corner: legal in work space
    // with no margin, out of the usable area with one.
    const cam::Toolpath tp = oneLineToolpath(sane(), {0, 0}, {100000, 100000});

    const ValidationResult validation = JobValidator::validate(
        tp, profile, GrblCompiler().capabilities(), readyContext());
    BOOST_TEST(validation.hasErrors());

    // The same job inside the inset area passes, so the gate is the margin
    // and not a newly broken bounds check: 80 x 80 mm is exactly the usable
    // area of a 100 mm bed with a 20 mm margin.
    const cam::Toolpath inside = oneLineToolpath(sane(), {0, 0}, {80000, 80000});
    BOOST_TEST(JobValidator::validate(
        inside, profile, GrblCompiler().capabilities(), readyContext()).isValid());
    // ...and it compiles to the far edge of the bed, never past it.
    const QString gcode = joined(compileLines(inside, profile));
    BOOST_TEST(gcode.contains(QStringLiteral("X100Y100")));
}

// Same geometry, margin removed: proves the overrun above is the margin's
// doing and not an unrelated mapping bug.
BOOST_AUTO_TEST_CASE(without_a_margin_the_same_job_stays_inside_the_bed)
{
    const MachineProfile profile = identityProfile();
    const cam::Toolpath tp = oneLineToolpath(sane(), {0, 0}, {100000, 100000});
    const QString gcode = joined(compileLines(tp, profile));
    BOOST_TEST(gcode.contains(QStringLiteral("X100Y100")));
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 2, rec 6: a lower bound on speed.
//
// OperationParams defaults speedMmPerSec to 0.0 and
// ImageController::createOperation() never overwrites it, so a freshly
// created operation that the user never touched carried speed 0.
// checkSpeedAndPower() only tested `params.speedMmPerSec > maxSpeed`, so 0
// (and negatives) sailed through, and the compiler emitted "F0.0000" --
// which grbl answers with error:22 (undefined feed rate) for EVERY cut line
// in the job, while the session went on to report Completed.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(zero_speed_is_rejected_before_it_can_compile_to_F0)
{
    OperationParams params = sane();
    params.speedMmPerSec = 0.0; // the default a new Operation really has

    const cam::Toolpath tp = oneLineToolpath(params, {0, 0}, {10000, 0});
    const ValidationResult validation = JobValidator::validate(
        tp, identityProfile(), GrblCompiler().capabilities(), readyContext());

    BOOST_TEST(validation.hasErrors());
    // The compiler is not the gate and still emits what it is given -- the
    // validator is what keeps this off a machine. Pinned so the division of
    // labour stays visible.
    BOOST_TEST(joined(compileLines(tp, identityProfile())).contains(QStringLiteral("F0")));
}

BOOST_AUTO_TEST_CASE(negative_speed_is_rejected)
{
    OperationParams params = sane();
    params.speedMmPerSec = -50.0;

    const cam::Toolpath tp = oneLineToolpath(params, {0, 0}, {10000, 0});
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 3, rec 6: power01 is range-checked by the validator and
// clamped by the compiler.
//
// It was documented as "Normalized 0..1" but never clamped, neither by the
// validator nor by GrblCompiler::cutTo(), which multiplied it straight into
// S. A project file (or a future UI/automation path) carrying 2.5 asked the
// controller for 250% power; grbl clamps S to $30 internally, so the REAL
// damage was that the app's own number and the machine's behaviour silently
// disagreed -- and a NEGATIVE value emitted a negative S, which grbl
// rejects.
//
// Both halves are kept: validation blocks the job, and the clamp means any
// OTHER caller of compile() (a test, an export, automation) still cannot
// emit an S no controller will honour as written.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(power_above_one_is_rejected_and_clamped)
{
    OperationParams params = sane();
    params.power01 = 2.5;

    const cam::Toolpath tp = oneLineToolpath(params, {0, 0}, {10000, 0});
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());

    // $30 = 1000, so the clamp emits S1000 rather than the old S2500.
    const QString gcode = joined(compileLines(tp, identityProfile()));
    BOOST_TEST(gcode.contains(QStringLiteral("S1000")));
    BOOST_TEST(!gcode.contains(QStringLiteral("S2500")));
}

BOOST_AUTO_TEST_CASE(negative_power_is_rejected_and_clamped)
{
    OperationParams params = sane();
    params.power01 = -0.5;

    const cam::Toolpath tp = oneLineToolpath(params, {0, 0}, {10000, 0});
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());

    // The clamp now rides on the mode line: the laser is enabled at "M3S0"
    // and a power of zero IS that modal S, so there is no separate "S0" on
    // the G1 to look for. What the case is about is unchanged -- no
    // negative S reaches the machine.
    const QString gcode = joined(compileLines(tp, identityProfile()));
    BOOST_TEST(gcode.contains(QStringLiteral("M3S0")));
    BOOST_TEST(!gcode.contains(QStringLiteral("S-")));
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 4, rec 9: the job preamble puts the laser in a known
// state.
//
// compile() emitted only "G21" and "G90". GrblCompiler tracked spindle
// state in a local `Spindle spindle = Spindle::Off`, i.e. it ASSUMED the
// controller was M5 when the job started, so ensureLaserOff() emitted
// nothing before the first G0. If the controller's modal state was actually
// M3 with a non-zero S -- left over from an aborted job, a frame, or a
// manual test fire -- then with $32=0 (which the validator now treats as an
// Error rather than a warning) that first rapid traversed the material
// firing.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_preamble_asserts_a_laser_off_state_before_moving)
{
    const QByteArrayList lines = compileLines(oneLineToolpath(sane(), {5000, 5000}, {10000, 5000}),
                                              identityProfile());
    BOOST_REQUIRE(lines.size() >= 7);
    // M5 first, so even a controller that rejects a later preamble line is
    // already dark. M9 second, for the same reason applied to the air pin:
    // inherit no modal state the previous job may have left latched.
    BOOST_TEST(lines[0] == QByteArray("M5"));
    BOOST_TEST(lines[1] == QByteArray("M9"));
    BOOST_TEST(lines[2] == QByteArray("G21"));
    BOOST_TEST(lines[3] == QByteArray("G90"));
    BOOST_TEST(lines[4] == QByteArray("G94")); // feed is mm/min, not inverse time
    BOOST_TEST(lines[5] == QByteArray("G54")); // no leftover work-coordinate offset
    // Only then does anything move.
    BOOST_TEST(lines[6].startsWith("G0X"));
    // This operation does not ask for air, so nothing was turned on and the
    // job ends on the laser-off alone.
    BOOST_TEST(lines.last() == QByteArray("M5"));
}

// $32=0 with power is an Error now, not a warning (rec 9): with laser mode
// off grbl does not shut the spindle output off for a G0, so the state the
// preamble asserts is the only thing between a rapid and a burn line across
// the material.
BOOST_AUTO_TEST_CASE(laser_mode_disabled_blocks_a_powered_job)
{
    ValidationContext ctx = readyContext();
    ctx.laserModeEnabled = false;

    const cam::Toolpath tp = oneLineToolpath(sane(), {0, 0}, {10000, 0});
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), ctx).hasErrors());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 5 (M1), rec 12: raster uses the laser-mode idiom.
//
// GrblCompiler's RasterSeg branch used to route every "off" sample through
// travelTo(), which calls ensureLaserOff() -> "M5", and every "on" sample
// through cutTo(), which re-emits "M3". In grbl both M-codes force a
// planner sync: the gantry fully decelerates to a stop and re-accelerates
// at EVERY gap in the image, and the first pixel after each gap burns
// deeper because the head is barely moving there.
//
// Now the laser is enabled once per raster segment at zero power ("M3 S0",
// or M4 for a dynamic-power operation) and the beam is controlled by S
// alone -- LaserGRBL's own PWM path (GrblFile.cs). S0 is what keeps the
// beam off across a gap, which is why an off move is safe even on a
// controller whose $32 laser mode is disabled.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(raster_enables_the_laser_once_and_then_uses_S_alone)
{
    // A 4x2 checker-ish raster: row 0 has two separate on-chains, row 1 one.
    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->width = 4;
    raster->height = 2;
    raster->pixels = {255, 0, 255, 0,
                      255, 255, 0, 0};

    OperationParams params = sane();
    cam::Toolpath tp;
    tp.settings.push_back(params);
    cam::SegmentRecord rec;
    cam::RasterSeg seg;
    seg.source = raster;
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);
    tp.bounds = geometry::RectUm::fromPoints({0, 0}, {4000, 2000});

    const QByteArrayList lines = compileLines(tp, identityProfile());
    // Three chains across two rows, and the laser is commanded on exactly
    // ONCE -- "M3 S0", before any motion. The only M5s are the preamble's
    // (rec 9's known-state assertion) and the one that ends the job.
    BOOST_TEST(countLinesStartingWith(lines, "M3") == 1);
    BOOST_TEST(countLinesStartingWith(lines, "M5") == 2);
    const QString gcode = joined(lines);
    BOOST_TEST(gcode.contains(QStringLiteral("M3S0")));
    // Every gap is a rapid that re-asserts zero power on the same line, so
    // there is no instant where the head moves with power still commanded.
    // Inside the scanline that rapid is a delta (P1.1): +1 mm across the
    // blank pixel between the row's two chains.
    BOOST_TEST(gcode.contains(QStringLiteral("G0X1S0")));
    // And the lit runs carry the operation's power.
    BOOST_TEST(gcode.contains(QStringLiteral("S500")));
}

// A dynamic-power raster asks for M4 instead, still exactly once.
BOOST_AUTO_TEST_CASE(a_dynamic_power_raster_enables_M4_once)
{
    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->width = 3;
    raster->height = 1;
    raster->pixels = {0, 255, 0};

    OperationParams params = sane();
    params.powerMode = PowerMode::Dynamic;
    cam::Toolpath tp;
    tp.settings.push_back(params);
    cam::SegmentRecord rec;
    cam::RasterSeg seg;
    seg.source = raster;
    seg.stepX = 1000;
    seg.stepY = 1000;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    const QByteArrayList lines = compileLines(tp, identityProfile());
    BOOST_TEST(countLinesStartingWith(lines, "M4") == 1);
    BOOST_TEST(countLinesStartingWith(lines, "M3") == 0);
    BOOST_TEST(joined(lines).contains(QStringLiteral("M4S0")));
}

// A scan pattern with no traversal is refused by BOTH gates rather than
// quietly producing an empty raster: scanRaster() used to assert(), which
// `build.sh --config Release` turns into a no-op (NDEBUG), so the job
// reported success having engraved nothing. The enum is persisted, so a
// .hburn file really can carry one.
BOOST_AUTO_TEST_CASE(an_unimplemented_scan_pattern_is_refused_not_skipped)
{
    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->width = 2;
    raster->height = 1;
    raster->pixels = {255, 255};

    cam::Toolpath tp;
    tp.settings.push_back(sane());
    cam::SegmentRecord rec;
    cam::RasterSeg seg;
    seg.source = raster;
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::Crosshatch; // phase 5, no traversal exists
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);
    tp.bounds = geometry::RectUm::fromPoints({0, 0}, {2000, 1000});

    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());
    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(!result.ok());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 6 (M6), rec 19: Dots is refused, not mis-compiled.
//
// OperationMode::Dots was offered in the Operations panel's Add menu,
// persisted by ProjectFileService, and silently compiled as if it were a
// Cut: ToolpathBuilder's mode dispatch handled Raster, Image and Fill
// explicitly and let EVERYTHING else fall into the vector contour branch.
// A user picking "Dots" got contour cutting -- the outline of the artwork
// burned -- with no warning anywhere that the mode is unimplemented.
//
// It now contributes no geometry and is recorded in
// Toolpath::unsupportedOperations, which JobValidator turns into an Error;
// the panel no longer offers it either (the enum stays, because a saved
// file may carry one).
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_dots_operation_is_refused_instead_of_cut_as_a_contour)
{
    cam::JobSnapshot snapshot;
    cam::JobOperationSnapshot op;
    op.sourceOperation = 1;
    op.process = OperationProcess::Engrave;
    op.mode = OperationMode::Dots;
    op.params = sane();

    cam::JobObjectSnapshot obj;
    obj.sourceObject = 1;
    obj.path.moveTo({0, 0});
    obj.path.lineTo({10000, 0});
    obj.path.lineTo({10000, 10000});
    obj.closed = true;
    op.objects.push_back(obj);
    snapshot.operations.push_back(op);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_TEST(tp.segments.empty()); // nothing is cut...
    BOOST_REQUIRE(tp.unsupportedOperations.size() == 1u);
    BOOST_TEST(tp.unsupportedOperations[0] == 1u); // ...and the operation is named
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());
}

// The same geometry on a Cut operation still cuts: 2 drawn edges + 1
// synthesised closing edge. This is the control case proving the refusal
// above is about the TYPE, not about the artwork.
BOOST_AUTO_TEST_CASE(the_same_geometry_as_a_cut_still_produces_contours)
{
    cam::JobSnapshot snapshot;
    cam::JobOperationSnapshot op;
    op.sourceOperation = 1;
    op.process = OperationProcess::Cut;
    op.params = sane();

    cam::JobObjectSnapshot obj;
    obj.sourceObject = 1;
    obj.path.moveTo({0, 0});
    obj.path.lineTo({10000, 0});
    obj.path.lineTo({10000, 10000});
    obj.closed = true;
    op.objects.push_back(obj);
    snapshot.operations.push_back(op);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_TEST(tp.segments.size() == 3u);
    BOOST_TEST(tp.unsupportedOperations.empty());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 7 (M11), rec 18: the pass count is clamped, not wrapped.
//
// ToolpathBuilder did `static_cast<std::uint16_t>(std::max(1, passes))`, so
// 65536 wrapped to 0 and the `for (pass = 0; pass < group.passes; ++pass)`
// loop body never ran: the operation's geometry vanished from the job
// entirely. The Operations panel's spin box caps at 999, but
// ProjectFileService read `passes` straight out of JSON with no clamp, so a
// file (or any non-panel writer) could reach this. Both ends now clamp to
// the same shared kMaxPasses.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(an_absurd_pass_count_is_clamped_instead_of_wrapping_to_zero)
{
    cam::JobSnapshot snapshot;
    cam::JobOperationSnapshot op;
    op.sourceOperation = 1;
    op.process = OperationProcess::Cut;
    op.params = sane();
    op.params.passes = 65536; // the exact value that used to wrap to 0

    cam::JobObjectSnapshot obj;
    obj.path.moveTo({0, 0});
    obj.path.lineTo({10000, 0});
    op.objects.push_back(obj);
    snapshot.operations.push_back(op);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_REQUIRE(tp.groups.size() == 1u);
    BOOST_TEST(tp.groups[0].passes == kMaxPasses);
    BOOST_TEST(tp.segments.size() == static_cast<std::size_t>(kMaxPasses)); // one edge per pass
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).isValid());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 8 (M16), rec 18: one unit for every dwell.
//
// DwellSeg divided `milliseconds` by 1000 before emitting "G4 P<seconds>";
// ControlOp::Wait passed `value` through unconverted. Both land in the same
// "G4 P" line, so one of the two was wrong by 1000x. Latent (nothing
// produces either yet), which is exactly why it had to be settled before
// something does: both are milliseconds now, stated on the field itself.
//
// M62/M66 went the other way. They are LinuxCNC/grblHAL codes that plain
// grbl answers with error:20, and since rec 1 an error ENDS the job -- so
// emitting them would abort a run mid-stream rather than being the no-op
// the old code assumed. The compiler refuses them up front instead, the
// same way it refuses curve segments it cannot express.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(dwell_and_control_wait_agree_on_milliseconds)
{
    cam::Toolpath tp;
    tp.settings.push_back(sane());

    cam::SegmentRecord dwell;
    dwell.geom = cam::DwellSeg{{0, 0}, 500.0}; // 500 ms
    dwell.settings = cam::SettingsIndex{0};
    tp.segments.push_back(dwell);

    cam::SegmentRecord wait;
    cam::ControlOp op;
    op.kind = cam::ControlOp::Wait;
    op.value = 500.0; // same number, same intent, same unit
    wait.geom = op;
    wait.settings = cam::SettingsIndex{0};
    tp.segments.push_back(wait);

    const QString gcode = joined(compileLines(tp, identityProfile()));
    BOOST_TEST(gcode.count(QStringLiteral("G4P0.5")) == 2);
    BOOST_TEST(!gcode.contains(QStringLiteral("G4P500")));
}

BOOST_AUTO_TEST_CASE(digital_io_control_ops_are_refused_rather_than_emitted_as_M62)
{
    cam::Toolpath tp;
    tp.settings.push_back(sane());
    cam::SegmentRecord rec;
    cam::ControlOp op;
    op.kind = cam::ControlOp::SetOutput;
    op.mask = 1;
    rec.geom = op;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(!result.ok());
    BOOST_TEST(!result.errorMessage.isEmpty());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 9, rec 10: validation has an alarm gate.
//
// JobValidator had no notion of the controller being in ALARM, and
// ValidationContext carried no field for it. A job submitted while grbl was
// alarmed validated clean; every line was then answered error:9 ("G-code
// locked out during alarm or jog"). MachineController tracks the latch from
// the session's status reports and alarm errors, so the validator stays
// pure data-in/data-out.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(an_alarmed_controller_blocks_submission)
{
    const cam::Toolpath tp = oneLineToolpath(sane(), {0, 0}, {10000, 0});
    ValidationContext ctx = readyContext();
    ctx.machineAlarmed = true;
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), ctx).hasErrors());

    // Not alarmed, same job: still fine, so the gate is the alarm and not
    // some other newly added check.
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).isValid());
}

// ─────────────────────────────────────────────────────────────────────
// CONFIRMED-CORRECT behaviour worth locking down while auditing: the
// things the audit checked and found sound.
// ─────────────────────────────────────────────────────────────────────

// Kerf is applied outward regardless of the source contour's winding --
// Clipper2's own is_reversed handling (clipper.offset.cpp:152) negates the
// delta for a negatively-wound path, so geometry::offsetPath() does not
// need to normalise orientation itself. Worth a test because an
// orientation-dependent kerf would silently UNDERsize every clockwise part.
BOOST_AUTO_TEST_CASE(outward_kerf_grows_both_windings)
{
    auto boundsOfOffset = [](bool clockwise) {
        geometry::Path p;
        if (clockwise) {
            p.moveTo({0, 0}); p.lineTo({10000, 0}); p.lineTo({10000, 10000}); p.lineTo({0, 10000});
        } else {
            p.moveTo({0, 0}); p.lineTo({0, 10000}); p.lineTo({10000, 10000}); p.lineTo({10000, 0});
        }
        p.close();
        return geometry::offsetPath(p, 500, geometry::OffsetDirection::Outward).bounds();
    };

    for (bool cw : {true, false}) {
        const geometry::RectUm r = boundsOfOffset(cw);
        BOOST_TEST(r.left == -500);
        BOOST_TEST(r.top == -500);
        BOOST_TEST(r.right == 10500);
        BOOST_TEST(r.bottom == 10500);
    }
}

// An out-of-bed job IS blocked when no margin is involved -- the bounds
// check itself works, which is what makes FINDING 1 specifically a margin
// bug rather than a missing check.
BOOST_AUTO_TEST_CASE(an_out_of_bed_job_is_an_error_without_a_margin)
{
    const cam::Toolpath tp = oneLineToolpath(sane(), {0, 0}, {150000, 10000});
    const ValidationResult validation = JobValidator::validate(
        tp, identityProfile(), GrblCompiler().capabilities(), readyContext());
    BOOST_TEST(validation.hasErrors());
}

// Negative work coordinates (an object dragged off the top-left of the
// canvas) are rejected too.
BOOST_AUTO_TEST_CASE(negative_work_coordinates_are_an_error)
{
    const cam::Toolpath tp = oneLineToolpath(sane(), {-5000, 1000}, {10000, 1000});
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), readyContext()).hasErrors());
}

// A missing/unverified $30 blocks any job that uses power -- the one
// "never guess a device scale" guard the audit found fully wired.
BOOST_AUTO_TEST_CASE(an_unverified_max_spindle_speed_blocks_a_powered_job)
{
    ValidationContext ctx = readyContext();
    ctx.detectedMaxSpindleSpeed.reset();

    const cam::Toolpath tp = oneLineToolpath(sane(), {0, 0}, {10000, 0});
    BOOST_TEST(JobValidator::validate(tp, identityProfile(),
                                      GrblCompiler().capabilities(), ctx).hasErrors());
}

// An open subpath inside a compound path never gains a closing edge, even
// when a sibling subpath is closed (ToolpathBuilder's anyExplicitClose
// logic). This is the "a cut the user never drew" case its own comment
// describes; re-pinned here because the audit depends on it holding.
BOOST_AUTO_TEST_CASE(an_open_subpath_beside_a_closed_one_gets_no_closing_edge)
{
    cam::JobSnapshot snapshot;
    cam::JobOperationSnapshot op;
    op.process = OperationProcess::Cut;
    op.params = sane();

    cam::JobObjectSnapshot obj;
    obj.path.moveTo({0, 0});            // closed triangle
    obj.path.lineTo({10000, 0});
    obj.path.lineTo({10000, 10000});
    obj.path.close();
    obj.path.moveTo({20000, 0});        // open two-point line
    obj.path.lineTo({30000, 0});
    obj.closed = true;                  // the misleading whole-path flag
    op.objects.push_back(obj);
    snapshot.operations.push_back(op);

    const cam::Toolpath tp = cam::buildToolpath(snapshot);
    BOOST_REQUIRE(tp.groups.size() == 2u);
    BOOST_TEST(tp.groups[0].closed);
    BOOST_TEST(!tp.groups[1].closed);
    // 2 edges + 1 closing edge for the triangle, 1 edge for the open line.
    BOOST_TEST(tp.segments.size() == 4u);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 10 (M5), rec 16: the hatch keeps every interior row.
//
// generateHatch() used to drop an entire interior scanline wherever a
// left/right extremum VERTEX landed exactly on the hatch grid. Its straddle
// test was closed on both ends, and its own comment argued the resulting
// double-count at a shared vertex was "harmless, since pairing two
// identical crossing values produces a zero-length segment, filtered out
// below". That is true at a SHARP vertex (a local extremum in the scan
// axis), but not at the widest point of a shape: there, both edges meeting
// at the left vertex straddle the scanline and contribute the same
// crossing, so even-odd pairing read "enter then immediately exit" and the
// whole span to the right vertex was classified as outside.
//
// A diamond is the minimal case, and any pitch that divides its half-height
// hit it -- an even divisor is an entirely ordinary pitch to land on, since
// pitch comes straight from OperationParams::dpi. The test is now half-open
// (`edgeLo <= scan < edgeHi`), the rule every scanline rasterizer uses.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(hatch_keeps_the_widest_row_of_a_diamond)
{
    // Vertices at top (10,0), right (20,10), bottom (10,20), left (0,10) mm.
    geometry::Path diamond;
    diamond.moveTo({10000, 0});
    diamond.lineTo({20000, 10000});
    diamond.lineTo({10000, 20000});
    diamond.lineTo({0, 10000});
    diamond.close();

    // Pitch 5 mm: scanlines land on y = 0, 5, 10, 15, 20 mm -- so y=10mm,
    // the diamond's WIDEST row, sits exactly on the left/right vertices.
    const std::vector<cam::HatchLine> lines = cam::generateHatch(diamond, 5000, /*angleDeg=*/0.0);

    bool sawWidestRow = false;
    units::Micron widestSpan = 0;
    for (const cam::HatchLine& line : lines) {
        if (line.first.y == 10000) {
            sawWidestRow = true;
            widestSpan = std::llabs(line.second.x - line.first.x);
        }
    }
    BOOST_TEST(sawWidestRow);
    BOOST_TEST(widestSpan == 20000); // the full 20 mm width, vertex to vertex

    // The rows either side are still generated, so nothing was traded away
    // for the one above.
    bool sawRowAbove = false, sawRowBelow = false;
    for (const cam::HatchLine& line : lines) {
        if (line.first.y == 5000) sawRowAbove = true;
        if (line.first.y == 15000) sawRowBelow = true;
    }
    BOOST_TEST(sawRowAbove);
    BOOST_TEST(sawRowBelow);
}

// A closed square whose extent the pitch divides exactly still hatches its
// own bottom edge. This is the case the old closed-closed test existed to
// protect, and the reason the FINAL scanline (where nothing lies beyond it,
// so there is no parity left to preserve) takes the boundary crossings
// rather than the half-open ones.
BOOST_AUTO_TEST_CASE(hatch_still_covers_the_last_row_of_an_axis_aligned_shape)
{
    geometry::Path square;
    square.moveTo({0, 0});
    square.lineTo({10000, 0});
    square.lineTo({10000, 10000});
    square.lineTo({0, 10000});
    square.close();

    const std::vector<cam::HatchLine> lines = cam::generateHatch(square, 5000, /*angleDeg=*/0.0);
    BOOST_TEST(lines.size() == 3u); // y = 0, 5, 10 mm
    for (const cam::HatchLine& line : lines) {
        BOOST_TEST(std::min(line.first.x, line.second.x) == 0);
        BOOST_TEST(std::max(line.first.x, line.second.x) == 10000);
    }
}

// Shifting the pitch off the vertex recovers the row, confirming the cause
// is the alignment and not the shape.
BOOST_AUTO_TEST_CASE(hatch_keeps_the_widest_row_when_the_pitch_misses_the_vertex)
{
    geometry::Path diamond;
    diamond.moveTo({10000, 0});
    diamond.lineTo({20000, 10000});
    diamond.lineTo({10000, 20000});
    diamond.lineTo({0, 10000});
    diamond.close();

    // Pitch 3 mm: scanlines at 0, 3, 6, 9, 12, ... -- none hits y=10 mm.
    const std::vector<cam::HatchLine> lines = cam::generateHatch(diamond, 3000, 0.0);
    bool sawNearWidest = false;
    for (const cam::HatchLine& line : lines) {
        if (line.first.y == 9000) {
            sawNearWidest = true;
            // ~18 mm wide at y=9mm, i.e. a real full-width span.
            BOOST_TEST(std::llabs(line.second.x - line.first.x) > 17000);
        }
    }
    BOOST_TEST(sawNearWidest);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING 11 (M12), rec 16: BayerBlue is binary again.
//
// DitheredRaster.hpp states the buffer is "0 = off, 255 = on after
// Dither.hpp's thresholding". bayerBlueDither() thresholded first and THEN
// added `blueNoise * jitter` on top, and ditherImage()'s final pass only
// CLAMPED to 0..255 rather than re-thresholding -- so intermediate values
// survived. RasterScan::pixelChains() tests `v != 0`, so every one of those
// in-between pixels burned at the operation's full power, substantially
// over-burning the image rather than dithering it.
//
// The noise still decides which side of the threshold a pixel lands on (the
// texture is the point of the kernel); it just no longer leaks a grey value
// into a buffer every consumer reads as binary.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(every_dither_kernel_produces_a_binary_buffer)
{
    // A mid-gray field: the interesting case for any dither kernel.
    const int w = 32, h = 32;
    const std::vector<std::uint8_t> gray(static_cast<std::size_t>(w) * h, 128);
    const cam::GraySource src{gray.data(), w, w, h};

    for (DitherMethod method : {DitherMethod::FloydSteinberg, DitherMethod::Atkinson,
                                DitherMethod::JarvisJudiceNinke, DitherMethod::Stucki,
                                DitherMethod::Burkes, DitherMethod::Sierra3,
                                DitherMethod::Sierra2, DitherMethod::Sierra2_4a,
                                DitherMethod::Bayer, DitherMethod::BayerBlue}) {
        const cam::DitheredRaster r = cam::ditherImage(src, method);
        int nonBinary = 0;
        for (std::uint8_t p : r.pixels)
            if (p != 0 && p != 255) ++nonBinary;
        BOOST_TEST(nonBinary == 0);
    }

    // BayerBlue specifically must still DITHER -- a kernel that thresholds
    // everything to one value would also pass the check above.
    const cam::DitheredRaster blue = cam::ditherImage(src, DitherMethod::BayerBlue);
    int on = 0;
    for (std::uint8_t p : blue.pixels)
        if (p != 0) ++on;
    BOOST_TEST(on > 0);
    BOOST_TEST(on < static_cast<int>(blue.pixels.size()));
}
