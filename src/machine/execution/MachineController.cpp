#include "MachineController.hpp"

#include "cam/JobSnapshot.hpp"
#include "machine/controller/ControllerRegistry.hpp"
#include "machine/profile/MachineHardware.hpp" // machineOriginMarker()
#include "machine/profile/VirtualMachine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <variant>

namespace {
// The rate the motion feed publishes at. Deliberately unrelated to how often
// anything is ACQUIRED: a firmware's trace and a controller's status word
// arrive at their own cadences, and neither decides how smoothly a window
// draws.
constexpr int kMotionFrameMs = 33;
// A report cadence outside this range is treated as a hiccup rather than the
// new rhythm: one late status must not stretch the next move over a minute.
constexpr double kMinReportMs = 100.0;
constexpr double kMaxReportMs = 6000.0;
// How long teardown waits for a calculation to notice it was cancelled. Every
// stage of planJob()/compile() checks the flag, so this is orders of magnitude
// more than it needs -- it exists so a stage that cannot be interrupted at all
// (a dither of a very large image) cannot hold the application open for ever.
constexpr int kPlanJoinTimeoutMs = 5000;
// Above this many segments a plan is re-judged on the worker rather than on
// this thread: JobValidator walks every segment several times over (settings
// in use, motion bounds, per-segment limits), and a jog in Current Position
// mode re-judges the plan on every status report. Below it the walk is
// cheaper than the queued hop that would delegate it.
constexpr std::size_t kAsyncValidateSegments = 10000;

bool placementReferenceMatches(const machine::JobPlacement& a, const machine::JobPlacement& b)
{
    if (a.startFrom != b.startFrom || a.jobOrigin != b.jobOrigin) return false;
    if (a.startFrom == StartFrom::AbsoluteCoords) return true;
    return a.reference == b.reference && a.referenceAssumed == b.referenceAssumed;
}

bool validationContextMatches(const ValidationContext& a, const ValidationContext& b)
{
    return a.connected == b.connected
        && a.firmwareValidated == b.firmwareValidated
        && a.homed == b.homed
        && a.detectedMaxSpindleSpeed == b.detectedMaxSpindleSpeed
        && a.laserModeEnabled == b.laserModeEnabled
        && a.detectedMaxSpeedMmPerSec == b.detectedMaxSpeedMmPerSec
        && a.detectedMaxTravelXMm == b.detectedMaxTravelXMm
        && a.detectedMaxTravelYMm == b.detectedMaxTravelYMm
        && a.detectedHomingDirectionMask == b.detectedHomingDirectionMask
        && a.detectedWorkOffset == b.detectedWorkOffset
        && a.machineAlarmed == b.machineAlarmed
        && a.userOriginSet == b.userOriginSet
        && a.userOriginStale == b.userOriginStale
        && a.headPositionKnown == b.headPositionKnown;
}

bool capabilitiesMatch(const ControllerCapabilities& a, const ControllerCapabilities& b)
{
    return a.physicalHoming == b.physicalHoming
        && a.softLimits == b.softLimits
        && a.homing == b.homing
        && a.dynamicPowerMode == b.dynamicPowerMode
        && a.constantPowerMode == b.constantPowerMode
        && a.adjustablePower == b.adjustablePower
        && a.perSegmentPower == b.perSegmentPower
        && a.nativeArcs == b.nativeArcs
        && a.nativeCubics == b.nativeCubics
        && a.nativeRaster == b.nativeRaster
        && a.airAssist == b.airAssist;
}
} // namespace

MachineController::MachineController(QObject* parent) : QObject(parent)
{
    m_motionClock.start();
    m_motionTimer.setInterval(kMotionFrameMs);
    connect(&m_motionTimer, &QTimer::timeout, this, &MachineController::emitMotionFrame);
    // DELIBERATELY NOT STARTED HERE. It used to run for the controller's
    // whole life -- so that a machine being jogged, framed or homed got the
    // same picture as one burning -- and the price was 30 wake-ups a second
    // for the life of the application, each allocating a one-element
    // std::vector<MotionSample> and emitting it, with a disconnected
    // machine or one sitting in Idle. Interpolation is only meaningful
    // BETWEEN two different reported positions, so noteMotionReport() arms
    // it when there is a gap to fill and emitMotionFrame() stops it on the
    // frame that lands exactly on the second one. Every mover -- jog, frame,
    // home, burn -- reports a position, so none of them loses the feed.

    // THE DEVICE THREAD. Started here and joined in the destructor, so its
    // lifetime is this controller's and a session's thread affinity never
    // moves. The link is parentless on purpose: a QObject may not have a
    // parent on another thread, and this one is deleted by hand below, after
    // the thread it belongs to has stopped.
    m_link = new machine::DeviceLink();
    m_link->moveToThread(&m_linkThread);
    m_linkThread.setObjectName(QStringLiteral("hazor-device"));
    m_linkThread.start();

    // Every one of these crosses threads, so Qt queues it. All of them are
    // per-event or per-second -- a status report, a position, a progress
    // step, a lifecycle transition -- which is exactly the traffic §C.9 says
    // is cheap enough to enqueue. Nothing per-G-code-line is connected here;
    // see DeviceLink::wireSession() for the one lane that is gated instead.
    connect(m_link, &machine::DeviceLink::snapshotChanged,
            this, &MachineController::onDeviceSnapshot);
    // EVERY ONE OF THESE SLOTS OPENS WITH THE SAME LINE: a fact that does not
    // belong to the session this object last asked for is dropped. The hop is
    // queued, so a torn-down session's last status report, position, progress
    // step and job outcome are still in this thread's event queue when
    // setProfile()/connectToMachine() has already moved on -- and they used to
    // be applied to whatever came next. See DeviceLink::open().
    connect(m_link, &machine::DeviceLink::statusChanged, this,
            [this](MachineStatus status, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        // The controller's own account of whether it is alarm-locked.
        // JobValidator blocks submission on this, and `$X`/`$H` showing
        // up as a state that is no longer Alarm is what clears it.
        const bool wasAlarmed = m_alarmed;
        m_alarmed = status.major == MachineStatus::Major::Alarm;
        m_lastStatus = status;
        noteHomingProgress(status);
        // An alarm cleared via `$X`, or via a `$H` whose `ok` already ran
        // completeHoming() before this Idle report arrived, still left any
        // already-judged plan in Invalid until revalidated here.
        if (m_alarmed != wasAlarmed) revalidateIfJudged();
        emit statusChanged(status);
    });
    connect(m_link, &machine::DeviceLink::positionChanged, this,
            [this](geometry::PointUm position, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        noteHeadPosition(position);
        noteMotionReport(position);
        emit positionChanged(position);
    });
    connect(m_link, &machine::DeviceLink::zPositionChanged, this,
            [this](units::Micron deviceZ, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        emit zPositionChanged(deviceZ);
    });
    connect(m_link, &machine::DeviceLink::progressChanged, this,
            [this](int done, int total, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        emit progressChanged(done, total);
    });
    connect(m_link, &machine::DeviceLink::deviceError, this,
            [this](MachineError error, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        if (error.isAlarm) m_alarmed = true;
        // A fatal device condition has to take the lifecycle with it -- and
        // stand down any plan/compile still running on the worker so a result
        // computed before the alarm cannot overwrite Faulted or fire the laser.
        // The session's own finishActiveJob(Faulted) covers a job in
        // flight; this covers the rest -- an alarm raised while a plan
        // merely sits in Validated must clear that readiness too, or
        // Submit (enabled in exactly that state) stays clickable
        // against an alarmed controller. The terminal states are left
        // alone: a job that really did complete or abort did so.
        if (error.fatal) {
            cancelActivePlan();
            switch (m_state) {
                case JobLifecycleState::Idle:
                case JobLifecycleState::Completed:
                case JobLifecycleState::Aborted:
                case JobLifecycleState::Faulted:
                    break;
                default:
                    setState(JobLifecycleState::Faulted);
                    break;
            }
        } else if (error.isAlarm && submitPending()) {
            cancelActivePlan();
            setState(JobLifecycleState::Faulted);
        }
        emit deviceError(error);
    });
    connect(m_link, &machine::DeviceLink::protocolLine, this,
            [this](DeviceConsoleMessageKind kind, const QString& text, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        emit protocolLine(kind, text);
    });
    connect(m_link, &machine::DeviceLink::controllerReset, this, [this](quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        noteControllerReset();
    });
    connect(m_link, &machine::DeviceLink::homingFinished, this, [this](quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        completeHoming();
    });
    connect(m_link, &machine::DeviceLink::safetyEvent, this,
            [this](const machine::safety::SafetyEvent& event, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        emit safetyEvent(event);
    });
    connect(m_link, &machine::DeviceLink::jobFinished, this,
            [this](JobOutcome outcome, quint64 epoch) {
        // A job outcome from a session that is gone is the one of these that
        // did real damage: setProfile() leaves the lifecycle Idle, and a
        // queued Aborted from the machine just unplugged turned that into
        // Aborted on a machine that had never run anything.
        if (epoch != m_sessionEpoch) return;
        switch (outcome) {
            case JobOutcome::Completed: setState(JobLifecycleState::Completed); break;
            case JobOutcome::Aborted: setState(JobLifecycleState::Aborted); break;
            case JobOutcome::Faulted: setState(JobLifecycleState::Faulted); break;
        }
    });
    // The spooler refused the job after the queued hop, so the optimistic
    // Running set by submit() has to be taken back.
    connect(m_link, &machine::DeviceLink::jobRejected, this,
            [this](const QString& reason, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        setState(JobLifecycleState::Faulted);
        emit deviceError({reason, false, false});
    });
    // THE SESSION HELD THE MACHINE BY ITSELF -- today only for planner
    // starvation (GrblSession::noteStarvation()), which is a safety
    // condition, not a user action. The lifecycle has to agree with the
    // machine: the job is Paused, so Resume and Stop are the two buttons
    // the operator is offered, and the reason is said out loud.
    connect(m_link, &machine::DeviceLink::jobHeld, this,
            [this](const QString& reason, quint64 epoch) {
        if (epoch != m_sessionEpoch) return;
        if (m_state == JobLifecycleState::Running) setState(JobLifecycleState::Paused);
        // Not fatal: the job is held, not over, and Resume still works. The
        // notice reaches the status bar and the console through the same
        // handler every other device notice goes through.
        emit deviceError({reason, false, false});
    });
}

