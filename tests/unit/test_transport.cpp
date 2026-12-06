#define BOOST_TEST_MODULE transport
#include <boost/test/included/unit_test.hpp>

#include "machine/transport/MockTransport.hpp"
#include "machine/transport/TcpTransport.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>

// MockTransport is the test double every GRBL/spooler/emulator test (phase
// 1 G.5, E.1) runs against instead of real hardware — these pin down its
// own contract (ITransport's, by extension) so a bug here does not show up
// three layers away as a confusing GRBL handshake test failure instead.

// QSignalSpy needs a QCoreApplication instance to dispatch through
// (same requirement test_previewrenderer.cpp documents) — QCoreApplication,
// not QApplication: MockTransport is Qt6::Core-only, no GUI/platform plugin
// needed.
struct QtAppFixture {
    QtAppFixture() {
        static int argc = 1;
        static char* argv[] = {const_cast<char*>("test")};
        static QCoreApplication app(argc, argv);
    }
};
BOOST_GLOBAL_FIXTURE(QtAppFixture);

BOOST_AUTO_TEST_CASE(closed_by_default_and_open_flips_it)
{
    MockTransport transport;
    BOOST_TEST(!transport.isOpen());

    TransportConfig config;
    config.serialPort = "/dev/ttyUSB0";
    BOOST_TEST(transport.open(config));
    BOOST_TEST(transport.isOpen());
    BOOST_TEST(transport.lastOpenConfig().serialPort == config.serialPort);
}

BOOST_AUTO_TEST_CASE(write_logs_and_fails_when_closed)
{
    MockTransport transport;
    BOOST_TEST(transport.write(QByteArray("G1 X0\n")) == -1); // not open yet

    TransportConfig config;
    transport.open(config);
    const QByteArray data("G1 X0\n");
    BOOST_TEST(transport.write(data) == data.size());
    BOOST_TEST(transport.sentData() == data);

    transport.clearSent();
    BOOST_TEST(transport.sentData().isEmpty());
}

// GRBL realtime bytes ('!'/'~'/'?') bypass the normal flow-control window
// (§B.12) — MockTransport tracks them on a separate channel so a flow-
// control test can assert they were never mixed into the ordinary stream.
BOOST_AUTO_TEST_CASE(realtime_writes_are_tracked_separately)
{
    MockTransport transport;
    TransportConfig config;
    transport.open(config);

    transport.write(QByteArray("G1 X10\n"));
    transport.writeRealtime(QByteArray("?"));

    BOOST_TEST(transport.sentData() == QByteArray("G1 X10\n"));
    BOOST_TEST(transport.sentRealtimeData() == QByteArray("?"));
}

BOOST_AUTO_TEST_CASE(simulate_receive_emits_bytes_received)
{
    MockTransport transport;
    TransportConfig config;
    transport.open(config);

    QSignalSpy spy(&transport, &ITransport::bytesReceived);
    transport.simulateReceive(QByteArray("ok\n"));

    BOOST_TEST(spy.count() == 1);
    BOOST_TEST(spy.at(0).at(0).toByteArray() == QByteArray("ok\n"));
}

BOOST_AUTO_TEST_CASE(simulate_receive_while_closed_is_ignored)
{
    MockTransport transport; // never opened
    QSignalSpy spy(&transport, &ITransport::bytesReceived);
    transport.simulateReceive(QByteArray("ok\n"));
    BOOST_TEST(spy.count() == 0);
}

BOOST_AUTO_TEST_CASE(close_emits_disconnected_and_blocks_further_writes)
{
    MockTransport transport;
    TransportConfig config;
    transport.open(config);

    QSignalSpy spy(&transport, &ITransport::disconnected);
    transport.close();
    BOOST_TEST(!transport.isOpen());
    BOOST_TEST(spy.count() == 1);
    BOOST_TEST(transport.write(QByteArray("X")) == -1);
}

