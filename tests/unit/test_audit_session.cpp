#define BOOST_TEST_MODULE audit_session
#include <boost/test/included/unit_test.hpp>

#include "controller/backends/grbl/GrblSession.hpp"
#include "machine/execution/Spooler.hpp"
#include "machine/transport/MockTransport.hpp"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTest>
#include <memory>
#include <vector>

// CAM audit (2026-11): tests for the EXECUTE half -- GrblSession's flow
// control and failure handling, plus Spooler's queue semantics.
//
// Originally characterisation tests pinning the behaviour the audit judged
// unsafe. The phase 0/1 fixes (§6 recs 1-10) landed, so the cases those
// recs cover now assert the CORRECTED behaviour and name the defect they
// replaced; the ones left pinning current behaviour belong to phases 2-3
// and say so.
//
// MockTransport throughout; no hardware is touched (AGENTS.md §1).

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

void completeHandshake(GrblSession& session, MockTransport& transport)
{
    session.connectDevice();
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));
    transport.clearSent();
}

// A job of `n` cut lines, each a real G1 so the byte accounting is
// representative of what GrblCompiler actually emits.
struct CutSource : IChunkSource {
    std::vector<QByteArray> lines;
    std::size_t i = 0;
    explicit CutSource(int n)
    {
        for (int k = 0; k < n; ++k)
            lines.push_back(QByteArray("G1 X") + QByteArray::number(k) + " Y0 F600 S500\n");
    }
    bool hasNext() const override { return i < lines.size(); }
    QByteArray next() override { return lines[i++]; }
    int totalHint() const override { return static_cast<int>(lines.size()); }
};

std::shared_ptr<CompiledJob> makeCutJob(int n)
{
    auto job = std::make_shared<CompiledJob>();
    job->delivery = ControllerCapabilities::Delivery::Streamed;
    job->stream = std::make_unique<CutSource>(n);
    return job;
}

// Answers every line the session has outstanding, so the stream keeps
// flowing until it is exhausted.
void ackAll(MockTransport& transport, int times)
{
    for (int i = 0; i < times; ++i) transport.simulateReceive(QByteArray("ok\n"));
}

} // namespace

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING A (critical), rec 1: a grbl ALARM mid-job now stops the
// stream and reports Faulted.
//
// It used to emit deviceError({..., true}) and return: m_activeJob,
// the forward buffer and the pump all untouched. Once alarmed grbl answers
// error:9 to everything, and the Error branch called
// popForwardBufferFront(), which pumps MORE lines -- so the whole remaining
// job was flushed at the controller as fast as it could reject it, and when
// the stream ran dry pumpJobStream() reached
// finishActiveJob(JobOutcome::Completed). A hard-limit crash or a door
// interlock trip was reported to the user as a job that finished normally.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(an_alarm_mid_job_stops_the_job_and_reports_a_fault)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    QSignalSpy errors(&session, &IDeviceSession::deviceError);

    BOOST_REQUIRE(session.submit(makeCutJob(20)));

    // Two lines complete normally, then the machine alarms (e.g. a hard
    // limit switch was hit).
    ackAll(transport, 2);
    transport.clearSent();
    transport.simulateReceive(QByteArray("ALARM:1\n"));

    BOOST_TEST(errors.count() == 1);
    BOOST_TEST(errors.at(0).at(0).value<MachineError>().isAlarm);
    BOOST_TEST(errors.at(0).at(0).value<MachineError>().fatal);

    // The job is over, the window is empty, and 0x18 went out to halt what
    // grbl had already buffered.
    BOOST_REQUIRE(finished.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Faulted));
    BOOST_TEST(session.forwardBufferBytes() == 0);
    BOOST_TEST(transport.sentRealtimeData().contains(static_cast<char>(0x18)));

    // Nothing more is pumped, however many error:9 replies the alarmed
    // controller sends for the lines it had already taken.
    transport.clearSent();
    for (int i = 0; i < 10; ++i) transport.simulateReceive(QByteArray("error:9\n"));
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(finished.count() == 1); // and no second outcome
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING B (critical), rec 1: a plain `error:` reply mid-job
// stops the stream too.
//
// An error means a line was REJECTED: the geometry it carried is simply not
// cut while every later line still runs, so the part comes out silently
// wrong, and with error:2/error:33 (bad numeric value) the modal F/S state
// is no longer what the rest of the job assumes. error:22 -- what a speed-0
// operation produces, see test_audit_gcode.cpp -- rejects EVERY line, and
// the job still reported Completed.
//
// Halting here is deliberately stricter than LaserGRBL (which counts
// errors and keeps streaming) and MeerK40t (which logs and resumes); see
// GrblSession::handleLine for why the conservative reading wins for a
// laser.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_gcode_error_mid_job_stops_the_stream)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    QSignalSpy errors(&session, &IDeviceSession::deviceError);

    BOOST_REQUIRE(session.submit(makeCutJob(10)));
    transport.clearSent();

    transport.simulateReceive(QByteArray("error:22\n"));

    BOOST_TEST(errors.count() == 1);
    BOOST_TEST(errors.at(0).at(0).value<MachineError>().fatal);
    BOOST_TEST(!errors.at(0).at(0).value<MachineError>().isAlarm); // an error, not an alarm
    // No further job bytes went out, and the outcome is honest.
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_REQUIRE(finished.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Faulted));
    BOOST_TEST(session.forwardBufferBytes() == 0);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING C (high), rec 4: jog/home/frame are refused while a job