// Shuts both threads down in the one order that is safe. The planning worker
// goes first, because it is the one that can still be told to stop: it holds
// nothing but its own calculation, and anything it posts back from here on
// would be a queued call into a QObject that is being destroyed.
//
// The device then goes down in its own order: the session is closed ON ITS OWN
// THREAD (its timers may not be destroyed from here), then the loop is asked
// to quit -- which it processes AFTER the close, both being posted to the same
// queue -- and only once the thread has really stopped is the link deleted.
MachineController::~MachineController()
{
    cancelActivePlan();
    if (m_planContext) {
        // quit() exits the worker's event loop once any currently running
        // executePlan() unwinds (skipping queued superseded requests), so the
        // worker stops before m_planContext is destroyed. If a non-interruptible
        // stage outlasts the timeout, terminate() is followed by wait() so
        // ~QThread() never destroys a still-running thread.
        m_planThread.quit();
        if (!m_planThread.wait(kPlanJoinTimeoutMs)) {
            m_planThread.terminate();
            m_planThread.wait();
        }
        delete m_planContext;
        m_planContext = nullptr;
    }

    // Ask the link thread to close the session AND exit its own event loop from
    // inside the queued handler so link.close() is guaranteed to run on the
    // link thread before QThread::exec() returns (calling m_linkThread.quit()
    // immediately from the UI thread could exit the loop before the posted
    // close ran, leaving session timers to be destroyed from the wrong thread).
    onLink([epoch = m_sessionEpoch](machine::DeviceLink& link) {
        link.close(epoch);
        QThread::currentThread()->quit();
    });
    m_linkThread.wait();
    delete m_link;
}

void MachineController::setProfile(MachineProfile profile)
{
    // Not disconnectFromMachine(): the whole session goes, not just its
    // connection, and the link is the only one that may take it apart.
    //
    // THE EPOCH MOVES FIRST. Everything the outgoing session still has in
    // this thread's event queue is addressed to the old one, and the lines
    // below clear the mirror those facts would otherwise be written into --
    // so the bump has to happen before the clearing, not after it.
    ++m_sessionEpoch;
    onLink([epoch = m_sessionEpoch](machine::DeviceLink& link) { link.close(epoch); });
    // A plan for the machine that is being swapped out is worse than no plan:
    // it was generated, placed and judged against a profile that no longer
    // applies. Stopped rather than left to land on the new one.
    cancelActivePlan();
    const bool wasConnected = m_device.connection != ConnectionState::Disconnected;
    m_device = machine::DeviceSnapshot{};
    m_compiler.reset();

    m_profile = std::move(profile);
    m_backend = ControllerRegistry::instance().backendById(m_profile.backendId);
    refreshCapabilities();
    m_homed = false;
    m_homingSeen = false;
    m_alarmed = false;
    m_lastStatus = MachineStatus{};
    m_toolpath = std::make_shared<cam::Toolpath>();
    m_validation = ValidationResult{};
    m_placement = machine::JobPlacement{};
    m_placementDelta = geometry::PointUm{};
    // Both are facts about ONE machine's frame: a position reported by the
    // machine just left, an origin captured in it. Neither means anything
    // to the next one.
    m_lastPosition.reset();
    m_tracedMotion = false;
    m_hasMotionReport = false;
    m_lastEmittedLaserOn = false;
    // The machine the fallback feed was interpolating for is gone.
    m_motionTimer.stop();
    const bool hadOrigin = m_userOrigin.has_value();
    m_userOrigin.reset();
    m_userOriginStale = false;
    setState(JobLifecycleState::Idle);
    if (hadOrigin) emit userOriginChanged();
    // The machine just swapped out from under every view: the one that was
    // connected is gone whatever the next one does. Announced here rather
    // than left to the link's publication, which carries Disconnected and
    // would therefore look like no change at all against the mirror this
    // function has already cleared.
    if (wasConnected) emit connectionStateChanged(ConnectionState::Disconnected);
}

void MachineController::updateFirmwareSnapshot(const QHash<int, double>& firmwareValues,
                                               const QHash<int, double>& firmwareBackup,
                                               const QHash<int, QString>& firmwareTextValues,
                                               const QHash<int, QString>& firmwareTextBackup)
{
    if (machine::isVirtualMachine(m_profile.id))
        return;
    m_profile.firmwareValues = firmwareValues;
    m_profile.firmwareBackup = firmwareBackup;
    m_profile.firmwareTextValues = firmwareTextValues;
    m_profile.firmwareTextBackup = firmwareTextBackup;
    refreshCapabilities();
}

void MachineController::markCalibrationVerified()
{
    m_profile.calibration.verified = true;
}

void MachineController::connectToMachine()
{
    if (!m_backend) {
        emit deviceError({QStringLiteral("No backend selected for this machine"), false});
        return;
    }
    // open() is idempotent per profile in effect: the link closes whatever it
    // holds first, and a second Connect on the same machine therefore gets a
    // fresh session rather than a half-open one. Both calls go down the same
    // queue, so they cannot overtake each other.
    const IControllerBackend* backend = m_backend;
    MachineProfile profile = m_profile;
    DeviceConsoleLog* log = &m_consoleLog;
    machine::safety::SafetyPolicy policy = m_safetyPolicy;
    // A Connect on an already-connected machine is a RECONNECT: open()
    // replaces the session, so this is a new one and everything the old one
    // still owes this thread belongs to a machine that is gone.
    ++m_sessionEpoch;
    onLink([epoch = m_sessionEpoch, backend, profile = std::move(profile), log,
            policy = std::move(policy)](machine::DeviceLink& link) {
        link.open(epoch, backend, profile, log, policy);
        link.connectDevice();
    });
    // The outgoing session's teardown signals (controllerReset,
    // jobFinished(Aborted)) carry the old epoch and will be dropped, so the
    // facade itself clears the status/lifecycle of the connection being replaced.
    m_alarmed = false;
    m_lastStatus = MachineStatus{};
    if (m_state == JobLifecycleState::Queued
        || m_state == JobLifecycleState::Running
        || m_state == JobLifecycleState::Paused) {
        setState(JobLifecycleState::Aborted);
    }
    // Mirrored at once, which is the same move submit() makes with Running:
    // three Connect/Disconnect buttons read connectionState() on the very
    // next line, and the answer owed them is the state they just asked for,
    // not the one a queued publication confirms a moment later. Validating is
    // what the session itself will report for its handshake, so there is no
    // flicker -- and if the port could not be opened at all, the link's
    // publication carries Disconnected and corrects this.
    //
    // Through Disconnected first, because open() above replaces whatever
    // session was there: a Connect on an already-connected machine is a
    // RECONNECT, and homing, the last reported position and the user
    // origin's provenance are facts about the connection that just ended.
    // The link coalesces its close and its open into one publication, so the
    // Disconnected in between is never published and has to be stated here.
    noteRequestedConnection(ConnectionState::Disconnected);
    noteRequestedConnection(ConnectionState::Validating);
}

void MachineController::setSafetyPolicy(const machine::safety::SafetyPolicy& policy)
{
    m_safetyPolicy = policy;
    onLink([policy](machine::DeviceLink& link) { link.setSafetyPolicy(policy); });
}

// Mirrored at once for the same reason connectToMachine() is: three
// Disconnect buttons read connectionState() on the next line. The link's own
// publication then carries Disconnected too and is dropped as no change, so
// the UI hears this exactly once.
void MachineController::disconnectFromMachine()
{
    onLink([](machine::DeviceLink& link) { link.disconnectDevice(); });
    noteRequestedConnection(ConnectionState::Disconnected);
}

// A transition this object ASKED FOR, applied to the mirror before the link
// has acted on it -- see connectToMachine(). Everything a disconnect
// invalidates is handled by noteConnectionChange(), the same path a drop the
// DEVICE reported goes through, so the two cannot diverge.
void MachineController::noteRequestedConnection(ConnectionState state)
{
    if (m_device.connection == state) return;
    m_device.connection = state;
    noteConnectionChange(state);
}

// The three facts that decide whether a command can be sent at all, every
// one of them mirrored (see the header).
bool MachineController::canCommandMachine() const
{
    if (m_device.connection != ConnectionState::Ready) return false;
    switch (m_state) {
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            return false; // a job owns the channel -- see GrblSession::frame()
        default:
            return true;
    }
}

bool MachineController::sendConsoleCommand(const QString& command)
{
    // The two refusals that are not about the device at all: a blank line,
    // and a line carrying its own terminator (which would desynchronise the
    // flow-control window by earning two replies for one entry).
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QLatin1Char('\n'))
        || trimmed.contains(QLatin1Char('\r'))) {
        return false;
    }
    if (!canCommandMachine()) return false;
    onLink([trimmed](machine::DeviceLink& link) { link.sendConsoleCommand(trimmed); });
    return true;
}

