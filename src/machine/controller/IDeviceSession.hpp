#pragma once

#include "CompiledJob.hpp"
#include "DeviceConsoleLog.hpp"
#include "geometry/PointUm.hpp"
#include "machine/profile/ControllerSettingsSnapshot.hpp"
#include "machine/safety/CommandGuard.hpp"

#include <QByteArrayView>
#include <QHash>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <array>
#include <memory>
#include <optional>
#include <ostream>

// EXECUTION AND FLOW CONTROL for one connected machine (CAM-ARCHITECTURE.md
// §C.8). This is where MeerK40t's GrblController + GRBLDriver land
// TOGETHER (§C.8) -- the character-counting window and the modal dirty
// flags are two halves of one flow-control problem, so GrblSession (phase
// 1's only implementor) does not split them.
enum class ConnectionState { Disconnected, Connecting, Connected, Validating, Ready };

// Needed for BOOST_TEST's failure-message formatting (mirrors PointUm.hpp).
inline std::ostream& operator<<(std::ostream& os, ConnectionState state)
{
    switch (state) {
        case ConnectionState::Disconnected: return os << "Disconnected";
        case ConnectionState::Connecting: return os << "Connecting";
        case ConnectionState::Connected: return os << "Connected";
        case ConnectionState::Validating: return os << "Validating";
        case ConnectionState::Ready: return os << "Ready";
    }
    return os << "ConnectionState(?)";
}

// Major/minor split mirrors MeerK40t's status() contract verbatim (§B.11):
// major is coarse enough to be identical across every controller family;
// minor is the per-firmware refinement (GRBL's "Hold:0"/"Door:1"/"Alarm:1")
// carried as free text rather than a second enum, because enumerating
// every firmware's minor states ahead of time is exactly the kind of
// knowledge §H says this analysis does not have.
struct MachineStatus {
    enum class Major { Idle, Hold, Busy, Alarm, Disconnected };
    Major major = Major::Disconnected;
    QString minor;
    // Commanded laser power, when the report carries it (GRBL's FS field).
    // Nothing else distinguishes a cut from a rapid at the same position.
    std::optional<double> laserPower;
};

// THE ONE PLACE THE HOMING STATE WORD IS NAMED. Major collapses it into
// Busy (that enum is coarse by design, §B.11), so the only evidence that a
// controller is homing rather than cutting is the free-text minor -- "Home"
// on GRBL/grblHAL. Two things need it and must not disagree: a position
// report taken mid-cycle is meaningless (the cycle re-zeroes the machine
// frame as it searches) and a cycle seen running is one whose end means the
// machine is homed.
inline bool isHomingStatus(const MachineStatus& status)
{
    return status.minor.startsWith(QStringLiteral("Home"), Qt::CaseInsensitive);
}

struct FirmwareInfo {
    QString name;
    QString version;
    // $I's response, when the controller supports it (feat-discovery-machine.md
    // §4) -- "[VER:...]" and "[OPT:...]" verbatim, for the wizard's
    // expandable technical-details area. Empty when $I was not sent, was
    // not answered, or the controller returned "error:" for it; none of
    // those cases block identification, since name/version already come
    // from the startup banner.
    QString buildInfo;
    QString options;
    bool validated = false;
};

enum class JobOutcome { Completed, Aborted, Faulted };

struct MachineError {
    QString message;
    bool isAlarm = false;
    // The condition ended the job (or had to), as opposed to merely being
    // worth showing: a GRBL ALARM, an `error:` that purged a job line, a
    // transport that dropped mid-stream. MachineController takes the
    // lifecycle to Faulted on these, so a run that failed can never
    // present itself as Validated or Completed.
    bool fatal = false;
};

class IDeviceSession : public QObject {
    Q_OBJECT

public:
    explicit IDeviceSession(QObject* parent = nullptr) : QObject(parent) {}
    ~IDeviceSession() override = default;

    virtual ControllerCapabilities capabilities() const = 0;
    virtual void connectDevice() = 0;
    virtual void disconnectDevice() = 0;
    virtual ConnectionState connectionState() const = 0;
    // Negotiated capabilities + firmware facts; empty/unvalidated until
    // the handshake completes (§B.12).
    virtual FirmwareInfo firmware() const = 0;

