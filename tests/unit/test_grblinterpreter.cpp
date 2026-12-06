#define BOOST_TEST_MODULE grbl_interpreter
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblCommandInterpreter.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <optional>

// COUNTING HEAP ALLOCATIONS, so "interpret() allocates nothing on a normal
// line" can be a test instead of a claim (§P2's DoD). Qt's containers call
// ::malloc directly (QArrayData::allocate) rather than going through
// operator new, so the allocator itself is where the count has to be taken;
// glibc exposes __libc_malloc for exactly this kind of interposition, and
// an executable that defines malloc has it used by the shared libraries it
// links -- which is what reaches QString and QByteArray inside libQt6Core.
//
// Only glibc. Elsewhere the case below reports itself skipped and asserts
// nothing, the same way test_grblemulator skips without python3: the
// property is worth pinning where it can be, not worth a second
// platform-specific allocator shim.
#if defined(__has_feature)
#define HAZOR_HAS_SANITIZER \
    (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer) \
     || __has_feature(memory_sanitizer))
#else
#define HAZOR_HAS_SANITIZER 0
#endif

#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) \
    && !HAZOR_HAS_SANITIZER
#define HAZOR_CAN_COUNT_ALLOCATIONS 1

namespace {
// Constant-initialised atomic: malloc runs long before dynamic initialisation
// does, and atomic relaxed increments keep the counter race-free and opaque to
// compiler CSE across interpret().
std::atomic<unsigned long> g_allocations{0};
} // namespace

extern "C" void* __libc_malloc(std::size_t);
extern "C" void* __libc_calloc(std::size_t, std::size_t);
extern "C" void* __libc_realloc(void*, std::size_t);

extern "C" void* malloc(std::size_t size)
{
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    return __libc_malloc(size);
}

extern "C" void* calloc(std::size_t count, std::size_t size)
{
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    return __libc_calloc(count, size);
}

extern "C" void* realloc(void* pointer, std::size_t size)
{
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    return __libc_realloc(pointer, size);
}
#endif

// THE GRBL DECODER (docs/SAFETY-LAYER.md §3): text in, CommandIntent out.
//
// No guard, no session, no rules -- what is pinned here is only whether a
// line is READ the way grbl's own parser would read it, because every rule
// downstream judges this struct and nothing else. The decoder is written by
// hand rather than ported (only the R-form centre math, the gc_init
// defaults, the program-end restore set and LINE_BUFFER_SIZE come from
// grbl's gcode.c), so divergence from the firmware is the risk this file
// covers from the inside and test_safety_oracle.cpp covers from the
// outside, against the real thing.
//
// The two claims worth stating up front, because the rest follows them:
//   - MODAL. A line's meaning depends on every line before it, so the
//     fixtures below interpret sequences, not single lines.
//   - interpret() IS PURE. The modal consequences land only on commit(),
//     because a line the guard refuses is never sent and must not change
//     how the next one reads.

using machine::safety::CommandIntent;
using machine::safety::MotionIntent;
using machine::safety::TrackedPosition;
using Kind = machine::safety::CommandIntent::Kind;

namespace {

TrackedPosition nowhere()
{
    return {};
}

TrackedPosition at(double x, double y, std::optional<double> z = std::nullopt)
{
    TrackedPosition position;
    position.x = x;
    position.y = y;
    position.z = z;
    return position;
}

TrackedPosition atWithOffset(double x, double y, double offsetX, double offsetY)
{
    TrackedPosition position = at(x, y);
    position.offsetX = offsetX;
    position.offsetY = offsetY;
    return position;
}

// One line, interpreted AND committed: the shorthand for "this line went
// out", which is what a sequence of earlier lines always means.
CommandIntent run(GrblCommandInterpreter& interpreter, const char* line,
                  const TrackedPosition& position = {})
{
    const CommandIntent intent = interpreter.interpret(QByteArray(line), position);
    interpreter.commit();
    return intent;
}

bool near(double a, double b, double tolerance = 1e-9)
{
    return std::abs(a - b) <= tolerance;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// The modal state: what a line inherits.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_power_on_state_is_grbls_own_so_a_bare_axis_word_is_a_rapid)
{
    GrblCommandInterpreter interpreter;
    // grbl boots G0 G17 G21 G90 G94 G54 M5 S0: a line with nothing but axis
    // words is a RAPID in absolute millimetres, which is also the most
    // dangerous reading and therefore the one that must not be guessed.
    const CommandIntent intent = run(interpreter, "X10 Y20", at(0.0, 0.0));

    BOOST_REQUIRE(intent.kind == Kind::Motion);
    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST((intent.motion->kind == MotionIntent::Kind::Rapid));
    BOOST_TEST(!intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 10.0));
    BOOST_TEST(near(*intent.motion->target.y, 20.0));
    BOOST_TEST(!intent.motion->target.z.has_value()); // an axis not named stays unset, not zero
}

BOOST_AUTO_TEST_CASE(a_motion_mode_persists_into_the_lines_after_it)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G1 X10 F600", at(0.0, 0.0));
    const CommandIntent intent = run(interpreter, "X20", at(10.0, 0.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST((intent.motion->kind == MotionIntent::Kind::Linear));
}

BOOST_AUTO_TEST_CASE(relative_mode_resolves_against_the_position_it_is_handed)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G91");
    const CommandIntent intent = run(interpreter, "G1 X10 Y-5 F600", at(30.0, 40.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 40.0));
    BOOST_TEST(near(*intent.motion->target.y, 35.0));
}

// Nothing on the wire says where a relative move ends if nobody knows
// where it starts. That is a finding, not a default of zero.
BOOST_AUTO_TEST_CASE(a_relative_move_from_an_unknown_position_is_unresolved)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G91");
    const CommandIntent intent = run(interpreter, "G1 X10 F600", nowhere());

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(intent.motion->targetUnresolved);
    BOOST_TEST(intent.motion->relative);
}