// The mode's reference point, from the facts this controller holds, with the
// fallbacks a missing fact forces (feat-audid-origin.md §1):
//
//   AbsoluteCoords   no reference needed; the design is cut where drawn.
//   UserOrigin       the captured origin -- or, with none captured, the
//                    machine's origin corner (as is standard in popular laser
//                    software for a GCode device whose origin was never set).
//   CurrentPosition  the last reported position -- or, with none (the
//                    preview of a disconnected machine), the user origin if
//                    there is one, else the origin corner.
//
// Either fallback marks the placement assumed, which the validator and the
// preview say out loud. The head's start point is the reported position
// when there is one; otherwise the mode's own reference, since that is
// where "Go to origin" or the operator will have put it -- and the origin
// corner for Absolute Coords, where it used to be unconditionally.
machine::JobPlacement MachineController::resolvePlacement() const
{
    machine::JobPlacement placement;
    placement.startFrom = m_profile.user.startFrom;
    placement.jobOrigin = m_profile.user.jobOrigin;
    const geometry::PointUm home = machineOriginMarker(m_profile.hardware, m_profile.user).home;

    // Did the reference fall all the way back to the origin CORNER, as
    // opposed to a point the user actually put somewhere? That distinction
    // decides the anchor below, and only the corner case needs it.
    bool assumedCorner = false;

    switch (placement.startFrom) {
        case StartFrom::AbsoluteCoords:
            placement.reference = home;
            break;
        case StartFrom::UserOrigin:
            if (m_userOrigin) {
                placement.reference = *m_userOrigin;
            } else {
                placement.reference = home;
                placement.referenceAssumed = true;
                assumedCorner = true;
            }
            break;
        case StartFrom::CurrentPosition:
            if (m_lastPosition) {
                placement.reference = *m_lastPosition;
            } else if (m_userOrigin) {
                // A user origin is a point the operator chose, so the
                // profile's Job Origin still means something against it.
                placement.reference = *m_userOrigin;
                placement.referenceAssumed = true;
            } else {
                placement.reference = home;
                placement.referenceAssumed = true;
                assumedCorner = true;
            }
            break;
    }

    // A fallback onto the origin corner cannot honour an arbitrary Job Origin
    // (anchoring a Center job on a corner puts three quarters of it off the
    // bed). Pick the job-origin corner that matches WHICH bed corner `home`
    // actually sits at in work space: on BottomLeft (the GRBL diode default)
    // `home` is (0, bedH), so TopLeft would push the entire job off the bottom
    // of the bed, whereas BottomLeft keeps it on the bed.
    if (assumedCorner) {
        const bool right = m_profile.hardware.bed.widthUm > 0
            && home.x > m_profile.hardware.bed.widthUm / 2;
        const bool bottom = m_profile.hardware.bed.heightUm > 0
            && home.y > m_profile.hardware.bed.heightUm / 2;
        if (bottom)
            placement.jobOrigin = right ? cam::JobOrigin::BottomRight : cam::JobOrigin::BottomLeft;
        else
            placement.jobOrigin = right ? cam::JobOrigin::TopRight : cam::JobOrigin::TopLeft;
        // When a keep-out margin is configured, `home` (device 0,0) sits
        // outside usableWorkArea() by the margin; snap the fallback onto the
        // matching corner of the usable area so offline previews stay valid.
        const geometry::RectUm usable =
            makeMachineView(m_profile.hardware, m_profile.user).usableWorkArea();
        if (!usable.isEmpty()) {
            placement.reference = {
                right ? usable.right : usable.left,
                bottom ? usable.bottom : usable.top,
            };
        }
    }

    placement.headPositionKnown = m_lastPosition.has_value();
    placement.headStart = m_lastPosition.value_or(
        placement.startFrom == StartFrom::AbsoluteCoords ? home : placement.reference);
    return placement;
}

// ---------------------------------------------------------------------------
// THE PLANNING PIPELINE
//
// Stage 1 here, stages 3-5 on the worker, and one generation counter deciding
// which results are still wanted. See the class comment for why.
// ---------------------------------------------------------------------------

// Everything the worker is judged against, read while this thread still can.
// refreshCapabilities() first, because a live session's $20/$22 refinements
// are part of what a plan is validated against and the backend's own table
// does not carry them.
ValidationContext MachineController::buildValidationContext()
{
    refreshCapabilities();
    ValidationContext context;
    context.connected = connectionState() != ConnectionState::Disconnected;
    context.firmwareValidated = firmwareInfo().validated;
    context.homed = m_homed;
    context.detectedMaxSpindleSpeed = resolveMaxSpindleSpeedS();
    context.laserModeEnabled = resolveLaserModeEnabled();
    context.detectedMaxSpeedMmPerSec = resolveMaxSpeedMmPerSec();
    context.detectedMaxTravelXMm = resolveTracked(&ControllerSettingsSnapshot::maxTravelXMm);
    context.detectedMaxTravelYMm = resolveTracked(&ControllerSettingsSnapshot::maxTravelYMm);
    context.detectedHomingDirectionMask =
        resolveTracked(&ControllerSettingsSnapshot::homingDirectionMask);
    // Live-only, deliberately: a work offset is session state (the operator
    // can change it with one G92), never something a profile can remember
    // between runs the way a $-setting is.
    if (m_device.connection == ConnectionState::Ready)
        context.detectedWorkOffset = m_device.workOffset;
    context.machineAlarmed = m_alarmed;
    context.userOriginSet = m_userOrigin.has_value();
    context.userOriginStale = m_userOriginStale;
    context.headPositionKnown = m_lastPosition.has_value();
    return context;
}

MachineController::PlanRequest MachineController::capturePlanInputs(PlanIntent intent)
{
    PlanRequest request;
    request.intent = intent;
    request.profile = m_profile;
    request.placement = resolvePlacement();
    request.overlapRemoval = m_overlapRemoval;
    request.context = buildValidationContext();
    // After buildValidationContext(), which is what refreshes it.
    request.capabilities = m_capabilities;
    return request;
}

void MachineController::startPlan(PlanRequest request)
{
    // Supersedes whatever was running. The old calculation is told to stop and
    // its result will be dropped by the generation check on the way back; it is
    // NOT waited for, which is the whole point of the arrangement.
    cancelActivePlan();

    if (!m_planContext) {
        m_planContext = new QObject();
        m_planContext->moveToThread(&m_planThread);
        m_planThread.setObjectName(QStringLiteral("hazor-cam-worker"));
        m_planThread.start();
        // Below the UI: the window the operator is looking at (and the
        // viewport drawing the machine in it) must still get its frames while
        // a job is being generated.
        m_planThread.setPriority(QThread::LowPriority);
    }

    auto run = std::make_shared<PlanRun>();
    run->generation = ++m_planGeneration;
    run->intent = request.intent;
    m_activePlan = run;
    // A revalidation is not a new plan: the plan on screen is still the plan
    // on screen while it is being re-judged, and announcing Planning would
    // grey out Submit (and blink the Burn workspace's status card) on every
    // status report that moved the head.
    if (request.intent != PlanIntent::Revalidate)
        setState(JobLifecycleState::Planning);

    QMetaObject::invokeMethod(
        m_planContext,
        [this, req = std::move(request), run]() mutable { executePlan(std::move(req), run); },
        Qt::QueuedConnection);
}

bool MachineController::submitPending() const
{
    return m_activePlan && m_activePlan->intent == PlanIntent::Submit;
}

void MachineController::cancelActivePlan()
{
    // The generation moves on whether or not anything is running, so a result
    // already on its way back is ignored as well.
    ++m_planGeneration;
    if (m_activePlan) {
        m_activePlan->cancel.store(true, std::memory_order_relaxed);
        m_activePlan.reset();
    }
}

// RUNS ON THE PLANNING WORKER. Nothing here reads this object: `request` is
// plain data copied out of the UI thread, and every report back is a queued
// lambda that re-checks the generation on the other side.
void MachineController::executePlan(PlanRequest request, std::shared_ptr<PlanRun> run)
{
    const auto cancelled = [&run]() { return run->cancel.load(std::memory_order_relaxed); };
    const quint64 generation = run->generation;
    const auto post = [this, generation](auto&& body) {
        QMetaObject::invokeMethod(
            this,
            [this, generation, body = std::forward<decltype(body)>(body)]() mutable {
                // A result for a request that has since been superseded or
                // cancelled is not applied: m_planGeneration is the only
                // authority on which calculation anyone is still waiting for.
                if (generation == m_planGeneration && m_activePlan)
                    body();
            },
            Qt::QueuedConnection);
    };

    PlanOutcome outcome;
    if (request.prepared) {
        // Already planned -- by the Preview's worker (submitPrepared) or by an
        // earlier call here (a revalidation). Taken as it stands: rebuilding it
        // is precisely what this path exists to avoid.
        outcome.toolpath = request.prepared;
        outcome.placementDelta = request.preparedDelta;
    } else {
        // Stages 3-4, placed and sequenced by the ONE function the preview also
        // runs (machine::planJob), so a Burn and a Preview of the same document
        // are the same job -- including where it lands.
        outcome.toolpath = std::make_shared<cam::Toolpath>(
            machine::planJob(request.snapshot, request.profile, request.placement,
                             request.overlapRemoval, &run->cancel, &outcome.placementDelta));
    }
    if (cancelled())
        return;

    // Judged even when the toolpath came out empty, so the panel listing the
    // issues says WHY planning produced nothing (e.g. every assigned object
    // sat outside the work area) instead of showing an earlier plan's verdict.
    outcome.validation = JobValidator::validate(*outcome.toolpath, request.profile,
                                                request.capabilities, request.context);
    if (cancelled())
        return;

    if (request.intent == PlanIntent::Submit && !outcome.toolpath->segments.empty()
        && outcome.validation.isValid()) {
        // Announced before it starts rather than after it finishes: compiling a
        // dithered photograph is millions of lines, and the operator is in
        // front of a panel that has to say what is happening.
        post([this]() { setState(JobLifecycleState::Compiling); });
        if (!request.compiler) {
            // Refused with a reason rather than a null job and a blank
            // message: createCompiler() answered nothing for this family.
            outcome.compileError =
                QStringLiteral("This machine's controller family cannot compile a job");
        } else {
            // The toolpath goes over by shared_ptr, not by reference: the
            // compiled stream reads it line by line for the whole length of
            // the burn (§C.6), so it shares this plan's toolpath instead of
            // copying a job that can hold millions of segments.
            const CompileResult compiled =
                request.compiler->compile(outcome.toolpath, request.profile, &run->cancel);
            if (cancelled())
                return;
            outcome.job = compiled.job;
            outcome.compileError = compiled.errorMessage;
        }
    }

    post([this, request = std::move(request), outcome = std::move(outcome)]() mutable {
        applyPlan(request, std::move(outcome));
    });
}

