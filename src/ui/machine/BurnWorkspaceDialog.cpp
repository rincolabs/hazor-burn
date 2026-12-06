#include "ui/machine/BurnWorkspaceDialog.hpp"

#include "cam/JobSnapshot.hpp"
#include "ui/AppDialogChrome.hpp"
#include "ui/AppMessageDialog.hpp"
#include "ui/machine/rml/BurnWorkspaceScreen.hpp"
#include "ui/rmlui/RmlUiView.hpp"
#include "ui/viewport/MachineViewport.hpp"

#include <QCloseEvent>
#include <QPointer>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTimer>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace {
// Playback rate. Unrelated to how often the machine is asked anything.
constexpr int kFrameIntervalMs = 33;
// Clamp frame deltas so a brief UI stall never steps the playhead forward in
// one huge leap.
constexpr double kMaxFrameStepSeconds = 0.25;
// Bounds for the forward search window from the last confirmed anchor. The
// window grows with wall time since the last anchor (so missed reports can
// still re-acquire the head), but stays narrow during normal polling so a
// closed loop, multi-pass cut or second run starting at the previous run's end
// point cannot match a future visit to the same coordinates.
constexpr double kMinAnchorWindowSeconds = 2.0;
constexpr double kMaxAnchorWindowSeconds = 30.0;
constexpr double kAnchorWindowSlackSeconds = 1.5;
constexpr double kMaxAnchorSearchRate = 3.0;
// How far off the planned path a report may be and still be taken as progress
// along it. Wider than any reasonable step/backlash, far narrower than the gap
// between two passes of a job.
constexpr double kAnchorToleranceUm = 1500.0;
// Temporal tie-breaker weight passed to SimulationTimeline::nearestInstant():
// 0.5 mm equivalent penalty per second away from the expected timeline instant.
constexpr double kAnchorTimePenaltyUmPerSec = 500.0;
// Cap on the expected instant before the first anchor lands, so startup
// latency does not bias the initial match toward a later pass.
constexpr double kInitialExpectedCapSeconds = 1.0;
// Minimum elapsed time between anchors before updating m_rate (avoids USB
// burst reports dividing a tiny step by a near-zero wall delta), and minimum
// timeline advance that counts as real motion rather than a stationary head.
constexpr double kMinRateSampleSeconds = 0.25;
constexpr double kMotionAdvanceEpsilonSeconds = 0.02;
constexpr double kMinRate = 0.2;
constexpr double kMaxRate = 3.0;
// Maximum distance the playhead may extrapolate ahead of the last confirmed
// anchor when reports stop advancing. Keeps playback smooth across 500 ms
// status polls while guaranteeing it waits for the machine instead of racing
// to the end of the job and freezing.
constexpr double kMaxLeadSeconds = 1.5;
// Ceiling on how fast the playhead may be driven while catching up, as a
// multiple of the measured rate and as an absolute cap.
constexpr double kMaxCatchUp = 2.5;
constexpr double kHardMaxPlaybackRate = 4.0;
// How far the job that actually started may sit from the one that was
// simulated before the two are treated as different runs. Well under a
// visible offset, well over the rounding a re-plan can produce.
constexpr units::Micron kPlacementToleranceUm = 100;
} // namespace