BOOST_AUTO_TEST_CASE(inches_scale_every_length_word_and_the_switch_is_flagged_once)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent switched = run(interpreter, "G20");
    BOOST_TEST(switched.changesUnits);

    const CommandIntent moved = run(interpreter, "G1 X1 F10", at(0.0, 0.0));
    BOOST_REQUIRE(moved.motion.has_value());
    BOOST_TEST(near(*moved.motion->target.x, 25.4));
    BOOST_TEST(near(*moved.feedMmPerMin, 254.0));
    // Only the line that CHANGED the unit says so; the ones that merely
    // inherit it would otherwise warn on every line of an inch job.
    BOOST_TEST(!moved.changesUnits);

    const CommandIntent again = run(interpreter, "G20");
    BOOST_TEST(!again.changesUnits);
}

// ─────────────────────────────────────────────────────────────────────
// interpret() vs commit(). The whole reason the two are separate: a line
// the guard refuses is never sent, so it must not change how the next one
// is read. A refused "G91" that still switched the parser to relative
// would make the next absolute move a relative one -- the guard would
// then be checking a destination the machine is not going to.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_line_that_is_not_committed_leaves_the_modal_state_alone)
{
    GrblCommandInterpreter interpreter;
    interpreter.interpret(QByteArray("G91"), nowhere()); // interpreted, never committed

    const CommandIntent intent = interpreter.interpret(QByteArray("G1 X10 F600"), at(30.0, 0.0));
    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(!intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 10.0)); // absolute 10, not 30 + 10
}

BOOST_AUTO_TEST_CASE(committing_it_applies_it)
{
    GrblCommandInterpreter interpreter;
    interpreter.interpret(QByteArray("G91"), nowhere());
    interpreter.commit();

    const CommandIntent intent = interpreter.interpret(QByteArray("G1 X10 F600"), at(30.0, 0.0));
    BOOST_TEST(near(*intent.motion->target.x, 40.0));
}

// The same property for the beam, which is the one that would hurt: an
// "M3 S800" the guard refused must not leave the interpreter believing the
// beam is on at 800, or every later rapid is judged against a beam state
// the machine never entered.
BOOST_AUTO_TEST_CASE(a_refused_beam_command_does_not_arm_the_tracked_beam)
{
    GrblCommandInterpreter interpreter;
    interpreter.interpret(QByteArray("M3 S800"), nowhere()); // refused: not committed

    const CommandIntent intent = interpreter.interpret(QByteArray("G0 X10"), at(0.0, 0.0));
    BOOST_REQUIRE(intent.beamAfter.has_value());
    BOOST_TEST(!intent.beamAfter->armed());
}

BOOST_AUTO_TEST_CASE(a_clone_carries_the_modal_state_and_then_diverges_from_it)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G91");

    const auto clone = interpreter.clone();
    const CommandIntent onClone = clone->interpret(QByteArray("G1 X10 F600"), at(30.0, 0.0));
    BOOST_TEST(onClone.motion->relative); // the clone inherited G91
    clone->interpret(QByteArray("G90"), nowhere());
    clone->commit();

    // The original is untouched by what the copy committed -- which is what
    // makes an all-or-nothing batch judgeable on a scratch copy.
    const CommandIntent onOriginal = interpreter.interpret(QByteArray("G1 X10 F600"), at(30.0, 0.0));
    BOOST_TEST(onOriginal.motion->relative);
}

// ─────────────────────────────────────────────────────────────────────
// The beam. grbl's spindle state and its S word are modal and survive
// more than one would expect, which is exactly why the guard tracks them
// rather than reading each line in isolation.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_modal_power_survives_m5_so_a_bare_m3_fires_at_the_old_power)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "M3 S500");
    run(interpreter, "M5");

    // grbl's gc_state keeps S across M5. This is the firmware behaviour
    // GrblCompiler's "M3 S0" exists for, and the one a bare "M3" typed into
    // the console runs into.
    const CommandIntent intent = run(interpreter, "M3");
    BOOST_REQUIRE(intent.beamAfter.has_value());
    BOOST_TEST(intent.beamAfter->armed());
    BOOST_TEST(near(intent.beamAfter->level, 500.0));
    BOOST_TEST(intent.beamChanged);
}

BOOST_AUTO_TEST_CASE(a_power_word_alone_relevels_the_beam_without_switching_it)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "M3 S100");
    const CommandIntent intent = run(interpreter, "S900");

    BOOST_TEST((intent.kind == Kind::BeamControl));
    BOOST_TEST(intent.beamChanged);
    BOOST_TEST(near(intent.beamAfter->level, 900.0));
    BOOST_TEST(intent.beamAfter->enabled);
}

