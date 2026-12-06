#define BOOST_TEST_MODULE grbl_session
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblSession.hpp"
#include "machine/transport/MockTransport.hpp"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTest>
#include <memory>
#include <vector>

// Pins §G.5's `grbl_handshake` and `grbl_flow_control`. MockTransport is
// GrblSession's test double for every case here (§E.1).

struct QtAppFixture {
    QtAppFixture() {
        static int argc = 1;
        static char* argv[] = {const_cast<char*>("test")};
        static QCoreApplication app(argc, argv);
    }
};
BOOST_GLOBAL_FIXTURE(QtAppFixture);

namespace {

MachineProfile makeProfile()
{
    MachineProfile profile;
    profile.transport.kind = TransportKind::Serial;
    profile.transport.serialPort = QStringLiteral("/dev/ttyUSB0");
    profile.hardware.bed.widthUm = 100000;
    profile.hardware.bed.heightUm = 100000;
    // The identity transform, stated rather than inherited from
    // MachineHardware's default (BottomLeft, the common diode laser): the
    // cases below are about flow control, handshakes and WCO resolution, so
    // the profile mapping has to stay out of their numbers. The ones that
    // ARE about orientation set their own origin.
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    return profile;
}

// Connecting is one exchange now: poll "?", get a status report back.
void completeHandshake(GrblSession& session, MockTransport& transport)
{
    session.connectDevice();                                                  // sends realtime "?"
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n")); // -> Validated
    transport.clearSent();
}

struct EmptySource : IChunkSource {
    bool hasNext() const override { return false; }
    QByteArray next() override { return {}; }
};

struct LineSource : IChunkSource {
    std::vector<QByteArray> lines = {"G1 X1\n", "G1 X2\n", "G1 X3\n"};
    std::size_t i = 0;
    bool hasNext() const override { return i < lines.size(); }
    QByteArray next() override { return lines[i++]; }
};

std::shared_ptr<CompiledJob> makeLineJob()
{
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<LineSource>();
    return job;
}

// Long enough for m_infoDelayTimer (500ms) to fire and send $I/$$.
constexpr int kDrainWaitMs = 700;
// Long enough for the info read's 500ms idle gap to expire.
constexpr int kIdleWaitMs = 700;

} // namespace

BOOST_AUTO_TEST_CASE(a_status_report_is_what_establishes_the_connection)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());

    BOOST_TEST(session.handshakeStage() == GrblSession::HandshakeStage::Disconnected);

    session.connectDevice();
    BOOST_TEST(transport.isOpen());
    BOOST_TEST(session.handshakeStage() == GrblSession::HandshakeStage::Connecting);
    // Soft reset then "?" -- both realtime, neither may appear on the
    // ordinary channel.
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(transport.sentRealtimeData() == QByteArray("\x18?"));

    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|FS:0,0>\n"));
    BOOST_TEST(session.handshakeStage() == GrblSession::HandshakeStage::Validated);
    BOOST_TEST(session.connectionState() == ConnectionState::Ready);
}

BOOST_AUTO_TEST_CASE(settings_are_read_after_connecting_and_survive_a_stray_ok)
{
    // The failure this pins: an MKS DLC32 emits a WiFi status block of its
    // own accord, terminated by its own "ok", and answers a bare "$" with
    // "error:1". Pairing replies to commands by counting "ok"s desynchronised
    // everything after it, so $$'s dump landed after the read had moved on
    // and the wizard showed an empty settings table.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy infoSpy(&session, &GrblSession::infoReadFinished);

    completeHandshake(session, transport);

    QTest::qWait(700); // the deliberate pause for startup chatter to drain
    BOOST_TEST(transport.sentData() == QByteArray("$I\n$$\n"));

    transport.simulateReceive(QByteArray(
        "[MSG:Mode=AP:SSDI=Laser_39004:IP=192.168.4.1]\n"
        "ok\n"
        "[VER:1.1h.2023112002:]\n[OPT:VMPH,63,256]\n"));
    transport.simulateReceive(QByteArray("$30=1000.000\n$32=1\n$110=30000.000\n$130=301.000\nok\n"));
    BOOST_TEST(infoSpy.count() == 0); // still streaming -- not finished yet

    QTest::qWait(700); // idle long enough for the read to settle
    BOOST_TEST(infoSpy.count() == 1);

    BOOST_TEST(session.firmware().buildInfo == QString("1.1h.2023112002:"));
    BOOST_TEST(session.firmware().options == QString("VMPH,63,256"));
    BOOST_TEST(*session.settings().maxSpindleSpeed() == 1000.0);
    BOOST_TEST(*session.settings().maxXFeedRate() == 30000.0);
    BOOST_TEST(*session.settings().maxXTravel() == 301.0);
    BOOST_TEST(*session.settings().laserModeEnabled() == true);
}

BOOST_AUTO_TEST_CASE(no_job_byte_is_sent_before_validation_completes)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.connectDevice(); // Connected only -- ladder not finished

    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<EmptySource>();

    BOOST_TEST(!session.submit(job));
}

BOOST_AUTO_TEST_CASE(forward_buffer_never_exceeds_the_device_window)
{
    MockTransport transport;
    GrblDialect dialect = grbl11Dialect();
    dialect.defaultPlanningBufferBytes = 20; // small window -- easy to exceed if the check is wrong
    GrblSession session(&transport, makeProfile(), dialect);
    completeHandshake(session, transport);
    transport.clearSent();

    struct LineSource : IChunkSource {
        std::vector<QByteArray> lines = {"G1 X1\n", "G1 X2\n", "G1 X3\n",
                                         "G1 X4\n", "G1 X5\n", "G1 X6\n"};
        std::size_t i = 0;
        bool hasNext() const override { return i < lines.size(); }
        QByteArray next() override { return lines[i++]; }
    };
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<LineSource>();

    BOOST_TEST(session.submit(job));
    BOOST_TEST(session.forwardBufferBytes() <= 20);
    BOOST_TEST(session.forwardBufferBytes() > 0);

    for (int i = 0; i < 6; ++i) {
        transport.simulateReceive(QByteArray("ok\n"));
        BOOST_TEST(session.forwardBufferBytes() <= 20);
    }
}

BOOST_AUTO_TEST_CASE(pause_resume_stop_use_the_realtime_channel_and_reset_clears_the_window)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    transport.clearSent();

    session.pause();
    BOOST_TEST(session.isPaused());
    BOOST_TEST(transport.sentRealtimeData() == QByteArray("!"));
    BOOST_TEST(transport.sentData().isEmpty());
    transport.clearSent();

    session.resume();
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(transport.sentRealtimeData() == QByteArray("~"));
    transport.clearSent();

    // Fill the forward buffer with a job, then abort it -- 0x18 must
    // clear both the pause flag and the entire forward buffer (§B.12).
    struct OneLineSource : IChunkSource {
        bool sent = false;
        bool hasNext() const override { return !sent; }
        QByteArray next() override { sent = true; return "G1 X10\n"; }
    };
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<OneLineSource>();
    session.submit(job);
    BOOST_TEST(session.forwardBufferBytes() > 0);

    session.stop();
    BOOST_TEST(transport.sentRealtimeData() == QByteArray(1, static_cast<char>(0x18)));
    BOOST_TEST(session.forwardBufferBytes() == 0);
    BOOST_TEST(!session.isPaused());
}

BOOST_AUTO_TEST_CASE(a_grbl_0_9_status_report_is_understood)
{
    // 0.9 and earlier used one flat comma list, with the coordinate
    // separators indistinguishable from the field separators. Parsed as
    // 1.1 the whole report lands in the state word, so the board reads as
    // "not idle" and its settings never get queried.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy infoSpy(&session, &GrblSession::infoReadFinished);

    session.connectDevice();
    transport.simulateReceive(QByteArray("<Idle,MPos:5.000,7.000,0.000,WPos:0.000,0.000,0.000>\n"));
    transport.clearSent();

    BOOST_TEST(session.connectionState() == ConnectionState::Ready);
    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(transport.sentData() == QByteArray("$I\n$$\n")); // Idle was recognised
    BOOST_TEST(infoSpy.count() == 0);
}

BOOST_AUTO_TEST_CASE(the_status_poll_keeps_running_after_validation)
{
    // GRBL only reports status when asked. Stopping the poll at validation
    // left the UI's position readout frozen on the handshake's one report.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(transport.sentRealtimeData().contains('?'));
}

BOOST_AUTO_TEST_CASE(connection_state_is_signalled_and_reads_ready_from_a_status_slot)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy stateSpy(&session, &IDeviceSession::connectionStateChanged);

    // The status report that validates the session must not be emitted
    // before the stage moves, or an observer reacting to it reads
    // Validating and concludes the connection never came up.
    ConnectionState seenFromStatusSlot = ConnectionState::Disconnected;
    QObject::connect(&session, &IDeviceSession::statusChanged, &session,
                     [&](MachineStatus) { seenFromStatusSlot = session.connectionState(); });

    session.connectDevice();
    BOOST_TEST(stateSpy.count() == 1);
    BOOST_TEST(qvariant_cast<ConnectionState>(stateSpy.at(0).at(0)) == ConnectionState::Validating);

    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(stateSpy.count() == 2);
    BOOST_TEST(qvariant_cast<ConnectionState>(stateSpy.at(1).at(0)) == ConnectionState::Ready);
    BOOST_TEST(seenFromStatusSlot == ConnectionState::Ready);
}

BOOST_AUTO_TEST_CASE(a_reconnect_does_not_inherit_the_previous_streams_leftovers)
{
    // A wrong baud rate (or a board yanked mid-line) leaves a fragment
    // with no '\n' in the buffer. Kept across a reconnect it gets glued to
    // the next board's first line, so the welcome banner stops being
    // recognisable and the controller connects as unidentified.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());

    session.connectDevice();
    transport.simulateReceive(QByteArray("\xff\xfe garbage with no newline"));
    session.disconnectDevice();

    session.connectDevice();
    transport.simulateReceive(QByteArray("Grbl 1.1h ['$' for help]\n"));
    BOOST_TEST(session.firmware().name == QString("Grbl"));
    BOOST_TEST(session.firmware().version == QString("1.1h"));
}

