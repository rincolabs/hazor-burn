#define BOOST_TEST_MODULE offline_simulation
#include <boost/test/included/unit_test.hpp>

#include "cam/raster/DitheredRaster.hpp"
#include "cam/raster/RasterScan.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "machine/simulation/SimulationTimeline.hpp"
#include "machine/simulator/OfflineSimulator.hpp"
#include "machine/simulator/SimDiagnostics.hpp"
#include "machine/simulator/SimProvisioning.hpp"
#include "machine/simulator/SimulatorEngine.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>

// Runs the REAL embedded grblHAL, headless, the way the Preview does: this is
// what pins the two claims the Preview rests on -- that the timing comes from
// the firmware's own planner (so acceleration is in it), and that only
// simulated time has to pass (so a long job is calculated quickly).
//
// Not a fast test: each case boots and shuts down the firmware.

namespace {

struct QtFixture {
    QtFixture()
    {
        static int argc = boost::unit_test::framework::master_test_suite().argc;
        app = new QCoreApplication(argc, boost::unit_test::framework::master_test_suite().argv);
        // The firmware persists its settings under the app data location.
        QCoreApplication::setApplicationName(QStringLiteral("HazorBurnOfflineSimTest"));

        // Every run starts from a controller that has stored nothing, which is
        // what a fresh install gives the Preview. Keeping the file would make
        // the suite's first run and its hundredth test different firmware, and
        // the difference is not academic: the laser-mode defect the first case
        // below pins was invisible as soon as a previous run had left $32=1
        // behind.
        QFile::remove(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                      + QStringLiteral("/preview-sim/EEPROM.DAT"));
    }
    ~QtFixture() { delete app; }

    QCoreApplication* app = nullptr;
};

class LineSource : public IChunkSource {
public:
    explicit LineSource(QList<QByteArray> lines) : m_lines(std::move(lines)) {}

    bool hasNext() const override { return m_index < m_lines.size(); }
    QByteArray next() override { return m_lines[m_index++] + "\r\n"; }
    int totalHint() const override { return static_cast<int>(m_lines.size()); }

private:
    QList<QByteArray> m_lines;
    qsizetype m_index = 0;
};

OfflineSimulator::Request requestFor(IChunkSource& source)
{
    OfflineSimulator::Request request;
    request.profile = machine::virtualMachineProfile();
    request.gcode = &source;

    return request;
}

OfflineSimulator::Result run(const QList<QByteArray>& lines)
{
    LineSource source(lines);
    std::atomic<bool> cancel{false};

    OfflineSimulator::Result result = OfflineSimulator::run(requestFor(source), cancel);
    // A failure that does not say what went wrong costs an hour to chase.
    if (!result.diagnostic.isEmpty())
        BOOST_TEST_MESSAGE("offline run failed: " << result.diagnostic.title.toStdString());

    return result;
}

} // namespace

BOOST_TEST_GLOBAL_FIXTURE(QtFixture);

// A RASTER KEEPS ITS FEED RATE, AND DOES SO ON A CONTROLLER THAT STORED
// NOTHING YET.
//
// The shape GrblCompiler emits for an image is a run of short collinear G1s
// each carrying its own S word. In laser mode those are planned back to back;
// out of laser mode an S change is a spindle speed change and the core
// synchronises the planner for it, so every pixel becomes a rest-to-rest move.
// The two are not subtly different: 200 half-millimetre moves cruise in about
// a second and take nearly nine when each one has to stop.
//
// What made this worth a test of its own is WHERE the mode came from. The
// spindle's laser capability is derived from $32, and the simulator's driver
// only ever derived it when the spindle was configured -- so it was fixed at
// whatever the controller had BOOTED with. Provisioning writes $32=1 after the
// boot, which left a blank controller (a fresh install: no EEPROM.DAT yet)
// believing it was in laser mode while its spindle was not, and the Preview
// reported several times the job's real duration. The file is therefore
// deleted here on purpose: this case has to run from a controller with no
// stored settings -- which is the state the bug needed, and why this case is
// FIRST in the file. The spindle's capability lives in the grblHAL core's
// statics, which outlive hazor_sim_stop(), so any earlier case in the same
// process leaves it already correct and hides the defect completely.
BOOST_AUTO_TEST_CASE(a_raster_holds_its_feed_rate_on_a_blank_controller)
{
    QList<QByteArray> lines{"G90", "G21", "G0 X20 Y20", "M4"};
    for (int i = 1; i <= 200; ++i) {
        lines << QByteArray("G1 X") + QByteArray::number(20.0 + i * 0.5, 'f', 3)
                     + " Y20 F6000 S" + QByteArray::number((i * 37) % 1000);
    }
    lines << "M5";

    const OfflineSimulator::Result result = run(lines);
    BOOST_TEST(result.ok());

    // 100 mm at F6000 (100 mm/s) is 1 s of cruise plus the two end ramps.
    // Planner-synced, the same 200 moves cost 200 * 2*sqrt(0.5/1000) = 8.9 s,
    // so the window below separates the two by a wide margin rather than
    // pinning the planner's exact arithmetic.
    BOOST_TEST(result.simulatedSeconds > 0.9);
    BOOST_TEST(result.simulatedSeconds < 3.0);
}