// Every G-code line reports the beam state it leaves behind, whether or not
// it mentions the spindle: "will the beam be on while the head crosses the
// material" is not answerable from the words on one line.
BOOST_AUTO_TEST_CASE(a_line_that_never_mentions_the_spindle_still_reports_the_beam)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "M4 S300");
    const CommandIntent intent = run(interpreter, "G0 X10", at(0.0, 0.0));

    BOOST_REQUIRE(intent.beamAfter.has_value());
    BOOST_TEST(intent.beamAfter->armed());
    BOOST_TEST(!intent.beamChanged); // it did not change it, it inherited it
}

BOOST_AUTO_TEST_CASE(a_reported_output_corrects_the_tracked_beam_upwards_only)
{
    GrblCommandInterpreter interpreter;
    // The controller says it is burning at 300 while this interpreter
    // believes the beam is dark: a "beam on" line it never saw.
    interpreter.syncBeam({true, 300.0});
    CommandIntent intent = interpreter.interpret(QByteArray("G0 X10"), at(0.0, 0.0));
    BOOST_TEST(intent.beamAfter->armed());
    BOOST_TEST(near(intent.beamAfter->level, 300.0));

    // A report of zero says nothing about the parser's modal S (grbl keeps
    // it across M5), so it must not clear it -- the next bare M3 would fire
    // at 300 and a guard that had forgotten would allow it.
    interpreter.syncBeam({false, 0.0});
    intent = interpreter.interpret(QByteArray("G0 X10"), at(0.0, 0.0));
    BOOST_TEST(intent.beamAfter->armed());
    BOOST_TEST(near(intent.beamAfter->level, 300.0));
}

BOOST_AUTO_TEST_CASE(program_end_restores_the_state_grbl_restores)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G91 M3 S500");
    run(interpreter, "M2");

    // grbl's gc_execute_line restores G1 G17 G90 G94 G54 M5 M9 at a program
    // end: absolute, a linear motion mode, beam off.
    const CommandIntent intent = run(interpreter, "X10", at(30.0, 0.0));
    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(!intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 10.0));
    BOOST_TEST((intent.motion->kind == MotionIntent::Kind::Linear)); // G1, not the boot G0
    BOOST_TEST(!intent.beamAfter->armed());
}

// What program end does NOT restore: the unit. G20/G21 is absent from
// grbl's restore list, so an inch program that ends with M2 leaves the
// parser in inches -- and a guard that assumed millimetres would judge
// every later coordinate at 1/25.4 of what the machine will do with it.
BOOST_AUTO_TEST_CASE(program_end_leaves_the_unit_where_it_was)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G20");
    run(interpreter, "M30");

    const CommandIntent intent = run(interpreter, "X1", at(0.0, 0.0));
    BOOST_TEST(near(*intent.motion->target.x, 25.4));
}

// ─────────────────────────────────────────────────────────────────────
// Feed.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_feed_word_with_no_motion_is_still_the_rate_later_moves_run_at)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "F3000");

    BOOST_TEST((intent.kind == Kind::ModalOnly));
    BOOST_REQUIRE(intent.feedMmPerMin.has_value());
    BOOST_TEST(near(*intent.feedMmPerMin, 3000.0));
}

BOOST_AUTO_TEST_CASE(inverse_time_mode_makes_the_feed_word_uncheckable)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G93");
    const CommandIntent intent = run(interpreter, "G1 X10 F2", at(0.0, 0.0));

    // F is "one over minutes for this move" now, not a speed: there is no
    // number here to compare with the machine's maximum.
    BOOST_TEST(intent.feedUnverifiable);
    BOOST_TEST(!intent.feedMmPerMin.has_value());

    run(interpreter, "G94");
    const CommandIntent back = run(interpreter, "G1 X20 F600", at(10.0, 0.0));
    BOOST_TEST(!back.feedUnverifiable);
    BOOST_TEST(near(*back.feedMmPerMin, 600.0));
}

