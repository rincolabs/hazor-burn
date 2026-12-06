#include "DeviceLink.hpp"

#include "machine/controller/DeviceConsoleLog.hpp"

namespace machine {

DeviceLink::DeviceLink(QObject* parent) : QObject(parent) {}

// Whatever is still open goes down here rather than in close(), so an owner
// that forgot to call it still does not leak a live port -- but the owner is
// expected to call close() first, because by the time a destructor runs on
// this thread the event loop is already gone and a session cannot report
// anything it would want to.
DeviceLink::~DeviceLink()
{
    if (m_session) m_session->disconnectDevice();
}

void DeviceLink::open(quint64 epoch, const IControllerBackend* backend, MachineProfile profile,
                      DeviceConsoleLog* log, machine::safety::SafetyPolicy policy)
{
    // Adopted by close() below before anything else happens, so even the
    // errors this function reports already carry the new epoch -- a failure
    // to open THIS session is news about this one, not the last.
    close(epoch);

    m_backend = backend;
    m_profile = std::move(profile);
    if (!m_backend) {
        emit deviceError({QStringLiteral("No backend selected for this machine"), false}, m_epoch);
        return;
    }

    m_session = m_backend->createSession(m_profile);
    if (!m_session) {
        emit deviceError({QStringLiteral("Backend could not create a session"), false}, m_epoch);
        return;
    }

    wireSession(log, policy);
    m_spooler = std::make_unique<Spooler>(m_session.get());
    markChanged(true);
}

void DeviceLink::close(quint64 epoch)
{
    if (!m_session) {
        // Adopted even when there was nothing to close: the facade has moved
        // on to a new session either way, so open()'s own errors (no backend,
        // createSession failure) already carry the new epoch.
        m_epoch = epoch;
        return;
    }

    // Tear down the outgoing session STILL UNDER ITS OWN EPOCH. Calling
    // disconnectDevice() emits controllerReset(), jobFinished(Aborted) and
    // connection/error signals for the machine that is being replaced -- if
    // m_epoch were updated first, those teardown signals would leave here
    // stamped with the NEW epoch and turn the new profile's Idle into Aborted.
    m_session->disconnectDevice();
    // The spooler observes the session, so it goes first.
    m_spooler.reset();
    m_session.reset();
    m_epoch = epoch;
    markChanged(true);
}

// Every signal the facade mirrors, wired once. Nothing here is per-G-code-line
// except protocolLine, which is gated -- see its comment.
void DeviceLink::wireSession(DeviceConsoleLog* log, const machine::safety::SafetyPolicy& policy)
{
    // The log belongs to the controller, not to the session: an operator
    // reconnecting to chase a fault needs the lines from before the drop.
    m_session->setConsoleLog(log);
    m_session->setSafetyPolicy(policy);

    IDeviceSession* session = m_session.get();

    connect(session, &IDeviceSession::connectionStateChanged, this,
            [this](ConnectionState) { markChanged(true); });
    // $I/$$ settled: the firmware's identity and the controller's settings are
    // in, and until they were, validation judged a job against a machine whose
    // spindle scale and feed ceiling were still unknown.
    connect(session, &IDeviceSession::infoReadFinished, this,
            [this]() { markChanged(true); });
    connect(session, &IDeviceSession::controllerSettingsChanged, this,
            [this]() { markChanged(true); });
    connect(session, &IDeviceSession::statusChanged, this, [this](MachineStatus status) {
        // GRBL reports its work offset only every so often, so the one place
        // it can be noticed moving is a status report. Compared against what
        // was last PUBLISHED, so the facade's own re-judge happens exactly
        // once per real change.
        if (m_session && m_session->workCoordinateOffset() != m_published.workOffset)
            markChanged(true);
        emit statusChanged(status, m_epoch);
    });
    // Stamped rather than forwarded. These used to be straight
    // signal-to-signal connections, which is what made them untraceable to a
    // session once the facade had moved on -- see open()'s comment on the
    // epoch. m_epoch is read at EMIT time on this thread, so a fact leaves
    // here labelled with whichever session was current when it happened.
    connect(session, &IDeviceSession::positionChanged, this,
            [this](geometry::PointUm position) { emit positionChanged(position, m_epoch); });
    connect(session, &IDeviceSession::zPositionChanged, this,
            [this](units::Micron deviceZ) { emit zPositionChanged(deviceZ, m_epoch); });
    connect(session, &IDeviceSession::progressChanged, this,
            [this](int done, int total) { emit progressChanged(done, total, m_epoch); });
    connect(session, &IDeviceSession::jobFinished, this,
            [this](JobOutcome outcome) { emit jobFinished(outcome, m_epoch); });
    connect(session, &IDeviceSession::jobHeld, this,
            [this](const QString& reason) { emit jobHeld(reason, m_epoch); });
    connect(session, &IDeviceSession::deviceError, this,
            [this](const MachineError& error) { emit deviceError(error, m_epoch); });
    connect(session, &IDeviceSession::controllerReset, this,
            [this]() { emit controllerReset(m_epoch); });
    connect(session, &IDeviceSession::homingFinished, this,
            [this]() { emit homingFinished(m_epoch); });
    connect(session, &IDeviceSession::safetyEvent, this,
            [this](const machine::safety::SafetyEvent& event) { emit safetyEvent(event, m_epoch); });
    // THE ONE GATE ON THIS LANE. A raster retires hundreds of lines a second
    // and every mirrored one is a queued event with a QString in it; the only
    // consumer (MachineEditScreen's $-write handshake) can act only when no
    // job is streaming, because a session refuses manual commands then. So
    // the lane is mirrored exactly when it is useful, and the unbounded queue
    // the console used to be is not recreated inside Qt's event loop. The
    // console itself reads DeviceConsoleLog, which the session fills either
    // way.
    connect(session, &IDeviceSession::protocolLine, this,
            [this](DeviceConsoleMessageKind kind, const QString& text) {
        if (jobInFlight()) return;
        emit protocolLine(kind, text, m_epoch);
    });
}

void DeviceLink::connectDevice()
{
    if (m_session) m_session->connectDevice();
}

void DeviceLink::disconnectDevice()
{
    if (!m_session) return;
    m_session->disconnectDevice();
    // disconnectDevice() reports its own state change through the session's
    // signal, but a session that was never connected emits nothing -- and the
    // facade still has to hear that this is where it ended up.
    markChanged(true);
}

void DeviceLink::setSafetyPolicy(machine::safety::SafetyPolicy policy)
{
    if (m_session) m_session->setSafetyPolicy(policy);
}

void DeviceLink::submit(std::shared_ptr<CompiledJob> job)
{
    if (!m_spooler) {
        emit jobRejected(QStringLiteral("This machine has no session to run a job on"), m_epoch);
        return;
    }
    if (!m_spooler->enqueue(std::move(job))) {
        // The spooler is the authority on "one run at a time" (see its
        // enqueue()), and the facade's lifecycle gate is only the first line
        // of defence -- the queued hop means two Submits can be in flight
        // before either is recorded. A refusal by the SESSION (not Ready,
        // wrong delivery) arrives here too, and has to: the facade has
        // already set Running, and this signal is the only thing that can
        // take it back out again.
        emit jobRejected(
            QStringLiteral("The machine would not start this job -- it is already "
                           "running one, or it is not ready"),
            m_epoch);
    }
}

void DeviceLink::pause()
{
    if (m_spooler) m_spooler->pause();
}

void DeviceLink::resume()
{
    if (m_spooler) m_spooler->resume();
}

void DeviceLink::stop()
{
    if (m_spooler) m_spooler->stop();
}

void DeviceLink::frame(std::array<geometry::PointUm, 4> outline,
                       std::optional<geometry::PointUm> returnTo,
                       std::optional<double> feedMmPerMin)
{
    if (m_session) m_session->frame(outline, returnTo, feedMmPerMin);
}

void DeviceLink::jog(units::Micron dx, units::Micron dy, units::Micron dz,
                     std::optional<double> feedMmPerMin)
{
    if (m_session) m_session->jog(dx, dy, dz, feedMmPerMin);
}

void DeviceLink::home()
{
    if (m_session) m_session->home();
}

// The bool every one of these verbs used to return said two different things
// at once: "the application would not send it" and "the interlock refused
// it". The first is knowable on the UI thread (MachineController answers it
// from its mirror, before the hop); the second arrives as safetyEvent(), and
// always did -- it was simply read off the return value by callers standing
// close enough to see both. Across a thread boundary only one of them can be
// a return value, so neither is.
void DeviceLink::moveTo(geometry::PointUm workUm, std::optional<double> feedMmPerMin)
{
    if (m_session) m_session->moveTo(workUm, feedMmPerMin);
}

void DeviceLink::testFire(double powerPercent, int durationMs)
{
    if (m_session) m_session->testFire(powerPercent, durationMs);
}

void DeviceLink::clearAlarm()
{
    if (m_session) m_session->clearAlarm();
}

void DeviceLink::sendConsoleCommand(QString command)
{
    if (m_session) m_session->sendConsoleCommand(command);
}

void DeviceLink::markChanged(bool judged)
{
    if (judged) ++m_validationGeneration;
    if (m_publishPending) return;
    m_publishPending = true;
    // A posted call rather than a direct one: a burst of session events must
    // collapse into one publish, and several of them arrive from inside the
    // session's own handleLine() -- which still owes grbl its next line.
    QMetaObject::invokeMethod(this, &DeviceLink::publishSnapshot, Qt::QueuedConnection);
}

DeviceSnapshot DeviceLink::readSnapshot() const
{
    DeviceSnapshot snapshot;
    snapshot.validationGeneration = m_validationGeneration;
    snapshot.epoch = m_epoch;
    if (!m_session) {
        // No session is a real state, not a missing answer: the backend's own
        // capability table is still what a plan is judged against before
        // anything is connected, and the facade resolves that from the
        // profile. Everything else stays empty.
        return snapshot;
    }
    snapshot.connection = m_session->connectionState();
    snapshot.firmware = m_session->firmware();
    snapshot.capabilities = m_session->capabilities();
    snapshot.settings = m_session->controllerSettings();
    snapshot.firmwareValues = m_session->rawControllerSettings();
    snapshot.firmwareTextValues = m_session->rawControllerSettingTexts();
    snapshot.workOffset = m_session->workCoordinateOffset();
    return snapshot;
}

void DeviceLink::publishSnapshot()
{
    m_publishPending = false;

    const DeviceSnapshot next = readSnapshot();
    // Nothing the facade acts on moved, so nothing crosses. The three fields
    // compared are the three it branches on; the rest ride along and are only
    // READ when the generation says they are worth re-reading.
    if (next.epoch == m_published.epoch
        && next.connection == m_published.connection
        && next.workOffset == m_published.workOffset
        && next.validationGeneration == m_published.validationGeneration) {
        return;
    }

    m_published = next;
    emit snapshotChanged(next);
}

} // namespace machine
