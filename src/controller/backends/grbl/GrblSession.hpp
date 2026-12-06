#pragma once

#include "GrblDialect.hpp"
#include "GrblSettings.hpp"
#include "GrblStatusParser.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/safety/CommandGuard.hpp"
#include "machine/transport/ITransport.hpp"

#include <QByteArray>
#include <QByteArrayView>
#include <QElapsedTimer>
#include <QStringList>
#include <QTimer>
#include <deque>
#include <optional>
#include <ostream>
#include <vector>

// IDeviceSession for the GRBL family (CAM-ARCHITECTURE.md §D.2) -- this is
// where MeerK40t's GrblController + GRBLDriver land TOGETHER (§C.8): the
// character-counting flow-control window and the staged handshake are two
// halves of one state machine, not two layers.
//
// Does not own the ITransport: the caller (GrblBackend::createSession() in
// product code, a test directly otherwise) constructs the right transport
// for profile.transport.kind and keeps it alive at least as long as this
// session -- mirrors MockTransport's own "the caller owns it" convention.
class GrblSession : public IDeviceSession {
    Q_OBJECT

public:
    // Connecting means the port is open and "?" is being polled; Validated
    // means a status report came back. That status report is the whole
    // recognition test: a machine that answers it is a machine that is
    // there, and no other command has to succeed first.
    //
    // The earlier design walked a $ -> $I -> $$ -> $G -> ? ladder, each
    // rung advanced by the next "ok". Both assumptions failed on real
    // hardware. An MKS DLC32 answers a bare "$" with "error:1", and emits
    // an unsolicited WiFi [MSG:Mode=...] block carrying an "ok" of its
    // own; since an "ok" carries no evidence of WHICH command it closes,
    // that stray one shifted every later reply by one command, so $$'s
    // settings dump landed after the handshake had already moved on and
    // the wizard read a fraction of the settings table. "ok" is flow
    // control for job streaming, nothing else.
    enum class HandshakeStage { Disconnected, Connecting, Validated };

    // How long connectDevice() keeps polling before it gives up, closes
    // the port and reports a failure. Public so a test can shorten it;
    // the default matches LaserGRBL's own connect timeout, which has to
    // cover a board resetting when the port opens (Linux raises DTR/RTS on
    // open) plus an ESP32 bringing up WiFi before it answers anything.
    static constexpr int kConnectTimeoutMs = 10000;

    // How long a streaming job may go without any reply before the session
    // gives up on the controller. GRBL answers every line with ok/error, so
    // silence this long with lines outstanding means the board is not
    // listening any more (wedged firmware, a half-dead USB link, a lost
    // ack) -- and the only watchdog this class used to have covered the
    // Connecting stage, so a stall left the job "Running" forever: no
    // progress, no error, no outcome, and Stop the only way out. Generous
    // on purpose: a long G1 at a slow feed is answered only when it has
    // ROOM in the planner, so a legitimately slow move can sit quiet for
    // seconds. Public so a test can shorten it.
    static constexpr int kAckTimeoutMs = 10000;

    // HOW MANY CONSECUTIVE STATUS REPORTS MUST SHOW A DRY PLANNER before the
    // stream is treated as starved (noteStarvation()). Two, not one: a single
    // report is a sample, and the one thing an automatic feed hold must not
    // be is trigger-happy -- it stops a machine with material under it. At
    // the running cadence (kRunningPollMs) that is about half a second of
    // evidence, where the same two reports used to be two full SECONDS: long
    // enough for a stationary beam to burn through thin ply, char MDF or set
    // paper alight. Public so a test can count to it.
    static constexpr int kStarvationReports = 2;

    // THE SAME READING ONE BLOCK SHORT OF DRY, held far longer. A stream
    // that oscillates between 0 and 1 queued blocks never shows two
    // consecutive reports of a planner at its CEILING, so the counter above
    // resets forever while the head visibly stops and restarts at every
    // pixel -- which burns a row of divots rather than one. Eight reports is
    // about two seconds at the running cadence: deliberately slow, because
    // this signature is the weaker of the two and fires only with this end's
    // own window proven empty as well (noteStarvation()).
    static constexpr int kStutterReports = 8;