// ─────────────────────────────────────────────────────────────────────
// Arcs. The one place the path strays from the straight line between its
// ends, so the extent -- not the end point -- is what bounds the move.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(an_arc_bounds_the_bulge_its_sweep_actually_reaches)
{
    GrblCommandInterpreter interpreter;
    // A half circle from (10,0) to (-10,0) counter-clockwise about the
    // origin: both ends sit on y = 0, and the path goes up to y = 10.
    const CommandIntent intent =
        run(interpreter, "G3 X-10 Y0 I-10 J0 F600", at(10.0, 0.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST((intent.motion->kind == MotionIntent::Kind::Arc));
    BOOST_REQUIRE(intent.motion->extent.has_value());
    BOOST_TEST(near(intent.motion->extent->maxY, 10.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->minY, 0.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->minX, -10.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->maxX, 10.0, 1e-6));
}

BOOST_AUTO_TEST_CASE(the_direction_of_travel_decides_which_side_the_arc_bulges_to)
{
    GrblCommandInterpreter interpreter;
    // The R form: a half circle from (0,0) to (10,0). The same words and
    // the same radius, differing only in the direction of travel, describe
    // opposite halves of the same circle -- clockwise through (5,5),
    // counter-clockwise through (5,-5). grbl's own centre math (gcode.c)
    // is what picks between them, and the extent is where that choice
    // becomes visible.
    const CommandIntent cw = run(interpreter, "G2 X10 Y0 R5 F600", at(0.0, 0.0));
    BOOST_REQUIRE(cw.motion->extent.has_value());
    BOOST_TEST(near(cw.motion->extent->maxY, 5.0, 1e-6));
    BOOST_TEST(near(cw.motion->extent->minY, 0.0, 1e-6));

    const CommandIntent ccw = run(interpreter, "G3 X10 Y0 R5 F600", at(0.0, 0.0));
    BOOST_REQUIRE(ccw.motion->extent.has_value());
    BOOST_TEST(near(ccw.motion->extent->minY, -5.0, 1e-6));
    BOOST_TEST(near(ccw.motion->extent->maxY, 0.0, 1e-6));
}

BOOST_AUTO_TEST_CASE(an_arc_whose_start_is_unknown_cannot_be_bounded_and_says_so)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G2 X10 Y10 I5 J0 F600", nowhere());

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(intent.motion->targetUnresolved);
}

BOOST_AUTO_TEST_CASE(an_arc_outside_the_xy_plane_is_not_bounded_by_its_xy_box)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G18"); // ZX plane: the XY extent is not what bounds this
    const CommandIntent intent = run(interpreter, "G2 X10 Z10 I5 K0 F600", at(0.0, 0.0, 0.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(intent.motion->targetUnresolved);
}

BOOST_AUTO_TEST_CASE(an_arc_whose_radius_cannot_reach_its_end_point_is_malformed)
{
    GrblCommandInterpreter interpreter;
    // 1 mm of radius over a 20 mm chord: grbl answers error:33.
    const CommandIntent intent = run(interpreter, "G2 X20 Y0 R1 F600", at(0.0, 0.0));

    BOOST_TEST((intent.kind == Kind::Malformed));
    BOOST_TEST(!intent.error.isEmpty());
}

// An arc with offsets and NO axis words is a FULL CIRCLE, not an inert
// line: the head sweeps the whole circle and comes back to where it
// started. Read as "nothing moved" -- which it was, until the firmware
// said otherwise (test_safety_oracle.cpp) -- a circle of any radius would
// reach the machine unchecked.
BOOST_AUTO_TEST_CASE(an_arc_with_offsets_but_no_axis_words_is_a_full_circle)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G2 I20 J0 F2000", at(100.0, 100.0));

    BOOST_REQUIRE(intent.kind == Kind::Motion);
    BOOST_TEST((intent.motion->kind == MotionIntent::Kind::Arc));
    BOOST_REQUIRE(intent.motion->extent.has_value());
    // The circle about (120,100) with a radius of 20, all four extremes.
    BOOST_TEST(near(intent.motion->extent->minX, 100.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->maxX, 140.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->minY, 80.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->maxY, 120.0, 1e-6));
    // It names no axis, so it ends where it began.
    BOOST_TEST(!intent.motion->target.x.has_value());
}

// A motion mode on its own is still just a modal word: no offsets, no axis
// words, nothing to sweep.
BOOST_AUTO_TEST_CASE(an_arc_mode_with_no_words_at_all_moves_nothing)
{
    GrblCommandInterpreter interpreter;
    BOOST_TEST((run(interpreter, "G2", at(100.0, 100.0)).kind == Kind::ModalOnly));
}

BOOST_AUTO_TEST_CASE(an_arc_with_neither_offsets_nor_a_radius_is_malformed)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G2 X10 Y10 F600", at(0.0, 0.0));
    BOOST_TEST((intent.kind == Kind::Malformed));
}

// IJ are incremental from the start point whatever the distance mode says
// -- a G91 arc whose offsets were read as absolute puts the centre
// somewhere else entirely, and the extent with it.
BOOST_AUTO_TEST_CASE(arc_offsets_stay_incremental_in_relative_mode)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G91");
    // From (10,10), a quarter circle clockwise about (10,0): I0 J-10 is
    // the centre offset, X10 Y-10 the relative end point. Read as
    // ABSOLUTE, those offsets would put the centre at (0,-10) and the
    // extent nowhere near the box below.
    const CommandIntent intent = run(interpreter, "G2 X10 Y-10 I0 J-10 F600", at(10.0, 10.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(!intent.motion->targetUnresolved);
    BOOST_REQUIRE(intent.motion->extent.has_value());
    BOOST_TEST(near(*intent.motion->target.x, 20.0, 1e-6));
    BOOST_TEST(near(*intent.motion->target.y, 0.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->minX, 10.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->maxX, 20.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->minY, 0.0, 1e-6));
    BOOST_TEST(near(intent.motion->extent->maxY, 10.0, 1e-6));
}

// ─────────────────────────────────────────────────────────────────────
// The frames: G53 (machine coordinates) and the offsets that move the
// zero every other coordinate is measured from.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_machine_coordinate_move_is_resolved_through_the_work_offset)
{
    GrblCommandInterpreter interpreter;
    // machine = commanded + offset, so a G53 X10 on a frame offset by 5
    // commands 5 in the frame everything else is judged in.
    const CommandIntent intent =
        run(interpreter, "G53 G0 X10 Y10", atWithOffset(0.0, 0.0, 5.0, 2.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(!intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 5.0));
    BOOST_TEST(near(*intent.motion->target.y, 8.0));
}

BOOST_AUTO_TEST_CASE(a_machine_coordinate_move_without_a_known_offset_is_unresolved)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G53 G0 X10 Y10", at(0.0, 0.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(intent.motion->targetUnresolved);
    BOOST_TEST(!intent.motion->relative); // not a relative move: an unknown FRAME
}

BOOST_AUTO_TEST_CASE(g53_applies_to_that_line_only)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G53 G0 X10", atWithOffset(0.0, 0.0, 5.0, 0.0));
    const CommandIntent intent = run(interpreter, "G0 X10", atWithOffset(5.0, 0.0, 5.0, 0.0));

    BOOST_TEST(near(*intent.motion->target.x, 10.0)); // the work frame again
}

