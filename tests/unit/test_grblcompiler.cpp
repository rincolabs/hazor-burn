#define BOOST_TEST_MODULE grbl_compiler
#include <boost/test/included/unit_test.hpp>

#include "cam/raster/DitheredRaster.hpp"
#include "cam/raster/RasterScan.hpp"
#include "controller/backends/grbl/GrblCompiler.hpp"

#include <QElapsedTimer>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

// Pins §G.5's `grbl_golden_gcode` and `grbl_modal_minimality`. GrblCompiler
// is PURE (§C.8) so this needs no transport, no session, no hardware.

namespace {

// TopLeft + no flips/swap + zero margin = toDevice() is the identity,
// so the expected G-code can be predicted by hand instead of re-deriving
// MachineView's own math inside the test.
MachineProfile identityProfile()
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = 100000;
    profile.hardware.bed.heightUm = 100000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    return profile;
}

cam::Toolpath twoLineToolpath(OperationParams params)
{
    cam::Toolpath tp;
    tp.settings.push_back(params);
    const cam::SettingsIndex idx{0};

    cam::SegmentRecord a;
    a.geom = cam::LineSeg{{0, 0}, {10000, 0}};
    a.settings = idx;
    tp.segments.push_back(a);

    cam::SegmentRecord b;
    b.geom = cam::LineSeg{{10000, 0}, {10000, 10000}};
    b.settings = idx;
    tp.segments.push_back(b);

    return tp;
}

QByteArray drain(CompiledJob& job)
{
    QByteArray out;
    while (job.stream->hasNext()) out += job.stream->next();
    return out;
}

} // namespace

BOOST_AUTO_TEST_CASE(golden_gcode_for_a_two_segment_path)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_TEST(result.ok());
    BOOST_TEST(result.job->delivery == ControllerCapabilities::Delivery::Streamed);

    // The preamble asserts a KNOWN modal state before the first motion
    // (CAM audit 2026-11, rec 9): M5 first so the laser is dark even if a
    // later preamble line is rejected, then M9 so the air pin is in a known
    // state for the same reason, then units/positioning/feed mode and the
    // default work coordinate system, none of which may be inherited from
    // whatever the controller was last told.
    //
    // No M8 anywhere below: this operation does not ask for air, and the
    // pin is tracked modally, so nothing is emitted for it mid-job either.
    //
    // THE COMPACT MODAL FORM (P1.1). Every line says only what changed:
    // no spaces (grbl strips them before counting a line anyway), no fixed
    // decimals, no motion word that is already modal and no axis word whose
    // coordinate stands still -- which is why the second cut is the bare
    // "Y10". On a 115200 baud link the line LENGTH is the engraving speed
    // limit, and this is the form LaserGRBL both send.
    const QByteArray expected =
        "M5\n"
        "M9\n"
        "G21\n"
        "G90\n"
        "G94\n"
        "G54\n"
        "G0X0Y0\n"
        "M3S0\n" // mode and zero power on one line: no instant at a leftover S
        "G1X10F600S500\n" // Y unchanged, so no Y word
        "Y10\n"           // G1 and X both modal: four bytes for a 10 mm cut
        "M5\n";
    BOOST_TEST(drain(*result.job) == expected);
}

BOOST_AUTO_TEST_CASE(gcode_uses_the_selected_machine_orientation)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    MachineProfile profile = identityProfile();
    profile.hardware.origin = machine::OriginCorner::BottomLeft;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), profile);
    BOOST_REQUIRE(result.ok());
    const QByteArray text = drain(*result.job);

    // The work-space path starts at the canvas's top-left and grows right/down.
    // BottomLeft makes native Y run in the opposite direction across a 100 mm bed.
    BOOST_TEST(text.contains("G0X0Y100"));
    BOOST_TEST(text.contains("G1X10F600S500")); // Y100 is modal from the rapid
    BOOST_TEST(text.contains("Y90"));
}

BOOST_AUTO_TEST_CASE(modal_state_is_not_redundantly_reemitted)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp = twoLineToolpath(params);
    cam::SegmentRecord third;
    third.geom = cam::LineSeg{{10000, 10000}, {0, 10000}};
    third.settings = cam::SettingsIndex{0};
    tp.segments.push_back(third);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    BOOST_TEST(text.count("G21") == 1);
    BOOST_TEST(text.count("G90") == 1);
    BOOST_TEST(text.count("G94") == 1);
    BOOST_TEST(text.count("G54") == 1);
    BOOST_TEST(text.count("M3") == 1);
    // The preamble's M5 and the trailing one -- never a third, since the
    // modal tracking starts from an asserted Off rather than re-emitting.
    BOOST_TEST(text.count("M5") == 2);
    BOOST_TEST(text.count("F600") == 1);
    BOOST_TEST(text.count("S500") == 1);
    // Nothing re-states a motion word or an unchanged axis either: three
    // cuts, one "G1", and the two corners that only move one axis say so.
    BOOST_TEST(text.count("G1") == 1);
    BOOST_TEST(text.contains("Y10\nX0\n"));
}

