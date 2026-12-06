#include "GrblSession.hpp"

#include "GrblCommandInterpreter.hpp"
#include "geometry/Units.hpp"

#include <QDebug>
#include <algorithm>
#include <cmath>

namespace {

// The connect path: soft-reset the board, poll "?" until it answers, let
// the startup chatter drain, wait for a state that may be queried, then
// read $I/$$.
constexpr int kStatusPollMs = 500;
// Past the handshake the cadence follows the machine's own state. Animation
// does not depend on these -- the virtual machine's window draws from the
// firmware's own motion trace, and the live monitor interpolates between
// reports -- so the rate only has to be as high as STATE changes need.
//
// FOUR HERTZ WHILE THE MACHINE WORKS, because one of those state changes is
// a planner that has run dry under a live beam, and that is a SAFETY reading
// whose latency is the hold's latency: two reports a second apart is two
// seconds of a stationary beam (noteStarvation()). The earlier worry was
// that `?` competes with the G-code going out, and it does not -- `?` is one
// byte on the realtime lane (87 us at 115200) and the ~50-byte report comes
// back on RX, which is full duplex and shares nothing with the TX of a job.
// The UI cost is just as small: statusChanged/positionChanged are per-report
// signals, so four a second is four queued events, and the live monitor gets
// four times the fidelity on a physical machine for free.
constexpr int kRunningPollMs = 250;
constexpr int kHoldPollMs = 2000;
constexpr int kIdlePollMs = 5000;
constexpr int kStartupDrainMs = 500;
// A machine mid-hold, running or homing will not answer a settings query;
// it is usually a second or two from settling, so wait rather than report
// a controller with no settings.
constexpr int kReadableStateWaitMs = 6000;
// The settings reply is slow to START on some boards (the first line can
// take seconds) and then arrives as a long burst. So: a generous wait for
// the first line, a short idle gap to detect the end of the burst, and a
// cap on the burst itself.
constexpr int kInfoFirstReplyMs = 10000;
constexpr int kInfoIdleMs = 500;
constexpr int kInfoMaxMs = 5000;
constexpr int kRecvBufferCapBytes = 8192;
// What a jog goes out at when the caller names no speed. Unchanged from
// when it was the only jog feed there was, so a caller that still asks for
// nothing gets exactly what it used to.
constexpr double kDefaultJogFeedMmPerMin = 1000.0;

// How long a line-rate sample covers (updateStreamRate()). One second: it is
// the figure an operator reads in a hold notice ("12 lines/s"), and averaging
// it over anything shorter would report the gaps between status reports
// rather than the rate the stream is running at.
constexpr int kLineRateWindowMs = 1000;

// The denominator job progress is reported against when the stream cannot
// count its own lines (IChunkSource::progressFraction -- a lazily compiled
// raster). A thousand steps is finer than any progress bar renders.
constexpr int kLazyProgressScale = 1000;
// A test fire is a dwell, and GRBL's G4 P is in SECONDS; a line rate is per
// second too, over a window measured in milliseconds (updateStreamRate()).
constexpr double kMsPerSecond = 1000.0;
// $10 -- grbl's status-report mask -- and its "Buffer State" bit, the one
// that puts `Bf:` in a report. Bit 0 is the position type and is deliberately
// never touched.
constexpr int kStatusReportMaskSetting = 10;
constexpr int kStatusReportBufferBit = 2;
// How long to wait before finishing a line the port only partly accepted.
// Short, because grbl is holding an incomplete command until it arrives, and
// a timer at all because the reason the write was short is that the kernel's
// TX buffer is full: retrying in the same pass would spin.
constexpr int kShortWriteRetryMs = 1;
// The most of a board's reported RX buffer this will ever stream against.
// A deeper window buys nothing (the serial line, not the buffer, is the
// bottleneck at 115200) and costs stop latency: every byte in front of a
// realtime `!` or 0x18 in the kernel's queue is a byte the operator's brake
// waits behind, and 512 of them is already ~44 ms at 115200 baud.
constexpr int kMaxRxWindowBytes = 512;

// "[VER:1.1h.20190825:]" -> "1.1h": GRBL appends the build date as a third
// dot-separated part.
QString versionFromBuildInfo(const QString& value)
{
    const QStringList parts = value.split(QLatin1Char('.'));
    if (parts.size() >= 3) return parts[0] + QLatin1Char('.') + parts[1];
    return value;
}

// QString::trimmed()'s whitespace set, on the bytes. Equivalent for UTF-8
// input because none of these can appear inside a multi-byte sequence --
// so trimming BEFORE decoding and after it give the same line.
constexpr bool isProtocolSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

QByteArrayView trimmedView(QByteArrayView bytes)
{
    qsizetype begin = 0;
    qsizetype end = bytes.size();
    while (begin < end && isProtocolSpace(bytes[begin])) ++begin;
    while (end > begin && isProtocolSpace(bytes[end - 1])) --end;
    return bytes.sliced(begin, end - begin);
}

// GrblStatusParser's own test for GrblLineKind::Ok, spelled on the bytes:
// a case-insensitive match against exactly "ok". Kept in step with it by
// test_grblsession's burst case, which asserts the fast path and the slow
// path account for a window identically.
constexpr bool isOkLine(QByteArrayView line)
{
    return line.size() == 2 && (line[0] == 'o' || line[0] == 'O')
        && (line[1] == 'k' || line[1] == 'K');
}

} // namespace

GrblSession::GrblSession(ITransport* transport, MachineProfile profile, GrblDialect dialect, QObject* parent)
    : IDeviceSession(parent)
    , m_transport(transport)
    , m_profile(std::move(profile))
    , m_dialect(std::move(dialect))
    , m_guard(std::make_unique<GrblCommandInterpreter>(m_dialect))
{
    // The guard's decisions reach the UI as safetyEvent(); its limits come
    // from the profile now and are refined as the controller's own
    // settings arrive (refreshSafetyEnvelope()).
    m_guard.setEventSink([this](const machine::safety::SafetyEvent& event) { emit safetyEvent(event); });
    refreshSafetyEnvelope();

    // One timer, two jobs: while Connecting it is the probe that finds the
    // machine, and once Validated it is the live status/position feed.
    // Stopping it at validation (the previous behaviour) meant the only
    // status report a connection ever produced was the one that validated
    // it, so the UI's position readout froze at the handshake and its
    // connection label stayed on "Validating…" forever.
    connect(&m_statusPollTimer, &QTimer::timeout, this, [this]() {
        if (m_stage != HandshakeStage::Disconnected) sendRealtime(QByteArrayLiteral("?"));
    });

    m_connectTimeoutTimer.setSingleShot(true);
    connect(&m_connectTimeoutTimer, &QTimer::timeout, this, &GrblSession::onConnectTimeout);

    m_ackTimeoutTimer.setSingleShot(true);
    connect(&m_ackTimeoutTimer, &QTimer::timeout, this, &GrblSession::onAckTimeout);

    m_infoDelayTimer.setSingleShot(true);
    connect(&m_infoDelayTimer, &QTimer::timeout, this, &GrblSession::tryStartInfoRead);

    m_infoIdleTimer.setSingleShot(true);
    connect(&m_infoIdleTimer, &QTimer::timeout, this, &GrblSession::finishInfoRead);

    m_writeRetryTimer.setSingleShot(true);
    connect(&m_writeRetryTimer, &QTimer::timeout, this, &GrblSession::pumpJobStream);

    if (!m_transport) return;
    connect(m_transport, &ITransport::bytesReceived, this, &GrblSession::onBytesReceived);
    connect(m_transport, &ITransport::disconnected, this, [this](const QString& reason) {
        const bool wasConnected = m_stage != HandshakeStage::Disconnected;
        const bool hadJob = m_activeJob != nullptr;
        m_statusPollTimer.stop();
        m_connectTimeoutTimer.stop();
        m_infoDelayTimer.stop();
        m_infoIdleTimer.stop();
        resetProtocolState();
        setStage(HandshakeStage::Disconnected);
        // A job in flight has to be REPORTED over, not merely forgotten.
        // resetProtocolState() above only drops m_activeJob, and the
        // lifecycle leaves Running solely on jobFinished -- so a yanked
        // cable used to leave the Job panel on "Running" for good, with
        // Pause/Stop enabled and nothing to act on. onUnexpectedReset()
        // (the board-rebooted path) always did this; the two now agree.
        //
        // Emitted AFTER the stage drop on purpose: jobFinished reaches
        // Spooler::onJobFinished(), which clears the run it records, and
        // anything that submits next has to see a session that is already
        // gone.
        if (hadJob) emit jobFinished(JobOutcome::Faulted);
        // disconnectDevice() closes the transport itself, and that close
        // arrives back here -- reporting the user's own Disconnect as a
        // device error put a spurious failure on screen every time.
        if (wasConnected && !m_disconnecting) emit deviceError({reason, false, hadJob});
    });
    connect(m_transport, &ITransport::transportError, this, [this](const QString& message) {
        // NOT marked fatal: a transport error does not end the job by
        // itself -- the stream keeps flowing and it is the disconnected()
        // handler above that reports an outcome if the link really went
        // away. Faulting the lifecycle here would make the panel lie in
        // the other direction, claiming a job over while it still runs.
        emit deviceError({message, false});
    });
}

ControllerCapabilities GrblSession::capabilities() const
{
    ControllerCapabilities caps;
    caps.delivery = ControllerCapabilities::Delivery::Streamed;
    caps.nativeArcs = m_dialect.supportsG2G3;
    caps.adjustablePower = true;
    caps.dynamicPowerMode = m_dialect.supportsM4Dynamic;
    caps.constantPowerMode = true;
    caps.perSegmentPower = true;
    caps.homing = true;
    caps.physicalHoming = true;
    caps.pauseResume = true;
    caps.pauseIsLossless = true;        // '!'/'~' realtime feed hold/resume -- §B.12
    caps.stopPreservesPosition = false; // 0x18 soft reset does NOT -- §B.12
    caps.realtimeOverrides = m_dialect.supportsRealtimeOverrides;
    caps.positionReporting = true;
    caps.statusPolling = true;
    caps.alarmReporting = true;
    caps.framing = true;

    // Refined by detection, not assumed (§D.2) -- only once the settings
    // handshake has actually produced an answer for these.
    if (const auto soft = m_settings.softLimitsEnabled()) caps.softLimits = *soft;
    // $22 governs BOTH: `homing` is "the controller accepts $H" and
    // `physicalHoming` is "there are switches to home against", and with
    // homing disabled neither is true. physicalHoming used to stay
    // hardcoded true, so JobValidator warned "machine has not been homed"
    // even on a machine that cannot home at all -- a warning with no action
    // behind it, on every job.
    if (const auto homing = m_settings.homingEnabled()) {
        caps.homing = *homing;
        caps.physicalHoming = *homing;
    } else if (const auto it = m_profile.firmwareValues.constFind(22);
               it != m_profile.firmwareValues.constEnd()) {
        const bool homing = it.value() != 0.0;
        caps.homing = homing;
        caps.physicalHoming = homing;
    }
    return caps;
}

void GrblSession::setStage(HandshakeStage stage)
{
    if (m_stage == stage) return;
    m_stage = stage;
    emit connectionStateChanged(connectionState());
}

