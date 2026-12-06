#pragma once

#include "CommandIntent.hpp"
#include "ICommandInterpreter.hpp"
#include "SafetyEnvelope.hpp"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

// THE INTERLOCK BETWEEN THE APPLICATION AND THE MACHINE (docs/SAFETY-LAYER.md).
//
// Every command a device session is about to put on the wire -- a job
// line, a jog, a framing rapid, a test-fire pulse, a line typed into the
// console -- is interpreted (ICommandInterpreter), judged against the
// machine's envelope (SafetyEnvelope) and the state the guard tracks, and
// either let through or refused with a reason. JobValidator judges a
// TOOLPATH before it is compiled; this judges the BYTES after, and it is
// the only check that sees manual commands at all. The two are deliberately
// written against the same numbers (makeSafetyEnvelope) so a job that
// validated clean is not stopped mid-run by a disagreement.
//
// Independent of any controller family by construction: nothing here
// reads a G-code. The GRBL interpreter lives next to GrblSession; a Ruida
// one would live next to its own session and this class would not change.
//
// Works identically for the Hazor Virtual Machine: it sits inside the
// session, above the transport, and the virtual machine is the same
// session over a different transport -- so an operator can watch the
// interlock refuse a jog past the bed on the simulator before trusting it
// with hardware.
namespace machine::safety {

enum class RuleId {
    Malformed,          // the line cannot be parsed, or is too long for the controller
    OutOfBounds,        // X/Y target or arc extent outside the bed / travel
    ZOutOfBounds,       // Z target outside the configured Z range
    PositionUnknown,    // a relative move or an arc from a position nobody has reported
    FeedExceedsLimit,   // a feed rate above the machine's maximum
    PowerExceedsLimit,  // a power level above the controller's scale
    BeamWithoutMotion,  // the beam switched on with the head still and no bounded pulse
    BeamDwellTooLong,   // a dwell with the beam on, longer than the policy allows
    RapidWithBeamArmed, // a rapid or jog while the beam is on and the controller would not blank it
    MotionWhileAlarmed, // motion into a controller latched in alarm
    UnverifiableMotion, // the destination is not on the wire (a stored position, an unknown offset)
    WorkFrameChange,    // the zero every later coordinate is measured from just moved
    ConfigurationWrite, // the controller's own settings changed
    UnitsChange,        // inches in effect
    InverseTimeFeed,    // the feed word is not a speed any more
    Unrecognized,       // the interpreter has no meaning for a word or a command
};

// Stable, machine-readable names ("out-of-bounds") for logs and tests.
QString ruleName(RuleId rule);

enum class Decision { Allow, Warn, Block };

struct Finding {
    RuleId rule = RuleId::Malformed;
    Decision decision = Decision::Block;
    QString message;
};

struct Verdict {
    Decision decision = Decision::Allow;
    std::vector<Finding> findings;

    bool blocked() const { return decision == Decision::Block; }
    bool hasRule(RuleId rule) const;
    // Every finding's message, joined -- what the operator reads.
    QString summary() const;
};

// Who asked for the command. A job line that is refused ends the job; a
// manual one is simply not sent.
enum class CommandOrigin { Job, Manual, Console };

// One decision worth remembering: every Warn and Block, with the command
// it was about. The guard keeps a bounded trail of these and hands each
// one to its sink as it happens; the session turns that into a signal.
struct SafetyEvent {
    quint64 sequence = 0;
    CommandOrigin origin = CommandOrigin::Manual;
    QString command;
    Verdict verdict;
};

class CommandGuard {
public:
    explicit CommandGuard(std::unique_ptr<ICommandInterpreter> interpreter);
    ~CommandGuard();

    CommandGuard(const CommandGuard&) = delete;
    CommandGuard& operator=(const CommandGuard&) = delete;

    void setEnvelope(SafetyEnvelope envelope);
    const SafetyEnvelope& envelope() const { return m_envelope; }
    void setPolicy(SafetyPolicy policy);
    const SafetyPolicy& policy() const { return m_policy; }
    void setEventSink(std::function<void(const SafetyEvent&)> sink);