BOOST_AUTO_TEST_CASE(a_power_mode_change_forces_s_to_be_reemitted)
{
    OperationParams constant;
    constant.speedMmPerSec = 10.0;
    constant.power01 = 0.5;
    constant.powerMode = PowerMode::Constant;

    OperationParams dynamic = constant;
    dynamic.powerMode = PowerMode::Dynamic;

    cam::Toolpath tp;
    tp.settings.push_back(constant);
    tp.settings.push_back(dynamic);

    cam::SegmentRecord a;
    a.geom = cam::LineSeg{{0, 0}, {1000, 0}};
    a.settings = cam::SettingsIndex{0};
    tp.segments.push_back(a);

    cam::SegmentRecord b;
    b.geom = cam::LineSeg{{1000, 0}, {2000, 0}};
    b.settings = cam::SettingsIndex{1};
    tp.segments.push_back(b);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    BOOST_TEST(text.contains("M3"));
    BOOST_TEST(text.contains("M4")); // dynamic mode -- grbl 1.1 supports it
    BOOST_TEST(text.count("S500") == 2); // same power01, but re-emitted after the mode change
}

// §F phase 2: RasterSeg is no longer refused -- compile() pulls
// cam::scanRaster()'s lazy sample stream. A 3-pixel [off,on,off] row at
// 1000 µm/px produces exactly the travel-travel-cut sequence
// test_rasterscan.cpp's single_chain_produces_expected_samples pins at the
// RasterScan level; this test pins the SAME raster one layer up, as G-code.
//
// Updated by rec 12 (audit finding M1): the laser is enabled ONCE for the
// whole raster segment ("M3 S0" -- on, at zero power, so nothing fires) and
// the beam is then controlled by S alone. The previous output emitted an M5
// before every off run and an M3 before every on run, and each of those
// M-codes forces grbl to sync its planner: a full stop and re-acceleration
// at every gap in the image.
BOOST_AUTO_TEST_CASE(raster_segment_compiles_to_expected_gcode)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::RasterSeg seg;
    seg.source = std::make_shared<cam::DitheredRaster>(cam::DitheredRaster{{0, 255, 0}, 3, 1});
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());

    // P1.1: the scanline is sent in G91. The head is positioned ONCE in
    // G90 (which is also what lets the safety layer resolve every delta
    // after it), then every sample is the exact micrometre delta from the
    // last one -- "X1" instead of "G0 X0.5000 Y0.0000".
    const QByteArray expected =
        "M5\n"
        "M9\n"
        "G21\n"
        "G90\n"
        "G94\n"
        "G54\n"
        "M3S0\n"            // laser mode on, zero power
        "G0X-0.5Y0\n"       // to the row's left edge, absolutely
        "G91\n"             // scanline deltas from here
        "X1\n"              // across the off pixel: G0 and S0 are both modal
        "G1X1F600S500\n"    // burn the lit pixel
        "G90\n"             // absolute again before anything else reads it
        "M5\n";
    BOOST_TEST(drain(*result.job) == expected);
}

// GIVING UP IS NOT REFUSING.
//
// This stage is proportional to the job -- a dithered photograph is millions of
// G-code lines -- and the Preview runs it on a worker thread with a Cancel
// button in front of the user. It used to ignore the request entirely: the
// dialog closed and the compile ran to the end, and since one worker thread
// serialises the requests, the preview asked for NEXT then sat behind it doing
// nothing. "I cancelled and tried again and it hung" was this.
//
// The two outcomes must stay distinguishable. A refusal (the arc case below)
// carries a reason the user is shown; a cancellation carries none, because
// telling someone their own Cancel failed is noise. Both have a null job, so
// the empty message is the whole difference.
BOOST_AUTO_TEST_CASE(a_cancelled_compile_gives_up_without_reporting_a_refusal)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    // A raster, because that is the one segment kind whose compilation was
    // ever long enough for a cancel to matter. Since P1.1 the pixels are not
    // walked here at all -- compile() validates the segments and the lines
    // are produced as they are sent -- so what this still pins is that a
    // cancel is answered with a null job and no message, not the latency it
    // used to save.
    cam::RasterSeg seg;
    seg.source = std::make_shared<cam::DitheredRaster>(
        cam::DitheredRaster{std::vector<std::uint8_t>(4096, 255), 64, 64});
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;

    std::atomic<bool> cancel{true};
    const CompileResult cancelled = compiler.compile(tp, identityProfile(), &cancel);
    BOOST_TEST(!cancelled.ok());
    BOOST_TEST(cancelled.errorMessage.toStdString() == std::string());

    // And the same job compiles when nothing asked it to stop -- so what the
    // assertions above pin is the cancel, not a job this stage cannot do.
    std::atomic<bool> running{false};
    const CompileResult completed = compiler.compile(tp, identityProfile(), &running);
    BOOST_TEST(completed.ok());
}

