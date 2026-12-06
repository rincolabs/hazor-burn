#define BOOST_TEST_MODULE safety_jobs
#include <boost/test/included/unit_test.hpp>

#include "cam/ToolpathBuilder.hpp"
#include "cam/raster/DitheredRaster.hpp"
#include "controller/backends/grbl/GrblCommandInterpreter.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"
#include "machine/jobs/JobPlacement.hpp"
#include "machine/jobs/JobValidator.hpp"
#include "machine/safety/CommandGuard.hpp"

#include <QByteArrayList>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// THE SAFETY LAYER AGAINST REAL JOBS (docs/SAFETY-LAYER.md §7, layer 1).
//
// The interlock's failure mode that matters is not "it missed something" --
// it is "it refused a job that was fine". A guard that stops a good run
// teaches the operator to switch it off, after which it protects nothing.
// So this file takes the G-code GrblCompiler actually emits for the job
// shapes the product supports -- a vector cut, a hatch fill, a binary
// raster, an error-diffused photo, a grayscale-modulated one, a dwell --
// and asserts the guard lets EVERY line through, with not even a warning.
//
// Each case also runs JobValidator over the same toolpath first. That is
// the load-bearing part: the two layers are written against one set of
// numbers (makeSafetyEnvelope mirrors MachineController's resolution), and
// what this file pins is that they agree -- a job the validator passes is
// not stopped on line N by the guard.
//
// The last two cases are the control group: the same guard, judging jobs
// that really are wrong, has to refuse them. Without those, a guard that
// returned Allow unconditionally would pass everything above.
//
// Pure stages only -- no session, no transport, no hardware (AGENTS.md §1).
// Session routing is test_safety_session.cpp; the rules themselves are
// test_commandguard.cpp.

using machine::safety::CommandGuard;
using machine::safety::CommandOrigin;
using machine::safety::RuleId;
using machine::safety::SafetyPolicy;
using machine::safety::Verdict;

namespace {

// TopLeft + no flips/swap + no margin => toDevice() is the identity, the
// same convention test_grblcompiler.cpp and test_audit_gcode.cpp use, so
// the device coordinates the guard judges are the work ones the fixtures
// state.
MachineProfile machineProfile(double bedMm = 100.0)
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = units::mmToUm(bedMm);
    profile.hardware.bed.heightUm = units::mmToUm(bedMm);
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    profile.hardware.maxSpeedMmPerSec = 200.0; // 12000 mm/min
    profile.controllerSettings.maxSpindleSpeed.value = 1000.0; // $30
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Manual;
    profile.controllerSettings.laserMode.value = true; // $32
    profile.controllerSettings.laserMode.provenance = SettingProvenance::Manual;
    return profile;
}

// Connected, validated, homed and with the controller's own numbers known,
// so the validator's connection/provenance checks do not mask what these
// cases are about.
ValidationContext readyContext(const MachineProfile& profile)
{
    ValidationContext ctx;
    ctx.connected = true;
    ctx.firmwareValidated = true;
    ctx.homed = true;
    ctx.detectedMaxSpindleSpeed = profile.controllerSettings.maxSpindleSpeed.value;
    ctx.laserModeEnabled = true;
    return ctx;
}

QByteArrayList compileLines(const cam::Toolpath& toolpath, const MachineProfile& profile)
{
    GrblCompiler compiler;
    const CompileResult result = compiler.compile(toolpath, profile);
    BOOST_REQUIRE_MESSAGE(result.ok(), result.errorMessage.toStdString());
    QByteArrayList lines;
    while (result.job->stream->hasNext()) lines.push_back(result.job->stream->next());
    return lines;
}

// The job has to be one the application would really submit: the guard is
// only interesting as the second opinion on a job the FIRST gate passed.
void requireValidates(const cam::Toolpath& toolpath, const MachineProfile& profile)
{
    const ValidationResult result = JobValidator::validate(
        toolpath, profile, GrblCompiler().capabilities(), readyContext(profile));
    for (const ValidationIssue& issue : result.issues) {
        if (issue.severity == ValidationSeverity::Error)
            BOOST_ERROR("the fixture does not validate: " << issue.message.toStdString());
    }
    BOOST_REQUIRE(result.isValid());
}

// A coordinate the way the compiler writes it (P1.1): millimetres with up
// to three decimals, trailing zeros and a bare point dropped.
QString compactMm(units::Micron um)
{
    QString text = QString::number(units::umToMm(um), 'f', 3);
    while (text.contains(QLatin1Char('.')) && (text.endsWith(QLatin1Char('0'))))
        text.chop(1);
    if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    return text == QStringLiteral("-0") ? QStringLiteral("0") : text;
}