    // Settings actually read off the connected controller this session
    // (feat-discovery-machine.md §3/§5) -- lets MachineController/the
    // wizard read $30 etc. generically, without downcasting to GrblSession.
    // Default empty (every field Unknown) for a family that has not read
    // anything yet or never will.
    virtual ControllerSettingsSnapshot controllerSettings() const { return {}; }
    // Raw numeric controller settings keyed by setting code (GRBL's `$n=v`,
    // including motion parameters like $11/$12/$110/$111/$120/$121 that
    // ControllerSettingsSnapshot does not track individually). Used to
    // provision offline Preview simulations faithfully for the selected
    // machine; empty for families without numeric setting tables.
    virtual QHash<int, double> rawControllerSettings() const { return {}; }
    // Raw original text of every `$n=v` setting reply (including non-numeric
    // text settings such as WiFi SSID/password where `rawControllerSettings()`
    // has no numeric entry).
    virtual QHash<int, QString> rawControllerSettingTexts() const { return {}; }

    virtual bool submit(std::shared_ptr<CompiledJob> job) = 0;
    virtual void pause() = 0;
    virtual void resume() = 0;
    virtual void stop() = 0; // semantics vary by controller -- §C.9
    // Absolute outline in the application's WORK frame. The family session
    // maps it to native controller coordinates before sending motion.
    // `returnTo`, when set, is an additional work-space point to return the
    // head to after closing the loop (used in Current Position mode so framing
    // does not leave the head parked at the top-left corner and shift the job).
    // `feedMmPerMin` is the speed to trace the outline at -- the Machine
    // panel's Jog speed, same field moveTo() reads -- so framing travels at
    // the speed the operator set rather than the controller's own rapid;
    // nullopt (no caller currently passes it) falls back to that rapid.
    virtual void frame(const std::array<geometry::PointUm, 4>& outline,
                       std::optional<geometry::PointUm> returnTo = std::nullopt,
                       std::optional<double> feedMmPerMin = std::nullopt) = 0;
    // Delta in the application's WORK frame (X right, Y down). A family
    // session maps it through the selected profile before emitting native
    // controller axes, just as frame() maps its work-space outline. dz is
    // the CONTROLLER's own Z: no MachineView field describes a third axis,
    // so there is nothing to map it through. feedMmPerMin is the speed the
    // operator asked for; nullopt leaves the choice to the family, which is
    // the only one that knows what its jog defaults to.
    virtual void jog(units::Micron dx, units::Micron dy, units::Micron dz,
                     std::optional<double> feedMmPerMin) = 0;
    virtual void home() = 0;
    // Rapids, beam off, to a point in the application's WORK frame -- the
    // manual "go to origin" verb, where which point is the origin is the
    // application's decision (MachineController's user origin, or the
    // machine's own corner), never the session's. The session only maps the
    // point through the selected profile, exactly as frame() does.
    //
    // There is deliberately no "set origin" verb here any more: it used to
    // write the controller's persistent G54 offset (G10 L20), which turned a
    // job-placement preference into a change to the machine's own
    // configuration and shifted every absolute job and the canvas marker
    // with it. The user origin is kept by the application, as is standard in
    // popular laser software for GCode devices (feat-audid-origin.md §3).
    //
    // `feedMmPerMin` is the speed to travel at; nullopt asks for the
    // machine's own rapid, which is what "go to the origin" and a saved
    // position have always been. A caller that HAS a speed the operator
    // chose passes it (the canvas's Go To Position tool sends the Machine
    // panel's Jog speed, as is common in industry-standard software), and a family that can only
    // rapid is free to ignore it.
    //
    // false when the move did not go out: no transport, a handshake not
    // finished, a job holding the channel, or the safety interlock refusing
    // it. A caller that DRAWS the destination (the Go To Position tool marks
    // the spot the head was sent to) has to know the difference -- the guard
    // judges the device frame, work offset included, so a target the
    // application thought was on the bed can still be refused here.
    virtual bool moveTo(geometry::PointUm workUm,
                        std::optional<double> feedMmPerMin = std::nullopt)
    {
        (void)workUm;
        (void)feedMmPerMin;
        return false;
    }
    // Fires the beam in place, at a fraction of full power, for a bounded
    // time -- the focus/alignment check every laser UI has. Bounded rather
    // than a latch on purpose: a beam that stays on because a message was
    // lost is a fire, not a bug. false when the family cannot do it, or
    // cannot know what the requested power MEANS on this controller.
    virtual bool testFire(double powerPercent, int durationMs)
    {
        (void)powerPercent;
        (void)durationMs;
        return false;
    }
    virtual bool sendConsoleCommand(const QString& command)
    {
        (void)command;
        return false;
    }