BOOST_AUTO_TEST_CASE(a_run_reports_the_motion_the_firmware_produced)
{
    const OfflineSimulator::Result result = run({"G90", "G21", "G0 X10 Y10",
                                                 "M3 S500", "G1 X40 Y10 F3000", "M5"});

    BOOST_TEST(result.diagnostic.title.toStdString() == std::string());
    BOOST_TEST(result.ok());
    BOOST_TEST(result.samples.size() > 10u);
    BOOST_TEST(result.simulatedSeconds > 0.0);

    // The head ended where the G-code sent it, within a step or two. The
    // G-code is DEVICE space and a sample is WORK space (MotionTrace.hpp), so
    // the target goes through the same view the trace came back through --
    // asserting the two coordinates are equal only held while the trace was
    // raw device steps, which on this bottom-left machine they are not.
    const MachineProfile profile = machine::virtualMachineProfile();
    const geometry::PointUm expected = makeMachineView(profile.hardware, profile.user)
                                           .toWork({units::mmToUm(40.0), units::mmToUm(10.0)});
    const MotionSample& last = result.samples.back();
    BOOST_TEST(std::abs(units::umToMm(last.pos.x - expected.x)) < 0.1);
    BOOST_TEST(std::abs(units::umToMm(last.pos.y - expected.y)) < 0.1);
}

BOOST_AUTO_TEST_CASE(a_short_move_never_reaches_its_feed_rate)
{
    // 5 mm at F6000 (100 mm/s) on a machine that accelerates at 1000 mm/s^2.
    // Dividing distance by feed rate says 0.05 s. It cannot be: from rest to
    // rest over 5 mm the move peaks at sqrt(a*d) = 70.7 mm/s and takes
    // 2*sqrt(d/a) = 0.141 s. That gap IS the thing the old estimate missed.
    const OfflineSimulator::Result result =
        run({"G90", "G21", "G0 X10 Y10", "M3 S500", "G1 X15 Y10 F6000", "M5"});

    BOOST_TEST(result.ok());

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(result.samples);
    double cutting = 0.0;
    for (const sim::TimelineSegment& segment : timeline.segments()) {
        if (segment.laserOn)
            cutting += segment.duration();
    }

    BOOST_TEST(cutting > 0.10);
    BOOST_TEST(cutting < 0.25);
}

BOOST_AUTO_TEST_CASE(a_long_move_does_reach_it)
{
    // The same feed over 200 mm: long enough that the cruise dominates, so the
    // result lands near distance/feed plus the ramps. The planner is being
    // trusted here, not re-derived -- what is asserted is only that the two
    // cases differ in the direction physics requires.
    const OfflineSimulator::Result result =
        run({"G90", "G21", "G0 X50 Y150", "M3 S500", "G1 X250 Y150 F6000", "M5"});

    BOOST_TEST(result.ok());

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(result.samples);
    double cutting = 0.0;
    for (const sim::TimelineSegment& segment : timeline.segments()) {
        if (segment.laserOn)
            cutting += segment.duration();
    }

    // 200 mm / 100 mm/s = 2 s, plus the two ramps.
    BOOST_TEST(cutting > 1.9);
    BOOST_TEST(cutting < 2.5);
}

BOOST_AUTO_TEST_CASE(the_calculation_outruns_the_job)
{
    // THE PREVIEW'S WHOLE POINT. A job whose simulated duration is seconds
    // must not cost seconds of the user's time -- only simulated time has to
    // pass. Measured as a ratio so the assertion means the same thing on a
    // slow machine as on a fast one.
    QElapsedTimer wall;
    wall.start();
    const OfflineSimulator::Result result = run({"G90", "G21", "G0 X10 Y10", "M3 S400",
                                                 "G1 X290 Y10 F1200", "G1 X290 Y290 F1200",
                                                 "G1 X10 Y290 F1200", "G1 X10 Y10 F1200", "M5"});
    const double wallSeconds = wall.elapsed() / 1000.0;

    BOOST_TEST(result.ok());
    // Four 280 mm sides at 20 mm/s is about 56 s of machine time.
    BOOST_TEST(result.simulatedSeconds > 50.0);
    BOOST_TEST(wallSeconds < result.simulatedSeconds);
}

