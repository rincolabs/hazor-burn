#include "OfflineSimulator.hpp"

#include "MotionTrace.hpp"
#include "SimProvisioning.hpp"
#include "SimulatorEngine.hpp"
#include "hazor_sim.h"
#include "sim_trace.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QStandardPaths>
#include <QPointF>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <deque>
#include <optional>

namespace {

// The firmware's RX buffer, the same window GrblSession streams a real
// controller through (GrblDialect::defaultPlanningBufferBytes). The UART
// delivers at 115200 baud in SIMULATED time either way, so keeping the window
// honest is what keeps the timing honest.
constexpr int kWindowBytes = 127;

// Trace resolution floor: a sample every 4 steps (50 um at 80 steps/mm) or
// every 2 ms of simulated time, whichever comes first. A long job coarsens
// from here (see traceResolution).
constexpr quint32 kTraceMinSteps = 4;
constexpr quint32 kTraceMinUs = 2000;
// Ceilings, so coarsening cannot hide the shape of the motion: 4 mm of travel
// and 20 ms are both finer than a 900 px window over a 300 mm bed can show.
constexpr quint32 kTraceMaxSteps = 320;
constexpr quint32 kTraceMaxUs = 20000;
// How many samples a timeline is allowed to be built from. 250 k is about
// 10 MB of trace and more positions than any screen can distinguish.
constexpr double kSampleBudget = 250000.0;

// The denominator progress is reported against for a stream that cannot
// count its own lines (IChunkSource::progressFraction): a thousand steps is
// finer than any progress bar renders and keeps "done" an integer.
constexpr int kProgressScale = 1000;

constexpr int kBootTimeoutMs = 10000;
// Wall-clock caps. Simulated time is unbounded here (that is the point), so
// these only exist so a firmware that stops answering cannot hang the worker.
constexpr int kProvisionTimeoutMs = 10000;
constexpr int kPositionTimeoutMs = 30000;
constexpr int kDrainTimeoutMs = 120000;
// How long a write may wait for room in the firmware's input ring. Only
// reached when the firmware has stopped reading, which the stall watchdog
// below is what actually reports.
constexpr int kWriteTimeoutMs = 5000;

// WHAT "THE FIRMWARE STOPPED RESPONDING" MEANS, and why it is not a budget for
// the whole job.
//
// A long job legitimately takes a long time, so a single cap on the stream
// (this used to be ten minutes) cannot tell a big preview from a wedged one:
// it fails the honest case and waits ten minutes for the broken one. What
// distinguishes them is not duration but SILENCE. A firmware working on a job
// is never quiet for long -- it acknowledges lines and its stepper produces
// motion samples -- and simulated time here runs hundreds of times faster than
// wall time, so a few seconds of nothing at all is already an eternity of
// machine time. Any sign of life resets this.
constexpr int kStallTimeoutMs = 15000;
// How long the run waits before ASKING whether the firmware is alive, rather
// than inferring it from output it may legitimately not be producing.
constexpr int kLivenessProbeMs = 2000;
// How close the reported position has to be to the commanded one for the
// positioning move to count as finished. At 80 steps/mm one step is 0.0125 mm
// (half-step quantization up to 0.00625 mm) and GRBL status reports round to
// 0.001 mm, so a full step plus rounding slack guarantees any real head
// position (even non-grid coordinates from a physical controller with a
// different steps/mm) settles cleanly instead of timing out after 30 s.
constexpr double kPositionToleranceMm = (1.0 / machine::kSimStepsPerMm) + 0.005;

// How often the drain phase asks "are you idle yet?". In-process and free, but
// it still costs a line of parsing, and motion resolution does not depend on it.
constexpr qint64 kIdlePollMs = 20;

// How long a wait may spin before it starts sleeping. While a job streams, the
// firmware answers within microseconds of wall time and the spin is what keeps
// it from starving (see the header); once it has been silent for this long it
// is either thinking hard or wedged, and burning a core on it buys nothing.
constexpr qint64 kSpinBudgetMs = 50;
constexpr unsigned long kBackoffUs = 500;

QString text(const char* source)
{
    return QCoreApplication::translate("OfflineSimulator", source);
}

// Its own settings file: the Preview must not be able to write over the
// settings the virtual machine persisted.
QString offlineEepromPath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                        + QStringLiteral("/preview-sim");
    QDir().mkpath(dir);

