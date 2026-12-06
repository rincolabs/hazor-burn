#define BOOST_TEST_MODULE safety_session
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblSession.hpp"
#include "machine/transport/MockTransport.hpp"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTest>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

// THE INTERLOCK, WIRED INTO THE SESSION (docs/SAFETY-LAYER.md §7, layer 2).
//
// test_commandguard.cpp proves the rules; this file proves they are in the
// path. Every verb that can move a gantry or fire a laser -- a job line, a
// jog, a framing loop, a go-to, a test pulse, a console line, homing,
// unlocking, the realtime bytes -- has to reach the machine THROUGH the
// guard, and a verb somebody forgot to route is invisible to any amount of
// unit testing of the guard itself. So each case here asks the session for
// something the guard must refuse and then asserts on the TRANSPORT: not
// one byte went out.
//
// The shape of each case is deliberately paired: the refused call, and the
// same call with a legal argument, which must still go out. A guard that
// refuses everything would pass half of this file.
//
// MockTransport throughout; no hardware (AGENTS.md §1).

using machine::safety::CommandOrigin;
using machine::safety::RuleId;
using machine::safety::SafetyEvent;
using machine::safety::SafetyPolicy;

struct QtAppFixture {
    QtAppFixture() {
        static int argc = 1;
        static char* argv[] = {const_cast<char*>("test")};
        static QCoreApplication app(argc, argv);
    }
};
BOOST_GLOBAL_FIXTURE(QtAppFixture);

namespace {

// 100 x 100 mm, TopLeft origin and no flips: work space IS device space,
// so every coordinate below reads as the millimetre it is. $30 and $32 are
// stated so the power and rapid rules have numbers to judge against.
MachineProfile makeProfile()
{
    MachineProfile profile;
    profile.transport.kind = TransportKind::Serial;
    profile.transport.serialPort = QStringLiteral("/dev/ttyUSB0");
    profile.hardware.bed.widthUm = units::mmToUm(100.0);
    profile.hardware.bed.heightUm = units::mmToUm(100.0);
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    profile.hardware.maxSpeedMmPerSec = 200.0; // 12000 mm/min
    profile.controllerSettings.maxSpindleSpeed.value = 1000.0;
    profile.controllerSettings.maxSpindleSpeed.provenance = SettingProvenance::Manual;
    profile.controllerSettings.laserMode.value = true;
    profile.controllerSettings.laserMode.provenance = SettingProvenance::Manual;
    return profile;
}

// The handshake ends with the status report that validates the connection
// -- which is also what first tells the guard where the head is, so a
// relative jog is checkable from the first moment the UI can ask for one.
void completeHandshake(GrblSession& session, MockTransport& transport)
{
    session.connectDevice();
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|WCO:0.000,0.000,0.000>\n"));
    transport.clearSent();
}

geometry::PointUm mm(double x, double y)
{
    return {units::mmToUm(x), units::mmToUm(y)};
}

// A job with a realistic preamble, so the modal state the guard reads the
// body against is the one a compiled job really establishes.
struct LineSource : IChunkSource {
    std::vector<QByteArray> lines;
    std::size_t i = 0;
    explicit LineSource(std::vector<QByteArray> body)
    {
        lines = {"M5\n", "G21\n", "G90\n", "G94\n", "G54\n", "G0 X10.0000 Y10.0000\n", "M3 S0\n"};
        for (QByteArray& line : body) lines.push_back(std::move(line));
        lines.push_back("M5\n");
    }
    bool hasNext() const override { return i < lines.size(); }
    QByteArray next() override { return lines[i++]; }
    int totalHint() const override { return static_cast<int>(lines.size()); }
};

std::shared_ptr<CompiledJob> makeJob(std::vector<QByteArray> body)
{
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<LineSource>(std::move(body));
    return job;
}

void ackAll(MockTransport& transport, int times)
{
    for (int i = 0; i < times; ++i) transport.simulateReceive(QByteArray("ok\n"));
}

bool eventHasRule(const QSignalSpy& spy, int index, RuleId rule)
{
    return spy.at(index).at(0).value<SafetyEvent>().verdict.hasRule(rule);
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// Jog. The verb an operator uses most, and the one a wrong profile sends
// into a frame rail.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_jog_past_the_bed_is_refused_and_no_byte_goes_out)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.jog(units::mmToUm(200.0), 0, 0, 1000.0); // from 0,0 on a 100 mm bed

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::OutOfBounds));
    const SafetyEvent event = events.at(0).at(0).value<SafetyEvent>();
    BOOST_TEST(static_cast<int>(event.origin) == static_cast<int>(CommandOrigin::Manual));
    BOOST_TEST(event.command.toStdString().find("$J=") == 0u);
    BOOST_TEST(session.safetyGuard().blockedCount() == 1u);
}

