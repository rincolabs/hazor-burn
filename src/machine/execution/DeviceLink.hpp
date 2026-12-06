#pragma once

#include "Spooler.hpp"
#include "geometry/PointUm.hpp"
#include "machine/controller/IControllerBackend.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/safety/CommandGuard.hpp"

#include <QObject>
#include <array>
#include <memory>
#include <optional>

class DeviceConsoleLog;

namespace machine {

// EVERYTHING THE FACADE NEEDS TO KNOW ABOUT THE DEVICE, as one value it is
// HANDED rather than a getter it CALLS.
//
// That inversion is the point of the type. Reading `session->firmware()` from
// the UI thread once the session lives on another one is either a race or a
// blocking-queued call, and a blocking call from the UI into the device thread
// is the brake this whole arrangement exists to remove -- the UI would wait on
// the machine, and at shutdown the machine would wait on the UI. So the link
// publishes, the facade mirrors, and no widget ever asks the device a question.
struct DeviceSnapshot {
    ConnectionState connection = ConnectionState::Disconnected;
    FirmwareInfo firmware;
    ControllerCapabilities capabilities;
    ControllerSettingsSnapshot settings;
    // Live numeric `$n=v` table mirrored alongside `settings`, so an offline
    // Preview for a connected physical machine can provision the simulator
    // with its real motion parameters ($110/$111/$120/$121/$11/$12/...)
    // without ever reading across the device-thread boundary (invariant 14).
    QHash<int, double> firmwareValues;
    QHash<int, QString> firmwareTextValues;
    std::optional<geometry::PointUm> workOffset;

    // Bumped whenever something a PLAN is judged against has moved: the
    // controller's settings, its firmware identity, its negotiated
    // capabilities, its work offset, the connection itself. The facade
    // re-validates on a change of this and nothing else, the way the document
    // generations work (AGENTS.md invariant 4) -- JobValidator walks every
    // segment of the toolpath, and a dithered photograph has millions of them,
    // so re-judging on every status report would put that walk on the UI
    // thread once a second.
    quint64 validationGeneration = 0;

    // WHICH SESSION THIS IS ABOUT -- see DeviceLink::open(). Carried on the
    // snapshot for the same reason it is carried on every signal: by the time
    // this lands on the facade, the session it describes may already have
    // been replaced.
    quint64 epoch = 0;
};

// THE DEVICE THREAD'S SIDE OF THE MACHINE (CAM-ARCHITECTURE.md §C.9).
//
// Owns the ITransport / IDeviceSession / Spooler trio and runs them on a
// thread of their own, so the rate a job streams at is no longer a function
// of what the graphics toolkit is doing. The whole class is one shape:
//
//   verbs   in, as QUEUED invocations from MachineController -- never called
//           directly, never returning anything. There is nothing to wait for:
//           a refusal comes back as a signal, like every other device fact.
//   facts   out, as signals. Connected to the facade across the thread
//           boundary, so Qt queues them; all of them are per-second or
//           per-event, never per-G-code-line.
//
// The session is created HERE, inside open(), and not handed in: GrblSession
// holds QTimers as members, and a QTimer belongs to the thread that created
// it -- moveToThread() would leave them behind on the UI thread, where
// start() from this one is an error Qt reports at runtime and nothing else.
// For the same reason the transport is created here (GrblBackend::
// createSession() builds it), which is also what finally puts QSerialPort's
// readyRead on the thread that consumes it.
class DeviceLink : public QObject {
    Q_OBJECT

public:
    explicit DeviceLink(QObject* parent = nullptr);
    ~DeviceLink() override;

    // ── Verbs (queued; see the class comment) ────────────────────────
    // Replaces whatever session is open with one for `profile`. `log` is the
    // controller's console ring, which outlives any one session and is
    // written from this thread (DeviceConsoleLog takes its own lock).
    //
    // `epoch` NAMES THE SESSION, and every fact published from here on
    // carries it. The facade allocates it (MachineController::m_sessionEpoch)
    // and drops anything that does not match the one it last asked for --
    // because the facts in this direction are QUEUED, so the last status
    // report, position and progress of a session that has already been torn
    // down are still sitting in the facade's event queue when the next one
    // opens. They used to land anyway: pick a different machine in the combo
    // and the new, disconnected profile would be shown the old board's
    // position, its Idle status, and -- worst of it -- a jobFinished for a
    // run that belonged to a machine nobody is talking to any more.
    void open(quint64 epoch, const IControllerBackend* backend, MachineProfile profile,
              DeviceConsoleLog* log, machine::safety::SafetyPolicy policy);
    // Disconnects and destroys the session ON THIS THREAD, which is the only
    // place its timers may be destroyed. Also what the owner calls last,
    // before joining the thread. `epoch` is adopted the same way open()
    // adopts it, so the teardown's own publication is not stale by birth.
    void close(quint64 epoch);