BOOST_AUTO_TEST_CASE(the_beam_state_follows_m3_and_m5)
{
    const OfflineSimulator::Result result =
        run({"G90", "G21", "G0 X10 Y10", "M3 S500", "G1 X60 Y10 F3000", "M5",
             "G0 X10 Y60", "M3 S500", "G1 X60 Y60 F3000", "M5"});

    BOOST_TEST(result.ok());

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(result.samples);

    int burnRuns = 0;
    bool previousOn = false;
    for (const sim::TimelineSegment& segment : timeline.segments()) {
        if (segment.laserOn && !previousOn)
            ++burnRuns;
        previousOn = segment.laserOn;
    }

    // Two cuts with a rapid between them: a rapid that was drawn as a burn
    // would show up here as one run instead of two.
    BOOST_TEST(burnRuns == 2);
    BOOST_TEST(timeline.burnedDistanceUm() > 0.0);
    BOOST_TEST(timeline.travelledDistanceUm() > timeline.burnedDistanceUm());
}

// THE SHAPE GrblCompiler ACTUALLY EMITS for a cut: `M3` on its own, with the
// power on the G1 words that follow (its laser-mode idiom -- an M3 per power
// change would sync the planner at every segment). The beam state must follow
// it: reading the power at the moment M3 arrives says zero, and a beam state
// derived from that reported a whole cutting job as rapids -- the head moved
// and nothing was drawn as burned.
BOOST_AUTO_TEST_CASE(a_cut_with_its_power_on_the_move_still_burns)
{
    const OfflineSimulator::Result result =
        run({"G90", "G21", "G0 X10 Y10", "M3", "G1 X60 Y10 F3000 S500", "M5"});

    BOOST_TEST(result.ok());

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(result.samples);
    BOOST_TEST(timeline.burnedDistanceUm() > 0.0);

    int burnRuns = 0;
    bool previousOn = false;
    for (const sim::TimelineSegment& segment : timeline.segments()) {
        if (segment.laserOn && !previousOn)
            ++burnRuns;
        previousOn = segment.laserOn;
    }
    BOOST_TEST(burnRuns == 1);
}

BOOST_AUTO_TEST_CASE(a_cancelled_run_reports_itself_cancelled)
{
    LineSource source({"G90", "G21", "G0 X10 Y10", "M3 S500", "G1 X290 Y290 F600", "M5"});
    std::atomic<bool> cancel{true};

    const OfflineSimulator::Result result = OfflineSimulator::run(requestFor(source), cancel);

    // Cancelled is not failed: there is nothing to report to the user, and
    // the firmware has to be given back either way.
    BOOST_TEST(result.cancelled);
    BOOST_TEST(!result.ok());
}

// CANCELLING A PREVIEW MUST NOT COST THE NEXT ONE.
//
// Every run boots the one firmware and has to hand it back fit for another
// instance, and a cancel hands it back from the middle of a job: motion in
// flight, lines queued, acknowledgements outstanding. That is the shutdown
// most likely to go wrong, and when it does the symptom is not a message --
// it is the NEXT preview, which boots a second firmware over globals the
// first one is still using and then behaves in whatever way the two of them
// happen to interleave. "Try again" is the first thing anyone does with a
// preview that failed, so the path has to survive being taken repeatedly.
BOOST_AUTO_TEST_CASE(cancelling_mid_job_leaves_the_firmware_fit_for_the_next_run)
{
    for (int attempt = 0; attempt < 4; ++attempt) {
        // Cancelled part way in rather than before it starts, so the stop
        // happens with the controller busy: the flag goes up once the run has
        // been fed enough lines to be moving.
        QList<QByteArray> lines{"G90", "G21", "G0 X20 Y20", "M4"};
        for (int i = 1; i <= 400; ++i)
            lines << QByteArray("G1 X") + QByteArray::number(20 + i * 0.5, 'f', 3)
                         + " Y20 F600 S600";

        LineSource source(lines);
        std::atomic<bool> cancel{false};

        OfflineSimulator::Request request = requestFor(source);
        int seen = 0;
        const OfflineSimulator::Result cancelled =
            OfflineSimulator::run(request, cancel, [&](int done, int) {
                if (++seen > 2)
                    cancel.store(true, std::memory_order_relaxed);
            });
        BOOST_TEST(cancelled.cancelled);

        // The real assertion: a full run straight afterwards, which can only
        // work if the cancelled one gave the firmware back intact.
        const OfflineSimulator::Result after =
            run({"G90", "G21", "G0 X10 Y10", "M3 S500", "G1 X60 Y10 F3000", "M5"});
        BOOST_TEST(after.diagnostic.title.toStdString() == std::string());
        BOOST_TEST(after.ok());
        BOOST_TEST(after.simulatedSeconds > 0.0);
    }
}