// streams.
//
// They wrote straight to the transport with no check for an active job,
// bypassing the character-counting window. That window exists because
// grbl's serial RX buffer is 128 bytes and overflowing it DROPS characters
// -- which turns a queued G1 into a different, syntactically valid move --
// and because the extra ok/error the injected line earns pops a line
// belonging to the JOB, desynchronising the accounting from there on.
// jog()/home()/frame() gated only on the handshake stage, while
// MachinePanel never disabled the jog buttons at all (they were locals) and
// left Home/Frame live for the whole run, the connection still being Ready.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(jogging_during_a_job_is_refused)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    BOOST_REQUIRE(session.submit(makeCutJob(50)));
    const int windowAfterSubmit = session.forwardBufferBytes();
    BOOST_TEST(windowAfterSubmit > 0);
    transport.clearSent();

    // The user nudges the head while the job runs.
    session.jog(1000, 0, 0, std::nullopt);

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(session.forwardBufferBytes() == windowAfterSubmit);
}

BOOST_AUTO_TEST_CASE(homing_and_framing_during_a_job_are_refused_too)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    BOOST_REQUIRE(session.submit(makeCutJob(50)));
    const int windowAfterSubmit = session.forwardBufferBytes();
    transport.clearSent();

    session.home();
    session.frame({geometry::PointUm{0, 0}, geometry::PointUm{10000, 0},
                   geometry::PointUm{10000, 10000}, geometry::PointUm{0, 10000}});

    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(session.forwardBufferBytes() == windowAfterSubmit);
}

// The same three still work when nothing is streaming -- the gate is "a job
// owns the channel", not "the channel is closed".
BOOST_AUTO_TEST_CASE(jog_home_and_frame_work_when_no_job_is_running)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    session.jog(1000, 0, 0, std::nullopt);
    BOOST_TEST(transport.sentData().contains("$J=G21G91X1.0000Y0.0000F1000"));
    transport.simulateReceive(QByteArray("ok\n<Idle|MPos:1.000,0.000,0.000>\n"));
    transport.clearSent();

    session.home();
    BOOST_TEST(transport.sentData().contains("$H"));
    transport.clearSent();

    session.frame({geometry::PointUm{0, 0}, geometry::PointUm{10000, 0},
                   geometry::PointUm{10000, 10000}, geometry::PointUm{0, 10000}});
    const QByteArray framed = transport.sentData();
    BOOST_TEST(framed.contains("M5"));
    BOOST_TEST(framed.contains("G21"));
    BOOST_TEST(framed.contains("G90"));
    BOOST_TEST(framed.contains("G54"));
    BOOST_TEST(framed.count("G0 ") == 5);
    transport.clearSent();

    // rec 10's companion: `$X` is how a machine with homing disabled gets
    // out of an alarm the validator now refuses to submit against.
    session.clearAlarm();
    BOOST_TEST(transport.sentData().contains("$X"));
}