BOOST_AUTO_TEST_CASE(setting_a_work_offset_is_a_frame_change_not_a_move)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent g92 = run(interpreter, "G92 X0 Y0", at(37.0, 12.0));
    BOOST_TEST((g92.kind == Kind::WorkFrameChange));
    BOOST_TEST(g92.invalidatesPosition); // the axis words were an offset, not a destination
    BOOST_TEST(!g92.motion.has_value());

    BOOST_TEST((run(interpreter, "G92.1").kind == Kind::WorkFrameChange));
    BOOST_TEST((run(interpreter, "G10 L2 P1 X0 Y0").kind == Kind::WorkFrameChange));
}

BOOST_AUTO_TEST_CASE(a_move_to_a_stored_position_says_the_destination_is_not_on_the_wire)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G28", at(10.0, 10.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(intent.motion->continuesToStoredPosition);
    BOOST_TEST(intent.invalidatesPosition);

    // G28.1 STORES the position instead: nothing moves.
    const CommandIntent store = run(interpreter, "G28.1", at(10.0, 10.0));
    BOOST_TEST((store.kind != Kind::Motion));
}

// The intermediate point of a G28 IS on the wire and IS checkable, even
// though where the move ends afterwards is not.
BOOST_AUTO_TEST_CASE(the_intermediate_point_of_a_stored_position_move_is_still_resolved)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G28 X50 Y60", at(10.0, 10.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(near(*intent.motion->target.x, 50.0));
    BOOST_TEST(near(*intent.motion->target.y, 60.0));
    BOOST_TEST(intent.motion->continuesToStoredPosition);
}

// ─────────────────────────────────────────────────────────────────────
// Dwell.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_dwell_is_seconds_on_the_wire_and_milliseconds_in_the_intent)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G4 P0.25");

    BOOST_TEST((intent.kind == Kind::Dwell));
    BOOST_REQUIRE(intent.dwellMs.has_value());
    BOOST_TEST(near(*intent.dwellMs, 250.0));
}

BOOST_AUTO_TEST_CASE(a_dwell_carries_the_beam_state_it_will_be_held_at)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "M3 S400 G4 P2");

    BOOST_TEST((intent.kind == Kind::Dwell));
    BOOST_TEST(intent.beamAfter->armed());
    BOOST_TEST(near(*intent.dwellMs, 2000.0));
}

BOOST_AUTO_TEST_CASE(a_dwell_with_axis_words_or_without_a_time_is_malformed)
{
    GrblCommandInterpreter interpreter;
    BOOST_TEST((interpreter.interpret(QByteArray("G4 P1 X10"), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("G4"), nowhere()).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("G4 P-1"), nowhere()).kind == Kind::Malformed));
}

// ─────────────────────────────────────────────────────────────────────
// Jogs. grbl's `$J=` is its own little language: it accepts a handful of
// modal words, applies them to that jog alone, and never touches the
// G-code parser's state.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_jog_is_a_move_of_its_own_kind_with_its_own_feed)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "$J=G91X10Y5F1000", at(20.0, 20.0));

    BOOST_REQUIRE(intent.kind == Kind::Motion);
    BOOST_TEST((intent.motion->kind == MotionIntent::Kind::Jog));
    BOOST_TEST(intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 30.0));
    BOOST_TEST(near(*intent.motion->target.y, 25.0));
    BOOST_TEST(near(*intent.feedMmPerMin, 1000.0));
}

BOOST_AUTO_TEST_CASE(a_jog_does_not_change_the_gcode_parsers_modal_state)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "$J=G91X10F1000", at(0.0, 0.0));

    // grbl documents this explicitly: a jog's G91 is for the jog only.
    const CommandIntent intent = run(interpreter, "G1 X10 F600", at(10.0, 0.0));
    BOOST_TEST(!intent.motion->relative);
    BOOST_TEST(near(*intent.motion->target.x, 10.0));
}

BOOST_AUTO_TEST_CASE(a_jog_in_machine_coordinates_needs_the_offset_too)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent unknown = run(interpreter, "$J=G53X10Y10F500", at(0.0, 0.0));
    BOOST_TEST(unknown.motion->targetUnresolved);

    const CommandIntent known = run(interpreter, "$J=G53X10Y10F500", atWithOffset(0.0, 0.0, 4.0, 1.0));
    BOOST_TEST(!known.motion->targetUnresolved);
    BOOST_TEST(near(*known.motion->target.x, 6.0));
    BOOST_TEST(near(*known.motion->target.y, 9.0));
}

BOOST_AUTO_TEST_CASE(a_jog_in_inches_scales_its_distance_and_its_feed)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "$J=G20G91X1F10", at(0.0, 0.0));

    BOOST_TEST(near(*intent.motion->target.x, 25.4));
    BOOST_TEST(near(*intent.feedMmPerMin, 254.0));
}

BOOST_AUTO_TEST_CASE(a_jog_grbl_itself_would_reject_is_malformed_rather_than_sent)
{
    GrblCommandInterpreter interpreter;
    // A jog takes G20/G21/G90/G91/G53, X/Y/Z and F -- nothing else. An S on
    // a jog is error:3 from the controller, mid-stream.
    BOOST_TEST((interpreter.interpret(QByteArray("$J=G91X10S500F100"), at(0.0, 0.0)).kind
               == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("$J=G91X10"), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("$J=F100"), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("$J=G91X10F0"), at(0.0, 0.0)).kind == Kind::Malformed));
}