// Every firmware code a preview can hit has to come back as something the user
// can act on: a cause that says WHOSE problem it is, a sentence in their terms,
// and -- when the job is at fault -- what to change. "error:22" is none of
// those. Pure mapping, so it is checked without a firmware to provoke.
BOOST_AUTO_TEST_CASE(firmware_codes_are_translated_into_something_actionable)
{
    using Cause = machine::SimDiagnostic::Cause;

    // An operation left at speed zero: the commonest way a preview fails, and
    // entirely the job's own doing.
    const machine::SimDiagnostic noFeed = machine::diagnoseGrblError(22, "error:22");
    BOOST_TEST((noFeed.cause == Cause::JobParameters));
    BOOST_TEST(!noFeed.title.isEmpty());
    BOOST_TEST(!noFeed.explanation.isEmpty());
    BOOST_TEST(!noFeed.remedy.isEmpty());
    // The firmware's own words survive, but only as detail.
    BOOST_TEST(noFeed.raw.toStdString() == std::string("error:22"));

    // A soft limit is the job not fitting the machine -- not a machine fault,
    // because in a simulated run nothing moved and nothing is at risk.
    const machine::SimDiagnostic offBed = machine::diagnoseGrblAlarm(2, "ALARM:2");
    BOOST_TEST((offBed.cause == Cause::JobParameters));
    BOOST_TEST(!offBed.remedy.isEmpty());

    // A latched alarm is the controller's state, and the app clears it itself.
    BOOST_TEST((machine::diagnoseGrblError(9, "error:9").cause == Cause::MachineState));
    BOOST_TEST(machine::isAlarmLockError(9));
    BOOST_TEST(!machine::isAlarmLockError(22));

    // An unknown code still produces a usable diagnostic rather than nothing.
    const machine::SimDiagnostic unknown = machine::diagnoseGrblError(99, "error:99");
    BOOST_TEST(!unknown.isEmpty());
    BOOST_TEST(!unknown.title.isEmpty());
    BOOST_TEST(!unknown.explanation.isEmpty());
}

