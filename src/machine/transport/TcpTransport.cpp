#include "TcpTransport.hpp"

#include <QTcpSocket>

namespace {
// GRBL/Ruida network controllers are on a LAN, not across the internet —
// a long timeout here would just make a wrong host/port feel like a hang.
constexpr int kConnectTimeoutMs = 3000;
// How much of the handshake may be queued while the socket comes up. GRBL's
// is two bytes (0x18 then '?'); this is room for a few lines of anything,
// and a cap rather than an unbounded buffer because a session that keeps
// writing at a host that never answers must not grow memory for it.
constexpr int kPendingWriteCapBytes = 4096;
}

TcpTransport::TcpTransport(QObject* parent)
    : ITransport(parent)
    , m_socket(std::make_unique<QTcpSocket>())
{
    connect(m_socket.get(), &QTcpSocket::readyRead, this, &TcpTransport::onReadyRead);
    connect(m_socket.get(), &QTcpSocket::connected, this, &TcpTransport::onConnected);
    // The single source of the disconnected() signal for a link that WAS up,
    // covering both our own close() and a remote-initiated drop — connecting
    // once here instead of also emitting manually from close() avoids firing
    // it twice for a locally-initiated disconnect. A connect that never
    // succeeded produces no such signal, which is what the error handler and
    // the timeout below cover instead.
    connect(m_socket.get(), &QTcpSocket::disconnected, this, [this]() {
        abandonAttempt();
        emit disconnected(QStringLiteral("closed"));
    });
    connect(m_socket.get(), &QTcpSocket::errorOccurred, this,
            [this](QAbstractSocket::SocketError) {
        if (m_closing) return; // our own abort(), not a device fault
        const QString message = m_socket->errorString();
        // A FAILED CONNECT HAS NO disconnected() OF ITS OWN: QTcpSocket emits
        // that only for a link that was established. Gated on m_connecting so
        // a drop on an ALREADY-CONNECTED socket (where RemoteHostClosedError
        // arrives while the socket is Closing/Unconnected, right before
        // QTcpSocket::disconnected) does not emit disconnected() twice.
        const bool failedConnect =
            m_connecting && m_socket->state() != QAbstractSocket::ConnectedState;
        if (failedConnect) {
            if (m_socket->state() != QAbstractSocket::UnconnectedState) {
                m_closing = true;
                m_socket->abort();
                m_closing = false;
            }
            abandonAttempt();
        }
        emit transportError(message);
        if (failedConnect) emit disconnected(message);
    });

    m_connectTimer.setSingleShot(true);
    connect(&m_connectTimer, &QTimer::timeout, this, &TcpTransport::onConnectTimeout);
}

// Disconnect signals before tearing the socket down so an active socket
// destroyed mid-connect or mid-run cannot call back into this object.
TcpTransport::~TcpTransport()
{
    m_closing = true;
    m_connectTimer.stop();
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
    }
}

bool TcpTransport::open(const TransportConfig& config)
{
    abandonAttempt();
    if (m_socket->state() != QAbstractSocket::UnconnectedState) {
        m_closing = true;
        m_socket->abort();
        m_closing = false;
    }
    m_targetHost = config.host;
    m_targetPort = config.port;
    m_connecting = true;
    // The timer is armed BEFORE the attempt, not after it: connectToHost()
    // can raise errorOccurred synchronously (an unusable host, EACCES), and
    // the handler for that calls abandonAttempt() to stop this timer -- which
    // it cannot do for a timer that has not been started yet.
    m_connectTimer.start(kConnectTimeoutMs);
    m_socket->connectToHost(config.host, config.port);
    // "The attempt is under way", not "the controller is there" -- see the
    // class comment. If connectToHost() failed synchronously, errorOccurred
    // has already emitted transportError + disconnected and returned the
    // socket to UnconnectedState; returning false keeps GrblSession from
    // entering Connecting and waiting out its own timeout on a dead socket.
    return m_socket->state() != QAbstractSocket::UnconnectedState;
}