void MachineController::applyPlan(const PlanRequest& request, PlanOutcome outcome)
{
    // This run is over, whatever the verdict below is.
    m_activePlan.reset();

    if (request.intent == PlanIntent::Revalidate) {
        // A verdict is only worth applying to the plan it was asked about: a
        // run that started, or a plan that was dropped, owns the lifecycle now.
        switch (m_state) {
            case JobLifecycleState::Planned:
            case JobLifecycleState::Validated:
            case JobLifecycleState::Invalid:
                break;
            default:
                return;
        }
        m_validation = std::move(outcome.validation);
        const JobLifecycleState next =
            m_validation.isValid() ? JobLifecycleState::Validated : JobLifecycleState::Invalid;
        // Always announced, even when the verdict stands -- see revalidate().
        if (m_state == next) emit lifecycleStateChanged(m_state);
        else setState(next);
        return;
    }

    m_toolpath = std::move(outcome.toolpath);
    m_placement = request.placement;
    m_placementDelta = outcome.placementDelta;
    m_validation = std::move(outcome.validation);

    if (m_toolpath->segments.empty()) {
        setState(JobLifecycleState::PlanFailed);
        switch (request.intent) {
            case PlanIntent::Frame:
                // With nothing planned the outline is four copies of (0,0),
                // i.e. five rapids to the origin corner with no indication
                // that it traced nothing at all.
                emit deviceError({!m_toolpath->outOfWorkAreaObjects.empty()
                    ? QStringLiteral("Nothing to frame -- all assigned objects are outside the "
                                     "work area. Only objects inside the work area are calculated")
                    : QStringLiteral("Nothing to frame -- add an operation with objects assigned "
                                     "to it"), false});
                break;
            case PlanIntent::Submit:
                emit deviceError({QStringLiteral(
                    "This job cannot run yet -- see the validation issues listed below"), false});
                break;
            default:
                break;
        }
        return;
    }

    if (request.intent == PlanIntent::Submit) {
        // No Planned/Validated hop on the way to a run: the lifecycle already
        // said Compiling while the worker was compiling, and walking it
        // backwards through Planned would blink every panel reading it.
        dispatchSubmit(request, outcome);
        return;
    }

    setState(JobLifecycleState::Planned);

    // Placement or session facts (homing, alarm, work offset, user origin,
    // head position in Current Position mode) may have moved while the worker
    // was calculating. Reconcile against the live state before announcing
    // Validated/Invalid or framing so a plan never lands stale.
    const machine::JobPlacement nowPlacement = resolvePlacement();
    const bool placementDrifted = !placementReferenceMatches(request.placement, nowPlacement);
    const ValidationContext nowContext = buildValidationContext();
    const bool contextDrifted = !validationContextMatches(request.context, nowContext)
        || !capabilitiesMatch(request.capabilities, m_capabilities);

    if (placementDrifted)
        placePlanAt(nowPlacement);

    if (request.intent == PlanIntent::Frame) {
        if (placementDrifted || contextDrifted) {
            if (m_toolpath->segments.size() > kAsyncValidateSegments) {
                PlanRequest retry = capturePlanInputs(PlanIntent::Frame);
                retry.placement = m_placement;
                retry.prepared = m_toolpath;
                retry.preparedDelta = m_placementDelta;
                retry.frameFeedMmPerMin = request.frameFeedMmPerMin;
                startPlan(std::move(retry));
                return;
            }
            computeValidation();
        }
        setState(m_validation.isValid() ? JobLifecycleState::Validated
                                        : JobLifecycleState::Invalid);
        dispatchFrame(request);
        return;
    }

    if (placementDrifted || contextDrifted) {
        revalidate();
        return;
    }

    setState(m_validation.isValid() ? JobLifecycleState::Validated
                                    : JobLifecycleState::Invalid);
}

// Everything below is re-checked HERE rather than where the request was made:
// planning takes as long as it takes, and what the machine was doing when the
// button was pressed is not what it is doing now.
void MachineController::dispatchFrame(const PlanRequest& request)
{
    // Framing drives the gantry: it needs a machine that has finished its
    // handshake, which is the same proof canCommandMachine() answers for every
    // other manual verb. Said out loud rather than returned silently -- the
    // button is reachable from the menu whether or not anything is connected,
    // and a no-op looks like a bug.
    if (!canCommandMachine()) {
        emit deviceError({m_device.connection != ConnectionState::Ready
            ? QStringLiteral("Connect the machine before framing a job")
            : QStringLiteral("The machine is running a job -- wait for it to finish before "
                             "framing"), false});
        return;
    }
    if (m_alarmed || m_lastStatus.major == MachineStatus::Major::Alarm) {
        emit deviceError({QStringLiteral(
            "The controller is in an alarm state -- clear it before framing a job"), false});
        return;
    }
    // Ungated it traced the outline of an OUT-OF-BOUNDS job just as readily as
    // a legal one -- a gantry crash on a machine without soft limits, from the
    // button an operator is most likely to press before a run.
    if (!m_validation.isValid()) {
        emit deviceError({QStringLiteral(
            "This job cannot be framed yet -- see the validation issues listed below"), false});
        return;
    }

    const std::array<geometry::PointUm, 4> outline = m_toolpath->outline;
    // In Current Position mode, return the head to its starting reference point
    // after closing the frame loop: leaving it parked at outline[0] (top-left
    // of the bounding box) would shift the job by (TopLeft - JobOrigin) as soon
    // as the next status report arrived.
    const std::optional<geometry::PointUm> returnTo =
        (m_placement.startFrom == StartFrom::CurrentPosition && m_placement.headPositionKnown)
            ? std::make_optional(m_placement.reference)
            : std::nullopt;
    const std::optional<double> feed = request.frameFeedMmPerMin;
    onLink([outline, returnTo, feed](machine::DeviceLink& link) {
        link.frame(outline, returnTo, feed);
    });
    emit frameDispatched();
}

void MachineController::dispatchSubmit(const PlanRequest& request, PlanOutcome& outcome)
{
    if (!m_validation.isValid()) {
        setState(JobLifecycleState::Invalid);
        emit deviceError({QStringLiteral(
            "This job cannot run yet -- see the validation issues listed below"), false});
        return;
    }
    // Re-check live machine state right before sending bytes to the device
    // thread: the worker validated against a snapshot taken before planning
    // and compiling, and connection, alarm, status, work offset, or placement
    // may have changed while the worker was running.
    if (m_device.connection != ConnectionState::Ready) {
        setState(JobLifecycleState::Invalid);
        revalidate();
        emit deviceError({QStringLiteral(
            "The machine is no longer connected -- the job was not started"), false});
        return;
    }
    if (m_alarmed || m_lastStatus.major == MachineStatus::Major::Alarm) {
        setState(JobLifecycleState::Invalid);
        revalidate();
        emit deviceError({QStringLiteral(
            "The controller is in an alarm state -- clear it before starting a job"), false});
        return;
    }
    // A job may only start from Idle: streamed into a homing or running machine
    // the lines are simply not answered, and the ack watchdog reports a stall
    // that never happened.
    if (m_lastStatus.major != MachineStatus::Major::Idle) {
        setState(JobLifecycleState::Validated);
        emit deviceError({QStringLiteral("The machine is %1 -- wait for it to finish before "
                                         "starting a job").arg(m_lastStatus.minor.isEmpty()
                                            ? QStringLiteral("busy") : m_lastStatus.minor), false});
        return;
    }
    const machine::JobPlacement nowPlacement = resolvePlacement();
    const bool placementChanged = !placementReferenceMatches(request.placement, nowPlacement);
    const bool workOffsetChanged = m_device.workOffset != request.context.detectedWorkOffset;
    if (placementChanged || workOffsetChanged) {
        setState(JobLifecycleState::Planned);
        if (placementChanged) placePlanAt(nowPlacement);
        revalidate();
        emit deviceError({QStringLiteral(
            "Machine position or placement changed while preparing the job -- start again to "
            "use the new position"), false});
        return;
    }
    if (!outcome.job) {
        setState(JobLifecycleState::CompileFailed);
        emit deviceError({outcome.compileError, false});
        return;
    }

    setState(JobLifecycleState::Compiled);
    setState(JobLifecycleState::Queued);
    // The job's bytes cross to the device thread here, and only here. What
    // crosses is a shared_ptr<CompiledJob> whose stream is a self-contained
    // line list (GrblChunkSource), so nothing on this side may read or write
    // it afterwards -- and nothing does: the compiled job is not kept.
    //
    // Running is set optimistically, before the link has it: the button has
    // to close and the panel has to say so without waiting a round trip. A
    // refusal comes back as jobRejected and takes the lifecycle to Faulted.
    onLink([job = outcome.job](machine::DeviceLink& link) { link.submit(job); });
    setState(JobLifecycleState::Running);
}