// A physical (non-virtual) machine's own firmware/controller parameters
// ($110/$111 max rate, $120/$121 acceleration, $130/$131 travel with swapXY,
// $30 power scale, $11 junction deviation) drive the embedded simulator so the
// Preview timing and power reflect THAT machine rather than the virtual
// machine's hardcoded defaults. The virtual machine itself stays on its
// built-in defaults.
BOOST_AUTO_TEST_CASE(selected_physical_machine_parameters_drive_sim_provisioning_and_timing)
{
    const machine::SimParameters vmParams =
        machine::resolveSimParameters(machine::virtualMachineProfile());
    BOOST_TEST(vmParams.maxRateXMmPerMin == 30000.0);
    BOOST_TEST(vmParams.accelXMmPerSec2 == 1000.0);
    BOOST_TEST(vmParams.maxSpindleSpeed == 1000.0);
    BOOST_TEST(vmParams.travelXMm == 300.0);
    BOOST_TEST(vmParams.travelYMm == 300.0);

    MachineProfile fastMachine;
    fastMachine.id = 42;
    fastMachine.name = QStringLiteral("Fast Diode");
    fastMachine.hardware.bed.widthUm = units::mmToUm(400.0);
    fastMachine.hardware.bed.heightUm = units::mmToUm(300.0);
    fastMachine.hardware.swapXY = true;
    fastMachine.controllerSettings.maxFeedXMmPerMin = {12000.0, SettingProvenance::Detected};
    fastMachine.controllerSettings.maxFeedYMmPerMin = {9000.0, SettingProvenance::Detected};
    fastMachine.controllerSettings.maxSpindleSpeed = {255.0, SettingProvenance::Detected};
    fastMachine.firmwareValues.insert(120, 2000.0);
    fastMachine.firmwareValues.insert(121, 1500.0);
    fastMachine.firmwareValues.insert(11, 0.025);

    const machine::SimParameters fastParams = machine::resolveSimParameters(fastMachine);
    BOOST_TEST(fastParams.usesMachineMotionParams);
    BOOST_TEST(fastParams.maxRateXMmPerMin == 12000.0);
    BOOST_TEST(fastParams.maxRateYMmPerMin == 9000.0);
    BOOST_TEST(fastParams.accelXMmPerSec2 == 2000.0);
    BOOST_TEST(fastParams.accelYMmPerSec2 == 1500.0);
    // swapXY puts bed height on device X and bed width on device Y.
    BOOST_TEST(fastParams.travelXMm == 300.0);
    BOOST_TEST(fastParams.travelYMm == 400.0);
    BOOST_TEST(fastParams.maxSpindleSpeed == 255.0);
    BOOST_TEST(std::abs(fastParams.junctionDeviationMm - 0.025) < 1e-6);

    // Same 100 mm cut commanded at F6000 with S255: fastMachine executes it at
    // F6000 (100 mm/s), while slowMachine ($110=1200 mm/min = 20 mm/s,
    // $120=100 mm/s^2) clamps to its own machine envelope and takes > 4x longer.
    fastMachine.hardware.swapXY = false;
    MachineProfile slowMachine = fastMachine;
    slowMachine.id = 43;
    slowMachine.name = QStringLiteral("Slow Diode");
    slowMachine.controllerSettings.maxFeedXMmPerMin = {1200.0, SettingProvenance::Detected};
    slowMachine.controllerSettings.maxFeedYMmPerMin = {1200.0, SettingProvenance::Detected};
    slowMachine.firmwareValues.insert(120, 100.0);
    slowMachine.firmwareValues.insert(121, 100.0);

    const QList<QByteArray> gcode{"G90", "G21", "G0 X10 Y10", "M3 S255", "G1 X110 Y10 F6000", "M5"};

    LineSource fastSrc(gcode);
    OfflineSimulator::Request fastReq;
    fastReq.profile = fastMachine;
    fastReq.gcode = &fastSrc;
    std::atomic<bool> cancel{false};
    const OfflineSimulator::Result fastRes = OfflineSimulator::run(fastReq, cancel);
    BOOST_REQUIRE(fastRes.ok());

    LineSource slowSrc(gcode);
    OfflineSimulator::Request slowReq;
    slowReq.profile = slowMachine;
    slowReq.gcode = &slowSrc;
    const OfflineSimulator::Result slowRes = OfflineSimulator::run(slowReq, cancel);
    BOOST_REQUIRE(slowRes.ok());

    // Fast machine: ~1.1 s; slow machine: 100 mm at 20 mm/s + ramps >= 5 s.
    BOOST_TEST(slowRes.simulatedSeconds > fastRes.simulatedSeconds * 3.0);

    // $30=255 matches S255, so the traced burn reaches full power (~1.0),
    // not 255/1000 (~0.255).
    double peakPower = 0.0;
    for (const MotionSample& s : fastRes.samples) {
        if (s.laserOn)
            peakPower = std::max(peakPower, s.power);
    }
    BOOST_TEST(peakPower > 0.9);
}

// A physical controller with a different steps/mm can report a head position
// that does not land on an 80 steps/mm step grid (e.g. 100.020, 50.030 mm).
// OfflineSimulator must settle within step tolerance (never hanging for 30 s)
// and begin tracing from that exact carriage position.
BOOST_AUTO_TEST_CASE(offline_simulation_starts_from_non_step_aligned_head_position)
{
    MachineProfile profile = machine::virtualMachineProfile();
    profile.id = 44;
    profile.name = QStringLiteral("Physical Bench");
    profile.hardware.origin = machine::OriginCorner::BottomLeft;

    const geometry::PointUm headStart{units::mmToUm(100.020), units::mmToUm(50.030)};

    LineSource src({"G90", "G21", "G0 X20 Y20", "M3 S500", "G1 X40 Y20 F3000", "M5"});
    OfflineSimulator::Request req;
    req.profile = profile;
    req.gcode = &src;
    req.headStartUm = headStart;

    std::atomic<bool> cancel{false};
    const OfflineSimulator::Result result = OfflineSimulator::run(req, cancel);
    BOOST_REQUIRE_MESSAGE(result.ok(), result.diagnostic.title.toStdString());
    BOOST_REQUIRE(!result.samples.empty());

    const MotionSample& first = result.samples.front();
    BOOST_TEST(std::abs(units::umToMm(first.pos.x - headStart.x)) < 0.1);
    BOOST_TEST(std::abs(units::umToMm(first.pos.y - headStart.y)) < 0.1);
}