BOOST_AUTO_TEST_CASE(unrelated_chatter_does_not_cut_the_settings_read_short)
{
    // Only a line that is part of the answer may shorten the generous
    // first-reply window to the short idle gap. An ESP32 board's
    // unsolicited [MSG:] blocks and the status poll's own replies used to
    // collapse it, ending the read before $$ had said anything.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy infoSpy(&session, &GrblSession::infoReadFinished);

    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(transport.sentData() == QByteArray("$I\n$$\n"));

    transport.simulateReceive(QByteArray("[MSG:Mode=AP:SSDI=Laser_39004:IP=192.168.4.1]\n"));
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|FS:0,0>\n"));
    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(infoSpy.count() == 0); // the window is still the long one

    transport.simulateReceive(QByteArray("$30=1000.000\nok\n"));
    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(infoSpy.count() == 1);
    BOOST_TEST(*session.settings().maxSpindleSpeed() == 1000.0);
}

BOOST_AUTO_TEST_CASE(build_info_names_the_firmware_when_no_welcome_arrives)
{
    // GRBL emits its banner once, at boot, so a port opened onto an
    // already-running board never sees one. connectDevice()'s soft reset
    // asks for a fresh banner; $I's [VER:] is the fallback for a board
    // that still does not send one.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());

    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    transport.simulateReceive(QByteArray("[VER:1.1h.20190825:]\n[OPT:VNM,35,255]\n"));

    BOOST_TEST(session.firmware().name == QString("Grbl"));
    BOOST_TEST(session.firmware().version == QString("1.1h"));
    BOOST_TEST(session.firmware().buildInfo == QString("1.1h.20190825:"));
}

BOOST_AUTO_TEST_CASE(a_welcome_on_a_live_connection_clears_the_flow_control_window)
{
    // A banner arriving on an established connection means the board
    // rebooted under us: the window it was tracking no longer exists, and
    // waiting for acks that will never come deadlocks the stream.
    MockTransport transport;
    GrblDialect dialect = grbl11Dialect();
    dialect.defaultPlanningBufferBytes = 20;
    GrblSession session(&transport, makeProfile(), dialect);
    QSignalSpy finishSpy(&session, &IDeviceSession::jobFinished);
    completeHandshake(session, transport);

    BOOST_TEST(session.submit(makeLineJob()));
    BOOST_TEST(session.forwardBufferBytes() > 0);

    transport.simulateReceive(QByteArray("Grbl 1.1h ['$' for help]\n"));
    BOOST_TEST(session.forwardBufferBytes() == 0);
    BOOST_TEST(finishSpy.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(qvariant_cast<JobOutcome>(finishSpy.at(0).at(0)))
               == static_cast<int>(JobOutcome::Faulted));
}

BOOST_AUTO_TEST_CASE(a_deliberate_disconnect_is_not_a_device_error)
{
    // The transport reports its own close() back through disconnected(),
    // which used to surface the user's own Disconnect as a failure.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy errorSpy(&session, &IDeviceSession::deviceError);

    completeHandshake(session, transport);
    session.disconnectDevice();

    BOOST_TEST(errorSpy.count() == 0);
    BOOST_TEST(session.connectionState() == ConnectionState::Disconnected);
    BOOST_TEST(!transport.isOpen());
}

BOOST_AUTO_TEST_CASE(an_unexpected_drop_is_a_device_error)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy errorSpy(&session, &IDeviceSession::deviceError);

    completeHandshake(session, transport);
    transport.simulateDisconnect(QStringLiteral("device removed"));

    BOOST_TEST(errorSpy.count() == 1);
    BOOST_TEST(session.connectionState() == ConnectionState::Disconnected);
}

BOOST_AUTO_TEST_CASE(the_connect_watchdog_gives_up_instead_of_polling_forever)
{
    // A port that opens onto something that is not a GRBL controller (or
    // onto the right board at the wrong baud rate) left the session
    // polling "?" with the UI stuck on "Validating…" for good.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy errorSpy(&session, &IDeviceSession::deviceError);

    session.setConnectTimeoutMs(300);
    session.connectDevice();
    BOOST_TEST(session.connectionState() == ConnectionState::Validating);

    QTest::qWait(600);
    BOOST_TEST(session.connectionState() == ConnectionState::Disconnected);
    BOOST_TEST(!transport.isOpen());
    BOOST_TEST(errorSpy.count() == 1);
}

BOOST_AUTO_TEST_CASE(the_settings_read_waits_for_a_state_that_can_answer_it)
{
    // A controller mid-run will not answer $$. Querying anyway gets an
    // error back and reports a controller with no settings; the previous
    // code never recorded the reported state, so this gate never engaged.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());

    session.connectDevice();
    transport.simulateReceive(QByteArray("<Run|MPos:1.000,2.000,0.000|FS:500,255>\n"));
    transport.clearSent();
    BOOST_TEST(session.connectionState() == ConnectionState::Ready);

    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(transport.sentData().isEmpty()); // still waiting for it to settle

    transport.simulateReceive(QByteArray("<Idle|MPos:1.000,2.000,0.000|FS:0,0>\n"));
    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(transport.sentData() == QByteArray("$I\n$$\n"));
}

BOOST_AUTO_TEST_CASE(a_controller_that_rejects_both_queries_does_not_stall_the_read)
{
    // Neither $I nor $$ supported: both close with "error:", so there is
    // nothing more coming and no reason to sit out the 10s first-reply
    // window before reporting a controller with no settings.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy infoSpy(&session, &GrblSession::infoReadFinished);

    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(transport.sentData() == QByteArray("$I\n$$\n"));

    transport.simulateReceive(QByteArray("error:1\nerror:1\n"));
    BOOST_TEST(infoSpy.count() == 0); // the idle gap still has to expire

    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(infoSpy.count() == 1);
    BOOST_TEST(session.settings().raw.isEmpty());
}

BOOST_AUTO_TEST_CASE(an_unsupported_dollar_i_does_not_truncate_a_slow_settings_dump)
{
    // The regression the ack counting must not reintroduce: $I answers
    // "error:" immediately while $$ takes seconds to say its first word.
    // One ack closed is not both, so the long window has to stand.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    QSignalSpy infoSpy(&session, &GrblSession::infoReadFinished);

    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);

    transport.simulateReceive(QByteArray("error:1\n")); // $I rejected
    QTest::qWait(kIdleWaitMs);                           // $$ still silent
    BOOST_TEST(infoSpy.count() == 0);

    transport.simulateReceive(QByteArray("$30=1000.000\n$32=1\nok\n"));
    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(infoSpy.count() == 1);
    BOOST_TEST(*session.settings().maxSpindleSpeed() == 1000.0);
    BOOST_TEST(*session.settings().laserModeEnabled() == true);
}

BOOST_AUTO_TEST_CASE(a_job_ack_never_touches_the_info_read)
{
    // Flow-control acks and the info read's acks are different things;
    // a streaming job's "ok"s must not count against $I/$$.
    MockTransport transport;
    GrblDialect dialect = grbl11Dialect();
    dialect.defaultPlanningBufferBytes = 20;
    GrblSession session(&transport, makeProfile(), dialect);
    QSignalSpy infoSpy(&session, &GrblSession::infoReadFinished);

    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    BOOST_TEST(session.submit(makeLineJob()));

    transport.simulateReceive(QByteArray("ok\nok\nok\n"));
    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(infoSpy.count() == 0); // the long window is untouched

    transport.simulateReceive(QByteArray("$30=800.000\nok\n"));
    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(infoSpy.count() == 1);
    BOOST_TEST(*session.settings().maxSpindleSpeed() == 800.0);
}

// Rec 13 (audit finding M7), second half: $22 refines BOTH homing
// capabilities. `homing` ("the controller accepts $H") was already detected;
// `physicalHoming` ("there are switches to home against") stayed hardcoded
// true, and that is the one JobValidator warns on -- so a machine whose
// firmware says it cannot home at all was still told it had not been homed,
// on every job, with no action available to fix it.
BOOST_AUTO_TEST_CASE(homing_disabled_in_the_firmware_disables_both_homing_capabilities)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.connectDevice();
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));

    // Before any settings reply: nothing is known, so the optimistic
    // default stands (detection, not assumption -- §D.2).
    BOOST_TEST(session.capabilities().homing);
    BOOST_TEST(session.capabilities().physicalHoming);

    transport.simulateReceive(QByteArray("$22=0\n"));
    BOOST_TEST(!session.capabilities().homing);
    BOOST_TEST(!session.capabilities().physicalHoming);

    transport.simulateReceive(QByteArray("$22=1\n"));
    BOOST_TEST(session.capabilities().homing);
    BOOST_TEST(session.capabilities().physicalHoming);
}

// `$H` WAITS FOR A MACHINE THAT IS STILL MOVING.
//
// grblHAL refuses a homing command outside Idle/Alarm with error:8, and even
// in Idle its homing cycle requires an empty planner -- so a Home clicked
// while a jog or a frame move is still travelling used to go out and come
// back as a bare "GRBL error 8". None of those moves holds the job lane, so
// canSendManualCommand() does not catch them.
//
// The request waits for one status report rather than being refused on the
// spot, because the state this session knows can be a poll interval old and
// a Home a moment after a jog ended is a legitimate one.
BOOST_AUTO_TEST_CASE(a_homing_command_waits_for_the_machine_to_stop_moving)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    // The machine is travelling.
    transport.simulateReceive(QByteArray("<Run|MPos:10.000,10.000,0.000>\n"));
    transport.clearSent();

    session.home();
    // Nothing on the command lane, and a status request -- which rides the
    // realtime lane, hence sentRealtimeData() -- asked for straight away so
    // the answer does not wait out a whole poll interval.
    BOOST_TEST(!transport.sentData().contains("$H"));
    BOOST_TEST(transport.sentRealtimeData().contains("?"));

    // The move finished: NOW it goes out.
    transport.simulateReceive(QByteArray("<Idle|MPos:10.000,10.000,0.000>\n"));
    BOOST_TEST(transport.sentData().contains("$H"));
}

