#pragma once

#include "machine/jobs/JobPlacement.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/simulation/SimulationBuilder.hpp"
#include "machine/simulator/SimDiagnostics.hpp"

#include <QObject>
#include <QPointer>
#include <QRectF>

#include <functional>

class Document;
class MachineController;
class PreviewWindow;
class ProgressDialog;
class QTimer;

// WHAT HAPPENS BETWEEN ASKING FOR A PREVIEW AND GETTING ONE.
//
// Calculating a preview is not instant -- a dithered photograph is millions of
// G-code lines, generated, compiled and then run through the embedded firmware
// -- so the asking and the showing are two moments, and the user is in front of
// a progress dialog with a Cancel button in between. Nothing here runs on the
// UI thread except the part that has to (reading the Document).
//
// This owns the whole episode: the dialog, the calculation, the window, and the
// one rule that ties them together -- a preview nobody is waiting for is a
// preview that gets cancelled. Closing either the dialog or the window stops
// the calculation; a second request supersedes the first.
class PreviewController : public QObject {
    Q_OBJECT

public:
    PreviewController(MachineController* machine, QWidget* parent);
    ~PreviewController() override;

    // `materialUm` is the stock on the bed, in work-space micrometres.
    void open(const Document& document, const QRectF& materialUm);

    // The same calculation, handed to a caller that will show it somewhere
    // else instead of in the Preview window -- the Burn workspace, which needs
    // exactly this timeline to draw a machine that cannot report its own
    // motion (see BurnWorkspaceDialog). Reuses this object's builder, its
    // delayed progress dialog, its Cancel and its diagnostics, because
    // "calculate this job's run and tell the user how it is going" is one
    // episode however it ends.
    //
    // `ready` is called exactly once, whatever happens. `cancelled` separates
    // the two ways of getting nothing back, and they are NOT the same answer:
    // a calculation that failed leaves the caller to carry on without a run,
    // while one the operator cancelled is the operator saying no -- and a
    // caller that was about to fire a laser must be able to tell those apart.
    // `placement` and `placementDelta` describe where that toolpath was put:
    // the caller does not only DRAW this run, it submits it
    // (MachineController::submitPrepared), and a plan cannot be re-placed
    // without knowing the reference it was anchored at. Both are meaningless
    // when the toolpath is null.
    using RunHandler = std::function<void(bool cancelled,
                                          std::shared_ptr<const cam::Toolpath>,
                                          std::shared_ptr<const sim::SimulationTimeline>,
                                          const machine::JobPlacement& placement,
                                          geometry::PointUm placementDelta)>;
    void buildRun(const Document& document, RunHandler ready);
    // Drops any calculation in flight and takes the dialog down. The window,
    // if one is open, is left alone -- what it is showing is still valid.
    void cancel();
    // The job itself changed, so neither a calculation in flight nor a window
    // already playing one is about this document any more.
    void invalidate(const QString& reason);

private:
    void onProgress(sim::SimulationBuilder::Stage stage, int done, int total, quint64 generation);
    void onFinished(std::shared_ptr<const cam::Toolpath> toolpath,
                    std::shared_ptr<const sim::SimulationTimeline> timeline,
                    QStringList notes, geometry::PointUm placementDelta,
                    quint64 generation);
    void onFailed(const machine::SimDiagnostic& diagnostic, quint64 generation);
    bool releaseFirmware();
    // The request every entry point shares. false when nothing was started,
    // and the user has already been told why.
    bool startCalculation(const Document& document, const QString& message);
    // Calls the pending hand-off exactly once, if there is one, and clears it.
    void finishHandOff(bool cancelled, std::shared_ptr<const cam::Toolpath> toolpath,
                       std::shared_ptr<const sim::SimulationTimeline> timeline,
                       geometry::PointUm placementDelta = {});
    void showDialog(const QString& message);
    void closeDialog();
    void reportDiagnostic(const machine::SimDiagnostic& diagnostic);

    // Set for the duration of a buildRun(): the result goes here rather than
    // into the Preview window. Cleared as soon as it has been called, so a
    // later preview of its own is unaffected.
    RunHandler m_handOff;

    MachineController* m_machine = nullptr;
    QWidget* m_parent = nullptr;
    sim::SimulationBuilder* m_builder = nullptr;
    ProgressDialog* m_dialog = nullptr;
    // Shown on a delay: a small job is calculated in the time it takes a
    // dialog to appear, and flashing one at the user is worse than no dialog.
    QTimer* m_dialogDelay = nullptr;
    QPointer<PreviewWindow> m_window;

    // The stamp a result is judged against: a timeline for a document that has
    // since been edited, or for a request the user cancelled, is not shown.
    quint64 m_generation = 0;
    QRectF m_materialUm;
    // The exact machine profile and placement captured when the current
    // calculation started, so the Preview window always displays the machine
    // that was actually simulated and detects when a physical machine's head
    // moves away from the simulated start position.
    MachineProfile m_simulatedProfile;
    machine::JobPlacement m_simulatedPlacement;
    bool m_hasSimulatedPlacement = false;
};