void TcpTransport::onConnected()
{
    m_connecting = false;
    m_connectTimer.stop();
    // TCP_NODELAY. Everything this link carries is small and latency-bound:
    // one G-code line, or a single realtime byte whose entire purpose is to
    // arrive NOW (writeRealtime below). Nagle coalesces exactly those into
    // one delayed segment, which would put a feed hold behind the next job
    // line instead of ahead of it.
    m_socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    if (m_pendingWrites.isEmpty()) return;
    const QByteArray pending = std::move(m_pendingWrites);
    m_pendingWrites.clear();
    m_socket->write(pending);
    m_socket->flush();
}

void TcpTransport::onConnectTimeout()
{
    if (m_socket->state() == QAbstractSocket::ConnectedState) return;
    const QString host = !m_targetHost.isEmpty()
        ? m_targetHost
        : (m_socket->peerName().isEmpty()
               ? m_socket->peerAddress().toString()
               : m_socket->peerName());
    const quint16 port = m_targetPort != 0 ? m_targetPort : m_socket->peerPort();
    const QString message = tr("No connection to %1:%2 within %3 ms")
                                .arg(host)
                                .arg(port)
                                .arg(kConnectTimeoutMs);
    // abort() rather than disconnectFromHost(): the socket is in
    // HostLookupState or ConnectingState, where a graceful disconnect has
    // nothing to be graceful about and leaves the attempt pending.
    m_closing = true;
    m_socket->abort();
    m_closing = false;
    abandonAttempt();
    emit transportError(message);
    emit disconnected(message);
}

void TcpTransport::abandonAttempt()
{
    m_connecting = false;
    m_connectTimer.stop();
    m_pendingWrites.clear();
}

void TcpTransport::close()
{
    if (m_socket->state() == QAbstractSocket::UnconnectedState) {
        abandonAttempt();
        return;
    }
    // A connection still being established is aborted, not disconnected
    // gracefully: disconnectFromHost() on a socket in HostLookupState or
    // ConnectingState leaves the attempt running, which is how a Disconnect
    // pressed during a connect used to leave a socket (and a 3 s timer)
    // behind. Nothing emits disconnected() for an attempt that never
    // completed, so this says so itself.
    if (m_connecting) {
        m_closing = true;
        m_socket->abort();
        m_closing = false;
        abandonAttempt();
        emit disconnected(QStringLiteral("closed"));
        return;
    }
    // Already closing an established connection: abort() emits Qt's own
    // disconnected() signal without needing a manual emit here.
    if (m_socket->state() == QAbstractSocket::ClosingState) {
        m_closing = true;
        m_socket->abort();
        m_closing = false;
        return;
    }
    m_socket->disconnectFromHost();
}

bool TcpTransport::isOpen() const
{
    return m_socket->state() != QAbstractSocket::UnconnectedState;
}

qint64 TcpTransport::write(const QByteArray& data)
{
    if (m_socket->state() != QAbstractSocket::ConnectedState)
        return bufferWhileConnecting(data);
    return m_socket->write(data);
}

void TcpTransport::flush()
{
    if (m_socket->state() != QAbstractSocket::ConnectedState) return;
    m_socket->flush();
}

// Same reasoning as SerialTransport's override (and the same honest bound
// -- see ITransport::writeRealtime): a socket has no priority lane either,
// so all this can do is refuse to let a realtime byte wait for the next
// event-loop turn behind job lines Qt has buffered. Nagle is already off
// for this socket (onConnected() sets LowDelayOption), so flush() really
// does put the byte on the wire.
qint64 TcpTransport::writeRealtime(const QByteArray& data)
{
    if (m_socket->state() != QAbstractSocket::ConnectedState)
        return bufferWhileConnecting(data);
    const qint64 written = m_socket->write(data);
    m_socket->flush();
    return written;
}

// Only while an attempt is actually in flight. A write to a socket that is
// not connecting either is a write to nothing, and reporting it as sent
// would have the session wait out an ack for a byte that never existed.
qint64 TcpTransport::bufferWhileConnecting(const QByteArray& data)
{
    if (!m_connecting) return -1;
    if (m_pendingWrites.size() + data.size() > kPendingWriteCapBytes) return -1;
    m_pendingWrites.append(data);
    return data.size();
}

void TcpTransport::onReadyRead()
{
    emit bytesReceived(m_socket->readAll());
}
