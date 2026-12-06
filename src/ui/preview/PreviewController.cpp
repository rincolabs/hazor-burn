#include "PreviewController.hpp"

#include "machine/execution/MachineController.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "ui/AppMessageDialog.hpp"
#include "ui/ProgressDialog.h"
#include "ui/preview/PreviewWindow.hpp"

#include <QApplication>
#include <QTimer>
#include <cstdlib>

namespace {

// Long enough that a small job never shows a dialog at all, short enough that
// a big one does not look like a freeze. Matches MainWindow's own delayed
// progress.
constexpr int kDialogDelayMs = 220;
// Movement threshold above which a physical machine's carriage change
// invalidates an already-open Preview (ignores idle polling jitter).
constexpr units::Micron kHeadMoveInvalidateUm = 100;

QString stageMessage(sim::SimulationBuilder::Stage stage, int done, int total)
{
    switch (stage) {
    case sim::SimulationBuilder::Stage::Generating:
        return PreviewController::tr("Generating the toolpath…");
    case sim::SimulationBuilder::Stage::Compiling:
        return PreviewController::tr("Preparing the job for the machine…");
    case sim::SimulationBuilder::Stage::Simulating:
        if (total > 0) {
            return PreviewController::tr("Running the job on the embedded firmware… %1%")
                .arg(qMin(100, done * 100 / total));
        }
        return PreviewController::tr("Running the job on the embedded firmware…");
    }

    return {};
}

} // namespace

PreviewController::PreviewController(MachineController* machine, QWidget* parent)
    : QObject(parent), m_machine(machine), m_parent(parent)
{
    m_builder = new sim::SimulationBuilder(this);
    connect(m_builder, &sim::SimulationBuilder::progress, this, &PreviewController::onProgress);
    connect(m_builder, &sim::SimulationBuilder::finished, this, &PreviewController::onFinished);
    connect(m_builder, &sim::SimulationBuilder::failed, this, &PreviewController::onFailed);

    if (m_machine) {
        // When a physical machine's carriage moves while a Preview window is
        // open, the simulated initial travel (and for Current Position, the
        // placed job itself) no longer matches the machine. Never touches a
        // BurnWorkspaceDialog hand-off (which tracks live motion itself) or
        // the virtual machine.
        connect(m_machine, &MachineController::positionChanged, this,
                [this](geometry::PointUm position) {
            if (m_handOff || !m_window || !m_window->isVisible() || !m_hasSimulatedPlacement)
                return;
            if (machine::isVirtualMachine(m_simulatedProfile.id))
                return;
            const bool moved =
                std::llabs(static_cast<long long>(position.x) - m_simulatedPlacement.headStart.x)
                    > kHeadMoveInvalidateUm
                || std::llabs(static_cast<long long>(position.y) - m_simulatedPlacement.headStart.y)
                    > kHeadMoveInvalidateUm;
            if (!moved)
                return;
            m_hasSimulatedPlacement = false;
            m_window->markStale(
                tr("The machine head moved — reopen Preview to rebuild it"));
        });
    }
}

PreviewController::~PreviewController() = default;

void PreviewController::open(const Document& document, const QRectF& materialUm)
{
    // This result belongs to the Preview window; drop any hand-off still
    // waiting. Reported as cancelled, because that is what it is from the
    // waiter's point of view -- its run was taken away, not attempted.
    finishHandOff(true, nullptr, nullptr);
    m_materialUm = materialUm;
    startCalculation(document, tr("Preparing the preview…"));
}

void PreviewController::buildRun(const Document& document, RunHandler ready)
{
    finishHandOff(true, nullptr, nullptr);
    m_handOff = std::move(ready);

    // Nothing was started and the user has already been told why: not a
    // cancellation, so the caller is free to carry on without a run.
    if (!startCalculation(document, tr("Preparing the job…")))
        finishHandOff(false, nullptr, nullptr);
}

void PreviewController::finishHandOff(bool cancelled,
                                      std::shared_ptr<const cam::Toolpath> toolpath,
                                      std::shared_ptr<const sim::SimulationTimeline> timeline,
                                      geometry::PointUm placementDelta)
{
    if (!m_handOff)
        return;

    // Cleared BEFORE the call: the handler is free to start a calculation of
    // its own, and must not find its own hand-off overwritten by this one.
    const RunHandler handler = std::move(m_handOff);
    m_handOff = nullptr;
    // Copied before invoking the handler so a synchronous follow-up request
    // cannot overwrite m_simulatedPlacement under a const reference.
    const machine::JobPlacement placement = m_simulatedPlacement;
    handler(cancelled, std::move(toolpath), std::move(timeline), placement,
            placementDelta);
}