    void connectDevice();
    void disconnectDevice();
    void setSafetyPolicy(machine::safety::SafetyPolicy policy);

    void submit(std::shared_ptr<CompiledJob> job);
    void pause();
    void resume();
    void stop();

    void frame(std::array<geometry::PointUm, 4> outline,
               std::optional<geometry::PointUm> returnTo = std::nullopt,
               std::optional<double> feedMmPerMin = std::nullopt);
    void jog(units::Micron dx, units::Micron dy, units::Micron dz,
             std::optional<double> feedMmPerMin);
    void home();
    void moveTo(geometry::PointUm workUm, std::optional<double> feedMmPerMin);
    void testFire(double powerPercent, int durationMs);
    void clearAlarm();
    void sendConsoleCommand(QString command);

signals:
    // EVERY ONE OF THESE ENDS IN THE SESSION EPOCH (see open()). It is the
    // last parameter rather than a wrapper struct because these signals are
    // internal between this class and MachineController -- no view connects
    // to a DeviceLink -- so one extra argument costs a line in each slot and
    // nothing anywhere else. snapshotChanged carries it inside the snapshot,
    // which already is that wrapper.
    //
    // Published whenever any of its fields moved, and never on a clock.
    void snapshotChanged(machine::DeviceSnapshot snapshot);
    void statusChanged(MachineStatus status, quint64 epoch);
    void positionChanged(geometry::PointUm position, quint64 epoch);
    void zPositionChanged(units::Micron deviceZ, quint64 epoch);
    void progressChanged(int done, int total, quint64 epoch);
    void jobFinished(JobOutcome outcome, quint64 epoch);
    // The spooler would not take the job (one run at a time, or the session
    // refused it). The queued verb has no return value to say so with.
    void jobRejected(QString reason, quint64 epoch);
    // Straight through from IDeviceSession::jobHeld.
    void jobHeld(QString reason, quint64 epoch);
    void deviceError(MachineError error, quint64 epoch);
    void controllerReset(quint64 epoch);
    // Straight through from IDeviceSession::homingFinished.
    void homingFinished(quint64 epoch);
    void safetyEvent(machine::safety::SafetyEvent event, quint64 epoch);
    // Mirrored only while no job streams -- see IDeviceSession::protocolLine.
    void protocolLine(DeviceConsoleMessageKind kind, QString text, quint64 epoch);

private:
    void wireSession(DeviceConsoleLog* log, const machine::safety::SafetyPolicy& policy);
    // Marks the snapshot worth re-publishing. `judged` says the change is one
    // a plan is judged against, which is what bumps validationGeneration.
    void markChanged(bool judged);
    void publishSnapshot();
    DeviceSnapshot readSnapshot() const;
    bool jobInFlight() const { return m_spooler && m_spooler->hasActiveJob(); }

    const IControllerBackend* m_backend = nullptr;
    MachineProfile m_profile;
    // The epoch open()/close() were last given. Stamped on everything this
    // object publishes; never invented here, so the facade stays the one
    // authority on which session is current.
    quint64 m_epoch = 0;
    std::unique_ptr<IDeviceSession> m_session;
    std::unique_ptr<Spooler> m_spooler;

    DeviceSnapshot m_published;
    quint64 m_validationGeneration = 0;
    // One posted publish per event-loop pass, however many session events
    // asked for it: a `$$` dump is ~140 settings lines in a burst, and the
    // facade only ever needs the state they add up to.
    bool m_publishPending = false;
};

} // namespace machine

// Queued cross-thread delivery needs the signal's payload registered
// (mirrors MachineStatus in IDeviceSession.hpp).
Q_DECLARE_METATYPE(machine::DeviceSnapshot)
