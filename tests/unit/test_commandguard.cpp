#define BOOST_TEST_MODULE command_guard
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblCommandInterpreter.hpp"
#include "machine/safety/CommandGuard.hpp"

#include <cmath>
#include <memory>
#include <optional>
#include <vector>

// THE RULES (docs/SAFETY-LAYER.md §2/§4/§5): an intent and a state go in, a
// verdict comes out.
//
// Driven through the GRBL interpreter rather than a stub, because that is
// the one that ships and because a rule is only as good as the decoding it
// judges -- a test written against a hand-built CommandIntent can pass
// while the real pair disagrees. The interpreter's own reading is pinned
// separately (test_grblinterpreter.cpp); what this file is about is what
// the guard DOES with it, and what it remembers between lines.
//
// Three things are checked for every rule that can refuse: that it fires,
// that the legal case next to it does NOT, and -- for the state-changing
// ones -- that a refusal leaves the guard exactly as it was. The last is
// the subtle one: a blocked line never reaches the machine, so if it
// changed the guard's modal state or its dead-reckoned position, every
// later line would be judged against a machine that does not exist.

using machine::safety::AxisRange;
using machine::safety::CommandGuard;
using machine::safety::CommandOrigin;
using machine::safety::Decision;
using machine::safety::RuleId;
using machine::safety::SafetyEnvelope;
using machine::safety::SafetyEvent;
using machine::safety::SafetyPolicy;
using machine::safety::Verdict;

namespace {

// A 100 x 100 mm machine with every number known: 12000 mm/min, a power
// scale of 1000 and laser mode confirmed ON. Each case loosens exactly
// the one field it is about.
SafetyEnvelope bedEnvelope()
{
    SafetyEnvelope envelope;
    envelope.x = AxisRange{0.0, 100.0};
    envelope.y = AxisRange{0.0, 100.0};
    envelope.maxFeedMmPerMin = 12000.0;
    envelope.maxPower = 1000.0;
    envelope.laserModeEnabled = true;
    return envelope;
}

// CommandGuard is neither copyable nor movable (it owns the interpreter),
// so the fixture holds it rather than returning one.
struct Guard {
    CommandGuard g;

    explicit Guard(SafetyEnvelope envelope = bedEnvelope(), SafetyPolicy policy = {},
                   bool knowWhereTheHeadIs = true)
        : g(std::make_unique<GrblCommandInterpreter>(grbl11Dialect()))
    {
        g.setEnvelope(std::move(envelope));
        g.setPolicy(policy);
        if (knowWhereTheHeadIs) {
            // What a session has by the time the UI can ask for anything:
            // one status report from an idle machine at its origin.
            g.noteWorkOffset(0.0, 0.0, std::nullopt);
            g.notePosition(0.0, 0.0, std::nullopt, true);
        }
    }

    CommandGuard* operator->() { return &g; }