    // The offset between the coordinate frame this session's compiled jobs
    // COMMAND and the controller's own machine coordinates (GRBL's WCO,
    // MPos - WPos). The whole origin chain -- the canvas marker, MachineView,
    // the emitted G-code -- assumes that frame has its zero at the profile's
    // origin corner, and this is the only evidence the app ever gets about
    // whether it really does; JobValidator checks what can be checked with
    // it. nullopt means "this family has no such notion, or none observed
    // yet", which is deliberately NOT the same as zero: zero is a claim.
    virtual std::optional<geometry::PointUm> workCoordinateOffset() const { return std::nullopt; }

    // Releases a controller-side latch that refuses motion until cleared
    // (GRBL's `$X` after an ALARM). Default no-op for a family with no such
    // latch. Needed because JobValidator blocks submission while the
    // machine is alarmed: without a way back, a non-homing machine that
    // tripped a soft limit would be stuck refusing every job.
    virtual void clearAlarm() {}

    // THE INTERLOCK's knobs (docs/SAFETY-LAYER.md §5): what the family's
    // CommandGuard enforces, warns about or lets through. Default no-op
    // for a family that has no guard yet; GrblSession forwards it to its
    // CommandGuard. Per session rather than per profile on purpose: it is
    // an operator's choice about THIS machine right now (commissioning it
    // under WarnOnly, say), never something a job or a profile carries.
    virtual void setSafetyPolicy(const machine::safety::SafetyPolicy& policy) { (void)policy; }
    virtual machine::safety::SafetyPolicy safetyPolicy() const { return {}; }