// Everything derived from the byte stream. A reconnect that kept any of it
// read the next board's first line glued to the previous one's leftovers.
void GrblSession::resetProtocolState()
{
    m_recvBuffer.clear();
    m_collectingInfo = false;
    m_infoAcksPending = 0;
    m_manualAcks.clear();
    m_motionPending = false;
    m_homeWhenStopped = false;
    m_readableStateWait.invalidate();
    m_lastStatusMajor = MachineStatus::Major::Idle;
    m_workOffset.reset();
    m_workOffsetZ.reset();
    m_ackTimeoutTimer.stop();
    m_forwardBuffer.clear();
    m_forwardBufferBytes = 0;
    m_synchronizingLines = 0;
    m_pendingChunk.reset();
    m_pendingChunkOffset = 0;
    m_pendingChunkEvaluated = false;
    m_pendingChunkSynchronizing = false;
    m_writeRetryTimer.stop();
    m_activeJob.reset();
    m_paused = false;
    m_ackedChunks = 0;
    m_reportedDone = 0;
    m_draining = false;
    m_plannerBlocksFree.reset();
    m_plannerDepth = 0;
    m_rxBufferBytes = 0;
    m_rxBytesFree.reset();
    m_starvedReports = 0;
    m_stutterReports = 0;
    m_starvationHolds = 0;
    m_lineRateElapsed.invalidate();
    m_lineRateAckMark = 0;
    m_linesPerSecond = 0.0;
    m_bufferStateRequested = false;
    // Nothing the guard dead-reckoned survives a reconnect either: the next
    // board to answer may be anywhere, with any modal state.
    m_guard.noteReset();
}

void GrblSession::connectDevice()
{
    if (!m_transport) return;
    if (m_stage != HandshakeStage::Disconnected && m_transport->isOpen()) return;

    if (!m_transport->isOpen() && !m_transport->open(m_profile.transport)) {
        emit deviceError({QStringLiteral("Failed to open transport"), false});
        return;
    }

    resetProtocolState();
    m_welcomeSeen = false;
    m_firmwareName.clear();
    m_firmwareVersion.clear();
    m_buildInfo.clear();
    m_buildOptions.clear();
    m_settings.raw.clear();
    refreshSafetyEnvelope(); // the profile alone, until this board reports its own

    setStage(HandshakeStage::Connecting);
    // Soft reset first (LaserGRBL's "Reset Grbl On Connect", on by
    // default): it puts the board in a known state and makes it re-emit
    // the welcome banner, which is the only line carrying the firmware
    // name and which a still-running board would otherwise never repeat.
    sendRealtime(QByteArray(1, static_cast<char>(0x18)));
    sendRealtime(QByteArrayLiteral("?"));
    m_statusPollTimer.start(kStatusPollMs);
    if (m_connectTimeoutMs > 0) m_connectTimeoutTimer.start(m_connectTimeoutMs);
}

void GrblSession::disconnectDevice()
{
    m_disconnecting = true;
    // Closing the port does not stop the machine: what GRBL has already
    // accepted (up to the 127-byte window plus its 16 planner blocks) keeps
    // executing after the app has let go, with the laser still commanded
    // on. So a job in flight is halted ON THE WIRE first -- and this path
    // is reachable from more than the Disconnect button:
    // MachineController::setProfile() disconnects, so picking a different
    // machine in the combo mid-run arrives here too.
    const bool hadJob = m_activeJob != nullptr;
    if (hadJob) haltStream();
    m_statusPollTimer.stop();
    m_connectTimeoutTimer.stop();
    m_infoDelayTimer.stop();
    m_infoIdleTimer.stop();
    resetProtocolState();
    // Before close() and before jobFinished(): the close arrives back in
    // the disconnected() handler, and jobFinished() clears what Spooler
    // records -- neither may find a session that still looks Validated.
    setStage(HandshakeStage::Disconnected);
    if (m_transport && m_transport->isOpen())
        m_transport->close();
    if (hadJob) emit jobFinished(JobOutcome::Aborted);
    m_disconnecting = false;
}

void GrblSession::onConnectTimeout()
{
    if (m_stage != HandshakeStage::Connecting) return;
    qDebug() << "[GRBL] no status report within" << m_connectTimeoutMs << "ms -- giving up";
    disconnectDevice();
    emit deviceError({QStringLiteral("No response from a GRBL controller on this port"), false});
}

// A welcome arriving on an established connection means the board rebooted
// under us: the flow-control window it was tracking no longer exists.
void GrblSession::onUnexpectedReset()
{
    m_guard.noteReset(); // the board's modal state and position are gone with it
    m_forwardBuffer.clear();
    m_forwardBufferBytes = 0;
    m_synchronizingLines = 0;
    m_pendingChunk.reset();
    m_pendingChunkOffset = 0;
    m_pendingChunkEvaluated = false;
    m_pendingChunkSynchronizing = false;
    m_writeRetryTimer.stop();
    m_manualAcks.clear();
    m_motionPending = false;
    m_homeWhenStopped = false;
    m_paused = false;
    m_starvedReports = 0;
    m_stutterReports = 0;
    emit controllerReset();
    if (m_activeJob) {
        finishActiveJob(JobOutcome::Faulted);
        emit deviceError({QStringLiteral("Controller reset while a job was running"), false, true});
    }
}

ConnectionState GrblSession::connectionState() const
{
    if (m_stage == HandshakeStage::Disconnected) return ConnectionState::Disconnected;
    if (m_stage == HandshakeStage::Validated) return ConnectionState::Ready;
    return ConnectionState::Validating;
}

FirmwareInfo GrblSession::firmware() const
{
    FirmwareInfo info;
    info.name = m_firmwareName;
    info.version = m_firmwareVersion;
    info.buildInfo = m_buildInfo;
    info.options = m_buildOptions;
    info.validated = m_stage == HandshakeStage::Validated;
    return info;
}

// A controller only answers a settings query from a settled state. Mid
// hold, run, jog or homing it will not, so wait for it to settle rather
// than conclude the controller has no settings to report.
bool GrblSession::stateAllowsSettingsQuery() const
{
    return m_lastStatusMajor == MachineStatus::Major::Idle
        || m_lastStatusMajor == MachineStatus::Major::Alarm;
}

void GrblSession::tryStartInfoRead()
{
    if (!m_transport || m_stage != HandshakeStage::Validated) return;

    if (!stateAllowsSettingsQuery()) {
        if (m_readableStateWait.isValid() && m_readableStateWait.elapsed() >= kReadableStateWaitMs) {
            qDebug() << "[GRBL] machine never settled -- skipping the settings read";
            finishInfoRead();
            return;
        }
        if (!m_readableStateWait.isValid()) m_readableStateWait.start();
        m_infoDelayTimer.start(kStatusPollMs); // the status poll keeps watching for it to settle
        return;
    }

    startInfoRead();
}

// Asks for the firmware banner and the settings table. Both are plain
// queries, not a ladder: nothing here gates the connection, and a
// controller that answers neither simply leaves firmware()/settings() as
// sparse as it left them.
void GrblSession::startInfoRead()
{
    const QByteArray eol = lineEndingBytes(m_dialect.lineEnding);
    if (writeCommand(QByteArrayLiteral("$I") + eol) >= 0)
        m_manualAcks.push_back(ManualAckKind::Info);
    if (writeCommand(QByteArrayLiteral("$$") + eol) >= 0)
        m_manualAcks.push_back(ManualAckKind::Info);
    qDebug() << "[GRBL] >> $I, $$";
    m_collectingInfo = true;
    m_infoAcksPending = 2; // $I and $$
    m_infoElapsed.start(); // kInfoMaxMs is measured from here
    m_infoIdleTimer.start(kInfoFirstReplyMs);
}

void GrblSession::finishInfoRead()
{
    qDebug() << "[GRBL] info read finished --" << m_settings.raw.size() << "settings";
    m_infoIdleTimer.stop();
    m_infoDelayTimer.stop();
    m_collectingInfo = false;
    m_infoAcksPending = 0;
    // A silent board whose info read timed out without answering `$I`/`$$`
    // must not leave stale Info entries ahead of a later `$H` in m_manualAcks.
    m_manualAcks.erase(
        std::remove(m_manualAcks.begin(), m_manualAcks.end(), ManualAckKind::Info),
        m_manualAcks.end());
    // Needs $10, which the dump above is where it comes from.
    requestBufferStateReports();
    emit infoReadFinished();
}

// `Bf:` IS THE ONE HONEST NUMBER IN THE PROTOCOL: how much of what the
// controller has already ANSWERED it has not executed yet. Progress is
// estimated from it (emitJobProgress()) and stream starvation is detected
// with it (noteStarvation()); without it the first degrades to counting
// acknowledgements and the second is simply not possible. grbl 1.1 ships
// with $10=1 -- position only -- so on a stock board neither works until
// somebody asks for the field.
//
// WRITING TO THE OPERATOR'S BOARD IS NORMALLY REFUSED HERE, and for good
// reason: an earlier build of this application wrote a work offset on
// connect and shifted every job on the machine
// (MachineController::clearControllerWorkOffset() exists to undo it). $10 is
// the exception on its own terms -- it changes what the controller SAYS, not
// what it does: no geometry, no motion, no offset, nothing a job can inherit.
// The alternative is a laser that cannot tell a stalled stream from a slow
// one, which is the condition this is for.
//
// Three guards, for honesty rather than caution: the existing value is
// read first and only OR-ed into, so no other report field is turned off;
// it is attempted once per connection, because a board that answers
// `error:` will answer the same next time; and it is skipped entirely when
// $10 never arrived, since OR-ing into a value nobody stated would be
// guessing at the rest of the mask. It also goes in the console, as a Sent
// line plus a reason, because a write to the machine the operator did not
// ask for has to be visible somewhere.
void GrblSession::requestBufferStateReports()
{
    if (m_bufferStateRequested || m_activeJob || !m_dialect.settingsViaDollar) return;

    const std::optional<double> mask = m_settings.statusReportMask();
    if (!mask) return; // $10 unread: nothing to extend, and nothing to guess
    m_bufferStateRequested = true;

    const int current = static_cast<int>(*mask);
    if (current & kStatusReportBufferBit) return; // already reporting it

    reportProtocolLine(DeviceConsoleMessageKind::Info,
        tr("Asking the controller to report its planner buffer ($10 bit 1): it is what "
           "job progress and stall detection are read from."));
    if (writeCommand(QStringLiteral("$10=%1").arg(current | kStatusReportBufferBit).toUtf8()
                     + lineEndingBytes(m_dialect.lineEnding)) >= 0) {
        // Tracked as its own kind, not as a nameless Other: its `ok` is what
        // says the field is now being reported, and noteManualAck() turns
        // that into an immediate `?`. Without one, the first report carrying
        // `Bf:` was whatever the idle cadence produced -- up to 5 s away
        // (kIdlePollMs) -- so a job started inside that window ran with
        // m_plannerDepth still 0, which is "this board cannot report its
        // planner": no stall detection, and progress counting acks.
        m_manualAcks.push_back(ManualAckKind::StatusMaskWrite);
    }
}

// ONE COMPACTION PER CHUNK, NOT ONE PER LINE, AND NO QString FOR AN `ok`.
//
// A raster's reply stream is `ok\r\n` a few hundred times a second, and this
// loop used to do two allocating things to each of them: left() to copy the
// line out and remove(0, n) to drop it -- a memmove of the whole remaining
// buffer, per line -- then QString::fromUtf8() to transcode two ASCII
// characters into UTF-16 so that GrblStatusParser could compare them against
// "ok". All three are on the DEVICE thread, inside grbl's flow control: the
// next G-code line does not leave the port until this returns.
//
// So an index walks the buffer instead and the compaction happens once, at
// the end -- and the common case, a chunk that ends on a newline, retires to
// a clear() with nothing to move at all.
//
// The views handed to handleResponseLine() point INTO m_recvBuffer and must
// stay valid across it. They do: the one thing that writes to the buffer
// mid-flight is resetProtocolState(), which hangs off the transport's own
// disconnected() signal, and no reply can raise that synchronously (every
// transport this backend has queues its writes). The bounds are still
// re-read each iteration rather than cached in a pointer, so a future
// caller that breaks that invariant cannot read past the end.
void GrblSession::onBytesReceived(const QByteArray& data)
{
    m_recvBuffer += data;

    qsizetype start = 0;
    while (start < m_recvBuffer.size()) {
        const qsizetype newlineIdx = m_recvBuffer.indexOf('\n', start);
        if (newlineIdx < 0) break;
        const QByteArrayView line = trimmedView(
            QByteArrayView(m_recvBuffer.constData() + start, newlineIdx - start));
        start = newlineIdx + 1;
        if (!line.isEmpty()) handleResponseLine(line);
    }

    if (start >= m_recvBuffer.size()) m_recvBuffer.clear();
    else if (start > 0) m_recvBuffer.remove(0, start);
    // A wrong baud rate produces bytes that never contain '\n'; without a
    // cap the buffer just grows.
    if (m_recvBuffer.size() > kRecvBufferCapBytes) m_recvBuffer.clear();
}