    Verdict send(const char* line, CommandOrigin origin = CommandOrigin::Manual)
    {
        return g.evaluate(QByteArray(line), origin);
    }
    Verdict sendBatch(const std::vector<QByteArray>& lines,
                      CommandOrigin origin = CommandOrigin::Manual)
    {
        return g.evaluateBatch(lines, origin);
    }
};

bool near(double a, double b, double tolerance = 1e-6)
{
    return std::abs(a - b) <= tolerance;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// Bounds. The envelope is the bed in the frame the controller is
// COMMANDED in, and a target outside it is a gantry into a rail.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_target_outside_the_bed_is_refused_and_names_the_axis)
{
    Guard guard;
    const Verdict verdict = guard.send("G0 X150 Y50");

    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::OutOfBounds));
    BOOST_TEST(verdict.summary().toStdString().find("X 150.000") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_negative_target_is_outside_the_bed_too)
{
    Guard guard;
    BOOST_TEST(guard.send("G0 X-5 Y50").hasRule(RuleId::OutOfBounds));
}

// The tolerance exists because a coordinate formatted to four decimals
// must not fail its own bed edge. It is 1 um, not a licence.
BOOST_AUTO_TEST_CASE(the_bed_edge_itself_is_inside_and_a_millimetre_past_it_is_not)
{
    Guard guard;
    BOOST_TEST(!guard.send("G0 X100.0000 Y100.0000").blocked());
    BOOST_TEST(!guard.send("G0 X100.0005 Y0").blocked()); // inside the 1 um tolerance
    BOOST_TEST(guard.send("G0 X100.0100 Y0").blocked());  // 10 um past it
    BOOST_TEST(guard.send("G0 X101.0000 Y0").blocked());
}

// An arc sweeps through its extent, not just its end points: both ends of
// this one are on the bed and the path leaves it.
BOOST_AUTO_TEST_CASE(an_arc_is_judged_by_where_it_actually_goes)
{
    Guard guard;
    guard.send("G0 X10 Y95");
    // A half circle clockwise about (20,95): both ends sit at Y95, and the
    // path reaches Y105 -- five millimetres past the end of the bed.
    const Verdict verdict = guard.send("G2 X30 Y95 I10 J0 F600");

    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::OutOfBounds));
    BOOST_TEST(verdict.summary().toStdString().find("the arc's Y") != std::string::npos);

    // The same arc lower down the bed, with room for its bulge, is fine.
    guard.send("G0 X10 Y50");
    BOOST_TEST(!guard.send("G2 X30 Y50 I10 J0 F600").blocked());
}

// The same for a full circle, whose words name no destination at all: the
// line ends where it began, and the only thing that can refuse it is the
// box it sweeps on the way round.
BOOST_AUTO_TEST_CASE(a_full_circle_is_judged_by_the_circle_it_sweeps)
{
    Guard guard;
    guard.send("G0 X90 Y50");
    const Verdict verdict = guard.send("G2 I20 J0 F2000"); // about (110,50), r 20

    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::OutOfBounds));

    // The same circle with room for it is fine -- and leaves the head
    // exactly where it started.
    guard.send("G0 X50 Y50");
    BOOST_TEST(!guard.send("G2 I20 J0 F2000").blocked());
    BOOST_TEST(near(*guard->commandedPosition().x, 50.0));
}

// No field, no check: a machine whose Z nobody has described gets no Z
// rule rather than one invented against zero.
BOOST_AUTO_TEST_CASE(an_axis_the_envelope_says_nothing_about_is_not_checked)
{
    Guard guard;
    BOOST_TEST(!guard.send("G0 Z-40").blocked());

    SafetyEnvelope envelope = bedEnvelope();
    envelope.z = AxisRange{-10.0, 10.0};
    Guard withZ(envelope);
    const Verdict verdict = withZ.send("G0 Z-40");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::ZOutOfBounds));
    BOOST_TEST(!withZ.send("G0 Z-5").blocked());
}

BOOST_AUTO_TEST_CASE(a_machine_with_no_bed_described_gets_no_bounds_rule)
{
    SafetyEnvelope envelope; // every field absent: a profile mid-wizard
    Guard guard(envelope);
    BOOST_TEST(!guard.send("G0 X9999 Y9999").blocked());
    BOOST_TEST(!guard.send("G1 X10 F99999 S99999").blocked());
}

// ─────────────────────────────────────────────────────────────────────
// Where the head is. A relative move is only checkable against a
// position, and "unknown" is not zero.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_relative_move_before_the_first_report_is_refused_for_want_of_a_position)
{
    Guard guard(bedEnvelope(), SafetyPolicy{}, /*knowWhereTheHeadIs=*/false);
    const Verdict verdict = guard.send("$J=G91X10Y0F1000");

    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::PositionUnknown));

    // And once the controller has said where it is, the same jog goes.
    guard->notePosition(50.0, 50.0, std::nullopt, true);
    BOOST_TEST(!guard.send("$J=G91X10Y0F1000").blocked());
}