// What a guard made the way GrblSession makes one says about a whole job.
struct GuardRun {
    int lines = 0;
    std::vector<std::string> blocked; // "<line>: <reason>"
    std::vector<std::string> warned;
};

// One guard, judging a sequence of jobs in order, exactly as a session's
// does across a session: the modal state the first job leaves behind is
// what the second is read against.
GuardRun judgeJobs(const std::vector<QByteArrayList>& jobs, const MachineProfile& profile,
                   const SafetyPolicy& policy = {})
{
    CommandGuard guard(std::make_unique<GrblCommandInterpreter>(grbl11Dialect()));
    guard.setEnvelope(machine::safety::makeSafetyEnvelope(profile, profile.controllerSettings));
    guard.setPolicy(policy);
    // What the session hands it before any job line: one status report from
    // an idle, homed machine sitting on its origin corner, and the work
    // offset that report carried.
    guard.noteWorkOffset(0.0, 0.0, std::nullopt);
    guard.notePosition(0.0, 0.0, std::nullopt, true);

    GuardRun run;
    for (const QByteArrayList& job : jobs) {
        for (const QByteArray& line : job) {
            ++run.lines;
            const Verdict verdict = guard.evaluate(line, CommandOrigin::Job);
            const std::string trace = QString::fromUtf8(line).trimmed().toStdString()
                + ": " + verdict.summary().toStdString();
            if (verdict.blocked()) run.blocked.push_back(trace);
            else if (verdict.decision == machine::safety::Decision::Warn) run.warned.push_back(trace);
        }
    }
    return run;
}

GuardRun judgeJob(const QByteArrayList& lines, const MachineProfile& profile,
                  const SafetyPolicy& policy = {})
{
    return judgeJobs({lines}, profile, policy);
}

// A clean job produces NO finding of any kind -- not a block, and not a
// warning either. A warning on every raster line would be noise the
// operator learns to scroll past, which is the same failure as a false
// block one step removed.
void expectSilent(const GuardRun& run)
{
    for (const std::string& finding : run.blocked)
        BOOST_ERROR("the guard refused a job line -- " << finding);
    for (const std::string& finding : run.warned)
        BOOST_ERROR("the guard warned about a job line -- " << finding);
    BOOST_TEST(run.lines > 0);
}

// ── Job fixtures ────────────────────────────────────────────────────

OperationParams cutParams()
{
    OperationParams params;
    params.speedMmPerSec = 20.0; // 1200 mm/min
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;
    return params;
}

geometry::Path squarePath(double x0Mm, double y0Mm, double sizeMm)
{
    const units::Micron x0 = units::mmToUm(x0Mm);
    const units::Micron y0 = units::mmToUm(y0Mm);
    const units::Micron s = units::mmToUm(sizeMm);
    geometry::Path path;
    path.moveTo({x0, y0});
    path.lineTo({x0 + s, y0});
    path.lineTo({x0 + s, y0 + s});
    path.lineTo({x0, y0 + s});
    path.close();
    return path;
}

cam::JobSnapshot vectorSnapshot(OperationProcess process, OperationMode mode,
                                OperationParams params, geometry::Path path)
{
    cam::JobObjectSnapshot object;
    object.sourceObject = 1;
    object.path = std::move(path);
    object.closed = true;

    cam::JobOperationSnapshot op;
    op.sourceOperation = 1;
    op.process = process;
    op.mode = mode;
    op.params = params;
    op.objects.push_back(std::move(object));

    cam::JobSnapshot snapshot;
    snapshot.operations.push_back(std::move(op));
    return snapshot;
}