// THE 99% OF A RASTER'S REPLIES. Mid-job a bare `ok` means exactly one
// thing -- the window may advance -- and the full path spends a QString, a
// GrblStatusParser::parseLine() and a protocolLine signal arriving at that
// same conclusion. The console still gets every line (as bytes), because
// that is what an operator scrolls back through; what it does not get is a
// queued event per pixel.
//
// Outside a job the slow path is taken even for `ok`: there it closes an
// $I/$$/$10=/jog/`$H` (noteManualAck/noteInfoAck) and MachineEditScreen's
// $-write handshake is listening on protocolLine for it.
void GrblSession::handleResponseLine(QByteArrayView line)
{
    if (m_activeJob && isOkLine(line)) {
        reportProtocolBytes(DeviceConsoleMessageKind::Response, line, /*emitSignal=*/false);
        popForwardBufferFront();
        return;
    }
    handleLine(QString::fromUtf8(line));
}

// Each line of the answer pushes the end of the info read further out, up
// to the hard cap -- the settings table arrives as a long burst and must
// not be cut off part way. Called ONLY for lines that really belong to the
// answer: a status report or the unsolicited [MSG:] chatter an ESP32 board
// emits used to collapse the generous first-reply window to the short idle
// gap, ending the read before $$ had said anything.
void GrblSession::extendInfoRead()
{
    if (!m_collectingInfo) return;
    if (m_infoElapsed.isValid() && m_infoElapsed.elapsed() >= kInfoMaxMs) {
        finishInfoRead();
        return;
    }
    m_infoIdleTimer.start(kInfoIdleMs);
}

// $I and $$ each close with exactly one ok/error, so counting how many are
// still open -- never WHICH one an ack belongs to, the assumption that
// broke the old handshake -- is enough to tell that a controller which
// answered "error:" to both has nothing more coming, instead of waiting
// out the whole 10s first-reply window. Only drops to the idle gap: a dump
// still in flight re-extends it on every line, so this cannot truncate one.
void GrblSession::noteInfoAck()
{
    if (!m_collectingInfo || m_activeJob) return;
    if (m_infoAcksPending > 0) --m_infoAcksPending;
    if (m_infoAcksPending == 0) extendInfoRead();
}

// `$H` is the one command that BLOCKS grbl: it runs the whole cycle before
// reading another line, so the `ok` that comes back is the cycle's own
// completion -- the only account of it that does not depend on a poll
// landing inside the cycle. The status word says "Home" only WHILE it runs,
// and a short cycle (a small bed, or the simulator's) finishes between two
// one-second polls, after which nothing had ever told the application the
// machine was homed.
//
// Non-job lines are tracked in FIFO order (m_manualAcks) so an `ok` from an
// earlier `$I`/`$$`/`$10=`/jog/frame never gets mistaken for `$H`'s own
// completion. An alarm, reset, stop or job start clears the whole queue, so
// an aborted cycle can never be reported finished by a later unrelated `ok`.
void GrblSession::noteManualAck(bool ok)
{
    if (m_activeJob || m_manualAcks.empty()) return;
    const ManualAckKind kind = m_manualAcks.front();
    m_manualAcks.pop_front();
    if (ok && kind == ManualAckKind::FullHome) {
        emit homingFinished();
        // Ask for the post-homing Idle status and MPos right away rather than
        // waiting out a full poll interval (which also clears any Alarm state
        // that `$H` just recovered from).
        sendRealtime(QByteArrayLiteral("?"));
    }
    if (ok && kind == ManualAckKind::StatusMaskWrite) {
        // The write took, so the mirror has to agree with the board -- a
        // Firmware tab reading $10 from here would otherwise show the value
        // from before our own write, and requestBufferStateReports() would
        // read its own stale number if it ever ran twice.
        if (const auto mask = m_settings.statusReportMask()) {
            const int updated = static_cast<int>(*mask) | kStatusReportBufferBit;
            m_settings.set(kStatusReportMaskSetting, updated);
            m_settings.setText(kStatusReportMaskSetting, QString::number(updated));
            emit controllerSettingsChanged();
        }
        // And ask for a report NOW: this is the first one that can carry
        // `Bf:`, and everything that reads the planner (progress, stall
        // detection) is dark until it arrives.
        sendRealtime(QByteArrayLiteral("?"));
    }
}

bool GrblSession::hasPendingHome() const
{
    return std::find(m_manualAcks.begin(), m_manualAcks.end(), ManualAckKind::FullHome)
        != m_manualAcks.end();
}

bool GrblSession::plannerEmpty() const
{
    return !m_plannerBlocksFree || m_plannerDepth <= 0
        || *m_plannerBlocksFree >= m_plannerDepth;
}

void GrblSession::handleLine(const QString& line)
{
    const GrblParsedLine parsed = GrblStatusParser::parseLine(line);
    reportProtocolLine(
        parsed.kind == GrblLineKind::Alarm || parsed.kind == GrblLineKind::Error
            ? DeviceConsoleMessageKind::Error
            : DeviceConsoleMessageKind::Response,
        line);
    // Not while a job is streaming: this is a blocking write to stderr on
    // the same stack that has yet to hand grbl its next line, and a raster
    // retires hundreds of lines a second. The console log has every line
    // either way -- what this adds is the parse and the stage, which is
    // what a handshake, not a raster, needs to be debugged.
    if (!m_activeJob)
        qDebug() << "[GRBL] <<" << line << "kind=" << static_cast<int>(parsed.kind)
                 << "stage=" << static_cast<int>(m_stage);

    switch (parsed.kind) {
        case GrblLineKind::Setting:
            // Recorded whenever it shows up, in any state: the dump is
            // long, arrives in its own time, and a board may volunteer a
            // setting line outside any read we asked for.
            if (parsed.hasNumericSettingValue)
                m_settings.set(parsed.settingNumber, parsed.settingValue);
            m_settings.setText(parsed.settingNumber, parsed.settingText);
            refreshSafetyEnvelope(); // $30/$32/$110/$111/$130/$131 tighten the guard as they arrive
            // The same numbers JobValidator judges a plan against, so whoever
            // holds a plan has to be told they moved -- including for a write
            // the operator made from the Firmware tab, long after the
            // connect-time dump.
            emit controllerSettingsChanged();
            // A $10 that lands OUTSIDE a read -- volunteered by the board, or
            // from a dump that outlived its window (kInfoMaxMs) -- is the
            // second and last chance to ask for `Bf:`. Deliberately not while
            // the read is still collecting: the write would earn an `ok` of
            // its own in the middle of $$'s replies, and an `ok` that closes
            // the wrong command is what broke the old handshake.
            if (!m_collectingInfo && parsed.settingNumber == kStatusReportMaskSetting)
                requestBufferStateReports();
            extendInfoRead();
            return;
        case GrblLineKind::Welcome: {
            const QStringList parts = line.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() >= 2) {
                m_firmwareName = parts[0];
                m_firmwareVersion = parts[1];
            }
            m_welcomeSeen = true;
            if (m_stage == HandshakeStage::Validated) onUnexpectedReset();
            return;
        }
        case GrblLineKind::BuildInfo:
            // $I's answer. Every other bracket line -- [HLP:, [GC:, and
            // the [MSG:...] chatter an ESP32 board emits on its own -- is
            // informational and deliberately changes no state.
            if (parsed.buildInfoKey.compare(QStringLiteral("VER"), Qt::CaseInsensitive) == 0) {
                m_buildInfo = parsed.buildInfoValue;
                // Fallback for a board that never repeated its banner.
                if (!m_welcomeSeen && m_firmwareVersion.isEmpty()) {
                    m_firmwareName = QStringLiteral("Grbl");
                    m_firmwareVersion = versionFromBuildInfo(parsed.buildInfoValue);
                }
                extendInfoRead();
            } else if (parsed.buildInfoKey.compare(QStringLiteral("OPT"), Qt::CaseInsensitive) == 0) {
                m_buildOptions = parsed.buildInfoValue;
                // THE ONE PLACE A BOARD STATES ITS OWN BUFFERS. Until this
                // was read, the dialect table's guess WAS the window --
                // which meant every board in a family streamed against one
                // number, and for grblHAL that number (255) overflows an
                // iMXRT/STM32 port built with a 128-byte RX buffer. An
                // overflowed GRBL RX buffer drops characters, so the line
                // grbl executes is not the line that was sent.
                const GrblBuildOptions opt =
                    GrblStatusParser::parseBuildOptions(parsed.buildInfoValue);
                if (opt.plannerBlocks) {
                    // Only ever upwards, the same way a `Bf:` report
                    // establishes it: an idle board reports its whole planner
                    // free, and whichever source saw more was right.
                    m_plannerDepth = std::max(m_plannerDepth, *opt.plannerBlocks);
                }
                if (opt.rxBufferBytes) {
                    // One byte back for the terminator grbl counts, and
                    // capped: see kMaxRxWindowBytes for why a 1 KB buffer is
                    // not streamed against in full.
                    m_rxBufferBytes = std::min(*opt.rxBufferBytes - 1, kMaxRxWindowBytes);
                    reportProtocolLine(DeviceConsoleMessageKind::Info,
                        tr("Controller reports a %1-byte serial buffer and %2 planner blocks; "
                           "streaming against a %3-byte window.")
                            .arg(*opt.rxBufferBytes)
                            .arg(opt.plannerBlocks ? *opt.plannerBlocks : m_plannerDepth)
                            .arg(m_rxBufferBytes));
                }
                extendInfoRead();
            }
            return;
        case GrblLineKind::Status: {
            m_lastStatusMajor = parsed.status.major;
            m_motionPending = false;
            rearmStatusPoll();
            if (parsed.hasWorkOffset) {
                m_workOffset = parsed.workOffset;
                m_workOffsetZ = parsed.workOffsetZ;
            }
            if (parsed.hasBufferState) {
                m_plannerBlocksFree = parsed.plannerBlocksFree;
                // An idle controller reports its whole planner free, so the
                // deepest figure ever seen IS the depth -- no $398 query, and
                // correct on a grbl 1.1 board that has no such setting.
                m_plannerDepth = std::max(m_plannerDepth, parsed.plannerBlocksFree);
                // `Bf:`'s second field, when the board sends one: the board's
                // own account of the figure this end can only estimate by
                // counting characters. Diagnosis only -- see m_rxBytesFree.
                m_rxBytesFree = parsed.rxBufferBytesFree;
            }
            feedGuardFromStatus(parsed);
            resolveDeferredHoming(parsed);
            emitJobProgress();
            updateStreamRate(); // before the hold below, which quotes it
            noteStarvation(parsed);
            // A controller that reports motion is answering. GRBL defers the
            // `ok` of a synchronized line (M5, M3) until the planner drains,
            // so the last line of ANY job longer than the ack timeout went
            // unacknowledged for the whole run -- and the watchdog soft-reset
            // a machine that was cutting perfectly, mid-job, into ALARM:3.
            if (m_activeJob && (parsed.status.major == MachineStatus::Major::Busy
                                || parsed.status.major == MachineStatus::Major::Hold))
                restartAckWatchdog();
            if (m_stage == HandshakeStage::Connecting) {
                // The machine answered: that is the connection. Reading
                // what it is comes next, after its startup messages have
                // had time to finish.
                setStage(HandshakeStage::Validated);
                m_connectTimeoutTimer.stop();
                m_infoDelayTimer.start(kStartupDrainMs);
            }
            // After the stage change, so an observer reading
            // connectionState() from here sees Ready, not Validating.
            emit statusChanged(parsed.status);
            // First resolve GRBL's MPos/WPos/WCO variants to the coordinate
            // frame its G-code consumes, then invert the SAME profile mapping
            // used by compile/frame/jog. Without the second step a BottomLeft
            // profile displayed native Y increasing while the canvas's Y
            // decreased, even though both values were called "work".
            // NOT while the controller is homing. The homing cycle zeroes
            // its own machine position at the start of EVERY pass
            // (grblHAL's limits_set_target_pos) and then travels away from
            // that zero, so MPos mid-cycle is a distance into the search,
            // not a place on the bed: the head marker walked off the far
            // side of the canvas and a job placed "from the current
            // position" in that window would have been placed from a
            // coordinate the head was never at. The Idle report that ends
            // the cycle carries the real one.
            if (!isHomingStatus(parsed.status)) {
                if (const auto device = reportedDevicePosition(parsed)) {
                    const machine::MachineView view = makeMachineView(m_profile.hardware, m_profile.user);
                    emit positionChanged(view.toWork(*device));
                }
                if (const auto z = reportedDeviceZ(parsed))
                    emit zPositionChanged(*z);
            }
            // The whole stream is answered and the machine has come to rest:
            // NOW the job is done. An empty planner is the stronger test and
            // is used when the board reports one, because a status poll can
            // catch a just-filled planner before the cycle starts and read
            // Idle for an instant.
            if (m_draining && parsed.status.major == MachineStatus::Major::Idle
                && (!parsed.hasBufferState || parsed.plannerBlocksFree >= m_plannerDepth))
                finishActiveJob(JobOutcome::Completed);
            return;
        }
        case GrblLineKind::Alarm:
            // An alarm LATCHES grbl: from here it answers error:9 to every
            // further line. The old code emitted the error and returned,
            // leaving m_activeJob, the window and the pump untouched -- and
            // the Error branch below pops the window, which PUMPS MORE. So
            // the whole remaining job drained against an alarmed
            // controller and, once the stream ran dry, pumpJobStream()
            // reached finishActiveJob(Completed): a hit limit switch or an
            // opened door was reported to the operator as a job that
            // finished normally. The job is over at the first alarm.
            m_guard.noteAlarm(true); // every later motion is refused until $X/$H
            // A homing cycle that alarmed (ALARM:8/9 -- a switch that never
            // closed) left the position UNKNOWN, which is the opposite of
            // homed; clear all pending manual acks and any deferred home.
            m_manualAcks.clear();
            m_motionPending = false;
            m_homeWhenStopped = false;
            if (m_activeJob) {
                haltStream();
                finishActiveJob(JobOutcome::Faulted);
            }
            emit deviceError({QStringLiteral("GRBL alarm %1").arg(parsed.errorCode), true, true});
            return;
        case GrblLineKind::Ok:
            // "ok" is the job stream's acknowledgement and nothing else --
            // see the HandshakeStage comment for what assuming otherwise
            // cost. The homing ack is the one exception the protocol itself
            // makes, and only because `$H` answers nothing until the cycle
            // is over: see noteManualAck().
            if (m_activeJob) popForwardBufferFront();
            else noteManualAck(true);
            noteInfoAck();
            return;
        case GrblLineKind::Error:
            // An "error:" answer to $I or $$ means that controller does
            // not support the query, which is not a failure of anything --
            // only a job in flight cares.
            //
            // Mid-job it means grbl PURGED that line: the geometry it
            // carried is simply not cut while every later line still runs,
            // so the part comes out silently wrong, and after error:2/
            // error:33 the modal F/S state is no longer what the rest of
            // the job assumes. error:22 (undefined feed rate -- what an F0
            // job produces) rejects EVERY line, and the old code still
            // reported Completed.
            //
            // Halting is deliberately stricter than the two senders this
            // backend was modelled on: LaserGRBL counts errors and keeps
            // streaming (GrblCore.ManageStandardBlockingAlarm blocks only
            // on ALARM), and MeerK40t logs the error and resumes. For a
            // laser the conservative reading wins -- a job that lost a line
            // is not a job that succeeded, and stopping costs material
            // where continuing can cost the part plus a wrong "Completed".
            if (m_activeJob) {
                haltStream();
                finishActiveJob(JobOutcome::Faulted);
                emit deviceError(
                    {QStringLiteral("GRBL error %1 -- job stopped").arg(parsed.errorCode), false, true});
                return;
            }
            noteInfoAck();
            noteManualAck(false);
            return;
        case GrblLineKind::Unknown:
            return;
    }
}