// The panel speaks the canvas/work frame, but GRBL's relative jog speaks the
// configured device axes. The same MachineView used by compilation and the
// canvas origin marker must bridge them or the arrow labelled "up" can move
// opposite to the orientation shown on screen.
BOOST_AUTO_TEST_CASE(jog_maps_work_direction_through_the_machine_profile)
{
    {
        MockTransport transport;
        MachineProfile profile = makeProfile();
        profile.hardware.origin = machine::OriginCorner::BottomLeft;
        GrblSession session(&transport, profile);
        completeHandshake(session, transport);

        // Work-space up (-Y) is native +Y when the device origin is at the
        // back/bottom edge.
        session.jog(0, -1000, 0, std::nullopt);
        BOOST_TEST(transport.sentData().contains("$J=G21G91X0.0000Y1.0000F1000"));
    }

    {
        MockTransport transport;
        MachineProfile profile = makeProfile();
        profile.hardware.swapXY = true;
        GrblSession session(&transport, profile);
        completeHandshake(session, transport);

        // Work-space right (+X) becomes the controller's +Y axis.
        session.jog(1000, 0, 0, std::nullopt);
        BOOST_TEST(transport.sentData().contains("$J=G21G91X0.0000Y1.0000F1000"));
    }
}

BOOST_AUTO_TEST_CASE(frame_maps_the_outline_through_the_machine_profile)
{
    MockTransport transport;
    MachineProfile profile = makeProfile();
    profile.hardware.origin = machine::OriginCorner::BottomLeft;
    GrblSession session(&transport, profile);
    completeHandshake(session, transport);

    session.frame({geometry::PointUm{0, 0}, geometry::PointUm{10000, 0},
                   geometry::PointUm{10000, 10000}, geometry::PointUm{0, 10000}});

    const QByteArray sent = transport.sentData();
    BOOST_TEST(sent.contains("G0 X0.0000 Y100.0000"));
    BOOST_TEST(sent.contains("G0 X10.0000 Y100.0000"));
    BOOST_TEST(sent.contains("G0 X10.0000 Y90.0000"));
    BOOST_TEST(sent.contains("G0 X0.0000 Y90.0000"));
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING D (high), rec 3: an unexpected transport drop mid-job
// reports the job as over.
//
// The ITransport::disconnected handler called resetProtocolState(), which
// does `m_activeJob.reset()` directly instead of going through
// finishActiveJob(). MachineController's lifecycle only ever leaves Running
// via jobFinished, so after a yanked USB cable the Job panel stayed on
// "Running" forever with Pause/Stop enabled and nothing to act on --
// disagreeing with onUnexpectedReset(), the board-rebooted path, which
// always did this correctly.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_transport_drop_mid_job_reports_the_job_as_faulted)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    QSignalSpy errors(&session, &IDeviceSession::deviceError);

    BOOST_REQUIRE(session.submit(makeCutJob(20)));
    transport.simulateDisconnect(QStringLiteral("cable unplugged"));

    BOOST_TEST(errors.count() == 1);
    BOOST_TEST(errors.at(0).at(0).value<MachineError>().fatal);
    BOOST_TEST(session.connectionState() == ConnectionState::Disconnected);
    BOOST_REQUIRE(finished.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Faulted));
}

