#include "SimulatorEngine.hpp"

#include "SimProvisioning.hpp"
#include "hazor_sim.h"
#include "machine/profile/VirtualMachine.hpp"
#include "sim_trace.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QMutex>
#include <QStandardPaths>
#include <QThread>

namespace {

// Long enough for the firmware's own boot (it waits a simulated second before
// reading its UART) plus eight settings round-trips, and far inside
// GrblSession's 10 s connect timeout.
constexpr int kStartupTimeoutMs = 5000;

// Trace resolution for a machine running in real time: 0.1 mm of travel or
// 5 ms, which is finer than a window redrawing at 30 Hz can show.
constexpr quint32 kLiveTraceMinSteps = 8;
constexpr quint32 kLiveTraceMinUs = 5000;

// How often the trace is emptied and handed on. Matches the rate a window
// redraws at, which is the only thing waiting for it.
constexpr int kMotionDrainMs = 33;

// The firmware persists its settings ($n) to a file, the way a real board
// persists them to EEPROM. It has to be a writable per-user location: the
// upstream default is the process working directory, which for an installed
// GUI application is wrong (read-only, or shared between users).
QString eepromPath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                        + QStringLiteral("/virtual-machine");
    QDir().mkpath(dir);

    return dir + QStringLiteral("/EEPROM.DAT");
}

// Claimed from the UI thread by the operational machine and from a worker
// thread by an offline calculation, so the owner needs a lock of its own.
QMutex g_ownerMutex;
SimulatorEngine::Owner g_owner = SimulatorEngine::Owner::None;

} // namespace

// Posted rather than called: start() and stop() drive this object's QTimers
// and its startup state machine, and a QTimer may only be touched from the
// thread that owns it. Unconditionally queued, even for a caller already on
// that thread, so the ready() a re-start re-emits can never land inside the
// transport's own open().
void SimulatorEngine::requestStart()
{
    QMetaObject::invokeMethod(&instance(), []() { instance().start(); },
                              Qt::QueuedConnection);
}

void SimulatorEngine::requestStop()
{
    QMetaObject::invokeMethod(&instance(), []() { instance().stop(); },
                              Qt::QueuedConnection);
}

bool SimulatorEngine::claim(Owner owner)
{
    if (owner == Owner::None)
        return false;

    QMutexLocker locker(&g_ownerMutex);

    // Re-claiming is how a SESSION that is already up asks again (an open() on
    // an open transport), and must not be mistaken for contention. An offline
    // calculation gets no such pass: two of them would each start and stop the
    // one firmware under the other, so the second has to wait its turn (the
    // Preview's worker queue is what makes it wait) rather than be let in.
    if (g_owner != Owner::None && !(g_owner == owner && owner == Owner::Operational))
        return false;

    g_owner = owner;

    return true;
}

void SimulatorEngine::relinquish(Owner owner)
{
    QMutexLocker locker(&g_ownerMutex);

    if (g_owner == owner)
        g_owner = Owner::None;
}

SimulatorEngine::Owner SimulatorEngine::currentOwner()
{
    QMutexLocker locker(&g_ownerMutex);

    return g_owner;
}