bool PreviewController::startCalculation(const Document& document, const QString& message)
{
    if (!m_machine)
        return false;

    // Resolve the offline request BEFORE releaseFirmware() disconnects the
    // Virtual Machine: disconnecting clears MachineController::lastPosition(),
    // which would otherwise erase the head position a Current Position preview
    // is supposed to simulate from.
    //
    // The profile of the machine the job TARGETS, not the virtual machine's
    // hardcoded figures: a job prepared for a 1300x900 bed is previewed
    // against that envelope even though no machine is connected.
    MachineController::OfflineRequest offline = m_machine->prepareOffline(document);
    if (!offline.ok()) {
        machine::SimDiagnostic diagnostic;
        diagnostic.cause = machine::SimDiagnostic::Cause::Simulation;
        diagnostic.title = tr("This job could not be prepared for preview");
        diagnostic.explanation = offline.errorMessage;
        reportDiagnostic(diagnostic);
        return false;
    }

    if (!releaseFirmware())
        return false;

    if (!offline.snapshot.outOfWorkAreaObjects.empty()) {
        bool hasInsideObjects = false;
        for (const cam::JobOperationSnapshot& op : offline.snapshot.operations) {
            if (!op.objects.empty()) {
                hasInsideObjects = true;
                break;
            }
        }
        const std::size_t excludedCount = offline.snapshot.outOfWorkAreaObjects.size();
        if (!hasInsideObjects) {
            AppMessageDialog::warning(
                m_parent, tr("Objects outside the work area"),
                excludedCount == 1
                    ? tr("1 object with assigned operations is outside the work area and will not "
                         "be calculated.\n\nOnly objects inside the work area are calculated. "
                         "Move it inside the work area and try again.")
                    : tr("%1 objects with assigned operations are outside the work area and will "
                         "not be calculated.\n\nOnly objects inside the work area are calculated. "
                         "Move them inside the work area and try again.")
                          .arg(excludedCount));
            return false;
        }
        // Only alert here for Preview itself; buildRun() (Burn workspace) has
        // already alerted the operator before asking for the run.
        if (!m_handOff) {
            AppMessageDialog::warning(
                m_parent, tr("Objects outside the work area"),
                excludedCount == 1
                    ? tr("1 object with assigned operations is outside the work area and will not "
                         "be calculated.\n\nOnly objects inside the work area will be calculated.")
                    : tr("%1 objects with assigned operations are outside the work area and will "
                         "not be calculated.\n\nOnly objects inside the work area will be "
                         "calculated.")
                          .arg(excludedCount));
        }
    }

    m_simulatedProfile = offline.profile;
    m_simulatedPlacement = offline.placement;
    m_hasSimulatedPlacement = false;

    sim::SimulationBuilder::Request request;
    request.snapshot = std::move(offline.snapshot);
    request.profile = offline.profile;
    request.compiler = std::move(offline.compiler);
    request.placement = offline.placement;
    request.machineConnected = offline.machineConnected;
    request.workOffset = offline.workOffset;
    request.overlapRemoval = offline.overlapRemoval;
    request.generation = ++m_generation;

    showDialog(message);
    m_builder->request(std::move(request));

    return true;
}

// The firmware is one instance, and a connected virtual machine owns it.
// Taking it away behind the operator's back could abort a run, so the choice is
// theirs to make -- and only when there is no run to lose.
bool PreviewController::releaseFirmware()
{
    if (!machine::isVirtualMachine(m_machine->profile().id)
        || m_machine->connectionState() == ConnectionState::Disconnected) {
        return true;
    }

    const JobLifecycleState job = m_machine->lifecycleState();
    if (job == JobLifecycleState::Running || job == JobLifecycleState::Paused
        || job == JobLifecycleState::Queued || job == JobLifecycleState::Planning
        || job == JobLifecycleState::Compiling) {
        AppMessageDialog::information(m_parent, tr("Preview Unavailable"),
            tr("The Hazor Virtual Machine is running a job. The preview is pre-calculated on "
               "the same firmware, so it can be built once that run has finished."));
        return false;
    }
    if (!AppMessageDialog::confirm(m_parent, tr("Disconnect the Virtual Machine?"),
            tr("The preview is pre-calculated on the same firmware the Hazor Virtual Machine "
               "runs on, so the machine has to be disconnected first.\n\n"
               "Disconnect it and build the preview?"))) {
        return false;
    }
    m_machine->disconnectFromMachine();

    return true;
}

void PreviewController::showDialog(const QString& message)
{
    if (!m_dialog) {
        m_dialog = new ProgressDialog(m_parent);
        m_dialog->setWindowTitle(tr("Preview"));
        connect(m_dialog, &ProgressDialog::cancelRequested, this, &PreviewController::cancel);
    }

    // Re-armed on every open, not once at construction. The dialog is kept and
    // reused between previews, and cancelling one disables its button and
    // latches wasCanceled() -- so a dialog set up only the first time came
    // back for the second preview with Cancel already greyed out and dead.
    // setCancelable() is what clears both (and is a no-op for the layout when
    // the value has not changed), which is how MainWindow::showProgress() uses
    // it too. Cancelling is the whole reason this dialog is cancelable: a big
    // job takes long enough that changing your mind has to be possible.
    m_dialog->setCancelable(true);
    m_dialog->setMessage(message);
    m_dialog->setProgressValue(-1);

    if (!m_dialogDelay) {
        m_dialogDelay = new QTimer(this);
        m_dialogDelay->setSingleShot(true);
        connect(m_dialogDelay, &QTimer::timeout, this, [this]() {
            if (!m_builder->isRunning() || !m_dialog)
                return;
            m_dialog->show();
            m_dialog->raise();
            m_dialog->activateWindow();
        });
    }
    m_dialogDelay->start(kDialogDelayMs);
}