// The board-reset path, for contrast -- this one is handled correctly, and
// is what the drop path above should mirror.
BOOST_AUTO_TEST_CASE(a_controller_reset_mid_job_does_report_a_fault)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    BOOST_REQUIRE(session.submit(makeCutJob(20)));

    transport.simulateReceive(QByteArray("Grbl 1.1h ['$' for help]\n"));

    BOOST_REQUIRE(finished.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Faulted));
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING E (high), rec 3: disconnectDevice() halts the controller
// before closing the port.
//
// It used to call m_transport->close() straight away: no 0x18, no M5.
// Whatever grbl had already buffered (up to the 128-byte RX window plus its
// 16-block planner) kept executing after the app let go, with the laser
// still commanded on. MachineController::setProfile() calls
// disconnectFromMachine() too, so simply picking a different machine in the
// Machine panel's combo during a run reached this.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(disconnecting_mid_job_halts_the_machine_first)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    BOOST_REQUIRE(session.submit(makeCutJob(50)));
    transport.clearSent();

    session.disconnectDevice();

    BOOST_TEST(transport.sentRealtimeData().contains(static_cast<char>(0x18)));
    BOOST_TEST(!transport.isOpen());
    // And the job is reported over rather than silently abandoned.
    BOOST_REQUIRE(finished.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Aborted));
}

// A disconnect with nothing running stays quiet -- the halt is for a job in
// flight, not every Disconnect click.
BOOST_AUTO_TEST_CASE(disconnecting_with_no_job_sends_nothing)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    transport.clearSent();

    session.disconnectDevice();
    BOOST_TEST(transport.sentData().isEmpty());
    BOOST_TEST(transport.sentRealtimeData().isEmpty());
    BOOST_TEST(!transport.isOpen());
}

// stop(), by contrast, does the right thing -- 0x18 on the realtime
// channel, which halts grbl and kills spindle output. The gap is purely
// that disconnect does not reuse it.
BOOST_AUTO_TEST_CASE(stop_does_send_a_soft_reset)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    BOOST_REQUIRE(session.submit(makeCutJob(50)));
    transport.clearSent();

    session.stop();

    BOOST_TEST(transport.sentRealtimeData() == QByteArray(1, static_cast<char>(0x18)));
    BOOST_REQUIRE(finished.count() == 1);
    // As int: JobOutcome has no ostream operator for BOOST_TEST to format.
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Aborted));
    BOOST_TEST(session.forwardBufferBytes() == 0);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING F (M3), rec 11: a silent controller faults the job.
//
// There was no acknowledgement timeout at all. If the controller stopped
// answering while the port stayed open (a wedged board, a lost `ok`, a
// half-dead USB link) the session waited forever: m_activeJob stayed set,
// no progress was emitted, no error was raised, and the only watchdog in
// the class (m_connectTimeoutTimer) covered the Connecting stage alone --
// so the Job panel sat on "Running" with Pause/Stop as the only way out and
// nothing to tell the operator the machine had stopped listening.
//
// The timeout is deliberately long in production (kAckTimeoutMs, 10 s: a
// slow G1 is only acknowledged when it has planner ROOM, so quiet seconds
// are normal); shortened here so the test does not have to wait it out.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_silent_controller_faults_the_job_instead_of_stalling_forever)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(200);
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    QSignalSpy errors(&session, &IDeviceSession::deviceError);

    BOOST_REQUIRE(session.submit(makeCutJob(50)));
    BOOST_TEST(session.forwardBufferBytes() > 0);
    transport.clearSent();

    // Let real time pass with the controller saying nothing at all.
    QTest::qWait(600);

    BOOST_REQUIRE(finished.count() == 1);
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Faulted));
    // Same ending as every other known failure (rec 1): the machine is
    // stopped on the wire and the window is dropped. `contains` rather than
    // equality because the 500 ms status poll keeps sending "?" on the same
    // realtime lane throughout the wait.
    BOOST_TEST(transport.sentRealtimeData().contains(static_cast<char>(0x18)));
    BOOST_TEST(session.forwardBufferBytes() == 0);
    BOOST_REQUIRE(errors.count() >= 1);
    BOOST_TEST(errors.at(0).at(0).value<MachineError>().fatal);
}

// A controller that keeps answering is never faulted, however long the job
// runs -- the watchdog measures the wait for ONE reply, not the job's total
// duration.
BOOST_AUTO_TEST_CASE(a_responsive_controller_is_never_faulted_by_the_watchdog)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(200);
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    BOOST_REQUIRE(session.submit(makeCutJob(12)));

    for (int i = 0; i < 12; ++i) {
        QTest::qWait(60); // well inside the timeout, repeatedly
        transport.simulateReceive(QByteArray("ok\n"));
    }
    // The last `ok` only means grbl PARSED the last line -- it still has a
    // planner full of them to cut. The job ends when the machine says it has
    // come to rest.
    BOOST_TEST(finished.count() == 0);
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000|Bf:100,1024>\n"));

    BOOST_REQUIRE(finished.count() == 1);
    BOOST_TEST(static_cast<int>(finished.at(0).at(0).value<JobOutcome>())
               == static_cast<int>(JobOutcome::Completed));
}

