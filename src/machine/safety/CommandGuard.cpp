#include "CommandGuard.hpp"

#include <QStringList>
#include <algorithm>
#include <cmath>

namespace machine::safety {

namespace {

// How many decisions the trail remembers. Enough for a future panel to
// show "what did the interlock refuse this session"; bounded so a raster
// under WarnOnly cannot grow it without limit.
constexpr std::size_t kMaxEvents = 200;

// How far a status report may sit from the commanded position and still
// count as "the same place". The commanded figure has four decimals and
// the report three, and the head itself lands on a step (80 steps/mm on
// the virtual machine is 0.0125 mm), so this has to be wider than the
// bounds tolerance -- which exists for a different reason (see
// SafetyPolicy::positionToleranceMm).
constexpr double kReportAgreementMm = 0.05;

Decision stronger(Decision a, Decision b)
{
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

QString fmt(double value)
{
    return QString::number(value, 'f', 3);
}

} // namespace

QString ruleName(RuleId rule)
{
    switch (rule) {
        case RuleId::Malformed: return QStringLiteral("malformed");
        case RuleId::OutOfBounds: return QStringLiteral("out-of-bounds");
        case RuleId::ZOutOfBounds: return QStringLiteral("z-out-of-bounds");
        case RuleId::PositionUnknown: return QStringLiteral("position-unknown");
        case RuleId::FeedExceedsLimit: return QStringLiteral("feed-exceeds-limit");
        case RuleId::PowerExceedsLimit: return QStringLiteral("power-exceeds-limit");
        case RuleId::BeamWithoutMotion: return QStringLiteral("beam-without-motion");
        case RuleId::BeamDwellTooLong: return QStringLiteral("beam-dwell-too-long");
        case RuleId::RapidWithBeamArmed: return QStringLiteral("rapid-with-beam-armed");
        case RuleId::MotionWhileAlarmed: return QStringLiteral("motion-while-alarmed");
        case RuleId::UnverifiableMotion: return QStringLiteral("unverifiable-motion");
        case RuleId::WorkFrameChange: return QStringLiteral("work-frame-change");
        case RuleId::ConfigurationWrite: return QStringLiteral("configuration-write");
        case RuleId::UnitsChange: return QStringLiteral("units-change");
        case RuleId::InverseTimeFeed: return QStringLiteral("inverse-time-feed");
        case RuleId::Unrecognized: return QStringLiteral("unrecognized");
    }
    return QStringLiteral("rule(?)");
}

bool Verdict::hasRule(RuleId rule) const
{
    return std::any_of(findings.begin(), findings.end(),
                       [rule](const Finding& f) { return f.rule == rule; });
}

QString Verdict::summary() const
{
    QStringList parts;
    for (const Finding& finding : findings) parts << finding.message;
    return parts.join(QStringLiteral("; "));
}

CommandGuard::CommandGuard(std::unique_ptr<ICommandInterpreter> interpreter)
    : m_interpreter(std::move(interpreter))
{
}

CommandGuard::~CommandGuard() = default;

void CommandGuard::setEnvelope(SafetyEnvelope envelope)
{
    m_envelope = std::move(envelope);
}

void CommandGuard::setPolicy(SafetyPolicy policy)
{
    m_policy = std::move(policy);
}

void CommandGuard::setEventSink(std::function<void(const SafetyEvent&)> sink)
{
    m_sink = std::move(sink);
}

// ── Judging ─────────────────────────────────────────────────────────

Verdict CommandGuard::judge(const CommandIntent& intent, const State& state) const
{
    Verdict verdict;
    if (m_policy.mode == SafetyPolicy::Mode::Off) return verdict;

    const auto add = [&](RuleId rule, Decision decision, QString message) {
        verdict.findings.push_back({rule, decision, std::move(message)});
        verdict.decision = stronger(verdict.decision, decision);
    };
    // Under WarnOnly a would-be refusal is reported and the line still
    // goes out: that mode exists for commissioning, when the operator is
    // watching and the profile is what is being tested.
    const auto block = [&](RuleId rule, QString message) {
        add(rule, m_policy.mode == SafetyPolicy::Mode::Enforce ? Decision::Block : Decision::Warn,
            std::move(message));
    };
    const auto warn = [&](RuleId rule, QString message) { add(rule, Decision::Warn, std::move(message)); };

    const double tolerance = m_policy.positionToleranceMm;
    const auto checkAxis = [&](std::optional<double> value, const std::optional<AxisRange>& range,
                               const QString& axis, RuleId rule) {
        if (!value || !range) return;
        if (*value < range->min - tolerance || *value > range->max + tolerance) {
            block(rule, QStringLiteral("%1 %2 mm is outside the machine's %3 to %4 mm")
                .arg(axis, fmt(*value), fmt(range->min), fmt(range->max)));
        }
    };

    if (!intent.unrecognizedWords.isEmpty()) {
        const QString message = QStringLiteral("not understood by the safety layer: %1")
            .arg(intent.unrecognizedWords);
        if (m_policy.allowUnrecognized) warn(RuleId::Unrecognized, message);
        else block(RuleId::Unrecognized, message);
    }

    // A feed word sets the rate every later move runs at, so it is checked
    // wherever it appears, with or without motion on the same line.
    if (intent.feedUnverifiable) {
        warn(RuleId::InverseTimeFeed, QStringLiteral(
            "the feed rate is in inverse-time mode and cannot be checked against the machine's maximum"));
    } else if (intent.feedMmPerMin && m_envelope.maxFeedMmPerMin
               && *intent.feedMmPerMin > *m_envelope.maxFeedMmPerMin + 1e-6) {
        block(RuleId::FeedExceedsLimit, QStringLiteral(
            "feed rate %1 mm/min exceeds the machine's maximum of %2 mm/min")
            .arg(fmt(*intent.feedMmPerMin), fmt(*m_envelope.maxFeedMmPerMin)));
    }

    // Above the controller's scale it clamps silently -- which means the
    // application's idea of a percentage and the machine's have already
    // parted company, and the beam runs at full power.
    if (intent.beamChanged && intent.beamAfter && m_envelope.maxPower
        && intent.beamAfter->level > *m_envelope.maxPower + 1e-6) {
        block(RuleId::PowerExceedsLimit, QStringLiteral(
            "power level %1 is above the controller's maximum of %2 -- the controller would clamp it "
            "and fire at full power")
            .arg(fmt(intent.beamAfter->level), fmt(*m_envelope.maxPower)));
    }

    // The beam on with the head still is a hole, or a fire. The one
    // sanctioned way to fire in place is a pulse the CONTROLLER times (a
    // dwell on the same command, bounded by the policy): the beam goes out
    // even if this application dies mid-pulse. Anything else that arms the
    // beam without moving is refused, whatever else the command does.
    if (intent.beamAfter && intent.beamAfter->armed()) {
        if (intent.kind == CommandIntent::Kind::Dwell) {
            if (intent.dwellMs && *intent.dwellMs > static_cast<double>(m_policy.maxBeamDwellMs)) {
                block(RuleId::BeamDwellTooLong, QStringLiteral(
                    "a %1 ms dwell with the beam on at %2 is longer than the %3 ms a stationary beam "
                    "may be held for")
                    .arg(fmt(*intent.dwellMs), fmt(intent.beamAfter->level))
                    .arg(m_policy.maxBeamDwellMs));
            }
        } else if (intent.kind != CommandIntent::Kind::Motion && intent.beamChanged) {
            if (m_policy.allowBeamWithoutMotion) {
                warn(RuleId::BeamWithoutMotion, QStringLiteral(
                    "the beam is on at %1 with the head still").arg(fmt(intent.beamAfter->level)));
            } else {
                block(RuleId::BeamWithoutMotion, QStringLiteral(
                    "this would switch the beam on at %1 and leave it on with the head still -- use "
                    "Test Fire for a bounded pulse, or send the power together with a move")
                    .arg(fmt(intent.beamAfter->level)));
            }
        }
    }

    if (intent.changesUnits) {
        warn(RuleId::UnitsChange, QStringLiteral(
            "length words are read as inches from here on -- every coordinate is 25.4x what it says"));
    }

    switch (intent.kind) {
        case CommandIntent::Kind::Malformed:
            block(RuleId::Malformed, intent.error.isEmpty()
                ? QStringLiteral("the command could not be parsed") : intent.error);
            break;

        case CommandIntent::Kind::Unrecognized:
            if (intent.unrecognizedWords.isEmpty()) {
                const QString message = QStringLiteral("not understood by the safety layer");
                if (m_policy.allowUnrecognized) warn(RuleId::Unrecognized, message);
                else block(RuleId::Unrecognized, message);
            }
            break;

        case CommandIntent::Kind::Motion: {
            const MotionIntent& motion = *intent.motion;
            if (state.alarmed) {
                block(RuleId::MotionWhileAlarmed, QStringLiteral(
                    "the controller is in an alarm state -- Unlock or Home it before moving"));
            }
            if (motion.continuesToStoredPosition) {
                const QString message = QStringLiteral(
                    "the move ends at a position stored in the controller, which nothing on the wire "
                    "says and nothing here can check against the bed");
                if (m_policy.allowUnverifiableMotion) warn(RuleId::UnverifiableMotion, message);
                else block(RuleId::UnverifiableMotion, message);
            }
            if (motion.targetUnresolved) {
                block(RuleId::PositionUnknown, motion.relative
                    ? QStringLiteral("a relative move cannot be checked until the controller has reported "
                                     "where the head is -- wait for a status report")
                    : QStringLiteral("the move's destination depends on a controller offset that has not "
                                     "been reported yet"));
            } else {
                checkAxis(motion.target.x, m_envelope.x, QStringLiteral("X"), RuleId::OutOfBounds);
                checkAxis(motion.target.y, m_envelope.y, QStringLiteral("Y"), RuleId::OutOfBounds);
                checkAxis(motion.target.z, m_envelope.z, QStringLiteral("Z"), RuleId::ZOutOfBounds);
                if (motion.extent) {
                    // An arc sweeps through its extent, not just its endpoints.
                    checkAxis(motion.extent->minX, m_envelope.x, QStringLiteral("the arc's X"), RuleId::OutOfBounds);
                    checkAxis(motion.extent->maxX, m_envelope.x, QStringLiteral("the arc's X"), RuleId::OutOfBounds);
                    checkAxis(motion.extent->minY, m_envelope.y, QStringLiteral("the arc's Y"), RuleId::OutOfBounds);
                    checkAxis(motion.extent->maxY, m_envelope.y, QStringLiteral("the arc's Y"), RuleId::OutOfBounds);
                }
                // The controller's last report disagrees with the position the
                // commands add up to (a jog it refused, one it has not started
                // yet). A relative move is judged from BOTH until they agree
                // again: a stale report can only add a check, never remove one.
                if (motion.relative && state.divergentReports > 0
                    && state.reported.x && state.reported.y && state.commanded.x && state.commanded.y) {
                    const double dx = *state.reported.x - *state.commanded.x;
                    const double dy = *state.reported.y - *state.commanded.y;
                    if (motion.target.x)
                        checkAxis(*motion.target.x + dx, m_envelope.x,
                                  QStringLiteral("X (from the reported position)"), RuleId::OutOfBounds);
                    if (motion.target.y)
                        checkAxis(*motion.target.y + dy, m_envelope.y,
                                  QStringLiteral("Y (from the reported position)"), RuleId::OutOfBounds);
                }
            }
            // A rapid or a jog is a move the beam has no business being on
            // for. A controller in laser mode blanks the beam for them by
            // itself; one that is not -- or has not said -- does not, and
            // traces the move into the material.
            const bool rapid = motion.kind == MotionIntent::Kind::Rapid
                || motion.kind == MotionIntent::Kind::Jog;
            if (rapid && intent.beamAfter && intent.beamAfter->armed()
                && !m_envelope.laserModeEnabled.value_or(false)) {
                block(RuleId::RapidWithBeamArmed, QStringLiteral(
                    "a %1 with the beam on at %2: the controller's laser mode is %3, so it would not "
                    "switch the beam off for the move -- send a beam-off first")
                    .arg(motion.kind == MotionIntent::Kind::Jog ? QStringLiteral("jog") : QStringLiteral("rapid"),
                         fmt(intent.beamAfter->level),
                         m_envelope.laserModeEnabled ? QStringLiteral("disabled") : QStringLiteral("not confirmed on")));
            }
            break;
        }


        case CommandIntent::Kind::ConfigurationWrite: {
            const QString message = QStringLiteral("changes the controller's own configuration");
            if (m_policy.allowConfigurationWrites) warn(RuleId::ConfigurationWrite, message);
            else block(RuleId::ConfigurationWrite, message);
            break;
        }

        case CommandIntent::Kind::WorkFrameChange:
            warn(RuleId::WorkFrameChange, QStringLiteral(
                "moves the controller's work zero -- jobs, the canvas origin marker and this guard all "
                "assume it sits at the machine's origin corner"));
            break;

        case CommandIntent::Kind::Empty:
        case CommandIntent::Kind::BeamControl:
        case CommandIntent::Kind::Dwell:
        case CommandIntent::Kind::Home:
        case CommandIntent::Kind::ClearAlarm:
        case CommandIntent::Kind::Query:
        case CommandIntent::Kind::ModalOnly:
        case CommandIntent::Kind::ProgramControl:
        case CommandIntent::Kind::Realtime:
            break;
    }

    return verdict;
}

// The consequences of a command that WENT OUT. Called for Allow and Warn
// only; a blocked command changes nothing, because the machine never saw
// it.
void CommandGuard::apply(const CommandIntent& intent, State& state) const
{
    if (intent.resetsController) {
        // The offset survives a reset (GRBL keeps G54 in EEPROM); the
        // position and the modal state do not.
        state.commanded.x.reset();
        state.commanded.y.reset();
        state.commanded.z.reset();
        state.reported.x.reset();
        state.reported.y.reset();
        state.reported.z.reset();
        state.divergentReports = 0;
        state.beam = BeamState{};
        return;
    }
    if (intent.invalidatesPosition) {
        state.commanded.x.reset();
        state.commanded.y.reset();
        state.commanded.z.reset();
        state.divergentReports = 0;
    } else if (intent.motion && !intent.motion->targetUnresolved) {
        if (intent.motion->target.x) state.commanded.x = intent.motion->target.x;
        if (intent.motion->target.y) state.commanded.y = intent.motion->target.y;
        if (intent.motion->target.z) state.commanded.z = intent.motion->target.z;
    }
    if (intent.beamAfter) state.beam = *intent.beamAfter;
    // Optimistic: the next status report is the truth, but refusing every
    // jog for the seconds until it arrives would make Unlock look broken.
    // The controller still refuses motion itself if the latch did not clear.
    if (intent.kind == CommandIntent::Kind::ClearAlarm || intent.kind == CommandIntent::Kind::Home)
        state.alarmed = false;
}

Verdict CommandGuard::evaluate(const QByteArray& line, CommandOrigin origin)
{
    const CommandIntent intent = m_interpreter->interpret(line, m_state.commanded);
    // Kept whether the line goes out or not: lastIntent() is "what was this
    // line", which a refusal does not change.
    m_lastIntent = intent;
    const Verdict verdict = judge(intent, m_state);
    if (!verdict.blocked()) {
        m_interpreter->commit();
        apply(intent, m_state);
    }
    if (verdict.decision != Decision::Allow)
        record(origin, QString::fromUtf8(line).trimmed(), verdict);
    return verdict;
}

Verdict CommandGuard::evaluateBatch(const std::vector<QByteArray>& lines, CommandOrigin origin)
{
    // Judged on copies, adopted only if every line passed: a framing loop
    // whose fourth corner is off the bed must not walk the head to the
    // three before it.
    std::unique_ptr<ICommandInterpreter> scratch = m_interpreter->clone();
    State state = m_state;
    Verdict combined;
    QStringList commands;

    for (const QByteArray& line : lines) {
        const QString command = QString::fromUtf8(line).trimmed();
        commands << command;
        const CommandIntent intent = scratch->interpret(line, state.commanded);
        m_lastIntent = intent;
        Verdict verdict = judge(intent, state);
        for (Finding& finding : verdict.findings) {
            // Which line of the batch, since the operator sees them as one.
            finding.message = QStringLiteral("%1: %2").arg(command, finding.message);
            combined.findings.push_back(std::move(finding));
        }
        combined.decision = stronger(combined.decision, verdict.decision);
        if (verdict.blocked()) break;
        scratch->commit();
        apply(intent, state);
    }

    if (!combined.blocked()) {
        m_interpreter = std::move(scratch);
        m_state = state;
    }
    if (combined.decision != Decision::Allow)
        record(origin, commands.join(QStringLiteral(" | ")), combined);
    return combined;
}

void CommandGuard::noteRealtime(const QByteArray& bytes)
{
    for (int i = 0; i < bytes.size(); ++i) {
        const CommandIntent intent = m_interpreter->interpretRealtime(bytes.mid(i, 1));
        apply(intent, m_state);
    }
}

// ── Facts reported by the controller ───────────────────────────────

// Two positions are kept and reconciled rather than one overwritten:
// `commanded` is what every command let through adds up to, `reported` is
// what the controller last said. They differ legitimately while a move is
// in flight (the report lags), and illegitimately when the controller
// refused or cut short a move the guard counted (error:15 on a jog past
// the firmware's own travel, a jog cancel, a limit switch). While they
// disagree, relative moves are judged from both (judge()); once the
// disagreement has outlasted kDivergentReportsToResync at-rest reports,
// the report wins -- the command the guard was waiting on never ran.
void CommandGuard::notePosition(double x, double y, std::optional<double> z, bool atRest)
{
    m_state.reported.x = x;
    m_state.reported.y = y;
    m_state.reported.z = z;
    if (!atRest) return;

    const auto adopt = [&]() {
        m_state.commanded.x = x;
        m_state.commanded.y = y;
        if (z) m_state.commanded.z = z;
        m_state.divergentReports = 0;
    };

    if (!m_state.commanded.x || !m_state.commanded.y) {
        adopt();
        return;
    }
    const bool agrees = std::abs(*m_state.commanded.x - x) <= kReportAgreementMm
        && std::abs(*m_state.commanded.y - y) <= kReportAgreementMm
        && (!z || !m_state.commanded.z || std::abs(*m_state.commanded.z - *z) <= kReportAgreementMm);
    if (agrees) {
        adopt(); // the same place, and the report is the one with no rounding drift
        return;
    }
    if (++m_state.divergentReports >= kDivergentReportsToResync) adopt();
}

void CommandGuard::noteWorkOffset(std::optional<double> x, std::optional<double> y, std::optional<double> z)
{
    m_state.commanded.offsetX = x;
    m_state.commanded.offsetY = y;
    m_state.commanded.offsetZ = z;
    m_state.reported.offsetX = x;
    m_state.reported.offsetY = y;
    m_state.reported.offsetZ = z;
}

void CommandGuard::noteBeamLevel(double level)
{
    const BeamState reported{level > 0.0, level};
    m_interpreter->syncBeam(reported);
    m_state.beam = reported;
}

void CommandGuard::noteAlarm(bool alarmed)
{
    m_state.alarmed = alarmed;
}

void CommandGuard::noteReset()
{
    m_interpreter->reset();
    m_state = State{};
}

void CommandGuard::record(CommandOrigin origin, const QString& command, const Verdict& verdict)
{
    if (verdict.blocked()) ++m_blocked;
    else ++m_warned;
    SafetyEvent event;
    event.sequence = ++m_sequence;
    event.origin = origin;
    event.command = command;
    event.verdict = verdict;
    m_events.push_back(event);
    while (m_events.size() > kMaxEvents) m_events.pop_front();
    if (m_sink) m_sink(event);
}

} // namespace machine::safety