BOOST_AUTO_TEST_CASE(an_allowed_move_is_dead_reckoned_so_the_next_relative_one_is_checkable)
{
    Guard guard;
    guard.send("G0 X90 Y10");
    BOOST_TEST(near(*guard->commandedPosition().x, 90.0));

    // 90 + 20 is off a 100 mm bed, and only the guard's own arithmetic
    // knows: the controller has not reported anything since.
    BOOST_TEST(guard.send("$J=G91X20Y0F1000").hasRule(RuleId::OutOfBounds));
}

// THE CLAIM THAT MAKES interpret()/commit() WORTH SPLITTING: a refused
// line changes nothing -- not the position, and not the modal state.
BOOST_AUTO_TEST_CASE(a_refused_line_leaves_the_position_and_the_modal_state_exactly_as_they_were)
{
    Guard guard;
    guard.send("G0 X40 Y40");

    // Refused for being off the bed -- and it also carried a G91 that
    // would have switched the parser to relative for everything after it.
    const Verdict verdict = guard.send("G91 G1 X500 F600");
    BOOST_REQUIRE(verdict.blocked());

    BOOST_TEST(near(*guard->commandedPosition().x, 40.0)); // not moved
    // The next absolute move really is absolute: if the refused G91 had
    // been committed, this would read as 40 + 10 and the guard would be
    // checking a destination the machine is not going to.
    guard.send("G1 X10 Y10 F600");
    BOOST_TEST(near(*guard->commandedPosition().x, 10.0));
}

BOOST_AUTO_TEST_CASE(a_refused_beam_command_leaves_the_tracked_beam_dark)
{
    SafetyEnvelope envelope = bedEnvelope();
    envelope.maxPower = 255.0;
    Guard guard(envelope);

    BOOST_REQUIRE(guard.send("M3 S900 G4 P0.1").blocked()); // above the scale
    BOOST_TEST(!guard->beam().armed());
    // So a later rapid is not refused for a beam the machine never had on.
    BOOST_TEST(!guard.send("G0 X10 Y10").blocked());
}

// ─────────────────────────────────────────────────────────────────────
// Feed and power. Both are numbers the controller would silently do
// something else with: grbl clamps a feed to its maximum and an S to its
// scale, after which the application's idea of the job and the machine's
// have parted company.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_feed_above_the_maximum_is_refused_and_the_maximum_itself_is_not)
{
    Guard guard;
    const Verdict verdict = guard.send("G1 X10 Y10 F30000");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::FeedExceedsLimit));

    BOOST_TEST(!guard.send("G1 X20 Y20 F12000").blocked());
}

// A feed word with no motion still sets the rate every later move runs at,
// so it is checked wherever it appears.
BOOST_AUTO_TEST_CASE(a_bare_feed_word_is_checked_too)
{
    Guard guard;
    BOOST_TEST(guard.send("F30000").hasRule(RuleId::FeedExceedsLimit));
}

BOOST_AUTO_TEST_CASE(a_power_above_the_controllers_scale_is_refused_and_the_scale_itself_is_not)
{
    Guard guard;
    const Verdict verdict = guard.send("G1 X10 Y10 F600 S1500");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::PowerExceedsLimit));
    BOOST_TEST(verdict.summary().toStdString().find("fire at full power") != std::string::npos);

    BOOST_TEST(!guard.send("G1 X20 Y20 F600 S1000").blocked());
}

BOOST_AUTO_TEST_CASE(an_inverse_time_feed_is_reported_rather_than_checked_against_a_speed)
{
    Guard guard;
    guard.send("G93");
    const Verdict verdict = guard.send("G1 X10 Y10 F2");

    BOOST_TEST(!verdict.blocked()); // there is no speed here to compare
    BOOST_TEST(verdict.hasRule(RuleId::InverseTimeFeed));
}