// MPos, WPos and WCO are related by WPos = MPos - WCO. Which of them a
// report carries depends on $10 (and on the firmware generation: 0.9 sent
// both), so this first resolves the controller coordinate frame. It is still
// DEVICE-oriented; handleLine() applies MachineView::toWork() afterwards.
std::optional<geometry::PointUm> GrblSession::reportedDevicePosition(const GrblParsedLine& parsed) const
{
    if (parsed.hasWorkPosition) return parsed.workPosition;
    if (!parsed.hasMachinePosition) return std::nullopt;
    if (m_workOffset) {
        return geometry::PointUm{parsed.machinePosition.x - m_workOffset->x,
                                 parsed.machinePosition.y - m_workOffset->y};
    }
    return parsed.machinePosition;
}

// Same resolution, for the axis no MachineView describes: there is nothing
// to invert, so what the operator sees is the controller's own Z in its own
// work frame.
std::optional<units::Micron> GrblSession::reportedDeviceZ(const GrblParsedLine& parsed) const
{
    if (parsed.hasWorkPosition) return parsed.workZ;
    if (!parsed.hasMachinePosition || !parsed.machineZ) return std::nullopt;
    if (m_workOffsetZ) return *parsed.machineZ - *m_workOffsetZ;
    return parsed.machineZ;
}

// The realtime bytes an operator can actually type. Deliberately NOT the
// whole set: the overrides (0x90-0x9E) and door/jog-cancel (0x84/0x85) have
// no printable spelling, and 0x18 (soft reset) is the Machine panel's own
// verb rather than something to be typed by accident into a console.
bool GrblSession::isRealtimeCommandChar(QChar c)
{
    return c == QLatin1Char('?')   // status report
        || c == QLatin1Char('!')   // feed hold
        || c == QLatin1Char('~');  // cycle start / resume
}

void GrblSession::sendRealtime(const QByteArray& byte)
{
    // Never refused -- hold, resume and reset ARE the operator's brake --
    // but the guard has to know a reset happened and a jog was cancelled.
    m_guard.noteRealtime(byte);
    if (m_transport) m_transport->writeRealtime(byte);
}

// Every caller of this is a SINGLE command the controller is expected to
// answer: the `$I`/`$$` handshake, a `$n=` write, a jog, a framing move, a
// console line. They are request/response with a watchdog on the other side,
// so each one is flushed on its own -- a transport only queues what it is
// given (ITransport::write()), and a command still sitting in that queue
// when the watchdog expires reads as "the machine did not answer".
//
// A job's lines are the one thing that does NOT come through here; see
// pumpJobStream() for why, and for what it does instead.
qint64 GrblSession::writeCommand(const QByteArray& command)
{
    if (!m_transport) return -1;
    const qint64 written = m_transport->write(command);
    if (written >= 0) {
        // The protocol lane only while no job streams -- the same gate
        // DeviceLink applies, stated here so the QString is not built
        // either. The console gets the bytes in both cases.
        reportProtocolBytes(DeviceConsoleMessageKind::Sent, trimmedView(command),
                            /*emitSignal=*/m_activeJob == nullptr);
        m_transport->flush();
    }
    return written;
}

void GrblSession::rearmStatusPoll()
{
    if (m_stage == HandshakeStage::Disconnected) {
        m_statusPollTimer.stop();
        return;
    }
    // The handshake keeps its own cadence: until the board has answered once,
    // the poll IS the connection attempt.
    if (m_stage != HandshakeStage::Validated) {
        m_statusPollTimer.start(kStatusPollMs);
        return;
    }

    switch (m_lastStatusMajor) {
    case MachineStatus::Major::Busy:
        m_statusPollTimer.start(kRunningPollMs);
        return;
    case MachineStatus::Major::Hold:
        // If resume() just cleared m_paused while the last report still said
        // Hold, return to the running cadence right away instead of sitting
        // blind for kHoldPollMs until the next poll discovers Run.
        m_statusPollTimer.start((m_activeJob && !m_paused) ? kRunningPollMs : kHoldPollMs);
        return;
    case MachineStatus::Major::Disconnected:
        m_statusPollTimer.stop();
        return;
    default:
        break;
    }

    // Idle or alarmed, but with a job in flight: the job's own progress is
    // what the next report has to carry, so it is not an idle machine yet.
    m_statusPollTimer.start(m_activeJob ? kRunningPollMs : kIdlePollMs);
}

bool GrblSession::submit(std::shared_ptr<CompiledJob> job)
{
    if (!job || job->delivery != ControllerCapabilities::Delivery::Streamed || !job->stream) return false;
    if (m_stage != HandshakeStage::Validated) return false;
    if (m_activeJob) return false; // one job at a time; queueing beyond this is Spooler's job (machine_lib)

    m_activeJob = std::move(job);
    m_paused = false;
    m_pendingChunk.reset();
    m_pendingChunkOffset = 0;
    m_pendingChunkEvaluated = false;
    m_pendingChunkSynchronizing = false;
    m_writeRetryTimer.stop();
    m_manualAcks.clear();
    m_motionPending = false;
    m_homeWhenStopped = false;
    m_ackedChunks = 0;
    m_reportedDone = 0;
    m_draining = false;
    m_starvedReports = 0;
    m_stutterReports = 0;
    m_lineRateElapsed.start();
    m_lineRateAckMark = 0;
    m_linesPerSecond = 0.0;
    // Said once, where the operator can find it afterwards: without `Bf:`
    // there is nothing to read the planner from, so progress falls back to
    // counting acknowledgements (which runs ahead of the beam) and a starved
    // stream cannot be detected at all. requestBufferStateReports() asks for
    // the field at connect; a board that refuses, or whose $10 was never
    // read, lands here.
    if (m_plannerDepth <= 0) {
        reportProtocolLine(DeviceConsoleMessageKind::Info,
            tr("This controller does not report its planner buffer ($10 bit 1). Progress is "
               "estimated from acknowledgements and a stalled stream cannot be detected."));
    }
    emitJobProgress(); // an empty bar for a job that has cut nothing yet
    // Without waiting for the next report to notice: a job just started is a
    // running machine, whatever the last status said.
    rearmStatusPoll();
    pumpJobStream();

    return true;
}