// And it is answered by ONE report, whatever that report says: a Home is not
// something to carry out minutes later, when the operator has moved on.
BOOST_AUTO_TEST_CASE(a_deferred_homing_command_is_dropped_if_the_machine_is_still_busy)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy errorSpy(&session, &IDeviceSession::deviceError);

    transport.simulateReceive(QByteArray("<Run|MPos:10.000,10.000,0.000>\n"));
    transport.clearSent();
    session.home();

    transport.simulateReceive(QByteArray("<Run|MPos:11.000,10.000,0.000>\n"));
    BOOST_TEST(!transport.sentData().contains("$H"));
    BOOST_TEST(errorSpy.count() == 1); // the operator is told why, not left guessing

    // Dropped, not queued: a later Idle report does not fire it.
    transport.simulateReceive(QByteArray("<Idle|MPos:11.000,10.000,0.000>\n"));
    BOOST_TEST(!transport.sentData().contains("$H"));
}

// An ALARM counts as stopped: `$H` is one of the two ways out of one, and the
// firmware's own gate admits it there for exactly that reason. Refusing it
// would strand a homing machine with no way back.
BOOST_AUTO_TEST_CASE(a_homing_command_is_sent_straight_away_while_alarmed)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    transport.simulateReceive(QByteArray("<Alarm|MPos:10.000,10.000,0.000>\n"));
    transport.clearSent();

    session.home();
    BOOST_TEST(transport.sentData().contains("$H"));
}

// A homing cycle is reported finished by the `ok` that answers `$H`, not by
// a status word. `$H` blocks grbl until the cycle is over, so that `ok` IS
// the completion -- and it is the only account of it that does not depend on
// a status poll landing inside the cycle, which on a small bed (or on the
// virtual machine, whose cycle is shorter than one poll interval) it does
// not. Without this, "Machine has not been homed" survived every successful
// Home for the rest of the session.
BOOST_AUTO_TEST_CASE(the_ok_that_answers_a_homing_command_reports_the_cycle_finished)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy homedSpy(&session, &IDeviceSession::homingFinished);

    session.home();
    BOOST_TEST(transport.sentData().contains("$H"));
    // Nothing yet: the cycle is still running. A status report arriving
    // meanwhile is not an answer to it either.
    transport.simulateReceive(QByteArray("<Home|MPos:-12.000,-12.000,0.000>\n"));
    BOOST_TEST(homedSpy.count() == 0);

    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 1);

    // And exactly once: the next `ok` belongs to something else.
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 1);
}

// The other half: a cycle that FAILED (a switch that never closed -- ALARM:9)
// leaves the machine position unknown, which is the opposite of homed.
BOOST_AUTO_TEST_CASE(a_homing_cycle_that_alarms_is_not_reported_as_finished)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy homedSpy(&session, &IDeviceSession::homingFinished);

    session.home();
    transport.simulateReceive(QByteArray("ALARM:9\n"));
    BOOST_TEST(homedSpy.count() == 0);
    // The alarm consumed the outstanding cycle: the `ok` that follows a
    // later `$X` is not a homing completion.
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 0);
}

// A manual move (jog/frame/moveTo) leaves m_lastStatusMajor on the previous
// Idle until the next poll arrives, so clicking Home immediately after a jog
// must verify via `?` rather than blindly sending `$H` into a moving machine.
BOOST_AUTO_TEST_CASE(a_homing_command_after_a_jog_verifies_idle_before_sending)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy errorSpy(&session, &IDeviceSession::deviceError);

    session.jog(10000, 0, 0, std::nullopt);
    transport.clearSent();

    session.home();
    BOOST_TEST(!transport.sentData().contains("$H"));
    BOOST_TEST(transport.sentRealtimeData().contains("?"));

    // Still jogging: rejected cleanly.
    transport.simulateReceive(QByteArray("<Jog|MPos:2.000,0.000,0.000>\n"));
    BOOST_TEST(!transport.sentData().contains("$H"));
    BOOST_TEST(errorSpy.count() == 1);

    // Once Idle with an empty planner, a new Home request goes out.
    transport.simulateReceive(QByteArray("ok\n<Idle|MPos:10.000,0.000,0.000|Bf:15,128>\n"));
    transport.clearSent();
    session.home();
    BOOST_TEST(transport.sentData().contains("$H"));
}

// Even in Idle, grblHAL's homing cycle requires an empty planner (`Bf:`).
BOOST_AUTO_TEST_CASE(a_deferred_homing_command_rejects_idle_with_non_empty_planner)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy errorSpy(&session, &IDeviceSession::deviceError);

    // Establish planner depth = 15, then start moving.
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|Bf:15,128>\n"));
    transport.simulateReceive(QByteArray("<Run|MPos:1.000,0.000,0.000|Bf:12,128>\n"));
    transport.clearSent();

    session.home();
    BOOST_TEST(!transport.sentData().contains("$H"));
    BOOST_TEST(transport.sentRealtimeData().contains("?"));

    // Idle reported while blocks are still queued in the planner.
    transport.simulateReceive(QByteArray("<Idle|MPos:1.000,0.000,0.000|Bf:13,128>\n"));
    BOOST_TEST(!transport.sentData().contains("$H"));
    BOOST_TEST(errorSpy.count() == 1);
}

// Stop (0x18) and unexpected controller resets abort any in-flight homing
// cycle and cancel any deferred Home request.
BOOST_AUTO_TEST_CASE(stop_and_unexpected_reset_cancel_pending_and_deferred_homing)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy homedSpy(&session, &IDeviceSession::homingFinished);

    // Case 1: Stop during an active `$H` clears the pending homing ack so a
    // later unrelated `ok` cannot falsely claim the machine homed.
    session.home();
    BOOST_REQUIRE(transport.sentData().contains("$H"));
    session.stop();
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 0);

    // Case 2: Stop while a deferred Home is waiting for `?` drops the request
    // so the post-reset Idle report does not trigger `$H`.
    transport.simulateReceive(QByteArray("<Run|MPos:5.000,5.000,0.000>\n"));
    transport.clearSent();
    session.home();
    BOOST_REQUIRE(!transport.sentData().contains("$H"));
    session.stop();
    transport.clearSent();
    transport.simulateReceive(QByteArray("<Idle|MPos:5.000,5.000,0.000>\n"));
    BOOST_TEST(!transport.sentData().contains("$H"));

    // Case 3: Unexpected reboot (Welcome banner) mid-homing also clears it.
    session.home();
    BOOST_REQUIRE(transport.sentData().contains("$H"));
    transport.simulateReceive(QByteArray("Grbl 1.1h ['$' for help]\n"));
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 0);
}

// An `ok` answering an earlier command (e.g. `$X` or `$I`/`$$`) must never
// complete a `$H` queued behind it.
BOOST_AUTO_TEST_CASE(an_earlier_ok_in_flight_does_not_complete_homing_early)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy homedSpy(&session, &IDeviceSession::homingFinished);

    session.clearAlarm(); // sends `$X` without an `ok` yet
    session.home();       // sends `$H` behind it
    BOOST_REQUIRE(transport.sentData().contains("$X"));
    BOOST_REQUIRE(transport.sentData().contains("$H"));
    transport.clearSent();

    // First `ok` belongs to `$X`, not `$H`.
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 0);

    // Second `ok` belongs to `$H`: completes homing and polls `?` right away.
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 1);
    BOOST_TEST(transport.sentRealtimeData().contains("?"));
}

// Single-axis console homing (`$HX`/`$HY`/`$HZ`) leaves the remaining axes
// unhomed, so its `ok` must not report the whole machine homed.
BOOST_AUTO_TEST_CASE(single_axis_homing_does_not_report_full_machine_homed)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy homedSpy(&session, &IDeviceSession::homingFinished);

    BOOST_REQUIRE(session.sendConsoleCommand(QStringLiteral("$HX")));
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 0);

    // Full `$H` typed into the console DOES count.
    BOOST_REQUIRE(session.sendConsoleCommand(QStringLiteral("$H")));
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(homedSpy.count() == 1);
}

// Position reports taken mid-homing carry a search distance from a re-zeroed
// frame, not a bed coordinate, so neither the UI nor the safety guard adopts them.
BOOST_AUTO_TEST_CASE(mid_homing_position_reports_are_suppressed)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    QSignalSpy posSpy(&session, &IDeviceSession::positionChanged);
    QSignalSpy zSpy(&session, &IDeviceSession::zPositionChanged);

    transport.simulateReceive(QByteArray("<Home|MPos:-45.000,-30.000,-5.000>\n"));
    BOOST_TEST(posSpy.count() == 0);
    BOOST_TEST(zSpy.count() == 0);
    // Safety guard kept the pre-homing reported position (0,0), not (-45,-30).
    BOOST_REQUIRE(session.safetyGuard().reportedPosition().x.has_value());
    BOOST_TEST(*session.safetyGuard().reportedPosition().x == 0.0);
    BOOST_TEST(*session.safetyGuard().reportedPosition().y == 0.0);
}

// ── §C: the planner buffer, asked for and watched ──────────────────────
//
// `Bf:` is the one field that separates what the controller has ANSWERED
// from what it has CUT, and grbl 1.1 ships with it off ($10=1 is position
// only). Everything below pins the two halves of that: asking for the
// field, and treating a planner that has run dry while the job still has
// lines to send as a safety condition rather than as progress.

