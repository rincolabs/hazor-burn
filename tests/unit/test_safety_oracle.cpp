#define BOOST_TEST_MODULE safety_oracle
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblCommandInterpreter.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "machine/simulator/OfflineSimulator.hpp"

#include <QCoreApplication>
#include <QPointF>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <vector>

// THE DIFFERENTIAL ORACLE (docs/SAFETY-LAYER.md §3, layer 4): the same
// lines, read by GrblCommandInterpreter and RUN BY THE REAL grblHAL, with
// the two accounts compared.
//
// GrblCommandInterpreter is written by hand. Four things in it came from
// grbl's own gcode.c -- the R-form arc centre, the gc_init modal defaults,
// the set a program end restores and LINE_BUFFER_SIZE -- and everything
// else is this codebase's reading of the firmware's behaviour. A reading
// can be wrong, and a decoder that is wrong does not fail loudly: it
// judges a different move than the one the machine will make, which is the
// one failure mode that makes an interlock worse than none.
//
// So the firmware is the oracle. The embedded grblHAL (the same build the
// Preview and the virtual machine run) executes each program headless and
// the stepper ISR's own motion trace says where the head actually went,
// how fast, and what the beam was doing. Arcs are where this pays for
// itself: the trace samples the interpolated path, so the box an arc
// really sweeps is observable and can be compared with the box the
// interpreter computed from the centre alone.
//
// Costly by nature -- each case boots and shuts down the firmware -- and
// built only when 3rdparty/grblhal has been fetched (see cam-tests/
// CMakeLists.txt), the way test-offline-simulation is.
//
// The device frame is the shared one: the G-code commands device
// millimetres, the trace comes back in work space, and the samples are
// mapped back through the same MachineView so both sides are compared in
// the frame the lines were written in.

using machine::safety::CommandIntent;
using machine::safety::TrackedPosition;