BOOST_AUTO_TEST_CASE(a_jog_that_stays_on_the_bed_still_goes_out_untouched)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.jog(units::mmToUm(10.0), units::mmToUm(5.0), 0, 1000.0);

    BOOST_TEST(transport.sentData().contains("$J=G21G91X10.0000Y5.0000F1000"));
    BOOST_TEST(events.count() == 0);
    // And the guard dead-reckoned the move, so the NEXT relative jog is
    // judged from where this one left the head.
    BOOST_REQUIRE(session.safetyGuard().commandedPosition().x.has_value());
    BOOST_TEST(std::abs(*session.safetyGuard().commandedPosition().x - 10.0) < 1e-6);
}

// Four jogs of 30 mm each: the first three are legal, the fourth walks off
// the bed. Nothing but the guard's own dead reckoning can catch that -- the
// controller's last report still says 0,0 until it answers.
BOOST_AUTO_TEST_CASE(repeated_jogs_are_judged_from_where_the_earlier_ones_left_the_head)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    for (int i = 0; i < 3; ++i) session.jog(units::mmToUm(30.0), 0, 0, 1000.0);
    BOOST_TEST(events.count() == 0);
    transport.clearSent();

    session.jog(units::mmToUm(30.0), 0, 0, 1000.0); // 90 + 30 = 120 mm

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(events.count() == 1);
}

// ─────────────────────────────────────────────────────────────────────
// Go to position. Two lines that only make sense together -- "beam off"
// then the rapid -- so a refusal has to take BOTH with it, or the M5 goes
// out alone and the UI reports a move that never happened.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_go_to_off_the_bed_takes_its_beam_off_line_with_it)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.moveTo(mm(150.0, 50.0));

    BOOST_TEST(transport.sentData().isEmpty()); // not even the M5
    BOOST_TEST(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::OutOfBounds));
}

BOOST_AUTO_TEST_CASE(a_go_to_on_the_bed_sends_the_beam_off_and_the_rapid)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.moveTo(mm(40.0, 60.0));

    BOOST_TEST(transport.sentData().contains("M5"));
    BOOST_TEST(transport.sentData().contains("G90 G0 X40.0000 Y60.0000"));
    BOOST_TEST(events.count() == 0);
}

// Asked for at a SPEED (the canvas tool travels at the Machine panel's jog
// speed), the same go-to leaves as an absolute jog instead. The point of
// routing it through `$J=` rather than a G1 is that the feed cannot outlive
// the move as modal state -- and the guard has to read the absolute target
// out of it, which is the half that could silently stop being judged.
BOOST_AUTO_TEST_CASE(a_go_to_at_a_chosen_speed_leaves_as_an_absolute_jog)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.moveTo(mm(40.0, 60.0), 3000.0);

    BOOST_TEST(transport.sentData().contains("M5"));
    BOOST_TEST(transport.sentData().contains("G54"));
    BOOST_TEST(transport.sentData().contains("$J=G21G90X40.0000Y60.0000F3000"));
    BOOST_TEST(!transport.sentData().contains("G0"));
    BOOST_TEST(events.count() == 0);
}

BOOST_AUTO_TEST_CASE(a_go_to_at_a_speed_off_the_bed_is_still_refused_whole)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(!session.moveTo(mm(150.0, 50.0), 3000.0));

    BOOST_TEST(transport.sentData().isEmpty()); // not even the M5
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::OutOfBounds));
}

// The speed is the operator's number too, so it is judged like any other
// feed -- 200 mm/s is 12000 mm/min, and a jog pad left at more than that
// must not become a go-to the machine quietly clamps.
BOOST_AUTO_TEST_CASE(a_go_to_above_the_machines_maximum_speed_is_refused)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(!session.moveTo(mm(40.0, 60.0), 30000.0));

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::FeedExceedsLimit));
}

