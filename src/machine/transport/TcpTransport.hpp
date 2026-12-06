#pragma once

#include "ITransport.hpp"

#include <QByteArray>
#include <QTimer>
#include <memory>

class QTcpSocket;

// A thin ITransport adapter over QTcpSocket (CAM-ARCHITECTURE.md §C.8,
// §D.1) — the same transport kind GRBL-over-network and Ruida's network
// controllers both use (§C.1's "same transport serves different families").
//
// open() STARTS a connection and returns; it does not wait for one. The
// earlier version blocked in waitForConnected(3000), and the thread it blocked
// is DeviceLink's own (AGENTS.md invariant 14) -- so a wrong IP, or a host
// that is simply off, froze the whole device thread for three seconds with no
// close() or shutdown able to get in. The connection therefore completes (or
// fails) through signals, exactly as SimulatorTransport's does, and what
// open() returns is "the attempt is under way". Writes made before the socket
// is up are buffered and flushed when it comes up, which is what lets
// GrblSession's soft-reset-and-poll handshake go out without knowing any of
// this.
class TcpTransport : public ITransport {
    Q_OBJECT

public:
    explicit TcpTransport(QObject* parent = nullptr);
    ~TcpTransport() override;

    bool open(const TransportConfig& config) override;
    void close() override;
    // True from the moment open() starts an attempt until the socket is fully
    // unconnected again, NOT only while the link is up. A session that asked
    // to disconnect mid-connect has to reach close() (which aborts the
    // attempt), and it only calls it for a transport that says it is open.
    bool isOpen() const override;
    qint64 write(const QByteArray& data) override;
    void flush() override;
    qint64 writeRealtime(const QByteArray& data) override;

private:
    void onReadyRead();
    void onConnected();
    void onConnectTimeout();
    // Queues `data` for the flush that follows ConnectedState, or drops it
    // once the cap is reached. Returns what to report as written.
    qint64 bufferWhileConnecting(const QByteArray& data);
    // Ends a failed/aborted attempt: stops the timer, drops anything queued.
    void abandonAttempt();

    // Bounds the connect attempt by hand, now that nothing blocks on it.
    // QTcpSocket has no connect timeout of its own short enough to matter:
    // an unreachable host sits in ConnectingState until the OS gives up,
    // which on Linux is tens of seconds.
    QTimer m_connectTimer;
    // Writes made between open() and ConnectedState. GrblSession sends its
    // soft reset and first `?` the instant open() returns, and on a socket
    // those would otherwise be written to nothing and lost -- the board would
    // then never be polled and the handshake would time out against a host
    // that was reachable all along.
    QByteArray m_pendingWrites;
    // Remembered from open() because QTcpSocket::peerPort() is 0 until
    // ConnectedState, which made timeout messages report "host:0".
    QString m_targetHost;
    quint16 m_targetPort = 0;
    // True only while an initial connect attempt is in flight (between open()
    // and connected/failure/abort). Separates a failed connect (which never
    // gets QTcpSocket::disconnected) from a drop on an established socket
    // (which does, and would otherwise fire disconnected() twice).
    bool m_connecting = false;
    // Set while close() aborts the socket by hand: abort() raises
    // errorOccurred, and our own teardown is not a device fault (the same
    // reason SerialTransport has one).
    bool m_closing = false;
    // Declared LAST so ~QTcpSocket() runs before any of the state above is
    // destroyed, even if a destructor tears down an active socket.
    std::unique_ptr<QTcpSocket> m_socket;
};