namespace {

struct QtFixture {
    QtFixture()
    {
        static int argc = boost::unit_test::framework::master_test_suite().argc;
        app = new QCoreApplication(argc, boost::unit_test::framework::master_test_suite().argv);
        QCoreApplication::setApplicationName(QStringLiteral("HazorBurnSafetyOracleTest"));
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

// A box in device millimetres, grown point by point -- the shape both
// sides of the comparison reduce to.
struct Box {
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    bool empty = true;

    void add(double x, double y)
    {
        if (empty) {
            minX = maxX = x;
            minY = maxY = y;
            empty = false;
            return;
        }
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }
};

// ── The interpreter's account ───────────────────────────────────────

struct Belief {
    Box visited;                 // every point the interpreter expects the head to reach
    // The same, restricted to the stretches the beam was armed for. The
    // firmware's trace can be filtered the same way (a sample's power is
    // non-zero only after an M3 S), which is what makes it possible to
    // compare ONE move -- an arc -- rather than a whole program including
    // the rapid that positioned the head.
    Box burned;
    std::optional<double> x, y;  // where it believes the program ends
    bool beamEverArmed = false;
    double maxLevel = 0.0;
    std::optional<double> lastFeedMmPerMin;
};

// Reads a program the way CommandGuard would: dead-reckoning the position
// from each line it lets through, and extending the visited box by every
// target AND every arc extent.
//
// The firmware boots at its machine zero with no work offset (the virtual
// machine is provisioned with G10 L2 P1 X0 Y0 and G92.1), so the starting
// position the guard would have is device (0,0).
Belief interpretProgram(const QList<QByteArray>& lines)
{
    GrblCommandInterpreter interpreter(grblHalDialect());
    TrackedPosition position;
    position.x = 0.0;
    position.y = 0.0;
    position.offsetX = 0.0;
    position.offsetY = 0.0;

    Belief belief;
    belief.visited.add(0.0, 0.0);
    belief.x = 0.0;
    belief.y = 0.0;

    for (const QByteArray& line : lines) {
        const CommandIntent intent = interpreter.interpret(line, position);
        // A fixture the interpreter cannot read is a broken fixture: the
        // oracle compares two readings of a VALID program.
        BOOST_REQUIRE_MESSAGE(intent.kind != CommandIntent::Kind::Malformed,
                              "the interpreter refused the fixture line \""
                                  << line.toStdString() << "\": " << intent.error.toStdString());
        interpreter.commit();

        if (intent.feedMmPerMin) belief.lastFeedMmPerMin = intent.feedMmPerMin;
        const bool armed = intent.beamAfter && intent.beamAfter->armed();
        if (armed) {
            belief.beamEverArmed = true;
            belief.maxLevel = std::max(belief.maxLevel, intent.beamAfter->level);
            // Where the head is standing when the beam comes on is the first
            // point of the burn, exactly as it is in the trace.
            if (position.x && position.y) belief.burned.add(*position.x, *position.y);
        }
        if (!intent.motion || intent.motion->targetUnresolved) continue;

        if (intent.motion->target.x) position.x = intent.motion->target.x;
        if (intent.motion->target.y) position.y = intent.motion->target.y;
        if (position.x && position.y) {
            belief.visited.add(*position.x, *position.y);
            if (armed) belief.burned.add(*position.x, *position.y);
        }
        if (intent.motion->extent) {
            belief.visited.add(intent.motion->extent->minX, intent.motion->extent->minY);
            belief.visited.add(intent.motion->extent->maxX, intent.motion->extent->maxY);
            if (armed) {
                belief.burned.add(intent.motion->extent->minX, intent.motion->extent->minY);
                belief.burned.add(intent.motion->extent->maxX, intent.motion->extent->maxY);
            }
        }
        belief.x = position.x;
        belief.y = position.y;
    }
    return belief;
}

// ── The firmware's account ──────────────────────────────────────────

struct Run {
    std::vector<MotionSample> samples; // work space, as the trace delivers them
    std::vector<QPointF> device;       // the same points in the frame the G-code used
    Box visited;
    Box burned; // the samples whose output was non-zero -- see Belief::burned
    QPointF finalPos;
};

const machine::MachineView& simView()
{
    static const MachineProfile profile = machine::virtualMachineProfile();
    static const machine::MachineView view = makeMachineView(profile.hardware, profile.user);
    return view;
}

// Runs the program on the real firmware. Fails the case (rather than
// asserting on an empty trace) if the firmware refused it: a program the
// oracle cannot execute proves nothing about the decoder.
Run runOnFirmware(const QList<QByteArray>& lines)
{
    LineSource source(lines);
    OfflineSimulator::Request request;
    request.profile = machine::virtualMachineProfile();
    request.gcode = &source;
    std::atomic<bool> cancel{false};

    const OfflineSimulator::Result result = OfflineSimulator::run(request, cancel);
    BOOST_REQUIRE_MESSAGE(result.ok(), "the firmware refused the program: "
                                           << result.diagnostic.title.toStdString() << " / "
                                           << result.diagnostic.raw.toStdString());
    BOOST_REQUIRE(!result.samples.empty());

    Run run;
    run.samples = result.samples;
    for (const MotionSample& sample : result.samples) {
        // The trace is work space (MotionTrace.hpp); the G-code was device
        // space. One mapping, applied back, so both sides are in one frame.
        const geometry::PointUm dev = simView().toDevice(sample.pos);
        const QPointF point(units::umToMm(dev.x), units::umToMm(dev.y));
        run.device.push_back(point);
        run.visited.add(point.x(), point.y());
        if (sample.power > 0.0) run.burned.add(point.x(), point.y());
    }
    run.finalPos = run.device.back();
    return run;
}

// A sample every 4 steps is 50 um at the virtual machine's 80 steps/mm, so
// a tenth of a millimetre is comfortably coarser than both the trace
// resolution and the step quantum -- and far finer than anything the guard
// decides with (its own bounds tolerance is 1 um on a 300 mm bed).
constexpr double kToleranceMm = 0.1;
// The apex of an arc falls between two samples, so the OBSERVED box can be
// a sample short of the true path on each edge.
constexpr double kArcToleranceMm = 0.2;

void expectSameBox(const Box& belief, const Box& observed, double tolerance)
{
    BOOST_REQUIRE(!belief.empty);
    BOOST_REQUIRE(!observed.empty);
    BOOST_TEST(std::abs(belief.minX - observed.minX) < tolerance);
    BOOST_TEST(std::abs(belief.maxX - observed.maxX) < tolerance);
    BOOST_TEST(std::abs(belief.minY - observed.minY) < tolerance);
    BOOST_TEST(std::abs(belief.maxY - observed.maxY) < tolerance);
}

void expectSameEnd(const Belief& belief, const Run& run, double tolerance = kToleranceMm)
{
    BOOST_REQUIRE(belief.x.has_value());
    BOOST_REQUIRE(belief.y.has_value());
    BOOST_TEST(std::abs(*belief.x - run.finalPos.x()) < tolerance);
    BOOST_TEST(std::abs(*belief.y - run.finalPos.y()) < tolerance);
}

// The fastest the head actually went, in mm/min, measured between samples
// over the stretch where it was cruising. Sampled motion, so consecutive
// pairs are noisy; the maximum over all pairs is what a feed rate bounds.
double peakSpeedMmPerMin(const Run& run)
{
    double peak = 0.0;
    for (std::size_t i = 1; i < run.device.size(); ++i) {
        const double dt = run.samples[i].seconds - run.samples[i - 1].seconds;
        if (dt <= 0.0) continue;
        const double dx = run.device[i].x() - run.device[i - 1].x();
        const double dy = run.device[i].y() - run.device[i - 1].y();
        peak = std::max(peak, std::hypot(dx, dy) / dt * 60.0);
    }
    return peak;
}

} // namespace

BOOST_TEST_GLOBAL_FIXTURE(QtFixture);

// ─────────────────────────────────────────────────────────────────────
// Where a program ends. The baseline: if the two disagree about a few
// straight moves, nothing further is worth comparing.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_two_agree_about_where_an_absolute_program_leaves_the_head)
{
    const QList<QByteArray> program{"G90", "G21", "G0 X40 Y30", "M3 S400",
                                    "G1 X120 Y30 F3000", "G1 X120 Y90 F3000", "M5"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    expectSameEnd(belief, run);
    expectSameBox(belief.visited, run.visited, kToleranceMm);
}

BOOST_AUTO_TEST_CASE(the_two_agree_about_a_relative_program)
{
    // The distance mode is the single most consequential modal word for a
    // guard: read the wrong way, every target it checks is the wrong one.
    const QList<QByteArray> program{"G90", "G21", "G0 X50 Y50", "G91", "M3 S400",
                                    "G1 X40 Y0 F3000", "G1 X0 Y40 F3000",
                                    "G1 X-20 Y-10 F3000", "M5", "G90"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    expectSameEnd(belief, run);
    expectSameBox(belief.visited, run.visited, kToleranceMm);
}

BOOST_AUTO_TEST_CASE(the_two_agree_about_an_inch_program)
{
    // 25.4 mm per inch applied to every length word -- and a guard that
    // missed the unit would judge an inch job at a 25th of its real size.
    const QList<QByteArray> program{"G90", "G20", "G0 X1 Y1", "M3 S400",
                                    "G1 X4 Y1 F100", "G1 X4 Y3 F100", "M5", "G21"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    expectSameEnd(belief, run);
    expectSameBox(belief.visited, run.visited, kToleranceMm);
    BOOST_TEST(std::abs(*belief.x - 101.6) < kToleranceMm); // 4 inches, in millimetres
}

// What a program end does NOT restore. grbl's restore list is G1 G17 G90
// G94 G54 M5 M9 -- the UNIT is not in it, so an inch program that ends
// with M30 leaves the parser in inches. The interpreter is written that
// way; this is the firmware agreeing.
BOOST_AUTO_TEST_CASE(the_two_agree_that_the_unit_survives_a_program_end)
{
    const QList<QByteArray> program{"G90", "G20", "G0 X1 Y1", "M30", "G0 X4 Y2"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    expectSameEnd(belief, run);
    // Still inches after M30: 4 inches is 101.6 mm, not 4 mm.
    BOOST_TEST(std::abs(run.finalPos.x() - 101.6) < kToleranceMm);
}

// ─────────────────────────────────────────────────────────────────────
// Arcs. The reason this layer exists: the interpreter computes the box an
// arc sweeps from a centre it derives itself, and the firmware's trace
// shows where the interpolated path actually went.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_two_agree_about_the_box_an_offset_form_arc_sweeps)
{
    // A half circle clockwise about (80,100), from (60,100) to (100,100):
    // both ends sit at Y100 and the path reaches Y120, twenty millimetres
    // outside the box its end points describe. An interlock that checked
    // only the end points would pass an arc that leaves the bed.
    const QList<QByteArray> program{"G90", "G21", "G0 X60 Y100", "M3 S400",
                                    "G2 X100 Y100 I20 J0 F2000", "M5"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    expectSameEnd(belief, run);
    // The arc alone, on both sides: the rapid that positioned the head is
    // in neither box, because the beam was not on for it.
    expectSameBox(belief.burned, run.burned, kArcToleranceMm);
    // And the box really is the bulge, not the chord -- otherwise the
    // agreement above would be the agreement of two wrong answers.
    BOOST_TEST(std::abs(run.burned.maxY - 120.0) < kArcToleranceMm);
    BOOST_TEST(std::abs(belief.burned.maxY - 120.0) < 1e-6);
    BOOST_TEST(std::abs(run.burned.minY - 100.0) < kArcToleranceMm);
}

BOOST_AUTO_TEST_CASE(the_two_agree_about_the_box_a_radius_form_arc_sweeps)
{
    // The R form, where the centre is not on the wire at all: grbl derives
    // it from the chord, the radius and the direction of travel (gcode.c),
    // and this interpreter reproduces that calculation. Clockwise from
    // (60,100) to (100,100) with R20 is the same half circle as above; the
    // counter-clockwise one is the other half, reaching Y80.
    const QList<QByteArray> clockwise{"G90", "G21", "G0 X60 Y100", "M3 S400",
                                      "G2 X100 Y100 R20 F2000", "M5"};
    const Belief cwBelief = interpretProgram(clockwise);
    const Run cwRun = runOnFirmware(clockwise);
    expectSameBox(cwBelief.burned, cwRun.burned, kArcToleranceMm);
    BOOST_TEST(std::abs(cwRun.burned.maxY - 120.0) < kArcToleranceMm);

    const QList<QByteArray> counterClockwise{"G90", "G21", "G0 X60 Y100", "M3 S400",
                                             "G3 X100 Y100 R20 F2000", "M5"};
    const Belief ccwBelief = interpretProgram(counterClockwise);
    const Run ccwRun = runOnFirmware(counterClockwise);
    expectSameBox(ccwBelief.burned, ccwRun.burned, kArcToleranceMm);
    BOOST_TEST(std::abs(ccwRun.burned.minY - 80.0) < kArcToleranceMm);
}

// A FULL CIRCLE, which is where this layer earned its keep. An arc with
// offsets and no axis words is not an inert line: grblHAL sweeps the whole
// circle and returns the head to where it started. GrblCommandInterpreter
// used to read it as a modal-only line with no motion at all -- so the
// guard would have let a circle of any radius through unchecked, including
// one that leaves the bed, and the dead reckoning would have stayed right
// by luck because the head comes back. Found by this case failing; the
// interpreter now reads it as the arc it is.
BOOST_AUTO_TEST_CASE(the_two_agree_that_an_arc_with_no_axis_words_is_a_full_circle)
{
    const QList<QByteArray> program{"G90", "G21", "G0 X100 Y100", "M3 S400",
                                    "G2 I20 J0 F2000", "M5"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    expectSameBox(belief.burned, run.burned, kArcToleranceMm);
    // The circle about (120,100) with a radius of 20, both ways round.
    BOOST_TEST(std::abs(run.burned.maxX - 140.0) < kArcToleranceMm);
    BOOST_TEST(std::abs(run.burned.minX - 100.0) < kArcToleranceMm);
    BOOST_TEST(std::abs(run.burned.maxY - 120.0) < kArcToleranceMm);
    BOOST_TEST(std::abs(run.burned.minY - 80.0) < kArcToleranceMm);
    // And it ends where it began, which is what made the omission silent.
    expectSameEnd(belief, run);
    BOOST_TEST(std::abs(run.finalPos.x() - 100.0) < kToleranceMm);
}

// ─────────────────────────────────────────────────────────────────────
// Feed and the beam: the other two numbers a rule judges.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_feed_the_interpreter_read_is_the_speed_the_firmware_runs)
{
    // 200 mm at 3000 mm/min, long enough that the cruise dominates the two
    // acceleration ramps: the peak the trace shows is the feed word.
    const QList<QByteArray> program{"G90", "G21", "G0 X50 Y150", "M3 S400",
                                    "G1 X250 Y150 F3000", "M5"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    BOOST_REQUIRE(belief.lastFeedMmPerMin.has_value());
    BOOST_TEST(std::abs(*belief.lastFeedMmPerMin - 3000.0) < 1e-6);
    const double peak = peakSpeedMmPerMin(run);
    // The rapid that positioned the head runs at $110 (30000), so the peak
    // is measured over the cut alone would need segmenting; instead the
    // claim is the one a feed rule needs: the cut never exceeds its F, and
    // reaches it.
    double cutPeak = 0.0;
    for (std::size_t i = 1; i < run.device.size(); ++i) {
        if (run.samples[i].power <= 0.0) continue; // the rapid, not the cut
        const double dt = run.samples[i].seconds - run.samples[i - 1].seconds;
        if (dt <= 0.0) continue;
        const double dx = run.device[i].x() - run.device[i - 1].x();
        const double dy = run.device[i].y() - run.device[i - 1].y();
        cutPeak = std::max(cutPeak, std::hypot(dx, dy) / dt * 60.0);
    }
    BOOST_TEST(cutPeak > 2800.0);
    BOOST_TEST(cutPeak < 3200.0);
    BOOST_TEST(peak >= cutPeak);
}

BOOST_AUTO_TEST_CASE(the_power_the_interpreter_read_is_the_fraction_the_firmware_emits)
{
    // S400 against the firmware's own $30 of 1000: the trace reports what
    // the beam is emitting as a fraction of full scale, so the two
    // accounts of "how hard is this burning" can be compared directly.
    const QList<QByteArray> program{"G90", "G21", "G0 X40 Y40", "M3 S400",
                                    "G1 X140 Y40 F2000", "M5"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    BOOST_TEST(belief.beamEverArmed);
    BOOST_TEST(std::abs(belief.maxLevel - 400.0) < 1e-6);

    double maxPower = 0.0;
    for (const MotionSample& sample : run.samples) maxPower = std::max(maxPower, sample.power);
    BOOST_TEST(std::abs(maxPower - 0.4) < 0.02); // 400 of the firmware's 1000
}

// The modal power survives a rapid and comes back for the next cut, with
// no M3 or S repeated. THE firmware behaviour GrblCompiler's "M3 S0" exists
// for: a bare "M3" enables the output at whatever S the parser still holds,
// and this is the firmware holding it.
//
// NOT asserted here, deliberately: whether the firmware BLANKS the output
// while the head crosses on the G0. The guard's rapid-with-beam-armed rule
// is gated on $32 for exactly that reason, but the trace cannot settle it
// -- sim_trace's power figure is the last value the core published, and a
// block for which it publishes nothing leaves the previous one standing
// (sim_trace.h says as much). Measuring it needs a bench or a firmware
// probe, so the rule keeps the conservative reading and this file does not
// pretend to have checked it.
BOOST_AUTO_TEST_CASE(the_firmware_keeps_the_modal_power_across_a_rapid_like_the_interpreter_does)
{
    const QList<QByteArray> program{"G90", "G21", "G0 X40 Y40", "M3 S400",
                                    "G1 X140 Y40 F2000",  // a cut along Y40
                                    "G0 X140 Y140",       // a rapid, with no M5 before it
                                    "G1 X40 Y140 F2000",  // and a cut along Y140
                                    "M5"};

    const Belief belief = interpretProgram(program);
    const Run run = runOnFirmware(program);

    // The interpreter's account: the beam was never switched off, so it is
    // armed for the whole program, rapid included.
    BOOST_TEST(belief.beamEverArmed);
    BOOST_TEST(std::abs(belief.maxLevel - 400.0) < 1e-6);

    double maxPowerOnSecondCut = 0.0;
    for (std::size_t i = 0; i < run.device.size(); ++i) {
        // The second cut is the stretch along Y140.
        if (run.device[i].y() > 135.0 && run.device[i].x() < 135.0)
            maxPowerOnSecondCut = std::max(maxPowerOnSecondCut, run.samples[i].power);
    }
    BOOST_TEST(std::abs(maxPowerOnSecondCut - 0.4) < 0.02);

    expectSameEnd(belief, run);
}