BOOST_AUTO_TEST_CASE(arc_segments_are_refused_not_guessed)
{
    cam::Toolpath tp;
    tp.settings.push_back(OperationParams{});
    cam::SegmentRecord rec;
    rec.geom = cam::ArcSeg{{0, 0}, {1000, 0}, {500, 500}};
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(!result.ok());
}

// Phase 2 of the raster flow: a MODULATED raster (Grayscale/Newsprint) reaches
// the machine as one S word per run of equal intensity, scaled by the
// operation's own power. The run split is what makes this work at all -- the
// chain used to collapse into a single edge-to-edge cut, which could only ever
// carry one power for the whole row.
//
// Modal minimality is preserved: F is emitted once and S only when it changes.
BOOST_AUTO_TEST_CASE(modulated_raster_scales_s_per_run)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 1.0;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::RasterSeg seg;
    seg.source = std::make_shared<cam::DitheredRaster>(
        cam::DitheredRaster{{0, 64, 128, 255}, 4, 1});
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;
    seg.modulated = true;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());

    // The S words are rounded to the integer GRBL's PWM register actually
    // takes (P1.1): S251 rather than S250.9804 is five bytes less per
    // pixel, and the controller could not have acted on the decimals.
    const QByteArray expected =
        "M5\n"
        "M9\n"
        "G21\n"
        "G90\n"
        "G94\n"
        "G54\n"
        "M3S0\n"
        "G0X-0.5Y0\n"       // row's left edge
        "G91\n"
        "X1\n"              // across the blank pixel
        "G1X1F600S251\n"    // 64/255 of full power
        "X1S502\n"          // 128/255, F and G1 unchanged -- seven bytes
        "X1S1000\n"         // 255/255 = full power
        "G90\n"
        "M5\n";
    BOOST_TEST(drain(*result.job) == expected);
}

// The binary case must be byte-for-byte what it always was: every pixel of a
// dithered raster is 255, so the whole chain is one run and one S word. This
// is the claim D3 rests on -- widening DitheredRaster to intensities changed
// no existing output.
BOOST_AUTO_TEST_CASE(binary_raster_output_is_unchanged_by_intensity)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::RasterSeg seg;
    seg.source = std::make_shared<cam::DitheredRaster>(
        cam::DitheredRaster{{0, 255, 255, 255, 0}, 5, 1});
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());

    const QByteArray expected =
        "M5\n"
        "M9\n"
        "G21\n"
        "G90\n"
        "G94\n"
        "G54\n"
        "M3S0\n"
        "G0X-0.5Y0\n"
        "G91\n"
        "X1\n"
        "G1X3F600S500\n"   // ONE cut for the chain
        "G90\n"
        "M5\n";
    BOOST_TEST(drain(*result.job) == expected);
}

// ------------------------------------------------- min power: the ramp's low end

// OperationParams::minPower01 is the power an intensity-1 sample burns at and
// power01 the power of a 255 one, with everything between interpolated. The
// floor lives HERE rather than in the dithered buffer because it is a fact
// about the laser, like power01 -- cam/raster used to bake it in, which split
// one power range across two owners.
BOOST_AUTO_TEST_CASE(min_power_is_the_low_end_of_the_raster_ramp)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 1.0;
    params.minPower01 = 0.5;  // S500..S1000 over the tone range
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::RasterSeg seg;
    // 0 does not burn at all; 128 is the midpoint; 255 is the top.
    seg.source = std::make_shared<cam::DitheredRaster>(
        cam::DitheredRaster{{0, 128, 255}, 3, 1});
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;
    seg.modulated = true;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    // 128/255 of the way from 500 to 1000, rounded to the S the PWM takes.
    BOOST_TEST(text.contains("S751"));
    BOOST_TEST(text.contains("S1000"));
    // The white pixel is still skipped at S0, NOT lifted to the floor:
    // RasterScan reports intensity 0 as `on == false`, so it never reaches
    // the burn path. Lifting it would scorch the whole background.
    BOOST_TEST(text.contains("S0"));
    BOOST_TEST(!text.contains("S500"));
}

// A BINARY raster is untouched by minPower01 whatever it says: every sample
// of a dithered image is 255, so the interpolation lands exactly on power01.
// This is what makes the field safe to add -- no existing dithered job
// changes by a single byte.
BOOST_AUTO_TEST_CASE(min_power_does_not_affect_a_binary_raster)
{
    const auto compileWith = [](double minPower01) {
        OperationParams params;
        params.speedMmPerSec = 10.0;
        params.power01 = 0.5;
        params.minPower01 = minPower01;
        params.powerMode = PowerMode::Constant;

        cam::Toolpath tp;
        tp.settings.push_back(params);

        cam::RasterSeg seg;
        seg.source = std::make_shared<cam::DitheredRaster>(
            cam::DitheredRaster{{0, 255, 255, 255}, 4, 1});
        seg.origin = {0, 0};
        seg.stepX = 1000;
        seg.stepY = 1000;
        seg.method = ScanMethod::HorizontalBidirectional;

        cam::SegmentRecord rec;
        rec.geom = seg;
        rec.settings = cam::SettingsIndex{0};
        tp.segments.push_back(rec);

        GrblCompiler compiler;
        const CompileResult result = compiler.compile(tp, identityProfile());
        BOOST_REQUIRE(result.ok());
        return drain(*result.job);
    };

    BOOST_TEST(compileWith(0.9) == compileWith(0.0));
}