// Multiple contours separated by M5 (each of which enters
// protocol_buffer_synchronize()) must never deadlock in STATE_IDLE with blocks
// still queued in the planner. At speedup = 0, an unpaced simulator thread can
// drain grblHAL's 9-slot segment_buffer faster than the grbl thread calls
// st_prep_buffer(), raising EXEC_CYCLE_COMPLETE mid-move and trapping
// protocol_buffer_synchronize() in Idle forever.
BOOST_AUTO_TEST_CASE(repeated_m5_synchronized_contours_never_stall_in_idle)
{
    QList<QByteArray> lines{"M5", "M9", "G21", "G90", "G94", "G54"};
    for (int i = 0; i < 6; ++i) {
        const double y0 = 20.0 + i * 35.0;
        const double y1 = y0 + 25.0;
        lines << QByteArray("G0 X30.1110 Y") + QByteArray::number(y0, 'f', 4)
              << "M4 S0"
              << QByteArray("G1 X74.4740 Y") + QByteArray::number(y0, 'f', 4) + " F1710.0000 S159.0000"
              << QByteArray("G1 X74.4740 Y") + QByteArray::number(y1, 'f', 4)
              << QByteArray("G1 X30.1110 Y") + QByteArray::number(y1, 'f', 4)
              << QByteArray("G1 X30.1110 Y") + QByteArray::number(y0, 'f', 4)
              << "M5";
    }

    for (int attempt = 0; attempt < 5; ++attempt) {
        const OfflineSimulator::Result result = run(lines);
        BOOST_REQUIRE_MESSAGE(result.ok(), result.diagnostic.title.toStdString());
        // Six 138.7 mm perimeters at 28.5 mm/s plus rapids is ~30 s of machine time.
        BOOST_TEST(result.simulatedSeconds > 25.0);
        BOOST_TEST(result.simulatedSeconds < 45.0);
    }
}



// ──────────────────────── P1.1: the compact, lazily compiled raster, for real