    return dir + QStringLiteral("/EEPROM.DAT");
}

struct TraceResolution {
    quint32 minSteps = kTraceMinSteps;
    quint32 minUs = kTraceMinUs;
};

// Sampling spread over the job the CAM estimate describes, so the trace's size
// follows the screen's needs instead of the job's length: a postage stamp keeps
// full resolution, and a photograph that would otherwise produce millions of
// samples is sampled every fraction of a millimetre instead.
TraceResolution traceResolution(const cam::JobEstimate& estimate)
{
    TraceResolution resolution;

    const double distanceMm = (estimate.travelDistanceUm + estimate.cutDistanceUm)
                              / static_cast<double>(units::kMicronPerMm);
    if (distanceMm > 0.0) {
        const double steps = distanceMm * machine::kSimStepsPerMm / kSampleBudget;
        resolution.minSteps = static_cast<quint32>(
            std::clamp(steps, static_cast<double>(kTraceMinSteps), static_cast<double>(kTraceMaxSteps)));
    }
    if (estimate.estimatedSeconds > 0.0) {
        const double micros = estimate.estimatedSeconds * 1e6 / kSampleBudget;
        resolution.minUs = static_cast<quint32>(
            std::clamp(micros, static_cast<double>(kTraceMinUs), static_cast<double>(kTraceMaxUs)));
    }

    return resolution;
}

// How much of the host/firmware conversation an error carries with it.
constexpr qsizetype kTranscriptCap = 8192;

class LineReader {
public:
    // BOTH SIDES of the conversation, interleaved in the order they happened,
    // keeping the TAIL (`kTranscriptCap` most recent bytes).
    //
    // Recording only what the firmware said answers "it stopped talking" but
    // never "while we were waiting for what" -- and keeping the head instead of
    // the tail would drop the wedged line on any job longer than ~250 lines.
    // Sent lines are marked with a leading '>' so the two directions stay
    // tellable apart in the details pane.
    QByteArray transcript() const
    {
        if (m_transcript.size() <= kTranscriptCap)
            return m_transcript;
        qsizetype start = m_transcript.size() - kTranscriptCap;
        // Advance past a partial first line so the excerpt starts cleanly.
        const qsizetype nl = m_transcript.indexOf('\n', start);
        if (nl >= 0 && nl + 1 < m_transcript.size())
            start = nl + 1;
        return m_transcript.mid(start);
    }

    // Called once a whole line has entered the firmware's ring, so the
    // transcript records what was actually committed rather than what was
    // queued -- a short write leaves its remainder for a later pass, and
    // logging it early would blame a line that had not gone out yet.
    void noteSent(const QByteArray& line)
    {
        m_transcript.append("> ");
        m_transcript.append(line.trimmed());
        m_transcript.append('\n');
        trimTranscript();
    }

    QList<QByteArray> poll()
    {
        uint8_t buffer[1024];
        size_t read;

        while ((read = hazor_sim_read(buffer, sizeof(buffer))) > 0) {
            m_pending.append(reinterpret_cast<const char*>(buffer), static_cast<qsizetype>(read));
            m_transcript.append(reinterpret_cast<const char*>(buffer), static_cast<qsizetype>(read));
            trimTranscript();
        }

        QList<QByteArray> lines;
        qsizetype start = 0;
        for (;;) {
            const qsizetype end = m_pending.indexOf('\n', start);
            if (end < 0)
                break;

            const QByteArray line = m_pending.mid(start, end - start).trimmed();
            start = end + 1;
            if (!line.isEmpty())
                lines.push_back(line);
        }
        m_pending.remove(0, start);

        return lines;
    }

private:
    void trimTranscript()
    {
        // Amortised compaction: only shift once the buffer has grown to twice
        // the cap so a long job does not memmove on every single line.
        if (m_transcript.size() > kTranscriptCap * 2)
            m_transcript.remove(0, m_transcript.size() - kTranscriptCap);
    }