// Min above max is not a range. The compiler clamps rather than emitting a
// descending ramp, so the worst a bad pair can do is burn flat at the max.
BOOST_AUTO_TEST_CASE(min_power_above_max_is_clamped_to_max)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.minPower01 = 0.9;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::RasterSeg seg;
    seg.source = std::make_shared<cam::DitheredRaster>(
        cam::DitheredRaster{{64, 255}, 2, 1});
    seg.origin = {0, 0};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.method = ScanMethod::HorizontalBidirectional;
    seg.modulated = true;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    // Flat at S500 (power01 * $30): nothing above it, and no second power.
    BOOST_TEST(text.contains("S500"));
    BOOST_TEST(!text.contains("S900"));
    BOOST_TEST(!text.contains("S1000"));
}

// ------------------------------------------------------------- air assist

// M8 goes out BEFORE the rapid into the cut, not at the cut itself: the air
// has to be moving by the time the beam strikes or the first millimetre is
// the one that chars. M9 closes the job because the compiler emits no
// M2/M30, so grbl's own program-end reset (which restores M9) never runs.
BOOST_AUTO_TEST_CASE(air_assist_brackets_the_job)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;
    params.airAssist = true;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_TEST(result.ok());

    const QByteArray expected =
        "M5\n"
        "M9\n"      // asserted off by the preamble, like M5
        "G21\n"
        "G90\n"
        "G94\n"
        "G54\n"
        "M8\n"      // before the rapid, not after it
        "G0X0Y0\n"
        "M3S0\n"
        "G1X10F600S500\n"
        "Y10\n"
        "M5\n"
        "M9\n";
    BOOST_TEST(drain(*result.job) == expected);
}

// The pin is a latch, so it is tracked modally exactly like the spindle:
// re-emitting M8 per segment would be noise on the wire and in the planner
// buffer. Two segments, one M8.
BOOST_AUTO_TEST_CASE(air_assist_is_not_re_emitted_per_segment)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.airAssist = true;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    BOOST_TEST(text.count("M8") == 1);
    BOOST_TEST(text.count("M9") == 2); // the preamble's and the closing one
}

// An operation that does not ask for air gets no M8 at all, and no trailing
// M9 beyond the preamble's: nothing was ever turned on to turn off.
BOOST_AUTO_TEST_CASE(air_assist_off_emits_no_toggle)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    BOOST_TEST(text.count("M8") == 0);
    BOOST_TEST(text.count("M9") == 1);
}

// A dialect with no command for it emits NOTHING -- plain grbl answers
// error:20 to a code it lacks, and mid-job that halts the run rather than
// being the harmless no-op the alternative assumes.
BOOST_AUTO_TEST_CASE(a_dialect_without_air_assist_emits_nothing_for_it)
{
    GrblDialect mute = grbl11Dialect();
    mute.id = QStringLiteral("grbl-no-air");
    mute.airAssistOn.clear();
    mute.airAssistOff.clear();

    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.airAssist = true;

    // The profile names no model, so compile() falls back to the dialect the
    // compiler was constructed with (§D.2).
    GrblCompiler compiler(mute);
    BOOST_TEST(!compiler.capabilities().airAssist);

    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    BOOST_TEST(text.count("M8") == 0);
    BOOST_TEST(text.count("M9") == 0);
}

// A start pause is the piercing dwell that PRECEDES the contour's first cut,
// so waiting for the next line segment to open the valve would run exactly
// the part of the job that needs extraction most with none.
BOOST_AUTO_TEST_CASE(air_assist_precedes_a_start_pause)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.airAssist = true;

    cam::Toolpath tp = twoLineToolpath(params);
    cam::SegmentRecord dwell;
    dwell.geom = cam::DwellSeg{{0, 0}, 250.0};
    dwell.settings = cam::SettingsIndex{0};
    tp.segments.insert(tp.segments.begin(), dwell);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_TEST(result.ok());
    const QByteArray text = drain(*result.job);

    BOOST_TEST(text.indexOf("M8") < text.indexOf("G4"));
    BOOST_TEST(text.count("M8") == 1);
}

BOOST_AUTO_TEST_CASE(power_mode_default_uses_dynamic_m4_when_supported)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Default;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray text = drain(*result.job);
    BOOST_TEST(text.contains("M4S0"));
    BOOST_TEST(!text.contains("M3"));

    // Falls back to M3 on dialects that do not support M4.
    GrblDialect noM4 = grbl11Dialect();
    noM4.id = QStringLiteral("grbl-no-m4");
    noM4.supportsM4Dynamic = false;
    GrblCompiler fallbackCompiler(noM4);
    const CompileResult fallback = fallbackCompiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_REQUIRE(fallback.ok());
    const QByteArray fbText = drain(*fallback.job);
    BOOST_TEST(fbText.contains("M3S0"));
    BOOST_TEST(!fbText.contains("M4"));
}