    // WHERE THE PROTOCOL TRAFFIC GOES TO BE LOOKED AT (DeviceConsoleLog).
    // Set by whoever owns the session -- MachineController, so the log
    // outlives any one connection -- and left null by the tests that do not
    // care. A session reports through reportProtocolLine(), never by
    // calling a view: see DeviceConsoleLog's header for what a view on this
    // lane cost a live raster.
    void setConsoleLog(DeviceConsoleLog* log) { m_consoleLog = log; }
    DeviceConsoleLog* consoleLog() const { return m_consoleLog; }

signals:
    // The ONLY reliable way for an observer to learn the connection came
    // up. Reading connectionState() from inside a statusChanged() slot
    // does not work and never did: a session is validated BY a status
    // report, so the first one is emitted while the handshake is still
    // mid-transition, and after validation a controller sends status
    // reports only while something keeps asking.
    void connectionStateChanged(ConnectionState state);
    void statusChanged(MachineStatus status);
    // Position in the application's WORK frame, after the family session has
    // resolved firmware offsets and inverted its profile transform.
    void positionChanged(geometry::PointUm workPosition);
    // The Z the controller reports, when its reports carry one. Separate
    // from positionChanged() because PointUm is the CAM plane's point and
    // stays two-dimensional: this is a readout for the operator, never
    // toolpath geometry. Not emitted at all by a board that reports two axes.
    void zPositionChanged(units::Micron deviceZ);
    void progressChanged(int done, int total); // total may be -1 (unknown), §C.6
    void jobFinished(JobOutcome outcome);
    // THE SESSION PUT THE MACHINE ON HOLD BY ITSELF, for the reason given --
    // not the operator's Pause, which the caller already knows about. Today
    // there is exactly one such reason, and it is a safety condition: the
    // controller's planner ran dry while the job still had lines to send, so
    // the head was about to sit still with the beam commanded on
    // (GrblSession::noteStarvation()). The job is HELD, not ended: resuming
    // or stopping is the operator's call, and both verbs still work.
    void jobHeld(QString reason);
    // What this session knows about the controller's own settings changed --
    // a `$n=v` arrived, from the connect-time dump or from a write the
    // operator made. Anything that JUDGES a job against those numbers
    // (JobValidator, through MachineController) has to hear about it; the
    // alternative is re-reading them on a clock, which is what made the
    // work-offset check a race before it was reported this way.
    void controllerSettingsChanged();
    // The post-connect read of what the device IS ($I/$$ on GRBL) has
    // settled. connectionState() == Ready only says it answered a poll.
    void infoReadFinished();
    void deviceError(MachineError error);
    // The controller was soft-reset (`0x18`) or rebooted mid-session while the
    // transport stayed open. Position and homing are no longer trustworthy and
    // any captured user origin becomes stale until re-homed or recaptured.
    void controllerReset();
    // A HOMING CYCLE FINISHED, SUCCESSFULLY -- the machine's reference
    // position is re-established and whatever was measured in that frame
    // (a user origin) is trustworthy again.
    //
    // Reported by the family rather than inferred from the status word by
    // the caller, because the status word only shows homing WHILE it runs:
    // a cycle that starts and finishes between two polls is invisible there,
    // and "homed" would stay false on a machine that just homed. A family
    // that knows its homing verb was acknowledged does not have to guess.
    // Not emitted for a cycle that failed -- an alarm leaves the position
    // unknown, which is the opposite of this.
    void homingFinished();
    // ONE LINE OF PROTOCOL TRAFFIC, synchronously, on the sending thread --
    // for code that has to ACT on each line (MachineEditScreen resolving
    // the `ok` that closes a $-write it is waiting on). It is emitted from
    // inside grbl's flow control: during a raster this fires hundreds of
    // times a second, and the next G-code line does not leave the port
    // until every slot has returned.
    //
    // SO: NOTHING THAT RENDERS MAY CONNECT TO THIS. A view reads
    // DeviceConsoleLog instead, on its own clock, and is allowed to miss
    // lines. The console used to be here, and a QTextDocument relaid out
    // per line took a live raster from ~100 lines/s to 2.5 -- the
    // controller's planner ran dry and the head dwelt with the beam on.
    //
    // "The sending thread" is now the DEVICE thread (machine::DeviceLink),
    // so a slot on this one no longer brakes the UI -- it brakes the
    // MACHINE, which is worse. The rule above is unchanged and the reason
    // for it is stronger. DeviceLink mirrors this lane to the UI only while
    // no job is streaming, which is the only time anything can act on it
    // anyway (a session refuses manual commands mid-job): a queued event
    // per line for a raster would just move the unbounded queue the console
    // used to be into Qt's event loop.
    void protocolLine(DeviceConsoleMessageKind kind, QString text);
    // The safety layer refused (Block) or let through with reservations
    // (Warn) a command this session was about to send -- the only way the
    // operator learns WHY a jog did nothing or a job stopped on line N.
    // Emitted synchronously, before the verb that triggered it returns --
    // which, across the device-thread boundary, means the UI sees it one
    // event-loop pass AFTER the verb's own return value. A caller that draws
    // the consequence of a verb (the Go To Position marker) therefore has to
    // undo it on a refusal rather than skip it on a `false`.
    void safetyEvent(machine::safety::SafetyEvent event);

protected:
    // The one place a session reports a line: into the bounded log for
    // whoever wants to look at it, and out on the protocol lane for
    // whoever has to act on it. Both or neither -- a line that reached one
    // and not the other is how the console and the $-write handshake would
    // start disagreeing about what the machine said.
    void reportProtocolLine(DeviceConsoleMessageKind kind, const QString& text)
    {
        if (m_consoleLog) m_consoleLog->push(kind, text);
        emit protocolLine(kind, text);
    }

    // THE SAME REPORT, WITHOUT THE UTF-16 -- for the lines a streaming job
    // produces, which is all of them. A raster retires a sent line and an
    // `ok` per pixel, and reportProtocolLine() above turns each into a
    // QString: an allocation plus a transcode, on the device thread, inside
    // grbl's flow control, for a signal that nothing is listening to
    // (DeviceLink gates protocolLine while a job streams, because the one
    // consumer -- MachineEditScreen's $-write handshake -- can only act
    // when no job is running). So the bytes go straight into the log and
    // the lane is raised only when someone could act on it.
    //
    // `emitSignal` is the caller's STATEMENT about that, not a hint:
    // reportProtocolLine()'s "both or neither" contract still holds for
    // every line a handshake could be waiting on, and a family that passes
    // false for one of those has broken it.
    void reportProtocolBytes(DeviceConsoleMessageKind kind, QByteArrayView bytes, bool emitSignal)
    {
        if (m_consoleLog) m_consoleLog->push(kind, bytes);
        if (emitSignal) emit protocolLine(kind, QString::fromUtf8(bytes));
    }

private:
    DeviceConsoleLog* m_consoleLog = nullptr;
};

// Queued cross-thread signal delivery (§C.9) needs these registered with
// QMetaType; geometry::PointUm registers itself in PointUm.hpp.
Q_DECLARE_METATYPE(MachineStatus)
Q_DECLARE_METATYPE(JobOutcome)
Q_DECLARE_METATYPE(MachineError)