    // The shallowest planner either starvation signature is read on. Every
    // real GRBL/grblHAL build has at least 15 blocks, so anything below this
    // is either a controller that has not yet reported its idle ceiling or a
    // malformed `Bf:` reading rather than a real planner depth.
    static constexpr int kStarvationMinPlannerDepth = 4;

    // The shallowest planner the stutter signature is read on at all. Below
    // this there is no difference between "at its ceiling" and "one block
    // short of it" worth acting on: a 4-block planner legitimately sits a
    // block from full between two long moves.
    static constexpr int kStutterMinPlannerDepth = 8;

    explicit GrblSession(ITransport* transport, MachineProfile profile,
                         GrblDialect dialect = grbl11Dialect(), QObject* parent = nullptr);

    // 0 disables the watchdog, for a caller that runs its own (GrblIdentifier).
    void setConnectTimeoutMs(int ms) { m_connectTimeoutMs = ms; }
    // 0 disables the job's ack watchdog entirely.
    void setAckTimeoutMs(int ms) { m_ackTimeoutMs = ms; }

    ControllerCapabilities capabilities() const override;
    void connectDevice() override;
    void disconnectDevice() override;
    ConnectionState connectionState() const override;
    FirmwareInfo firmware() const override;
    ControllerSettingsSnapshot controllerSettings() const override { return m_settings.toControllerSnapshot(); }
    QHash<int, double> rawControllerSettings() const override { return m_settings.raw; }
    QHash<int, QString> rawControllerSettingTexts() const override { return m_settings.rawText; }