// ─────────────────────────────────────────────────────────────────────
// The `$` commands.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(homing_is_its_own_kind_and_stops_the_dead_reckoning)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "$H", at(10.0, 10.0));

    BOOST_TEST((intent.kind == Kind::Home));
    BOOST_TEST(intent.invalidatesPosition);
    BOOST_TEST((run(interpreter, "$HX").kind == Kind::Home));
}

BOOST_AUTO_TEST_CASE(the_unlock_and_the_queries_are_recognised_for_what_they_are)
{
    GrblCommandInterpreter interpreter;
    BOOST_TEST((run(interpreter, "$X").kind == Kind::ClearAlarm));
    BOOST_TEST((run(interpreter, "$$").kind == Kind::Query));
    BOOST_TEST((run(interpreter, "$I").kind == Kind::Query));
    BOOST_TEST((run(interpreter, "$G").kind == Kind::Query));
    BOOST_TEST((run(interpreter, "$#").kind == Kind::Query));
}

BOOST_AUTO_TEST_CASE(a_setting_write_is_a_configuration_write_and_so_is_a_startup_line)
{
    GrblCommandInterpreter interpreter;
    BOOST_TEST((run(interpreter, "$30=1000").kind == Kind::ConfigurationWrite));
    BOOST_TEST((run(interpreter, "$110=5000.000").kind == Kind::ConfigurationWrite));
    // A startup line is G-code the controller runs on every boot: judged as
    // the configuration write it is, not as the motion it may contain.
    BOOST_TEST((run(interpreter, "$N0=G54G90").kind == Kind::ConfigurationWrite));
    BOOST_TEST((run(interpreter, "$RST=$").kind == Kind::ConfigurationWrite));
}

BOOST_AUTO_TEST_CASE(a_dollar_command_with_no_model_is_unrecognised_and_names_itself)
{
    GrblCommandInterpreter interpreter;
    // grblHAL answers dozens of these; none of them moves a gantry, which
    // is why the guard's default is to let them through -- but it has to
    // know it does not know.
    const CommandIntent intent = run(interpreter, "$SPINDLESTATE");
    BOOST_TEST((intent.kind == Kind::Unrecognized));
    BOOST_TEST(intent.unrecognizedWords.toStdString() == std::string("$SPINDLESTATE"));
}

// ─────────────────────────────────────────────────────────────────────
// The realtime channel. Never refused, but a reset still changes
// everything the guard believes.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_soft_reset_takes_the_modal_state_and_the_beam_with_it)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G91 G20 M3 S500");

    const CommandIntent reset = interpreter.interpretRealtime(QByteArray(1, static_cast<char>(0x18)));
    BOOST_TEST((reset.kind == Kind::Realtime));
    BOOST_TEST(reset.resetsController);
    BOOST_TEST(!reset.beamAfter->armed());

    // Back to the power-on state: absolute, millimetres, beam off.
    const CommandIntent after = interpreter.interpret(QByteArray("X10"), at(30.0, 0.0));
    BOOST_TEST(!after.motion->relative);
    BOOST_TEST(near(*after.motion->target.x, 10.0));
    BOOST_TEST(!after.beamAfter->armed());
}

BOOST_AUTO_TEST_CASE(a_jog_cancel_leaves_the_head_somewhere_nobody_knows)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent =
        interpreter.interpretRealtime(QByteArray(1, static_cast<char>(0x85)));

    BOOST_TEST(intent.invalidatesPosition);
    BOOST_TEST(!intent.resetsController);
}

BOOST_AUTO_TEST_CASE(the_hold_resume_and_status_bytes_change_nothing_tracked)
{
    GrblCommandInterpreter interpreter;
    for (const char byte : {'!', '~', '?'}) {
        const CommandIntent intent = interpreter.interpretRealtime(QByteArray(1, byte));
        BOOST_TEST((intent.kind == Kind::Realtime));
        BOOST_TEST(!intent.resetsController);
        BOOST_TEST(!intent.invalidatesPosition);
    }
}

// ─────────────────────────────────────────────────────────────────────
// How a line is read before it is parsed at all: grbl strips spaces and
// comments and upper-cases what is left, and measures its buffer against
// THAT.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(comments_spaces_and_case_are_stripped_the_way_grbl_strips_them)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent semicolon = run(interpreter, "g1 x10 f600 ; a comment", at(0.0, 0.0));
    BOOST_REQUIRE(semicolon.motion.has_value());
    BOOST_TEST(near(*semicolon.motion->target.x, 10.0));

    const CommandIntent paren = run(interpreter, "(set up) G1 (then) X20", at(10.0, 0.0));
    BOOST_TEST(near(*paren.motion->target.x, 20.0));

    BOOST_TEST((run(interpreter, "; just a comment").kind == Kind::Empty));
    BOOST_TEST((run(interpreter, "").kind == Kind::Empty));
    BOOST_TEST((run(interpreter, "%").kind == Kind::Empty)); // a program marker
}