BurnWorkspaceDialog::BurnWorkspaceDialog(MachineController* controller, Document* document,
                                         const QRectF& materialUm, double jogSpeedMmPerMin,
                                         RunRequest requestRun, QWidget* parent)
    : QDialog(parent)
    , m_controller(controller)
    , m_document(document)
    , m_requestRun(std::move(requestRun))
    , m_lastLifecycleState(controller ? controller->lifecycleState() : JobLifecycleState::Idle)
{
    setModal(true);

    m_screen = new BurnWorkspaceScreen(controller, document, jogSpeedMmPerMin, this);
    setWindowTitle(m_screen->windowTitle());
    connect(m_screen, &RmlUiScreen::closeRequested, this, &QDialog::reject);
    connect(m_screen, &BurnWorkspaceScreen::startConfirmed,
            this, &BurnWorkspaceDialog::onStartConfirmed);

    m_view = new RmlUiView(this);
    m_view->setScreen(m_screen);
    const QSize preferred = m_screen->preferredSize();
    if (preferred.isValid()) {
        const QSize bounded(qMin(preferred.width(), AppDialogChrome::kMaxModalWidth),
                            qMin(preferred.height(), AppDialogChrome::kMaxModalHeight));
        m_view->setPreferredSize(bounded);
        resize(bounded);
    }

    // The live canvas, parked over #burn-canvas-host once the document has
    // laid out (see showEvent()/resizeEvent()) -- stacked above m_view, which
    // paints its own frame as one opaque image and would otherwise cover it.
    m_viewport = new MachineViewport(this);
    m_viewport->setMachine(controller->profile());
    m_viewport->setPlannedPath(controller->lastToolpath());
    m_viewport->setMaterial(materialUm);
    m_viewport->raise();

    m_playTimer = new QTimer(this);
    m_playTimer->setInterval(kFrameIntervalMs);
    connect(m_playTimer, &QTimer::timeout, this, &BurnWorkspaceDialog::tick);

    connect(m_controller, &MachineController::connectionStateChanged,
            this, &BurnWorkspaceDialog::onConnectionStateChanged);
    connect(m_controller, &MachineController::lifecycleStateChanged,
            this, &BurnWorkspaceDialog::onLifecycleState);
    // Until a run has been calculated there is nothing else to draw with. If
    // one arrives, installRun() takes this connection back out: with a
    // simulation to play, the controller's interpolated fallback is exactly
    // the picture this dialog exists to stop drawing.
    connect(m_controller, &MachineController::motion, this, &BurnWorkspaceDialog::onMotion);

    m_view->setFocus();
}

BurnWorkspaceDialog::~BurnWorkspaceDialog()
{
    // Invariant: if the Burn workspace closes (even via abnormal teardown),
    // an active run is never left burning unattended behind a closed dialog.
    if (m_controller && hasActiveJob())
        m_controller->stopJob();
}

bool BurnWorkspaceDialog::hasActiveJob() const
{
    if (!m_controller) return false;
    const JobLifecycleState state = m_controller->lifecycleState();
    return state == JobLifecycleState::Queued || state == JobLifecycleState::Running
        || state == JobLifecycleState::Paused;
}

bool BurnWorkspaceDialog::confirmCloseIfJobActive()
{
    if (!hasActiveJob()) return true;
    if (m_confirmingClose) return false;

    m_confirmingClose = true;
    const bool paused = m_controller->lifecycleState() == JobLifecycleState::Paused;
    const QString body = paused
        ? tr("A burn job is currently paused.\n\n"
             "Closing this window will stop and cancel the job on the machine, and it cannot be "
             "reopened to resume. Do you want to cancel the job and close?")
        : tr("A burn job is currently running on the machine.\n\n"
             "Closing this window will immediately stop and cancel the job. Do you want to cancel "
             "the job and close, or keep this window open?");
    const int answer = AppMessageDialog::choice(
        this, tr("Cancel active job?"), body, AppMessageDialog::Icon::Warning,
        {{tr("Keep Open"), QMessageBox::RejectRole},
         {tr("Cancel Job & Close"), QMessageBox::DestructiveRole}},
        /*defaultIndex=*/0);
    m_confirmingClose = false;

    if (answer != 1) return false;
    m_closingConfirmed = true;
    return true;
}

void BurnWorkspaceDialog::resetPlaybackState()
{
    m_playhead = 0.0;
    m_anchor = 0.0;
    m_hasAnchor = false;
    m_headMoving = false;
    m_rate = 1.0;
    m_sinceAnchor.restart();
    m_sinceFrame.restart();
}

