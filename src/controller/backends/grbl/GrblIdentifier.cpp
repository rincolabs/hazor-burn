#include "GrblIdentifier.hpp"

#include "GrblSession.hpp"
#include "machine/transport/ITransport.hpp"
#include "machine/transport/SerialTransport.hpp"

#include <QDebug>
#include <QTimer>

namespace {

GrblIdentifyFailureReason toIdentifyFailure(TransportErrorKind kind)
{
    switch (kind) {
        case TransportErrorKind::PermissionDenied: return GrblIdentifyFailureReason::PermissionDenied;
        case TransportErrorKind::Busy: return GrblIdentifyFailureReason::Busy;
        case TransportErrorKind::NotFound: return GrblIdentifyFailureReason::NotFound;
        case TransportErrorKind::Disconnected: return GrblIdentifyFailureReason::Disconnected;
        case TransportErrorKind::Unknown: return GrblIdentifyFailureReason::Unknown;
    }
    return GrblIdentifyFailureReason::Unknown;
}

constexpr int kPortReopenDelayMs = 400;
// Covers the whole post-validation read ($I/$$ plus their idle windows).
constexpr int kOverallAttemptCapMs = 20000;

} // namespace

GrblIdentifier::GrblIdentifier(QObject* parent) : QObject(parent)
{
    m_attemptTimer.setSingleShot(true);
    connect(&m_attemptTimer, &QTimer::timeout, this, &GrblIdentifier::onTimeout);

    m_reopenTimer.setSingleShot(true);
    connect(&m_reopenTimer, &QTimer::timeout, this, &GrblIdentifier::tryNextBaudRate);

    m_overallTimer.setSingleShot(true);
    connect(&m_overallTimer, &QTimer::timeout, this, &GrblIdentifier::onTimeout);
}

GrblIdentifier::~GrblIdentifier()
{
    teardownAttempt();
}

void GrblIdentifier::start(const QString& serialPort, std::vector<int> baudRates, int perAttemptTimeoutMs)
{
    teardownAttempt(); // a second start() replaces whatever was in flight
    m_serialPort = serialPort;
    m_baudRates = std::move(baudRates);
    m_nextBaudIndex = 0;
    m_perAttemptTimeoutMs = perAttemptTimeoutMs;
    tryNextBaudRate();
}

void GrblIdentifier::cancel()
{
    teardownAttempt();
}

void GrblIdentifier::scheduleNextBaudRate()
{
    teardownAttempt(); // closes the previous baud rate's port before reconfiguring (§4)
    m_reopenTimer.start(kPortReopenDelayMs);
}

void GrblIdentifier::tryNextBaudRate()
{
    teardownAttempt();

    if (m_nextBaudIndex >= m_baudRates.size()) {
        GrblIdentifyResult result;
        result.ok = false;
        result.baudRate = m_baudRates.empty() ? 0 : m_baudRates.back();
        result.failureReason = GrblIdentifyFailureReason::Timeout;
        emit failed(result);
        return;
    }

    const int baud = m_baudRates[m_nextBaudIndex++];
    m_lastStatus = MachineStatus();

    MachineProfile profile;
    profile.transport.kind = TransportKind::Serial;
    profile.transport.serialPort = m_serialPort;
    profile.transport.baudRate = baud;

    auto* transport = new SerialTransport();
    m_transport = transport;
    m_session = std::make_unique<GrblSession>(transport, profile);
    transport->setParent(m_session.get());
    // This class owns the timing of an attempt (silence + overall cap);
    // the session's own watchdog would fire mid-cycle and report a failure
    // instead of letting the next baud rate be tried.
    m_session->setConnectTimeoutMs(0);

    // The timeout measures SILENCE, not elapsed time: a board that is
    // still answering has not failed. Judging an attempt by wall-clock
    // killed runs that were mid-way through a perfectly good settings
    // dump, which then restarted from scratch on the next baud rate.
    connect(transport, &ITransport::bytesReceived, this, [this](const QByteArray&) {
        if (m_attemptTimer.isActive()) m_attemptTimer.start(m_perAttemptTimeoutMs);
    });

    connect(m_session.get(), &IDeviceSession::connectionStateChanged, this,
            [this](ConnectionState) { onStatusChanged(); });
    connect(m_session.get(), &IDeviceSession::statusChanged, this,
            [this](MachineStatus status) { m_lastStatus = status; });
    // Deferred for the same reason as the handlers below: finishing tears
    // the session down, and it is the session that emitted this.
    connect(m_session.get(), &GrblSession::infoReadFinished, this, [this]() {
        QTimer::singleShot(0, this, &GrblIdentifier::finishSuccessfulAttempt);
    });
    connect(m_session.get(), &IDeviceSession::deviceError, this, &GrblIdentifier::onDeviceError);

    emit attemptStarted(baud);
    m_attemptTimer.start(m_perAttemptTimeoutMs);
    m_overallTimer.start(kOverallAttemptCapMs);
    m_session->connectDevice();
}