// The flow-control window (§B.12): never let the forward buffer exceed
// the device's RX buffer, except for the degenerate case of a single line
// longer than the whole window, which must still go out (the buffer is
// otherwise empty, so nothing is lost by sending it) rather than
// deadlocking forever.
//
// Three things this owes the controller, each learned the hard way:
//
//   A HELD MACHINE IS NOT FED. '!' stops grbl retiring lines, so the acks
//   that pace this stop too -- but nothing here checked m_paused, and the
//   first `ok` still in flight when the hold landed pumped another window's
//   worth of G-code at a machine the operator had just stopped. The same
//   hole swallowed the starvation hold (noteStarvation()), whose entire
//   purpose is to stop feeding a controller that cannot keep up.
//
//   A SHORT WRITE IS NOT A SENT LINE. write() returns what the port
//   accepted, and a full kernel TX buffer accepts part of a line. That
//   return value was ignored: the whole line was logged, pushed into
//   m_forwardBuffer and counted against the window, leaving grbl holding a
//   fragment, the character accounting permanently short by the missing
//   bytes, and the next `ok` retiring a line that never fully went out.
//
//   ONE FLUSH PER BURST. This loop writes 1-N lines per pass, and flushing
//   each of them was a syscall and a kernel wake per G-code line at the rate
//   a raster retires them -- so the lines are queued here and the burst is
//   flushed once, on the way out (ITransport::flush()).
void GrblSession::pumpJobStream()
{
    if (!m_activeJob || !m_transport || m_paused) return;
    m_writeRetryTimer.stop();
    const int window = rxWindowBytes();

    bool wroteAnything = false;
    for (;;) {
        if (!m_pendingChunk) {
            if (!m_activeJob->stream->hasNext()) break;
            QByteArray chunk = m_activeJob->stream->next();
            if (chunk.isEmpty()) continue;
            m_pendingChunk = std::move(chunk);
            m_pendingChunkOffset = 0;
            m_pendingChunkEvaluated = false;
            m_pendingChunkSynchronizing = false;
        }
        const qsizetype pendingSize = m_pendingChunk->size();
        // A line already part-way out is FINISHED first, window or no
        // window: grbl is holding an incomplete command, the bytes gone
        // cannot be taken back, and nothing else may be interleaved in front
        // of the rest of it.
        if (m_pendingChunkOffset == 0 && m_forwardBufferBytes > 0
            && m_forwardBufferBytes + pendingSize > window)
            break;

        if (!m_pendingChunkEvaluated) {
            // THE INTERLOCK, on the job's own lines (docs/SAFETY-LAYER.md
            // §7). JobValidator judged the toolpath; this judges the bytes
            // the compiler made of it, against the same envelope -- so a
            // clean job passes untouched, and what it catches is whatever
            // came between (a compiler regression, an S above the
            // controller's scale, a line too long for the board). One chunk
            // is one line: the window accounting above already depends on
            // that, since each earns exactly one ok/error.
            //
            // ONCE PER LINE, tracked explicitly so even a 0-byte short write
            // on the first attempt cannot run the guard again: the guard does
            // not merely judge, it dead-reckons the machine's modal state from
            // what it lets through, so evaluating the same line again would
            // count that line's G1 twice.
            const machine::safety::Verdict verdict =
                m_guard.evaluate(*m_pendingChunk, machine::safety::CommandOrigin::Job);
            if (verdict.blocked()) {
                haltJobOnSafetyBlock(verdict, *m_pendingChunk);
                return;
            }

            // What the line MEANS, from the interpretation the guard just
            // did -- the only thing read out of it is whether grbl will
            // synchronise on it, which is what keeps noteStarvation() from
            // mistaking a piercing dwell or an M5 for a dry stream. Motion
            // is the only kind grbl answers as soon as it has planned it;
            // everything else drains the planner first.
            m_pendingChunkSynchronizing = m_guard.lastIntent().kind
                != machine::safety::CommandIntent::Kind::Motion;
            m_pendingChunkEvaluated = true;
        }

        // Deliberately not writeCommand(): the console gets the whole line,
        // once, below -- not a fragment per write -- and the flush belongs
        // to the burst, not to the line.
        const qint64 written = m_pendingChunkOffset == 0
            ? m_transport->write(*m_pendingChunk)
            : m_transport->write(m_pendingChunk->mid(m_pendingChunkOffset));
        if (written < 0) {
            // The transport is gone. Stop, and account for NOTHING: the
            // disconnected()/transportError() that follows, or the ack
            // watchdog, is what ends the job -- inventing an outcome here
            // would race both.
            break;
        }
        if (written > 0) wroteAnything = true;
        m_pendingChunkOffset += written;
        if (m_pendingChunkOffset < pendingSize) {
            // Partly out (or 0 bytes accepted by a saturated TX buffer). Push
            // what was accepted and come back for the rest; until then this
            // line is not in the window and not in the console, because it is
            // not a line grbl has been given.
            if (wroteAnything) m_transport->flush();
            m_writeRetryTimer.start(kShortWriteRetryMs);
            // Refresh the watchdog only when bytes actually moved, or to arm
            // it if it is not running yet. Unconditionally restarting it on
            // every 0-byte retry would push the deadline out every 1 ms
            // forever and a wedged port would spin instead of faulting.
            if (written > 0 || !m_ackTimeoutTimer.isActive())
                restartAckWatchdog();
            return;
        }

        // THE JOB'S OWN LINES: bytes into the log, nothing on the protocol
        // lane. One line per pixel of a raster, and the lane's only
        // consumer cannot act while a job streams anyway -- see
        // reportProtocolBytes() and DeviceLink's gate.
        reportProtocolBytes(DeviceConsoleMessageKind::Sent, trimmedView(*m_pendingChunk),
                            /*emitSignal=*/false);
        m_forwardBuffer.push_back(PendingLine{*m_pendingChunk, m_pendingChunkSynchronizing});
        m_forwardBufferBytes += static_cast<int>(pendingSize);
        if (m_pendingChunkSynchronizing) ++m_synchronizingLines;
        m_pendingChunk.reset();
        m_pendingChunkOffset = 0;
        m_pendingChunkEvaluated = false;
        m_pendingChunkSynchronizing = false;
        restartAckWatchdog();
    }

    if (wroteAnything) m_transport->flush();

    // Everything is out and answered, and the machine is still cutting what
    // its planner holds: that is a job in its last stretch, not a job over.
    if (!m_pendingChunk && !m_activeJob->stream->hasNext() && m_forwardBuffer.empty())
        m_draining = true;
}

// PROGRESS IS WHAT HAS BEEN CUT, AND AN `ok` IS NOT THAT.
//
// grbl answers a line when it has PARSED it into its planner, not when the
// head has travelled it -- so a sender pacing on acks runs as far ahead of
// the beam as the controller can buffer. On the grblHAL this app embeds that
// is 100 planner blocks ($398's default) behind a 1 KB serial buffer, and
// counting lines SENT (what this used to report) added the flow-control
// window on top. Any job shorter than that backlog was therefore reported
// 100% complete before the head finished its first move, and every longer
// job spent its last hundred moves sitting at 100%.
//
// `Bf:` is the one number in the protocol that separates the two: blocks
// still free, hence blocks still queued, hence lines answered but not yet
// run. Subtracting it is what makes the bar follow the cut.
//
// Blocks are not exactly lines (a bare S or G4 plans none; grbl may split
// one), so this is an estimate -- but a conservative, monotonic one that
// lands on `total` when the planner finally drains, which is the moment the
// job is over. On a board with $10 bit 1 cleared there is nothing to
// subtract and it degrades to counting acknowledgements.
//
// Driven by the status report and nothing else, because the queued figure is
// only fresh when the report carrying it arrives: subtracting a stale one
// from acks counted since would over-report, and progress is monotonic, so
// that error would stick. A bar that steps at the running poll cadence is
// the honest shape of a machine that answers at that cadence.
void GrblSession::emitJobProgress()
{
    if (!m_activeJob) return;

    const int total = m_activeJob->stream->totalHint();
    if (total <= 0) {
        // A LAZILY COMPILED RASTER CANNOT COUNT ITS OWN LINES (§C.6), and a
        // million-line engrave is exactly the job an operator watches a bar
        // for. The stream's own fraction is reported instead, against a
        // fixed scale. It measures lines GENERATED rather than
        // acknowledged, so it runs ahead of the machine by whatever the
        // controller still has queued -- a fraction of a percent at this
        // size, and the only honest figure available without walking every
        // pixel before the first byte goes out.
        const double fraction = m_activeJob->stream->progressFraction();
        if (fraction < 0.0) {
            emit progressChanged(0, total); // unknowable: the bar says "busy"
            return;
        }
        // Cap below kLazyProgressScale while the job is still running or
        // draining; finishActiveJob(JobOutcome::Completed) lands the bar on
        // 100% once the controller's planner has actually come to rest.
        const int scaled = static_cast<int>(std::lround(fraction * kLazyProgressScale));
        m_reportedDone = std::clamp(std::max(m_reportedDone, scaled), 0, kLazyProgressScale - 1);
        emit progressChanged(m_reportedDone, kLazyProgressScale);
        return;
    }

    int done = m_ackedChunks;
    if (m_plannerBlocksFree && m_plannerDepth > 0)
        done -= std::clamp(m_plannerDepth - *m_plannerBlocksFree, 0, m_plannerDepth);

    m_reportedDone = std::min(std::max(m_reportedDone, std::max(0, done)), total);

    emit progressChanged(m_reportedDone, total);
}

void GrblSession::popForwardBufferFront()
{
    if (m_forwardBuffer.empty()) return;
    m_forwardBufferBytes -= m_forwardBuffer.front().bytes.size();
    if (m_forwardBuffer.front().synchronizing) --m_synchronizingLines;
    m_forwardBuffer.pop_front();
    ++m_ackedChunks;
    // The controller is alive: every reply buys the next wait a full
    // window. (Before pumpJobStream(), which may send more and restart it
    // again -- harmless either way, and this covers the case where the pump
    // has nothing left to send but lines are still outstanding.)
    restartAckWatchdog();
    pumpJobStream();
}