// ─────────────────────────────────────────────────────────────────────
// The beam. On with the head still is a hole or a fire; on during a rapid
// is a line through whatever is on the bed.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(arming_the_beam_with_the_head_still_is_refused_by_default)
{
    Guard guard;
    const Verdict verdict = guard.send("M3 S500");

    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::BeamWithoutMotion));
    BOOST_TEST(verdict.summary().toStdString().find("Test Fire") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(the_power_on_a_move_is_not_the_beam_standing_still)
{
    Guard guard;
    // The compiler's own idiom: mode, power and the move on one line, or
    // the power on the G1 that uses it.
    BOOST_TEST(!guard.send("M3 S0").blocked());
    BOOST_TEST(!guard.send("G1 X10 Y10 F600 S500").blocked());
    // And S0 never arms anything, whatever mode is in effect.
    BOOST_TEST(!guard.send("S0").blocked());
}

BOOST_AUTO_TEST_CASE(a_continuous_fire_button_is_a_policy_an_operator_can_choose)
{
    SafetyPolicy policy;
    policy.allowBeamWithoutMotion = true;
    Guard guard(bedEnvelope(), policy);

    const Verdict verdict = guard.send("M3 S500");
    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::BeamWithoutMotion)); // allowed, still reported
    BOOST_TEST((verdict.decision == Decision::Warn));
}

BOOST_AUTO_TEST_CASE(a_pulse_the_controller_times_is_allowed_up_to_the_policys_ceiling)
{
    Guard guard;
    // The one sanctioned stationary beam: a dwell on the same command, so
    // the beam goes out even if this application dies mid-pulse.
    BOOST_TEST(!guard.send("M3 S500 G4 P1").blocked());

    const Verdict tooLong = guard.send("M3 S500 G4 P10"); // 10 s, policy allows 5
    BOOST_TEST(tooLong.blocked());
    BOOST_TEST(tooLong.hasRule(RuleId::BeamDwellTooLong));

    SafetyPolicy strict;
    strict.maxBeamDwellMs = 200;
    Guard tight(bedEnvelope(), strict);
    BOOST_TEST(tight.send("M3 S500 G4 P1").hasRule(RuleId::BeamDwellTooLong));
    BOOST_TEST(!tight.send("M3 S500 G4 P0.1").blocked());
}

// A dwell with the beam OFF is just a wait, however long.
BOOST_AUTO_TEST_CASE(a_dwell_with_the_beam_off_is_not_the_guards_business)
{
    Guard guard;
    BOOST_TEST(!guard.send("G4 P60").blocked());
}

BOOST_AUTO_TEST_CASE(a_rapid_with_the_beam_armed_is_refused_unless_the_controller_blanks_it)
{
    SafetyEnvelope envelope = bedEnvelope();
    envelope.laserModeEnabled = false; // $32 = 0: grbl will NOT blank a G0
    Guard guard(envelope);

    guard.send("G1 X10 Y10 F600 S500 M3"); // beam armed on a cut, legitimately
    const Verdict verdict = guard.send("G0 X50 Y50");

    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::RapidWithBeamArmed));
    BOOST_TEST(verdict.summary().toStdString().find("disabled") != std::string::npos);

    // The beam off first, and the same rapid is fine.
    BOOST_TEST(!guard.send("M5").blocked());
    BOOST_TEST(!guard.send("G0 X50 Y50").blocked());
}

// Unknown is treated as "no": a controller that never said whether it
// blanks the beam for a rapid is assumed not to.
BOOST_AUTO_TEST_CASE(an_unconfirmed_laser_mode_is_read_as_the_dangerous_one)
{
    SafetyEnvelope envelope = bedEnvelope();
    envelope.laserModeEnabled.reset();
    Guard guard(envelope);

    guard.send("G1 X10 Y10 F600 S500 M3");
    const Verdict verdict = guard.send("G0 X50 Y50");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.summary().toStdString().find("not confirmed on") != std::string::npos);
}