// Both handlers below only SCHEDULE their reaction (QTimer::singleShot(0, ...))
// instead of acting immediately: the signals are emitted from deep inside a
// GrblSession member function that is still executing, and teardownAttempt()
// destroys that very GrblSession -- doing so synchronously would free it out
// from under its own call stack.
void GrblIdentifier::onStatusChanged()
{
    QTimer::singleShot(0, this, [this]() {
        if (!m_session || m_session->connectionState() != ConnectionState::Ready) return;
        // The machine answered, so silence is no longer evidence of a dead
        // port -- the deliberate pause before $I/$$ is exactly that. From
        // here the session's own read decides when this attempt is done.
        m_attemptTimer.stop();
    });
}

void GrblIdentifier::finishSuccessfulAttempt()
{
    if (!m_session) return;

    GrblIdentifyResult result;
    result.ok = true;
    result.baudRate = m_baudRates[m_nextBaudIndex - 1];
    result.firmware = m_session->firmware();
    result.settings = m_session->controllerSettings();
    result.rawSettings = m_session->settings();
    result.status = m_lastStatus;
    qDebug() << "[GrblIdentifier] succeeded -- rawSettings has" << result.rawSettings.raw.size()
             << "entries; maxSpindleSpeed=" << result.settings.maxSpindleSpeed.value.value_or(-1);
    teardownAttempt();
    emit succeeded(result);
}

void GrblIdentifier::onDeviceError(MachineError error)
{
    QTimer::singleShot(0, this, [this, error]() {
        if (!m_session || m_session->connectionState() != ConnectionState::Disconnected) {
            // Mid-connect noise (a wrong baud rate's garbled bytes, or a
            // real ALARM) -- let the silence timeout decide if this port
            // never answers at all.
            return;
        }

        // The transport itself failed to open or dropped -- not a
        // baud-rate problem, so cycling the remaining baud rates on this
        // same port cannot help.
        GrblIdentifyResult result;
        result.ok = false;
        result.baudRate = m_baudRates[m_nextBaudIndex - 1];
        result.failureDetail = error.message;
        result.failureReason = m_transport ? toIdentifyFailure(m_transport->lastErrorKind())
                                            : GrblIdentifyFailureReason::Unknown;
        teardownAttempt();
        emit failed(result);
    });
}

void GrblIdentifier::onTimeout()
{
    // The machine already answered at this baud rate, so whatever the info
    // read collected is what this port has to offer. Moving on to the next
    // baud rate would throw away a working identification.
    if (m_session && m_session->connectionState() == ConnectionState::Ready) {
        finishSuccessfulAttempt();
        return;
    }
    scheduleNextBaudRate();
}

void GrblIdentifier::teardownAttempt()
{
    m_attemptTimer.stop();
    m_overallTimer.stop();
    m_reopenTimer.stop();
    if (m_session) m_session->disconnectDevice();
    m_session.reset(); // Qt-parented m_transport is destroyed along with it
    m_transport = nullptr;
}