// One timer for "a reply is overdue", armed only while lines are actually
// outstanding. A paused job is deliberately NOT a stall: a feed hold stops
// grbl from retiring lines for as long as the operator leaves it held.
// PLANNER STARVATION AS A SAFETY CONDITION.
//
// A raster of 0.1 mm segments carries about 1.3 ms of motion per planner
// block. Send it slower than the machine consumes it and the planner runs
// dry: the head accelerates, travels a tenth of a millimetre, decelerates to
// a stop and waits -- with `S` still commanded, so in constant-power mode the
// beam keeps burning the spot it is standing on. That is a scorched divot in
// the work and, on thin or flammable material, worse. It is not hypothetical:
// it is what a console relaying out its QTextDocument per line did to a live
// job before the console became a sampled projection.
//
// The signature, on one status report:
//
//   the planner is at its CEILING    nothing queued to execute. `Bf:`'s free
//                                    count equals the deepest this board has
//                                    ever reported, which for an idle
//                                    controller is all of them.
//   the controller is IDLE           with an empty planner it cannot be
//                                    moving; requiring it keeps a Hold, a
//                                    jog and an alarm out of this entirely.
//   THE JOB IS NOT OVER              lines are still unsent. A job whose
//                                    stream is fully out is draining, which
//                                    is how a job ENDS (see the Status
//                                    branch), not how it starves.
//   NOTHING SYNCHRONIZING IS OUT     the one false positive worth caring
//                                    about. grbl defers the `ok` of a dwell,
//                                    an M3/M5 or a `$` write until the
//                                    planner has drained -- so a piercing
//                                    pause looks identical to a stall unless
//                                    the lines in flight are consulted. They
//                                    are, at send time (pumpJobStream()).
//
// Held for kStarvationReports consecutive reports before acting, because an
// automatic feed hold stops a machine with material under it and must not
// fire on one sample.
//
// AND THE SIGNATURE ABOVE IS NOT THE ONLY ONE. It needs the planner at its
// ceiling on two reports IN A ROW, which a stream delivering 10-30 lines a
// second never shows: the planner oscillates between 0 and 1 queued blocks,
// every `Run` report resets the counter, and the hold never fires while the
// head stops and restarts at every pixel. That is the same burn, spread over
// a row of divots instead of one -- so the low-water mark is counted too,
// over four times as many reports, as a SECOND signature:
//
//   ONE BLOCK OR NONE QUEUED        `Bf:`'s free count within one of the
//                                   depth, on a planner deep enough
//                                   (kStutterMinPlannerDepth) for that to
//                                   mean anything.
//   AND THIS END'S WINDOW UNDERFED  at most one line sent and unanswered,
//                                   over less than half the RX window. This
//                                   is the whole anti-false-positive rule: a
//                                   200 mm cut at 5 mm/s legitimately leaves
//                                   the planner almost empty for forty
//                                   seconds, and what tells the two apart is
//                                   that the slow cut has the RX window FULL
//                                   behind it, waiting on the board, while a
//                                   starved host cannot keep even two lines
//                                   in flight. A planner that is dry with the
//                                   window full is a machine cutting as fast
//                                   as it can, and holding it would be wrong.
//
// The two counters run independently rather than as a ladder, because the
// dry reading is a SUBSET of the low-water one: a stream alternating between
// dry and one-block never reaches two consecutive dry reports, and letting
// either counter reset the other would be the oscillation blinding the
// detector all over again.
void GrblSession::noteStarvation(const GrblParsedLine& parsed)
{
    // Every one of these makes BOTH conditions meaningless rather than
    // false, so the counters reset instead of accumulating. Only Idle and
    // Busy (Run) represent an actively streaming machine: a hardware Hold,
    // an open safety Door, or an Alarm has already stopped motion and
    // blanked the beam, and must never be misread as a stuttering host.
    const bool streamingState = parsed.status.major == MachineStatus::Major::Idle
        || parsed.status.major == MachineStatus::Major::Busy;
    if (!m_activeJob || m_paused || m_draining || !parsed.hasBufferState
        || m_plannerDepth < kStarvationMinPlannerDepth || m_synchronizingLines > 0
        || !streamingState) {
        m_starvedReports = 0;
        m_stutterReports = 0;
        return;
    }

    // THE JOB IS NOT OVER -- and `m_draining` alone is too late to say so.
    // It is only set once the last line has been ANSWERED, so the stretch
    // between "the stream is exhausted" and "the window is empty" was still
    // being judged: the final lines of every job drain a planner on their
    // way to finishing, which is how a job ends and not how one starves.
    // A chunk pulled but not yet sent counts as work: it is a line this end
    // owes the controller.
    if (!m_pendingChunk && !m_activeJob->stream->hasNext()) {
        m_starvedReports = 0;
        m_stutterReports = 0;
        return;
    }

    const bool dryPlanner = parsed.status.major == MachineStatus::Major::Idle
        && parsed.plannerBlocksFree >= m_plannerDepth;
    if (dryPlanner) ++m_starvedReports; else m_starvedReports = 0;

    // THIS END'S WINDOW HAS ROOM AND THIS END HAS NOT USED IT. pumpJobStream()
    // fills the window to capacity in one pass and is re-entered on every
    // `ok`, so between passes a window with room to spare while the stream
    // still has lines means the bytes are not reaching the PORT -- a
    // saturated kernel TX buffer, a dying link. Three checks together:
    //   - blockedByWindow rules out the exact stop condition of
    //     pumpJobStream(), where one line (< window/2) is in flight and the
    //     next pending line is too large to fit beside it without
    //     overflowing the controller's RX buffer;
    //   - line count <= 1 plus bytes < window/2 rules out a loaded window
    //     waiting on a slow move.
    const bool blockedByWindow = m_pendingChunk && m_pendingChunkOffset == 0
        && m_forwardBufferBytes > 0
        && m_forwardBufferBytes + m_pendingChunk->size() > rxWindowBytes();
    const bool windowUnderfed = !blockedByWindow && m_forwardBuffer.size() <= 1
        && m_forwardBufferBytes * 2 < rxWindowBytes();
    // Both Idle and Busy (Run) are accepted here, deliberately: a stuttering
    // machine spends most of its reports in `Run`, accelerating out of the
    // last stop, and Hold/Door/Alarm were already excluded above. What stands
    // in for `Idle` is the underfed window, which no healthy stream shows.
    const bool lowWatermark = m_plannerDepth >= kStutterMinPlannerDepth
        && parsed.plannerBlocksFree >= m_plannerDepth - 1 && windowUnderfed;
    if (lowWatermark) ++m_stutterReports; else m_stutterReports = 0;

    if (m_starvedReports >= kStarvationReports) {
        holdOnStarvation(StarvationKind::DryPlanner);
        return;
    }
    if (m_stutterReports >= kStutterReports) holdOnStarvation(StarvationKind::Stutter);
}

// THE RATE THE CONTROLLER IS ACTUALLY RETIRING LINES AT, which is the one
// number that says WHOSE fault a hold was. A host that cannot generate
// G-code fast enough and a serial line that cannot carry it produce the
// same dry planner; 30 lines/s at 115200 with a full window is the cable,
// 3 lines/s with an empty one is this end.
//
// Sampled from the acknowledgement count on a one-second window, driven by
// the status report rather than by a timer of its own: there is nothing to
// measure between reports, and a job that ends mid-window simply never
// publishes that last partial sample. Frozen while paused so a hold report
// never overwrites the pre-hold rate with zero.
void GrblSession::updateStreamRate()
{
    if (!m_activeJob || m_paused) return;
    if (!m_lineRateElapsed.isValid()) {
        m_lineRateElapsed.start();
        m_lineRateAckMark = m_ackedChunks;
        return;
    }
    const qint64 ms = m_lineRateElapsed.elapsed();
    if (ms < kLineRateWindowMs) return;
    m_linesPerSecond = (m_ackedChunks - m_lineRateAckMark) * kMsPerSecond / static_cast<double>(ms);
    m_lineRateAckMark = m_ackedChunks;
    m_lineRateElapsed.restart();
}

GrblSession::StreamHealth GrblSession::streamHealth() const
{
    StreamHealth health;
    health.plannerDepth = m_plannerDepth;
    health.plannerBlocksFree = m_plannerBlocksFree.value_or(-1);
    health.rxBytesFree = m_rxBytesFree.value_or(-1);
    health.linesInFlight = static_cast<int>(m_forwardBuffer.size());
    health.forwardBufferBytes = m_forwardBufferBytes;
    health.rxWindowBytes = rxWindowBytes();
    health.linesPerSecond = m_linesPerSecond;
    health.starvationHolds = m_starvationHolds;
    return health;
}

// The operator's own brake, used by the application on the operator's behalf:
// `!` on the realtime lane, which decelerates to a stop and -- with laser
// mode enabled ($32, which JobValidator already requires for a laser profile)
// -- makes grbl blank the beam for the duration of the hold. That is the
// difference between holding and merely warning, and it is why a hold is
// worth the interruption.
//
// The job is HELD, not ended. Which of Resume and Stop is right depends on
// the material and on what caused the stall, and neither is a decision this
// class can make: what it can do is stop the beam from sitting still and say
// so. The ack watchdog is re-armed (which, paused, means stopped) so the hold
// cannot then be reported as a controller that stopped answering.
void GrblSession::holdOnStarvation(StarvationKind kind)
{
    sendRealtime(QByteArrayLiteral("!"));
    m_paused = true;
    m_writeRetryTimer.stop();
    m_starvedReports = 0;
    m_stutterReports = 0;
    m_lineRateElapsed.invalidate();
    ++m_starvationHolds;
    restartAckWatchdog();

    // The remaining-line count is the evidence, so it is said out loud where
    // the stream knows it; a raster stream that cannot count its own total
    // (totalHint() == -1) or an underestimated hint still gets the sentence
    // that matters.
    const int total = m_activeJob->stream->totalHint();
    const int remainingLines = total - m_ackedChunks;
    const QString remaining = total > 0 && remainingLines > 0
        ? tr("with %1 of the job's %2 lines still to send").arg(remainingLines).arg(total)
        : tr("while the job still had lines to send");
    const QString reason = kind == StarvationKind::DryPlanner
        ? tr("Feed hold: the controller ran out of queued motion %1, so the head was about "
             "to burn standing still. Resume to continue, or Stop to end the job.")
              .arg(remaining)
        : tr("Feed hold: the job has been fed too slowly to keep the controller's planner "
             "loaded %1, so the head is stopping and restarting under a live beam. Resume "
             "to continue, or Stop to end the job.").arg(remaining);
    // WHERE THE BOTTLENECK WAS, in the one place an operator or support will
    // look afterwards. Reading a hold without these is guesswork: a dry
    // planner behind a FULL window is a serial line or a board that cannot
    // keep up, the same planner behind an empty one is this host, and the
    // line rate says which end to go and measure. Carried as a protocol line
    // rather than folded into the sentence above, which is a safety notice
    // and has to stay readable.
    const StreamHealth health = streamHealth();
    reportProtocolLine(DeviceConsoleMessageKind::Info,
        tr("Stream health at the hold: planner %1/%2 blocks free, %3 lines (%4 of %5 bytes) "
           "in flight, %6 lines/s, controller RX free %7.")
            .arg(health.plannerBlocksFree)
            .arg(health.plannerDepth)
            .arg(health.linesInFlight)
            .arg(health.forwardBufferBytes)
            .arg(health.rxWindowBytes)
            .arg(health.linesPerSecond, 0, 'f', 1)
            .arg(health.rxBytesFree >= 0 ? QString::number(health.rxBytesFree)
                                         : tr("not reported")));
    qDebug() << "[GRBL]" << reason;
    // The REASON is not reported as a protocol line, unlike the figures
    // above: it is not traffic, and it reaches the console the way every
    // other device notice does -- through MachineController's deviceError,
    // which the window logs. Saying it in both places would show it twice.
    emit jobHeld(reason);
}

void GrblSession::restartAckWatchdog()
{
    // A line HALF on the wire (or actively retrying after a 0-byte short
    // write) counts as outstanding too -- see pumpJobStream(). Without that,
    // a wedged port that accepted part (or none) of the first line left the
    // retry timer going at 1 kHz with no watchdog armed behind it, because the
    // forward buffer was still empty and the job was not draining.
    const bool writePending = m_pendingChunkOffset > 0 || m_writeRetryTimer.isActive();
    if (m_ackTimeoutMs <= 0 || !m_activeJob || m_paused
        || (m_forwardBuffer.empty() && !writePending && !m_draining)) {
        m_ackTimeoutTimer.stop();
        return;
    }
    m_ackTimeoutTimer.start(m_ackTimeoutMs);
}

void GrblSession::onAckTimeout()
{
    if (!m_activeJob) return;
    qDebug() << "[GRBL] no reply for" << m_ackTimeoutMs << "ms with"
             << m_forwardBufferBytes << "bytes outstanding -- faulting the job";
    // Same ending as every other known failure (rec 1): stop the machine on
    // the wire, drop the window, report an outcome. A job whose controller
    // stopped answering is not a job still running.
    haltStream();
    finishActiveJob(JobOutcome::Faulted);
    emit deviceError({QStringLiteral(
        "Controller stopped responding -- no reply for %1 seconds, job stopped")
        .arg(m_ackTimeoutMs / 1000), false, true});
}

void GrblSession::finishActiveJob(JobOutcome outcome)
{
    // The estimate in emitJobProgress() is deliberately conservative, so a
    // completed job lands on full here rather than a block or two short.
    if (outcome == JobOutcome::Completed && m_activeJob) {
        const int total = m_activeJob->stream->totalHint();
        if (total > 0) emit progressChanged(total, total);
        else if (m_activeJob->stream->progressFraction() >= 0.0)
            emit progressChanged(kLazyProgressScale, kLazyProgressScale);
    }

    m_activeJob.reset();
    m_paused = false;
    m_ackedChunks = 0;
    m_reportedDone = 0;
    m_draining = false;
    m_starvedReports = 0;
    m_stutterReports = 0;
    m_lineRateElapsed.invalidate();
    m_lineRateAckMark = 0;
    m_linesPerSecond = 0.0;
    m_ackTimeoutTimer.stop();
    // Nothing of the job's stream may outlive the job: a half-written line
    // and the retry that would finish it belong to a run that is over.
    m_pendingChunk.reset();
    m_pendingChunkOffset = 0;
    m_pendingChunkEvaluated = false;
    m_pendingChunkSynchronizing = false;
    m_writeRetryTimer.stop();
    rearmStatusPoll();
    emit jobFinished(outcome);
}