// A feed hold is not a stall: grbl stops retiring lines for as long as the
// operator leaves it held, which must not read as a dead controller.
BOOST_AUTO_TEST_CASE(a_paused_job_is_not_treated_as_a_stall)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.setAckTimeoutMs(200);
    completeHandshake(session, transport);

    QSignalSpy finished(&session, &IDeviceSession::jobFinished);
    BOOST_REQUIRE(session.submit(makeCutJob(50)));
    session.pause();

    QTest::qWait(600);
    BOOST_TEST(finished.count() == 0); // still held, still running
    BOOST_TEST(session.forwardBufferBytes() > 0);
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING G (M8), rec 14: a second job is refused, not parked.
//
// Spooler's pump() refused to SUBMIT while a run was held but kept the
// newcomer in its queue, and onJobFinished() pumped again -- so a second
// enqueue parked a duplicate that started the instant the first run ended,
// burning the same geometry a second time over material already cut,
// minutes later, with nothing on screen having said so.
//
// Phase 0 closed the way in (MachineController::submit() returns early
// while hasActiveJob()); rec 14 closed it at the Spooler, which is the
// component that actually owns "one run at a time"; and
// 02-p0-execution-contracts.md §1 removed the hidden queue the duplicate
// was parked IN, so there is no longer anywhere for one to wait.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(a_second_enqueue_during_a_run_is_refused)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);
    Spooler spooler(&session);

    // Three 19-byte lines fit the 127-byte window whole, so submitting
    // puts all of job 1 on the wire at once and the ack count below is
    // exact rather than approximate.
    BOOST_TEST(spooler.enqueue(makeCutJob(3)));
    BOOST_TEST(spooler.hasActiveJob());
    BOOST_TEST(transport.sentData().count("G1 X") == 3);

    // A second submission arrives while the first is still streaming.
    BOOST_TEST(!spooler.enqueue(makeCutJob(3)));
    BOOST_TEST(spooler.hasActiveJob());

    transport.clearSent();
    // Exactly enough acks to retire job 1, followed by the Idle status report
    // that confirms the controller's planner has drained (GrblSession::m_draining).
    ackAll(transport, 3);
    transport.simulateReceive(QByteArray("<Idle|MPos:0.000,0.000,0.000>\n"));

    // Nothing followed it onto the material.
    BOOST_TEST(transport.sentData().count("G1 X") == 0);
    BOOST_TEST(!spooler.hasActiveJob());
    BOOST_TEST(spooler.isEmpty());
}