    bool submit(std::shared_ptr<CompiledJob> job) override;
    void pause() override;
    void resume() override;
    void stop() override;
    void frame(const std::array<geometry::PointUm, 4>& outline,
               std::optional<geometry::PointUm> returnTo = std::nullopt,
               std::optional<double> feedMmPerMin = std::nullopt) override;
    void jog(units::Micron dx, units::Micron dy, units::Micron dz,
             std::optional<double> feedMmPerMin) override;
    void home() override;
    bool moveTo(geometry::PointUm workUm,
                std::optional<double> feedMmPerMin = std::nullopt) override;
    bool testFire(double powerPercent, int durationMs) override;
    void clearAlarm() override;
    bool sendConsoleCommand(const QString& command) override;
    // The last WCO seen, straight through: GRBL's work frame is the one the
    // compiled job commands (compile() emits G54), so this IS the offset
    // between what the app sends and where the gantry physically goes.
    std::optional<geometry::PointUm> workCoordinateOffset() const override { return m_workOffset; }
    void setSafetyPolicy(const machine::safety::SafetyPolicy& policy) override;
    machine::safety::SafetyPolicy safetyPolicy() const override { return m_guard.policy(); }

public:
    // Test/UI introspection -- grbl_handshake and grbl_flow_control assert
    // against these directly rather than only through signals.
    HandshakeStage handshakeStage() const { return m_stage; }
    const GrblSettings& settings() const { return m_settings; }
    int forwardBufferBytes() const { return m_forwardBufferBytes; }
    // The RX window this session is actually streaming against: the board's
    // own figure from `[OPT:...]` once it has arrived, the dialect's
    // conservative fallback until then.
    int rxWindowBytes() const
    {
        return m_rxBufferBytes > 0 ? m_rxBufferBytes : m_dialect.defaultPlanningBufferBytes;
    }
    // How many consecutive dry-planner reports have been seen (0 whenever
    // the condition does not hold) -- what the starvation tests assert on
    // before the hold itself.
    int starvedReports() const { return m_starvedReports; }
    // How many consecutive low-watermark reports have been seen -- the
    // stutter signature's own counter, which is NOT the one above: see
    // kStutterReports.
    int stutterReports() const { return m_stutterReports; }
    // The deepest planner this board has ever reported free; 0 until a
    // report carried `Bf:` at all, which is also "starvation cannot be
    // detected on this controller".
    int plannerDepth() const { return m_plannerDepth; }
    // THE STREAM'S VITALS AS ONE VALUE, for diagnosis and never for control:
    // what the board last said about both of its buffers, what this end has
    // in flight, how fast lines are actually being retired and how many times
    // the stream had to be held. Read when a hold is reported -- neither the
    // operator nor support can tell a CPU-bound host from a saturated serial
    // line without it -- and by the starvation tests. A value rather than a
    // signal because every figure in it moves once per status report, and
    // nothing here is worth emitting per G-code line (§C.9).
    struct StreamHealth {
        int plannerDepth = 0;
        // -1 is "the board has not said", which is not zero free: that
        // distinction is the whole reason `Bf:` carries a flag of its own.
        int plannerBlocksFree = -1;
        int rxBytesFree = -1;
        int linesInFlight = 0;
        int forwardBufferBytes = 0;
        int rxWindowBytes = 0;
        // Lines the controller retired per second, averaged over the last
        // whole second (updateStreamRate()); 0 until a job has run that long.
        double linesPerSecond = 0.0;
        int starvationHolds = 0;
    };
    StreamHealth streamHealth() const;
    bool isPaused() const { return m_paused; }
    // The interlock's own account of what it has let through, refused and
    // tracked -- what the safety tests assert against.
    const machine::safety::CommandGuard& safetyGuard() const { return m_guard; }

private:
    void onBytesReceived(const QByteArray& data);
    // One complete reply, already trimmed, as the bytes that arrived. The
    // `ok` fast path lives here; everything else is transcoded once and
    // handed to handleLine().
    void handleResponseLine(QByteArrayView line);
    void handleLine(const QString& line);
    void setStage(HandshakeStage stage);
    void resetProtocolState();
    void onConnectTimeout();
    void onUnexpectedReset();
    void tryStartInfoRead();
    void startInfoRead();
    void extendInfoRead();
    void noteInfoAck();
    // FIFO tracking of non-job commands on the wire, so an `ok` from an
    // earlier query/jog/frame never gets mistaken for `$H`'s completion.
    // StatusMaskWrite is the `$10=` of requestBufferStateReports(): its `ok`
    // is the one confirmation that `Bf:` is now being reported, which is
    // worth both a poll and an update of the settings mirror.
    enum class ManualAckKind { Info, Other, FullHome, StatusMaskWrite };
    void noteManualAck(bool ok);
    bool hasPendingHome() const;
    bool plannerEmpty() const;
    // `$H` itself, once the controller is known to be stopped -- see home().
    void sendHoming();
    void resolveDeferredHoming(const GrblParsedLine& parsed);
    void finishInfoRead();
    bool stateAllowsSettingsQuery() const;
    // Resolves MPos/WPos/WCO into the GRBL coordinate frame. The caller then
    // applies MachineView::toWork() before exposing it to shared UI code.
    std::optional<geometry::PointUm> reportedDevicePosition(const GrblParsedLine& parsed) const;
    // The same resolution for the axis the work frame does not model.
    std::optional<units::Micron> reportedDeviceZ(const GrblParsedLine& parsed) const;
    // A manual command just moved the head (jog, frame, go-to): asks for a
    // status report at the running cadence straight away instead of waiting
    // out the idle interval, so the position the application places a
    // Current Position job from is the one the head is actually at.
    void expectMotion();
    // What S value means `powerPercent` on this controller ($30, live or
    // last verified). nullopt when nothing has ever said -- a laser is not
    // something to guess a power for.
    std::optional<double> spindleValueForPercent(double powerPercent) const;
    // Whether a one-character console entry is a GRBL realtime command,
    // which is a byte and not a line. See sendConsoleCommand().
    static bool isRealtimeCommandChar(QChar c);
    void sendRealtime(const QByteArray& byte);
    // One command out, logged to the console and flushed immediately: every
    // caller of this is request/response with a watchdog on the other side.
    // A JOB's lines deliberately do NOT come through here -- see
    // pumpJobStream(), which writes slices and flushes the burst once.
    qint64 writeCommand(const QByteArray& command);
    // THE INTERLOCK (docs/SAFETY-LAYER.md §7). Every line an operator verb
    // puts on the ordinary channel passes through one of these two: the
    // guard judges it, and only then does it reach writeCommand(). `line`
    // carries no terminator; the dialect's is appended here. false when
    // the guard refused it -- the reason went out as safetyEvent() first.
    bool sendGuarded(const QByteArray& line, machine::safety::CommandOrigin origin);
    // All-or-nothing: a framing loop, a go-to with its beam-off, a test
    // pulse with its "off". Nothing is written unless every line passed.
    bool sendGuardedBatch(const std::vector<QByteArray>& lines, machine::safety::CommandOrigin origin);
    // Rebuilds the guard's limits from the profile and whatever settings
    // the controller has reported so far -- the same numbers JobValidator
    // judges against, so the two cannot disagree.
    void refreshSafetyEnvelope();
    // Hands the guard what a status report says: the alarm latch, the work
    // offset, the position (and whether it is a statement about where the
    // head IS -- idle, nothing outstanding -- or only where it was) and the
    // beam's output level.
    void feedGuardFromStatus(const GrblParsedLine& parsed);
    // A job line the guard refused: the stream is halted on the wire NOW
    // and the job is reported Faulted on the next event-loop pass. See the
    // definition for why not synchronously.
    void haltJobOnSafetyBlock(const machine::safety::Verdict& verdict, const QByteArray& line);
    // Picks the status cadence from the state the machine last reported: a
    // running machine is worth asking about more often than an idle one, and
    // asking a disconnected one is worth nothing at all. Re-armed after every
    // report and whenever a job starts or ends.
    void rearmStatusPoll();
    void onAckTimeout();
    // Restarted on every byte sent for the active job and every reply that
    // retires one; stopped when no job is in flight.
    void restartAckWatchdog();
    void pumpJobStream();
    void popForwardBufferFront();
    // Asks the controller to include `Bf:` in its reports ($10 bit 1), once
    // per connection and only once its settings table has been read. See the
    // .cpp for why writing to the board here is the one exception worth
    // making.
    void requestBufferStateReports();
    // PLANNER STARVATION. Judges one status report; see the .cpp.
    void noteStarvation(const GrblParsedLine& parsed);
    // WHICH of the two signatures fired. They ask different things of the
    // operator -- a dry planner is a stream that stopped, a stutter is a
    // stream that never kept up -- so neither is reported in the other's
    // words.
    enum class StarvationKind { DryPlanner, Stutter };
    void holdOnStarvation(StarvationKind kind);
    // Samples the rate the controller is retiring lines at, once a second.
    // Driven by the status report, so its cost is bounded by the poll
    // cadence rather than by the line rate it measures.
    void updateStreamRate();
    // Turns acknowledgements into executed lines, which is what a progress
    // bar is asking for -- see the definition for why an `ok` is not one.
    void emitJobProgress();
    void finishActiveJob(JobOutcome outcome);
    void haltStream();
    // True for the commands that must never be injected while a job
    // streams -- see frame() for why a single extra line corrupts the
    // window.
    bool canSendManualCommand() const;