void MachineController::plan(const Document& document)
{
    // A run in flight owns the lifecycle and the toolpath the Spooler is
    // streaming. plan() had no guard of its own, so every caller had to
    // remember one (BurnWorkspaceScreen did; MainWindow did not).
    switch (m_state) {
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            return;
        default:
            break;
    }
    // A job already on its way to the machine is not superseded by a
    // read-only plan: startPlan() would cancel the calculation the operator
    // is waiting on and the run would simply never start.
    if (submitPending()) return;

    PlanRequest request = capturePlanInputs(PlanIntent::PlanOnly);
    // Stage 1 reads the live Document, so it has to happen here (§C.9).
    // Filtered to the document's canvas/work area so off-canvas objects are
    // never calculated or burned.
    request.snapshot = cam::resolveJobSnapshot(document, 50, cam::documentWorkAreaUm(document));
    startPlan(std::move(request));
}

// A plan is placed when it is made, but the facts it was placed from can move
// under it: the operator switches Start From, captures a new origin, or jogs
// the head in Current Position mode. Dropping the plan would grey out Frame
// and Submit after every jog; rebuilding it needs the Document, which this
// controller never holds. Translating it is exact -- placement is a pure
// shift of a built toolpath (cam::translateToolpath), so moving it from the
// old reference to the new one yields the same toolpath plan() would have
// produced now -- and cheap enough to do on every status report.
void MachineController::replacePlan()
{
    if (m_toolpath->segments.empty() || m_toolpath->bounds.isEmpty()) return;
    switch (m_state) {
        case JobLifecycleState::Planned:
        case JobLifecycleState::Validated:
        case JobLifecycleState::Invalid:
            break;
        default:
            return; // a run in flight, or nothing planned, owns the lifecycle
    }

    placePlanAt(resolvePlacement());
    revalidate();
}

void MachineController::placePlanAt(const machine::JobPlacement& placement)
{
    geometry::RectUm unplaced = m_toolpath->bounds;
    unplaced.left -= m_placementDelta.x;
    unplaced.right -= m_placementDelta.x;
    unplaced.top -= m_placementDelta.y;
    unplaced.bottom -= m_placementDelta.y;
    const geometry::PointUm delta = machine::placementDelta(unplaced, placement);

    // Nothing moved: the plan is already where a job would be placed now, and
    // the copy below must not be paid to find that out. The common case by
    // far -- every status report in Current Position mode lands here. The
    // reference is compared as well as the shift because it is what the
    // Current Position return-to-start Goto carries, and two different
    // references can yield the same shift once the anchor moves with them.
    if (delta == m_placementDelta && placement.startFrom == m_placement.startFrom
        && placement.reference == m_placement.reference) {
        m_placement = placement;
        return;
    }

    // m_toolpath is shared_ptr<const Toolpath> so a worker reading it (or a
    // caller that handed it to submitPrepared()) can never race with a
    // translation here. The fast-path above already returned when nothing
    // moved; only an actual shift pays for a new copy.
    auto moved = std::make_shared<cam::Toolpath>(*m_toolpath);

    cam::translateToolpath(*moved, delta - m_placementDelta);
    const auto isReturnGoto = [](const cam::SegmentRecord& rec) {
        if (rec.settings.value != std::numeric_limits<std::uint32_t>::max()) return false;
        const auto* op = std::get_if<cam::ControlOp>(&rec.geom);
        return op && op->kind == cam::ControlOp::Goto;
    };
    if (m_placement.startFrom == StartFrom::CurrentPosition
        && placement.startFrom != StartFrom::CurrentPosition
        && !moved->segments.empty() && isReturnGoto(moved->segments.back())) {
        moved->segments.pop_back();
    } else if (placement.startFrom == StartFrom::CurrentPosition
               && !moved->segments.empty()) {
        if (isReturnGoto(moved->segments.back())) {
            std::get<cam::ControlOp>(moved->segments.back().geom).at = placement.reference;
        } else {
            cam::SegmentRecord ret;
            cam::ControlOp go;
            go.kind = cam::ControlOp::Goto;
            go.at = placement.reference;
            ret.geom = go;
            ret.settings = cam::SettingsIndex{std::numeric_limits<std::uint32_t>::max()};
            moved->segments.push_back(ret);
        }
    }
    m_toolpath = std::move(moved);
    m_placementDelta = delta;
    m_placement = placement;
}

void MachineController::noteHeadPosition(geometry::PointUm position)
{
    const bool changed = !m_lastPosition || *m_lastPosition != position;
    m_lastPosition = position;
    // Only Current Position places from the head; the other modes merely
    // sequence from it, and re-sequencing a plan for a few millimetres of
    // jog is not worth re-judging it over. The first report after a
    // connection counts as a change: it is what unblocks a Current Position
    // plan that was validated -- and refused -- without one.
    if (changed && m_profile.user.startFrom == StartFrom::CurrentPosition) replacePlan();
}

void MachineController::noteMotion(const std::vector<MotionSample>& samples)
{
    if (samples.empty()) return;

    // Latched rather than timed out: a machine that has shown it reports its
    // own motion keeps the floor even while it is standing still, because a
    // trace produces nothing at all when nothing moves. Falling back in those
    // gaps would splice a second-old status report into the middle of a run
    // and draw the head jumping backwards.
    m_tracedMotion = true;
    // ...which also makes the fallback's timer dead weight: the machine has
    // a feed of its own and nothing will read another interpolated frame.
    m_motionTimer.stop();

    emit motion(samples);
}

void MachineController::noteMotionReport(geometry::PointUm position)
{
    const bool firstReport = !m_hasMotionReport;
    if (m_hasMotionReport) {
        const double elapsed = static_cast<double>(m_sinceReport.elapsed());
        if (elapsed >= kMinReportMs && elapsed <= kMaxReportMs) m_reportIntervalMs = elapsed;
        // Wherever the interpolation had got to is where the next one starts,
        // so a correction does not snap the head backwards.
        m_motionFrom = m_motionTo;
    } else {
        m_motionFrom = position;
    }

    m_motionTo = position;
    m_hasMotionReport = true;
    m_sinceReport.restart();

    // ARMED ONLY WHEN THERE IS SOMETHING TO SAY. Two identical reports in a
    // row are a machine standing still, and interpolating between a point
    // and itself is 30 allocations a second to redraw the head where it
    // already is. Two exceptions: the first report (which puts the head on
    // screen at all) and a beam on/off transition at a stationary head (a
    // Fire pulse or the Idle report right after a burn ends) -- both arm one
    // frame, and emitMotionFrame() stops itself on that frame.
    //
    // isActive() rather than an unconditional start() so a report arriving
    // mid-interpolation does not push the next frame a full interval out.
    const bool laserOnNow = m_lastStatus.laserPower.value_or(0.0) > 0.0;
    const bool laserChanged = laserOnNow != m_lastEmittedLaserOn;
    if (!m_tracedMotion && (firstReport || m_motionFrom != m_motionTo || laserChanged)
        && !m_motionTimer.isActive())
        m_motionTimer.start();
}

void MachineController::emitMotionFrame()
{
    if (m_tracedMotion || !m_hasMotionReport) {
        m_motionTimer.stop();
        return;
    }

    // Strictly between the two reported points: at t = 1 the head sits exactly
    // where the controller last said it was, and it waits there rather than
    // being extrapolated somewhere the machine never claimed to be.
    const double t = std::clamp(
        static_cast<double>(m_sinceReport.elapsed()) / m_reportIntervalMs, 0.0, 1.0);

    MotionSample sample;
    sample.seconds = static_cast<double>(m_motionClock.elapsed()) / 1000.0;
    sample.pos = {m_motionFrom.x
                      + static_cast<units::Micron>(std::llround((m_motionTo.x - m_motionFrom.x) * t)),
                  m_motionFrom.y
                      + static_cast<units::Micron>(std::llround((m_motionTo.y - m_motionFrom.y) * t))};
    // The only thing that separates a cut from a rapid through the same point.
    // GRBL's FS field is the same scale the trace reports power on.
    sample.power = m_lastStatus.laserPower.value_or(0.0);
    sample.laserOn = sample.power > 0.0;
    m_lastEmittedLaserOn = sample.laserOn;

    emit motion(std::vector<MotionSample>{sample});

    // The frame above is the one that lands exactly on m_motionTo (or the one
    // frame emitted for a stationary first/laser-change report). There is
    // nothing left to interpolate until the next report, so the timer goes
    // quiet -- a connected machine sitting in Idle costs no CPU at all.
    if (t >= 1.0 || m_motionFrom == m_motionTo) m_motionTimer.stop();
}

void MachineController::setOverlapRemoval(const cam::OverlapRemovalSettings& settings)
{
    if (m_overlapRemoval == settings) return;
    m_overlapRemoval = settings;
    // The plan goes, not just its placement: this decides which segments
    // exist, and the only thing that can answer that again is the Document,
    // which this controller never holds.
    invalidatePlan();
}

void MachineController::setPlacement(StartFrom startFrom, cam::JobOrigin jobOrigin)
{
    if (m_profile.user.startFrom == startFrom && m_profile.user.jobOrigin == jobOrigin) return;
    m_profile.user.startFrom = startFrom;
    m_profile.user.jobOrigin = jobOrigin;
    replacePlan();
}