BOOST_AUTO_TEST_CASE(dwell_at_current_position_turns_laser_off_before_g4)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp = twoLineToolpath(params);
    // End pause sitting on the exact endpoint of the second segment.
    cam::SegmentRecord endPause;
    endPause.geom = cam::DwellSeg{{10000, 10000}, 500.0};
    endPause.settings = cam::SettingsIndex{0};
    tp.segments.push_back(endPause);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray text = drain(*result.job);
    BOOST_TEST(text.contains("M5\nG4P0.5\n"));
}

BOOST_AUTO_TEST_CASE(air_assist_transition_turns_laser_off_before_m8_or_m9)
{
    OperationParams withAir;
    withAir.speedMmPerSec = 10.0;
    withAir.power01 = 0.5;
    withAir.powerMode = PowerMode::Constant;
    withAir.airAssist = true;

    OperationParams withoutAir = withAir;
    withoutAir.airAssist = false;

    cam::Toolpath tp;
    tp.settings.push_back(withAir);
    tp.settings.push_back(withoutAir);

    cam::SegmentRecord a;
    a.geom = cam::LineSeg{{0, 0}, {10000, 0}};
    a.settings = cam::SettingsIndex{0};
    tp.segments.push_back(a);

    cam::SegmentRecord b;
    b.geom = cam::LineSeg{{10000, 0}, {20000, 0}};
    b.settings = cam::SettingsIndex{1};
    tp.segments.push_back(b);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray text = drain(*result.job);
    // M5 must precede M9 when dropping air assist after a cut.
    BOOST_TEST(text.contains("G1X10F600S500\nM5\nM9\n"));
}

BOOST_AUTO_TEST_CASE(raster_overscan_ramps_emit_g1_s0_at_engraving_feed)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Dynamic;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::RasterSeg seg;
    seg.source = std::make_shared<cam::DitheredRaster>(cam::DitheredRaster{{255, 255}, 2, 1});
    seg.origin = {10000, 10000};
    seg.stepX = 1000;
    seg.stepY = 1000;
    seg.overscan = 3000;
    seg.method = ScanMethod::HorizontalBidirectional;

    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray text = drain(*result.job);
    // Rapid to overscan start (10 - 0.5 - 3 = 6.5 mm), G1 lead-in 3 mm at S0
    // to 9.5 mm, G1 burn 2 mm at S500 to 11.5 mm, G1 lead-out 3 mm at S0 to
    // 14.5 mm -- the ramps in G91, like every other sample of a scanline.
    BOOST_TEST(text.contains("G0X6.5Y10\n"
                             "G91\n"
                             "G1X3F600\n"
                             "X2S500\n"
                             "X3S0\n"
                             "G90\n"));
}


// ────────────────────────────────────── P1.1: the compact, lazy raster stream

namespace {

// A modal G-code resolver, in integer micrometres. Deliberately separate
// from the compiler's own bookkeeping: it reads the BYTES the way a
// controller does -- G90/G91, a modal motion word, a modal axis -- so what
// it reports is what the machine would do, not what the compiler believed.
struct ResolvedMove {
    std::int64_t xUm = 0, yUm = 0;
    bool rapid = true;
    bool cut = false;      // a G1 carrying a non-zero S
    double s = 0.0;
};

// "12.5" -> 12500, "-0.05" -> -50, "10" -> 10000. Exact: the compiler emits
// at most three decimals precisely so this is lossless.
std::int64_t parseUm(const QByteArray& text)
{
    const bool negative = text.startsWith('-');
    const QByteArray body = negative ? text.mid(1) : text;
    const int dot = body.indexOf('.');
    const std::int64_t whole = (dot < 0 ? body : body.left(dot)).toLongLong();
    std::int64_t fraction = 0;
    if (dot >= 0) {
        QByteArray digits = body.mid(dot + 1);
        while (digits.size() < 3) digits.append('0');
        fraction = digits.left(3).toLongLong();
    }
    const std::int64_t um = whole * 1000 + fraction;
    return negative ? -um : um;
}

std::vector<ResolvedMove> resolve(const QByteArray& gcode, bool& sawRelative, bool& endsAbsolute,
                                  int& lineCount)
{
    std::vector<ResolvedMove> moves;
    bool relative = false;
    bool rapid = true;
    std::int64_t x = 0, y = 0;
    bool positioned = false;
    double s = 0.0;
    sawRelative = false;
    endsAbsolute = true;
    lineCount = 0;

    for (const QByteArray& line : gcode.split('\n')) {
        if (line.isEmpty()) continue;
        ++lineCount;
        std::optional<std::int64_t> wordX, wordY;
        bool motion = false;
        for (int i = 0; i < line.size();) {
            const char letter = line[i];
            int j = i + 1;
            while (j < line.size() && (std::isdigit(static_cast<unsigned char>(line[j]))
                                       || line[j] == '.' || line[j] == '-')) ++j;
            const QByteArray value = line.mid(i + 1, j - i - 1);
            switch (letter) {
                case 'G':
                    if (value == "0") { rapid = true; motion = true; }
                    else if (value == "1") { rapid = false; motion = true; }
                    else if (value == "90") { relative = false; }
                    else if (value == "91") { relative = true; sawRelative = true; }
                    break;
                case 'X': wordX = parseUm(value); break;
                case 'Y': wordY = parseUm(value); break;
                case 'S': s = value.toDouble(); break;
                default: break;
            }
            i = j;
        }
        endsAbsolute = !relative;
        if (!wordX && !wordY) continue;
        BOOST_TEST(!(relative && !positioned)); // a delta from nowhere is unresolvable
        if (relative) {
            x += wordX.value_or(0);
            y += wordY.value_or(0);
        } else {
            if (wordX) x = *wordX;
            if (wordY) y = *wordY;
        }
        positioned = true;
        (void)motion;
        moves.push_back(ResolvedMove{x, y, rapid, !rapid && s > 0.0, s});
    }
    return moves;
}

cam::Toolpath rasterToolpath(std::shared_ptr<cam::DitheredRaster> raster, OperationParams params,
                             units::Micron step, bool modulated)
{
    cam::Toolpath tp;
    tp.settings.push_back(params);
    cam::RasterSeg seg;
    seg.source = std::move(raster);
    seg.origin = {0, 0};
    seg.stepX = step;
    seg.stepY = step;
    seg.modulated = modulated;
    seg.method = ScanMethod::HorizontalBidirectional;
    cam::SegmentRecord rec;
    rec.geom = seg;
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);
    return tp;
}

} // namespace