// THE ENGINE AND THE THREAD IT LIVES ON, as one lifetime.
//
// The engine is built on whichever thread calls instance() first (main.cpp
// makes that the main one explicitly) and immediately pushed onto
// `hazor-sim-bridge`, taking its two child timers with it. From then on
// every call that touches the firmware or a timer arrives as a queued
// invocation, and the main thread is off the virtual machine's byte lane.
//
// TEARDOWN IS THE PART THAT HAS TO BE EXACT. The firmware owns two native
// threads; leaving them running past the destruction of the statics they
// read from is a crash at exit, and stopping them from the wrong thread is
// a QTimer warning at best. So shutdown() blocks the CALLER (the main
// thread, at aboutToQuit -- the last moment a queued call can still be
// served) just long enough for the bridge to run stop(), then joins the
// bridge. That is the one place blocking on hazor_sim_stop() is correct:
// the application is already going away, and the alternative is a process
// that outlives its own firmware.
class SimulatorEngineHost {
public:
    SimulatorEngineHost()
    {
        m_thread.setObjectName(QStringLiteral("hazor-sim-bridge"));
        m_engine.moveToThread(&m_thread);
        m_thread.start();

        // Connected to the application rather than to the engine: the slot
        // has to run on the main thread (it joins the bridge from outside),
        // and an engine-context connection would deliver it to the bridge.
        //
        // TWO SIGNALS, because two kinds of process end here. aboutToQuit is
        // the one that matters -- it fires inside exec() while everything is
        // still alive, which is the whole point of stopping the firmware
        // there rather than from a static destructor. destroyed() is the
        // backstop for a process that never exec'd at all (a headless test
        // harness that builds a QCoreApplication and deletes it), where
        // aboutToQuit never comes and the alternative is joining a thread
        // after Qt's own statics have started going away. shutdown() is
        // idempotent, so whichever arrives first wins.
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QObject::connect(app, &QCoreApplication::aboutToQuit, app,
                             [this]() { shutdown(); });
            QObject::connect(app, &QObject::destroyed, app, [this]() { shutdown(); });
        }
    }

    ~SimulatorEngineHost() { shutdown(); }

    SimulatorEngine& engine() { return m_engine; }

    // Idempotent: aboutToQuit normally gets here first, and the destructor
    // covers a process that never raised it (a test harness, a hard exit
    // path).
    void shutdown()
    {
        if (!m_thread.isRunning()) return;
        // Blocking on purpose, and safe: the bridge thread never waits on
        // the main one, so there is no cycle to deadlock on.
        QMetaObject::invokeMethod(&m_engine, [this]() { m_engine.stop(); },
                                  Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait();
    }

private:
    QThread m_thread;
    SimulatorEngine m_engine;
};

SimulatorEngine& SimulatorEngine::instance()
{
    // Destroyed in reverse: the host joins the bridge first, so the engine
    // is already stopped and timer-free by the time its own destructor runs
    // (on the main thread, with its thread affinity pointing at a QThread
    // that has finished -- harmless only because of that ordering).
    static SimulatorEngineHost host;

    return host.engine();
}

SimulatorEngine::SimulatorEngine(QObject* parent) : QObject(parent)
{
    // motion() crosses to the main thread, so the batch has to be a type
    // Qt's event queue can carry.
    qRegisterMetaType<std::vector<MotionSample>>();

    m_startupTimeout.setSingleShot(true);
    connect(&m_startupTimeout, &QTimer::timeout, this, [this]() {
        qWarning() << "[sim] firmware did not finish provisioning in" << kStartupTimeoutMs
                   << "ms -- continuing anyway";
        finishStartup();
    });

    m_motionTimer.setInterval(kMotionDrainMs);
    connect(&m_motionTimer, &QTimer::timeout, this, &SimulatorEngine::drainMotion);
}

SimulatorEngine::~SimulatorEngine()
{
    // Backstop only -- SimulatorEngineHost::shutdown() already stopped the
    // engine on its own thread. Avoid touching child QTimers from the main
    // thread when teardown already completed cleanly.
    if (m_state != State::Stopped || currentOwner() == Owner::Operational)
        stop();
}