    ITransport* m_transport;
    MachineProfile m_profile;
    GrblDialect m_dialect;
    GrblSettings m_settings;
    // Judges every outgoing line (docs/SAFETY-LAYER.md). Declared after
    // m_dialect, which its interpreter is built from.
    machine::safety::CommandGuard m_guard;
    QString m_firmwareName;
    QString m_firmwareVersion;
    QString m_buildInfo; // $I's [VER:...] line, verbatim -- empty if unsupported/unanswered
    QString m_buildOptions; // $I's [OPT:...] line, verbatim

    HandshakeStage m_stage = HandshakeStage::Disconnected;
    QByteArray m_recvBuffer;
    // Set for the duration of disconnectDevice(): the transport's own
    // close() reports back through disconnected(), and a deliberate
    // disconnect must not reach the UI as a device error.
    bool m_disconnecting = false;
    // A welcome banner is the only line that carries the firmware NAME.
    // GRBL emits it once, at boot -- so a port opened onto an
    // already-running board never sees one, which is why connectDevice()
    // asks for a fresh one with a soft reset and why $I's [VER:] is used
    // as a fallback when even that goes unanswered.
    bool m_welcomeSeen = false;

    // "?" is re-sent on this until the machine answers with a status
    // report -- a board that swallowed the first poll because it was still
    // booting costs another poll, not the whole connection. It keeps
    // running after validation: the status report IS the live state feed the
    // UI shows, and GRBL only ever sends one when asked.
    QTimer m_statusPollTimer;