// ZERO DRIFT, AFTER TEN THOUSAND DELTAS.
//
// The reason a G91 scanline is safe at all: the delta is computed from the
// QUANTIZED target in whole micrometres, not from a floating-point running
// position. Summing every delta the compiler emitted therefore has to land
// on exactly the absolute coordinate RasterScan asked for -- 0 µm of error,
// not "within a tolerance" -- for all 10,000 pixels of the row.
BOOST_AUTO_TEST_CASE(relative_raster_deltas_never_drift)
{
    constexpr int kPixels = 10000;
    // Every pixel its own intensity run, so the row emits one line per pixel
    // and the deltas are as numerous as they can be.
    std::vector<std::uint8_t> pixels(kPixels);
    for (int i = 0; i < kPixels; ++i)
        pixels[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(1 + (i % 255));

    OperationParams params;
    params.speedMmPerSec = 100.0;
    params.power01 = 1.0;
    params.minPower01 = 0.0;
    params.powerMode = PowerMode::Constant;

    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->pixels = pixels;
    raster->width = kPixels;
    raster->height = 1;
    // 100 µm per pixel: a step whose millimetre value (0.1) is not
    // representable in binary floating point, which is where a naive
    // accumulator would start losing micrometres.
    const cam::Toolpath tp = rasterToolpath(raster, params, 100, /*modulated=*/true);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray gcode = drain(*result.job);

    bool sawRelative = false, endsAbsolute = false;
    int lineCount = 0;
    const std::vector<ResolvedMove> moves = resolve(gcode, sawRelative, endsAbsolute, lineCount);
    BOOST_TEST(sawRelative);   // the scanline really was sent as deltas
    BOOST_TEST(endsAbsolute);  // and G90 was restored

    // What the traversal itself says the head should visit, in device µm
    // (identityProfile makes work space and device space the same).
    std::vector<geometry::PointUm> expected;
    cam::RasterScanParams scan;
    scan.origin = {0, 0};
    scan.stepX = 100;
    scan.stepY = 100;
    scan.method = ScanMethod::HorizontalBidirectional;
    BOOST_REQUIRE(cam::scanRaster(*raster, scan, [&](const cam::RasterSample& s) {
        expected.push_back(s.pos);
    }));

    BOOST_REQUIRE(expected.size() == moves.size());
    std::int64_t worstError = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const std::int64_t dx = moves[i].xUm - expected[i].x;
        const std::int64_t dy = moves[i].yUm - expected[i].y;
        worstError = std::max(worstError, dx < 0 ? -dx : dx);
        worstError = std::max(worstError, dy < 0 ? -dy : dy);
    }
    BOOST_TEST(worstError == 0);
    // And the last pixel of a 1000 mm row is where it should be, not a
    // rounding error short of it.
    BOOST_TEST(moves.back().xUm == expected.back().x);
}