// ─────────────────────────────────────────────────────────────────────
// Framing. The case the batch API exists for: a loop whose last corner is
// off the bed must not walk the head around the three before it.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_framing_loop_with_one_corner_off_the_bed_walks_nowhere)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.frame({mm(10.0, 10.0), mm(90.0, 10.0), mm(90.0, 150.0), mm(10.0, 150.0)});

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    // One event for the whole loop, naming the line that failed.
    const SafetyEvent event = events.at(0).at(0).value<SafetyEvent>();
    BOOST_TEST(event.verdict.summary().toStdString().find("Y150.0000") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_framing_loop_inside_the_bed_sends_all_five_rapids)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.frame({mm(10.0, 10.0), mm(90.0, 10.0), mm(90.0, 90.0), mm(10.0, 90.0)});

    // Explicit safe preamble (M5/G21/G90/G54) plus four corners and the close.
    const QString sent = QString::fromUtf8(transport.sentData());
    BOOST_TEST(sent.contains(QStringLiteral("M5")));
    BOOST_TEST(sent.contains(QStringLiteral("G21")));
    BOOST_TEST(sent.contains(QStringLiteral("G90")));
    BOOST_TEST(sent.contains(QStringLiteral("G54")));
    BOOST_TEST(sent.count(QStringLiteral("G0 X")) == 5);
    BOOST_TEST(events.count() == 0);
}

// Even if a prior console command left the controller in G91 (relative) or G20
// (inches), frame() must re-assert M5 / G21 / G90 / G54 so the loop never
// accumulates relative moves or 25.4x inch moves into the gantry.
BOOST_AUTO_TEST_CASE(a_framing_loop_resets_modal_state_and_returns_to_reference_when_requested)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    // Simulate a prior relative + inch modal state.
    BOOST_REQUIRE(session.sendConsoleCommand(QStringLiteral("G91")));
    BOOST_REQUIRE(session.sendConsoleCommand(QStringLiteral("G20")));
    transport.clearSent();
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.frame({mm(20.0, 20.0), mm(60.0, 20.0), mm(60.0, 60.0), mm(20.0, 60.0)},
                  mm(40.0, 40.0));

    const QString sent = QString::fromUtf8(transport.sentData());
    BOOST_TEST(events.count() == 0);
    BOOST_TEST(sent.indexOf(QStringLiteral("M5")) < sent.indexOf(QStringLiteral("G0 X")));
    BOOST_TEST(sent.indexOf(QStringLiteral("G21")) < sent.indexOf(QStringLiteral("G0 X")));
    BOOST_TEST(sent.indexOf(QStringLiteral("G90")) < sent.indexOf(QStringLiteral("G0 X")));
    BOOST_TEST(sent.indexOf(QStringLiteral("G54")) < sent.indexOf(QStringLiteral("G0 X")));
    BOOST_TEST(sent.count(QStringLiteral("G0 X")) == 6);
    BOOST_TEST(sent.trimmed().endsWith(QStringLiteral("G0 X40.0000 Y40.0000")));

    // A returnTo outside the bed must block the entire framing batch.
    transport.clearSent();
    session.frame({mm(20.0, 20.0), mm(60.0, 20.0), mm(60.0, 60.0), mm(20.0, 60.0)},
                  mm(150.0, 40.0));
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(events.count() == 1);
}

// ─────────────────────────────────────────────────────────────────────
// Test fire. The one sanctioned way to put the beam on with the head
// still, and therefore the verb whose bound the policy owns.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_test_pulse_longer_than_the_policy_allows_fires_nothing)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    SafetyPolicy policy;
    policy.maxBeamDwellMs = 1000;
    session.setSafetyPolicy(policy);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(!session.testFire(50.0, 5000));

    BOOST_TEST(transport.sentData().isEmpty()); // no M3, and so no M5 needed either
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::BeamDwellTooLong));
}

BOOST_AUTO_TEST_CASE(a_bounded_test_pulse_goes_out_as_one_line_plus_its_beam_off)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(session.testFire(50.0, 500));

    // Mode (G1 F1 so GRBL laser mode $32=1 does not blank the beam in G0),
    // power and the dwell on ONE line: the shape the guard accepts, because
    // the controller itself times the pulse.
    BOOST_TEST(transport.sentData().contains("G1 F1 M3 S500 G4 P0.50"));
    BOOST_TEST(transport.sentData().contains("M5 G0"));
    BOOST_TEST(events.count() == 0);
}