MachineController::OfflineRequest MachineController::prepareOffline(const Document& document)
{
    OfflineRequest request;

    if (!m_backend) {
        request.errorMessage = QStringLiteral("This machine has no controller backend");
        return request;
    }

    // Stage 1 reads the live Document, so it has to happen here (§C.9). What
    // it produces is plain data, safe to hand to a worker. Filtered to the
    // canvas/work area to match plan(), so Preview never calculates off-canvas
    // objects.
    request.snapshot = cam::resolveJobSnapshot(document, 50, cam::documentWorkAreaUm(document));

    // Merge live controller settings into the offline copy for non-virtual
    // machines (never mutating the virtual machine's built-in profile): a
    // connected board's `$30/$31/$32/$110/$111/$120/$121/$130/$131/$11/$12`
    // are fresher than whatever was last saved to the profile, and both
    // GrblCompiler and SimProvisioning read them off `request.profile`.
    request.profile = m_profile;
    request.overlapRemoval = m_overlapRemoval;
    request.machineConnected = m_device.connection != ConnectionState::Disconnected;
    if (m_device.connection == ConnectionState::Ready) {
        request.workOffset = m_device.workOffset;
        if (m_device.settings.maxSpindleSpeed.isUsableForGcode())
            m_profile.controllerSettings.maxSpindleSpeed = m_device.settings.maxSpindleSpeed;

        if (!machine::isVirtualMachine(request.profile.id)) {
            const auto mergeTracked = [](auto& dst, const auto& live) {
                if (live.isUsableForGcode()) dst = live;
            };
            mergeTracked(request.profile.controllerSettings.maxSpindleSpeed,
                         m_device.settings.maxSpindleSpeed);
            mergeTracked(request.profile.controllerSettings.minSpindleSpeed,
                         m_device.settings.minSpindleSpeed);
            mergeTracked(request.profile.controllerSettings.laserMode,
                         m_device.settings.laserMode);
            mergeTracked(request.profile.controllerSettings.maxTravelXMm,
                         m_device.settings.maxTravelXMm);
            mergeTracked(request.profile.controllerSettings.maxTravelYMm,
                         m_device.settings.maxTravelYMm);
            mergeTracked(request.profile.controllerSettings.maxFeedXMmPerMin,
                         m_device.settings.maxFeedXMmPerMin);
            mergeTracked(request.profile.controllerSettings.maxFeedYMmPerMin,
                         m_device.settings.maxFeedYMmPerMin);
            mergeTracked(request.profile.controllerSettings.homingDirectionMask,
                         m_device.settings.homingDirectionMask);
            for (auto it = m_device.firmwareValues.constBegin();
                 it != m_device.firmwareValues.constEnd(); ++it) {
                request.profile.firmwareValues.insert(it.key(), it.value());
            }
        } else if (m_device.settings.maxSpindleSpeed.isUsableForGcode()) {
            request.profile.controllerSettings.maxSpindleSpeed = m_device.settings.maxSpindleSpeed;
        }
    }

    request.compiler = std::shared_ptr<IJobCompiler>(m_backend->createCompiler());
    request.placement = resolvePlacement();

    return request;
}

// The live reading if the session has one, else whatever the profile last
// verified -- the same preference order resolveMaxSpindleSpeedS() and
// resolveLaserModeEnabled() apply by hand, as a member pointer so a new
// setting does not need a fourth copy of it.
std::optional<double> MachineController::resolveTracked(
    TrackedValue<double> ControllerSettingsSnapshot::* field) const
{
    if (m_device.connection == ConnectionState::Ready) {
        const auto& live = m_device.settings.*field;
        if (live.isUsableForGcode()) return live.value;
    }
    const auto& saved = m_profile.controllerSettings.*field;
    if (saved.isUsableForGcode()) return saved.value;
    return std::nullopt;
}

std::optional<double> MachineController::resolveMaxSpindleSpeedS() const
{
    if (m_device.connection == ConnectionState::Ready) {
        const auto live = m_device.settings.maxSpindleSpeed;
        if (live.isUsableForGcode()) return live.value;
    }
    const auto& saved = m_profile.controllerSettings.maxSpindleSpeed;
    if (saved.isUsableForGcode()) return saved.value;
    return std::nullopt;
}

std::optional<bool> MachineController::resolveLaserModeEnabled() const
{
    if (m_device.connection == ConnectionState::Ready) {
        const auto live = m_device.settings.laserMode;
        if (live.isUsableForGcode()) return live.value;
    }
    const auto& saved = m_profile.controllerSettings.laserMode;
    if (saved.isUsableForGcode()) return saved.value;
    return std::nullopt;
}

// $110/$111 as a speed ceiling, in mm/s. Used only when the profile has no
// maxSpeedMmPerSec of its own: no widget writes that field, so on every
// profile the Add Machine wizard creates it is 0 and JobValidator's speed
// check would be skipped entirely. The SLOWER axis is what bounds a
// diagonal move, hence min() over the pair; a controller that reported
// neither leaves this nullopt rather than inventing a limit (§5/§11's
// "never guess a device number" rule, same as $30).
std::optional<double> MachineController::resolveMaxSpeedMmPerSec() const
{
    const auto fromSnapshot = [](const ControllerSettingsSnapshot& settings) -> std::optional<double> {
        std::optional<double> mmPerMin;
        if (settings.maxFeedXMmPerMin.isUsableForGcode())
            mmPerMin = *settings.maxFeedXMmPerMin.value;
        if (settings.maxFeedYMmPerMin.isUsableForGcode()) {
            mmPerMin = mmPerMin ? std::min(*mmPerMin, *settings.maxFeedYMmPerMin.value)
                                : *settings.maxFeedYMmPerMin.value;
        }
        if (!mmPerMin || *mmPerMin <= 0.0) return std::nullopt;
        return *mmPerMin / 60.0;
    };

    if (m_device.connection == ConnectionState::Ready) {
        if (const auto live = fromSnapshot(m_device.settings)) return live;
    }
    return fromSnapshot(m_profile.controllerSettings);
}

// `setHomed()` existed and nothing ever called it, so m_homed was
// permanently false and "Machine has not been homed" was shown on every
// single validation -- including immediately after a successful Home. A
// warning that is always on is a warning trained to be ignored.
//
// ONE OF TWO ACCOUNTS of a homing cycle, and the weaker one: the status
// word reads "Home" while the cycle runs and "Idle" once it finished, so a
// cycle only registers here if a poll landed INSIDE it (see completeHoming()
// for the other, which does not depend on that). isHomingStatus() explains
// why `minor` and not `major` is what identifies it. An ALARM during the
// cycle (a switch that never closed) clears the pending flag instead of
// completing it: grbl leaves the position unknown there.
void MachineController::noteHomingProgress(const MachineStatus& status)
{
    if (isHomingStatus(status)) {
        m_homingSeen = true;
        return;
    }
    if (status.major == MachineStatus::Major::Alarm) {
        m_homingSeen = false;
        return;
    }
    if (m_homingSeen && status.major == MachineStatus::Major::Idle) {
        m_homingSeen = false;
        completeHoming();
    }
}

// The SECOND, and the reliable, account of a finished cycle: the session saw
// the controller acknowledge its homing command (IDeviceSession::
// homingFinished). The status-word path above cannot see a cycle that starts
// and finishes between two polls -- a 300 mm bed homing at a real seek rate
// is over in a second or two, and the virtual machine's cycle is shorter
// than one poll interval -- so on those machines m_homed stayed false
// through every successful Home and JobValidator warned "has not been homed"
// for the rest of the session.
//
// Idempotent on purpose: both paths may fire for the same cycle, in either
// order, and the second one has nothing left to change.
void MachineController::completeHoming()
{
    m_homingSeen = false;
    const bool wasHomed = m_homed;
    setHomed(true);
    // Homing re-establishes the machine frame the user origin was
    // measured in, so an origin marked stale by a disconnect or reset is
    // trustworthy again -- the one way back short of setting it anew.
    const bool unstaled = m_userOrigin && m_userOriginStale;
    if (unstaled) {
        m_userOriginStale = false;
        emit userOriginChanged();
    }
    // A plan already on screen is re-judged right away: homing is one of
    // the preconditions validation reports, so leaving the panel showing
    // the stale "has not been homed" warning (or a stale Invalid) until
    // the next Plan click would be the same staleness rec 5 closed for
    // document edits.
    if (!wasHomed || unstaled) revalidateIfJudged();
}

// ONE PUBLICATION FROM THE DEVICE THREAD, and the only place device facts
// enter this object. Three things are branched on, in this order:
//
//   the connection     everything a reconnect may no longer claim about this
//                      machine depends on it, so it is handled first.
//   the work offset    live session state -- one G92 moves it -- and the
//                      evidence checkWorkOffset() judges the origin chain
//                      on. GRBL reports WCO only every so often, so it can
//                      arrive long after a plan was validated.
//   the generation     the link's own account of "something a plan is judged
//                      against has moved" (settings read, firmware
//                      identified, capabilities negotiated). Re-judging on
//                      anything less specific would put JobValidator's walk
//                      over every segment on this thread once a second.
void MachineController::onDeviceSnapshot(const machine::DeviceSnapshot& snapshot)
{
    // The same gate every other slot has (see the constructor): a publication
    // describing a session this object has already replaced must not be
    // mirrored, or the new machine inherits the old one's connection state,
    // firmware, settings and work offset.
    if (snapshot.epoch != m_sessionEpoch) return;
    const machine::DeviceSnapshot previous = m_device;
    m_device = snapshot;

    if (snapshot.connection != previous.connection) noteConnectionChange(snapshot.connection);
    // Refresh capabilities as soon as the link publishes (e.g. $$ finished
    // with $22=0/1), rather than waiting for the next plan/validation, so UI
    // controls like Home reflect the live board right away.
    refreshCapabilities();
    if (snapshot.workOffset != previous.workOffset) {
        emit workOffsetChanged();
        revalidateIfJudged();
    } else if (snapshot.validationGeneration != previous.validationGeneration) {
        // Ready means "it answered a poll"; the $-settings arrive seconds
        // later, and until then validation judges a job against a machine
        // whose spindle speed and feed ceiling are still unknown.
        revalidateIfJudged();
    }
}