namespace {

// A stream long enough that the 127-byte window cannot hold all of it, so
// `hasNext()` is still true while the first lines are in flight -- which is
// the "lines still to send" half of the starvation condition. `first` goes
// out ahead of the motion lines, for the cases that need the controller to
// be sitting on a synchronized command.
struct LongLineSource : IChunkSource {
    explicit LongLineSource(QByteArray first = {}) 
    {
        if (!first.isEmpty()) lines.push_back(std::move(first));
        for (int i = 0; i < 60; ++i)
            lines.push_back(QStringLiteral("G1 X%1\n").arg(i).toUtf8());
    }
    std::vector<QByteArray> lines;
    std::size_t i = 0;
    bool hasNext() const override { return i < lines.size(); }
    QByteArray next() override { return lines[i++]; }
    int totalHint() const override { return static_cast<int>(lines.size()); }
};

std::shared_ptr<CompiledJob> makeLongJob(QByteArray first = {})
{
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<LongLineSource>(std::move(first));
    return job;
}

// A report that says "idle, nothing queued" on a board whose planner holds
// 15 blocks -- the dry-planner reading.
const QByteArray kDryPlannerReport = "<Idle|MPos:0.000,0.000,0.000|Bf:15,128>\n";

// The same board, working: 4 blocks still free out of 15.
const QByteArray kBusyPlannerReport = "<Run|MPos:1.000,0.000,0.000|Bf:4,100>\n";

// THE STUTTER READING: the head is moving, so this is not a dry planner by
// the Idle test -- but there is exactly ONE block queued behind it out of
// fifteen, which is a machine accelerating out of a stop it should never
// have made.
const QByteArray kStutterReport = "<Run|MPos:1.000,0.000,0.000|Bf:14,120>\n";

// A dwell followed by lines no single short write can finish. Streamed
// through a port capped at exactly the dwell's length, that gives the one
// state the stutter signature has to be shielded from: a SYNCHRONIZED line
// in flight, alone in an otherwise empty window, with the stream still full
// of work behind it.
const QByteArray kDwellLine = "G4 P2.000\n";

struct DwellThenLongLinesSource : IChunkSource {
    DwellThenLongLinesSource()
    {
        lines.push_back(kDwellLine);
        for (int i = 0; i < 20; ++i)
            lines.push_back(QStringLiteral("G1 X%1.000 Y%1.000 F600\n")
                                .arg(i, 2, 10, QLatin1Char('0')).toUtf8());
    }
    std::vector<QByteArray> lines;
    std::size_t i = 0;
    bool hasNext() const override { return i < lines.size(); }
    QByteArray next() override { return lines[i++]; }
    int totalHint() const override { return static_cast<int>(lines.size()); }
};

std::shared_ptr<CompiledJob> makeDwellThenLongLinesJob()
{
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<DwellThenLongLinesSource>();
    return job;
}

// Establishes the planner depth the way a real connection does: an idle
// controller reports its whole buffer free, so the deepest figure ever seen
// IS the depth. No $398 query, and correct on a grbl 1.1 board that has no
// such setting.
void completeHandshakeWithBufferReports(GrblSession& session, MockTransport& transport)
{
    session.connectDevice();
    transport.simulateReceive(kDryPlannerReport);
    transport.clearSent();
}

} // namespace

BOOST_AUTO_TEST_CASE(the_buffer_state_field_is_asked_for_once_the_settings_are_in)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshakeWithBufferReports(session, transport);

    QTest::qWait(kDrainWaitMs); // $I/$$ go out
    transport.clearSent();
    // $10=1 is grbl 1.1's own default: position type only, no buffer state.
    transport.simulateReceive(QByteArray("$10=1\n$30=1000.000\nok\nok\n"));
    QTest::qWait(kIdleWaitMs); // the read settles, and the request follows it

    // Bit 1 OR-ed in, bit 0 left exactly as the board had it.
    BOOST_TEST(transport.sentData() == QByteArray("$10=3\n"));
}

BOOST_AUTO_TEST_CASE(a_controller_already_reporting_its_buffer_is_left_alone)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshakeWithBufferReports(session, transport);

    QTest::qWait(kDrainWaitMs);
    transport.clearSent();
    transport.simulateReceive(QByteArray("$10=3\n$30=1000.000\nok\nok\n"));
    QTest::qWait(kIdleWaitMs);

    // Nothing written: the one justification for touching the operator's
    // settings is that the field is missing.
    BOOST_TEST(transport.sentData().isEmpty());
}

BOOST_AUTO_TEST_CASE(an_unread_status_mask_is_not_guessed_at)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshakeWithBufferReports(session, transport);

    QTest::qWait(kDrainWaitMs);
    transport.clearSent();
    // A board that answers the settings query with nothing useful: $10 is
    // unknown, so OR-ing into it would be inventing the rest of the mask.
    transport.simulateReceive(QByteArray("error:1\nerror:1\n"));
    QTest::qWait(kIdleWaitMs);

    BOOST_TEST(transport.sentData().isEmpty());
}

BOOST_AUTO_TEST_CASE(a_planner_that_has_run_dry_mid_job_holds_the_machine)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0); // this case is about the planner, not the watchdog
    completeHandshakeWithBufferReports(session, transport);
    BOOST_TEST(session.plannerDepth() == 15);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    BOOST_TEST(session.submit(makeLongJob()));
    transport.clearSent();

    // One report is a sample, not evidence: an automatic feed hold stops a
    // machine with material under it.
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.starvedReports() == 1);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);

    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.isPaused());
    BOOST_TEST(heldSpy.count() == 1);
    // The brake goes out on the realtime lane, ahead of the job bytes still
    // in the window -- and with laser mode on, '!' is what blanks the beam.
    BOOST_TEST(transport.sentRealtimeData().contains('!'));
    // Held, not ended: Resume and Stop are both still the operator's.
    BOOST_TEST(session.starvedReports() == 0);
}

// THE DETECTION WINDOW ITSELF, which is the only reason any of the above is
// a safety feature rather than a diagnostic. Two reports at the old 1 Hz
// running cadence was two full SECONDS of a stationary beam; the hold is
// only worth sending if it arrives while the material is still salvageable.
// Pinned behaviourally rather than by reading kRunningPollMs, since what
// matters is how many reports the session asks for in that time.
BOOST_AUTO_TEST_CASE(a_streaming_job_is_polled_fast_enough_to_hold_within_600ms)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);
    BOOST_TEST(session.submit(makeLongJob()));
    transport.clearSent();

    QTest::qWait(600);

    // kStarvationReports polls inside 600 ms, so the evidence a hold needs
    // can be complete before the beam has burned through thin stock. At the
    // cadence this replaces, 600 ms bought a single poll.
    BOOST_TEST(transport.sentRealtimeData().count('?') >= GrblSession::kStarvationReports);
}

BOOST_AUTO_TEST_CASE(a_working_planner_resets_the_starvation_evidence)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);
    BOOST_TEST(session.submit(makeLongJob()));

    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.starvedReports() == 1);
    transport.simulateReceive(kBusyPlannerReport); // the machine caught up
    BOOST_TEST(session.starvedReports() == 0);
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.starvedReports() == 1);
    BOOST_TEST(!session.isPaused()); // never two in a row
}

// Both halves of `Bf:` reach the stream's own vitals, and a hold says what
// the stream looked like when it fired -- which is the only way an operator
// or support can tell a host that cannot generate G-code fast enough from a
// serial line that cannot carry it.
BOOST_AUTO_TEST_CASE(stream_health_carries_both_buffer_figures_and_counts_holds)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    // Nothing is held yet, and the RX figure is the board's own.
    GrblSession::StreamHealth health = session.streamHealth();
    BOOST_TEST(health.plannerDepth == 15);
    BOOST_TEST(health.plannerBlocksFree == 15);
    BOOST_TEST(health.rxBytesFree == 128);
    BOOST_TEST(health.rxWindowBytes == 127);
    BOOST_TEST(health.starvationHolds == 0);

    BOOST_TEST(session.submit(makeLongJob()));
    transport.simulateReceive(kBusyPlannerReport); // Bf:4,100
    health = session.streamHealth();
    BOOST_TEST(health.plannerBlocksFree == 4);
    BOOST_TEST(health.rxBytesFree == 100);
    BOOST_TEST(health.linesInFlight > 1);
    BOOST_TEST(health.forwardBufferBytes > 0);

    transport.simulateReceive(kDryPlannerReport);
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.isPaused());
    BOOST_TEST(session.streamHealth().starvationHolds == 1);
}

// A board that reports `Bf:` with one field only has not said how much RX it
// has free, and absent is not zero -- the figure stays unknown rather than
// becoming a lie in a hold notice.
BOOST_AUTO_TEST_CASE(an_unreported_rx_figure_stays_unknown_in_stream_health)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|Bf:15>\n"));

    const GrblSession::StreamHealth health = session.streamHealth();
    BOOST_TEST(health.plannerBlocksFree == 15);
    BOOST_TEST(health.rxBytesFree == -1);
}

// ── The stutter signature (04-p1-starvation-safety.md, level 2) ───────
//
// Everything above needs the planner at its CEILING on two reports IN A ROW.
// A host delivering a handful of lines a second never shows that: the planner
// flickers between empty and one queued block, every `Run` report resets the
// counter, and the head stops and restarts at every pixel under a live beam
// with nothing watching. These four pin the second signature and, just as
// importantly, the three readings that look exactly like it and must not be
// held.