// In laser mode the firmware blanks the beam for a rapid itself, so the
// rule must not fire -- this is the compiler's raster idiom, where every
// gap is a G0 with the beam enabled and S0 keeping it dark.
BOOST_AUTO_TEST_CASE(laser_mode_confirmed_on_makes_a_rapid_with_the_beam_enabled_legal)
{
    Guard guard; // laserModeEnabled = true
    guard.send("M3 S0");
    guard.send("G1 X10 Y10 F600 S500");
    BOOST_TEST(!guard.send("G0 X20 Y20 S0").blocked());
    BOOST_TEST(!guard.send("G0 X30 Y30").blocked()); // S still modal at 500
}

// A lost "beam off" must not leave the guard believing the beam is dark:
// the controller's own report corrects it upwards.
BOOST_AUTO_TEST_CASE(a_reported_output_level_arms_the_guards_idea_of_the_beam)
{
    SafetyEnvelope envelope = bedEnvelope();
    envelope.laserModeEnabled = false;
    Guard guard(envelope);

    guard->noteBeamLevel(400.0); // the board says it is burning
    BOOST_TEST(guard->beam().armed());
    BOOST_TEST(guard.send("G0 X50 Y50").hasRule(RuleId::RapidWithBeamArmed));
}

// ─────────────────────────────────────────────────────────────────────
// The controller's own state.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(motion_into_an_alarmed_controller_is_refused_until_it_is_cleared)
{
    Guard guard;
    guard->noteAlarm(true);

    const Verdict verdict = guard.send("G0 X10 Y10");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::MotionWhileAlarmed));
    // A query is not motion: reading the state of an alarmed board is how
    // an operator finds out what happened.
    BOOST_TEST(!guard.send("$$").blocked());

    // The unlock itself is never refused, and the guard believes it -- the
    // controller still refuses motion if the latch did not clear.
    BOOST_TEST(!guard.send("$X").blocked());
    BOOST_TEST(!guard->alarmed());
    BOOST_TEST(!guard.send("G0 X10 Y10").blocked());
}

BOOST_AUTO_TEST_CASE(homing_also_clears_the_alarm_the_way_the_controller_does)
{
    Guard guard;
    guard->noteAlarm(true);
    BOOST_TEST(!guard.send("$H").blocked());
    BOOST_TEST(!guard->alarmed());
    // And where the head is afterwards is the switches' decision.
    BOOST_TEST(!guard->commandedPosition().x.has_value());
}

BOOST_AUTO_TEST_CASE(a_move_to_a_position_only_the_controller_knows_is_refused_by_default)
{
    Guard guard;
    const Verdict verdict = guard.send("G28");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::UnverifiableMotion));

    SafetyPolicy policy;
    policy.allowUnverifiableMotion = true;
    Guard permissive(bedEnvelope(), policy);
    const Verdict allowed = permissive.send("G28");
    BOOST_TEST(!allowed.blocked());
    BOOST_TEST(allowed.hasRule(RuleId::UnverifiableMotion));
}

// ─────────────────────────────────────────────────────────────────────
// The things that are reported but not refused: legitimate commands whose
// consequences the operator has to know about.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(moving_the_work_zero_is_allowed_and_always_reported)
{
    Guard guard;
    const Verdict verdict = guard.send("G92 X0 Y0", CommandOrigin::Console);

    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::WorkFrameChange));
    // And the dead reckoning stops, because every coordinate now means
    // something else.
    BOOST_TEST(!guard->commandedPosition().x.has_value());
}

BOOST_AUTO_TEST_CASE(a_configuration_write_is_allowed_by_default_because_the_firmware_tab_makes_them)
{
    Guard guard;
    const Verdict verdict = guard.send("$110=6000", CommandOrigin::Console);
    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::ConfigurationWrite));

    SafetyPolicy policy;
    policy.allowConfigurationWrites = false;
    Guard locked(bedEnvelope(), policy);
    BOOST_TEST(locked.send("$110=6000").blocked());
}