    // Bounds the Connecting stage. Without it a port that opens onto
    // something that is not a GRBL controller (or onto the right board at
    // the wrong baud rate) left the session polling "?" forever, reported
    // to the user as "Validating…" with no way out but closing the app.
    QTimer m_connectTimeoutTimer;
    int m_connectTimeoutMs = kConnectTimeoutMs;

    // $I/$$ are read AFTER the connection is established, never as part of
    // recognising the machine. The delay lets the board finish its startup
    // messages first, so they cannot be mistaken for the reply; the idle
    // timer is because the reply is bulk data that keeps arriving well
    // after its "ok", so the read ends on a quiet stream and accepts
    // whatever arrived, partial or not.
    // The job-stream watchdog (see kAckTimeoutMs). Separate from the
    // connect watchdog above: that one bounds the handshake, this one bounds
    // every individual wait for an ok/error while streaming.
    QTimer m_ackTimeoutTimer;
    int m_ackTimeoutMs = kAckTimeoutMs;

    QTimer m_infoDelayTimer;
    QTimer m_infoIdleTimer;
    QElapsedTimer m_infoElapsed;
    QElapsedTimer m_readableStateWait;
    bool m_collectingInfo = false;
    // How many of the info read's two queries have not closed yet. Counts
    // only HOW MANY are open, never which -- see noteInfoAck().
    int m_infoAcksPending = 0;
    // FIFO queue of non-job lines sent on the wire and not yet answered by an
    // ok/error. Keeping order preserves which `ok` actually closes a full `$H`
    // cycle (as opposed to an earlier `$I`/`$$`/`$10=`/jog/frame reply).
    // Cleared on alarm, soft-reset, unexpected reset, job start, or disconnect.
    std::deque<ManualAckKind> m_manualAcks;
    // A manual motion (jog, frame, go-to, homing, or console motion) was sent
    // since the last status report, so m_lastStatusMajor == Idle may be stale
    // and home() must ask `?` before sending `$H`.
    bool m_motionPending = false;
    // A Home asked for while the controller was not known to be stopped. One
    // status report answers it, either way -- see home().
    bool m_homeWhenStopped = false;
    MachineStatus::Major m_lastStatusMajor = MachineStatus::Major::Idle;
    // The last WCO the controller reported (MPos - WPos). GRBL sends it only
    // every so often, not in every status report, so it has to be
    // remembered to turn a later MPos-only report into the WORK position --
    // the frame the compiled G-code itself commands (it emits G54).
    std::optional<geometry::PointUm> m_workOffset;
    // The Z half of the same offset, kept apart for the same reason the
    // parser keeps it apart: a 2-axis report carries no Z, and absent is
    // not zero.
    std::optional<units::Micron> m_workOffsetZ;

    // Flow control (§B.12): one entry per line sent but not yet
    // acknowledged by an ok/error -- GRBL acknowledges strictly in send
    // order, so popping the FRONT on each reply is always correct.
    struct PendingLine {
        QByteArray bytes;
        // grbl will deliberately SIT on this line: it is a dwell, a spindle
        // change or a `$` write, all of which it synchronises -- the planner
        // is drained and the machine brought to rest before the `ok`. So an
        // empty planner while one of these is outstanding is the controller
        // doing exactly what it was told, and must never be read as a stall
        // (noteStarvation()).
        bool synchronizing = false;
    };
    std::deque<PendingLine> m_forwardBuffer;
    int m_forwardBufferBytes = 0;
    // How many of m_forwardBuffer's entries are synchronizing. Counted
    // rather than searched for: it is read on every status report.
    int m_synchronizingLines = 0;
    // A chunk already pulled from the active job's stream but not yet
    // sent because it would overflow the window -- without this, a pull
    // that doesn't fit would be lost (IChunkSource has no "peek").
    std::optional<QByteArray> m_pendingChunk;
    // How much of m_pendingChunk has already gone out. Non-zero only between
    // a SHORT WRITE and the retry that finishes the line: a serial port whose
    // kernel buffer is full accepts part of a write and returns how much,
    // and that return used to be ignored -- the whole line was logged, pushed
    // into m_forwardBuffer and counted against the window, so from then on
    // grbl held a fragment of a command, the accounting was permanently off
    // by the missing bytes and the next ok retired a line that was never
    // fully sent.
    qsizetype m_pendingChunkOffset = 0;
    // Whether m_pendingChunk has already been evaluated by m_guard. Kept
    // separately from m_pendingChunkOffset so a 0-byte short write on the
    // first attempt still does not evaluate (and double-count modal state on)
    // the same line twice.
    bool m_pendingChunkEvaluated = false;
    // Whether m_pendingChunk is a line grbl will SYNCHRONISE on, decided by
    // the guard's interpretation when the line was first evaluated. Kept
    // because the evaluation happens exactly once per line (it is what the
    // interlock's dead reckoning is built from) and a short write makes the
    // write happen more than once.
    bool m_pendingChunkSynchronizing = false;
    // Re-enters pumpJobStream() after a short write. A timer rather than a
    // busy loop: the write was short because the kernel's TX buffer is full,
    // so the only thing that helps is giving it a moment to drain.
    QTimer m_writeRetryTimer;