bool SimulatorEngine::start()
{
    if (!claim(Owner::Operational)) {
        emit failed(tr("The virtual machine's firmware is busy pre-calculating a preview"));
        return false;
    }

    if (hazor_sim_is_running()) {
        // A firmware left up by a previous session never boots again, so it
        // never emits ready() again either -- and the transport that just
        // asked for it has nothing else to learn readiness from. Re-stating
        // it is the whole answer; it is idempotent on every receiver.
        if (m_state == State::Ready)
            emit ready();
        return true;
    }

    m_startupBuffer.clear();
    m_provisioningRepliesPending = 0;
    m_state = State::Booting;

    hazor_sim_set_notify(&SimulatorEngine::onOutputReady, this);

    const QByteArray path = eepromPath().toLocal8Bit();
    hazor_sim_config_t config = {};
    config.eeprom_path = path.constData();
    // Real time: the point of the virtual machine is that a job takes as long
    // as it would on the bench, so estimates and the preview mean something.
    config.speedup = 1.0f;

    const hazor_sim_status_t started = hazor_sim_start(&config);
    if (started != HAZOR_SIM_OK) {
        hazor_sim_set_notify(nullptr, nullptr);
        m_state = State::Stopped;
        relinquish(Owner::Operational);
        // Worth separating: one of these is worth trying again and the other
        // never will be until the application is restarted.
        emit failed(started == HAZOR_SIM_ERR_POISONED
            ? tr("The virtual machine's firmware stopped responding earlier and could not be "
                 "shut down. Restart Hazor Burn to use it again.")
            : tr("Could not start the virtual machine's firmware"));
        return false;
    }

    {
        QMutexLocker locker(&m_writeMutex);
        m_acceptingWrites = true;
    }

    m_startupTimeout.start(kStartupTimeoutMs);
    sim_trace_start(kLiveTraceMinSteps, kLiveTraceMinUs);
    m_motionTimer.start();

    return true;
}

void SimulatorEngine::stop()
{
    m_startupTimeout.stop();
    m_motionTimer.stop();

    // Close the write gate under m_writeMutex BEFORE tearing the firmware down,
    // then release it before hazor_sim_stop()'s up-to-3s join: any in-flight
    // write() on the device thread finishes first, and no new write() can race
    // teardown or leak into a later OfflineSimulator run.
    {
        QMutexLocker locker(&m_writeMutex);
        m_acceptingWrites = false;
    }

    // Only tear down the shared firmware if Operational actually owns it. An
    // optimistic SimulatorTransport::open() followed by close() before
    // failed() returns -- or an application shutdown while a Preview worker
    // still holds Owner::Offline -- must never call hazor_sim_stop() out from
    // under OfflineSimulator.
    if (currentOwner() == Owner::Operational) {
        sim_trace_stop();

        if (hazor_sim_is_running()) {
            hazor_sim_stop();
            hazor_sim_set_notify(nullptr, nullptr);
        }

        relinquish(Owner::Operational);
    }

    m_state = State::Stopped;
    m_startupBuffer.clear();
    m_provisioningRepliesPending = 0;
    // A queued drain() landing after a restart would otherwise mix two boots.
    m_drainQueued.store(false, std::memory_order_relaxed);
}

bool SimulatorEngine::isRunning() const
{
    return hazor_sim_is_running() != 0;
}

// The rx ring is single-producer (hazor_sim.c), and there are now two callers
// on two threads: the session, from the device thread, and sendProvisioning()
// from this one. Mutual exclusion is exactly what that ring's discipline asks
// for -- one producer AT A TIME -- and the ring's own release/acquire indices
// carry the bytes across.
qint64 SimulatorEngine::write(const QByteArray& data)
{
    QMutexLocker locker(&m_writeMutex);

    if (!m_acceptingWrites || !hazor_sim_is_running())
        return -1;

    return static_cast<qint64>(
        hazor_sim_write(reinterpret_cast<const uint8_t*>(data.constData()),
                        static_cast<size_t>(data.size())));
}

void SimulatorEngine::drainMotion()
{
    // Only the operational machine's motion belongs to this engine's readers.
    // The trace is one ring, so draining it while a Preview is being
    // pre-calculated would be eating that calculation's samples -- and the
    // timeline would come out with holes neither side could explain.
    if (currentOwner() != Owner::Operational)
        return;

    // The view, not the whole profile: it is the only part of it the trace
    // needs, and resolving it under the lock keeps a profile swap from
    // landing half-applied in the middle of a drain.
    machine::MachineView view;
    {
        QMutexLocker locker(&m_profileMutex);
        view = makeMachineView(m_profile.hardware, m_profile.user);
    }

    const std::vector<MotionSample> samples = machine::drainMotionTrace(view);
    if (samples.empty())
        return;

    emit motion(samples);
}