BOOST_AUTO_TEST_CASE(switching_to_inches_is_reported_once)
{
    Guard guard;
    const Verdict verdict = guard.send("G20");
    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::UnitsChange));
    // The lines that merely inherit it do not repeat the warning.
    BOOST_TEST(!guard.send("G0 X1 Y1").hasRule(RuleId::UnitsChange));
}

// An inch coordinate is still judged in millimetres: X3 in inches is 76.2
// mm, which this 100 mm machine can reach, and X5 is 127, which it cannot.
BOOST_AUTO_TEST_CASE(inch_coordinates_are_judged_as_the_millimetres_they_mean)
{
    Guard guard;
    guard.send("G20");
    BOOST_TEST(!guard.send("G0 X3 Y3").blocked());
    BOOST_TEST(guard.send("G0 X5 Y3").hasRule(RuleId::OutOfBounds));
}

BOOST_AUTO_TEST_CASE(a_command_with_no_meaning_here_is_let_through_and_said_so)
{
    Guard guard;
    // grblHAL answers dozens of `$` words plain grbl never had; none of
    // them can move a gantry, which is why the default is to allow.
    const Verdict verdict = guard.send("$SPINDLESTATE", CommandOrigin::Console);
    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::Unrecognized));

    SafetyPolicy policy;
    policy.allowUnrecognized = false;
    Guard strict(bedEnvelope(), policy);
    BOOST_TEST(strict.send("$SPINDLESTATE").blocked());
}

BOOST_AUTO_TEST_CASE(an_unparseable_line_is_refused_whatever_the_policy_says_about_the_rest)
{
    SafetyPolicy policy;
    policy.allowUnrecognized = true;
    policy.allowConfigurationWrites = true;
    Guard guard(bedEnvelope(), policy);

    const Verdict verdict = guard.send("G1 X Y10");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.hasRule(RuleId::Malformed));
}

BOOST_AUTO_TEST_CASE(a_comment_or_an_empty_line_is_a_verdict_of_nothing)
{
    Guard guard;
    BOOST_TEST(!guard.send("").blocked());
    BOOST_TEST(guard.send("(a comment)").findings.empty());
    BOOST_TEST(guard->recentEvents().empty()); // and nothing worth remembering
}