BOOST_AUTO_TEST_CASE(a_line_longer_than_the_boards_buffer_is_refused_before_it_is_parsed)
{
    GrblCommandInterpreter grbl11(grbl11Dialect());
    // grbl 1.1's LINE_BUFFER_SIZE is 80 including the terminator. Past it
    // the board answers error:1 -- mid-job, that halts the run.
    QByteArray line("G1 F600");
    while (line.size() < 200) line += " X1.0000";

    const CommandIntent refused = grbl11.interpret(line, machine::safety::TrackedPosition{});
    BOOST_TEST((refused.kind == Kind::Malformed));
    BOOST_TEST(refused.error.toStdString().find("characters") != std::string::npos);

    // grblHAL's buffer is 258, and the same line fits.
    GrblCommandInterpreter grblhal(grblHalDialect());
    const CommandIntent accepted = grblhal.interpret(line, at(0.0, 0.0));
    BOOST_TEST((accepted.kind == Kind::Motion));
}

BOOST_AUTO_TEST_CASE(a_word_with_no_value_or_a_negative_power_is_malformed)
{
    GrblCommandInterpreter interpreter;
    BOOST_TEST((interpreter.interpret(QByteArray("G1 X Y10"), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("10 X20"), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("M3 S-5"), nowhere()).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("G1 X10 F-600"), at(0.0, 0.0)).kind == Kind::Malformed));
}

BOOST_AUTO_TEST_CASE(axis_words_with_motion_cancelled_are_malformed)
{
    GrblCommandInterpreter interpreter;
    run(interpreter, "G80");
    BOOST_TEST((interpreter.interpret(QByteArray("X10 Y10"), at(0.0, 0.0)).kind == Kind::Malformed));
}