// THE LINE LENGTH *IS* THE ENGRAVING SPEED.
//
// 115200 baud is ~11.5 kB/s, so at 0.1 mm per pixel every byte per line
// costs about 1 mm/s of achievable speed. The old fixed-decimal absolute
// form was ~33 bytes a pixel -- a ceiling near 30 mm/s on a job asked to
// run at 100-300. This pins the compact form at the budget the P1.1
// architecture note set: an average of 12 bytes or less per line.
BOOST_AUTO_TEST_CASE(a_grayscale_scanline_averages_under_twelve_bytes_per_line)
{
    constexpr int kPixels = 4000;
    std::vector<std::uint8_t> pixels(kPixels);
    for (int i = 0; i < kPixels; ++i)
        pixels[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(1 + (i % 255));

    OperationParams params;
    params.speedMmPerSec = 100.0;
    params.power01 = 1.0;
    params.powerMode = PowerMode::Dynamic;

    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->pixels = pixels;
    raster->width = kPixels;
    raster->height = 1;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(
        rasterToolpath(raster, params, 100, /*modulated=*/true), identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray gcode = drain(*result.job);

    const int lines = static_cast<int>(gcode.count('\n'));
    BOOST_REQUIRE(lines > kPixels); // one per pixel plus the preamble
    const double bytesPerLine = static_cast<double>(gcode.size()) / lines;
    BOOST_TEST(bytesPerLine <= 12.0);
}

// COMPILING IS NOT RASTERIZING ANY MORE (§C.6).
//
// 2000 x 2000 pixels is 4 million, and the old compiler turned every one of
// them into a QByteArray inside compile() -- hundreds of megabytes and
// seconds of CPU before the first byte could go out. compile() now walks
// the SEGMENTS and nothing else, so it returns immediately whatever the
// image is; the bound below is two orders of magnitude above what that
// costs and still far under what materializing the job would.
BOOST_AUTO_TEST_CASE(compiling_a_four_megapixel_raster_is_immediate)
{
    constexpr int kSize = 2000;
    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->pixels.assign(static_cast<std::size_t>(kSize) * kSize, 255);
    raster->width = kSize;
    raster->height = kSize;

    OperationParams params;
    params.speedMmPerSec = 100.0;
    params.power01 = 1.0;
    params.powerMode = PowerMode::Dynamic;
    const cam::Toolpath tp = rasterToolpath(raster, params, 100, /*modulated=*/false);

    GrblCompiler compiler;
    QElapsedTimer timer;
    timer.start();
    const CompileResult result = compiler.compile(tp, identityProfile());
    const qint64 compileMs = timer.elapsed();
    BOOST_REQUIRE(result.ok());
    BOOST_TEST(compileMs < 250);

    // The stream cannot say how many lines it will produce -- it has not
    // looked -- and answers with a fraction instead.
    BOOST_TEST(result.job->stream->totalHint() == -1);
    BOOST_TEST(result.job->stream->progressFraction() >= 0.0);
    BOOST_TEST(result.job->stream->progressFraction() < 0.5);

    // And pulling a handful of lines is still immediate: the first scanline
    // is reached without touching the other 1999.
    timer.restart();
    for (int i = 0; i < 32 && result.job->stream->hasNext(); ++i)
        (void)result.job->stream->next();
    BOOST_TEST(timer.elapsed() < 250);
}

// The modal state a raster leaves behind is the one every later line is
// read against -- the next segment's, the epilogue's, and (after a job)
// whatever the operator types into the console. G91 must never outlive the
// scanline that needed it, and the beam must be off at the end.
BOOST_AUTO_TEST_CASE(a_raster_restores_absolute_mode_and_leaves_the_beam_off)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    auto raster = std::make_shared<cam::DitheredRaster>();
    raster->pixels = {0, 255, 255, 0, 255, 0, 255, 255};
    raster->width = 4;
    raster->height = 2;

    // A cut AFTER the raster, so the absolute coordinates that follow it are
    // exercised rather than assumed.
    cam::Toolpath tp = rasterToolpath(raster, params, 1000, /*modulated=*/false);
    cam::SegmentRecord cut;
    cut.geom = cam::LineSeg{{50000, 50000}, {60000, 50000}};
    cut.settings = cam::SettingsIndex{0};
    tp.segments.push_back(cut);

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, identityProfile());
    BOOST_REQUIRE(result.ok());
    const QByteArray gcode = drain(*result.job);

    bool sawRelative = false, endsAbsolute = false;
    int lineCount = 0;
    const std::vector<ResolvedMove> moves = resolve(gcode, sawRelative, endsAbsolute, lineCount);
    BOOST_TEST(sawRelative);
    BOOST_TEST(endsAbsolute);
    BOOST_TEST(gcode.endsWith("M5\n"));
    BOOST_TEST(gcode.count("G91") == 1);
    BOOST_TEST(gcode.count("G90") == 2); // the preamble's, and the one that closes the raster

    // The cut after the raster lands where the toolpath put it, which is
    // only true if G90 really was restored before it.
    BOOST_REQUIRE(moves.size() >= 2u);
    BOOST_TEST(moves.back().xUm == 60000);
    BOOST_TEST(moves.back().yUm == 50000);
    BOOST_TEST(moves.back().cut);
}