BOOST_AUTO_TEST_CASE(a_stream_that_oscillates_between_dry_and_one_block_is_still_held)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    // A port that accepts nothing at all: the bytes never reach the wire, so
    // this end cannot keep even one line in flight while sixty are still to
    // send -- which is what separates a starved host from a slow machine.
    transport.setWriteStalled(true);
    BOOST_TEST(session.submit(makeLongJob()));
    BOOST_TEST(session.forwardBufferBytes() == 0);

    for (int i = 0; i < GrblSession::kStutterReports; ++i) {
        BOOST_TEST(!session.isPaused());
        transport.simulateReceive(i % 2 == 0 ? kStutterReport : kDryPlannerReport);
        // Never two dry reports in a row, which is all the first signature
        // can see -- so if this holds, it is the second one that did it.
        BOOST_TEST(session.starvedReports() < GrblSession::kStarvationReports);
    }

    BOOST_TEST(session.isPaused());
    BOOST_REQUIRE(heldSpy.count() == 1);
    BOOST_TEST(transport.sentRealtimeData().contains('!'));
    // Reported in the stutter's own words: a stream that never kept up is a
    // different thing for the operator to go and fix than one that stopped.
    BOOST_TEST(heldSpy.at(0).at(0).toString().contains(QStringLiteral("too slowly")));
}

BOOST_AUTO_TEST_CASE(a_slow_cut_with_a_loaded_window_is_never_held)
{
    // THE FALSE POSITIVE THE LOW-WATER MARK HAD TO BE WRITTEN AROUND. A
    // 200 mm cut at 5 mm/s is forty seconds of motion in four planner
    // blocks, so `Bf:` reads almost exactly like a stuttering raster for the
    // whole move. What tells them apart is WHERE the backlog is: here the RX
    // window is loaded and the host is waiting on the board, which is a
    // machine cutting as fast as it can.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    BOOST_TEST(session.submit(makeLongJob()));
    BOOST_TEST(session.forwardBufferBytes() > session.rxWindowBytes() / 2);

    for (int i = 0; i < 4 * GrblSession::kStutterReports; ++i)
        transport.simulateReceive(kStutterReport);

    BOOST_TEST(session.stutterReports() == 0);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);
}

BOOST_AUTO_TEST_CASE(the_last_lines_of_a_job_are_not_starvation)
{
    // The gap `m_draining` alone did not cover: it is set only once the LAST
    // line has been ANSWERED, so the stretch between a stream running out
    // and its window emptying was still being judged -- and a job's final
    // moves drain the planner on their way to finishing. What says this job
    // is not starving is that this end has nothing left to send.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    QSignalSpy finishedSpy(&session, &GrblSession::jobFinished);
    BOOST_TEST(session.submit(makeLineJob())); // three lines, all of them fit
    transport.simulateReceive(QByteArray("ok\nok\n")); // one still outstanding
    BOOST_TEST(session.forwardBufferBytes() > 0);

    for (int i = 0; i < 4; ++i) transport.simulateReceive(kDryPlannerReport);

    BOOST_TEST(session.starvedReports() == 0);
    BOOST_TEST(session.stutterReports() == 0);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);
    BOOST_TEST(finishedSpy.count() == 0); // nor over: one line is unanswered
}

BOOST_AUTO_TEST_CASE(a_dwell_shields_the_stutter_signature_too)
{
    // The dwell false positive again, against the SECOND signature, where it
    // is worse: grbl drains its planner before answering a `G4`, and a port
    // that can only take part of a line leaves that dwell alone in the
    // window -- the exact reading a starved host gives. `m_synchronizingLines`
    // has to blind both counters, not just the first.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    transport.setMaxWriteBytes(kDwellLine.size()); // the dwell whole, then a fragment
    BOOST_TEST(session.submit(makeDwellThenLongLinesJob()));
    BOOST_TEST(transport.sentData().startsWith(kDwellLine));
    BOOST_TEST(session.forwardBufferBytes() == static_cast<int>(kDwellLine.size()));

    for (int i = 0; i < 2 * GrblSession::kStutterReports; ++i)
        transport.simulateReceive(kStutterReport);
    BOOST_TEST(session.stutterReports() == 0);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);

    // Once the dwell is answered the window holds motion only, the port is
    // still taking a fragment at a time, and the same reports mean what they
    // say.
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(session.forwardBufferBytes() == 0);
    for (int i = 0; i < GrblSession::kStutterReports - 1; ++i) {
        transport.simulateReceive(kStutterReport);
        BOOST_TEST(!session.isPaused());
    }
    transport.simulateReceive(kStutterReport);
    BOOST_TEST(session.isPaused());
    BOOST_TEST(heldSpy.count() == 1);
}

BOOST_AUTO_TEST_CASE(hardware_hold_door_or_alarm_does_not_trigger_stutter_starvation)
{
    // A physical feed-hold button, an open safety door, or an alarm already
    // stopped motion on the board without setting m_paused in this session.
    // Even if the host window is empty at the time, none of those states may
    // accumulate stutter reports or emit a bogus "fed too slowly" hold.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    transport.setWriteStalled(true);
    BOOST_TEST(session.submit(makeLongJob()));
    BOOST_TEST(session.forwardBufferBytes() == 0);

    for (int i = 0; i < 2 * GrblSession::kStutterReports; ++i) {
        transport.simulateReceive(QByteArray("<Hold:0|MPos:0.000,0.000,0.000|Bf:15,128>\n"));
        transport.simulateReceive(QByteArray("<Door:1|MPos:0.000,0.000,0.000|Bf:15,128>\n"));
        transport.simulateReceive(QByteArray("<Alarm|MPos:0.000,0.000,0.000|Bf:15,128>\n"));
    }

    BOOST_TEST(session.starvedReports() == 0);
    BOOST_TEST(session.stutterReports() == 0);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);
}

BOOST_AUTO_TEST_CASE(a_single_line_blocked_by_rx_window_is_not_stutter_starvation)
{
    // One line in flight whose byte count is below half the 127-byte RX window
    // (58 bytes) while the next pending line (72 bytes) cannot fit beside it
    // (58 + 72 = 130 > 127). The host filled the window as far as flow control
    // allows, so a slow cut here must not trip the stutter detector.
    struct WindowBlockedSource : IChunkSource {
        std::vector<QByteArray> lines{
            "G1 X10.0000 Y10.0000 F300 S500 ; first slow vector segment\n",
            "G1 X20.0000 Y20.0000 F300 S500 ; second line too long to share 127 bytes\n",
            "G1 X30.0000 Y20.0000 F300 S500\n",
        };
        std::size_t i = 0;
        bool hasNext() const override { return i < lines.size(); }
        QByteArray next() override { return lines[i++]; }
        int totalHint() const override { return static_cast<int>(lines.size()); }
    };

    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<WindowBlockedSource>();
    BOOST_TEST(session.submit(job));

    const GrblSession::StreamHealth health = session.streamHealth();
    BOOST_TEST(health.linesInFlight == 1);
    BOOST_TEST(health.forwardBufferBytes * 2 < health.rxWindowBytes);

    for (int i = 0; i < 2 * GrblSession::kStutterReports; ++i)
        transport.simulateReceive(kStutterReport);

    BOOST_TEST(session.stutterReports() == 0);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);
}

BOOST_AUTO_TEST_CASE(resuming_from_hold_restores_running_poll_cadence_and_clears_pre_pause_evidence)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    BOOST_TEST(session.submit(makeLongJob()));

    // Pre-pause starvation evidence must not carry across a pause/resume cycle
    // even when no status report arrives while paused.
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.starvedReports() == 1);
    session.pause();
    BOOST_TEST(session.starvedReports() == 0);
    session.resume();
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.starvedReports() == 1);
    BOOST_TEST(!session.isPaused());

    // Pause again and let the controller report Hold (switching the poll timer
    // to kHoldPollMs = 2000 ms). Resuming must immediately restore the 250 ms
    // running cadence rather than leaving starvation detection blind for 2 s.
    session.pause();
    transport.simulateReceive(QByteArray("<Hold:0|MPos:0.000,0.000,0.000|Bf:15,128>\n"));
    transport.clearSent();

    session.resume();
    BOOST_TEST(transport.sentRealtimeData() == QByteArray("~"));
    transport.clearSent();

    QTest::qWait(600);
    BOOST_TEST(transport.sentRealtimeData().count('?') >= GrblSession::kStarvationReports);
}

BOOST_AUTO_TEST_CASE(stream_health_console_notice_is_logged_and_rate_survives_pause)
{
    DeviceConsoleLog log;
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setConsoleLog(&log);
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    BOOST_TEST(session.submit(makeLongJob()));
    for (int i = 0; i < 10; ++i) transport.simulateReceive(QByteArray("ok\n"));
    QTest::qWait(1050);
    transport.simulateReceive(kBusyPlannerReport);
    const double activeRate = session.streamHealth().linesPerSecond;
    BOOST_TEST(activeRate > 0.0);

    // Trigger a hold and verify both the console diagnostic line and that a
    // subsequent Hold report while paused does not overwrite linesPerSecond
    // back to zero.
    transport.simulateReceive(kDryPlannerReport);
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.isPaused());

    const auto entries = log.snapshot();
    const bool hasHealthLine = std::any_of(entries.begin(), entries.end(),
        [](const DeviceConsoleLog::Event& e) {
            return e.text.contains(QByteArrayLiteral("Stream health at the hold:"));
        });
    BOOST_TEST(hasHealthLine);

    QTest::qWait(1050);
    transport.simulateReceive(QByteArray("<Hold:0|MPos:0.000,0.000,0.000|Bf:15,128>\n"));
    BOOST_TEST(session.streamHealth().linesPerSecond == activeRate);
}

