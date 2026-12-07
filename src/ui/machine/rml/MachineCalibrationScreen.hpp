#pragma once

#include "machine/calibration/CalibrationHelpers.hpp"
#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/safety/SafetyEnvelope.hpp"
#include "ui/machine/rml/MachineFormModels.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <QHash>
#include <QString>
#include <QTimer>

#include <map>
#include <optional>
#include <vector>

class MachineController;

namespace Rml {
class Event;
}

namespace machineui {

struct CalStepRow {
    int n = 1;
    String label;
    String sub;
    bool current = false;
    bool done = false;
    bool locked = false;
};

struct CalParamRow {
    String code;
    String text;
};

struct CalAxisRow {
    String label;
    String badge;
    String badgeCls;
    String detail;
    String mr;
};

struct CalCornerHandle {
    String left;
    String top;
    bool selected = false;
    bool done = false;
    bool locked = false;
};

struct CalJogStep {
    String label;
    bool on = false;
};

struct CalSummaryRow {
    String k;
    String v;
    bool hasBadge = false;
    String badge;
    String badgeCls;
};

} // namespace machineui

// Machine Calibration: 5-step guided safety and orientation verification.
// View model behind src/resources/rmlui/machine/calibration.rml.
//
// Steps:
//   1. Prepare          live connection/alarm check, `$$` read, 3 safety checks
//   2. Axis & Movement  safe 10 mm test moves (X then Y, returning to start);
//                       direction fixes stay in MachineProfile (never mutating $3)
//   3. Home             switches ($22=1 -> $H + optional $23 update) or manual
//                       reference corner + safe jog pad + Set Reference Here
//   4. Laser            read-only $30/$31/$32 check (reuses PanelLaser) +
//                       explicit Write $32=1 action when laser mode is off
//   5. Summary          verified setup + exact EEPROM diff + save profile
//
// The laser is never fired anywhere in this wizard.
class MachineCalibrationScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    explicit MachineCalibrationScreen(
        const MachineProfile& profile, MachineController* controller, QObject* parent = nullptr);
    ~MachineCalibrationScreen() override;

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

signals:
    void machineCalibrated(MachineId id, bool orientationChanged);
    void requestSetActive(MachineId id);
    void requestConnect();

