#pragma once

#include "cam/Toolpath.hpp"
#include "machine/execution/MachineController.hpp"

#include <QDialog>

#include <vector>

class MachineViewport;
class QLabel;
class QProgressBar;

// A WINDOW ONTO THE VIRTUAL MACHINE, AND NOTHING MORE.
//
// The bed, the job's trajectory, what the beam has burned and where the head
// is, for the grblHAL firmware compiled into the application.
//
// An observer, not a second controller. Jog, Home, Frame, Connect, Start,
// Pause and Stop all stay in the Machine panel, which is the one authority over
// the session; this window reports what the firmware did with those commands
// and offers none of its own. Closing it does not touch the session either --
// the machine keeps running with its window shut.
class VirtualMachineWindow : public QDialog {
    Q_OBJECT

public:
    VirtualMachineWindow(MachineController* controller, QWidget* parent = nullptr);

    // The trajectory of the job on screen, so the bed is not empty before a
    // run starts. Drawn as a plan; what the beam actually burns comes from the
    // firmware.
    void setPlannedPath(const cam::Toolpath& toolpath);
    // The stock on the bed, in work-space micrometres.
    void setMaterial(const QRectF& materialUm);
    void setMachine(const MachineProfile& profile);

private:
    void applyTheme();
    // Where the head has been since the last batch. The embedded firmware
    // reports its own stepper trace, which is why this window animates at
    // render rate while status is polled once a second -- but it arrives
    // through the same MachineController feed every other live view reads,
    // and nothing here depends on which machine produced it.
    void onMotion(const std::vector<MotionSample>& samples);
    void onLifecycleState(JobLifecycleState state);
    void refreshState();

    MachineController* m_controller = nullptr;
    MachineViewport* m_viewport = nullptr;
    QLabel* m_stateLabel = nullptr;
    QLabel* m_positionLabel = nullptr;
    QLabel* m_powerLabel = nullptr;
    QLabel* m_speedLabel = nullptr;
    QProgressBar* m_progress = nullptr;

    // Derived from consecutive trace samples: the controller's status report
    // carries no feed rate, and asking for one would be a query the doc's
    // polling budget does not have room for.
    double m_speedMmPerSec = 0.0;
    bool m_hasPreviousSample = false;
    MotionSample m_previousSample;
    JobLifecycleState m_lastLifecycleState = JobLifecycleState::Idle;
};