void PreviewController::closeDialog()
{
    if (m_dialogDelay)
        m_dialogDelay->stop();
    if (m_dialog)
        m_dialog->hide();
}

void PreviewController::cancel()
{
    m_hasSimulatedPlacement = false;
    // The generation moves on, so a result already on its way back is ignored
    // as well.
    ++m_generation;
    m_builder->cancel();
    closeDialog();
    // Whoever was waiting for this run is told it is not coming rather than
    // left holding a callback that will never fire -- and told that a person
    // stopped it, which for a caller about to start a job is the difference
    // between carrying on and standing down.
    finishHandOff(true, nullptr, nullptr);
}

void PreviewController::invalidate(const QString& reason)
{
    m_hasSimulatedPlacement = false;
    cancel();
    if (m_window)
        m_window->markStale(reason);
}

void PreviewController::onProgress(sim::SimulationBuilder::Stage stage, int done, int total,
                                   quint64 generation)
{
    if (generation != m_generation || !m_dialog)
        return;

    m_dialog->setMessage(stageMessage(stage, done, total));
    m_dialog->setProgressValue(stage == sim::SimulationBuilder::Stage::Simulating && total > 0
                                   ? qMin(100, done * 100 / total) : -1);
}

void PreviewController::onFinished(std::shared_ptr<const cam::Toolpath> toolpath,
                                   std::shared_ptr<const sim::SimulationTimeline> timeline,
                                   QStringList notes, geometry::PointUm placementDelta,
                                   quint64 generation)
{
    if (generation != m_generation)
        return;

    closeDialog();

    if (!timeline || timeline->isEmpty()) {
        machine::SimDiagnostic diagnostic;
        diagnostic.cause = machine::SimDiagnostic::Cause::JobParameters;
        diagnostic.title = tr("This job does not move the head");
        diagnostic.explanation = tr("The job was calculated but produced no movement, so there "
                                    "is nothing to play.");
        diagnostic.remedy = tr("Check that the operations have objects assigned and that their "
                               "speed and power are above zero.");
        // Said first, then handed on: whoever was waiting may act on this
        // the moment it hears, and a job must not start behind an error the
        // operator has not seen yet.
        reportDiagnostic(diagnostic);
        finishHandOff(false, nullptr, nullptr);
        return;
    }

    if (m_handOff) {
        finishHandOff(false, std::move(toolpath), std::move(timeline), placementDelta);
        return;
    }

    if (!m_window) {
        m_window = new PreviewWindow(m_parent);
        m_window->setAttribute(Qt::WA_DeleteOnClose);
        // A preview nobody is watching is a preview nobody is waiting for.
        connect(m_window, &PreviewWindow::closed, this, &PreviewController::cancel);
    }

    m_hasSimulatedPlacement = true;
    m_window->setMachine(m_simulatedProfile);
    m_window->setPlannedPath(std::move(toolpath));
    m_window->setMaterial(m_materialUm);
    m_window->setTimeline(std::move(timeline));
    m_window->setNotes(notes);
    m_window->show();
    m_window->raise();
    m_window->activateWindow();
}

void PreviewController::onFailed(const machine::SimDiagnostic& diagnostic, quint64 generation)
{
    if (generation != m_generation)
        return;

    closeDialog();
    // Reported BEFORE the hand-off, for the same reason: the caller may fire a
    // laser on hearing back, and this has to have been acknowledged by then.
    reportDiagnostic(diagnostic);
    finishHandOff(false, nullptr, nullptr);
}

// One place where a firmware message becomes something a user can act on. The
// cause decides the severity: a job the user can fix is a warning about their
// job, while a simulated controller that misbehaved is an error about the
// preview -- and the firmware's own line is only ever in the details.
void PreviewController::reportDiagnostic(const machine::SimDiagnostic& diagnostic)
{
    const QString title = diagnostic.title.isEmpty() ? tr("The preview could not be calculated")
                                                     : diagnostic.title;
    QString body = diagnostic.explanation;
    if (!diagnostic.remedy.isEmpty())
        body += (body.isEmpty() ? QString() : QStringLiteral("\n\n")) + diagnostic.remedy;

    const QString details = diagnostic.raw.isEmpty()
                                ? QString()
                                : tr("The controller reported: %1").arg(diagnostic.raw);

    if (diagnostic.cause == machine::SimDiagnostic::Cause::JobParameters)
        AppMessageDialog::warning(m_parent, title, body, details);
    else
        AppMessageDialog::error(m_parent, title, body, details);
}