void MachineController::noteConnectionChange(ConnectionState state)
{
    // Homing is a fact about THIS connection: a reconnect (or a board that
    // rebooted under us) loses the reference position, so the warning has to
    // come back.
    if (state == ConnectionState::Disconnected) {
        m_homed = false;
        m_homingSeen = false;
        // The position belonged to the connection that just ended. The user
        // origin stays -- on a homing machine it is still the same spot once
        // the machine has homed again -- but it can no longer be vouched for
        // until something re-establishes the frame it was measured in
        // (feat-audid-origin.md §3).
        m_lastPosition.reset();
        // Whether this machine has a motion feed of its own is a fact about
        // the session that just ended, not about the machine: the next one to
        // answer has to prove it again.
        m_tracedMotion = false;
        m_hasMotionReport = false;
        m_lastEmittedLaserOn = false;
        // Nothing left to interpolate towards: the last reported position
        // belonged to the connection that just ended.
        m_motionTimer.stop();
        if (m_userOrigin && !m_userOriginStale) {
            m_userOriginStale = true;
            emit userOriginChanged();
        }
        // A job or framing move being prepared for a machine that just
        // disconnected must be stood down immediately rather than left to
        // finish compiling and try to fire against a dropped connection.
        if (m_activePlan
            && (m_activePlan->intent == PlanIntent::Submit
                || m_activePlan->intent == PlanIntent::Frame)) {
            const bool wasSubmit = m_activePlan->intent == PlanIntent::Submit;
            cancelActivePlan();
            dropPlan();
            emit deviceError({wasSubmit
                ? QStringLiteral("The machine disconnected while preparing the job -- the job "
                                 "was not started")
                : QStringLiteral("The machine disconnected before framing could start"), false});
        }
    }
    refreshCapabilities();
    emit connectionStateChanged(state);
}

void MachineController::noteControllerReset()
{
    // GRBL soft reset (0x18) and mid-session reboots lose step position
    // (stopPreservesPosition == false), so homing and the last reported head
    // position are no longer trustworthy and any captured user origin is stale
    // until re-homed or recaptured.
    const bool wasHomed = m_homed;
    const bool hadPos = m_lastPosition.has_value();
    m_homed = false;
    m_homingSeen = false;
    m_lastPosition.reset();
    bool originStaled = false;
    if (m_userOrigin && !m_userOriginStale) {
        m_userOriginStale = true;
        originStaled = true;
        emit userOriginChanged();
    }
    // If the controller reset unexpectedly while a Submit or Frame was still
    // being prepared on the worker, stand it down so stale coordinates/homing
    // assumptions never reach the laser. (stopJob() cancels before calling us,
    // so it does not hit this branch.)
    if (m_activePlan
        && (m_activePlan->intent == PlanIntent::Submit
            || m_activePlan->intent == PlanIntent::Frame)) {
        const bool wasSubmit = m_activePlan->intent == PlanIntent::Submit;
        cancelActivePlan();
        dropPlan();
        emit deviceError({wasSubmit
            ? QStringLiteral("The controller reset while preparing the job -- check homing and "
                             "origin before starting again")
            : QStringLiteral("The controller reset before framing could start"), false});
        return;
    }
    if (wasHomed || hadPos || originStaled)
        revalidateIfJudged();
}

void MachineController::revalidateIfJudged()
{
    if (m_state == JobLifecycleState::Validated || m_state == JobLifecycleState::Invalid)
        revalidate();
}

bool MachineController::clearControllerWorkOffset()
{
    // Through the console path like any other hand-written command, so the
    // safety layer sees it and the operator can read what was sent: a verb
    // that quietly rewrites the machine's frame is the thing being fixed
    // here, not the thing to build again.
    //
    // Two lines, two judgements, as before -- the interlock may let one
    // through and warn about the other, and `true` here means "both were
    // dispatched", not "the frame is now zero". The console says which lines
    // went out and the work offset reported afterwards says what they did.
    if (!sendConsoleCommand(QStringLiteral("G10 L2 P1 X0 Y0 Z0"))) return false;
    sendConsoleCommand(QStringLiteral("G92.1"));

    return true;
}

// Capabilities come from the LIVE session once there is one. The backend's
// capabilitiesFor(profile) answers from the dialect table alone, so the
// refinements GrblSession makes from the controller's own settings ($20
// soft limits, $22 homing) never reached validation at all -- the homing
// warning fired even on a machine whose firmware says it has no homing
// switches.
void MachineController::refreshCapabilities()
{
    const ControllerCapabilities next = (m_device.connection == ConnectionState::Ready)
        ? m_device.capabilities
        : (m_backend ? m_backend->capabilitiesFor(m_profile) : ControllerCapabilities{});
    if (capabilitiesMatch(m_capabilities, next))
        return;
    m_capabilities = next;
    emit capabilitiesChanged(m_capabilities);
}

void MachineController::computeValidation()
{
    const ValidationContext context = buildValidationContext();
    m_validation = JobValidator::validate(*m_toolpath, m_profile, m_capabilities, context);
}

void MachineController::revalidate()
{
    // A plan big enough that the walk would be felt is re-judged on the
    // worker, which can read the very same toolpath (see m_toolpath) rather
    // than being handed a copy of it. Nothing about the lifecycle moves in the
    // meantime: the plan on screen is still the plan on screen, and the
    // verdict replaces this one when it arrives.
    if (m_toolpath->segments.size() > kAsyncValidateSegments) {
        PlanRequest request = capturePlanInputs(PlanIntent::Revalidate);
        request.prepared = m_toolpath;
        request.preparedDelta = m_placementDelta;
        startPlan(std::move(request));
        return;
    }

    computeValidation();
    const JobLifecycleState next =
        m_validation.isValid() ? JobLifecycleState::Validated : JobLifecycleState::Invalid;
    // Always announced, even when the verdict stands: the issues under it may
    // not (a warning gone, a placement moved), and the panel showing them
    // redraws on this signal alone.
    if (m_state == next) emit lifecycleStateChanged(m_state);
    else setState(next);
}

// A plan is a SNAPSHOT of one Document at one instant, and this controller
// deliberately does not observe the Document (§C.10 -- the only entry is
// plan()). So the UI says when the snapshot stopped being true: an
// operation edited, the artwork changed, a different tab activated.
//
// Without this the lifecycle stayed in Validated -- the one state in which
// the Submit button is enabled -- after any edit, so lowering the power
// from 50% to 10% and clicking Submit ran the machine at 50%, and deleting
// the artwork still cut it.
void MachineController::invalidatePlan()
{
    // A run in flight owns the lifecycle; its outcome, not an edit, is what
    // ends it. The compiled job streaming at the device is a copy of its
    // own line list, so the document moving on cannot corrupt it either.
    if (m_state == JobLifecycleState::Running || m_state == JobLifecycleState::Paused) return;

    // A plan still being MADE is dropped too, and told to stop making itself:
    // it is a plan of the document as it was before the edit that got us here,
    // so letting it finish would arm Submit against exactly the stale snapshot
    // this function exists to refuse.
    cancelActivePlan();
    dropPlan();
}

void MachineController::dropPlan()
{
    m_toolpath = std::make_shared<cam::Toolpath>();
    m_validation = ValidationResult{};
    m_placementDelta = geometry::PointUm{};
    setState(JobLifecycleState::Idle);
}

void MachineController::cancelPendingPlan()
{
    if (!m_activePlan) return;
    const bool wasPreparing = m_state == JobLifecycleState::Planning
        || m_state == JobLifecycleState::Compiling;
    cancelActivePlan();
    // Half a plan is not a plan: what the worker had got to is thrown away
    // rather than left on screen as something Submit could be pressed against.
    // A cancelled REVALIDATION leaves the plan it was re-judging alone -- the
    // verdict already on screen is the one it was going to confirm or replace.
    if (wasPreparing) dropPlan();
}

void MachineController::submit(const Document& document)
{
    // Check lifecycle guards BEFORE paying for stage 1 (resolveJobSnapshot).
    switch (m_state) {
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            return;
        default:
            break;
    }
    if (submitPending()) return;
    if (!m_backend) {
        setState(JobLifecycleState::Faulted);
        return;
    }

    // Stages 1-5 re-run from the LIVE document instead of trusting
    // m_toolpath. invalidatePlan() already greys Submit out for the changes
    // the UI knows how to report; THIS is the guarantee that does not
    // depend on anyone remembering to report one.
    submit(cam::resolveJobSnapshot(document, 50, cam::documentWorkAreaUm(document)));
}

