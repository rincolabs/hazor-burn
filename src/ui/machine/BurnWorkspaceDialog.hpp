#pragma once

#include "cam/Toolpath.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/jobs/JobPlacement.hpp"
#include "machine/simulation/SimulationTimeline.hpp"

#include <QDialog>
#include <QElapsedTimer>
#include <QRectF>

#include <functional>
#include <memory>
#include <vector>

class BurnWorkspaceScreen;
class Document;
class MachineViewport;
class QTimer;
class RmlUiView;

// The Burn workspace: opened from the Operation Flow panel's Burn button in
// place of the old submit-then-pop-a-window behaviour. Everything the design
// canvas' BurnWorkspaceV2.dc.html drew by hand -- the header, the status
// card, Job controls, Jog, Job utilities -- is the RmlUi document
// (BurnWorkspaceScreen); the live canvas is NOT: it is THE SAME
// MachineViewport every other machine window already draws through, parked
// as a native child widget over the document's #burn-canvas-host box (see
// syncCanvasGeometry()), because RmlUiView renders its own document into an
// image and has no way to show a second widget's pixels inside it.
//
// An observer of MachineController for everything the viewport needs
// (position, laser state, planned path), same as VirtualMachineWindow/
// LiveMonitorWindow -- this is a fourth home for that glue, not a second way
// to drive the controller (every verb still goes through BurnWorkspaceScreen
// straight into MachineController).
//
// HOW THE RUN IS DRAWN, which is two different things because machines differ
// in what they can tell you, not because this dialog wants two modes:
//
//   a machine that reports its own motion -- the embedded firmware's stepper
//   trace -- is simply drawn, sample for sample, off
//   MachineController::motion. Nothing is invented and nothing needs to be.
//
//   a machine that only answers `?` cannot be drawn that way at all. A
//   running job is polled about once a second, and a second of motion is not
//   a line between its endpoints -- it is whatever the job does in that
//   second. So the run is SIMULATED, on the same firmware and the same
//   pipeline the Preview uses, and that simulation is played back here. The
//   machine's reports are then not the picture but the CLOCK: each one
//   anchors the playhead to where the head really is, so what is on screen is
//   the machine's own progress through a run whose shape was known in advance.
//
// The second is not a fallback with a worse picture -- the geometry is exact
// either way. What it cannot know on its own is timing, which is precisely
// what the controller is asked for.
//
// WHEN the run is calculated matters as much as that it is. Not when this
// dialog opens: between opening and firing the operator frames the job and
// jogs the head, and a job placed from the current position moves with it --
// so a run calculated up front could describe a placement that no longer
// exists by the time Start is pressed. It is calculated after the
// confirmation and before anything is sent, which is the one moment the
// placement is both final and not yet in flight.
class BurnWorkspaceDialog : public QDialog {
    Q_OBJECT

public:
    // Neither raw pointer is owned. `materialUm` is the stock already resolved
    // by the caller (MainWindow::documentMaterialUm()) -- computed once, here
    // and the live monitor and preview windows, from the same Document.
    //
    // What a calculated run is delivered as, exactly once. Null arguments mean
    // there is no run to play -- the machine reports its own motion, or the
    // calculation failed -- and the live feed is used instead. `cancelled`
    // means the operator stopped the preparation, which is not the same thing
    // at all: THE JOB IS NOT SENT.
    // `placement` and `placementDelta` are where that toolpath was put, and
    // are not only for drawing: the calculated plan is the plan that RUNS
    // (MachineController::submitPrepared), and re-placing one needs the
    // reference it was anchored at.
    using RunReady = std::function<void(bool cancelled,
                                        std::shared_ptr<const cam::Toolpath>,
                                        std::shared_ptr<const sim::SimulationTimeline>,
                                        const machine::JobPlacement& placement,
                                        geometry::PointUm placementDelta)>;
    // How this dialog asks its host to calculate the run for the job AS IT
    // STANDS NOW, showing the operator that something is happening. Not a
    // method on this class because the pipeline and its progress dialog belong
    // to the application, not to a modal workspace. A null request means the
    // host has nothing to offer and the live feed is all there is.
    using RunRequest = std::function<void(RunReady)>;