// ─────────────────────────────────────────────────────────────────────
// TcpTransport (02-p0-execution-contracts.md §6). open() used to block in
// waitForConnected(3000), and the thread it blocked is DeviceLink's own
// (AGENTS.md invariant 14): a wrong IP, or a controller that is simply off,
// froze the device thread for three seconds with nothing -- not a Disconnect,
// not application shutdown -- able to get in. No listener and no hardware is
// needed to hold that: a host nobody answers for is the whole fixture.
// ─────────────────────────────────────────────────────────────────────

namespace {

// A port that was bound and then released, so nothing is listening on it:
// the "controller is off" case. Better than a hardcoded number, which a
// developer's own service could own.
//
// An IP LITERAL, never a hostname: a name would send the socket through
// QHostInfo, and the lookup manager that sets up is a Qt global whose
// teardown does not survive this file's static QCoreApplication being
// destroyed at exit. Nothing here needs a name anyway.
//
// A connect to this is still IN FLIGHT when open() returns, which is what
// the cases below are about: a non-blocking connect() to a closed port
// returns EINPROGRESS, and the refusal arrives as a socket event on the next
// pass of the event loop. So "the attempt is under way" is observable, and
// nothing in these tests leaves the machine.
TransportConfig closedLocalPort()
{
    QTcpServer probe;
    probe.listen(QHostAddress::LocalHost, 0);
    TransportConfig config;
    config.kind = TransportKind::Tcp;
    config.host = QStringLiteral("127.0.0.1");
    config.port = probe.serverPort();
    probe.close();
    return config;
}

} // namespace

BOOST_AUTO_TEST_CASE(tcp_open_starts_the_attempt_without_blocking_on_it)
{
    TcpTransport transport;

    QElapsedTimer clock;
    clock.start();
    const bool started = transport.open(closedLocalPort());
    const qint64 elapsed = clock.elapsed();

    // "The attempt is under way", not "the controller is there".
    BOOST_TEST(started);
    // The old implementation sat here for up to 3000 ms. A generous ceiling:
    // what is pinned is that nothing WAITS, not a precise duration.
    BOOST_TEST(elapsed < 500);
    // And the transport holds a socket, which is what lets a session that
    // changes its mind reach close() -- see below.
    BOOST_TEST(transport.isOpen());
}

// A write made before the socket is up is BUFFERED, not lost: GrblSession
// sends its soft reset and first `?` the instant open() returns, and on a
// socket those used to be written to nothing -- so the board was never
// polled and the handshake timed out against a host that was reachable all
// along.
BOOST_AUTO_TEST_CASE(tcp_writes_made_while_connecting_are_accepted)
{
    TcpTransport transport;
    transport.open(closedLocalPort());

    BOOST_TEST(transport.write(QByteArray("$I\n")) == 3);
    BOOST_TEST(transport.writeRealtime(QByteArray("?")) == 1);

    // Once the attempt is over -- refused, or given up on by the connect
    // timer -- there is nothing left to buffer against and a write is
    // honestly refused rather than queued for a connection that will never
    // come.
    QSignalSpy droppedSpy(&transport, &ITransport::disconnected);
    BOOST_TEST(droppedSpy.wait(5000));
    BOOST_TEST(transport.write(QByteArray("?")) == -1);
}

// Disconnect pressed while a connect is still in flight. abort(), not
// disconnectFromHost(), because a graceful disconnect on a socket in
// ConnectingState leaves the attempt running -- which is how a cancelled
// connect used to leave both a socket and a 3 s timer behind.
BOOST_AUTO_TEST_CASE(tcp_close_during_connect_abandons_the_attempt)
{
    TcpTransport transport;
    transport.open(closedLocalPort());
    BOOST_REQUIRE(transport.isOpen());

    QSignalSpy droppedSpy(&transport, &ITransport::disconnected);
    transport.close();

    // Nothing emits disconnected() for an attempt that never completed, so
    // close() says it itself -- and exactly once.
    BOOST_TEST(droppedSpy.count() == 1);
    BOOST_TEST(!transport.isOpen());
    BOOST_TEST(transport.write(QByteArray("?")) == -1);
}

