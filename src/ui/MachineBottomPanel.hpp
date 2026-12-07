#pragma once

#include "geometry/PointUm.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <QColor>
#include <QWidget>
#include <optional>
#include <vector>

class AppComboBox;
class QAbstractButton;
class QButtonGroup;
class QCheckBox;
class QLabel;
class QMenu;
class QToolButton;
class ScrubbableValueInput;
class JogPadButton;
class MachineReadout;
class MachineSelectorButton;
class MachineStatusPill;

// The bottom panel's Machine tab: everything that acts on the CONNECTED
// device, next to the Operation Flow and Console tabs it shares the region
// with. Profiles, work areas and machine origins stay in Machine Manager --
// this panel reads a profile and drives a session, it never edits one. The
// one exception is job placement (Start From, the nine-dot Job Origin and
// the user origin, feat-audid-origin.md §1-3): the operator's per-run
// choice, which lives next to the jog keys here as is common in
// industry-standard laser software, and is persisted with the machine by MainWindow.
//
// It does not replace the Burn view's MachinePanel dock; both observe the
// same MachineController, and MainWindow pushes the same state to each.
class MachineBottomPanel final : public QWidget {
    Q_OBJECT

public:
    explicit MachineBottomPanel(QWidget* parent = nullptr);

    QSize sizeHint() const override;

    void setProfiles(const std::vector<MachineProfile>& profiles, MachineId selected);
    void setConnectionState(ConnectionState state);
    // Jog, Home, Frame and the origin verbs are refused by the session while
    // a job streams (they write outside the flow-control window), so the
    // panel has to know the JOB state too -- the same reason
    // MachinePanel::setLifecycleState() exists.
    void setLifecycleState(JobLifecycleState state);
    void setFirmwareInfo(const FirmwareInfo& info);
    void setCapabilities(const ControllerCapabilities& capabilities);
    void setMachineStatus(const MachineStatus& status);
    void setPosition(geometry::PointUm position);
    void setZPosition(units::Micron deviceZ);
    // The selected machine's placement choice, and the user origin the
    // controller holds for it (none until Set origin is clicked). `stale`
    // flags an origin captured before a disconnect or reset -- see
    // MachineController::userOriginStale().
    void setPlacement(StartFrom startFrom, cam::JobOrigin jobOrigin);
    void setUserOrigin(std::optional<geometry::PointUm> origin, bool stale);
    // The controller's own G54/G92 offset, as last reported.
    void setWorkOffset(std::optional<geometry::PointUm> offset);
    // The feed rate the Jog speed field is showing -- what every jog this
    // panel sends goes out at. Readable because it is not only this panel's
    // any more: the canvas's Go To Position tool moves the head at the speed
    // the operator set HERE, rather than carrying a second speed field that
    // would have to be kept in step with this one.
    double jogSpeedMmPerMin() const;

signals:
    void machineSelected(MachineId id);
    void connectRequested();
    void disconnectRequested();
    void homeRequested();
    void unlockRequested();
    void jogRequested(units::Micron dx, units::Micron dy, units::Micron dz,
                      double feedMmPerMin);
    void setOriginRequested();
    void goToOriginRequested();
    // Send the head to one of the machine's SAVED positions. The panel only
    // asks: which position, and whether the move may happen at all, are
    // MainWindow's -- it owns the preset library and the controller.
    void goToPositionRequested();
    void clearOriginRequested();
    // Put the CONTROLLER's work zero back on its machine zero.
    void clearWorkOffsetRequested();
    void startFromChanged(StartFrom startFrom);
    void jobOriginChanged(cam::JobOrigin jobOrigin);
    void testFireRequested(double powerPercent, int durationMs);
    void stopRequested();
    void calibrateMachineRequested();
    void manageMachinesRequested();
    void closeRequested();

private:
    void setupUi();
    QWidget* buildHeader();
    QWidget* buildInformationColumn(QWidget* parent);
    QWidget* buildControlsColumn(QWidget* parent);
    QWidget* buildJogPad(QWidget* parent);
    QWidget* buildJogSettings(QWidget* parent);
    QWidget* buildActions(QWidget* parent);
    QWidget* buildPlacement(QWidget* parent);
    void applyTheme();
    void updateInformation();
    void updatePlacement();
    void updateStatusPill();
    void updateButtons();
    void updateReadout();
    void showMachineMenu();
    // One step of the selected distance along each axis, in work-space
    // micrometres. The signs are work-space (screen) directions; the session
    // maps them to the controller's own axes.
    void requestJog(int xSteps, int ySteps, int zSteps);
    units::Micron jogStepUm() const;
    QColor stateColor() const;

    std::vector<MachineProfile> m_profiles;
    MachineProfile m_profile;
    FirmwareInfo m_firmware;
    MachineStatus m_status;
    ConnectionState m_connectionState = ConnectionState::Disconnected;
    JobLifecycleState m_lifecycleState = JobLifecycleState::Idle;
    ControllerCapabilities m_capabilities;
    // Absent until the controller reports one: a readout showing 0,00 for a
    // machine that has never said where it is claims something it does not
    // know.
    std::optional<geometry::PointUm> m_position;
    std::optional<units::Micron> m_zPosition;
    StartFrom m_startFrom = StartFrom::AbsoluteCoords;
    cam::JobOrigin m_jobOrigin = cam::JobOrigin::TopLeft;
    std::optional<geometry::PointUm> m_userOrigin;
    bool m_userOriginStale = false;

    MachineStatusPill* m_statusPill = nullptr;
    MachineSelectorButton* m_selector = nullptr;
    QMenu* m_machineMenu = nullptr;
    QToolButton* m_connectButton = nullptr;
    QToolButton* m_calibrateButton = nullptr;
    QLabel* m_controllerValue = nullptr;
    QLabel* m_portValue = nullptr;
    QLabel* m_baudValue = nullptr;
    QLabel* m_workAreaValue = nullptr;
    QLabel* m_laserValue = nullptr;
    QLabel* m_stateValue = nullptr;
    MachineReadout* m_xValue = nullptr;
    MachineReadout* m_yValue = nullptr;
    MachineReadout* m_zValue = nullptr;
    QButtonGroup* m_stepGroup = nullptr;
    ScrubbableValueInput* m_jogSpeedInput = nullptr;
    AppComboBox* m_startFromBox = nullptr;
    QButtonGroup* m_jobOriginGroup = nullptr;
    QLabel* m_userOriginValue = nullptr;
    QLabel* m_workOffsetValue = nullptr;
    QToolButton* m_zeroWorkOffsetButton = nullptr;
    std::optional<geometry::PointUm> m_workOffset;
    QToolButton* m_clearOriginButton = nullptr;
    QCheckBox* m_continuousJog = nullptr;
    // Every button the session refuses while a job owns the channel.
    std::vector<QAbstractButton*> m_manualButtons;
    std::vector<JogPadButton*> m_jogButtons;
    QToolButton* m_homeButton = nullptr;
    QToolButton* m_stopButton = nullptr;
};