// A pulse cannot exceed the scale the guard judges against, and that is a
// property of where both numbers come from rather than a coincidence:
// spindleValueForPercent() and makeSafetyEnvelope() both prefer the live
// $30 over the profile's remembered one. Pinned here because a change to
// either precedence would turn "Fire at 100%" into a refusal -- the
// false-positive class this layer cares most about.
BOOST_AUTO_TEST_CASE(a_full_power_test_pulse_is_measured_against_the_same_scale_the_guard_uses)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile()); // the profile remembers $30 = 1000
    completeHandshake(session, transport);
    transport.simulateReceive(QByteArray("$30=255\n")); // the board says 255
    transport.clearSent();
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(session.testFire(100.0, 200));

    BOOST_TEST(transport.sentData().contains("G1 F1 M3 S255 G4 P0.20"));
    BOOST_TEST(events.count() == 0);
}

// ─────────────────────────────────────────────────────────────────────
// The console. The one path that can carry anything the operator types,
// which is exactly why it is routed like the rest.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_console_line_that_arms_the_beam_in_place_is_refused)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(!session.sendConsoleCommand(QStringLiteral("M3 S500")));

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::BeamWithoutMotion));
    // Under its own origin, so the trail says where the command came from.
    BOOST_TEST(static_cast<int>(events.at(0).at(0).value<SafetyEvent>().origin)
               == static_cast<int>(CommandOrigin::Console));
}

BOOST_AUTO_TEST_CASE(an_ordinary_console_line_goes_out_and_a_risky_one_is_reported)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(session.sendConsoleCommand(QStringLiteral("G0 X20 Y20")));
    BOOST_TEST(transport.sentData().contains("G0 X20 Y20"));
    BOOST_TEST(events.count() == 0);

    // G92 moves the zero every later coordinate is measured from: allowed,
    // because it is a legitimate (if dangerous) thing to type, and reported
    // for the same reason.
    transport.clearSent();
    BOOST_TEST(session.sendConsoleCommand(QStringLiteral("G92 X0 Y0")));
    BOOST_TEST(transport.sentData().contains("G92 X0 Y0"));
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::WorkFrameChange));
    BOOST_TEST(!events.at(0).at(0).value<SafetyEvent>().verdict.blocked());
}

// A line longer than the controller's own buffer is answered error:1 and,
// mid-job, halts the run -- so it is refused here instead of sent.
BOOST_AUTO_TEST_CASE(a_console_line_too_long_for_the_board_is_refused)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    // Every word is valid; it is the LENGTH that grbl cannot take (its
    // LINE_BUFFER_SIZE is 80, counted after spaces are stripped).
    const QString tooLong = QStringLiteral("G1 F600.0000 ") + QStringLiteral("X1.0000 ").repeated(30);
    BOOST_TEST(!session.sendConsoleCommand(tooLong));

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::Malformed));
}

// ─────────────────────────────────────────────────────────────────────
// Homing, unlocking and the realtime channel. None of the three can be
// refused -- they are how an operator recovers -- but all three change
// what the guard knows, and that only happens if they go through it.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(homing_goes_through_the_guard_and_takes_the_tracked_position_with_it)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    BOOST_REQUIRE(session.safetyGuard().commandedPosition().x.has_value());

    session.home();

    BOOST_TEST(transport.sentData().contains("$H"));
    // Where the switches leave the head is their decision, reported
    // afterwards: dead reckoning stops here rather than carrying on from a
    // number nothing on the wire supports.
    BOOST_TEST(!session.safetyGuard().commandedPosition().x.has_value());
}

BOOST_AUTO_TEST_CASE(an_alarm_refuses_motion_until_the_unlock_goes_through_the_guard)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    transport.simulateReceive(QByteArray("ALARM:1\n")); // e.g. a hard limit
    BOOST_TEST(session.safetyGuard().alarmed());
    transport.clearSent();

    session.jog(units::mmToUm(5.0), 0, 0, 1000.0);
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::MotionWhileAlarmed));

    // `$X` is never refused, and the guard believes it: the controller
    // still refuses motion itself if the latch did not actually clear.
    session.clearAlarm();
    BOOST_TEST(transport.sentData().contains("$X"));
    BOOST_TEST(!session.safetyGuard().alarmed());

    transport.clearSent();
    session.jog(units::mmToUm(5.0), 0, 0, 1000.0);
    BOOST_TEST(transport.sentData().contains("$J="));
    BOOST_TEST(events.count() == 1); // still just the one refusal
}