void BurnWorkspaceDialog::resizeEvent(QResizeEvent* event)
{
    QDialog::resizeEvent(event);
    if (m_view) m_view->setGeometry(rect());
    // RmlUiView's own resizeEvent only SCHEDULES the next frame (its render
    // timer, ~16 ms); #burn-canvas-host's box is not final until that frame
    // actually runs, so the resync is given a little room to land after it.
    QTimer::singleShot(32, this, [this]() { syncCanvasGeometry(); });
}

void BurnWorkspaceDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_view) m_view->setGeometry(rect());
    // RmlUiView::showEvent() renders synchronously, so the document has
    // already laid out by the time QDialog::showEvent() returns above.
    syncCanvasGeometry();

    maybeWarnAllOutOfWorkArea();
}

// WHY THIS IS NOT JUST IN showEvent(): the plan the screen opens with is made
// on MachineController's worker, so when this dialog first appears there is
// usually no plan to read yet -- the answer arrives as a PlanFailed
// transition, which is the only state that means "nothing was planned". Both
// entry points are kept because a workspace opened over a run already in
// flight never plans at all, and then showEvent() is the only moment there is.
void BurnWorkspaceDialog::maybeWarnAllOutOfWorkArea()
{
    if (m_allOutOfWorkAreaAlertShown || !m_controller) return;
    const cam::Toolpath& planned = m_controller->lastToolpath();
    if (!planned.segments.empty() || planned.outOfWorkAreaObjects.empty()) return;

    m_allOutOfWorkAreaAlertShown = true;
    const std::size_t count = planned.outOfWorkAreaObjects.size();
    QTimer::singleShot(0, this, [this, count]() {
        AppMessageDialog::warning(
            this, tr("Objects outside the work area"),
            count == 1
                ? tr("1 object with assigned operations is outside the work area and will "
                     "not be calculated.\n\nOnly objects inside the work area are "
                     "calculated. Move it inside the work area and try again.")
                : tr("%1 objects with assigned operations are outside the work area and "
                     "will not be calculated.\n\nOnly objects inside the work area are "
                     "calculated. Move them inside the work area and try again.")
                      .arg(count));
    });
}