// ─────────────────────────────────────────────────────────────────────
// FIXED -- FINDING H (M4), rec 18: WPos, MPos and WCO are distinct.
//
// parseStatusReport() assigned both "MPos:" and "WPos:" into the same
// `machinePosition` field and did not break out of the field loop, so on a
// grbl 0.9 report (which carries both) the LAST one silently won, and WCO
// -- the offset that relates them, right there in the same line -- was
// dropped. With any non-zero G54/G92 offset the Machine panel's readout and
// the G-code's own frame of reference differed by exactly that offset, with
// nothing in the app aware of it.
//
// The session now reports the WORK position, because that is the frame the
// compiled job commands (GrblCompiler emits an explicit G54), and remembers
// the last WCO so an MPos-only report can still be converted -- grbl sends
// WCO only every so often, not in every report.
// ─────────────────────────────────────────────────────────────────────
BOOST_AUTO_TEST_CASE(the_session_reports_the_work_position_whichever_fields_arrive)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    QSignalSpy positions(&session, &IDeviceSession::positionChanged);

    // A 1.1 report in WORK coordinates, with the offset that relates them
    // in the same line.
    transport.simulateReceive(
        QByteArray("<Idle|WPos:5.000,7.000,0.000|WCO:10.000,20.000,0.000>\n"));
    BOOST_REQUIRE(positions.count() >= 1);
    geometry::PointUm reported = positions.last().at(0).value<geometry::PointUm>();
    BOOST_TEST(reported.x == 5000); // WPos, reported as the work position it is
    BOOST_TEST(reported.y == 7000);

    // A later MPos-ONLY report (what $10 configures most boards to send) is
    // converted with the WCO remembered from above: 15.0 - 10.0 = 5.0.
    positions.clear();
    transport.simulateReceive(QByteArray("<Idle|MPos:15.000,27.000,0.000>\n"));
    BOOST_REQUIRE(positions.count() >= 1);
    reported = positions.last().at(0).value<geometry::PointUm>();
    BOOST_TEST(reported.x == 5000);
    BOOST_TEST(reported.y == 7000);

    // A 0.9 report carrying both: WPos is the one that answers the question,
    // and it is no longer a matter of which field came last.
    positions.clear();
    transport.simulateReceive(
        QByteArray("<Idle,MPos:1.000,2.000,0.000,WPos:3.000,4.000,0.000>\n"));
    BOOST_REQUIRE(positions.count() >= 1);
    reported = positions.last().at(0).value<geometry::PointUm>();
    BOOST_TEST(reported.x == 3000);
    BOOST_TEST(reported.y == 4000);
}

// Status coordinates come from GRBL in the same device-oriented frame that
// compiled G-code targets. Shared UI code must receive the inverse-mapped
// canvas/work position, not the raw controller axes.
BOOST_AUTO_TEST_CASE(the_session_maps_reported_position_back_to_canvas_work_space)
{
    {
        MockTransport transport;
        MachineProfile profile = makeProfile();
        profile.hardware.origin = machine::OriginCorner::BottomLeft;
        GrblSession session(&transport, profile);
        completeHandshake(session, transport);
        QSignalSpy positions(&session, &IDeviceSession::positionChanged);

        transport.simulateReceive(QByteArray("<Idle|WPos:20.000,80.000,0.000>\n"));
        BOOST_REQUIRE(positions.count() >= 1);
        const geometry::PointUm reported =
            positions.last().at(0).value<geometry::PointUm>();
        BOOST_TEST(reported.x == 20000);
        BOOST_TEST(reported.y == 20000);
    }

    {
        MockTransport transport;
        MachineProfile profile = makeProfile();
        profile.hardware.swapXY = true;
        GrblSession session(&transport, profile);
        completeHandshake(session, transport);
        QSignalSpy positions(&session, &IDeviceSession::positionChanged);

        transport.simulateReceive(QByteArray("<Idle|WPos:7.000,5.000,0.000>\n"));
        BOOST_REQUIRE(positions.count() >= 1);
        const geometry::PointUm reported =
            positions.last().at(0).value<geometry::PointUm>();
        BOOST_TEST(reported.x == 5000);
        BOOST_TEST(reported.y == 7000);
    }
}

// With no WCO ever reported there is nothing to subtract from MPos, so it is
// treated as the controller-frame fallback and only the profile's inverse
// MachineView mapping is applied before the UI sees it.
BOOST_AUTO_TEST_CASE(machine_position_is_reported_as_is_when_no_offset_was_ever_sent)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.connectDevice();
    QSignalSpy positions(&session, &IDeviceSession::positionChanged);
    transport.simulateReceive(QByteArray("<Idle|MPos:12.000,34.000,0.000>\n"));
    BOOST_REQUIRE(positions.count() >= 1);
    const geometry::PointUm reported = positions.last().at(0).value<geometry::PointUm>();
    BOOST_TEST(reported.x == 12000);
    BOOST_TEST(reported.y == 34000);
}

// ─────────────────────────────────────────────────────────────────────
// CONFIRMED-CORRECT behaviour the audit verified and wants kept.
// ─────────────────────────────────────────────────────────────────────