BOOST_AUTO_TEST_CASE(a_soft_reset_makes_the_guard_forget_the_position_and_the_beam)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    BOOST_REQUIRE(session.safetyGuard().commandedPosition().x.has_value());

    session.stop(); // haltStream() -> 0x18 on the realtime channel

    BOOST_TEST(transport.sentRealtimeData().contains(static_cast<char>(0x18)));
    BOOST_TEST(!session.safetyGuard().commandedPosition().x.has_value());
    BOOST_TEST(!session.safetyGuard().beam().enabled);
}

// ─────────────────────────────────────────────────────────────────────
// The job stream. A refused job line is not "a command that did not go
// out": it is a job that must not continue, because the rest of it was
// planned on the assumption that this line ran.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_job_line_the_guard_refuses_halts_the_stream_and_faults_the_job)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);
    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    QSignalSpy errors(&session, &IDeviceSession::deviceError);

    // The second body line is off the bed -- a compiler regression, a
    // profile that changed under a cached job, a board whose travel is
    // smaller than the profile claims.
    BOOST_REQUIRE(session.submit(makeJob({"G1 X20.0000 Y10.0000 F1200.0000 S500.0000\n",
                                          "G1 X500.0000 Y10.0000\n",
                                          "G1 X30.0000 Y10.0000\n"})));
    // The window is 127 bytes, so the preamble and the first body line go
    // out before the bad one is reached; acks keep the pump running.
    ackAll(transport, 12);

    // The line itself never reached the wire.
    BOOST_TEST(!transport.sentData().contains("X500.0000"));
    BOOST_REQUIRE(events.count() >= 1);
    BOOST_TEST(eventHasRule(events, events.count() - 1, RuleId::OutOfBounds));
    BOOST_TEST(static_cast<int>(events.at(events.count() - 1).at(0).value<SafetyEvent>().origin)
               == static_cast<int>(CommandOrigin::Job));
    // And the controller was stopped where it stood.
    BOOST_TEST(transport.sentRealtimeData().contains(static_cast<char>(0x18)));

    // The outcome is deferred by one event-loop pass (see
    // haltJobOnSafetyBlock) -- a Faulted emitted from inside submit() would
    // reach the spooler before it had a job to finish.
    QTest::qWait(10);
    BOOST_REQUIRE(finished.count() == 1);
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Faulted));
    BOOST_REQUIRE(errors.count() == 1);
    const MachineError error = errors.at(0).at(0).value<MachineError>();
    BOOST_TEST(error.fatal);
    BOOST_TEST(error.message.toStdString().find("Safety layer stopped the job") != std::string::npos);

    // Nothing more is streamed at it afterwards, however many replies the
    // controller still owes for the lines it already took.
    transport.clearSent();
    ackAll(transport, 10);
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(finished.count() == 1);
}

BOOST_AUTO_TEST_CASE(a_clean_job_streams_to_the_end_with_no_safety_event_at_all)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);
    QSignalSpy finished(&session, &IDeviceSession::jobFinished);

    std::vector<QByteArray> body;
    for (int i = 0; i < 40; ++i) {
        body.push_back(QStringLiteral("G1 X%1 Y20.0000 F1200.0000 S500.0000\n")
            .arg(10.0 + i, 0, 'f', 4).toUtf8());
    }
    BOOST_REQUIRE(session.submit(makeJob(std::move(body))));
    ackAll(transport, 200);
    transport.simulateReceive(QByteArray("<Idle|MPos:49.000,20.000,0.000|WCO:0.000,0.000,0.000>\n"));

    BOOST_REQUIRE(finished.count() == 1);
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Completed));
    BOOST_TEST(events.count() == 0);
    BOOST_TEST(session.safetyGuard().blockedCount() == 0u);
    BOOST_TEST(session.safetyGuard().warnedCount() == 0u);
}