// THE COMPACT RASTER STREAM, EXECUTED BY THE FIRMWARE.
//
// Every other case in this file feeds the firmware hand-written G-code. This
// one feeds it what GrblCompiler really produces for an image since P1.1:
// G91 scanlines of micrometre deltas, modal motion words, omitted axis
// words, integer S. Nothing in the app resolves those -- the controller
// does -- so this is the only place the claim "the machine ends up where
// the toolpath said" can be checked against something that is not the code
// that wrote the G-code.
//
// It also pins the progress path a lazy stream uses: the compiled job
// cannot say how many lines it will produce, so the run reports a FRACTION
// (IChunkSource::progressFraction) and the Preview's bar stays a bar.
BOOST_AUTO_TEST_CASE(a_compiled_raster_runs_on_the_firmware_and_lands_where_the_scan_says)
{
    const MachineProfile profile = machine::virtualMachineProfile();

    // 24 x 4 pixels at 0.5 mm, placed 20 mm into the bed: four scanlines,
    // each with two lit chains separated by a gap, and a gradient so the S
    // word changes inside a chain the way a grayscale engrave does.
    constexpr int kWidth = 24;
    constexpr int kHeight = 4;
    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->width = kWidth;
    raster->height = kHeight;
    raster->pixels.assign(static_cast<std::size_t>(kWidth) * kHeight, 0);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            if (x >= 10 && x <= 13) continue; // the gap down the middle
            raster->pixels[static_cast<std::size_t>(y) * kWidth + x] =
                static_cast<std::uint8_t>(40 + (x * 8) % 200);
        }
    }

    OperationParams params;
    params.speedMmPerSec = 50.0;
    params.power01 = 0.8;
    params.minPower01 = 0.1;
    params.powerMode = PowerMode::Dynamic;

    cam::RasterScanParams scan;
    scan.origin = {units::mmToUm(20.0), units::mmToUm(20.0)};
    scan.stepX = 500;
    scan.stepY = 500;
    scan.method = ScanMethod::HorizontalBidirectional;

    cam::Toolpath tp;
    tp.settings.push_back(params);
    cam::RasterSeg seg;
    seg.source = raster;
    seg.origin = scan.origin;
    seg.stepX = scan.stepX;
    seg.stepY = scan.stepY;
    seg.method = scan.method;
    seg.modulated = true;
    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult compiled = compiler.compile(tp, profile);
    BOOST_REQUIRE_MESSAGE(compiled.ok(), compiled.errorMessage.toStdString());
    BOOST_REQUIRE(compiled.job && compiled.job->stream);
    // The lazy stream's two progress answers: no line count, but a fraction.
    BOOST_TEST(compiled.job->stream->totalHint() == -1);
    BOOST_TEST(compiled.job->stream->progressFraction() >= 0.0);

    OfflineSimulator::Request request;
    request.profile = profile;
    request.gcode = compiled.job->stream.get();
    request.estimate = compiled.job->estimate;

    std::atomic<bool> cancel{false};
    int lastDone = -1;
    int reportedTotal = 0;
    const OfflineSimulator::Result result =
        OfflineSimulator::run(request, cancel, [&](int done, int total) {
            BOOST_TEST(done >= lastDone); // monotonic, like any progress
            lastDone = done;
            reportedTotal = total;
        });

    if (!result.diagnostic.isEmpty())
        BOOST_TEST_MESSAGE("offline run failed: " << result.diagnostic.title.toStdString());
    // No diagnostic is the whole safety claim here: the firmware answered
    // "ok" to every compact line, so none of them was malformed, over-long
    // or out of bounds.
    BOOST_TEST(result.diagnostic.title.toStdString() == std::string());
    BOOST_TEST(result.ok());
    BOOST_TEST(result.samples.size() > 10u);
    BOOST_TEST(result.simulatedSeconds > 0.0);

    // Progress came through the fractional path and finished full.
    BOOST_TEST(reportedTotal > 0);
    BOOST_TEST(lastDone == reportedTotal);

    // WHERE THE HEAD ENDED UP. The last sample of the scan is an absolute
    // work-space point; the firmware only ever saw deltas after the first
    // positioning move, so matching it is the end-to-end proof that the G91
    // stream resolves to the toolpath's own geometry.
    geometry::PointUm lastScanned{};
    BOOST_REQUIRE(cam::scanRaster(*raster, scan, [&](const cam::RasterSample& s) {
        lastScanned = s.pos;
    }));
    const MotionSample& last = result.samples.back();
    BOOST_TEST(std::abs(units::umToMm(last.pos.x - lastScanned.x)) < 0.1);
    BOOST_TEST(std::abs(units::umToMm(last.pos.y - lastScanned.y)) < 0.1);

    // AND IT BURNED, MODULATED, WITH THE GAPS DARK.
    //
    // The spindle is ENABLED once for the whole segment and never switched
    // again -- that is the laser-mode idiom this raster path exists for --
    // and the trace reports the spindle's enabled state rather than its PWM,
    // deliberately (sim_trace.c's beam_on: gating on power reported whole
    // cuts as rapids). So there is one continuous burn run, and what proves
    // the gaps and the grayscale ramp reached the controller is the POWER it
    // reported back: zero somewhere (the S0 skips) and many distinct levels
    // in between (one S per intensity run).
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(result.samples);
    BOOST_TEST(timeline.burnedDistanceUm() > 0.0);
    int burnRuns = 0;
    bool previousOn = false;
    for (const sim::TimelineSegment& segment : timeline.segments()) {
        if (segment.laserOn && !previousOn)
            ++burnRuns;
        previousOn = segment.laserOn;
    }
    BOOST_TEST(burnRuns == 1);

    std::vector<double> powers;
    for (const MotionSample& sample : result.samples)
        powers.push_back(sample.power);
    std::sort(powers.begin(), powers.end());
    powers.erase(std::unique(powers.begin(), powers.end()), powers.end());
    BOOST_TEST(powers.front() == 0.0);     // the S0 of a blank-space skip
    BOOST_TEST(powers.size() > 8u);        // the gradient, one S per run
    BOOST_TEST(powers.back() > 0.5);       // and a power01 of 0.8 at the top of the ramp
}