BOOST_AUTO_TEST_CASE(a_dwell_the_job_asked_for_is_not_starvation)
{
    // THE FALSE POSITIVE THAT MATTERS. grbl synchronizes a dwell: it drains
    // the planner and comes to rest BEFORE answering the line. So a piercing
    // pause reports exactly what a starved stream reports -- idle, planner
    // empty, lines still to send -- and holding the job for it would stop
    // every job that uses one. What separates them is the line the
    // controller is still sitting on, which the session knows because the
    // safety guard already interpreted it on the way out.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    QSignalSpy finishedSpy(&session, &GrblSession::jobFinished);
    BOOST_TEST(session.submit(makeLongJob(QByteArray("G4 P2.000\n"))));
    // The dwell really is out and really is the line grbl owes an `ok` for:
    // without it the rest of this proves nothing.
    BOOST_TEST(transport.sentData().startsWith("G4 P2.000"));
    BOOST_TEST(finishedSpy.count() == 0);

    for (int i = 0; i < 4; ++i) transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.starvedReports() == 0);
    BOOST_TEST(session.stutterReports() == 0);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(heldSpy.count() == 0);
    BOOST_TEST(finishedSpy.count() == 0); // still streaming, not faulted
}

BOOST_AUTO_TEST_CASE(a_spindle_change_in_flight_is_not_starvation)
{
    // The same synchronization, on the line every job is full of: grbl
    // defers the `ok` of an M3/M4/M5 until the planner drains, which is why
    // the ack watchdog had to learn about it too.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);
    QSignalSpy finishedSpy(&session, &GrblSession::jobFinished);
    BOOST_TEST(session.submit(makeLongJob(QByteArray("M5\n"))));
    BOOST_TEST(transport.sentData().startsWith("M5"));

    for (int i = 0; i < 4; ++i) transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(finishedSpy.count() == 0);

    // Once it is answered, the window holds motion lines only and the same
    // reports mean what they say.
    transport.simulateReceive(QByteArray("ok\n"));
    transport.simulateReceive(kDryPlannerReport);
    transport.simulateReceive(kDryPlannerReport);
    BOOST_TEST(session.isPaused());
}

BOOST_AUTO_TEST_CASE(a_board_that_reports_no_buffer_state_is_never_held)
{
    // Degrades to what it was before: progress counts acknowledgements and
    // nothing watches the planner, because there is nothing to watch it
    // with. What it must NOT do is read "no field" as "no free blocks".
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshake(session, transport); // reports carry no Bf: at all
    BOOST_TEST(session.plannerDepth() == 0);
    BOOST_TEST(session.submit(makeLongJob()));

    for (int i = 0; i < 4; ++i)
        transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(session.starvedReports() == 0);
}

BOOST_AUTO_TEST_CASE(a_job_in_its_last_stretch_is_draining_not_starving)
{
    // The whole stream is out and answered and the machine is still working
    // through its planner: that is how a job ENDS. Reported as Completed,
    // never held.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy heldSpy(&session, &GrblSession::jobHeld);
    QSignalSpy finishedSpy(&session, &GrblSession::jobFinished);
    BOOST_TEST(session.submit(makeLineJob())); // three lines, all of them fit

    transport.simulateReceive(QByteArray("ok\nok\nok\n"));
    transport.simulateReceive(kDryPlannerReport);

    BOOST_TEST(heldSpy.count() == 0);
    BOOST_TEST(finishedSpy.count() == 1);
    // Parenthesised so BOOST_TEST compares rather than tries to print a
    // JobOutcome, which has no ostream insertion of its own.
    BOOST_TEST((finishedSpy.at(0).at(0).value<JobOutcome>() == JobOutcome::Completed));
}

BOOST_AUTO_TEST_CASE(a_late_status_mask_still_gets_the_request)
{
    // The settings dump is capped (kInfoMaxMs) and some boards are slow to
    // start it, so $10 can land after the read has already been declared
    // over. That is the second and last chance to ask -- and the request must
    // NOT go out while the read is still collecting, where its own `ok` would
    // be charged to one of $$'s.
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshakeWithBufferReports(session, transport);

    QTest::qWait(kDrainWaitMs);
    transport.clearSent();
    transport.simulateReceive(QByteArray("error:1\nerror:1\n")); // nothing answered
    QTest::qWait(kIdleWaitMs);
    BOOST_TEST(transport.sentData().isEmpty());

    // Arriving on its own, long after the read closed.
    transport.simulateReceive(QByteArray("$10=1\n"));
    BOOST_TEST(transport.sentData() == QByteArray("$10=3\n"));
}

// ─────────────────────────────────────────────────────────────────────
// 02-p0-execution-contracts.md §7-§9: the RX window, the pause gate and
// short writes. Everything above streams against the dialect table's
// guess; these are about the board's own numbers and about a port that
// does not take a whole line at once.
// ─────────────────────────────────────────────────────────────────────

// `$I`'s third field IS the board's serial buffer, and until it was read the
// dialect table's guess was the window for every board in a family. For
// grblHAL that guess was 255, which overflows an iMXRT/STM32 port built with
// 128 bytes -- and an overflowed GRBL RX buffer drops characters, so the line
// grbl executes is not the line that was sent.
BOOST_AUTO_TEST_CASE(the_rx_window_and_planner_depth_come_from_build_options)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile(), grblHalDialect());
    // The conservative fallback, before the board has said anything: grbl's
    // own floor, not grblHAL's optimistic default.
    BOOST_TEST(session.rxWindowBytes() == 127);
    BOOST_TEST(session.plannerDepth() == 0);

    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    transport.simulateReceive(QByteArray("[VER:1.1h.20190825:]\n[OPT:VNM,35,255]\n"));

    // One byte back for the terminator grbl counts.
    BOOST_TEST(session.rxWindowBytes() == 254);
    // And the planner is known before the first `Bf:` report ever arrives,
    // which is what progress and stall detection were dark without.
    BOOST_TEST(session.plannerDepth() == 35);

    // The stream really uses it: a board with more room than the fallback
    // allows gets more than the fallback's worth of G-code in flight.
    transport.clearSent();
    BOOST_TEST(session.submit(makeLongJob()));
    BOOST_TEST(session.forwardBufferBytes() > 127);
    BOOST_TEST(session.forwardBufferBytes() <= 254);
}

// The case the old hardcoded 255 corrupted: a grblHAL board that really does
// have 128 bytes. It says so, and the window follows it DOWN -- which is the
// half that matters, because an RX buffer streamed past its size drops
// characters and the line grbl runs is not the line that was sent.
//
// The dialect here carries the old optimistic 255 on purpose: the fallback
// came down to grbl's floor as part of the same fix, so a dialect already at
// 127 could not tell "the board's number was used" from "the fallback
// happened to agree".
BOOST_AUTO_TEST_CASE(a_small_buffered_grblhal_board_is_never_streamed_past_its_window)
{
    MockTransport transport;
    GrblDialect optimistic = grblHalDialect();
    optimistic.defaultPlanningBufferBytes = 255;
    GrblSession session(&transport, makeProfile(), optimistic);
    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    transport.simulateReceive(QByteArray("[OPT:V,15,128]\n"));
    BOOST_TEST(session.rxWindowBytes() == 127);

    transport.clearSent();
    BOOST_TEST(session.submit(makeLongJob()));
    BOOST_TEST(session.forwardBufferBytes() > 0);
    BOOST_TEST(session.forwardBufferBytes() <= 127);

    // And it stays inside it for the whole run, not only at the start.
    for (int i = 0; i < 40; ++i) {
        transport.simulateReceive(QByteArray("ok\n"));
        BOOST_TEST(session.forwardBufferBytes() <= 127);
    }
}

// A board whose `[OPT:...]` carries no buffer figure (or none this parse
// will believe) must leave the fallback alone rather than reading a flag
// string as a size.
BOOST_AUTO_TEST_CASE(build_options_without_usable_numbers_leave_the_fallback_alone)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile(), grblHalDialect());
    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    // Flags only, then a size below grbl's smallest real build.
    transport.simulateReceive(QByteArray("[OPT:VNM]\n[OPT:VNM,0,32]\n"));

    BOOST_TEST(session.rxWindowBytes() == 127);
    BOOST_TEST(session.plannerDepth() == 0);
}

// A 1 KB grblHAL buffer is real, and streaming against all of it is still
// refused: every byte queued in front of a realtime '!' or 0x18 is a byte the
// operator's brake waits behind (kMaxRxWindowBytes).
BOOST_AUTO_TEST_CASE(a_very_large_reported_buffer_is_capped)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile(), grblHalDialect());
    completeHandshake(session, transport);
    QTest::qWait(kDrainWaitMs);
    transport.simulateReceive(QByteArray("[OPT:VNS,100,1024,3,0]\n"));

    BOOST_TEST(session.rxWindowBytes() == 512);
    BOOST_TEST(session.plannerDepth() == 100);
}

// The `ok` of our own `$10=` write is the first moment `Bf:` can be
// reported, and it used to be followed by nothing: the next report was
// whatever the idle cadence produced, up to 5 s away. A job started inside
// that window ran with plannerDepth 0 -- which the session reads as "this
// board cannot report its planner" -- so it had no stall detection and
// counted acks for progress on a board that supports neither limitation.
BOOST_AUTO_TEST_CASE(the_buffer_report_request_is_followed_by_an_immediate_poll)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QTest::qWait(kDrainWaitMs);
    transport.simulateReceive(QByteArray("$10=1\n$30=1000.000\nok\nok\n"));
    QTest::qWait(kIdleWaitMs);
    transport.clearSent();
    BOOST_TEST(session.settings().statusReportMask().value_or(-1) == 1.0);

    // The board answers the write.
    transport.simulateReceive(QByteArray("ok\n"));

    BOOST_TEST(transport.sentRealtimeData() == QByteArray("?"));
    // ...and the mirror now agrees with the board rather than still holding
    // the value from before our own write.
    BOOST_TEST(session.settings().statusReportMask().value_or(-1) == 3.0);
}