    bool m_paused = false;
    std::shared_ptr<CompiledJob> m_activeJob;
    // Lines the controller has ANSWERED. Lines SENT are deliberately not
    // counted any more: progress was the only thing that ever read that
    // number, and it was the wrong one -- see emitJobProgress().
    int m_ackedChunks = 0;
    // How deep this board's planner is, learned as the most blocks it has
    // ever reported free (which is all of them, since it reports while idle
    // too). 0 until a report with a `Bf:` field arrives.
    int m_plannerDepth = 0;
    // THE BOARD'S OWN RX BUFFER SIZE, less one for the terminator, as read
    // from `$I`'s `[OPT:flags,blocks,rxBytes]`. 0 means it has not said, and
    // the dialect's conservative fallback is what streaming uses instead
    // (rxWindowBytes()). Reset per connection with everything else derived
    // from the byte stream.
    int m_rxBufferBytes = 0;
    std::optional<int> m_plannerBlocksFree;
    // Progress never walks backwards, however the backlog breathes.
    int m_reportedDone = 0;
    // The stream is out and fully answered, and the machine is still working
    // through the backlog its planner holds. A job is over when the MACHINE
    // comes to rest, not when the last `ok` arrives.
    bool m_draining = false;
    // $10's buffer-report bit has been asked for on this connection (or was
    // already set, or the board never said what $10 is). One attempt per
    // connection: a board that answers `error:` to it is not going to answer
    // differently the second time.
    bool m_bufferStateRequested = false;
    // Consecutive status reports showing a dry planner with the job
    // unfinished -- see kStarvationReports.
    int m_starvedReports = 0;
    // Consecutive reports showing a planner at or one block below its
    // ceiling while this end's own window is empty too -- see
    // kStutterReports.
    int m_stutterReports = 0;
    // `Bf:`'s SECOND field, as last reported. Telemetry only: the window
    // this streams against is the one counted at this end
    // (m_forwardBufferBytes against rxWindowBytes()), and a figure that can
    // be a whole poll old is not something to pace a stream with -- but it
    // is exactly what says whether a hold was a slow host or a saturated
    // cable.
    std::optional<int> m_rxBytesFree;
    // How many feed holds this session has forced on the stream's behalf.
    int m_starvationHolds = 0;
    // The line-rate sample window: when it opened, and the ack count it
    // opened at. Invalid while no job is streaming.
    QElapsedTimer m_lineRateElapsed;
    int m_lineRateAckMark = 0;
    double m_linesPerSecond = 0.0;
};

// Needed for BOOST_TEST's failure-message formatting (mirrors PointUm.hpp).
inline std::ostream& operator<<(std::ostream& os, GrblSession::HandshakeStage stage)
{
    switch (stage) {
        case GrblSession::HandshakeStage::Disconnected: return os << "Disconnected";
        case GrblSession::HandshakeStage::Connecting: return os << "Connecting";
        case GrblSession::HandshakeStage::Validated: return os << "Validated";
    }
    return os << "HandshakeStage(?)";
}