void SimulatorEngine::onOutputReady(void* user)
{
    auto* engine = static_cast<SimulatorEngine*>(user);

    // Runs on the simulator thread: a queued invocation is the only thing that
    // may touch `engine` from here.
    if (engine->m_drainQueued.exchange(true, std::memory_order_acq_rel))
        return;

    QMetaObject::invokeMethod(engine, &SimulatorEngine::drain, Qt::QueuedConnection);
}

void SimulatorEngine::drain()
{
    m_drainQueued.store(false, std::memory_order_release);

    // Only the operational machine's bytes belong to this engine's readers, for
    // the same reason drainMotion() checks: the firmware's output is ONE
    // single-consumer ring, and an offline Preview polls it from its worker
    // thread. A drain() still queued on the UI thread when a calculation
    // starts -- stop() clears the coalescing flag but cannot unqueue the event
    // already posted -- would take bytes out from under that worker. The ack
    // it stole would never arrive, and the stream loop would sit on a full
    // window until its timeout: a progress bar that stops moving seconds after
    // it started, with nothing wrong that the firmware could report.
    if (currentOwner() != Owner::Operational)
        return;

    QByteArray chunk;
    uint8_t buffer[1024];
    size_t read;

    while ((read = hazor_sim_read(buffer, sizeof(buffer))) > 0)
        chunk.append(reinterpret_cast<const char*>(buffer), static_cast<qsizetype>(read));

    if (chunk.isEmpty())
        return;

    if (m_state != State::Ready) {
        advanceStartup(chunk);
        return;
    }

    emit bytesReceived(chunk);
}

void SimulatorEngine::advanceStartup(const QByteArray& chunk)
{
    m_startupBuffer.append(chunk);

    // The banner ("GrblHAL 1.1f ['$' or '$HELP' for help]") is the first
    // complete line the firmware sends, and the signal that it is listening.
    if (m_state == State::Booting) {
        if (!m_startupBuffer.contains('\n'))
            return;
        sendProvisioning();
    }

    // One `ok` or `error:` per settings line, in order. Counting replies beats
    // waiting for silence: a core revision that rejects one of them answers
    // just as promptly as one that accepts it, and either way the setting has
    // had its turn.
    qsizetype start = 0;
    while (m_provisioningRepliesPending > 0) {
        const qsizetype end = m_startupBuffer.indexOf('\n', start);
        if (end < 0)
            break;

        const QByteArray line = m_startupBuffer.mid(start, end - start).trimmed();
        start = end + 1;

        if (line.startsWith("ok") || line.startsWith("error:")) {
            if (line.startsWith("error:"))
                qWarning() << "[sim] firmware rejected a provisioning setting:" << line;
            --m_provisioningRepliesPending;
        }
    }
    m_startupBuffer.remove(0, start);

    if (m_provisioningRepliesPending == 0)
        finishStartup();
}

void SimulatorEngine::sendProvisioning()
{
    const QList<QByteArray> lines = machine::simProvisioningLines(machineProfile());

    m_state = State::Provisioning;
    m_provisioningRepliesPending = static_cast<int>(lines.size());
    m_startupBuffer.clear();

    for (const QByteArray& line : lines)
        write(line + "\r\n");
}

void SimulatorEngine::finishStartup()
{
    m_startupTimeout.stop();
    // Whatever is left is the tail of the firmware's own startup chatter. The
    // session opens with a soft reset and gets a fresh banner of its own, so
    // forwarding this would only give it a second, stale one.
    m_startupBuffer.clear();
    m_provisioningRepliesPending = 0;
    m_state = State::Ready;

    emit ready();
}

void SimulatorEngine::setMachineProfile(const MachineProfile& profile)
{
    QMutexLocker locker(&m_profileMutex);

    m_profile = profile;
}

MachineProfile SimulatorEngine::machineProfile() const
{
    QMutexLocker locker(&m_profileMutex);

    return m_profile;
}

