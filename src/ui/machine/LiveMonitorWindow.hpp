#pragma once

#include "cam/Toolpath.hpp"
#include "machine/execution/MachineController.hpp"

#include <QDialog>

#include <vector>

class MachineViewport;
class QLabel;
class QProgressBar;

// FOLLOWING A PHYSICAL MACHINE AT WORK.
//
// Draws from the reports the controller already sends: this window opens no
// second connection, starts no polling of its own and never touches the G-code
// going out. The acquisition stays where it belongs (GrblSession, the one place
// that asks `?`), and this is simply another observer of it.
//
// The head comes from MachineController::motion, the one feed every live view
// draws from. For a machine that only answers `?` the controller fills that
// feed by interpolating BETWEEN two reported positions, so the picture does
// not jump once a second. That smoothing is for the eye only -- it is never
// reported back as telemetry, and it never runs ahead of the last position the
// controller actually gave, because a position nobody reported is a guess.
//
// Note on what the position means: a GRBL controller has no position feedback.
// What it reports is where the firmware believes the head is, which is not an
// independent measurement of where it physically is.
class LiveMonitorWindow : public QDialog {
    Q_OBJECT

public:
    LiveMonitorWindow(MachineController* controller, QWidget* parent = nullptr);

    void setMachine(const MachineProfile& profile);
    void setPlannedPath(const cam::Toolpath& toolpath);
    // The stock on the bed, in work-space micrometres.
    void setMaterial(const QRectF& materialUm);

private:
    void applyTheme();
    void onMotion(const std::vector<MotionSample>& samples);
    void onLifecycleState(JobLifecycleState state);
    void refreshState();

    MachineController* m_controller = nullptr;
    MachineViewport* m_viewport = nullptr;
    QLabel* m_stateLabel = nullptr;
    QLabel* m_positionLabel = nullptr;
    QLabel* m_powerLabel = nullptr;
    QLabel* m_sourceLabel = nullptr;
    QProgressBar* m_progress = nullptr;

    // The last sample drawn, for the readout. The viewport has already been
    // given every sample of the batch it came from.
    MotionSample m_lastSample;
    bool m_hasSample = false;
    JobLifecycleState m_lastLifecycleState = JobLifecycleState::Idle;
};