// An image operation over a generated grayscale field, prepared the way the
// object's own Raster Processing says -- the whole
// resolve -> convertRaster -> scanRaster -> G-code chain the product runs.
cam::JobSnapshot imageSnapshot(OperationParams params, RasterProcessData process,
                               int width, int height,
                               const std::function<std::uint8_t(int, int)>& pixel)
{
    cam::JobObjectRaster raster;
    raster.width = width;
    raster.height = height;
    raster.gray.resize(static_cast<std::size_t>(width) * height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            raster.gray[static_cast<std::size_t>(y) * width + x] = pixel(x, y);
    // 254 dpi, the OperationParams default: a 0.1 mm step, placed clear of
    // the bed edge so this case is about the pixels, not about bounds.
    raster.stepXUm = 100;
    raster.stepYUm = 100;
    raster.originUm = {units::mmToUm(10.0), units::mmToUm(10.0)};

    cam::JobObjectSnapshot object;
    object.sourceObject = 1;
    object.raster = std::move(raster);
    object.rasterProcess = process;

    cam::JobOperationSnapshot op;
    op.sourceOperation = 1;
    op.process = OperationProcess::Engrave;
    op.mode = OperationMode::ImageRaster;
    op.params = params;
    op.objects.push_back(std::move(object));

    cam::JobSnapshot snapshot;
    snapshot.operations.push_back(std::move(op));
    return snapshot;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// A vector cut: the commonest job there is.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_vector_cut_job_is_let_through_line_for_line)
{
    const MachineProfile profile = machineProfile();
    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(20.0, 20.0, 40.0)));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    BOOST_TEST(lines.size() >= 9); // M5 G21 G90 G94 G54, a rapid, M3 S0, four cuts, M5
    expectSilent(judgeJob(lines, profile));
}

// Multiple passes and a kerf: the same geometry, through the parts of the
// compiler a one-pass square does not reach.
BOOST_AUTO_TEST_CASE(a_multi_pass_kerfed_cut_is_let_through)
{
    const MachineProfile profile = machineProfile();
    OperationParams params = cutParams();
    params.passes = 3;
    params.kerfMm = 0.2;
    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, params, squarePath(20.0, 20.0, 40.0)));
    requireValidates(toolpath, profile);

    expectSilent(judgeJob(compileLines(toolpath, profile), profile));
}

// ─────────────────────────────────────────────────────────────────────
// A hatch fill: hundreds of short G1s with a rapid between every pair,
// which is where a rule about rapids and the beam would show up.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_hatch_fill_job_is_let_through)
{
    const MachineProfile profile = machineProfile();
    OperationParams params = cutParams();
    params.dpi = 25.4; // a 1 mm pitch -- enough lines to be representative
    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Engrave, OperationMode::Fill, params, squarePath(20.0, 20.0, 40.0)));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    BOOST_TEST(lines.size() > 40);
    expectSilent(judgeJob(lines, profile));
}

// ─────────────────────────────────────────────────────────────────────
// Raster. Three preparations, because they produce three different line
// shapes: a threshold is binary (S at full or a G0 skip), error diffusion
// is binary but scattered (a skip between almost every pixel), and
// grayscale modulates S on every single move.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_thresholded_raster_job_is_let_through)
{
    const MachineProfile profile = machineProfile();
    RasterProcessData process;
    process.mode = RasterMode::Threshold;
    const cam::Toolpath toolpath = cam::buildToolpath(imageSnapshot(
        cutParams(), process, 40, 20,
        [](int x, int y) { return static_cast<std::uint8_t>((x / 4 + y / 4) % 2 ? 255 : 0); }));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    BOOST_TEST(lines.size() > 50);
    expectSilent(judgeJob(lines, profile));
}

BOOST_AUTO_TEST_CASE(an_error_diffused_image_job_is_let_through)
{
    const MachineProfile profile = machineProfile();
    RasterProcessData process;
    process.mode = RasterMode::ErrorDiffusion;
    process.algorithm = DitherMethod::FloydSteinberg;
    // A diagonal gradient: every tone, so the kernel really diffuses.
    const cam::Toolpath toolpath = cam::buildToolpath(imageSnapshot(
        cutParams(), process, 48, 32,
        [](int x, int y) { return static_cast<std::uint8_t>((x * 5 + y * 3) % 256); }));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    BOOST_TEST(lines.size() > 100);
    expectSilent(judgeJob(lines, profile));
}

// Grayscale is the one that puts a DIFFERENT S on nearly every line, so it
// is where a power rule off by a rounding step would fire -- including on
// the darkest pixel, whose S lands exactly on the controller's scale.
BOOST_AUTO_TEST_CASE(a_grayscale_modulated_image_job_is_let_through_at_full_scale)
{
    const MachineProfile profile = machineProfile();
    RasterProcessData process;
    process.mode = RasterMode::Grayscale;
    OperationParams params = cutParams();
    params.power01 = 1.0; // so the darkest pixel asks for S == $30 exactly
    const cam::Toolpath toolpath = cam::buildToolpath(imageSnapshot(
        params, process, 32, 16,
        [](int x, int) { return static_cast<std::uint8_t>(x * 8 > 255 ? 255 : x * 8); }));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    // S1000, not S1000.0000: the compact form rounds S to the integer the
    // PWM register takes (P1.1), and the guard reads the same number.
    BOOST_TEST(QString::fromUtf8(lines.join()).contains(QStringLiteral("S1000")));
    expectSilent(judgeJob(lines, profile));
}