void GrblSession::pause()
{
    sendRealtime(QByteArrayLiteral("!"));
    m_paused = true;
    m_writeRetryTimer.stop();
    m_starvedReports = 0;
    m_stutterReports = 0;
    m_lineRateElapsed.invalidate();
    restartAckWatchdog(); // a hold is not a stall -- see restartAckWatchdog()
}

void GrblSession::resume()
{
    sendRealtime(QByteArrayLiteral("~"));
    m_paused = false;
    if (m_activeJob) {
        m_lineRateElapsed.start();
        m_lineRateAckMark = m_ackedChunks;
    }
    rearmStatusPoll();
    restartAckWatchdog();
    // The pump stops while held (see pumpJobStream()), and what normally
    // restarts it is an `ok` -- which a held controller does not send. So
    // resuming has to restart it by hand or the job never moves again.
    pumpJobStream();
}

// Tells the controller to stop and drops everything the flow-control
// window was tracking. Shared by stop() (the user's Stop button),
// disconnectDevice() and the fatal-reply branches of handleLine(), so
// every path that ends a job early ends it the same way.
//
// §B.12: 0x18 clears both the pause flag and the entire forward buffer --
// position is lost (stopPreservesPosition == false), a re-home is required
// before the next job.
void GrblSession::haltStream()
{
    sendRealtime(QByteArray(1, static_cast<char>(0x18)));
    m_forwardBuffer.clear();
    m_forwardBufferBytes = 0;
    m_synchronizingLines = 0;
    m_pendingChunk.reset();
    m_pendingChunkOffset = 0;
    m_pendingChunkEvaluated = false;
    m_pendingChunkSynchronizing = false;
    m_writeRetryTimer.stop();
    m_manualAcks.clear();
    m_motionPending = false;
    m_homeWhenStopped = false;
    m_paused = false;
    m_starvedReports = 0;
    m_stutterReports = 0;
    m_ackTimeoutTimer.stop();
    emit controllerReset();
}

void GrblSession::stop()
{
    haltStream();
    if (m_activeJob) finishActiveJob(JobOutcome::Aborted);
}

// Everything a user can trigger by hand goes out as plain lines on the
// normal channel, so it may only go out when the job stream is not using
// that channel's budget. The window exists because grbl's serial RX buffer
// is 128 bytes and overflowing it DROPS characters -- which turns a queued
// "G1 X100 Y50" into a different, syntactically valid move. Worse, the
// extra ok/error the injected line earns pops a line belonging to the JOB,
// desynchronising the accounting from there on.
bool GrblSession::canSendManualCommand() const
{
    return m_transport && m_stage == HandshakeStage::Validated && !m_activeJob;
}

void GrblSession::frame(const std::array<geometry::PointUm, 4>& outline,
                        std::optional<geometry::PointUm> returnTo,
                        std::optional<double> feedMmPerMin)
{
    // Mid-job this also walked the head off the contour and around the
    // bounding box without re-asserting M5 -- see canSendManualCommand().
    if (!canSendManualCommand()) return;
    const machine::MachineView view = makeMachineView(m_profile.hardware, m_profile.user);

    // With a speed, each corner goes out as an absolute jog ($J=), same as
    // moveTo(): the feed travels WITH the line instead of being left in the
    // modal state for the next job to inherit, and the move stays
    // cancellable like every other jog. Without one, this falls back to the
    // previous G0 rapid.
    const bool useJog = feedMmPerMin && *feedMmPerMin > 0.0;

    // Judged as ONE batch: a loop whose fourth corner (or return point) is off
    // the bed must not walk the head to the three before it.
    //
    // Explicit M5 / G21 / G90 / G54 preamble matching GrblCompiler: never
    // inherit beam-on, inches (G20), relative distance (G91) or another work
    // coordinate system (G55-G59) into a framing move. G21/G90 are omitted
    // from the preamble in jog mode -- $J= carries them itself, since $J is
    // parsed outside the modal state and would not leave them set anyway.
    std::vector<QByteArray> lines{m_dialect.laserOff.toUtf8()};
    if (!useJog) {
        lines.push_back(QByteArrayLiteral("G21"));
        lines.push_back(QByteArrayLiteral("G90"));
    }
    lines.push_back(QByteArrayLiteral("G54"));
    const auto rapidTo = [&](geometry::PointUm workUm) {
        const geometry::PointUm dev = view.toDevice(workUm);
        const QString line = useJog
            ? QStringLiteral("$J=G21G90X%1Y%2F%3")
                  .arg(units::umToMm(dev.x), 0, 'f', 4)
                  .arg(units::umToMm(dev.y), 0, 'f', 4)
                  .arg(*feedMmPerMin, 0, 'f', 0)
            : QStringLiteral("G0 X%1 Y%2")
                  .arg(units::umToMm(dev.x), 0, 'f', 4)
                  .arg(units::umToMm(dev.y), 0, 'f', 4);
        lines.push_back(line.toUtf8());
    };
    for (geometry::PointUm corner : outline) rapidTo(corner);
    rapidTo(outline.front()); // close the loop back to the starting corner
    if (returnTo && *returnTo != outline.front())
        rapidTo(*returnTo);
    if (!sendGuardedBatch(lines, machine::safety::CommandOrigin::Manual)) return;
    expectMotion();
}

// The idle cadence is five seconds. A jog that ends inside that window
// leaves the last reported position behind the head for up to five seconds
// -- long enough for an operator to jog, then start a job placed "from the
// current position" at the spot the head was at BEFORE the jog. Asking at
// the running cadence closes most of that gap; the Busy report that comes
// back keeps the cadence there until the move is over, and the Idle report
// that follows carries the final position.
void GrblSession::expectMotion()
{
    m_motionPending = true;
    if (m_stage == HandshakeStage::Validated) m_statusPollTimer.start(kRunningPollMs);
}

void GrblSession::jog(units::Micron dx, units::Micron dy, units::Micron dz,
                      std::optional<double> feedMmPerMin)
{
    if (!canSendManualCommand()) return;
    // The panel's arrows are work-space directions (screen up is -Y),
    // while a relative GRBL jog is expressed in the controller's native axes.
    // Transform the DELTA through the same MachineView as compiled jobs and
    // frame(): subtracting two transformed points cancels bed extents and
    // margins, leaving only the configured swap/sign orientation.
    const machine::MachineView view = makeMachineView(m_profile.hardware, m_profile.user);
    const geometry::PointUm nativeOrigin = view.toDevice({0, 0});
    const geometry::PointUm nativeTarget = view.toDevice({dx, dy});
    const units::Micron nativeDx = nativeTarget.x - nativeOrigin.x;
    const units::Micron nativeDy = nativeTarget.y - nativeOrigin.y;

    // X and Y are always written, even as a zero delta: the pair is one
    // move in one plane, and the lines this emits are pinned by the jog
    // tests. Z is appended only when asked for -- a board configured for two
    // axes answers error:20 ("unsupported command") to an axis word it has
    // no motor for, and that error would be charged to the next job's
    // accounting.
    const double feed = feedMmPerMin && *feedMmPerMin > 0.0
        ? *feedMmPerMin : kDefaultJogFeedMmPerMin;
    // Explicit G21 (millimetres) so a controller left in G20 (inches) never
    // scales a jog step by 25.4x.
    QString line = QStringLiteral("$J=G21G91X%1Y%2")
        .arg(units::umToMm(nativeDx), 0, 'f', 4)
        .arg(units::umToMm(nativeDy), 0, 'f', 4);
    if (dz != 0)
        line += QStringLiteral("Z%1").arg(units::umToMm(dz), 0, 'f', 4);
    line += QStringLiteral("F%1").arg(feed, 0, 'f', 0);
    if (!sendGuarded(line.toUtf8(), machine::safety::CommandOrigin::Manual)) return;
    expectMotion();
}

// THE CONTROLLER MUST BE STOPPED FIRST, and that is the firmware's rule, not
// a policy invented here: grblHAL's `go_home()` answers Status_IdleError
// (error:8) to a `$H` that arrives in any state but Idle or Alarm, and even
// inside Idle `mc_homing_cycle()` requires an EMPTY PLANNER -- "There should
// be no motions in the buffer and grblHAL must be in an idle state before
// executing the homing cycle", in its own words. A cycle started with a move
// still buffered waits for a switch while that move runs out and then alarms
// (ALARM:9, "could not find limit switch"), having never homed.
//
// So a Home clicked while the head is still travelling -- a jog, a frame, a
// go-to-position; none of them holds the job lane, so none of them is caught
// by canSendManualCommand() -- used to go out and come back as a bare
// "GRBL error 8" in the console, with the button looking broken.
//
// It is NOT refused on the spot, because the evidence would be up to a poll
// interval old (a second) and refusing a Home a moment after a jog finished
// is the same button looking broken for a different reason. The request waits
// for ONE status report, asked for immediately, and is answered by whatever
// that report says. One report, never a queue: a Home is not something to
// carry out minutes later, when the operator has moved on.
void GrblSession::home()
{
    if (!canSendManualCommand()) return;
    if (hasPendingHome()) return;
    const bool knownStopped = !m_motionPending
        && (m_lastStatusMajor == MachineStatus::Major::Alarm
            || (m_lastStatusMajor == MachineStatus::Major::Idle && plannerEmpty()));
    if (knownStopped) {
        sendHoming();
        return;
    }
    m_homeWhenStopped = true;
    sendRealtime(QByteArrayLiteral("?"));
}

void GrblSession::sendHoming()
{
    // `$H` carries no coordinates to transform: GRBL performs the physical
    // cycle according to its own $23 and limit-switch wiring. JobValidator
    // checks what that mask can settle by itself; the subsequent status
    // report is mapped back through MachineView before the UI sees it.
    if (!sendGuarded(QByteArrayLiteral("$H"), machine::safety::CommandOrigin::Manual)) return;
    expectMotion();
}

// The one report a deferred Home gets to wait for. Alarm counts as stopped:
// `$H` is one of the two ways OUT of an alarm, and the firmware's own gate
// admits it there for exactly that reason. Idle still requires an empty
// planner when the controller reports `Bf:`.
void GrblSession::resolveDeferredHoming(const GrblParsedLine& parsed)
{
    if (!m_homeWhenStopped) return;
    m_homeWhenStopped = false;
    if (!canSendManualCommand() || hasPendingHome()) return;
    const bool stopped = parsed.status.major == MachineStatus::Major::Alarm
        || (parsed.status.major == MachineStatus::Major::Idle && plannerEmpty());
    if (stopped) {
        sendHoming();
        return;
    }
    // Said plainly, and with the controller's own word for what it is doing:
    // the operator asked for something the machine cannot do yet, which is
    // not the same as something going wrong.
    const QString doing = (parsed.status.major == MachineStatus::Major::Idle && !plannerEmpty())
        ? QStringLiteral("finishing queued moves")
        : (parsed.status.minor.isEmpty() ? QStringLiteral("moving") : parsed.status.minor.toLower());
    emit deviceError({QStringLiteral(
        "The machine is still %1 -- Home needs it stopped. Wait for the move to finish, or "
        "Stop it, and try again").arg(doing), false});
}