    QByteArray m_pending;
    QByteArray m_transcript;
};

bool isAck(const QByteArray& line)
{
    return line.startsWith("ok") || line.startsWith("error:");
}

// The numeric part of "error:22" / "ALARM:2"; 0 when there is none.
int codeOf(const QByteArray& line)
{
    const qsizetype colon = line.indexOf(':');
    if (colon < 0)
        return 0;

    return line.mid(colon + 1).trimmed().toInt();
}

// The state word of a status report: "<Idle|MPos:...". Empty for any other line.
QByteArray statusState(const QByteArray& line)
{
    if (!line.startsWith('<'))
        return {};

    qsizetype end = line.indexOf('|', 1);
    if (end < 0)
        end = line.indexOf('>', 1);

    return end > 1 ? line.mid(1, end - 1) : QByteArray();
}

// True only for controller states that are actively executing work.
// Idle, Hold, Door, Alarm and Sleep are NOT making progress: treating them as
// "working" would keep feeding the stall watchdog forever if the firmware
// wedged in a held or alarmed state without emitting an ALARM: line. Matches
// both bare words ("Run") and substate forms ("Run:0").
bool isWorkingState(const QByteArray& state)
{
    const qsizetype colon = state.indexOf(':');
    const QByteArray word = colon >= 0 ? state.left(colon) : state;
    return word == "Run" || word == "Jog" || word == "Home" || word == "Check";
}

// The X/Y of a status report, in the controller's millimetres, from whichever
// of MPos/WPos it carries ($10 decides). The two agree here: provisioning
// zeroes every work offset, which is the one assumption the whole frame
// rests on. Nothing parses more of the report than this needs.
std::optional<QPointF> statusPosition(const QByteArray& line)
{
    qsizetype at = line.indexOf("MPos:");
    if (at < 0)
        at = line.indexOf("WPos:");
    if (at < 0)
        return std::nullopt;

    qsizetype end = line.indexOf('|', at);
    if (end < 0)
        end = line.indexOf('>', at);
    if (end < 0)
        return std::nullopt;

    const QList<QByteArray> axes = line.mid(at + 5, end - at - 5).split(',');
    if (axes.size() < 2)
        return std::nullopt;

    bool okX = false;
    bool okY = false;
    const double x = axes[0].toDouble(&okX);
    const double y = axes[1].toDouble(&okY);
    if (!okX || !okY)
        return std::nullopt;

    return QPointF(x, y);
}

// EVERY host -> firmware write goes through this.
//
// hazor_sim_write() reports a SHORT write when the input ring is full, and a
// caller that ignores the count has silently truncated a G-code line. What
// comes back then is an `error:` for a line the user never wrote, blamed on
// their job -- or, when the truncated line was one the host is counting an
// acknowledgement for, no reply at all and a stream that waits forever on a
// full window. Bounded rather than infinite: a ring that will not drain means
// the firmware has stopped reading, which is the stall watchdog's business to
// report, not this function's to wait out.
bool writeFully(const QByteArray& data, const std::atomic<bool>& cancel)
{
    const auto* bytes = reinterpret_cast<const uint8_t*>(data.constData());
    qsizetype sent = 0;
    QDeadlineTimer deadline(kWriteTimeoutMs);

    while (sent < data.size()) {
        sent += static_cast<qsizetype>(
            hazor_sim_write(bytes + sent, static_cast<size_t>(data.size() - sent)));
        if (sent >= data.size())
            return true;
        if (cancel.load(std::memory_order_relaxed) || deadline.hasExpired())
            return false;
        QThread::usleep(kBackoffUs);
    }

    return true;
}

// A wait that does not starve the firmware. Spins while the run is live and
// falls back to sleeping once nothing has happened for kSpinBudgetMs.
class IdleWait {
public:
    IdleWait() { m_sinceProgress.start(); }

    void progressed() { m_sinceProgress.restart(); }

    void wait()
    {
        if (m_sinceProgress.elapsed() < kSpinBudgetMs)
            QThread::yieldCurrentThread();
        else
            QThread::usleep(kBackoffUs);
    }

private:
    QElapsedTimer m_sinceProgress;
};

} // namespace