void MachineController::submit(cam::JobSnapshot snapshot)
{
    // One job at a time. The re-plan below would otherwise overwrite the
    // toolpath of a run already in flight, and a second enqueue used to be
    // parked and started the moment the first ended -- the same geometry
    // burned twice over material that has already been cut.
    //
    // Read off the LIFECYCLE rather than off the spooler, which now lives on
    // the device thread: these are the states Submit itself put us in, so the
    // gate closes the instant the button is pressed instead of one queued hop
    // later. The spooler still refuses a second job of its own accord
    // (DeviceLink::submit -> jobRejected), which is what covers the hop.
    switch (m_state) {
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            return;
        default:
            break;
    }

    // ...and one being PREPARED counts: a second Start while the first is
    // still compiling would cancel it and begin again from stage 1, which to
    // the operator looks like the button doing nothing at all.
    if (submitPending()) return;
    if (!m_backend) {
        setState(JobLifecycleState::Faulted);
        return;
    }

    // The validation that comes with it is also what §5/§11 wants re-run right
    // before compiling: a connection/handshake can change what is valid
    // (settings re-read, machine disconnected) without any new plan() call.
    PlanRequest request = capturePlanInputs(PlanIntent::Submit);
    request.snapshot = std::move(snapshot);
    request.compiler = compilerForWorker();
    // §5: GrblCompiler::compile() reads profile.controllerSettings.
    // maxSpindleSpeed directly (it already takes the full profile) --
    // never GrblCompiler's hardcoded 1000 default once a real value
    // exists. The validation below proves one is usable, or the submission is
    // refused; this just makes sure a LIVE session's reading (fresher than
    // whatever was last saved to the profile) is the one compile() sees.
    if (m_device.connection == ConnectionState::Ready) {
        const auto live = m_device.settings.maxSpindleSpeed;
        if (live.isUsableForGcode()) {
            m_profile.controllerSettings.maxSpindleSpeed = live;
            request.profile.controllerSettings.maxSpindleSpeed = live;
        }
    }
    startPlan(std::move(request));
}

// THE SAME RUN, PLANNED BY SOMEBODY ELSE -- see the header. Only the two
// stages this controller cannot take on trust are re-run: validation (against
// a context read HERE, now, not when the toolpath was built) and compilation.
void MachineController::submitPrepared(std::shared_ptr<const cam::Toolpath> toolpath,
                                       const machine::JobPlacement& placement,
                                       geometry::PointUm placementDelta)
{
    switch (m_state) {
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            return;
        default:
            break;
    }
    if (submitPending()) return;
    if (!m_backend) {
        setState(JobLifecycleState::Faulted);
        return;
    }
    if (!toolpath || toolpath->segments.empty()) {
        emit deviceError({QStringLiteral(
            "This job cannot run yet -- see the validation issues listed below"), false});
        return;
    }

    // Taken as this controller's own plan without a copy; m_toolpath is
    // pointer-to-const, so placePlanAt() allocates a moved copy only if the
    // placement actually shifted.
    m_toolpath = std::move(toolpath);
    m_placement = placement;
    m_placementDelta = placementDelta;
    // The reference may have moved while the job was being calculated (a
    // status report in Current Position mode is all it takes), and burning a
    // job placed from where the head USED to be is the one failure this verb
    // could introduce that submit() cannot. Translating it is exact and is
    // what replacePlan() does for the same reason.
    placePlanAt(resolvePlacement());

    PlanRequest request = capturePlanInputs(PlanIntent::Submit);
    request.placement = m_placement;
    request.prepared = m_toolpath;
    request.preparedDelta = m_placementDelta;
    request.compiler = compilerForWorker();
    if (m_device.connection == ConnectionState::Ready) {
        const auto live = m_device.settings.maxSpindleSpeed;
        if (live.isUsableForGcode()) {
            m_profile.controllerSettings.maxSpindleSpeed = live;
            request.profile.controllerSettings.maxSpindleSpeed = live;
        }
    }
    startPlan(std::move(request));
}

// A compiler of this machine's family for the WORKER's exclusive use, which is
// the same thing prepareOffline() hands the Preview and for the same reason:
// compilation is pure (§C.8), so an instance that is only ever touched by one
// thread costs nothing and takes a whole class of race off the table. Cached
// because creating one reads the backend's dialect table, and dropped with the
// profile it was created for (setProfile).
std::shared_ptr<IJobCompiler> MachineController::compilerForWorker()
{
    if (!m_compiler && m_backend) m_compiler = m_backend->createCompiler();
    return m_compiler;
}

void MachineController::pauseJob()
{
    onLink([](machine::DeviceLink& link) { link.pause(); });
    setState(JobLifecycleState::Paused);
}

void MachineController::resumeJob()
{
    onLink([](machine::DeviceLink& link) { link.resume(); });
    setState(JobLifecycleState::Running);
}

void MachineController::stopJob()
{
    // Stop is unconditional: if a job is still being planned or compiled on
    // the worker, cancel it too so it can never finish and fire the laser
    // after the operator pressed Stop.
    cancelActivePlan();
    onLink([](machine::DeviceLink& link) { link.stop(); });
    setState(JobLifecycleState::Aborted);
    noteControllerReset();
}

bool MachineController::frame(const Document& document, std::optional<double> feedMmPerMin)
{
    // One job at a time, same as submit(): the re-plan below would otherwise
    // overwrite the toolpath of a run already streaming at the device.
    switch (m_state) {
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            emit deviceError({QStringLiteral(
                "The machine is running a job -- wait for it to finish before framing"), false});
            return false;
        default:
            break;
    }
    // Framing drives the gantry: it needs a machine that has finished its
    // handshake, which is the same proof canCommandMachine() answers for
    // every other manual verb. Said out loud rather than returned silently --
    // the button is reachable from the menu whether or not anything is
    // connected, and a no-op looks like a bug.
    if (m_device.connection != ConnectionState::Ready) {
        emit deviceError({QStringLiteral(
            "Connect the machine before framing a job"), false});
        return false;
    }
    // Same reason plan() refuses it: framing would supersede a job already
    // being planned or compiled for the machine, and the run the operator
    // asked for would never start.
    if (submitPending()) {
        emit deviceError({QStringLiteral(
            "The job is being prepared -- wait for it to start before framing"), false});
        return false;
    }

    // Stages 1-4 re-run from the LIVE document, for the same reason submit()
    // does it: this controller never observes the Document, so re-planning
    // HERE is the only way the outline traced is the one the canvas shows.
    // It also means Frame needs no plan to exist beforehand -- the gate used
    // to be a Validated lifecycle, which every document edit dropped back to
    // Idle (invalidatePlan), so the one button an operator reaches for before
    // a run was disabled unless they had just pressed Burn or Preview.
    //
    // The move itself goes out in dispatchFrame(), once that plan exists and
    // has been judged; what this function answers for is that the request was
    // accepted for preparation.
    PlanRequest request = capturePlanInputs(PlanIntent::Frame);
    request.snapshot = cam::resolveJobSnapshot(document, 50, cam::documentWorkAreaUm(document));
    request.frameFeedMmPerMin = feedMmPerMin;
    startPlan(std::move(request));
    return true;
}

void MachineController::jog(units::Micron dx, units::Micron dy, units::Micron dz,
                            std::optional<double> feedMmPerMin)
{
    onLink([dx, dy, dz, feedMmPerMin](machine::DeviceLink& link) {
        link.jog(dx, dy, dz, feedMmPerMin);
    });
}

void MachineController::home()
{
    if (!m_capabilities.homing) return;
    onLink([](machine::DeviceLink& link) { link.home(); });
}

bool MachineController::setWorkOrigin()
{
    if (!m_lastPosition) return false;
    // Refuse to capture an origin outside the controller's positive bed
    // envelope [0, bedX] x [0, bedY]: CommandGuard enforces those bounds on
    // every subsequent move/job, so a negative origin (e.g. from jogging past
    // power-on 0,0 on an unhomed machine) would block execution.
    if (m_profile.hardware.bed.widthUm > 0 && m_profile.hardware.bed.heightUm > 0) {
        const machine::MachineView view = makeMachineView(m_profile.hardware, m_profile.user);
        const geometry::PointUm dev = view.toDevice(*m_lastPosition);
        const units::Micron bedDevX = m_profile.hardware.swapXY
            ? m_profile.hardware.bed.heightUm : m_profile.hardware.bed.widthUm;
        const units::Micron bedDevY = m_profile.hardware.swapXY
            ? m_profile.hardware.bed.widthUm : m_profile.hardware.bed.heightUm;
        constexpr units::Micron kTol = 1; // 1 um, matching SafetyPolicy::positionToleranceMm
        if (dev.x < -kTol || dev.y < -kTol || dev.x > bedDevX + kTol || dev.y > bedDevY + kTol)
            return false;
    }
    m_userOrigin = *m_lastPosition;
    m_userOriginStale = false;
    emit userOriginChanged();
    if (m_profile.user.startFrom == StartFrom::UserOrigin) replacePlan();
    return true;
}

void MachineController::clearWorkOrigin()
{
    if (!m_userOrigin) return;
    m_userOrigin.reset();
    m_userOriginStale = false;
    emit userOriginChanged();
    if (m_profile.user.startFrom == StartFrom::UserOrigin) replacePlan();
}

void MachineController::moveToWorkOrigin()
{
    moveTo(m_userOrigin.value_or(machineOriginMarker(m_profile.hardware, m_profile.user).home));
}

bool MachineController::moveTo(geometry::PointUm workUm,
                               std::optional<double> feedMmPerMin)
{
    if (!canCommandMachine()) return false;
    onLink([workUm, feedMmPerMin](machine::DeviceLink& link) {
        link.moveTo(workUm, feedMmPerMin);
    });
    return true;
}

bool MachineController::testFire(double powerPercent, int durationMs)
{
    if (durationMs <= 0 || !canCommandMachine()) return false;
    // The one refusal that is NOT about the channel: a pulse cannot be aimed
    // at a power nothing has told the application how to express ($30). The
    // session checks the same thing against its own live reading and refuses
    // too -- this is here so the UI can still say WHY, which is the whole
    // content of its message ("connect, or set it in Machine Manager").
    if (!resolveMaxSpindleSpeedS()) return false;
    onLink([powerPercent, durationMs](machine::DeviceLink& link) {
        link.testFire(powerPercent, durationMs);
    });
    return true;
}

void MachineController::clearAlarm()
{
    onLink([](machine::DeviceLink& link) { link.clearAlarm(); });
}

void MachineController::setState(JobLifecycleState state)
{
    if (m_state == state) return;
    m_state = state;
    emit lifecycleStateChanged(state);
}