// Through the same MachineView as a compiled job and a frame, so "go to
// the origin" lands on the point the canvas shows -- the one place this used
// to go wrong was mapping work (0,0) instead of the marker's corner, which on
// a BottomLeft profile is the opposite end of the bed. The caller now names
// the point explicitly, so there is nothing left here to get wrong but the
// transform, and that is shared.
//
// With a speed, the move goes out as an ABSOLUTE JOG instead of a rapid, for
// the two reasons grbl has a separate jog lane at all: `$J=` is parsed
// outside the modal state, so a commanded feed cannot leave G1/F behind for
// the next job to inherit, and the motion stays cancellable the way the jog
// pad's own moves are. It costs nothing in safety -- the guard reads G90
// jogs natively and resolves the absolute target (interpretJog), so it is
// judged against the bed exactly as the G0 is, with a feed limit on top.
// Units are deliberately not restated: like the jog pad's lines, this
// inherits the parser's G21, which is what the guard tracks too.
bool GrblSession::moveTo(geometry::PointUm workUm, std::optional<double> feedMmPerMin)
{
    if (!canSendManualCommand()) return false;
    const geometry::PointUm target =
        makeMachineView(m_profile.hardware, m_profile.user).toDevice(workUm);
    // A feed of zero or less is not a slow move, it is no move at all (the
    // guard refuses a jog without a positive F), so it falls back to the
    // rapid rather than going out as a line grbl would reject.
    //
    // Explicit M5 / G21 / G54 so neither a live beam, inch mode (G20) nor a
    // leftover G55-G59 coordinate system can hijack a manual go-to move.
    const bool useJog = feedMmPerMin && *feedMmPerMin > 0.0;
    const QString line = useJog
        ? QStringLiteral("$J=G21G90X%1Y%2F%3")
              .arg(units::umToMm(target.x), 0, 'f', 4)
              .arg(units::umToMm(target.y), 0, 'f', 4)
              .arg(*feedMmPerMin, 0, 'f', 0)
        : QStringLiteral("G90 G0 X%1 Y%2")
              .arg(units::umToMm(target.x), 0, 'f', 4)
              .arg(units::umToMm(target.y), 0, 'f', 4);
    std::vector<QByteArray> batch;
    batch.push_back(m_dialect.laserOff.toUtf8());
    if (!useJog) batch.push_back(QByteArrayLiteral("G21"));
    batch.push_back(QByteArrayLiteral("G54"));
    batch.push_back(line.toUtf8());
    if (!sendGuardedBatch(batch, machine::safety::CommandOrigin::Manual))
        return false;
    expectMotion();
    return true;
}

std::optional<double> GrblSession::spindleValueForPercent(double powerPercent) const
{
    // Live reading first, the profile's last-verified snapshot second, and
    // nothing third -- GrblCompiler's own fallback default (1000) is a
    // compile-time convenience, not something to point a beam with.
    std::optional<double> maxS = m_settings.maxSpindleSpeed();
    if (!maxS && m_profile.controllerSettings.maxSpindleSpeed.isUsableForGcode())
        maxS = *m_profile.controllerSettings.maxSpindleSpeed.value;
    if (!maxS || *maxS <= 0.0) return std::nullopt;
    return std::clamp(powerPercent, 0.0, 100.0) / 100.0 * *maxS;
}

// M3 (constant power) rather than M4: the head does not move, and GRBL's
// dynamic mode scales power with feed -- which is zero here, so M4 would
// fire nothing and look like a dead laser. The dwell bounds it inside the
// controller, so the beam goes out even if this session dies mid-pulse.
//
// G1 + a nominal feed rate (F1) is required in GRBL / grblHAL laser mode
// ($32=1): in G0 (seek) mode -- the power-on default and the mode left by
// any rapid / Go To / end of job -- GRBL forces laser PWM to 0 even for
// M3 + G4 dwell. G1 with no axis words switches the modal motion mode to
// cutting without moving the head, F1 avoids error:22 (undefined feed rate)
// right after power-on without ever exceeding a machine's max feed, and the
// trailing "M5 G0" turns the beam off and restores rapid mode.
//
// Beam-on and dwell stay on ONE line, and the "off" in the same batch: that
// is the one shape of "beam on with the head still" the safety layer accepts
// -- a pulse the controller itself times, no longer than the policy allows
// (CommandGuard's beam-without-motion / beam-dwell-too-long rules).
bool GrblSession::testFire(double powerPercent, int durationMs)
{
    if (!canSendManualCommand() || durationMs <= 0) return false;
    const std::optional<double> spindle = spindleValueForPercent(powerPercent);
    if (!spindle) return false;

    const double effectiveSpindle = (powerPercent > 0.0 && *spindle < 1.0) ? 1.0 : *spindle;
    const QString pulse = QStringLiteral("G1 F1 M3 S%1 G4 P%2")
        .arg(effectiveSpindle, 0, 'f', 0)
        .arg(static_cast<double>(durationMs) / kMsPerSecond, 0, 'f', 2);
    return sendGuardedBatch({pulse.toUtf8(), QByteArrayLiteral("M5 G0")},
                            machine::safety::CommandOrigin::Manual);
}

// `$X` -- grbl's kill-alarm-lock. JobValidator refuses to submit while the
// controller is alarmed, and a machine without homing enabled has no other
// way out of a tripped soft limit, so the gate needs this next to it.
void GrblSession::clearAlarm()
{
    if (!canSendManualCommand()) return;
    sendGuarded(QByteArrayLiteral("$X"), machine::safety::CommandOrigin::Manual);
}

bool GrblSession::sendConsoleCommand(const QString& command)
{
    const QString trimmed = command.trimmed();
    if (!canSendManualCommand() || trimmed.isEmpty()
        || trimmed.contains(QLatin1Char('\n')) || trimmed.contains(QLatin1Char('\r'))) {
        return false;
    }

    // GRBL's realtime commands are not LINES. `?`, `!` and `~` are single
    // bytes the firmware acts on the instant they arrive, anywhere in the
    // stream, and they are never answered with `ok`. Sent down the line path
    // they reach a G-code parser that has no meaning for them, come back
    // Malformed, and are blocked -- unconditionally, because Malformed has no
    // policy knob and should not have one.
    //
    // Which meant the console could not ask the machine for its status: `?`,
    // the single most useful thing to be able to type at a machine behaving
    // strangely, was refused by the layer meant to make it safe to type
    // anything. They go out the way every other hold/resume in this session
    // goes out -- through sendRealtime(), which the guard observes rather
    // than judges, because a status query and a feed hold move nothing.
    if (trimmed.size() == 1 && isRealtimeCommandChar(trimmed.at(0))) {
        sendRealtime(trimmed.toLatin1());
        reportProtocolLine(DeviceConsoleMessageKind::Sent, trimmed);
        return true;
    }

    // The console is the one path that can carry ANYTHING -- G92, G20,
    // a bare M3 -- which is exactly why it goes through the guard like
    // every other verb, under its own origin so the audit trail says so.
    return sendGuarded(trimmed.toUtf8(), machine::safety::CommandOrigin::Console);
}

// ── The interlock ───────────────────────────────────────────────────

void GrblSession::setSafetyPolicy(const machine::safety::SafetyPolicy& policy)
{
    m_guard.setPolicy(policy);
}

void GrblSession::refreshSafetyEnvelope()
{
    m_guard.setEnvelope(machine::safety::makeSafetyEnvelope(m_profile, m_settings.toControllerSnapshot()));
}

bool GrblSession::sendGuarded(const QByteArray& line, machine::safety::CommandOrigin origin)
{
    if (m_guard.evaluate(line, origin).blocked()) return false;
    if (writeCommand(line + lineEndingBytes(m_dialect.lineEnding)) < 0) return false;
    // Read off the INTENT the guard just parsed rather than matching the
    // bytes again: a `$H` clicked on the panel or typed into the console is
    // one thing to the interpreter. Single-axis `$HX`/`$HY`/`$HZ` leave the
    // other axes unhomed (partialHome) and must not report the whole machine
    // homed. Every other line still goes into m_manualAcks in FIFO order so
    // its `ok` cannot be mistaken for a later `$H`'s completion.
    const auto& intent = m_guard.lastIntent();
    const bool fullHome = intent.kind == machine::safety::CommandIntent::Kind::Home
        && !intent.partialHome;
    m_manualAcks.push_back(fullHome ? ManualAckKind::FullHome : ManualAckKind::Other);
    if (intent.kind == machine::safety::CommandIntent::Kind::Motion
        || intent.kind == machine::safety::CommandIntent::Kind::Home) {
        m_motionPending = true;
    }
    return true;
}

bool GrblSession::sendGuardedBatch(const std::vector<QByteArray>& lines, machine::safety::CommandOrigin origin)
{
    if (m_guard.evaluateBatch(lines, origin).blocked()) return false;
    const QByteArray eol = lineEndingBytes(m_dialect.lineEnding);
    for (const QByteArray& line : lines) {
        if (writeCommand(line + eol) >= 0)
            m_manualAcks.push_back(ManualAckKind::Other);
    }
    return true;
}

// The guard tracks the position in the frame the G-code COMMANDS -- GRBL's
// work frame, device axes, millimetres -- which is what
// reportedDevicePosition() resolves a report to before the UI gets the
// work-space version. A report is a statement about where the head IS
// only when the controller is idle with nothing of ours outstanding;
// otherwise it is where the head was a window of commands ago, and the
// guard keeps it as evidence rather than adopting it (CommandGuard's
// notePosition() explains the reconciliation).
void GrblSession::feedGuardFromStatus(const GrblParsedLine& parsed)
{
    m_guard.noteAlarm(parsed.status.major == MachineStatus::Major::Alarm);
    if (parsed.hasWorkOffset) {
        std::optional<double> z;
        if (parsed.workOffsetZ) z = units::umToMm(*parsed.workOffsetZ);
        m_guard.noteWorkOffset(units::umToMm(parsed.workOffset.x), units::umToMm(parsed.workOffset.y), z);
    }
    // Mid-homing MPos is a search distance from a re-zeroed frame, not a
    // place on the bed -- keep it out of the guard just like positionChanged.
    if (isHomingStatus(parsed.status)) return;
    const bool atRest = parsed.status.major == MachineStatus::Major::Idle
        && m_forwardBuffer.empty() && !m_pendingChunk;
    if (const auto device = reportedDevicePosition(parsed)) {
        std::optional<double> z;
        if (const auto deviceZ = reportedDeviceZ(parsed)) z = units::umToMm(*deviceZ);
        m_guard.notePosition(units::umToMm(device->x), units::umToMm(device->y), z, atRest);
    }
    // FS's second number is grbl's ACTUAL output (0 after M5, 0 while M4
    // blanks a stationary beam) -- at rest, the truth about the beam.
    if (atRest && parsed.status.laserPower) m_guard.noteBeamLevel(*parsed.status.laserPower);
}

// Halted on the wire at once -- the same soft reset every other mid-job
// failure ends with -- but reported Faulted only on the next event-loop
// pass. pumpJobStream() runs INSIDE submit() for the first lines of a job,
// and Spooler::enqueue() records the job as active only after submit()
// returns: a jobFinished emitted from in here would reach the spooler
// before it had anything to finish, it would then mark the already-dead
// job active, and every later Submit would be refused as "already
// running". MachineController::submit() likewise sets Running after
// enqueue() returns and would overwrite a Faulted set from here. A real
// controller's error:/ALARM arrives asynchronously too, so the deferred
// report is simply the same shape that path already has.
void GrblSession::haltJobOnSafetyBlock(const machine::safety::Verdict& verdict, const QByteArray& line)
{
    haltStream();
    const QString reason = QStringLiteral("Safety layer stopped the job at \"%1\": %2")
        .arg(QString::fromUtf8(line).trimmed(), verdict.summary());
    qDebug() << "[GRBL]" << reason;
    const std::weak_ptr<CompiledJob> job = m_activeJob;
    QTimer::singleShot(0, this, [this, job, reason]() {
        // Still the same job: a Stop or a disconnect in between has
        // already reported an outcome of its own.
        if (!m_activeJob || m_activeJob != job.lock()) return;
        finishActiveJob(JobOutcome::Faulted);
        emit deviceError({reason, false, true});
    });
}