// ─────────────────────────────────────────────────────────────────────
// The boundaries the validator allows a job to sit on. These are the
// false-positive cases: each number is legal to the millimetre, and a
// guard whose comparison is off by one rounding step refuses the run.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_job_touching_the_bed_edge_is_not_refused_for_it)
{
    const MachineProfile profile = machineProfile();
    // The whole bed, corner to corner: the emitted coordinates are "0" and
    // "100" against an envelope of exactly [0, 100].
    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(0.0, 0.0, 100.0)));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    BOOST_TEST(QString::fromUtf8(lines.join()).contains(QStringLiteral("X100")));
    expectSilent(judgeJob(lines, profile));
}

BOOST_AUTO_TEST_CASE(a_job_at_the_machines_own_top_speed_and_power_is_not_refused_for_it)
{
    const MachineProfile profile = machineProfile();
    OperationParams params = cutParams();
    params.speedMmPerSec = profile.hardware.maxSpeedMmPerSec; // F exactly at the ceiling
    params.power01 = 1.0;                                     // S exactly at $30
    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, params, squarePath(20.0, 20.0, 40.0)));
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    const QString gcode = QString::fromUtf8(lines.join());
    BOOST_TEST(gcode.contains(QStringLiteral("F12000")));
    BOOST_TEST(gcode.contains(QStringLiteral("S1000")));
    expectSilent(judgeJob(lines, profile));
}

// ─────────────────────────────────────────────────────────────────────
// A dwell is the one place a job legitimately holds the head still, and
// therefore the one place the compiler's beam bookkeeping and the guard's
// stationary-beam rule have to agree. They do when the dwell is somewhere
// else -- travelTo() asserts the beam off on its way there -- and they do
// not when it is at the point the cut just ended on. The next two cases
// pin both halves, because the second is a real (if latent) defect and
// pretending otherwise would be the easiest way to lose it.
// ─────────────────────────────────────────────────────────────────────
namespace {

// A cut, then a dwell: at the cut's own end point, or away from it.
cam::Toolpath cutThenDwell(geometry::PointUm dwellAt, double dwellMs)
{
    cam::Toolpath toolpath;
    toolpath.settings.push_back(cutParams());
    const geometry::PointUm a{units::mmToUm(20.0), units::mmToUm(20.0)};
    const geometry::PointUm b{units::mmToUm(60.0), units::mmToUm(20.0)};
    cam::SegmentRecord cut;
    cut.geom = cam::LineSeg{a, b};
    cut.settings = cam::SettingsIndex{0};
    toolpath.segments.push_back(cut);
    cam::SegmentRecord dwell;
    dwell.geom = cam::DwellSeg{dwellAt, dwellMs};
    dwell.settings = cam::SettingsIndex{0};
    toolpath.segments.push_back(dwell);
    toolpath.bounds = geometry::RectUm::fromPoints(a, b).united(
        geometry::RectUm::fromPoints(dwellAt, dwellAt));
    return toolpath;
}

} // namespace

BOOST_AUTO_TEST_CASE(a_dwell_the_compiler_travels_to_first_is_let_through)
{
    const MachineProfile profile = machineProfile();
    // 30 s, far longer than the policy's stationary-beam ceiling: it passes
    // only because travelTo() emitted M5 on the way, which is the claim.
    const cam::Toolpath toolpath =
        cutThenDwell({units::mmToUm(80.0), units::mmToUm(20.0)}, 30000.0);
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    const QString gcode = QString::fromUtf8(lines.join());
    BOOST_TEST(gcode.contains(QStringLiteral("G4P30")));
    // Beam out, then move, then wait. Only X changes on the way to the
    // dwell, so the compact form says only X -- Y is modal.
    BOOST_TEST(gcode.indexOf(QStringLiteral("M5\nG0X80\n")) > 0);
    expectSilent(judgeJob(lines, profile));
}