// '!' stops grbl retiring lines, so the acks that pace the stream stop too --
// but the pump never checked, and the `ok` still in flight when the hold
// landed pumped another whole window of G-code at a machine the operator had
// just stopped. The starvation hold (noteStarvation()) went out the same
// hole, and that one exists precisely to stop feeding a controller that
// cannot keep up.
BOOST_AUTO_TEST_CASE(a_held_job_is_not_fed_and_resuming_feeds_it_again)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0); // this case is about the hold, not the watchdog
    completeHandshake(session, transport);

    BOOST_TEST(session.submit(makeLongJob()));
    const int streamedWhileRunning = session.forwardBufferBytes();
    BOOST_TEST(streamedWhileRunning > 0);

    session.pause();
    transport.clearSent();
    // Acks already on the wire when the hold landed. Each retires a line and
    // frees window; none of it may be refilled.
    for (int i = 0; i < 5; ++i) transport.simulateReceive(QByteArray("ok\n"));

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(session.forwardBufferBytes() < streamedWhileRunning);

    // Resuming has to restart the pump by hand: what normally restarts it is
    // an `ok`, and a held controller sends none.
    session.resume();
    BOOST_TEST(!transport.sentData().isEmpty());
    BOOST_TEST(session.forwardBufferBytes() > 0);
}

// A full kernel TX buffer accepts PART of a line and says so. That return
// value was ignored: the whole line was logged, pushed into the forward
// buffer and counted against the window, so grbl was left holding a
// fragment, the character accounting was permanently short by the missing
// bytes, and the next `ok` retired a line that never fully went out.
BOOST_AUTO_TEST_CASE(a_short_write_completes_the_line_without_corrupting_the_window)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshake(session, transport);
    transport.clearSent();

    // Three bytes per write, against 6-byte lines ("G1 X1\n").
    transport.setMaxWriteBytes(3);

    struct OneLineSource : IChunkSource {
        bool sent = false;
        bool hasNext() const override { return !sent; }
        QByteArray next() override { sent = true; return "G1 X1\n"; }
        int totalHint() const override { return 1; }
    };
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<OneLineSource>();

    BOOST_TEST(session.submit(job));
    // Half a line is on the wire and NOTHING is in the window: a fragment is
    // not a command grbl has been given, and counting it would both
    // under-report the bytes still to come and let an `ok` retire it.
    BOOST_TEST(transport.sentData() == QByteArray("G1 "));
    BOOST_TEST(session.forwardBufferBytes() == 0);

    // The retry finishes it, and only then is it a sent line.
    transport.setMaxWriteBytes(0);
    QTest::qWait(50);
    BOOST_TEST(transport.sentData() == QByteArray("G1 X1\n"));
    BOOST_TEST(session.forwardBufferBytes() == 6);

    // One ack, one line retired -- the accounting lands exactly on zero.
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(session.forwardBufferBytes() == 0);
}

// One flush per BURST, not per line (ITransport::flush()). The pump writes
// 1-N lines in a pass, and flushing each of them was a syscall and a kernel
// wake per G-code line at the rate a raster retires them.
BOOST_AUTO_TEST_CASE(a_burst_of_job_lines_is_flushed_once)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshake(session, transport);
    transport.clearSent();

    BOOST_TEST(session.submit(makeLongJob()));
    // The 127-byte window holds ~20 of these lines; all of them went out in
    // the one pass submit() made.
    BOOST_TEST(transport.sentData().count("G1 X") > 1);
    BOOST_TEST(transport.flushCount() == 1);
}

// A wedged port (returning 0 bytes on retries) must NOT reset the ack watchdog
// on every 1 ms retry -- both mid-line and at byte 0, the timeout must fire
// and fault the job instead of spinning at 1 kHz forever.
BOOST_AUTO_TEST_CASE(a_wedged_port_during_short_write_faults_on_ack_timeout)
{
    for (const bool stallFromByteZero : {false, true}) {
        MockTransport transport;
        GrblSession session(&transport, makeProfile());
        session.setAckTimeoutMs(50);
        completeHandshake(session, transport);
        transport.clearSent();

        if (stallFromByteZero) {
            transport.setWriteStalled(true);
        } else {
            transport.setMaxWriteBytes(3);
        }

        QSignalSpy finishedSpy(&session, &IDeviceSession::jobFinished);
        BOOST_TEST(session.submit(makeLongJob()));
        if (!stallFromByteZero) {
            BOOST_TEST(transport.sentData().size() == 3);
            transport.setWriteStalled(true);
        }

        BOOST_TEST(finishedSpy.wait(500));
        BOOST_REQUIRE(finishedSpy.count() == 1);
        const bool isFaulted =
            finishedSpy.at(0).at(0).value<JobOutcome>() == JobOutcome::Faulted;
        BOOST_TEST(isFaulted);
    }
}

// A stale pause left over before a fresh job submission must never silently
// block the new job from streaming.
BOOST_AUTO_TEST_CASE(a_stale_pause_does_not_block_a_fresh_job)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshake(session, transport);

    session.pause();
    BOOST_TEST(session.isPaused());
    transport.clearSent();

    BOOST_TEST(session.submit(makeLongJob()));
    BOOST_TEST(!session.isPaused());
    BOOST_TEST(!transport.sentData().isEmpty());
}

// Bf:<plannerFree>,<rxFree> exposes the controller's live RX free bytes for
// downstream flow-control diagnostics; absent is nullopt, not zero.
BOOST_AUTO_TEST_CASE(status_parser_extracts_rx_buffer_bytes_free_from_bf)
{
    const GrblParsedLine both =
        GrblStatusParser::parseLine(QStringLiteral("<Run|MPos:0,0,0|Bf:15,128>"));
    BOOST_TEST(both.hasBufferState);
    BOOST_TEST(both.plannerBlocksFree == 15);
    BOOST_REQUIRE(both.rxBufferBytesFree.has_value());
    BOOST_TEST(*both.rxBufferBytesFree == 128);

    const GrblParsedLine plannerOnly =
        GrblStatusParser::parseLine(QStringLiteral("<Run|MPos:0,0,0|Bf:15>"));
    BOOST_TEST(plannerOnly.hasBufferState);
    BOOST_TEST(!plannerOnly.rxBufferBytesFree.has_value());
}

// A lazy stream (totalHint() == -1, progressFraction() in 0..1) drives the
// progress bar monotonically without claiming 100% while the controller is
// still draining, then lands on 100% when the job finishes.
BOOST_AUTO_TEST_CASE(lazy_stream_reports_fractional_progress_and_caps_until_complete)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshake(session, transport);
    transport.clearSent();

    struct LazySource : IChunkSource {
        int index = 0;
        bool hasNext() const override { return index < 2; }
        QByteArray next() override
        {
            ++index;
            return index == 1 ? QByteArray("G0X1Y0\n") : QByteArray("G0X2Y0\n");
        }
        int totalHint() const override { return -1; }
        double progressFraction() const override { return index >= 2 ? 1.0 : 0.5 * index; }
    };

    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<LazySource>();

    std::vector<std::pair<int, int>> updates;
    QObject::connect(&session, &IDeviceSession::progressChanged,
                     [&](int done, int total) { updates.emplace_back(done, total); });
    QSignalSpy finishedSpy(&session, &IDeviceSession::jobFinished);

    BOOST_REQUIRE(session.submit(job));
    // Both lines were streamed into the RX window so progressFraction() is
    // already 1.0, yet the controller is still running: progress must stay
    // strictly below total until the planner finishes.
    transport.simulateReceive(QByteArray("ok\nok\n<Run|MPos:1.000,0.000,0.000|Bf:14,128>\n"));
    BOOST_REQUIRE(!updates.empty());
    BOOST_TEST(updates.back().second == 1000);
    BOOST_TEST(updates.back().first < updates.back().second);

    // Once Idle arrives with everything drained, finishActiveJob lands on 100%.
    transport.simulateReceive(QByteArray("<Idle|MPos:2.000,0.000,0.000|Bf:15,128>\n"));
    BOOST_REQUIRE(finishedSpy.count() == 1);
    BOOST_TEST(updates.back().first == updates.back().second);
}

// ─────────────────────────────────────────────────────────────────────
// The receive hot path (§P2). Mid-job, a bare `ok` skips the QString, the
// GrblStatusParser and the protocolLine signal and goes straight to the
// flow-control window -- so what has to be pinned is that the SHORTCUT and
// the full path account for a job identically, and that the console still
// has every line.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_burst_of_oks_in_one_chunk_retires_one_window_slot_each)
{
    DeviceConsoleLog log;
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setConsoleLog(&log);
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy protocolSpy(&session, &GrblSession::protocolLine);
    BOOST_TEST(session.submit(makeLongJob()));

    // What the window held after submit(), and what the console was told
    // about it: every line sent is a Sent entry, and none of them may have
    // gone out on the protocol lane.
    const int sentAtStart = static_cast<int>(transport.sentData().count('\n'));
    BOOST_TEST(sentAtStart > 0);
    BOOST_TEST(protocolSpy.count() == 0);
    transport.clearSent();
    // The handshake's own status report is a Response too, so what the
    // burst adds is measured from here rather than from zero.
    const quint64 beforeBurst = log.head();

    // THE SHAPE THAT MATTERS: several replies arriving glued together in a
    // single read, which is what a real port delivers at 115200 once the
    // controller is retiring lines faster than the reader wakes up. Each
    // one has to free exactly one slot, so three `ok`s send three lines.
    transport.simulateReceive(QByteArray("ok\r\nok\r\nok\r\n"));
    BOOST_TEST(transport.sentData().count('\n') == 3);
    // Still mid-job: nothing on the lane the console used to be on.
    BOOST_TEST(protocolSpy.count() == 0);

    // The console has all of it -- three responses, and a Sent for every
    // line that has gone out.
    quint64 cursor = beforeBurst;
    const std::vector<DeviceConsoleLog::Event> burst = log.readFrom(cursor);
    const auto countOf = [&burst](DeviceConsoleMessageKind kind) {
        return std::count_if(burst.begin(), burst.end(),
                             [kind](const DeviceConsoleLog::Event& e) { return e.kind == kind; });
    };
    BOOST_TEST(countOf(DeviceConsoleMessageKind::Response) == 3);
    BOOST_TEST(countOf(DeviceConsoleMessageKind::Sent) == 3);
    // Every line of the job, start to burst, is in the log as a Sent entry.
    const std::vector<DeviceConsoleLog::Event> entries = log.snapshot();
    BOOST_TEST(std::count_if(entries.begin(), entries.end(),
                             [](const DeviceConsoleLog::Event& e) {
                                 return e.kind == DeviceConsoleMessageKind::Sent;
                             }) == sentAtStart + 3);
    // As bytes, trimmed, exactly as the slow path would have logged them.
    const auto firstResponse = std::find_if(burst.begin(), burst.end(),
        [](const DeviceConsoleLog::Event& e) {
            return e.kind == DeviceConsoleMessageKind::Response;
        });
    BOOST_REQUIRE(firstResponse != burst.end());
    BOOST_TEST(firstResponse->text == QByteArray("ok"));
}