// A word with no meaning here does not make the LINE meaningless: the move
// is still read and still checked, and the word is carried for the audit
// trail so the operator can see what was not understood.
BOOST_AUTO_TEST_CASE(an_unknown_word_is_reported_without_discarding_the_rest_of_the_line)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G1 X10 Y10 Q7 F600", at(0.0, 0.0));

    BOOST_REQUIRE(intent.kind == Kind::Motion);
    BOOST_TEST(near(*intent.motion->target.x, 10.0));
    BOOST_TEST(intent.unrecognizedWords.toStdString().find("Q7") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(the_inert_words_of_a_compiled_job_are_understood_as_inert)
{
    GrblCommandInterpreter interpreter;
    // A line number and a tool select change nothing physical, and a
    // coolant/air-assist M-code is not the laser.
    BOOST_TEST(run(interpreter, "N10 G1 X10 F600", at(0.0, 0.0)).unrecognizedWords.isEmpty());
    BOOST_TEST(run(interpreter, "M8").unrecognizedWords.isEmpty());
    BOOST_TEST(run(interpreter, "M9").unrecognizedWords.isEmpty());
    BOOST_TEST((run(interpreter, "G17").kind == Kind::ModalOnly));
    BOOST_TEST((run(interpreter, "G54").kind == Kind::ModalOnly));
    BOOST_TEST((run(interpreter, "M0").kind == Kind::ProgramControl));
}

// ─────────────────────────────────────────────────────────────────────
// Number parsing, after interpret() went zero-allocation (§P2): the
// compacted line lives in a stack buffer and the values are read with
// std::from_chars rather than copied into a QByteArray per word. The
// grammar grbl accepts is wider than from_chars's on one point -- a
// leading '+' -- so these pin every spelling of a number the old
// QByteArray::toDouble() path took.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(every_spelling_of_a_number_grbl_accepts_still_reads_the_same)
{
    GrblCommandInterpreter interpreter;

    // An explicit '+', which std::from_chars refuses on its own.
    const CommandIntent plus = run(interpreter, "G1 X+12.5 Y+0.25 F600", at(0.0, 0.0));
    BOOST_REQUIRE(plus.motion.has_value());
    BOOST_TEST(near(*plus.motion->target.x, 12.5));
    BOOST_TEST(near(*plus.motion->target.y, 0.25));

    const CommandIntent minus = run(interpreter, "G1 X-12.5 Y-0.25", at(0.0, 0.0));
    BOOST_TEST(near(*minus.motion->target.x, -12.5));
    BOOST_TEST(near(*minus.motion->target.y, -0.25));

    // No integer part, and no fractional part: both are valid fractional
    // constants, and a compiler that trims zeros produces them.
    const CommandIntent bare = run(interpreter, "G1 X.5 Y-.25 Z3.", at(0.0, 0.0));
    BOOST_TEST(near(*bare.motion->target.x, 0.5));
    BOOST_TEST(near(*bare.motion->target.y, -0.25));
    BOOST_TEST(near(*bare.motion->target.z, 3.0));

    // Leading zeros, and more decimals than any machine resolves.
    const CommandIntent padded = run(interpreter, "G1 X0007.1234567 Y000.0", at(0.0, 0.0));
    BOOST_TEST(near(*padded.motion->target.x, 7.1234567));
    BOOST_TEST(near(*padded.motion->target.y, 0.0));

    // A bare sign, or a lone decimal point, is still a word with no value.
    BOOST_TEST((interpreter.interpret(QByteArray("G1 X-"), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("G1 X."), at(0.0, 0.0)).kind == Kind::Malformed));
    BOOST_TEST((interpreter.interpret(QByteArray("G1 X+."), at(0.0, 0.0)).kind == Kind::Malformed));
}

// grbl has NO exponent notation: `E` is a word letter like any other, so
// "X1E5" is X1 followed by the unknown word E5. Pinned because switching to
// std::from_chars put a parser in the loop that DOES understand exponents,
// and the span handed to it must never reach as far as the `E`.
BOOST_AUTO_TEST_CASE(scientific_notation_is_two_words_not_one_number)
{
    GrblCommandInterpreter interpreter;
    const CommandIntent intent = run(interpreter, "G1 X1E5 F600", at(0.0, 0.0));

    BOOST_REQUIRE(intent.motion.has_value());
    BOOST_TEST(near(*intent.motion->target.x, 1.0));
    BOOST_TEST(intent.unrecognizedWords.toStdString().find("E5") != std::string::npos);
}

// A long line is still a LINE: its words are read out of a fixed stack
// buffer now, and the array that holds them is sized from that buffer
// rather than from a guess about how many words a line "should" have.
// grblHAL takes 257 characters, which is well over 16 words.
BOOST_AUTO_TEST_CASE(a_line_with_far_more_than_sixteen_words_is_read_whole)
{
    GrblCommandInterpreter interpreter(grblHalDialect());
    QByteArray line("G1F600");
    // 60 inert line-number-style words plus the real motion at the end:
    // 125 words in 250 characters, all inside grblHAL's buffer.
    for (int i = 0; i < 60; ++i) line += "N1T2";
    line += "X10Y20";
    BOOST_REQUIRE(line.size() <= 257);

    const CommandIntent intent = interpreter.interpret(line, at(0.0, 0.0));
    BOOST_REQUIRE(intent.kind == Kind::Motion);
    BOOST_TEST(near(*intent.motion->target.x, 10.0));
    BOOST_TEST(near(*intent.motion->target.y, 20.0));
    BOOST_TEST(intent.unrecognizedWords.isEmpty());
}

// The compaction buffer is sized past every dialect's limit, so the length
// a refusal reports is the REAL compacted length -- not however much of the
// line happened to fit.
BOOST_AUTO_TEST_CASE(the_length_a_refused_line_reports_is_the_whole_compacted_length)
{
    GrblCommandInterpreter interpreter(grbl11Dialect());
    QByteArray line("G1");
    while (line.size() < 900) line += " X1.0000";
    // Spaces are stripped before the limit is measured, so the number in
    // the message is the compacted count, not the raw one.
    const qsizetype compacted = line.size() - line.count(' ');

    const CommandIntent refused = interpreter.interpret(line, at(0.0, 0.0));
    BOOST_TEST((refused.kind == Kind::Malformed));
    BOOST_TEST(refused.error.toStdString().find(std::to_string(compacted))
               != std::string::npos);
}

// THE HOT PATH'S DoD (§P2). Every line a job streams is interpreted on the
// DEVICE thread, inside grbl's flow control, so a raster pays this per
// pixel: the compacted line used to be a heap QByteArray, the words a
// std::vector, and each word's number a second QByteArray just to call
// toDouble() on it -- five to seven allocations for one "G1X10.5Y-3S255".
// All three are stack buffers now and the numbers are read with
// std::from_chars where they lie.
BOOST_AUTO_TEST_CASE(a_normal_gcode_line_is_interpreted_without_touching_the_heap)
{
#if !defined(HAZOR_CAN_COUNT_ALLOCATIONS)
    BOOST_TEST_MESSAGE("no allocation counter on this platform -- skipping");
#else
    GrblCommandInterpreter interpreter(grblHalDialect());

    // Warm up whatever is lazy: the dialect's own strings, Qt's string data,
    // the first CommandIntent. What is being measured is the STEADY state,
    // which is the only state a streaming job is ever in.
    for (int i = 0; i < 8; ++i) run(interpreter, "G1X10.5Y-3S255F600", at(0.0, 0.0));

    // The shapes a compiled job actually emits: the modal raster stream
    // (§P1.1's compact G91 output), a vector cut, a bare power change and a
    // comment. None of them may allocate.
    const std::array<const char*, 6> hotLines{{
        "G1X10.5Y-3S255F600",
        "X11.0",
        "G91X0.1S128",
        "G0X0Y0",
        "S0",
        "(a comment)",
    }};
    for (const char* line : hotLines) {
        const QByteArray bytes(line);
        const TrackedPosition position = at(5.0, 5.0, 0.0);
        const unsigned long before = g_allocations.load(std::memory_order_relaxed);
        const CommandIntent intent = interpreter.interpret(bytes, position);
        const unsigned long after = g_allocations.load(std::memory_order_relaxed);
        interpreter.commit();
        BOOST_TEST((intent.kind != Kind::Malformed));
        BOOST_TEST(after - before == 0u, line);
    }

    // THE CONTROL, and it is load-bearing: if the interposition above is not
    // reaching Qt's allocator, every count is zero and the case above proves
    // nothing. A refused line builds its error message, which cannot be
    // free, so this must be non-zero for the rest to mean anything.
    // Built BEFORE taking the count so the allocation measured is interpret()'s
    // own refusal text, not the QByteArray argument.
    const QByteArray malformed("G1X");
    const TrackedPosition origin = at(0.0, 0.0);
    const unsigned long beforeRefusal = g_allocations.load(std::memory_order_relaxed);
    const CommandIntent refused = interpreter.interpret(malformed, origin);
    const unsigned long afterRefusal = g_allocations.load(std::memory_order_relaxed);
    BOOST_TEST((refused.kind == Kind::Malformed));
    BOOST_TEST(afterRefusal - beforeRefusal > 0u);
#endif
}