// ─────────────────────────────────────────────────────────────────────
// SimulatorEngine's own thread (§P2). The Qt bridge used to live on
// whichever thread called instance() first -- in the application, the MAIN
// one -- which put the window's event loop in the middle of the virtual
// machine's byte lane (sim thread -> main -> device thread) and ran
// hazor_sim_stop()'s up-to-3-second join on it. Both are pinned here, on
// the real firmware, because the whole claim is about where the work
// actually happens.
// ─────────────────────────────────────────────────────────────────────
namespace {

// The main thread does nothing but wait while the bridge works, which is
// the point: nothing below needs an event loop on this side, because every
// observation is taken with a direct connection on the EMITTER's thread.
template <typename Predicate>
bool waitFor(Predicate done, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }

    return done();
}

} // namespace

BOOST_AUTO_TEST_CASE(the_firmware_bridge_boots_streams_and_stops_off_the_main_thread)
{
    QThread* const mainThread = QThread::currentThread();
    SimulatorEngine& engine = SimulatorEngine::instance();

    BOOST_REQUIRE(engine.thread() != mainThread);
    BOOST_TEST(engine.thread()->objectName().toStdString() == std::string("hazor-sim-bridge"));

    // Direct connections, so what each lambda records is the thread the
    // signal was EMITTED from -- not the one it would have been delivered
    // to. That is the only way to state "the main thread is not on this
    // path" as a test rather than as a comment.
    std::atomic<QThread*> readyFrom{nullptr};
    std::atomic<QThread*> bytesFrom{nullptr};
    std::atomic<int> bytesSeen{0};
    QObject sink;
    QObject::connect(&engine, &SimulatorEngine::ready, &sink,
                     [&]() { readyFrom.store(QThread::currentThread()); },
                     Qt::DirectConnection);
    QObject::connect(&engine, &SimulatorEngine::bytesReceived, &sink,
                     [&](const QByteArray& chunk) {
                         bytesFrom.store(QThread::currentThread());
                         bytesSeen.fetch_add(static_cast<int>(chunk.size()));
                     },
                     Qt::DirectConnection);

    // Boot. start(), the firmware's simulated second of boot time, the eight
    // provisioning round-trips and ready() all run on the bridge; this
    // thread only posted the request.
    engine.setMachineProfile(machine::virtualMachineProfile());
    SimulatorEngine::requestStart();
    BOOST_REQUIRE(waitFor([&]() { return readyFrom.load() != nullptr; }, 20000));
    BOOST_TEST(readyFrom.load() == engine.thread());
    BOOST_TEST(engine.isRunning());
    BOOST_TEST((SimulatorEngine::currentOwner() == SimulatorEngine::Owner::Operational));

    // THE HAND-OFF. One firmware, one owner: a Preview calculation cannot
    // take it from the machine that is up, which is what keeps a preview
    // from disturbing a running job.
    BOOST_TEST(!SimulatorEngine::claim(SimulatorEngine::Owner::Offline));

    // Talk to it the way GrblSession does. The answer comes out of the
    // firmware's tx ring on the simulator thread, is drained on the bridge,
    // and is emitted there -- never here.
    engine.write(QByteArrayLiteral("?\r\n"));
    BOOST_REQUIRE(waitFor([&]() { return bytesSeen.load() > 0; }, 10000));
    BOOST_TEST(bytesFrom.load() == engine.thread());

    // And stopping it is not something this thread waits for: requestStop()
    // posts, and hazor_sim_stop()'s join happens on the bridge. On the main
    // thread that join was a frozen window on every disconnect.
    QElapsedTimer stopping;
    stopping.start();
    SimulatorEngine::requestStop();
    BOOST_TEST(stopping.elapsed() < 50);

    BOOST_REQUIRE(waitFor([&]() { return !engine.isRunning(); }, 20000));
    BOOST_TEST((SimulatorEngine::currentOwner() == SimulatorEngine::Owner::None));

    // Back to free, so an offline calculation can have it again -- the
    // Operational -> Offline half of the same hand-off.
    BOOST_REQUIRE(SimulatorEngine::claim(SimulatorEngine::Owner::Offline));

    // While Offline owns the firmware, an optimistic Operational open()+close()
    // (or a stray requestStop()) must neither steal ownership nor allow writes
    // into the offline firmware's rx ring.
    BOOST_TEST(engine.write(QByteArrayLiteral("?\r\n")) == -1);
    SimulatorEngine::requestStop();
    // Flush the bridge thread's queue by verifying stop() ran without releasing
    // Owner::Offline.
    QMetaObject::invokeMethod(&engine, []() {}, Qt::BlockingQueuedConnection);
    BOOST_TEST((SimulatorEngine::currentOwner() == SimulatorEngine::Owner::Offline));

    SimulatorEngine::relinquish(SimulatorEngine::Owner::Offline);
}