// Case and spelling: the fast path reproduces GrblStatusParser's own test
// for Ok, which is a case-insensitive match against exactly "ok". Anything
// else -- "ok:3", "okay", a status report -- has to take the slow path, or a
// line that means something would be answered as an acknowledgement.
BOOST_AUTO_TEST_CASE(only_an_exact_ok_takes_the_fast_path)
{
    DeviceConsoleLog log;
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setConsoleLog(&log);
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);
    BOOST_TEST(session.submit(makeLongJob()));
    transport.clearSent();

    // "OK" is still an ok.
    transport.simulateReceive(QByteArray("OK\r\n"));
    BOOST_TEST(transport.sentData().count('\n') == 1);
    transport.clearSent();

    // "okay" is GrblLineKind::Unknown: no slot freed, nothing sent.
    transport.simulateReceive(QByteArray("okay\r\n"));
    BOOST_TEST(transport.sentData().isEmpty());

    // And a status report mid-job is still parsed -- it is where progress
    // and starvation detection come from.
    QSignalSpy statusSpy(&session, &GrblSession::statusChanged);
    transport.simulateReceive(kBusyPlannerReport);
    BOOST_TEST(statusSpy.count() == 1);
}

// A chunk that does NOT end on a newline leaves a partial line behind, and
// the buffer is compacted once at the end of the loop instead of per line.
// What that must not do is lose the tail or re-read it.
BOOST_AUTO_TEST_CASE(a_reply_split_across_two_reads_is_assembled_exactly_once)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(0);
    completeHandshakeWithBufferReports(session, transport);
    BOOST_TEST(session.submit(makeLongJob()));
    transport.clearSent();

    // Two whole replies plus the first byte of a third.
    transport.simulateReceive(QByteArray("ok\r\nok\r\no"));
    BOOST_TEST(transport.sentData().count('\n') == 2);
    transport.clearSent();

    // The rest of it completes that third reply and no more.
    transport.simulateReceive(QByteArray("k\r\n"));
    BOOST_TEST(transport.sentData().count('\n') == 1);
}

// Outside a job the slow path still runs for `ok`, because there it closes
// an $I/$$/jog/$H -- and MachineEditScreen's $-write handshake is listening
// on protocolLine for exactly that.
BOOST_AUTO_TEST_CASE(an_ok_outside_a_job_still_reaches_the_protocol_lane)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshakeWithBufferReports(session, transport);

    QSignalSpy protocolSpy(&session, &GrblSession::protocolLine);
    transport.simulateReceive(QByteArray("ok\r\n"));

    BOOST_TEST(protocolSpy.count() == 1);
    BOOST_TEST(protocolSpy.at(0).at(1).toString() == QStringLiteral("ok"));
}

// ─────────────────────────────────────────────────────────────────────
// The console log's own contract (§P2), pinned here because GrblSession is
// its one producer in the product. What changed: an entry is epoch
// milliseconds plus UTF-8 bytes rather than a QTime plus a QString, a
// reader that may be off screen has a question it can ask without copying
// anything, and a read is capped so one tick of a reader that fell behind
// cannot hold the device thread's next push().
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_console_log_answers_a_closed_reader_without_copying_events)
{
    DeviceConsoleLog log(4);

    log.push(DeviceConsoleMessageKind::Sent, QByteArrayLiteral("G1 X10"));
    log.push(DeviceConsoleMessageKind::Response, QByteArrayLiteral("ok"));
    log.push(DeviceConsoleMessageKind::Error, QStringLiteral("error:2"));

    // The whole question a hidden ConsolePanel has: how far the log has got
    // and how many errors it still holds. One lock, no copies -- which is
    // what lets a closed panel's 10 Hz tick cost nothing.
    const DeviceConsoleLog::PollSummary summary = log.pollSummary();
    BOOST_TEST(summary.head == 3u);
    BOOST_TEST(summary.errorCount == 1);
    BOOST_TEST(summary.head == log.head());
    BOOST_TEST(summary.errorCount == log.errorCount());

    // Both overloads land the same bytes: the QString one is for the
    // application's own notices, the QByteArrayView one for the wire.
    quint64 cursor = 0;
    const std::vector<DeviceConsoleLog::Event> all = log.readFrom(cursor);
    BOOST_REQUIRE(all.size() == 3u);
    BOOST_TEST(all[0].text == QByteArray("G1 X10"));
    BOOST_TEST(all[2].text == QByteArray("error:2"));
    BOOST_TEST((all[2].kind == DeviceConsoleMessageKind::Error));
    // Epoch milliseconds, not a formatted clock reading: the zone
    // conversion is the UI thread's job, for the lines it draws.
    BOOST_TEST(all[0].timestampMs > 0);
    BOOST_TEST(all[2].timestampMs >= all[0].timestampMs);
    BOOST_TEST(cursor == 3u);

    // An error that falls out of the ring leaves the count with it, so the
    // badge reports what the log can still SHOW.
    for (int i = 0; i < 4; ++i)
        log.push(DeviceConsoleMessageKind::Response, QByteArrayLiteral("ok"));
    BOOST_TEST(log.pollSummary().errorCount == 0);
    BOOST_TEST(log.dropped() == 3u);

    // clear() returns the post-clear cursor atomically under the same lock,
    // matching head() / oldest() with no window for concurrent pushes to slip
    // between clear() and a separate head() read.
    const quint64 clearedCursor = log.clear();
    BOOST_TEST(clearedCursor == log.head());
    BOOST_TEST(clearedCursor == log.oldest());
    BOOST_TEST(log.size() == 0);
}

BOOST_AUTO_TEST_CASE(a_console_read_is_capped_so_a_burst_is_drained_over_several_ticks)
{
    DeviceConsoleLog log(1000);
    for (int i = 0; i < 700; ++i)
        log.push(DeviceConsoleMessageKind::Response, QByteArrayLiteral("ok"));

    // One tick takes at most kMaxReadBatch and leaves the rest in the ring,
    // rather than holding m_mutex -- and with it the next push() from the
    // device thread -- for 700 copies.
    quint64 cursor = 0;
    quint64 lost = 0;
    const std::vector<DeviceConsoleLog::Event> first = log.readFrom(cursor, &lost);
    BOOST_TEST(first.size() == static_cast<std::size_t>(DeviceConsoleLog::kMaxReadBatch));
    BOOST_TEST(lost == 0u);
    BOOST_TEST(cursor == static_cast<quint64>(DeviceConsoleLog::kMaxReadBatch));

    // The next one picks up exactly where it left off: no gap, no repeat.
    const std::vector<DeviceConsoleLog::Event> second = log.readFrom(cursor, &lost);
    BOOST_TEST(second.size() == 700u - DeviceConsoleLog::kMaxReadBatch);
    BOOST_TEST(lost == 0u);
    BOOST_TEST(cursor == 700u);

    // snapshot() is the one read that is NOT capped -- it is what a panel
    // draws from scratch, and truncating it would silently lose history.
    BOOST_TEST(log.snapshot().size() == 700u);

    // A reader that fell behind far enough to be overwritten is TOLD, not
    // quietly given a log that skips.
    quint64 stale = 0;
    for (int i = 0; i < 1000; ++i)
        log.push(DeviceConsoleMessageKind::Response, QByteArrayLiteral("ok"));
    log.readFrom(stale, &lost);
    BOOST_TEST(lost == 700u);
}

BOOST_AUTO_TEST_CASE(string_wifi_settings_stay_out_of_numeric_map_and_startup_blocks_do_not_clobber_dollar_zero)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshakeWithBufferReports(session, transport);

    transport.simulateReceive(QByteArray("$0=10\r\n$50=1\r\n$51=MyLaserAP\r\n$52=\r\n$N0=G54\r\n"));

    const QHash<int, double> numeric = session.rawControllerSettings();
    const QHash<int, QString> texts = session.rawControllerSettingTexts();

    // $0 must stay 10 -- $N0=G54 is a startup block, not setting 0.
    BOOST_TEST(numeric.contains(0));
    BOOST_TEST(numeric.value(0) == 10.0);
    // $50 is numeric, while $51/$52 are text and must not pollute `numeric` with 0.0.
    BOOST_TEST(numeric.contains(50));
    BOOST_TEST(numeric.value(50) == 1.0);
    BOOST_TEST(!numeric.contains(51));
    BOOST_TEST(!numeric.contains(52));
    BOOST_TEST(texts.value(51).toStdString() == "MyLaserAP");
    BOOST_TEST(texts.contains(52));
    BOOST_TEST(texts.value(52).toStdString() == "");
}
