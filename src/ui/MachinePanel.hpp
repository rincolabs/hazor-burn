#pragma once

#include "machine/controller/IDeviceSession.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <QWidget>
#include <vector>

class QComboBox;
class QPushButton;
class QLabel;

// The Burn view's Machine + Connection panel (CAM-ARCHITECTURE.md §C.11's
// table lists these as two; merged here into one implementer-level UI
// grouping over the same MachineController -- not a change to the
// underlying MachineProfile/ControllerCapabilities/IDeviceSession model).
// Lets the user pick a registered MachineProfile (MachineStore),
// connect/disconnect, see connection + firmware status, and issue
// home/frame/jog.
class MachinePanel : public QWidget {
    Q_OBJECT

public:
    explicit MachinePanel(QWidget* parent = nullptr);

    void setProfiles(const std::vector<MachineProfile>& profiles, MachineId selected);
    void setConnectionState(ConnectionState state);
    // Jog/Home/Frame are refused by GrblSession while a job streams (they
    // write outside the flow-control window), and Frame additionally needs
    // a validated plan -- so this panel has to know the JOB state, not just
    // the connection state, or it keeps offering buttons the session will
    // silently drop.
    void setLifecycleState(JobLifecycleState state);
    void setFirmwareInfo(const FirmwareInfo& info);
    void setCapabilities(const ControllerCapabilities& capabilities);
    void setMachineStatus(const MachineStatus& status);
    void setPosition(geometry::PointUm position);

signals:
    void machineSelected(MachineId id);
    void connectRequested();
    void disconnectRequested();
    void homeRequested();
    void frameRequested();
    void jogRequested(units::Micron dx, units::Micron dy);
    void unlockRequested();
    void manageMachinesRequested();
    void presetsRequested();
    void goToPositionRequested();

private:
    void setupUi();
    void applyTheme();
    void updateButtons();

    QComboBox* m_machineCombo = nullptr;
    QPushButton* m_manageBtn = nullptr;
    QPushButton* m_connectBtn = nullptr;
    QPushButton* m_disconnectBtn = nullptr;
    QPushButton* m_homeBtn = nullptr;
    QPushButton* m_frameBtn = nullptr;
    QPushButton* m_unlockBtn = nullptr;
    QPushButton* m_presetsBtn = nullptr;
    QPushButton* m_goToPositionBtn = nullptr;
    // Held as members only so updateButtons() can disable them: these were
    // locals, which is exactly why jog stayed enabled for the whole
    // duration of a run.
    std::vector<QPushButton*> m_jogButtons;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_firmwareLabel = nullptr;
    QLabel* m_positionLabel = nullptr;

    ConnectionState m_connectionState = ConnectionState::Disconnected;
    JobLifecycleState m_lifecycleState = JobLifecycleState::Idle;
    ControllerCapabilities m_capabilities;
    bool m_updatingCombo = false;
};