    // `jogSpeedMmPerMin` is the Machine panel's Jog speed, forwarded to the
    // screen's Frame utility (see BurnWorkspaceScreen).
    BurnWorkspaceDialog(MachineController* controller, Document* document,
                        const QRectF& materialUm, double jogSpeedMmPerMin,
                        RunRequest requestRun, QWidget* parent = nullptr);
    ~BurnWorkspaceDialog() override;

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    // Every way this dialog closes funnels through here (Escape, the window
    // close button, reject() from the screen), which is why confirming an
    // active-job abort and standing down any pending plan live here.
    void done(int result) override;

private:
    bool hasActiveJob() const;
    bool confirmCloseIfJobActive();
    void resetPlaybackState();
    void syncCanvasGeometry();
    void onLifecycleState(JobLifecycleState state);
    void onConnectionStateChanged(ConnectionState state);
    void onMotion(const std::vector<MotionSample>& samples);
    // A status report landed: the machine says where it actually is, which is
    // the one fact the simulation does not have.
    void onPosition(geometry::PointUm position);
    // One frame of playback.
    void tick();
    // The operator confirmed: calculate the run, then send the job.
    void onStartConfirmed();
    // A calculated run arrived (or did not). Installs it and starts the job,
    // unless the operator cancelled the preparation.
    void installRun(bool cancelled, std::shared_ptr<const cam::Toolpath> toolpath,
                    std::shared_ptr<const sim::SimulationTimeline> timeline,
                    const machine::JobPlacement& placement,
                    geometry::PointUm placementDelta);
    // Every assigned object sits outside the work area, so there is nothing
    // to burn. See the .cpp for why this is not only a showEvent() check.
    void maybeWarnAllOutOfWorkArea();
    bool playingSimulation() const { return m_timeline != nullptr; }
    // Tears down an installed simulation and reconnects the live motion feed
    // (when preparation was cancelled/refused, placement drifted, or the
    // operator jogs/re-plans after a run).
    void dropSimulation();
    // Whether the job the controller is about to run is still the one that
    // was simulated. See the .cpp.
    bool placementStillMatches() const;

    MachineController* m_controller = nullptr;
    Document* m_document = nullptr;
    BurnWorkspaceScreen* m_screen = nullptr;
    RmlUiView* m_view = nullptr;
    MachineViewport* m_viewport = nullptr;

    // ---- the calculated run, and the clock that plays it
    RunRequest m_requestRun;
    // Guards against a second Start while one is still being calculated: the
    // confirmation panel is already gone, so the button underneath it is live
    // again.
    bool m_preparing = false;
    bool m_allOutOfWorkAreaAlertShown = false;
    bool m_confirmingClose = false;
    bool m_closingConfirmed = false;
    JobLifecycleState m_lastLifecycleState = JobLifecycleState::Idle;
    std::shared_ptr<const cam::Toolpath> m_plannedPath;
    std::shared_ptr<const sim::SimulationTimeline> m_timeline;
    QTimer* m_playTimer = nullptr;
    QElapsedTimer m_sinceFrame;
    bool m_playing = false;

    // Where the playhead is, and where the machine last PROVED it was. The
    // playhead only ever moves forward -- a job cannot un-execute, and seeking
    // backwards would throw away the burn layer and redraw the whole run --
    // so a machine found to be behind it is caught up with by slowing down
    // rather than by jumping back.
    double m_playhead = 0.0;
    double m_anchor = 0.0;
    bool m_hasAnchor = false;
    // True once the controller's reports show the head actually advancing
    // along the timeline (cleared on fresh start, pause resume, or when a
    // report confirms the head is stationary so the playhead waits rather than
    // running ahead during startup or dwell).
    bool m_headMoving = false;
    QElapsedTimer m_sinceAnchor;
    // Timeline seconds per real second, measured between consecutive moving
    // anchors: a feed-rate override, a tougher material or an optimistic
    // estimate all show up here rather than as drift nobody corrects.
    double m_rate = 1.0;
};