// FIXED: GrblCompiler now calls ensureLaserOff() unconditionally in the
// DwellSeg branch rather than relying on travelTo()'s side effect (which
// returned early when the head was already at seg.at -- every endPauseMs and
// every pass 2+ startPauseMs on a closed contour). M5 now precedes G4 P...
// and CommandGuard lets the job through silently.
BOOST_AUTO_TEST_CASE(a_dwell_at_the_cuts_own_end_point_turns_beam_off_first)
{
    const MachineProfile profile = machineProfile();
    const cam::Toolpath toolpath =
        cutThenDwell({units::mmToUm(60.0), units::mmToUm(20.0)}, 30000.0);
    requireValidates(toolpath, profile);

    const QByteArrayList lines = compileLines(toolpath, profile);
    const QString gcode = QString::fromUtf8(lines.join());
    BOOST_TEST(gcode.contains(QStringLiteral("M5\nG4P30")));
    expectSilent(judgeJob(lines, profile));
}

// ─────────────────────────────────────────────────────────────────────
// Two runs through ONE guard. The modal state the first job left behind
// (its last S, its M5) is what the second job is read against, and the
// guard never saw a line in between -- so this is the case that pins
// GrblCompiler's "M3 S0" rather than a bare "M3": the bare form would arm
// the beam at the previous job's power with the head still, and the guard
// would refuse the second run of a job that had just worked.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_same_job_run_twice_in_a_session_is_let_through_both_times)
{
    const MachineProfile profile = machineProfile();
    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(20.0, 20.0, 40.0)));
    const QByteArrayList lines = compileLines(toolpath, profile);

    expectSilent(judgeJobs({lines, lines}, profile));
}

// A raster job after a vector one, through one guard: the two use
// different spindle idioms (M3 then S per segment vs M3 S0 then S alone),
// so this is where one leaving state the other does not expect would show.
BOOST_AUTO_TEST_CASE(a_raster_job_after_a_vector_one_is_let_through)
{
    const MachineProfile profile = machineProfile();
    const cam::Toolpath vector =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(20.0, 20.0, 40.0)));
    RasterProcessData process;
    process.mode = RasterMode::ErrorDiffusion;
    const cam::Toolpath raster = cam::buildToolpath(imageSnapshot(
        cutParams(), process, 24, 12,
        [](int x, int y) { return static_cast<std::uint8_t>((x * 7 + y * 11) % 256); }));

    expectSilent(judgeJobs({compileLines(vector, profile), compileLines(raster, profile)}, profile));
}

// ─────────────────────────────────────────────────────────────────────
// The control group. Everything above says the guard does not cry wolf;
// these two say it is still a guard -- judged by the same code, over
// G-code the same compiler produced, with only the machine's numbers
// changed underneath it. That is exactly the drift the layer exists for:
// a job compiled against one set of facts, streamed at a controller whose
// own settings say something smaller.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_job_compiled_for_a_bigger_bed_is_refused_line_by_line)
{
    const MachineProfile big = machineProfile(300.0);
    const cam::Toolpath toolpath = cam::buildToolpath(
        vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(20.0, 20.0, 200.0)));
    requireValidates(toolpath, big); // fine for the machine it was compiled for

    const GuardRun run = judgeJob(compileLines(toolpath, big), machineProfile(100.0));
    BOOST_TEST(!run.blocked.empty());
    // And the first refusal names the bed, not something incidental.
    BOOST_TEST(run.blocked.front().find("outside the machine's") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_job_whose_power_exceeds_the_controllers_scale_is_refused)
{
    // Compiled against $30 = 1000, streamed at a board that reports 255 --
    // the real shape of this is a profile remembering a figure the board
    // no longer has, after which every S is four times what the operator
    // asked for and the controller clamps it to full power in silence.
    const MachineProfile compiled = machineProfile();
    MachineProfile connected = machineProfile();
    connected.controllerSettings.maxSpindleSpeed.value = 255.0;
    connected.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Detected;

    const cam::Toolpath toolpath =
        cam::buildToolpath(vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(20.0, 20.0, 40.0)));
    const GuardRun run = judgeJob(compileLines(toolpath, compiled), connected);

    BOOST_TEST(!run.blocked.empty());
    BOOST_TEST(run.blocked.front().find("above the controller's maximum") != std::string::npos);
}

// WarnOnly is the commissioning mode: the same wrong job reports every
// finding and still goes out. Worth pinning here rather than only in the
// unit test, because this is the mode an operator would actually reach for
// after a false positive -- it has to be the thing that keeps the job
// running, not a second way to stop it.
BOOST_AUTO_TEST_CASE(warn_only_reports_the_same_findings_without_refusing_the_job)
{
    const MachineProfile big = machineProfile(300.0);
    const cam::Toolpath toolpath = cam::buildToolpath(
        vectorSnapshot(OperationProcess::Cut, OperationMode::Line, cutParams(), squarePath(20.0, 20.0, 200.0)));

    SafetyPolicy policy;
    policy.mode = SafetyPolicy::Mode::WarnOnly;
    const GuardRun run = judgeJob(compileLines(toolpath, big), machineProfile(100.0), policy);

    BOOST_TEST(run.blocked.empty());
    BOOST_TEST(!run.warned.empty());
}