// ─────────────────────────────────────────────────────────────────────
// Batches. A framing loop, a go-to with its beam-off, a pulse with its
// "off": several lines that only make sense together, so either all of
// them are committed or none is.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_batch_whose_last_line_fails_commits_none_of_the_earlier_ones)
{
    Guard guard;
    const Verdict verdict = guard.sendBatch({"G0 X10 Y10", "G0 X90 Y10", "G0 X90 Y150"});

    BOOST_TEST(verdict.blocked());
    // The head never went to the first two corners, so the guard must not
    // believe it did: a half-walked framing loop is the failure this API
    // exists to prevent.
    BOOST_TEST(near(*guard->commandedPosition().x, 0.0));
    BOOST_TEST(near(*guard->commandedPosition().y, 0.0));
    // And the message says WHICH line, since the operator pressed one button.
    BOOST_TEST(verdict.summary().toStdString().find("G0 X90 Y150") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_batch_that_passes_is_committed_as_a_whole)
{
    Guard guard;
    const Verdict verdict = guard.sendBatch({"M5", "G90 G0 X40 Y60"});

    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(near(*guard->commandedPosition().x, 40.0));
    BOOST_TEST(near(*guard->commandedPosition().y, 60.0));
}

// The batch is judged on a COPY of the interpreter, so a line's modal
// effect is visible to the later lines of the same batch -- and discarded
// with them if one fails.
BOOST_AUTO_TEST_CASE(a_batch_reads_its_own_lines_in_order_and_discards_their_modal_effect_on_failure)
{
    Guard guard;
    guard.send("G0 X50 Y50");

    // The G91 applies to the second line of the batch, which lands at
    // 50 + 70 = 120 and fails -- taking the G91 with it.
    const Verdict verdict = guard.sendBatch({"G91", "G0 X70 Y0"});
    BOOST_TEST(verdict.blocked());

    // If the batch's G91 had survived, this would read as relative.
    guard.send("G0 X10 Y10");
    BOOST_TEST(near(*guard->commandedPosition().x, 10.0));
}

// ─────────────────────────────────────────────────────────────────────
// Reconciling the two positions. `commanded` is what the guard's own
// arithmetic says; `reported` is what the controller last said. They
// differ legitimately while a move is in flight and illegitimately when
// the controller refused or cut one short.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_report_that_agrees_is_adopted_and_one_in_flight_is_not)
{
    Guard guard;
    guard.send("G0 X40 Y40");

    // Mid-move: the report lags the commands by a window, so it is kept as
    // evidence rather than believed.
    guard->notePosition(12.0, 12.0, std::nullopt, /*atRest=*/false);
    BOOST_TEST(near(*guard->commandedPosition().x, 40.0));
    BOOST_TEST(near(*guard->reportedPosition().x, 12.0));

    // At rest and agreeing (within a step): the report wins, because it is
    // the one without rounding drift.
    guard->notePosition(40.01, 40.0, std::nullopt, true);
    BOOST_TEST(near(*guard->commandedPosition().x, 40.01));
}

BOOST_AUTO_TEST_CASE(a_report_that_keeps_disagreeing_eventually_wins)
{
    Guard guard;
    guard.send("G0 X40 Y40");

    // The controller says it is still at the origin: it refused the move
    // (error:15 on a jog past its own travel), or never started it.
    for (int i = 1; i < CommandGuard::kDivergentReportsToResync; ++i) {
        guard->notePosition(0.0, 0.0, std::nullopt, true);
        BOOST_TEST(near(*guard->commandedPosition().x, 40.0));
    }
    guard->notePosition(0.0, 0.0, std::nullopt, true);
    BOOST_TEST(near(*guard->commandedPosition().x, 0.0));
}

// While the two disagree, a relative move is judged from BOTH: a stale
// report can only ADD a check, never remove one.
BOOST_AUTO_TEST_CASE(a_divergent_report_adds_a_second_check_to_a_relative_move)
{
    Guard guard;
    guard.send("G0 X10 Y10");
    guard->notePosition(95.0, 10.0, std::nullopt, true); // disagrees once

    // From the commanded position, +10 lands at 20 and is fine. From the
    // position the controller is reporting, it lands at 105 and is not.
    const Verdict verdict = guard.send("$J=G91X10Y0F1000");
    BOOST_TEST(verdict.blocked());
    BOOST_TEST(verdict.summary().toStdString().find("from the reported position") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_reset_or_a_disconnect_makes_the_guard_forget_everything_it_inferred)
{
    Guard guard;
    guard.send("M3 S0");
    guard.send("G1 X40 Y40 F600 S500");
    guard->noteAlarm(true);

    guard->noteReset();

    BOOST_TEST(!guard->commandedPosition().x.has_value());
    BOOST_TEST(!guard->reportedPosition().x.has_value());
    BOOST_TEST(!guard->beam().enabled);
    BOOST_TEST(!guard->alarmed());
    // The interpreter went back to the power-on modal state with it, so a
    // bare axis word is a rapid again rather than the G1 that was in effect.
    guard->notePosition(0.0, 0.0, std::nullopt, true);
    BOOST_TEST(!guard.send("X10 Y10").blocked());
    BOOST_TEST(!guard->beam().armed());
}

BOOST_AUTO_TEST_CASE(the_realtime_channel_is_never_refused_but_a_reset_is_noted)
{
    Guard guard;
    guard.send("M3 S0");
    guard.send("G1 X40 Y40 F600 S500");

    guard->noteRealtime(QByteArray("!")); // a feed hold changes nothing tracked
    BOOST_TEST(near(*guard->commandedPosition().x, 40.0));

    guard->noteRealtime(QByteArray(1, static_cast<char>(0x85))); // jog cancel
    BOOST_TEST(!guard->commandedPosition().x.has_value());

    guard->notePosition(40.0, 40.0, std::nullopt, true);
    guard->noteRealtime(QByteArray(1, static_cast<char>(0x18))); // soft reset
    BOOST_TEST(!guard->commandedPosition().x.has_value());
    BOOST_TEST(!guard->beam().enabled);
}

// ─────────────────────────────────────────────────────────────────────
// The policy modes.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(warn_only_reports_every_finding_and_sends_anyway)
{
    SafetyPolicy policy;
    policy.mode = SafetyPolicy::Mode::WarnOnly;
    Guard guard(bedEnvelope(), policy);

    const Verdict verdict = guard.send("G0 X150 Y150");
    BOOST_TEST(!verdict.blocked());
    BOOST_TEST((verdict.decision == Decision::Warn));
    BOOST_TEST(verdict.hasRule(RuleId::OutOfBounds));
    BOOST_TEST(guard->warnedCount() == 1u);
    BOOST_TEST(guard->blockedCount() == 0u);
    // It went out, so its consequences are tracked.
    BOOST_TEST(near(*guard->commandedPosition().x, 150.0));
}

BOOST_AUTO_TEST_CASE(off_stops_judging_but_keeps_tracking)
{
    SafetyPolicy policy;
    policy.mode = SafetyPolicy::Mode::Off;
    Guard guard(bedEnvelope(), policy);

    const Verdict verdict = guard.send("M3 S9999");
    BOOST_TEST(!verdict.blocked());
    BOOST_TEST(verdict.findings.empty());
    BOOST_TEST(guard->recentEvents().empty());
    // Still tracked, so switching the guard back on does not start it from
    // nowhere.
    BOOST_TEST(guard->beam().armed());
    guard.send("G0 X40 Y40");
    BOOST_TEST(near(*guard->commandedPosition().x, 40.0));
}

// ─────────────────────────────────────────────────────────────────────
// The audit trail: what the operator and a future panel read.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(every_finding_reaches_the_sink_with_its_origin_and_its_command)
{
    Guard guard;
    std::vector<SafetyEvent> seen;
    guard->setEventSink([&seen](const SafetyEvent& event) { seen.push_back(event); });

    guard.send("G0 X10 Y10", CommandOrigin::Job);         // clean: nothing to report
    guard.send("G0 X150 Y10", CommandOrigin::Job);        // blocked
    guard.send("G92 X0", CommandOrigin::Console);         // warned

    BOOST_REQUIRE(seen.size() == 2u);
    BOOST_TEST((seen[0].origin == CommandOrigin::Job));
    BOOST_TEST(seen[0].verdict.blocked());
    BOOST_TEST(seen[0].command.toStdString() == std::string("G0 X150 Y10"));
    BOOST_TEST((seen[1].origin == CommandOrigin::Console));
    BOOST_TEST(!seen[1].verdict.blocked());
    // Sequence numbers are stable and strictly increasing, so a log can be
    // read back in order.
    BOOST_TEST(seen[0].sequence < seen[1].sequence);
    BOOST_TEST(guard->blockedCount() == 1u);
    BOOST_TEST(guard->warnedCount() == 1u);
}

// A raster under WarnOnly must not grow the trail without limit.
BOOST_AUTO_TEST_CASE(the_trail_is_bounded_and_keeps_the_most_recent_decisions)
{
    SafetyPolicy policy;
    policy.mode = SafetyPolicy::Mode::WarnOnly;
    Guard guard(bedEnvelope(), policy);

    for (int i = 0; i < 300; ++i) guard.send("G0 X150 Y150");

    BOOST_TEST(guard->warnedCount() == 300u);
    BOOST_TEST(guard->recentEvents().size() <= 200u);
    BOOST_TEST(guard->recentEvents().back().sequence == 300u); // the newest survives
}