    // ── Judging ─────────────────────────────────────────────────────
    // One command, without its line terminator. Allow and Warn commit the
    // command's consequences (modal state, tracked position, beam); Block
    // leaves everything exactly as it was, because the line is not sent.
    Verdict evaluate(const QByteArray& line, CommandOrigin origin);
    // Several commands that only make sense together: a framing loop, a
    // "beam off, then rapid", a test pulse and its "off". Either every line
    // passes and all are committed, or none is -- a half-sent framing loop
    // that stopped at the corner off the bed would still have walked the
    // head to the three before it.
    Verdict evaluateBatch(const std::vector<QByteArray>& lines, CommandOrigin origin);
    // The out-of-band channel is never refused -- hold, resume and reset
    // ARE the safety mechanisms -- but a reset still changes what the
    // guard knows.
    void noteRealtime(const QByteArray& bytes);

    // ── Facts reported by the controller ─────────────────────────────
    // A position report, in the commanded frame. `atRest` means the
    // controller is idle with nothing outstanding -- only then is the report
    // a statement about where the head IS rather than where it was a
    // window of commands ago. See the .cpp for how a report and the
    // commanded position are reconciled.
    void notePosition(double x, double y, std::optional<double> z, bool atRest);
    void noteWorkOffset(std::optional<double> x, std::optional<double> y, std::optional<double> z);
    // The controller's own account of its output level, at rest.
    void noteBeamLevel(double level);
    void noteAlarm(bool alarmed);
    // The connection is gone or the controller restarted: nothing tracked
    // can be trusted any more.
    void noteReset();

    // ── Introspection ───────────────────────────────────────────────
    const TrackedPosition& commandedPosition() const { return m_state.commanded; }
    const TrackedPosition& reportedPosition() const { return m_state.reported; }
    const BeamState& beam() const { return m_state.beam; }
    bool alarmed() const { return m_state.alarmed; }
    const std::deque<SafetyEvent>& recentEvents() const { return m_events; }
    // WHAT THE LAST COMMAND HANDED TO evaluate() WAS UNDERSTOOD TO MEAN.
    // Read by a session that has to know something about the line it is
    // about to send beyond "may it go out" -- GrblSession asks whether the
    // line is one the controller will deliberately WAIT on (a dwell, a
    // spindle change: grbl synchronises those, draining its planner before
    // it answers), because an empty planner with such a line outstanding is
    // the machine obeying, not the machine starving. Interpreting it a
    // second time in the session would be a second G-code parser; this is
    // the one that already ran.
    //
    // Only the LAST one, and only meaningful immediately after the call:
    // evaluateBatch() leaves its final line's.
    const CommandIntent& lastIntent() const { return m_lastIntent; }
    quint64 blockedCount() const { return m_blocked; }
    quint64 warnedCount() const { return m_warned; }

    // How many consecutive at-rest reports may disagree with the commanded
    // position before the guard concludes the command it is waiting on
    // never ran (rejected by the controller, cancelled) and adopts the
    // report. Public so a test can count to it.
    static constexpr int kDivergentReportsToResync = 3;

private:
    struct State {
        TrackedPosition commanded; // dead-reckoned from every command let through
        TrackedPosition reported;  // the controller's last report
        int divergentReports = 0;
        BeamState beam;
        bool alarmed = false;
    };

    Verdict judge(const CommandIntent& intent, const State& state) const;
    void apply(const CommandIntent& intent, State& state) const;
    void record(CommandOrigin origin, const QString& command, const Verdict& verdict);

    std::unique_ptr<ICommandInterpreter> m_interpreter;
    // See lastIntent(). Held rather than returned alongside the Verdict
    // because almost no caller wants it, and Verdict is what the audit trail
    // and the tests are written against.
    CommandIntent m_lastIntent;
    SafetyEnvelope m_envelope;
    SafetyPolicy m_policy;
    State m_state;
    std::function<void(const SafetyEvent&)> m_sink;
    std::deque<SafetyEvent> m_events;
    quint64 m_sequence = 0;
    quint64 m_blocked = 0;
    quint64 m_warned = 0;
};

} // namespace machine::safety

// Queued cross-thread signal delivery needs this registered with QMetaType
// (mirrors MachineStatus in IDeviceSession.hpp).
Q_DECLARE_METATYPE(machine::safety::SafetyEvent)