// Raster overscan near the bed edge must be caught by JobValidator BEFORE
// compilation, while a raster placed with room for its overscan must pass both
// JobValidator and CommandGuard silently line-for-line.
BOOST_AUTO_TEST_CASE(a_raster_with_overscan_agrees_between_validator_and_guard)
{
    const MachineProfile profile = machineProfile(100.0);
    RasterProcessData process;
    process.mode = RasterMode::Threshold;
    OperationParams params = cutParams();
    params.overscanMm = 3.0;

    // At X = 1 mm, 3 mm overscan goes to X = -2 mm -> validator MUST block.
    cam::JobSnapshot nearEdge = imageSnapshot(
        params, process, 30, 10,
        [](int x, int y) { return static_cast<std::uint8_t>((x + y) % 2 ? 255 : 0); });
    nearEdge.operations[0].objects[0].raster->originUm = {units::mmToUm(1.0), units::mmToUm(10.0)};
    const cam::Toolpath badTp = cam::buildToolpath(nearEdge);
    const ValidationResult badRes = JobValidator::validate(
        badTp, profile, GrblCompiler().capabilities(), readyContext(profile));
    BOOST_TEST(!badRes.isValid());

    // At X = 10 mm, 3 mm overscan fits comfortably -> both gates pass silently.
    cam::JobSnapshot clear = imageSnapshot(
        params, process, 30, 10,
        [](int x, int y) { return static_cast<std::uint8_t>((x + y) % 2 ? 255 : 0); });
    const cam::Toolpath okTp = cam::buildToolpath(clear);
    requireValidates(okTp, profile);
    expectSilent(judgeJob(compileLines(okTp, profile), profile));
}

// End-to-end check across all 4 OriginCorners and swapXY: Current Position +
// Center anchor plans, validates, compiles (including return-to-start Goto)
// and passes CommandGuard silently, landing the final rapid on the exact
// device coordinate of the start reference.
BOOST_AUTO_TEST_CASE(current_position_with_return_to_start_passes_across_all_orientations)
{
    const std::array<machine::OriginCorner, 4> corners = {
        machine::OriginCorner::TopLeft,
        machine::OriginCorner::TopRight,
        machine::OriginCorner::BottomLeft,
        machine::OriginCorner::BottomRight,
    };
    for (machine::OriginCorner corner : corners) {
        for (bool swap : {false, true}) {
            MachineProfile profile = machineProfile(100.0);
            profile.hardware.bed.widthUm = units::mmToUm(120.0);
            profile.hardware.bed.heightUm = units::mmToUm(80.0);
            profile.hardware.origin = corner;
            profile.hardware.swapXY = swap;
            profile.user.startFrom = StartFrom::CurrentPosition;
            profile.user.jobOrigin = cam::JobOrigin::Center;

            machine::JobPlacement placement;
            placement.startFrom = StartFrom::CurrentPosition;
            placement.jobOrigin = cam::JobOrigin::Center;
            placement.reference = {units::mmToUm(60.0), units::mmToUm(40.0)};
            placement.headStart = placement.reference;
            placement.headPositionKnown = true;

            const cam::Toolpath tp = machine::planJob(
                vectorSnapshot(OperationProcess::Cut, OperationMode::Line,
                               cutParams(), squarePath(0.0, 0.0, 20.0)),
                profile, placement);

            ValidationContext ctx = readyContext(profile);
            ctx.headPositionKnown = true;
            const ValidationResult res = JobValidator::validate(
                tp, profile, GrblCompiler().capabilities(), ctx);
            BOOST_REQUIRE(res.isValid());

            const QByteArrayList lines = compileLines(tp, profile);
            expectSilent(judgeJob(lines, profile));

            // The final motion line returns to device(placement.reference).
            const geometry::PointUm devRef =
                makeMachineView(profile.hardware, profile.user).toDevice(placement.reference);
            const QString expectedReturn =
                QStringLiteral("G0X%1Y%2").arg(compactMm(devRef.x), compactMm(devRef.y));
            const QString gcode = QString::fromUtf8(lines.join());
            BOOST_TEST(gcode.contains(expectedReturn));
        }
    }
}