// Pure vector jobs have no raster to expand: totalHint() must remain the
// exact emitted line count so GrblSession keeps its planner-adjusted (Bf:)
// progress and starvation diagnostics.
BOOST_AUTO_TEST_CASE(vector_only_jobs_report_exact_total_hint_and_honest_progress_fraction)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.powerMode = PowerMode::Constant;

    GrblCompiler compiler;
    const CompileResult result = compiler.compile(twoLineToolpath(params), identityProfile());
    BOOST_REQUIRE(result.ok());
    const int hint = result.job->stream->totalHint();
    BOOST_REQUIRE(hint > 0);

    int emitted = 0;
    while (result.job->stream->hasNext()) {
        // Never report 1.0 while lines are still waiting to be pulled.
        BOOST_TEST(result.job->stream->progressFraction() < 1.0);
        (void)result.job->stream->next();
        ++emitted;
    }
    BOOST_TEST(emitted == hint);
    BOOST_TEST(result.job->stream->progressFraction() == 1.0);
}

// Fractional $30 below 100 uses 4-decimal S words; rounding must never push
// S above $30 (which CommandGuard blocks as PowerExceedsLimit) and identical
// formatted values must not be re-emitted redundantly.
BOOST_AUTO_TEST_CASE(fractional_low_spindle_scale_never_rounds_above_limit_or_repeats_s)
{
    MachineProfile profile = identityProfile();
    profile.controllerSettings.maxSpindleSpeed.value = 12.34566;
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Manual;

    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 1.0;
    params.powerMode = PowerMode::Constant;

    cam::Toolpath tp = twoLineToolpath(params);
    GrblCompiler compiler;
    const CompileResult result = compiler.compile(tp, profile);
    BOOST_REQUIRE(result.ok());
    const QByteArray gcode = drain(*result.job);

    BOOST_TEST(gcode.contains("S12.3456"));
    BOOST_TEST(!gcode.contains("S12.3457"));
}

// Zero-length cuts and all-blank rasters must not turn on the spindle or air
// assist only to emit no motion, and $H must re-state the motion word on the
// next move.
BOOST_AUTO_TEST_CASE(zero_length_cut_blank_raster_and_post_home_motion_stay_clean)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;
    params.power01 = 0.5;
    params.airAssist = true;
    params.powerMode = PowerMode::Constant;

    // 1. Zero-length cut emits neither M3S0 nor a bare S word.
    {
        cam::Toolpath tp;
        tp.settings.push_back(params);
        cam::SegmentRecord seg;
        seg.geom = cam::LineSeg{{5000, 5000}, {5000, 5000}};
        seg.settings = cam::SettingsIndex{0};
        tp.segments.push_back(seg);

        GrblCompiler compiler;
        const CompileResult result = compiler.compile(tp, identityProfile());
        BOOST_REQUIRE(result.ok());
        const QByteArray gcode = drain(*result.job);
        BOOST_TEST(!gcode.contains("M3"));
        BOOST_TEST(!gcode.contains("S500"));
    }

    // 2. Completely blank raster emits neither M8 nor M3S0.
    {
        auto blank = std::make_shared<cam::DitheredRaster>(
            cam::DitheredRaster{{0, 0, 0, 0}, 2, 2});
        cam::Toolpath tp = rasterToolpath(blank, params, 1000, /*modulated=*/false);

        GrblCompiler compiler;
        const CompileResult result = compiler.compile(tp, identityProfile());
        BOOST_REQUIRE(result.ok());
        const QByteArray gcode = drain(*result.job);
        BOOST_TEST(!gcode.contains("M3"));
        BOOST_TEST(!gcode.contains("M8"));
        BOOST_TEST(!gcode.contains("G91"));
    }

    // 3. First travel after $H explicitly re-states G0 even if G0 was modal before $H.
    {
        cam::Toolpath tp;
        cam::SegmentRecord t1;
        t1.geom = cam::TravelSeg{{0, 0}, {5000, 0}};
        tp.segments.push_back(t1);
        cam::SegmentRecord home;
        home.geom = cam::ControlOp{cam::ControlOp::Home, {}, 0.0};
        tp.segments.push_back(home);
        cam::SegmentRecord t2;
        t2.geom = cam::TravelSeg{{10000, 10000}, {10000, 10000}};
        tp.segments.push_back(t2);

        GrblCompiler compiler;
        const CompileResult result = compiler.compile(tp, identityProfile());
        BOOST_REQUIRE(result.ok());
        const QByteArray gcode = drain(*result.job);
        BOOST_TEST(gcode.contains("$H\nG0X10Y10\n"));
    }

    // 4. Null toolpath pointer is refused with an error message (not silently
    // indistinguishable from cancellation).
    {
        GrblCompiler compiler;
        const CompileResult result =
            compiler.compile(std::shared_ptr<const cam::Toolpath>{}, identityProfile());
        BOOST_TEST(!result.ok());
        BOOST_TEST(!result.errorMessage.isEmpty());
    }
}