OfflineSimulator::Result OfflineSimulator::run(const Request& request,
                                               const std::atomic<bool>& cancel,
                                               const ProgressFn& progress)
{
    Result result;

    if (!request.gcode) {
        result.diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
        result.diagnostic.title = text("There is nothing to preview");
        return result;
    }

    if (!SimulatorEngine::claim(SimulatorEngine::Owner::Offline)) {
        result.diagnostic.cause = machine::SimDiagnostic::Cause::MachineState;
        result.diagnostic.title = text("The virtual machine is connected");
        result.diagnostic.explanation =
            text("The preview is calculated on the same firmware the Hazor Virtual Machine runs "
                 "on, and that machine is using it.");
        result.diagnostic.remedy = text("Disconnect the virtual machine and ask for the preview "
                                        "again.");
        return result;
    }

    // A notify callback left behind by the operational engine would hand our
    // bytes to ITS drain(), on the UI thread. Nothing is notified here: this
    // thread polls.
    hazor_sim_set_notify(nullptr, nullptr);

    const QByteArray eeprom = offlineEepromPath().toLocal8Bit();
    hazor_sim_config_t config = {};
    config.eeprom_path = eeprom.constData();
    // As fast as the host allows: only simulated time has to pass for the job
    // to complete, which is what makes a long job previewable at all.
    config.speedup = 0.0f;

    const hazor_sim_status_t started = hazor_sim_start(&config);
    if (started != HAZOR_SIM_OK) {
        SimulatorEngine::relinquish(SimulatorEngine::Owner::Offline);
        result.diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
        result.diagnostic.title = text("The preview could not be started");
        // One of these is recoverable by trying again and the other is not, and
        // a user who is not told which will keep clicking Preview.
        result.diagnostic.explanation = started == HAZOR_SIM_ERR_POISONED
            ? text("An earlier preview left the simulated controller in a state it could not be "
                   "brought out of, so no further one can be calculated in this session.")
            : text("The firmware the preview is calculated on did not start.");
        if (started == HAZOR_SIM_ERR_POISONED)
            result.diagnostic.remedy = text("Restart Hazor Burn and ask for the preview again.");
        return result;
    }

    LineReader reader;
    IdleWait idle;

    // The firmware's step counters are device space; the timeline the Preview
    // plays back is work space.
    const machine::MachineView view = makeMachineView(request.profile.hardware,
                                                      request.profile.user);

    // Returns how many samples arrived, which is one of the two things that
    // say the firmware is still alive (the other is a line of output).
    const auto collect = [&result, &view]() {
        const std::vector<MotionSample> batch = machine::drainMotionTrace(view);
        result.samples.insert(result.samples.end(), batch.begin(), batch.end());

        return batch.size();
    };

    const auto finish = [&]() {
        sim_trace_stop();
        collect();
        result.dropped = sim_trace_dropped();

        const hazor_sim_status_t stopped = hazor_sim_stop();
        SimulatorEngine::relinquish(SimulatorEngine::Owner::Offline);

        // The firmware would not leave, so this process can no longer calculate
        // a preview (hazor_sim.h). Reported whatever else happened, and over
        // any other diagnostic: it is the one that changes what the user has to
        // do about it.
        if (stopped == HAZOR_SIM_ERR_STUCK) {
            result.cancelled = false;
            result.diagnostic = machine::SimDiagnostic{};
            result.diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
            result.diagnostic.title = text("The simulated controller could not be stopped");
            result.diagnostic.explanation =
                text("The firmware the preview is calculated on stopped responding and did not "
                     "shut down, so no further preview can be calculated in this session.");
            result.diagnostic.remedy = text("Restart Hazor Burn.");
            return result;
        }

        if (!result.samples.empty()) {
            // The trace clock starts at firmware boot, which includes the
            // second it waits before reading its UART. A timeline starts when
            // the job starts moving.
            const double offset = result.samples.front().seconds;
            for (MotionSample& sample : result.samples)
                sample.seconds -= offset;
            result.simulatedSeconds = result.samples.back().seconds;
        }

        // A run that produced no motion failed even though the controller
        // never complained: there is no timeline to play. Anything the
        // firmware DID complain about has already been diagnosed -- a refusal
        // stops the stream where it happens.
        if (result.samples.empty() && result.diagnostic.isEmpty() && !result.cancelled) {
            result.diagnostic.cause = machine::SimDiagnostic::Cause::JobParameters;
            result.diagnostic.title = text("This job does not move the head");
            result.diagnostic.explanation =
                text("The job was accepted by the controller but commanded no movement, so "
                     "there is nothing to show.");
            result.diagnostic.remedy =
                text("Check that the operations have objects assigned and that their speed "
                     "and power are above zero.");
        }

        return result;
    };

    const auto fail = [&](machine::SimDiagnostic diagnostic) {
        result.diagnostic = std::move(diagnostic);
        return finish();
    };

    // --- boot: the banner is the first sign the firmware is listening --------

    QDeadlineTimer deadline(kBootTimeoutMs);
    bool booted = false;
    while (!booted) {
        if (cancel.load(std::memory_order_relaxed)) {
            result.cancelled = true;
            return finish();
        }
        if (deadline.hasExpired()) {
            machine::SimDiagnostic diagnostic;
            diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
            diagnostic.title = text("The preview's firmware did not start");
            diagnostic.explanation =
                text("The controller the preview is calculated on never answered.");
            return fail(std::move(diagnostic));
        }
        if (!reader.poll().isEmpty())
            booted = true;
        else
            idle.wait();
    }

    // --- provisioning: one reply per settings line, in order ----------------
    //
    // `$X` opens it: a simulated controller that came up alarm-latched would
    // otherwise answer error:9 to the whole job -- and to the G-code lines
    // provisioning itself ends with (the offset reset) -- and clearing a lock
    // on a machine that is not moving is this app's job, not the user's. On a
    // controller that is not latched it is answered and changes nothing.

    QList<QByteArray> provisioning = machine::simProvisioningLines(request.profile);
    provisioning.push_front(QByteArrayLiteral("$X"));

    for (const QByteArray& line : provisioning) {
        if (!writeFully(line + "\r\n", cancel)) {
            if (cancel.load(std::memory_order_relaxed)) {
                result.cancelled = true;
                return finish();
            }
            machine::SimDiagnostic diagnostic;
            diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
            diagnostic.title = text("The preview's firmware did not accept its settings");
            diagnostic.explanation = text("The controller the preview is calculated on stopped "
                                          "reading while it was being set up.");
            diagnostic.raw = QString::fromLatin1(reader.transcript().trimmed());
            return fail(std::move(diagnostic));
        }
    }

    int repliesPending = static_cast<int>(provisioning.size());
    bool wasAlarmed = false;
    deadline = QDeadlineTimer(kProvisionTimeoutMs);
    while (repliesPending > 0) {
        if (cancel.load(std::memory_order_relaxed)) {
            result.cancelled = true;
            return finish();
        }
        if (deadline.hasExpired()) {
            machine::SimDiagnostic diagnostic;
            diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
            diagnostic.title = text("The preview's firmware did not accept its settings");
            diagnostic.explanation = text("The controller the preview is calculated on stopped "
                                          "answering while it was being set up.");
            diagnostic.raw = QString::fromLatin1(reader.transcript().trimmed());
            return fail(std::move(diagnostic));
        }

        const QList<QByteArray> lines = reader.poll();
        for (const QByteArray& line : lines) {
            if (line.startsWith("ALARM:"))
                wasAlarmed = true;
            if (isAck(line))
                --repliesPending;
        }
        if (lines.isEmpty())
            idle.wait();
        else
            idle.progressed();
    }

    if (wasAlarmed) {
        result.recovered.append(
            text("The simulated controller started with an alarm latched; it was cleared so the "
                 "preview could be calculated."));
    }

    // Polls the controller until it reports Idle -- and, when a target is
    // given, Idle AT that target. The second condition is what makes the
    // positioning move below reliable: `?` is answered from the UART
    // interrupt, ahead of the line parser, so a report asked for right after
    // a G0 was written can say Idle before the move has even been planned.
    // Shared with the final drain, which only needs the first condition.
    enum class WaitOutcome { Done, Cancelled, Failed };
    machine::SimDiagnostic waitFailure;
    const auto waitForIdle = [&](int timeoutMs, std::optional<QPointF> targetMm,
                                 bool expectAck,
                                 const QString& timeoutTitle,
                                 const QString& timeoutExplanation) {
        bool ackReceived = !expectAck;
        QDeadlineTimer waitDeadline(timeoutMs);
        QDeadlineTimer poll(0);
        for (;;) {
            if (cancel.load(std::memory_order_relaxed))
                return WaitOutcome::Cancelled;
            if (waitDeadline.hasExpired()) {
                waitFailure = machine::SimDiagnostic{};
                waitFailure.cause = machine::SimDiagnostic::Cause::Simulation;
                waitFailure.title = timeoutTitle;
                waitFailure.explanation = timeoutExplanation;
                return WaitOutcome::Failed;
            }

            if (poll.hasExpired()) {
                writeFully(QByteArrayLiteral("?"), cancel);
                poll = QDeadlineTimer(kIdlePollMs);
            }

            bool arrived = false;
            for (const QByteArray& line : reader.poll()) {
                if (line.startsWith("ALARM:")) {
                    waitFailure = machine::diagnoseGrblAlarm(codeOf(line), line);
                    return WaitOutcome::Failed;
                }
                // A refusal used to be read straight past here, and the wait
                // then ran its whole timeout waiting for a move the controller
                // had already declined -- half a minute of nothing, ending in
                // "never reported arriving" rather than the reason. The one
                // line that can be refused in this phase is the positioning
                // G0, and what refuses it (a soft limit, a locked controller)
                // is something the user can act on once they are told.
                if (line.startsWith("error:")) {
                    waitFailure = machine::diagnoseGrblError(codeOf(line), line);
                    return WaitOutcome::Failed;
                }
                if (line.startsWith("ok")) {
                    if (!ackReceived) {
                        ackReceived = true;
                        // Ask for status straight away once the G0 has been
                        // accepted rather than waiting a full poll interval.
                        poll = QDeadlineTimer(0);
                    }
                    continue;
                }

                const QByteArray state = statusState(line);
                if (state.startsWith("Alarm")) {
                    waitFailure = machine::diagnoseGrblAlarm(0, line);
                    return WaitOutcome::Failed;
                }
                if (state != "Idle")
                    continue;
                if (!targetMm) {
                    arrived = true;
                    continue;
                }
                const std::optional<QPointF> at = statusPosition(line);
                if (at && std::abs(at->x() - targetMm->x()) <= kPositionToleranceMm
                    && std::abs(at->y() - targetMm->y()) <= kPositionToleranceMm)
                    arrived = true;
            }

            collect();

            if (ackReceived && arrived)
                return WaitOutcome::Done;

            idle.wait();
        }
    };

    // --- the head's start position, before anything is traced ---------------
    //
    // The firmware boots at its machine zero. A real run begins wherever the
    // head was left -- and in Current Position mode that spot is the job's
    // own reference -- so the head is driven there first, untraced: the move
    // is the run's precondition, not part of it.

    if (request.headStartUm) {
        const geometry::PointUm device = view.toDevice(*request.headStartUm);
        const QPointF targetMm(units::umToMm(device.x), units::umToMm(device.y));
        const QByteArray line = QStringLiteral("G21 G90 G0 X%1 Y%2\r\n")
                                    .arg(targetMm.x(), 0, 'f', 4)
                                    .arg(targetMm.y(), 0, 'f', 4)
                                    .toLatin1();
        if (!writeFully(line, cancel) && cancel.load(std::memory_order_relaxed)) {
            result.cancelled = true;
            return finish();
        }

        switch (waitForIdle(kPositionTimeoutMs, targetMm, /*expectAck=*/true,
                            text("The preview's firmware did not reach the start position"),
                            text("The controller the preview is calculated on was asked to "
                                 "move the head to where the job starts and never reported "
                                 "arriving there."))) {
        case WaitOutcome::Cancelled:
            result.cancelled = true;
            return finish();
        case WaitOutcome::Failed:
            return fail(waitFailure);
        case WaitOutcome::Done:
            break;
        }
    }

    // --- the job -------------------------------------------------------------

    const TraceResolution resolution = traceResolution(request.estimate);
    sim_trace_start(resolution.minSteps, resolution.minUs);

    // A LAZILY COMPILED JOB CANNOT COUNT ITSELF.
    //
    // The raster's line count is not known until its last pixel has been
    // walked (§C.6), so totalHint() is -1 for exactly the jobs whose preview
    // takes longest to calculate. Those report progress as a FRACTION of a
    // fixed scale instead -- the stream's own 0..1 answer -- which keeps the
    // dialog showing a bar rather than a marquee. A stream that can count
    // (a hand-written one, a test's) still reports lines, so nothing about
    // the old shape changed where it was available.
    const int totalLines = request.gcode->totalHint();
    const bool fractionalProgress = totalLines < 0 && request.gcode->progressFraction() >= 0.0;
    const int progressTotal = fractionalProgress ? kProgressScale : totalLines;
    int sentLines = 0;
    int reportedLines = -1;
    const auto report = [&]() {
        if (!progress)
            return;
        const int done = fractionalProgress
            ? std::clamp(static_cast<int>(std::lround(request.gcode->progressFraction() * kProgressScale)),
                         0, kProgressScale)
            : sentLines;
        if (done <= reportedLines)
            return;
        reportedLines = done;
        progress(done, progressTotal);
    };

    std::deque<int> window; // bytes per line sent and not yet answered
    int windowBytes = 0;
    std::optional<QByteArray> pending;
    qsizetype pendingSent = 0; // of `pending`, already in the firmware's ring
    bool exhausted = false;

    // Not a budget for the job (see kStallTimeoutMs): restarted by every sign
    // the firmware is alive, so what it measures is silence.
    QElapsedTimer sinceLife;
    sinceLife.start();
    bool probed = false;
    while (!exhausted || !window.empty()) {
        if (cancel.load(std::memory_order_relaxed)) {
            result.cancelled = true;
            return finish();
        }
        if (sinceLife.hasExpired(kStallTimeoutMs)) {
            machine::SimDiagnostic diagnostic;
            diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
            diagnostic.title = text("The simulated controller stopped responding");
            diagnostic.explanation =
                text("The controller the preview is calculated on stopped making progress part "
                     "way through the job: it stopped acknowledging commands and stopped moving, "
                     "or reported itself idle while commands it had been sent were still "
                     "unanswered.");
            diagnostic.remedy = text("Ask for the preview again.");
            diagnostic.raw = QString::fromLatin1(reader.transcript().trimmed());
            return fail(std::move(diagnostic));
        }

        // Chatter, which only decides whether to spin or sleep below.
        bool progressed = false;
        // PROGRESS: a whole line entered the firmware's ring. Kept apart from
        // `progressed` because the stall watchdog must not be fed by chatter.
        bool lineWentOut = false;

        // Never let the forward buffer exceed the window, except for a single
        // line longer than the whole window -- which must still go out, since
        // the buffer is otherwise empty and nothing is lost by sending it.
        for (;;) {
            if (!pending) {
                if (!request.gcode->hasNext()) {
                    exhausted = true;
                    break;
                }
                QByteArray chunk = request.gcode->next();
                ++sentLines;
                if (chunk.isEmpty())
                    continue;
                pending = std::move(chunk);
            }

            const int size = static_cast<int>(pending->size());
            if (windowBytes > 0 && windowBytes + size > kWindowBytes)
                break;

            // A short write leaves the rest of THIS line for the next pass and
            // does not open the window for it: the acknowledgement being
            // counted belongs to a whole line, so a line counted as sent while
            // half of it is still here would be waited on forever. The window
            // keeps the ring far from full, so this is the path nothing
            // normally takes -- which is exactly why it was worth making it a
            // path at all rather than a dropped remainder.
            pendingSent += static_cast<qsizetype>(
                hazor_sim_write(reinterpret_cast<const uint8_t*>(pending->constData()) + pendingSent,
                                static_cast<size_t>(size - pendingSent)));
            if (pendingSent < size)
                break;

            window.push_back(size);
            windowBytes += size;
            reader.noteSent(*pending);
            pending.reset();
            pendingSent = 0;
            progressed = true;
            lineWentOut = true;
        }

        const QList<QByteArray> replies = reader.poll();
        // An acknowledged line is progress. A status report is not, unless it
        // says the firmware is working -- see the watchdog below.
        bool acked = false;
        bool busyReport = false;
        for (const QByteArray& line : replies) {
            progressed = true;
            if (isAck(line)) {
                if (line.startsWith("error:")) {
                    // The controller PURGED that line: the geometry it carried
                    // is not cut, and the modal feed/power state the rest of
                    // the job assumes is no longer what it thinks. A timeline
                    // built past this point would be a picture of a job the
                    // machine would not run -- the same reading GrblSession
                    // takes of an error mid-run, for the same reason.
                    return fail(machine::diagnoseGrblError(codeOf(line), line));
                }
                if (!window.empty()) {
                    windowBytes -= window.front();
                    window.pop_front();
                }
                acked = true;
            } else if (line.startsWith("ALARM:")) {
                // An alarm latches the controller: every line after it is
                // refused, so the rest of the job would be a fiction.
                return fail(machine::diagnoseGrblAlarm(codeOf(line), line));
            } else {
                // Only states that are actively executing work count as
                // progress (Run, Jog, Home, Check). Idle, Hold, Door, Alarm
                // and Sleep must NOT feed the watchdog.
                const QByteArray state = statusState(line);
                if (isWorkingState(state))
                    busyReport = true;
            }
        }

        const bool moved = collect() > 0;
        report();

        // What resets the watchdog is PROGRESS -- a line sent, a line
        // acknowledged, a stepper that stepped -- never mere chatter.
        //
        // This used to reset on any reply at all, which quietly made
        // kStallTimeoutMs unreachable: the probe below asks the firmware
        // whether it is alive every kLivenessProbeMs, the answer came back
        // through this same branch, and so the probe manufactured the very
        // liveness it exists to test. A firmware that answers `?` but has
        // stopped making progress -- Idle with lines still outstanding in the
        // window, the accounting wedge this watchdog is for -- then streamed
        // forever: alive, cancellable, and never timing out.
        //
        // A status report still counts when it says the firmware is WORKING,
        // because that is the honest case the probe was added for: a long
        // dwell produces neither acknowledgements nor motion, and its report
        // says Run. An Idle report while the window is not empty is the
        // opposite -- positive evidence that the lines being waited on are
        // never going to be answered -- so it deliberately does NOT reset the
        // watchdog, and 15 s of it is reported as the stall it is. Letting the
        // timeout decide rather than failing on the first Idle report leaves
        // room for the ordinary race at the end of a block, where the firmware
        // can report Idle before it has parsed the line just written.
        //
        // A status report is answered from the UART interrupt, ahead of the
        // line parser, so it comes back even while the parser is busy with
        // something slow -- which is what makes `?` the one question that
        // separates "working" from "stopped".
        if (lineWentOut || acked || moved || busyReport) {
            sinceLife.restart();
            probed = false;
        } else if (!probed && sinceLife.hasExpired(kLivenessProbeMs)) {
            writeFully(QByteArrayLiteral("?"), cancel);
            reader.noteSent(QByteArrayLiteral("?"));
            probed = true;
        }

        if (progressed)
            idle.progressed();
        else
            idle.wait();
    }

    // --- drain: an `ok` means the line was planned, not that it has run -----

    switch (waitForIdle(kDrainTimeoutMs, std::nullopt, /*expectAck=*/false,
                        text("The simulated run did not come to rest"),
                        text("The controller the preview is calculated on kept moving long "
                             "after the job had been sent."))) {
    case WaitOutcome::Cancelled:
        result.cancelled = true;
        return finish();
    case WaitOutcome::Failed:
        return fail(waitFailure);
    case WaitOutcome::Done:
        break;
    }

    return finish();
}