// ─────────────────────────────────────────────────────────────────────
// Where the guard's numbers come from. The envelope is not the profile
// alone: it is the profile narrowed by whatever the board itself has
// reported, re-read as each setting arrives.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_boards_own_travel_limit_tightens_the_guard_under_the_profile)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile()); // a profile claiming a 100 mm bed
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.jog(units::mmToUm(40.0), 0, 0, 1000.0);
    BOOST_TEST(transport.sentData().contains("$J="));

    // Then the board reports its own travel ($130/$131): 50 mm. Everything
    // past that is a soft-limit alarm waiting to happen, whatever the
    // profile says the bed is.
    transport.simulateReceive(QByteArray("$130=50.000\n"));
    transport.simulateReceive(QByteArray("$131=50.000\n"));
    transport.clearSent();

    session.jog(units::mmToUm(40.0), 0, 0, 1000.0); // 40 + 40 = 80 mm

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::OutOfBounds));
}

// The control for the case above: the same two jogs on the same profile,
// with the board saying nothing about its travel, are both let through --
// so what refused the second one really was $130 and not the arithmetic.
BOOST_AUTO_TEST_CASE(without_a_reported_travel_limit_the_same_two_jogs_are_let_through)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.jog(units::mmToUm(40.0), 0, 0, 1000.0);
    session.jog(units::mmToUm(40.0), 0, 0, 1000.0);

    BOOST_TEST(events.count() == 0);
}

// A feed above what the machine can do is the operator's number, not the
// machine's: grbl would simply run at its maximum, so the job's timing and
// the preview's disagree from there on.
BOOST_AUTO_TEST_CASE(a_feed_above_the_machines_maximum_is_refused)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile()); // 200 mm/s => 12000 mm/min
    completeHandshake(session, transport);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    BOOST_TEST(!session.sendConsoleCommand(QStringLiteral("G1 X20 Y20 F30000")));

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(eventHasRule(events, 0, RuleId::FeedExceedsLimit));
}

// ─────────────────────────────────────────────────────────────────────
// The policy, through the session. It is an operator's choice about THIS
// machine right now, so it has to reach the guard that is already running.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(warn_only_sends_the_jog_the_guard_would_have_refused_and_still_reports_it)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    SafetyPolicy policy;
    policy.mode = SafetyPolicy::Mode::WarnOnly;
    session.setSafetyPolicy(policy);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.jog(units::mmToUm(200.0), 0, 0, 1000.0);

    BOOST_TEST(transport.sentData().contains("$J="));
    BOOST_REQUIRE(events.count() == 1);
    BOOST_TEST(!events.at(0).at(0).value<SafetyEvent>().verdict.blocked());
    BOOST_TEST(session.safetyGuard().warnedCount() == 1u);
}

BOOST_AUTO_TEST_CASE(switching_the_guard_off_sends_the_same_jog_with_nothing_reported)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    SafetyPolicy policy;
    policy.mode = SafetyPolicy::Mode::Off;
    session.setSafetyPolicy(policy);
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);

    session.jog(units::mmToUm(200.0), 0, 0, 1000.0);

    BOOST_TEST(transport.sentData().contains("$J="));
    BOOST_TEST(events.count() == 0);
    BOOST_TEST(static_cast<int>(session.safetyPolicy().mode)
               == static_cast<int>(SafetyPolicy::Mode::Off));
    // Off stops JUDGING, not TRACKING: the position is still dead-reckoned,
    // so turning the guard back on does not start it from nowhere.
    BOOST_TEST(session.safetyGuard().commandedPosition().x.has_value());
}

// ─────────────────────────────────────────────────────────────────────
// A reconnect is a new machine as far as the guard is concerned: a board
// that answers next may be anywhere, with any modal state.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_reconnect_clears_everything_the_guard_had_dead_reckoned)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    session.jog(units::mmToUm(10.0), 0, 0, 1000.0);
    BOOST_REQUIRE(session.safetyGuard().commandedPosition().x.has_value());

    session.disconnectDevice();
    BOOST_TEST(!session.safetyGuard().commandedPosition().x.has_value());

    // And a relative jog before the new board has reported anything is
    // refused for want of a position rather than guessed from zero.
    session.connectDevice();
    transport.clearSent();
    QSignalSpy events(&session, &IDeviceSession::safetyEvent);
    session.jog(units::mmToUm(10.0), 0, 0, 1000.0);
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(events.count() == 0); // not even attempted: the session is not validated yet

    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|WCO:0.000,0.000,0.000>\n"));
    transport.clearSent();
    session.jog(units::mmToUm(10.0), 0, 0, 1000.0);
    BOOST_TEST(transport.sentData().contains("$J="));
}