// The controller is off: loopback refuses immediately. The failure has to
// reach the session as BOTH signals -- transportError says what went wrong,
// and disconnected is what moves GrblSession out of Validating. A failed
// connect has no disconnected() of its own (QTcpSocket emits that only for a
// link that was established), so while open() blocked, its `false` return was
// the only thing that said so, and nothing replaced it until now.
BOOST_AUTO_TEST_CASE(tcp_a_refused_connection_is_reported_as_an_error_and_a_drop)
{
    TcpTransport transport;
    QSignalSpy errorSpy(&transport, &ITransport::transportError);
    QSignalSpy droppedSpy(&transport, &ITransport::disconnected);

    BOOST_TEST(transport.open(closedLocalPort()));

    // Deliberately tolerant of WHEN: a refusal on loopback may be reported
    // from inside connectToHost() or on the next event-loop pass, and the
    // contract is that it is reported at all, without open() having waited.
    // (Boost.Test forbids `||` inside BOOST_TEST, hence the locals.)
    const bool errorArrived = errorSpy.count() > 0 || errorSpy.wait(5000);
    const bool dropArrived = droppedSpy.count() > 0 || droppedSpy.wait(5000);
    BOOST_TEST(errorArrived);
    BOOST_TEST(dropArrived);
    BOOST_TEST(!transport.isOpen());
}

// Writes buffered while ConnectingState is in flight must be flushed once
// ConnectedState arrives, and a remote close on an established connection
// must emit disconnected() exactly ONCE (not once in errorOccurred and a
// second time in QTcpSocket::disconnected).
BOOST_AUTO_TEST_CASE(tcp_buffered_writes_reach_peer_and_remote_drop_emits_disconnected_once)
{
    QTcpServer server;
    BOOST_REQUIRE(server.listen(QHostAddress::LocalHost, 0));

    TransportConfig config;
    config.kind = TransportKind::Tcp;
    config.host = QStringLiteral("127.0.0.1");
    config.port = server.serverPort();

    TcpTransport transport;
    QSignalSpy droppedSpy(&transport, &ITransport::disconnected);
    BOOST_REQUIRE(transport.open(config));

    // Written immediately after open(), before the handshake completes.
    BOOST_TEST(transport.write(QByteArray("$I\n")) == 3);
    BOOST_TEST(transport.writeRealtime(QByteArray("?")) == 1);

    BOOST_REQUIRE(server.waitForNewConnection(5000));
    QTcpSocket* peer = server.nextPendingConnection();
    BOOST_REQUIRE(peer != nullptr);

    QByteArray received;
    QElapsedTimer deadline;
    deadline.start();
    while (received.size() < 4 && deadline.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        received.append(peer->readAll());
    }
    BOOST_TEST(received == QByteArray("$I\n?"));

    // Remote closes an established connection: disconnected() must fire once.
    peer->close();
    BOOST_TEST(droppedSpy.wait(5000));
    // Give any duplicate event a chance to arrive.
    QCoreApplication::processEvents();
    BOOST_TEST(droppedSpy.count() == 1);
    BOOST_TEST(!transport.isOpen());
}

// The connecting write buffer is bounded (4 KB) so a session talking to a
// silent host cannot grow memory unboundedly.
BOOST_AUTO_TEST_CASE(tcp_pending_write_buffer_enforces_cap)
{
    TcpTransport transport;
    BOOST_REQUIRE(transport.open(closedLocalPort()));

    const QByteArray fullCap(4096, 'A');
    BOOST_TEST(transport.write(fullCap) == 4096);
    BOOST_TEST(transport.write(QByteArray("B")) == -1);
}