private:
    enum class AxisPhase { Ready, Moving, Ask, Returning, Fixed, Stopped, Ok };
    enum class AxisAnswer { None, Yes, Reversed, Swapped };
    enum class HomePhase { Idle, Running, Ask, PickCorner, Stopped };
    enum class MotionKind { None, AxisForward, AxisReturn, Homing, ManualJog };

    void seedFromControllerAndProfile();
    void applyCommissioningSafetyPolicy();
    void restoreSafetyPolicy();

    bool isLiveReadyForProfile() const;
    bool isJobBusy() const;
    bool isAlarmed() const;
    bool isMoving() const;

    void startFirmwareRead();
    void finishFirmwareRead(bool ok);
    void writeFirmwareSetting(int code, int value, const QString& label);
    void resolveFirmwareWrite(bool ok, const QString& errorMessage);
    void resolveManualZero(bool ok, const QString& errorMessage);

    void sendDraftJog(geometry::PointUm workDelta, double feedMmPerMin, MotionKind kind);
    void finishActiveMotion(bool ok, const QString& errorMessage = {});
    void checkMotionSettled();

    void onConnectionStateChanged(ConnectionState state);
    void onStatusChanged(MachineStatus status);
    void onPositionChanged(geometry::PointUm pos);
    void onProtocolLine(DeviceConsoleMessageKind kind, QString text);
    void onDeviceError(MachineError error);

    void rebuild();
    void refresh();
    void saveAndFinish();

    // --- bound property getters/setters (3 safety checkboxes)
    bool getCheck0() const { return m_checks[0]; }
    void setCheck0(bool value);
    bool getCheck1() const { return m_checks[1]; }
    void setCheck1(bool value);
    bool getCheck2() const { return m_checks[2]; }
    void setCheck2(bool value);

    // --- RmlUi event callbacks
    void evGoStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evGoBack(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evGoNext(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evConnectMachine(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evUnlockAlarm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evRereadFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evStopMotion(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evAxisRun(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evAxisAnswerYes(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evAxisAnswerReversed(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evAxisAnswerSwapped(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evAxisRetestAll(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evToggleHomeMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickCorner(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evRunHoming(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evHomeConfirmYes(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evHomeConfirmNo(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogXp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogXm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogYp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogYm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogXmYp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogXpYp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogXmYm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evManualJogXpYm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickJogStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evSetManualHome(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evConfirmManualCornerOnly(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evEnableLaserMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    void handleAxisAnswer(AxisAnswer answer);
    void sendManualJog(int xSteps, int ySteps);

    MachineProfile m_originalProfile;
    MachineProfile m_draftProfile;
    MachineController* m_controller = nullptr;
    bool m_safetyPolicyOverridden = false;
    machine::safety::SafetyPolicy m_savedSafetyPolicy;

    // --- wizard state
    int m_step = 0;
    int m_maxStep = 0;
    bool m_finished = false;
    bool m_checks[3] = {false, false, false};

    // --- firmware state
    QHash<int, double> m_initialFwValues;
    QHash<int, double> m_currentFwValues;
    QHash<int, QString> m_currentFwTextValues;
    bool m_hasLiveFwRead = false;
    bool m_readingFw = false;
    QHash<int, double> m_fwReadBuffer;
    QHash<int, QString> m_fwReadTextBuffer;
    QTimer m_fwReadTimer;

    int m_pendingWriteCode = -1;
    int m_pendingWriteValue = 0;
    QString m_pendingWriteLabel;
    QTimer m_fwWriteTimer;
    struct EepromChange {
        int code = 0;
        double fromValue = 0.0;
        double toValue = 0.0;
        QString label;
    };
    std::vector<EepromChange> m_eepromChanges;

    // --- motion tracking
    MotionKind m_activeMotion = MotionKind::None;
    bool m_motionSeenActive = false;
    bool m_motionAcked = false;
    geometry::PointUm m_lastAxisWorkDelta{0, 0};
    QTimer m_motionSettleTimer;
    QTimer m_motionTimeoutTimer;

    // --- Step 2: Axis verification
    struct AxisState {
        AxisPhase phase = AxisPhase::Ready;
        QString note;
    };
    AxisState m_axisX;
    AxisState m_axisY;
    AxisAnswer m_pendingAxisAnswer = AxisAnswer::None;
    machine::calibration::Axis m_activeAxis = machine::calibration::Axis::X;

    // --- Step 3: Home / Reference
    bool m_hasSensors = false;
    bool m_homeModeOverridden = false;
    HomePhase m_homePhase = HomePhase::Idle;
    machine::OriginCorner m_selectedCorner = machine::OriginCorner::BottomLeft;
    bool m_homeDone = false;
    bool m_manualZeroSent = false;
    bool m_zeroingWorkCoords = false;
    QTimer m_zeroWorkTimer;
    QString m_homeNote;
    bool m_homeNoteIsError = false;
    int m_jogStepIndex = 2; // 0.1, 1, 5, 10 mm -> default 5 mm

    // --- Step 4: Laser
    machineui::LaserModel m_laser;
    QString m_laserNote;
    bool m_laserNoteIsError = false;

    // --- bound model fields
    machineui::String m_headerSub;
    machineui::String m_stepCounter;
    machineui::String m_stateLabel;
    machineui::String m_stateCls;
    Rml::Vector<machineui::CalStepRow> m_steps;

    bool m_isPrepare = true;
    bool m_isAxis = false;
    bool m_isHome = false;
    bool m_isLaser = false;
    bool m_isSummary = false;

    // Step 1
    bool m_showConnectBanner = false;
    bool m_canRequestConnect = false;
    machineui::String m_connectBannerTitle;
    machineui::String m_connectBannerText;
    bool m_jobBusy = false;
    bool m_isAlarmed = false;
    bool m_softLimitsOn = false;
    bool m_canReread = false;
    machineui::String m_ctrlBadge;
    machineui::String m_ctrlBadgeCls;
    machineui::String m_infoFirmware;
    machineui::String m_infoPort;
    machineui::String m_infoWorkspace;
    machineui::String m_infoOrientation;
    machineui::String m_readParamsHeading;
    Rml::Vector<machineui::CalParamRow> m_readParams;

    // Step 2
    Rml::Vector<machineui::CalAxisRow> m_axisRows;
    bool m_axisTesting = true;
    bool m_axisAllOk = false;
    machineui::String m_arrowL, m_arrowT, m_arrowW, m_arrowH, m_arrowTl, m_arrowTt, m_arrowText;
    machineui::String m_testEyebrow, m_testAction, m_testStatus, m_testPos;
    bool m_testBusy = false;
    bool m_testAsking = false;
    bool m_testHasNote = false;
    bool m_testCanRun = false;
    bool m_testAlarmed = false;
    machineui::String m_testQuestion, m_testYesLabel, m_testRevLabel, m_testSwapLabel;
    machineui::String m_testNote, m_testNoteCls, m_testRunLabel;

    // Step 3
    bool m_homeSensors = false;
    bool m_homeManual = true;
    bool m_homeBusy = false;
    bool m_homeAsking = false;
    bool m_homePickCorner = false;
    bool m_homeDoneBound = false;
    bool m_homeHasNote = false;
    machineui::String m_homeModeCls, m_homeModeTitle, m_homeModeText, m_homeModeSwitch;
    machineui::String m_cornerCaption, m_homeCycleText, m_homeDirText, m_homeCornerName;
    machineui::String m_homeRunLabel, m_manualGuide, m_jogPos;
    bool m_jogPosOutOfBed = false;
    machineui::String m_homeNoteBound, m_homeNoteCls;
    machineui::String m_homeDoneTitle, m_homeDoneText;
    Rml::Vector<machineui::CalCornerHandle> m_corners;
    Rml::Vector<machineui::CalJogStep> m_jogSteps;

    // Step 4
    bool m_canEnableLaserMode = false;
    bool m_writingFw = false;
    bool m_laserHasNote = false;
    machineui::String m_laserNoteBound, m_laserNoteCls;

    // Step 5
    bool m_finishedBound = false;
    machineui::String m_finishedNote;
    Rml::Vector<machineui::CalSummaryRow> m_summary;
    Rml::Vector<machineui::CalParamRow> m_changes;
    bool m_noChanges = true;
    bool m_manualRefNote = false;
    machineui::String m_changesCount;

    // Footer
    bool m_movingBound = false;
    bool m_backDisabled = true;
    bool m_nextDisabled = true;
    machineui::String m_cancelLabel;
    machineui::String m_nextLabel;
    machineui::String m_footerNote;
};