void BurnWorkspaceDialog::closeEvent(QCloseEvent* event)
{
    if (!m_closingConfirmed && !confirmCloseIfJobActive()) {
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

// CLOSING THE WORKSPACE STANDS DOWN EVERYTHING IT OWNS.
// Planning and compiling happen on MachineController's worker and finish in
// their own time -- so closing the dialog during either cancels the pending
// calculation so the laser cannot start seconds later.
//
// Once a job is already Running, Paused or Queued, closing the workspace leaves
// the operator with no way back to it -- so closing requires explicit
// confirmation, and if the window closes, the job is unconditionally stopped
// on the machine. The calculation on the APPLICATION's side (the run being
// simulated for the canvas) is stood down by MainWindow, which owns that
// pipeline.
void BurnWorkspaceDialog::done(int result)
{
    if (!m_closingConfirmed && !confirmCloseIfJobActive())
        return;
    m_closingConfirmed = false;
    if (m_controller) {
        if (hasActiveJob()) m_controller->stopJob();
        m_controller->cancelPendingPlan();
    }
    QDialog::done(result);
}

void BurnWorkspaceDialog::syncCanvasGeometry()
{
    if (!m_view || !m_viewport) return;
    const QRect hostRect = m_view->elementRect(QStringLiteral("burn-canvas-host"));
    if (hostRect.isValid() && !hostRect.isEmpty())
        m_viewport->setGeometry(hostRect);
}

void BurnWorkspaceDialog::dropSimulation()
{
    m_timeline.reset();
    m_playing = false;
    m_playTimer->stop();
    resetPlaybackState();
    disconnect(m_controller, &MachineController::positionChanged,
               this, &BurnWorkspaceDialog::onPosition);
    connect(m_controller, &MachineController::motion,
            this, &BurnWorkspaceDialog::onMotion, Qt::UniqueConnection);
}

// See LiveMonitorWindow::onLifecycleState: a finished run leaves the window
// clean rather than leaving its lines for the next one to be drawn over.
void BurnWorkspaceDialog::onLifecycleState(JobLifecycleState state)
{
    const bool resuming = m_lastLifecycleState == JobLifecycleState::Paused
                          && state == JobLifecycleState::Running;
    m_lastLifecycleState = state;

    // The plan this dialog opened with has landed and produced nothing: said
    // out loud HERE because the worker's answer is the first moment there is
    // anything to say -- see maybeWarnAllOutOfWorkArea().
    if (state == JobLifecycleState::PlanFailed) maybeWarnAllOutOfWorkArea();

    // The run that started has to BE the run that was simulated. It usually
    // is -- the dialog is modal, so the document cannot change under it -- but
    // its own jog pad can move the head, and a job placed from the current
    // position moves with it. Playing the old simulation against the new run
    // would draw the job in the wrong place with total confidence, which is
    // worse than not drawing it at all, so the simulation is dropped and the
    // live feed takes over.
    if (playingSimulation() && state == JobLifecycleState::Running && !resuming
        && !placementStillMatches()) {
        dropSimulation();
        m_viewport->clearJob();
    }

    // If a prepared run never reached Running (cancelled during Planning/
    // Compiling, or refused by validation/compilation) or the operator
    // re-planned/jogged while idle, drop the unused/finished simulation so
    // the live motion feed and planned-path overlay work again.
    if (playingSimulation() && !m_playing) {
        switch (state) {
        case JobLifecycleState::Idle:
        case JobLifecycleState::PlanFailed:
        case JobLifecycleState::Planned:
        case JobLifecycleState::Validated:
        case JobLifecycleState::Invalid:
        case JobLifecycleState::CompileFailed:
            dropSimulation();
            m_viewport->clearJob();
            break;
        default:
            break;
        }
    }

    if (playingSimulation()) {
        switch (state) {
        case JobLifecycleState::Running:
            if (resuming) {
                // Continuing from a feed hold: keep the playhead, confirmed
                // anchor and burned progress intact. Restart the wall timers
                // so the pause duration is never counted as elapsed motion or
                // feed-rate drift, and wait for the next advancing position
                // report before extrapolating again.
                m_headMoving = false;
                m_sinceAnchor.restart();
                m_sinceFrame.restart();
            } else {
                // Back to the top of the run without touching the timeline:
                // clearJob() would drop the very thing being played. Seeking
                // backwards is what discards the burn drawn so far.
                resetPlaybackState();
                m_viewport->seek(0.0);
            }
            m_playing = true;
            m_playTimer->start();
            break;
        case JobLifecycleState::Paused:
            // The head is standing still; so is the picture. Nothing is
            // rewound -- what has burned has burned.
            m_playing = false;
            m_headMoving = false;
            m_playTimer->stop();
            break;
        case JobLifecycleState::Completed:
            // The machine says the job is over, so the run is shown finished
            // however far the playhead had got.
            m_playing = false;
            m_headMoving = false;
            m_playTimer->stop();
            m_playhead = m_timeline->duration();
            m_viewport->seek(m_playhead);
            break;
        case JobLifecycleState::Aborted:
        case JobLifecycleState::Faulted:
            // Deliberately frozen where it stopped rather than cleared: where
            // a run died is the most useful thing left on the screen.
            m_playing = false;
            m_headMoving = false;
            m_playTimer->stop();
            break;
        default:
            break;
        }
        return;
    }

    switch (state) {
    case JobLifecycleState::Planned:
    case JobLifecycleState::Validated:
    case JobLifecycleState::Invalid:
        // Re-placed plans (e.g. jogging in Current Position mode inside this
        // dialog) update the planned overlay immediately rather than waiting
        // until the laser starts firing.
        m_viewport->setPlannedPath(m_controller->lastToolpath());
        break;
    case JobLifecycleState::Completed:
    case JobLifecycleState::Aborted:
    case JobLifecycleState::Faulted:
        m_viewport->clearJob();
        break;
    case JobLifecycleState::Running:
        if (!resuming) {
            m_viewport->clearJob();
            m_viewport->setPlannedPath(m_controller->lastToolpath());
        }
        break;
    default:
        break;
    }
}

// THE ORDER HERE IS THE WHOLE POINT: calculate, install, then send. The job
// is placed exactly as it will run (the operator has confirmed, and nothing
// has moved the head since), and the picture is in place before the machine
// can produce a single report to draw against.
void BurnWorkspaceDialog::onStartConfirmed()
{
    if (m_preparing) return;

    std::size_t excludedCount =
        m_controller ? m_controller->lastToolpath().outOfWorkAreaObjects.size() : 0;
    bool allOutOfWorkArea = false;
    // If the opening plan was cancelled/dropped, lastToolpath() is empty, so
    // fall back to a stage-1 check here before PreviewController (which skips
    // the partial out-of-work-area warning for Burn hand-offs).
    if (excludedCount == 0 && m_controller && m_controller->lastToolpath().segments.empty()
        && m_document) {
        const cam::JobSnapshot snapshot =
            cam::resolveJobSnapshot(*m_document, 50, cam::documentWorkAreaUm(*m_document));
        excludedCount = snapshot.outOfWorkAreaObjects.size();
        if (excludedCount > 0) {
            bool hasInsideObjects = false;
            for (const cam::JobOperationSnapshot& op : snapshot.operations) {
                if (!op.objects.empty()) {
                    hasInsideObjects = true;
                    break;
                }
            }
            allOutOfWorkArea = !hasInsideObjects;
        }
    }
    if (excludedCount > 0) {
        if (allOutOfWorkArea) {
            AppMessageDialog::warning(
                this, tr("Objects outside the work area"),
                excludedCount == 1
                    ? tr("1 object with assigned operations is outside the work area and will "
                         "not be calculated.\n\nOnly objects inside the work area are "
                         "calculated. Move it inside the work area and try again.")
                    : tr("%1 objects with assigned operations are outside the work area and "
                         "will not be calculated.\n\nOnly objects inside the work area are "
                         "calculated. Move them inside the work area and try again.")
                          .arg(excludedCount));
            return;
        }
        const QString body = excludedCount == 1
            ? tr("1 object with assigned operations is outside the work area and will not be "
                 "calculated.\n\nOnly objects inside the work area will be calculated and burned.")
            : tr("%1 objects with assigned operations are outside the work area and will not be "
                 "calculated.\n\nOnly objects inside the work area will be calculated and burned.")
                  .arg(excludedCount);
        const int answer = AppMessageDialog::choice(
            this, tr("Objects outside the work area"), body, AppMessageDialog::Icon::Warning,
            {{tr("Cancel"), QMessageBox::RejectRole},
             {tr("Start Job"), QMessageBox::AcceptRole}},
            /*defaultIndex=*/1);
        if (answer != 1)
            return;
    }

    // Nothing to calculate with: the machine reports its own motion, or the
    // application has no pipeline to offer. Straight to the job.
    if (!m_requestRun) {
        m_screen->beginRun();
        return;
    }

    m_preparing = true;
    // The handler may be called straight back (a host that declines without
    // calculating anything), so it must tolerate running inside this call --
    // and it may equally be called long after this dialog has been closed and
    // deleted, since the calculation runs on a worker. A QPointer rather than
    // `this`, so a late delivery is dropped instead of writing into freed
    // memory.
    m_requestRun([self = QPointer<BurnWorkspaceDialog>(this)](
                     bool cancelled, std::shared_ptr<const cam::Toolpath> toolpath,
                     std::shared_ptr<const sim::SimulationTimeline> timeline,
                     const machine::JobPlacement& placement,
                     geometry::PointUm placementDelta) {
        if (!self) return;
        self->installRun(cancelled, std::move(toolpath), std::move(timeline), placement,
                         placementDelta);
    });
}

void BurnWorkspaceDialog::installRun(bool cancelled,
                                     std::shared_ptr<const cam::Toolpath> toolpath,
                                     std::shared_ptr<const sim::SimulationTimeline> timeline,
                                     const machine::JobPlacement& placement,
                                     geometry::PointUm placementDelta)
{
    m_preparing = false;

    // The operator stopped the preparation. That is an answer about the JOB,
    // not about the picture: nothing is sent, and the workspace is left
    // exactly as it was for them to decide again.
    if (cancelled) return;

    // An empty timeline is no timeline: a job that simulated to nothing has
    // nothing to play, and pretending otherwise would leave the canvas frozen
    // at second zero for the whole run. The live feed stays connected and the
    // job still starts -- the operator asked to fire the machine, not to
    // watch it.
    if (toolpath && timeline && !timeline->isEmpty()) {
        m_plannedPath = toolpath;
        m_timeline = std::move(timeline);
        resetPlaybackState();

        // The calculated build, not the controller's: the timeline's segment
        // indices address THAT toolpath's geometry, not another generation.
        m_viewport->clearJob();
        m_viewport->setPlannedPath(*m_plannedPath);
        m_viewport->setTimeline(m_timeline);
        m_viewport->seek(0.0);

        disconnect(m_controller, &MachineController::motion,
                   this, &BurnWorkspaceDialog::onMotion);
        connect(m_controller, &MachineController::positionChanged,
                this, &BurnWorkspaceDialog::onPosition, Qt::UniqueConnection);
    }

    // THE PLAN THAT WAS CALCULATED IS THE PLAN THAT RUNS. It was generated,
    // placed, sequenced and compiled from this document a moment ago, in the
    // one instant the placement was final -- so it is handed to the controller
    // rather than thrown away. submit() would resolve the document, plan it
    // and compile it all over again, which is the same seconds of work twice
    // over for a result that can only differ if something moved in between
    // (and submitPrepared() re-places it for exactly that).
    //
    // Only the fallback is left to submit(): no run was calculated at all, so
    // there is nothing to hand over.
    if (toolpath && !toolpath->segments.empty())
        m_screen->beginPreparedRun(std::move(toolpath), placement, placementDelta);
    else
        m_screen->beginRun();
}

// Compared on the job's own bounds rather than segment by segment: a
// re-placement is a translation of the whole job, which is exactly what the
// bounding box of the toolpath about to run shows.
bool BurnWorkspaceDialog::placementStillMatches() const
{
    if (!m_plannedPath) return false;

    const geometry::RectUm planned = m_plannedPath->bounds;
    const geometry::RectUm actual = m_controller->lastToolpath().bounds;
    if (planned.isEmpty() || actual.isEmpty()) return false;

    const auto near = [](units::Micron a, units::Micron b) {
        return std::llabs(static_cast<long long>(a) - static_cast<long long>(b))
               <= kPlacementToleranceUm;
    };

    return near(planned.left, actual.left) && near(planned.top, actual.top)
           && near(planned.right, actual.right) && near(planned.bottom, actual.bottom);
}

// THE ONE FACT THE SIMULATION DOES NOT HAVE: where the head really is.
// Everything else about the run was known before it started.
void BurnWorkspaceDialog::onPosition(geometry::PointUm position)
{
    if (!m_playing || !m_timeline) return;

    const double wall = static_cast<double>(m_sinceAnchor.elapsed()) / 1000.0;
    const double expected = m_hasAnchor
        ? (m_anchor + (m_headMoving ? wall * m_rate : 0.0))
        : std::min(wall, kInitialExpectedCapSeconds);
    const double window = std::clamp(
        wall * kMaxAnchorSearchRate + kAnchorWindowSlackSeconds,
        kMinAnchorWindowSeconds, kMaxAnchorWindowSeconds);

    const std::optional<double> found = m_timeline->nearestInstant(
        position, m_anchor, window, kAnchorToleranceUm, expected, kAnchorTimePenaltyUmPerSec);
    if (!found) return;

    const double advanced = *found - m_anchor;
    if (advanced > kMotionAdvanceEpsilonSeconds) {
        if (m_hasAnchor && m_headMoving && wall >= kMinRateSampleSeconds) {
            // What the machine actually covered, over the time it actually took.
            // Clamped before smoothing so a single noisy report cannot blow up
            // playback speed or crush it to zero.
            const double measured = std::clamp(advanced / wall, kMinRate, kMaxRate);
            m_rate = std::clamp(0.7 * m_rate + 0.3 * measured, kMinRate, kMaxRate);
        }
        m_anchor = *found;
        m_hasAnchor = true;
        m_headMoving = true;
        m_sinceAnchor.restart();
    } else if (!m_hasAnchor || wall >= kMinRateSampleSeconds) {
        // Machine confirmed stationary (startup latency, dwell, or settling
        // after resume): hold the anchor here without corrupting m_rate, and
        // stop extrapolating ahead until real motion resumes.
        m_anchor = *found;
        m_hasAnchor = true;
        m_headMoving = false;
        m_sinceAnchor.restart();
    }
}

void BurnWorkspaceDialog::tick()
{
    if (!m_playing || !m_timeline) return;

    const double frame =
        std::min(static_cast<double>(m_sinceFrame.restart()) / 1000.0, kMaxFrameStepSeconds);

    // Where the machine should be NOW: its last proven position, carried
    // forward at the rate it has actually been running at -- but never
    // unboundedly. If reports stop advancing (startup latency, stall, or a
    // telemetry gap), the playhead waits within kMaxLeadSeconds of the last
    // proven anchor instead of racing ahead to the end of the timeline.
    const double elapsed = static_cast<double>(m_sinceAnchor.elapsed()) / 1000.0;
    const double rawLead = m_headMoving ? elapsed * m_rate : 0.0;
    const bool leadCapped = rawLead >= kMaxLeadSeconds;
    const double target = m_anchor + std::min(rawLead, kMaxLeadSeconds);

    // Closing the gap is a change of SPEED, never a jump. A playhead that
    // teleported would either skip burn the machine has not done yet or throw
    // the whole burn layer away to seek backwards -- and would read as the
    // stutter this dialog was opened to get rid of.
    // Feedforward is only non-zero while `target` itself is moving; when the
    // head is stationary or the lead cap is reached, feedforward drops to zero
    // so the playhead glides right onto `target` without overshooting it.
    const double baseRate = (m_headMoving && !leadCapped) ? m_rate : 0.0;
    const double error = target - m_playhead;
    const double maxRate = std::min(kMaxCatchUp * std::max(m_rate, 1.0), kHardMaxPlaybackRate);
    const double rate = std::clamp(baseRate + error, 0.0, maxRate);

    double nextPlayhead = m_playhead + frame * rate;
    if (baseRate == 0.0 && error >= 0.0)
        nextPlayhead = std::min(nextPlayhead, target);
    m_playhead = std::min(nextPlayhead, m_timeline->duration());
    m_viewport->seek(m_playhead);
}

void BurnWorkspaceDialog::onConnectionStateChanged(ConnectionState)
{
    // A fresh session starts from a bare bed: the burn on screen belonged to
    // the machine that was connected before it. The simulation survives -- it
    // describes the job, not the connection -- but it is no longer being
    // played, because nothing is running it.
    if (playingSimulation()) {
        m_playing = false;
        m_playTimer->stop();
        m_hasAnchor = false;
        m_headMoving = false;
        return;
    }
    m_viewport->clearTrail();
}

// Sample for sample, with nothing invented in between: whether they came from
// a firmware's stepper trace or from interpolated status reports is the
// controller's business, and it is the same drawing either way. What separates
// a cut from a rapid through the same point is the beam state each sample
// carries -- only what it was on for may be drawn as burned.
void BurnWorkspaceDialog::onMotion(const std::vector<MotionSample>& samples)
{
    for (const MotionSample& sample : samples) {
        m_viewport->setLaserOn(sample.laserOn);
        m_viewport->setHeadPosition(sample.pos);
    }
}
