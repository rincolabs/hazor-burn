#pragma once

#include "machine/execution/MachineController.hpp"
#include "machine/jobs/JobValidator.hpp"

#include <QWidget>

class QPushButton;
class QProgressBar;
class QLabel;
class QListWidget;

// The Burn view's Progress + Validation panel (merges the two named in
// CAM-ARCHITECTURE.md §C.11's table into one implementer-level grouping,
// same rationale as MachinePanel) -- the four user verbs of the job
// lifecycle (§C.10): Plan, Submit, Pause/Resume, Stop. The UI never
// drives the lifecycle any other way.
class JobProgressPanel : public QWidget {
    Q_OBJECT

public:
    explicit JobProgressPanel(QWidget* parent = nullptr);

    void setLifecycleState(JobLifecycleState state);
    void setValidation(const ValidationResult& result);
    void setProgress(int done, int total);
    // What the planned job is expected to cost. estimateJob() has always
    // computed this and nothing ever displayed it, so the panel asked the
    // operator to start a run with no idea whether it was a two-minute or a
    // two-hour one. `hasPlan` false blanks the row rather than showing a
    // stale figure from the plan before this one.
    void setEstimate(const cam::JobEstimate& estimate, bool hasPlan);

signals:
    void planRequested();
    void submitRequested();
    void pauseRequested();
    void resumeRequested();
    void stopRequested();

private:
    void setupUi();
    void applyTheme();
    void updateButtons();

    QPushButton* m_planBtn = nullptr;
    QPushButton* m_submitBtn = nullptr;
    QPushButton* m_pauseBtn = nullptr;
    QPushButton* m_resumeBtn = nullptr;
    QPushButton* m_stopBtn = nullptr;
    QProgressBar* m_progressBar = nullptr;
    QLabel* m_stateLabel = nullptr;
    QLabel* m_estimateLabel = nullptr;
    QListWidget* m_issuesList = nullptr;

    JobLifecycleState m_state = JobLifecycleState::Idle;
};