// Nothing is streamed before the handshake validates -- the one gate that
// is consistently enforced across submit/frame/jog/home.
BOOST_AUTO_TEST_CASE(nothing_is_sent_before_validation)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    session.connectDevice();
    transport.clearSent();

    BOOST_TEST(!session.submit(makeCutJob(5)));
    session.jog(1000, 0, 0, std::nullopt);
    session.home();
    session.frame({geometry::PointUm{0, 0}, geometry::PointUm{1000, 0},
                   geometry::PointUm{1000, 1000}, geometry::PointUm{0, 1000}});
    BOOST_TEST(transport.sentData().isEmpty());
}

// The character-counting window really is respected for job lines: the
// unacknowledged total never exceeds the dialect's buffer size. This is
// what FINDING C used to break from the side, before rec 4 closed it.
BOOST_AUTO_TEST_CASE(the_job_stream_respects_the_device_window)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    BOOST_REQUIRE(session.submit(makeCutJob(200)));
    for (int i = 0; i < 50; ++i) {
        BOOST_TEST(session.forwardBufferBytes() <= 127);
        transport.simulateReceive(QByteArray("ok\n"));
    }
}

// The work offset is the one piece of evidence the app ever gets about
// whether the frame its G-code commands really has its zero at the origin
// corner the canvas marker is drawn at (GrblCompiler asserts G54 but cannot
// zero it). The session already tracked it to resolve MPos-only reports;
// exposing it is what lets JobValidator say so. nullopt until the controller
// actually reports one -- zero would be a claim, not an observation.
BOOST_AUTO_TEST_CASE(the_session_exposes_the_work_offset_it_observed)
{
    MockTransport transport;
    GrblSession session(&transport, makeProfile());
    completeHandshake(session, transport);

    BOOST_TEST(!session.workCoordinateOffset().has_value());

    transport.simulateReceive(
        QByteArray("<Idle|WPos:5.000,7.000,0.000|WCO:-300.000,-200.000,0.000>\n"));
    BOOST_REQUIRE(session.workCoordinateOffset().has_value());
    BOOST_TEST(session.workCoordinateOffset()->x == -300000);
    BOOST_TEST(session.workCoordinateOffset()->y == -200000);
}

// "Go to origin" is a rapid to a WORK-space point the application names,
// mapped through the profile exactly as a frame is -- the session no longer
// has an origin of its own. It used to: "set origin" wrote the controller's
// persistent G54 with G10 L20, which turned a job-placement choice into a
// change to the machine's configuration and shifted every absolute move
// after it (feat-audid-origin.md §3). The user origin now lives in
// MachineController, and the controller's offsets are never touched.
BOOST_AUTO_TEST_CASE(go_to_origin_maps_the_named_work_point_through_the_profile)
{
    MachineProfile profile = makeProfile();          // 100 x 100 mm bed
    profile.hardware.origin = machine::OriginCorner::BottomLeft;

    MockTransport transport;
    GrblSession session(&transport, profile);
    completeHandshake(session, transport);

    // The bottom-left marker corner is work (0, 100) and device (0, 0).
    transport.clearSent();
    session.moveTo(geometry::PointUm{0, 100000});
    BOOST_TEST(transport.sentData().contains("M5"));
    BOOST_TEST(transport.sentData().contains("G90 G0 X0.0000 Y0.0000"));
    BOOST_TEST(!transport.sentData().contains("G10"));
    BOOST_TEST(!transport.sentData().contains("G92"));

    // A user origin 20 mm up the canvas from that corner is 20 mm along the
    // device's own Y -- the same mapping a frame's corner gets.
    transport.clearSent();
    session.moveTo(geometry::PointUm{10000, 80000});
    BOOST_TEST(transport.sentData().contains("G90 G0 X10.0000 Y20.0000"));

    transport.clearSent();
    session.frame({geometry::PointUm{0, 80000}, geometry::PointUm{10000, 80000},
                   geometry::PointUm{10000, 100000}, geometry::PointUm{0, 100000}});
    const QByteArray sent = transport.sentData();
    BOOST_TEST(sent.contains("G0 X0.0000 Y20.0000"));
    BOOST_TEST(sent.contains("G0 X0.0000 Y0.0000"));
}
