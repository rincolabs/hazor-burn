#pragma once

#include "cam/Toolpath.hpp"
#include "geometry/PointUm.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/jobs/JobPlacement.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

#include <QElapsedTimer>
#include <QTimer>

#include <memory>
#include <vector>

class Document;

namespace burnui {

using Rml::String;

// One key of the 3x3 jog pad, or the Step/Utilities row buttons -- the same
// small shape for every flat, indexed, click-only list this screen binds.
struct JogKey {
    String label;
    bool off = false;
    bool primary = false; // the centre key (go to job origin)
};

struct JogStep {
    String label;
    bool on = false;
};

struct UtilityAction {
    String label;
    String hint;
    bool off = false;
};

struct IssueRow {
    String text;
    String color;
};

struct StatusModel {
    String title;
    String sub;
    String badge;
    String badgeCls;
    String dot;  // "#rrggbb"
    String bar;  // "#rrggbb"
};

} // namespace burnui

// The Burn workspace: a confirm-before-firing dialog opened from the
// Operation Flow panel's Burn button (BurnWorkspaceDialog hosts it, and owns
// the MachineViewport parked over #burn-canvas-host -- see its header).
//
// The view model behind src/resources/rmlui/burn/workspace.rml, ported from
// the design canvas' BurnWorkspaceV2.dc.html. Every verb (submit, pause,
// resume, stop, frame, jog, go-to-origin, unlock) calls straight through to
// the app's ONE MachineController -- the same entry points MachinePanel,
// MachineBottomPanel and JobProgressPanel already drive -- so a command never
// goes out through a path this screen invented for itself.
class BurnWorkspaceScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    // Neither pointer is owned; both outlive this screen (MainWindow's
    // MachineController and the document tab's Document). `jogSpeedMmPerMin`
    // is the Machine panel's Jog speed, captured once at open time (the
    // dialog is modal, so it cannot change underneath this screen) -- the
    // speed Frame traces the job outline at, same as the canvas's own
    // Frame button.
    BurnWorkspaceScreen(MachineController* controller, Document* document,
                        double jogSpeedMmPerMin, QObject* parent = nullptr);
    ~BurnWorkspaceScreen() override;

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

    // Sends the job. Split out of the confirmation verb because the host
    // (BurnWorkspaceDialog) has work to do in between -- calculating the run
    // it is about to draw -- and that work must happen with the job placed
    // exactly as it will be sent, which is only true once the operator has
    // confirmed and before anything else can move the head.
    void beginRun();
    // Sends the job the host ALREADY PLANNED while calculating the run it is
    // about to draw, instead of making the controller resolve, generate,
    // sequence and compile the same document a second time
    // (MachineController::submitPrepared). beginRun() stays for the case where
    // there was no calculation to hand over.
    void beginPreparedRun(std::shared_ptr<const cam::Toolpath> toolpath,
                          const machine::JobPlacement& placement,
                          geometry::PointUm placementDelta);

signals:
    // The operator pressed "Start now". NOTHING has been sent yet: the host
    // decides when, by calling beginRun().
    void startConfirmed();

private:
    void rebuild();
    void refresh();
    // Jog/Home/Frame/Unlock's gate: a run from an EARLIER Burn still Running
    // or Paused in the background owns the lifecycle MachineController is
    // tracking for it, and so does a plan this screen has already asked for
    // and not yet been given.
    bool jobInFlight() const;

    void onLifecycleStateChanged(JobLifecycleState state);
    void onPositionChanged(geometry::PointUm position);
    void onConnectionStateChanged(ConnectionState state);
    void onStatusChanged(const MachineStatus& status);
    void onProgressChanged(int done, int total);
    void onDeviceError(const MachineError& error);
    void tick();

    void evStartOrResume(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancelStart(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancelPreparation(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evConfirmStart(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPause(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evStop(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evJogKey(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evPickJogStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evRunUtility(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);

    // Elapsed time is tracked here rather than anywhere in machine_lib:
    // Spooler/IDeviceSession report lines sent, never wall-clock time, and no
    // other view has ever needed a stopwatch on a run before this one did.
    double elapsedSeconds() const;
    void freezeElapsed();
    void startFreshRun();
    void resumeElapsed();

    MachineController* m_controller = nullptr;
    Document* m_document = nullptr;

    bool m_confirming = false;
    bool m_framed = false;
    int m_jogStepIndex; // index into the 0.1/1/10/50 mm steps -- see the .cpp
    double m_jogSpeedMmPerMin = 0.0;
    QString m_lastError;

    // Elapsed-time bookkeeping (see elapsedSeconds()).
    double m_elapsedAccumulated = 0.0;
    bool m_timing = false;
    bool m_freshRun = false;
    QElapsedTimer m_segmentTimer;
    QTimer m_tickTimer;

    int m_progressDone = 0;
    int m_progressTotal = 0;
    bool m_hasPosition = false;
    geometry::PointUm m_position;
    bool m_everSubmitted = false;

    // Parallel to m_utilities: which verb each row runs (0 = Frame, 1 = Unlock).
    // Both rows always exist (disabled via UtilityAction::off rather than
    // removed, so the row count and order never change) -- evRunUtility()
    // only gets the row's index back.
    std::vector<int> m_utilityCodes;

    // --- bound model
    burnui::String m_projectLine;
    burnui::String m_machineLine;
    burnui::String m_connLabel;
    burnui::String m_connCls;
    burnui::StatusModel m_status;
    burnui::String m_progressText;
    burnui::String m_progressWidth;
    burnui::String m_elapsed;
    burnui::String m_remaining;
    burnui::String m_estimate;
    bool m_confirmingVar = false;
    // Planning or compiling, which is the one state in this screen the
    // operator can only get OUT of by cancelling: it is seconds of work on a
    // worker thread, and the laser has not fired yet.
    bool m_preparingVar = false;
    burnui::String m_preparingTitle;
    burnui::String m_preparingSub;
    burnui::String m_framedText;
    burnui::String m_framedColor;
    burnui::String m_jobOriginText;
    burnui::String m_startLabel;
    bool m_startDisabled = true;
    bool m_pauseDisabled = true;
    bool m_stopDisabled = true;
    burnui::String m_controlsHint;
    burnui::String m_jogPos;
    burnui::String m_jogHint;
    Rml::Vector<burnui::JogKey> m_jogKeys;
    Rml::Vector<burnui::JogStep> m_jogSteps;
    Rml::Vector<burnui::UtilityAction> m_utilities;
    bool m_hasIssues = false;
    Rml::Vector<burnui::IssueRow> m_issues;
};
