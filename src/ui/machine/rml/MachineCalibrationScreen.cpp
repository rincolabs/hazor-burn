#include "ui/machine/rml/MachineCalibrationScreen.hpp"

#include "geometry/Units.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/profile/MachineStore.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "ui/AppMessageDialog.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Variant.h>

#include <QRegularExpression>

#include <algorithm>
#include <array>
#include <cmath>

using machine::OriginCorner;
using machine::calibration::Axis;
using machineui::CalAxisRow;
using machineui::CalCornerHandle;
using machineui::CalJogStep;
using machineui::CalParamRow;
using machineui::CalStepRow;
using machineui::CalSummaryRow;
using machineui::String;

namespace {

constexpr double kAxisTestDistanceMm = 10.0;
constexpr double kAxisTestFeedMmPerMin = 600.0;
constexpr double kManualJogFeedMmPerMin = 1200.0;
constexpr std::array<double, 5> kManualJogStepsMm = {0.1, 1.0, 5.0, 10.0, 50.0};
constexpr std::array<OriginCorner, 4> kCornerOrder = {
    OriginCorner::TopLeft,
    OriginCorner::TopRight,
    OriginCorner::BottomLeft,
    OriginCorner::BottomRight,
};

String text(const QString& value)
{
    return value.toUtf8().constData();
}

String dp(int value)
{
    return String(std::to_string(value) + "dp");
}

QString formatSettingNumber(double value)
{
    if (std::abs(value - std::round(value)) < 1e-6)
        return QString::number(static_cast<long long>(std::llround(value)));
    return QString::number(value, 'f', 3);
}

QString orientationSummary(const MachineHardware& hw)
{
    QStringList parts;
    if (hw.invertX) parts << QStringLiteral("Invert X");
    if (hw.invertY) parts << QStringLiteral("Invert Y");
    if (hw.swapXY) parts << QStringLiteral("Swap X/Y");
    if (parts.isEmpty())
        return QStringLiteral("Standard");
    return parts.join(QStringLiteral(" \xC2\xB7 "));
}

QString startFromDisplayName(StartFrom mode)
{
    switch (mode) {
        case StartFrom::AbsoluteCoords: return QStringLiteral("Absolute Coords");
        case StartFrom::UserOrigin: return QStringLiteral("User Origin");
        case StartFrom::CurrentPosition: return QStringLiteral("Current Position");
    }
    return QStringLiteral("Absolute Coords");
}

} // namespace

MachineCalibrationScreen::MachineCalibrationScreen(
    const MachineProfile& profile, MachineController* controller, QObject* parent)
    : RmlUiScreen(parent)
    , m_originalProfile(profile)
    , m_draftProfile(profile)
    , m_controller(controller)
    , m_selectedCorner(profile.hardware.origin)
{
    m_laser.onEdited = [this]() { refresh(); };

    m_fwReadTimer.setSingleShot(true);
    connect(&m_fwReadTimer, &QTimer::timeout, this, [this]() { finishFirmwareRead(false); });

    m_fwWriteTimer.setSingleShot(true);
    connect(&m_fwWriteTimer, &QTimer::timeout, this, [this]() {
        resolveFirmwareWrite(false, tr("No reply from the controller."));
    });

    m_zeroWorkTimer.setSingleShot(true);
    connect(&m_zeroWorkTimer, &QTimer::timeout, this, [this]() {
        resolveManualZero(false, tr("No reply from the controller while zeroing (G92)."));
    });

    m_motionSettleTimer.setSingleShot(true);
    connect(&m_motionSettleTimer, &QTimer::timeout, this, &MachineCalibrationScreen::checkMotionSettled);

    m_motionTimeoutTimer.setSingleShot(true);
    connect(&m_motionTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (m_activeMotion == MotionKind::None) return;
        if (m_activeMotion == MotionKind::Homing) {
            finishActiveMotion(false, tr("Homing timed out waiting for the controller."));
        } else {
            // If the controller is already Idle, a fast jog completed between status polls.
            if (m_controller && m_controller->lastStatus().major == MachineStatus::Major::Idle)
                finishActiveMotion(true);
            else
                finishActiveMotion(false, tr("Timed out waiting for movement to finish."));
        }
    });

    if (m_controller) {
        connect(m_controller, &MachineController::connectionStateChanged,
                this, &MachineCalibrationScreen::onConnectionStateChanged);
        connect(m_controller, &MachineController::lifecycleStateChanged,
                this, [this]() { refresh(); });
        connect(m_controller, &MachineController::statusChanged,
                this, &MachineCalibrationScreen::onStatusChanged);
        connect(m_controller, &MachineController::positionChanged,
                this, &MachineCalibrationScreen::onPositionChanged);
        connect(m_controller, &MachineController::protocolLine,
                this, &MachineCalibrationScreen::onProtocolLine);
        connect(m_controller, &MachineController::deviceError,
                this, &MachineCalibrationScreen::onDeviceError);
    }

    seedFromControllerAndProfile();
    applyCommissioningSafetyPolicy();
    rebuild();
}

MachineCalibrationScreen::~MachineCalibrationScreen()
{
    restoreSafetyPolicy();
}

QString MachineCalibrationScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/machine/calibration.rml");
}

QString MachineCalibrationScreen::modelName() const
{
    return QStringLiteral("machine_calibration");
}

QString MachineCalibrationScreen::windowTitle() const
{
    return tr("Machine Calibration");
}

QSize MachineCalibrationScreen::preferredSize() const
{
    return QSize(1040, 740);
}

void MachineCalibrationScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    machineui::registerFormTypes(constructor);

    if (auto h = constructor.RegisterStruct<CalStepRow>()) {
        h.RegisterMember("n", &CalStepRow::n);
        h.RegisterMember("label", &CalStepRow::label);
        h.RegisterMember("sub", &CalStepRow::sub);
        h.RegisterMember("current", &CalStepRow::current);
        h.RegisterMember("done", &CalStepRow::done);
        h.RegisterMember("locked", &CalStepRow::locked);
    }
    constructor.RegisterArray<Rml::Vector<CalStepRow>>();

    if (auto h = constructor.RegisterStruct<CalParamRow>()) {
        h.RegisterMember("code", &CalParamRow::code);
        h.RegisterMember("text", &CalParamRow::text);
    }
    constructor.RegisterArray<Rml::Vector<CalParamRow>>();

    if (auto h = constructor.RegisterStruct<CalAxisRow>()) {
        h.RegisterMember("label", &CalAxisRow::label);
        h.RegisterMember("badge", &CalAxisRow::badge);
        h.RegisterMember("badge_cls", &CalAxisRow::badgeCls);
        h.RegisterMember("detail", &CalAxisRow::detail);
        h.RegisterMember("mr", &CalAxisRow::mr);
    }
    constructor.RegisterArray<Rml::Vector<CalAxisRow>>();

    if (auto h = constructor.RegisterStruct<CalCornerHandle>()) {
        h.RegisterMember("left", &CalCornerHandle::left);
        h.RegisterMember("top", &CalCornerHandle::top);
        h.RegisterMember("selected", &CalCornerHandle::selected);
        h.RegisterMember("done", &CalCornerHandle::done);
        h.RegisterMember("locked", &CalCornerHandle::locked);
    }
    constructor.RegisterArray<Rml::Vector<CalCornerHandle>>();

    if (auto h = constructor.RegisterStruct<CalJogStep>()) {
        h.RegisterMember("label", &CalJogStep::label);
        h.RegisterMember("on", &CalJogStep::on);
    }
    constructor.RegisterArray<Rml::Vector<CalJogStep>>();

    if (auto h = constructor.RegisterStruct<CalSummaryRow>()) {
        h.RegisterMember("k", &CalSummaryRow::k);
        h.RegisterMember("v", &CalSummaryRow::v);
        h.RegisterMember("has_badge", &CalSummaryRow::hasBadge);
        h.RegisterMember("badge", &CalSummaryRow::badge);
        h.RegisterMember("badge_cls", &CalSummaryRow::badgeCls);
    }
    constructor.RegisterArray<Rml::Vector<CalSummaryRow>>();

    // Header & steps
    constructor.Bind("header_sub", &m_headerSub);
    constructor.Bind("step_counter", &m_stepCounter);
    constructor.Bind("state_label", &m_stateLabel);
    constructor.Bind("state_cls", &m_stateCls);
    constructor.Bind("steps", &m_steps);

    constructor.Bind("is_prepare", &m_isPrepare);
    constructor.Bind("is_axis", &m_isAxis);
    constructor.Bind("is_home", &m_isHome);
    constructor.Bind("is_laser", &m_isLaser);
    constructor.Bind("is_summary", &m_isSummary);

    // Step 1: Prepare
    constructor.Bind("show_connect_banner", &m_showConnectBanner);
    constructor.Bind("can_request_connect", &m_canRequestConnect);
    constructor.Bind("connect_banner_title", &m_connectBannerTitle);
    constructor.Bind("connect_banner_text", &m_connectBannerText);
    constructor.Bind("job_busy", &m_jobBusy);
    constructor.Bind("is_alarmed", &m_isAlarmed);
    constructor.Bind("soft_limits_on", &m_softLimitsOn);
    constructor.Bind("can_reread", &m_canReread);
    constructor.Bind("reading_fw", &m_readingFw);
    constructor.Bind("ctrl_badge", &m_ctrlBadge);
    constructor.Bind("ctrl_badge_cls", &m_ctrlBadgeCls);
    constructor.Bind("info_firmware", &m_infoFirmware);
    constructor.Bind("info_port", &m_infoPort);
    constructor.Bind("info_workspace", &m_infoWorkspace);
    constructor.Bind("info_orientation", &m_infoOrientation);
    constructor.Bind("read_params_heading", &m_readParamsHeading);
    constructor.Bind("read_params", &m_readParams);

    constructor.BindFunc("check0",
        [this](Rml::Variant& v) { v = getCheck0(); },
        [this](const Rml::Variant& v) { setCheck0(v.Get<bool>(false)); });
    constructor.BindFunc("check1",
        [this](Rml::Variant& v) { v = getCheck1(); },
        [this](const Rml::Variant& v) { setCheck1(v.Get<bool>(false)); });
    constructor.BindFunc("check2",
        [this](Rml::Variant& v) { v = getCheck2(); },
        [this](const Rml::Variant& v) { setCheck2(v.Get<bool>(false)); });

    // Step 2: Axis & Movement
    constructor.Bind("axis_rows", &m_axisRows);
    constructor.Bind("axis_testing", &m_axisTesting);
    constructor.Bind("axis_all_ok", &m_axisAllOk);
    constructor.Bind("arrow_l", &m_arrowL);
    constructor.Bind("arrow_t", &m_arrowT);
    constructor.Bind("arrow_w", &m_arrowW);
    constructor.Bind("arrow_h", &m_arrowH);
    constructor.Bind("arrow_tl", &m_arrowTl);
    constructor.Bind("arrow_tt", &m_arrowTt);
    constructor.Bind("arrow_text", &m_arrowText);
    constructor.Bind("test_eyebrow", &m_testEyebrow);
    constructor.Bind("test_action", &m_testAction);
    constructor.Bind("test_status", &m_testStatus);
    constructor.Bind("test_pos", &m_testPos);
    constructor.Bind("test_busy", &m_testBusy);
    constructor.Bind("test_asking", &m_testAsking);
    constructor.Bind("test_has_note", &m_testHasNote);
    constructor.Bind("test_can_run", &m_testCanRun);
    constructor.Bind("test_alarmed", &m_testAlarmed);
    constructor.Bind("test_question", &m_testQuestion);
    constructor.Bind("test_yes_label", &m_testYesLabel);
    constructor.Bind("test_rev_label", &m_testRevLabel);
    constructor.Bind("test_swap_label", &m_testSwapLabel);
    constructor.Bind("test_note", &m_testNote);
    constructor.Bind("test_note_cls", &m_testNoteCls);
    constructor.Bind("test_run_label", &m_testRunLabel);

    // Step 3: Home
    constructor.Bind("home_sensors", &m_homeSensors);
    constructor.Bind("home_manual", &m_homeManual);
    constructor.Bind("home_busy", &m_homeBusy);
    constructor.Bind("home_asking", &m_homeAsking);
    constructor.Bind("home_pick_corner", &m_homePickCorner);
    constructor.Bind("home_done", &m_homeDoneBound);
    constructor.Bind("home_has_note", &m_homeHasNote);
    constructor.Bind("home_mode_cls", &m_homeModeCls);
    constructor.Bind("home_mode_title", &m_homeModeTitle);
    constructor.Bind("home_mode_text", &m_homeModeText);
    constructor.Bind("home_mode_switch", &m_homeModeSwitch);
    constructor.Bind("corner_caption", &m_cornerCaption);
    constructor.Bind("home_cycle_text", &m_homeCycleText);
    constructor.Bind("home_dir_text", &m_homeDirText);
    constructor.Bind("home_corner_name", &m_homeCornerName);
    constructor.Bind("home_run_label", &m_homeRunLabel);
    constructor.Bind("manual_guide", &m_manualGuide);
    constructor.Bind("jog_pos", &m_jogPos);
    constructor.Bind("jog_pos_out_of_bed", &m_jogPosOutOfBed);
    constructor.Bind("home_note", &m_homeNoteBound);
    constructor.Bind("home_note_cls", &m_homeNoteCls);
    constructor.Bind("home_done_title", &m_homeDoneTitle);
    constructor.Bind("home_done_text", &m_homeDoneText);
    constructor.Bind("corners", &m_corners);
    constructor.Bind("jog_steps", &m_jogSteps);

    // Step 4: Laser (shared PanelLaser)
    constructor.Bind("laser", &m_laser);
    constructor.Bind("can_enable_laser_mode", &m_canEnableLaserMode);
    constructor.Bind("writing_fw", &m_writingFw);
    constructor.Bind("laser_has_note", &m_laserHasNote);
    constructor.Bind("laser_note", &m_laserNoteBound);
    constructor.Bind("laser_note_cls", &m_laserNoteCls);

    // Step 5: Summary
    constructor.Bind("finished", &m_finishedBound);
    constructor.Bind("finished_note", &m_finishedNote);
    constructor.Bind("summary", &m_summary);
    constructor.Bind("changes", &m_changes);
    constructor.Bind("no_changes", &m_noChanges);
    constructor.Bind("manual_ref_note", &m_manualRefNote);
    constructor.Bind("changes_count", &m_changesCount);

    // Footer
    constructor.Bind("moving", &m_movingBound);
    constructor.Bind("back_disabled", &m_backDisabled);
    constructor.Bind("next_disabled", &m_nextDisabled);
    constructor.Bind("cancel_label", &m_cancelLabel);
    constructor.Bind("next_label", &m_nextLabel);
    constructor.Bind("footer_note", &m_footerNote);

    // Event callbacks
    constructor.BindEventCallback("go_step", &MachineCalibrationScreen::evGoStep, this);
    constructor.BindEventCallback("go_back", &MachineCalibrationScreen::evGoBack, this);
    constructor.BindEventCallback("go_next", &MachineCalibrationScreen::evGoNext, this);
    constructor.BindEventCallback("cancel", &MachineCalibrationScreen::evCancel, this);
    constructor.BindEventCallback("connect_machine", &MachineCalibrationScreen::evConnectMachine, this);
    constructor.BindEventCallback("unlock_alarm", &MachineCalibrationScreen::evUnlockAlarm, this);
    constructor.BindEventCallback("reread_firmware", &MachineCalibrationScreen::evRereadFirmware, this);
    constructor.BindEventCallback("stop_motion", &MachineCalibrationScreen::evStopMotion, this);
    constructor.BindEventCallback("axis_run", &MachineCalibrationScreen::evAxisRun, this);
    constructor.BindEventCallback("axis_answer_yes", &MachineCalibrationScreen::evAxisAnswerYes, this);
    constructor.BindEventCallback("axis_answer_reversed", &MachineCalibrationScreen::evAxisAnswerReversed, this);
    constructor.BindEventCallback("axis_answer_swapped", &MachineCalibrationScreen::evAxisAnswerSwapped, this);
    constructor.BindEventCallback("axis_retest_all", &MachineCalibrationScreen::evAxisRetestAll, this);
    constructor.BindEventCallback("toggle_home_mode", &MachineCalibrationScreen::evToggleHomeMode, this);
    constructor.BindEventCallback("pick_corner", &MachineCalibrationScreen::evPickCorner, this);
    constructor.BindEventCallback("run_homing", &MachineCalibrationScreen::evRunHoming, this);
    constructor.BindEventCallback("home_confirm_yes", &MachineCalibrationScreen::evHomeConfirmYes, this);
    constructor.BindEventCallback("home_confirm_no", &MachineCalibrationScreen::evHomeConfirmNo, this);
    constructor.BindEventCallback("manual_jog_xp", &MachineCalibrationScreen::evManualJogXp, this);
    constructor.BindEventCallback("manual_jog_xm", &MachineCalibrationScreen::evManualJogXm, this);
    constructor.BindEventCallback("manual_jog_yp", &MachineCalibrationScreen::evManualJogYp, this);
    constructor.BindEventCallback("manual_jog_ym", &MachineCalibrationScreen::evManualJogYm, this);
    constructor.BindEventCallback("manual_jog_xm_yp", &MachineCalibrationScreen::evManualJogXmYp, this);
    constructor.BindEventCallback("manual_jog_xp_yp", &MachineCalibrationScreen::evManualJogXpYp, this);
    constructor.BindEventCallback("manual_jog_xm_ym", &MachineCalibrationScreen::evManualJogXmYm, this);
    constructor.BindEventCallback("manual_jog_xp_ym", &MachineCalibrationScreen::evManualJogXpYm, this);
    constructor.BindEventCallback("pick_jog_step", &MachineCalibrationScreen::evPickJogStep, this);
    constructor.BindEventCallback("set_manual_home", &MachineCalibrationScreen::evSetManualHome, this);
    constructor.BindEventCallback("confirm_manual_corner_only", &MachineCalibrationScreen::evConfirmManualCornerOnly, this);
    constructor.BindEventCallback("enable_laser_mode", &MachineCalibrationScreen::evEnableLaserMode, this);
}

void MachineCalibrationScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
    if (isLiveReadyForProfile() && !m_hasLiveFwRead && !isJobBusy())
        startFirmwareRead();
}

void MachineCalibrationScreen::seedFromControllerAndProfile()
{
    m_currentFwValues = m_draftProfile.firmwareValues;
    m_currentFwTextValues = m_draftProfile.firmwareTextValues;

    if (isLiveReadyForProfile()) {
        const auto& dev = m_controller->device();
        if (!dev.firmwareValues.isEmpty()) {
            m_currentFwValues = dev.firmwareValues;
            m_currentFwTextValues = dev.firmwareTextValues;
            m_hasLiveFwRead = true;
        }
        if (dev.settings.maxSpindleSpeed.isUsableForGcode())
            m_draftProfile.controllerSettings.maxSpindleSpeed = dev.settings.maxSpindleSpeed;
        if (dev.settings.minSpindleSpeed.isUsableForGcode())
            m_draftProfile.controllerSettings.minSpindleSpeed = dev.settings.minSpindleSpeed;
        if (dev.settings.laserMode.isUsableForGcode())
            m_draftProfile.controllerSettings.laserMode = dev.settings.laserMode;
        if (dev.settings.homingDirectionMask.isUsableForGcode())
            m_draftProfile.controllerSettings.homingDirectionMask = dev.settings.homingDirectionMask;
    }

    if (m_initialFwValues.isEmpty())
        m_initialFwValues = m_currentFwValues;

    if (!m_homeModeOverridden) {
        if (m_currentFwValues.contains(22))
            m_hasSensors = std::llround(m_currentFwValues.value(22)) != 0;
        else if (isLiveReadyForProfile())
            m_hasSensors = m_controller->capabilities().homing;
    }

    if (m_currentFwValues.contains(23) && m_hasSensors) {
        m_selectedCorner = machine::calibration::cornerFromHomingMask(
            static_cast<int>(std::llround(m_currentFwValues.value(23))));
    } else if (!m_hasSensors) {
        m_selectedCorner = m_draftProfile.hardware.origin;
    }

    m_laser.loadFromSettings(m_draftProfile.controllerSettings);
    if (m_currentFwValues.contains(30)) {
        m_laser.max = text(formatSettingNumber(m_currentFwValues.value(30)));
        m_laser.maxDetected = true;
    }
    if (m_currentFwValues.contains(31)) {
        m_laser.min = text(formatSettingNumber(m_currentFwValues.value(31)));
        m_laser.minDetected = true;
    }
    if (m_currentFwValues.contains(32)) {
        m_laser.mode = std::llround(m_currentFwValues.value(32)) != 0;
        m_laser.modeDetected = true;
    }
    m_laser.rebuild();
}

void MachineCalibrationScreen::applyCommissioningSafetyPolicy()
{
    if (!m_controller || m_safetyPolicyOverridden)
        return;
    // SafetyPolicy::Mode::WarnOnly exists specifically for commissioning a
    // machine whose profile is still being verified (SafetyEnvelope.hpp):
    // an unhomed machine parked in the middle of the bed reports (0, 0), so
    // negative jog deltas during axis or manual-home commissioning would
    // otherwise trip OutOfBounds. Every finding is still logged, the wizard
    // never fires the beam, and the original policy is restored on close.
    m_savedSafetyPolicy = m_controller->safetyPolicy();
    auto commissioning = m_savedSafetyPolicy;
    commissioning.mode = machine::safety::SafetyPolicy::Mode::WarnOnly;
    m_controller->setSafetyPolicy(commissioning);
    m_safetyPolicyOverridden = true;
}

void MachineCalibrationScreen::restoreSafetyPolicy()
{
    if (!m_controller || !m_safetyPolicyOverridden)
        return;
    m_controller->setSafetyPolicy(m_savedSafetyPolicy);
    m_safetyPolicyOverridden = false;
}

bool MachineCalibrationScreen::isLiveReadyForProfile() const
{
    return m_controller != nullptr
        && m_controller->profile().id == m_draftProfile.id
        && m_controller->connectionState() == ConnectionState::Ready;
}

bool MachineCalibrationScreen::isJobBusy() const
{
    if (!m_controller) return false;
    const auto st = m_controller->lifecycleState();
    return st == JobLifecycleState::Queued
        || st == JobLifecycleState::Running
        || st == JobLifecycleState::Paused;
}

bool MachineCalibrationScreen::isAlarmed() const
{
    return isLiveReadyForProfile()
        && m_controller->lastStatus().major == MachineStatus::Major::Alarm;
}

bool MachineCalibrationScreen::isMoving() const
{
    return m_activeMotion != MotionKind::None;
}

void MachineCalibrationScreen::startFirmwareRead()
{
    if (!isLiveReadyForProfile() || isJobBusy() || m_readingFw || m_pendingWriteCode >= 0)
        return;
    m_fwReadBuffer.clear();
    m_fwReadTextBuffer.clear();
    m_readingFw = true;
    refresh();

    if (!m_controller->sendConsoleCommand(QStringLiteral("$$"))) {
        finishFirmwareRead(false);
        return;
    }
    m_fwReadTimer.start(5000);
}

void MachineCalibrationScreen::finishFirmwareRead(bool ok)
{
    if (!m_readingFw) return;
    m_fwReadTimer.stop();
    m_readingFw = false;
    if (ok && !m_fwReadBuffer.isEmpty()) {
        m_currentFwValues = m_fwReadBuffer;
        m_currentFwTextValues = m_fwReadTextBuffer;
        m_hasLiveFwRead = true;
        if (m_initialFwValues.isEmpty())
            m_initialFwValues = m_currentFwValues;

        if (m_currentFwValues.contains(22) && !m_homeModeOverridden)
            m_hasSensors = std::llround(m_currentFwValues.value(22)) != 0;
        if (m_currentFwValues.contains(23)) {
            const double val = m_currentFwValues.value(23);
            m_draftProfile.controllerSettings.homingDirectionMask = {val, SettingProvenance::Detected};
            if (m_hasSensors)
                m_selectedCorner = machine::calibration::cornerFromHomingMask(static_cast<int>(std::llround(val)));
        }
        if (m_currentFwValues.contains(30)) {
            const double val = m_currentFwValues.value(30);
            m_draftProfile.controllerSettings.maxSpindleSpeed = {val, SettingProvenance::Detected};
            m_laser.max = text(formatSettingNumber(val));
            m_laser.maxDetected = true;
        }
        if (m_currentFwValues.contains(31)) {
            const double val = m_currentFwValues.value(31);
            m_draftProfile.controllerSettings.minSpindleSpeed = {val, SettingProvenance::Detected};
            m_laser.min = text(formatSettingNumber(val));
            m_laser.minDetected = true;
        }
        if (m_currentFwValues.contains(32)) {
            const bool on = std::llround(m_currentFwValues.value(32)) != 0;
            m_draftProfile.controllerSettings.laserMode = {on, SettingProvenance::Detected};
            m_laser.mode = on;
            m_laser.modeDetected = true;
        }
        m_laser.rebuild();
    }
    m_fwReadBuffer.clear();
    m_fwReadTextBuffer.clear();
    refresh();
}

void MachineCalibrationScreen::writeFirmwareSetting(int code, int value, const QString& label)
{
    if (!isLiveReadyForProfile() || isJobBusy() || m_readingFw || m_pendingWriteCode >= 0)
        return;
    m_pendingWriteCode = code;
    m_pendingWriteValue = value;
    m_pendingWriteLabel = label;
    refresh();

    const QString cmd = QStringLiteral("$%1=%2").arg(code).arg(value);
    if (!m_controller->sendConsoleCommand(cmd)) {
        resolveFirmwareWrite(false, tr("Controller is unavailable or busy."));
        return;
    }
    m_fwWriteTimer.start(3500);
}

void MachineCalibrationScreen::resolveFirmwareWrite(bool ok, const QString& errorMessage)
{
    if (m_pendingWriteCode < 0) return;
    m_fwWriteTimer.stop();
    const int code = m_pendingWriteCode;
    const int value = m_pendingWriteValue;
    const QString label = m_pendingWriteLabel;
    m_pendingWriteCode = -1;

    if (ok) {
        const double original = m_initialFwValues.value(code, m_currentFwValues.value(code, 0.0));
        m_currentFwValues.insert(code, static_cast<double>(value));
        m_currentFwTextValues.insert(code, QString::number(value));

        auto it = std::find_if(m_eepromChanges.begin(), m_eepromChanges.end(),
                               [code](const EepromChange& c) { return c.code == code; });
        if (std::abs(original - static_cast<double>(value)) < 1e-6) {
            if (it != m_eepromChanges.end())
                m_eepromChanges.erase(it);
        } else if (it != m_eepromChanges.end()) {
            it->toValue = static_cast<double>(value);
        } else {
            m_eepromChanges.push_back(EepromChange{code, original, static_cast<double>(value), label});
        }

        if (code == 23) {
            m_draftProfile.controllerSettings.homingDirectionMask = {
                static_cast<double>(value), SettingProvenance::Detected};
            m_selectedCorner = machine::calibration::cornerFromHomingMask(value);
            m_homePhase = HomePhase::Idle;
            m_homeNote = tr("Updated $23=%1 (%2). Run the homing test again to confirm.")
                             .arg(value)
                             .arg(machine::calibration::cornerDisplayName(m_selectedCorner));
            m_homeNoteIsError = false;
        } else if (code == 32) {
            const bool on = value != 0;
            m_draftProfile.controllerSettings.laserMode = {on, SettingProvenance::Detected};
            m_laser.mode = on;
            m_laser.modeDetected = true;
            m_laser.rebuild();
            m_laserNote = tr("Laser Mode enabled ($32=1).");
            m_laserNoteIsError = false;
        }
    } else {
        if (code == 23) {
            m_homeNote = tr("Could not write $23=%1: %2").arg(value).arg(errorMessage);
            m_homeNoteIsError = true;
        } else if (code == 32) {
            m_laserNote = tr("Could not write $32=%1: %2").arg(value).arg(errorMessage);
            m_laserNoteIsError = true;
        }
    }

    refresh();
}

void MachineCalibrationScreen::resolveManualZero(bool ok, const QString& errorMessage)
{
    if (!m_zeroingWorkCoords) return;
    m_zeroWorkTimer.stop();
    m_zeroingWorkCoords = false;

    if (ok) {
        // Ask GRBL for an immediate status report so WCO / WPos=(0,0) updates
        // both CommandGuard and the UI readout right away, and clear any
        // previous application user origin so nothing stale/negative remains.
        if (m_controller) {
            m_controller->sendConsoleCommand(QStringLiteral("?"));
            m_controller->clearWorkOrigin();
        }
        machine::calibration::setOriginPreservingAxisDirections(m_draftProfile.hardware, m_selectedCorner);
        m_draftProfile.user.startFrom = StartFrom::AbsoluteCoords;
        m_homeDone = true;
        m_manualZeroSent = true;
        m_homeNote.clear();
        m_homeNoteIsError = false;
    } else {
        m_homeNote = tr("Could not zero work coordinates (G92 X0 Y0): %1").arg(errorMessage);
        m_homeNoteIsError = true;
    }
    refresh();
}

void MachineCalibrationScreen::sendDraftJog(geometry::PointUm workDelta, double feedMmPerMin, MotionKind kind)
{
    if (!isLiveReadyForProfile() || isJobBusy() || isAlarmed() || isMoving())
        return;

    const geometry::PointUm sessionDelta = machine::calibration::mapWorkDeltaToSessionWorkDelta(
        workDelta, m_draftProfile.hardware, m_controller->profile().hardware, m_draftProfile.user);

    m_activeMotion = kind;
    m_motionSeenActive = false;
    m_motionAcked = false;
    m_motionSettleTimer.stop();
    m_motionTimeoutTimer.start(kind == MotionKind::ManualJog ? 20000 : 10000);

    m_controller->jog(sessionDelta.x, sessionDelta.y, 0, feedMmPerMin);
    refresh();
}

void MachineCalibrationScreen::checkMotionSettled()
{
    if (m_activeMotion == MotionKind::None || m_activeMotion == MotionKind::Homing)
        return;
    if (!m_controller) return;
    const auto major = m_controller->lastStatus().major;
    if (major == MachineStatus::Major::Idle)
        finishActiveMotion(true);
}

void MachineCalibrationScreen::finishActiveMotion(bool ok, const QString& errorMessage)
{
    if (m_activeMotion == MotionKind::None) return;
    const MotionKind completed = m_activeMotion;
    m_activeMotion = MotionKind::None;
    m_motionSeenActive = false;
    m_motionAcked = false;
    m_motionSettleTimer.stop();
    m_motionTimeoutTimer.stop();

    AxisState& axis = (m_activeAxis == Axis::X) ? m_axisX : m_axisY;

    switch (completed) {
        case MotionKind::AxisForward:
            if (ok) {
                axis.phase = AxisPhase::Ask;
                axis.note.clear();
            } else {
                axis.phase = AxisPhase::Stopped;
                axis.note = errorMessage.isEmpty()
                    ? tr("Movement did not complete.")
                    : errorMessage;
            }
            break;

        case MotionKind::AxisReturn: {
            const AxisAnswer ans = m_pendingAxisAnswer;
            m_pendingAxisAnswer = AxisAnswer::None;
            if (!ok) {
                axis.phase = AxisPhase::Stopped;
                axis.note = errorMessage.isEmpty()
                    ? tr("Return movement did not complete.")
                    : errorMessage;
                break;
            }
            if (ans == AxisAnswer::Yes) {
                axis.phase = AxisPhase::Ok;
                axis.note.clear();
            } else if (ans == AxisAnswer::Reversed) {
                machine::calibration::invertVerifiedWorkAxis(m_draftProfile.hardware, m_activeAxis);
                axis.phase = AxisPhase::Fixed;
                axis.note = tr("%1 direction inverted in your Hazor profile (controller EEPROM unchanged). Run the test again to confirm.")
                                .arg(m_activeAxis == Axis::X ? QStringLiteral("X") : QStringLiteral("Y"));
            } else if (ans == AxisAnswer::Swapped) {
                machine::calibration::swapVerifiedWorkAxes(m_draftProfile.hardware);
                // Swapping X and Y changes both axes, so reset the other axis too.
                if (m_activeAxis == Axis::X) {
                    m_axisX.phase = AxisPhase::Fixed;
                    m_axisX.note = tr("X and Y swapped in your Hazor profile. Run the test again to confirm.");
                    if (m_axisY.phase == AxisPhase::Ok) m_axisY.phase = AxisPhase::Ready;
                } else {
                    m_axisY.phase = AxisPhase::Fixed;
                    m_axisY.note = tr("X and Y swapped in your Hazor profile. Run the test again to confirm.");
                    if (m_axisX.phase == AxisPhase::Ok) {
                        m_axisX.phase = AxisPhase::Ready;
                        m_axisX.note = tr("Retest X after swapping axes.");
                    }
                }
            }
            break;
        }

        case MotionKind::Homing:
            if (ok) {
                m_homePhase = HomePhase::Ask;
                m_homeNote.clear();
                m_homeNoteIsError = false;
            } else {
                m_homePhase = HomePhase::Stopped;
                m_homeNote = errorMessage.isEmpty()
                    ? tr("Homing did not complete.")
                    : errorMessage;
                m_homeNoteIsError = true;
            }
            break;

        case MotionKind::ManualJog:
            if (!ok && !errorMessage.isEmpty()) {
                m_homeNote = errorMessage;
                m_homeNoteIsError = true;
            }
            break;

        case MotionKind::None:
            break;
    }

    refresh();
}

void MachineCalibrationScreen::onConnectionStateChanged(ConnectionState state)
{
    if (state == ConnectionState::Ready) {
        seedFromControllerAndProfile();
        if (!m_hasLiveFwRead && !isJobBusy())
            startFirmwareRead();
    } else if (state == ConnectionState::Disconnected) {
        if (m_readingFw) finishFirmwareRead(false);
        if (m_pendingWriteCode >= 0) resolveFirmwareWrite(false, tr("Controller disconnected."));
        if (m_zeroingWorkCoords) resolveManualZero(false, tr("Controller disconnected."));
        if (isMoving()) finishActiveMotion(false, tr("Controller disconnected."));
    }
    refresh();
}

void MachineCalibrationScreen::onStatusChanged(MachineStatus status)
{
    if (m_activeMotion != MotionKind::None) {
        if (status.major == MachineStatus::Major::Alarm) {
            finishActiveMotion(false, tr("Controller entered Alarm state. Check gantry clearance and Unlock ($X) before retrying."));
            return;
        }
        if (status.major == MachineStatus::Major::Busy || isHomingStatus(status)) {
            m_motionSeenActive = true;
            m_motionSettleTimer.stop();
        } else if (status.major == MachineStatus::Major::Idle) {
            if (m_activeMotion == MotionKind::Homing) {
                if (m_motionSeenActive) {
                    finishActiveMotion(true);
                    return;
                }
            } else if (m_motionSeenActive) {
                finishActiveMotion(true);
                return;
            } else if (m_motionAcked && !m_motionSettleTimer.isActive()) {
                m_motionSettleTimer.start(350);
            }
        }
    }
    refresh();
}

void MachineCalibrationScreen::onPositionChanged(geometry::PointUm)
{
    refresh();
}

void MachineCalibrationScreen::onProtocolLine(DeviceConsoleMessageKind kind, QString line)
{
    if (kind != DeviceConsoleMessageKind::Response && kind != DeviceConsoleMessageKind::Error)
        return;
    const QString trimmed = line.trimmed();

    if (m_readingFw) {
        static const QRegularExpression settingRe(QStringLiteral("^\\$(\\d+)=(.*)$"));
        const auto match = settingRe.match(trimmed);
        if (match.hasMatch()) {
            const int code = match.captured(1).toInt();
            const QString valText = match.captured(2);
            bool numOk = false;
            const double val = valText.toDouble(&numOk);
            m_fwReadTextBuffer.insert(code, valText);
            if (numOk) m_fwReadBuffer.insert(code, val);
            return;
        }
        if (trimmed.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0) {
            finishFirmwareRead(true);
            return;
        }
        if (trimmed.startsWith(QStringLiteral("error"), Qt::CaseInsensitive)) {
            finishFirmwareRead(false);
            return;
        }
    }

    if (m_pendingWriteCode >= 0) {
        if (trimmed.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0) {
            resolveFirmwareWrite(true, QString());
            return;
        }
        if (trimmed.startsWith(QStringLiteral("error"), Qt::CaseInsensitive)) {
            resolveFirmwareWrite(false, trimmed);
            return;
        }
    }

    if (m_zeroingWorkCoords) {
        if (trimmed.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0) {
            resolveManualZero(true, QString());
            return;
        }
        if (trimmed.startsWith(QStringLiteral("error"), Qt::CaseInsensitive)
            || trimmed.startsWith(QStringLiteral("ALARM"), Qt::CaseInsensitive)) {
            resolveManualZero(false, trimmed);
            return;
        }
    }

    if (m_activeMotion != MotionKind::None) {
        if (trimmed.startsWith(QStringLiteral("error"), Qt::CaseInsensitive)
            || trimmed.startsWith(QStringLiteral("ALARM"), Qt::CaseInsensitive)) {
            finishActiveMotion(false, tr("Controller reported: %1").arg(trimmed));
            return;
        }
        if (trimmed.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0) {
            m_motionAcked = true;
            if (m_activeMotion == MotionKind::Homing) {
                // GRBL only emits "ok" for $H after the full homing cycle completes.
                finishActiveMotion(true);
                return;
            }
            // For $J= jogs, "ok" means queued in the planner. Give status
            // polling a window to observe Jog -> Idle; if the move finishes
            // between polls, settle timer completes cleanly once Idle.
            if (!m_motionSeenActive && !m_motionSettleTimer.isActive())
                m_motionSettleTimer.start(1300);
        }
    }
}

void MachineCalibrationScreen::onDeviceError(MachineError error)
{
    if (m_activeMotion != MotionKind::None) {
        finishActiveMotion(false, error.message);
        return;
    }
    if (m_pendingWriteCode >= 0) {
        resolveFirmwareWrite(false, error.message);
        return;
    }
    if (m_zeroingWorkCoords) {
        resolveManualZero(false, error.message);
        return;
    }
    refresh();
}

void MachineCalibrationScreen::setCheck0(bool value)
{
    if (m_checks[0] == value) return;
    m_checks[0] = value;
    refresh();
}

void MachineCalibrationScreen::setCheck1(bool value)
{
    if (m_checks[1] == value) return;
    m_checks[1] = value;
    refresh();
}

void MachineCalibrationScreen::setCheck2(bool value)
{
    if (m_checks[2] == value) return;
    m_checks[2] = value;
    refresh();
}

void MachineCalibrationScreen::refresh()
{
    rebuild();
    refreshModel();
}

void MachineCalibrationScreen::rebuild()
{
    const bool ready = isLiveReadyForProfile();
    const bool busyJob = isJobBusy();
    const bool alarmed = isAlarmed();
    const bool moving = isMoving();
    const bool axisOk = m_axisX.phase == AxisPhase::Ok && m_axisY.phase == AxisPhase::Ok;

    // Header
    QString fwName;
    if (ready) {
        const FirmwareInfo fw = m_controller->firmwareInfo();
        fwName = QStringList{fw.name, fw.version}.join(QLatin1Char(' ')).trimmed();
    }
    if (fwName.isEmpty())
        fwName = m_draftProfile.backendModel.isEmpty() ? tr("GRBL") : m_draftProfile.backendModel;

    QString portStr;
    if (machine::isVirtualMachine(m_draftProfile.id)) {
        portStr = tr("Embedded simulator");
    } else if (m_draftProfile.transport.kind == TransportKind::Tcp
               || m_draftProfile.transport.kind == TransportKind::Udp) {
        portStr = QStringLiteral("%1:%2")
            .arg(m_draftProfile.transport.host)
            .arg(m_draftProfile.transport.port);
    } else if (!m_draftProfile.transport.serialPort.isEmpty()) {
        portStr = QStringLiteral("%1 \xC2\xB7 %2")
            .arg(m_draftProfile.transport.serialPort)
            .arg(m_draftProfile.transport.baudRate);
    } else {
        portStr = tr("No port");
    }
    m_headerSub = text(QStringLiteral("%1 \xC2\xB7 %2 \xC2\xB7 %3")
                           .arg(m_draftProfile.name, fwName, portStr));
    m_stepCounter = text(tr("Step %1 of 5").arg(m_step + 1));

    if (!ready) {
        m_stateLabel = text(tr("Disconnected"));
        m_stateCls = "hz-badge";
    } else if (moving) {
        m_stateLabel = text(m_activeMotion == MotionKind::Homing ? tr("Homing") : tr("Moving"));
        m_stateCls = "hz-badge info";
    } else if (alarmed) {
        m_stateLabel = text(tr("Alarm"));
        m_stateCls = "hz-badge err";
    } else if (busyJob) {
        m_stateLabel = text(tr("Job active"));
        m_stateCls = "hz-badge warn";
    } else {
        m_stateLabel = text(tr("Idle"));
        m_stateCls = "hz-badge ok";
    }

    // Step rail
    const std::array<QString, 5> stepLabels = {
        tr("Prepare"), tr("Axis & Movement"), tr("Home"), tr("Laser"), tr("Summary")
    };
    const std::array<QString, 5> stepSubs = {
        tr("Connection & safety"),
        axisOk ? tr("X and Y verified") : tr("Hazor moves, you confirm"),
        m_homeDone
            ? (m_hasSensors ? tr("Switches confirmed") : tr("Manual reference"))
            : (m_hasSensors ? tr("Home switches") : tr("Manual reference")),
        m_laser.mode ? tr("Laser mode on") : tr("Power & mode"),
        tr("Review & save")
    };
    m_steps.clear();
    for (int i = 0; i < 5; ++i) {
        CalStepRow row;
        row.n = i + 1;
        row.label = text(stepLabels[std::size_t(i)]);
        row.sub = text(stepSubs[std::size_t(i)]);
        row.current = !m_finished && (i == m_step);
        row.done = m_finished || (i < m_maxStep && i != m_step);
        row.locked = i > m_maxStep || moving || m_finished;
        m_steps.push_back(row);
    }

    m_isPrepare = (m_step == 0);
    m_isAxis = (m_step == 1);
    m_isHome = (m_step == 2);
    m_isLaser = (m_step == 3);
    m_isSummary = (m_step == 4);

    // ---- Step 1: Prepare ----
    const bool isActiveProfile = m_controller && m_controller->profile().id == m_draftProfile.id;
    m_showConnectBanner = !ready;
    m_canRequestConnect = m_controller != nullptr
        && (!isActiveProfile || m_controller->connectionState() == ConnectionState::Disconnected);
    if (!isActiveProfile) {
        m_connectBannerTitle = text(tr("Machine is not active."));
        m_connectBannerText = text(tr("Connect \"%1\" to read its settings and run calibration.").arg(m_draftProfile.name));
    } else if (m_controller && m_controller->connectionState() == ConnectionState::Disconnected) {
        m_connectBannerTitle = text(tr("Machine is disconnected."));
        m_connectBannerText = text(tr("Connect to \"%1\" before starting calibration.").arg(m_draftProfile.name));
    } else {
        m_connectBannerTitle = text(tr("Connecting\xE2\x80\xA6"));
        m_connectBannerText = text(tr("Waiting for controller handshake to finish."));
    }
    m_jobBusy = busyJob;
    m_isAlarmed = alarmed;
    m_softLimitsOn = m_currentFwValues.contains(20) && std::llround(m_currentFwValues.value(20)) != 0;
    m_canReread = ready && !busyJob && !moving;

    if (!ready) {
        m_ctrlBadge = text(tr("Not connected"));
        m_ctrlBadgeCls = "hz-badge";
    } else if (alarmed) {
        m_ctrlBadge = text(tr("Alarm \xC2\xB7 unlock required"));
        m_ctrlBadgeCls = "hz-badge err";
    } else if (m_readingFw) {
        m_ctrlBadge = text(tr("Reading $$"));
        m_ctrlBadgeCls = "hz-badge info";
    } else {
        m_ctrlBadge = text(tr("Idle \xC2\xB7 ready"));
        m_ctrlBadgeCls = "hz-badge ok";
    }

    m_infoFirmware = text(fwName);
    m_infoPort = text(portStr);
    m_infoWorkspace = text(tr("%1 \xC3\x97 %2 mm")
        .arg(units::umToMm(m_draftProfile.hardware.bed.widthUm), 0, 'f', 0)
        .arg(units::umToMm(m_draftProfile.hardware.bed.heightUm), 0, 'f', 0));
    m_infoOrientation = text(QStringLiteral("%1 \xC2\xB7 %2")
        .arg(machine::calibration::cornerDisplayName(m_draftProfile.hardware.origin),
             orientationSummary(m_draftProfile.hardware)));

    m_readParamsHeading = text(m_hasLiveFwRead
        ? tr("Settings read from the controller")
        : tr("Saved / pending controller settings"));
    m_readParams.clear();
    const auto addParam = [&](int code, const QString& desc) {
        m_readParams.push_back(CalParamRow{text(QStringLiteral("$%1").arg(code)), text(desc)});
    };
    addParam(3, m_currentFwValues.contains(3)
        ? tr("Direction invert mask = %1").arg(formatSettingNumber(m_currentFwValues.value(3)))
        : tr("Not read yet"));
    addParam(22, m_currentFwValues.contains(22)
        ? (std::llround(m_currentFwValues.value(22)) != 0 ? tr("Homing cycle enabled") : tr("Homing cycle disabled"))
        : tr("Not read yet"));
    addParam(23, m_currentFwValues.contains(23)
        ? tr("Homing mask = %1 (%2)")
              .arg(formatSettingNumber(m_currentFwValues.value(23)),
                   machine::calibration::cornerDisplayName(
                       machine::calibration::cornerFromHomingMask(static_cast<int>(std::llround(m_currentFwValues.value(23))))))
        : tr("Not read yet"));
    addParam(30, m_currentFwValues.contains(30)
        ? tr("Max power S%1").arg(formatSettingNumber(m_currentFwValues.value(30)))
        : tr("Not read yet"));
    addParam(31, m_currentFwValues.contains(31)
        ? tr("Min power S%1").arg(formatSettingNumber(m_currentFwValues.value(31)))
        : tr("Not read yet"));
    addParam(32, m_currentFwValues.contains(32)
        ? (std::llround(m_currentFwValues.value(32)) != 0 ? tr("Laser mode on") : tr("Laser mode off"))
        : tr("Not read yet"));

    // ---- Step 2: Axis & Movement ----
    const std::optional<Axis> currentAxis = (m_axisX.phase != AxisPhase::Ok)
        ? std::optional<Axis>(Axis::X)
        : (m_axisY.phase != AxisPhase::Ok ? std::optional<Axis>(Axis::Y) : std::nullopt);
    if (currentAxis)
        m_activeAxis = *currentAxis;

    const auto makeAxisRow = [&](Axis axis, const QString& label, const QString& mr) {
        const AxisState& st = (axis == Axis::X) ? m_axisX : m_axisY;
        CalAxisRow r;
        r.label = text(label);
        r.mr = text(mr);
        switch (st.phase) {
            case AxisPhase::Ok:
                r.badge = text(tr("Verified")); r.badgeCls = "hz-badge ok"; break;
            case AxisPhase::Fixed:
                r.badge = text(tr("Updated \xC2\xB7 retest")); r.badgeCls = "hz-badge warn"; break;
            case AxisPhase::Stopped:
                r.badge = text(tr("Stopped")); r.badgeCls = "hz-badge err"; break;
            case AxisPhase::Moving:
            case AxisPhase::Returning:
            case AxisPhase::Ask:
                r.badge = text(tr("Testing")); r.badgeCls = "hz-badge info"; break;
            case AxisPhase::Ready:
                if (currentAxis && *currentAxis == axis) {
                    r.badge = text(tr("Next")); r.badgeCls = "hz-badge info";
                } else {
                    r.badge = text(tr("Pending")); r.badgeCls = "hz-badge";
                }
                break;
        }
        const bool inverted = (axis == Axis::X)
            ? (m_draftProfile.hardware.swapXY ? m_draftProfile.hardware.invertY : m_draftProfile.hardware.invertX)
            : (m_draftProfile.hardware.swapXY ? m_draftProfile.hardware.invertX : m_draftProfile.hardware.invertY);
        QString detail = inverted ? tr("Inverted in profile") : tr("Standard direction");
        if (m_draftProfile.hardware.swapXY)
            detail += tr(" \xC2\xB7 X/Y swapped");
        r.detail = text(detail);
        return r;
    };
    m_axisRows.clear();
    m_axisRows.push_back(makeAxisRow(Axis::X, tr("X axis"), QStringLiteral("12dp")));
    m_axisRows.push_back(makeAxisRow(Axis::Y, tr("Y axis"), QStringLiteral("0dp")));

    m_axisTesting = currentAxis.has_value();
    m_axisAllOk = axisOk;

    if (currentAxis) {
        const bool isX = (*currentAxis == Axis::X);
        const AxisState& st = isX ? m_axisX : m_axisY;
        if (isX) {
            m_arrowL = dp(138); m_arrowT = dp(103); m_arrowW = dp(56); m_arrowH = dp(2);
            m_arrowTl = dp(198); m_arrowTt = dp(94); m_arrowText = "X+";
        } else {
            m_arrowL = dp(129); m_arrowT = dp(44); m_arrowW = dp(2); m_arrowH = dp(54);
            m_arrowTl = dp(122); m_arrowTt = dp(28); m_arrowText = "Y+";
        }

        const auto phaseName = [&]() {
            switch (st.phase) {
                case AxisPhase::Ready: return tr("Ready");
                case AxisPhase::Moving:
                case AxisPhase::Returning: return tr("Testing");
                case AxisPhase::Ask: return tr("Waiting for you");
                case AxisPhase::Fixed: return tr("Updated");
                case AxisPhase::Stopped: return tr("Stopped");
                case AxisPhase::Ok: return tr("Verified");
            }
            return tr("Ready");
        };
        m_testEyebrow = text(QStringLiteral("%1 \xC2\xB7 %2")
            .arg(isX ? tr("X axis") : tr("Y axis"), phaseName()));
        m_testAction = text(st.phase == AxisPhase::Returning
            ? (isX ? tr("Returning X\xE2\x88\x92") : tr("Returning Y\xE2\x88\x92"))
            : (isX ? tr("Moving X+ (right)") : tr("Moving Y+ (toward back)")));

        switch (st.phase) {
            case AxisPhase::Ready:
                m_testStatus = text(tr("Ready. Hazor will jog 10 mm and wait for the controller to settle.")); break;
            case AxisPhase::Moving:
                m_testStatus = text(tr("Executing test movement\xE2\x80\xA6")); break;
            case AxisPhase::Ask:
                m_testStatus = text(tr("Movement finished. Tell Hazor which direction the head moved.")); break;
            case AxisPhase::Returning:
                m_testStatus = text(tr("Returning the head to its start point\xE2\x80\xA6")); break;
            case AxisPhase::Fixed:
                m_testStatus = text(tr("Profile orientation updated. Retest to verify.")); break;
            case AxisPhase::Stopped:
                m_testStatus = text(tr("Stopped.")); break;
            case AxisPhase::Ok:
                m_testStatus = text(tr("Verified.")); break;
        }

        if (m_controller && m_controller->lastPosition().has_value()) {
            const auto pos = *m_controller->lastPosition();
            m_testPos = text(tr("Reported position: X %1 mm   Y %2 mm")
                .arg(units::umToMm(pos.x), 0, 'f', 2)
                .arg(units::umToMm(pos.y), 0, 'f', 2));
        } else {
            m_testPos = text(tr("Reported position: waiting for controller"));
        }

        m_testBusy = (st.phase == AxisPhase::Moving || st.phase == AxisPhase::Returning);
        m_testAsking = (st.phase == AxisPhase::Ask);
        m_testQuestion = text(isX
            ? tr("Did the laser head move to the right?")
            : tr("Did the laser head move toward the back?"));
        m_testYesLabel = text(isX ? tr("Yes, to the right") : tr("Yes, toward the back"));
        m_testRevLabel = text(isX ? tr("No, to the left") : tr("No, toward me"));
        m_testSwapLabel = text(isX ? tr("It moved front/back") : tr("It moved left/right"));

        m_testHasNote = !st.note.isEmpty();
        m_testNote = text(st.note);
        m_testNoteCls = (st.phase == AxisPhase::Stopped) ? "hz-notice err" : "hz-notice warn";

        m_testAlarmed = alarmed && !m_testBusy;
        m_testCanRun = ready && !busyJob && !alarmed && !m_testBusy
            && (st.phase == AxisPhase::Ready || st.phase == AxisPhase::Fixed || st.phase == AxisPhase::Stopped);
        m_testRunLabel = text(st.phase == AxisPhase::Ready
            ? (isX ? tr("Move X +10 mm") : tr("Move Y +10 mm"))
            : tr("Run the test again"));
    } else {
        m_testBusy = false;
        m_testAsking = false;
        m_testCanRun = false;
        m_testHasNote = false;
        m_testAlarmed = false;
    }

    // ---- Step 3: Home ----
    m_homeSensors = m_hasSensors;
    m_homeManual = !m_hasSensors;
    m_homeBusy = (m_activeMotion == MotionKind::Homing || m_activeMotion == MotionKind::ManualJog
                  || m_pendingWriteCode == 23 || m_zeroingWorkCoords);
    m_homeAsking = m_hasSensors && (m_homePhase == HomePhase::Ask);
    m_homePickCorner = m_hasSensors && (m_homePhase == HomePhase::PickCorner);
    m_homeDoneBound = m_homeDone;

    if (m_hasSensors) {
        m_homeModeCls = "hz-notice info";
        m_homeModeTitle = text(tr("Home switches enabled."));
        m_homeModeText = text(m_currentFwValues.contains(22)
            ? tr("Controller reported $22 = %1.").arg(formatSettingNumber(m_currentFwValues.value(22)))
            : tr("Homing cycle ($H) will be tested."));
        m_homeModeSwitch = text(tr("My machine has no switches"));
    } else {
        m_homeModeCls = "hz-notice";
        m_homeModeTitle = text(tr("No home switches."));
        m_homeModeText = text(tr("Homing cycle is off ($22 = 0). Pick your reference corner and set a manual reference."));
        m_homeModeSwitch = text(tr("My machine has switches"));
    }

    const int mask23 = m_currentFwValues.contains(23)
        ? static_cast<int>(std::llround(m_currentFwValues.value(23)))
        : machine::calibration::homingMaskForCorner(m_selectedCorner, 0);
    const OriginCorner activeCorner = m_hasSensors
        ? machine::calibration::cornerFromHomingMask(mask23)
        : m_selectedCorner;
    const QString cornerName = machine::calibration::cornerDisplayName(activeCorner);

    m_homeCornerName = text(cornerName);
    m_homeCycleText = text(m_currentFwValues.contains(22)
        ? (std::llround(m_currentFwValues.value(22)) != 0 ? tr("Enabled ($22 = 1)") : tr("Disabled ($22 = 0)"))
        : tr("Enabled"));
    m_homeDirText = text(QStringLiteral("$23 = %1 \xE2\x86\x92 %2").arg(mask23).arg(cornerName));
    m_homeRunLabel = text(m_activeMotion == MotionKind::Homing
        ? tr("Homing\xE2\x80\xA6")
        : (m_homeDone ? tr("Run homing again") : tr("Run homing test ($H)")));

    // Corner handles on the 260x250 bed diagram (bed box: left=50, top=30, size=160)
    const bool cornerPickable = m_hasSensors
        ? (m_homePhase == HomePhase::PickCorner && !m_homeBusy)
        : !m_homeBusy;
    m_cornerCaption = text(m_hasSensors
        ? (m_homePhase == HomePhase::PickCorner
               ? tr("Click the corner where your switches sit")
               : tr("Corner where the switches are"))
        : tr("Click your reference corner"));

    m_corners.clear();
    const std::array<std::pair<int, int>, 4> cornerPts = {{
        {50, 30},         // TopLeft
        {50 + 160, 30},   // TopRight
        {50, 30 + 160},   // BottomLeft
        {50 + 160, 30 + 160}, // BottomRight
    }};
    for (std::size_t i = 0; i < kCornerOrder.size(); ++i) {
        CalCornerHandle h;
        h.left = dp(cornerPts[i].first - 9);
        h.top = dp(cornerPts[i].second - 9);
        h.selected = (kCornerOrder[i] == activeCorner) && !m_homeDone;
        h.done = (kCornerOrder[i] == activeCorner) && m_homeDone;
        h.locked = !cornerPickable;
        m_corners.push_back(h);
    }

    m_manualGuide = text(m_homeDone
        ? tr("Machine zero is set for the %1 corner. You can still adjust or re-zero if needed.").arg(cornerName)
        : tr("Pick your (0, 0) corner, then either jog the head there and click Set Zero (0, 0) Here — or power the machine off, move the head by hand to %1, and power it back on.").arg(cornerName));

    m_jogSteps.clear();
    for (std::size_t i = 0; i < kManualJogStepsMm.size(); ++i) {
        const double v = kManualJogStepsMm[i];
        CalJogStep js;
        js.label = text(QStringLiteral("%1 mm").arg(v < 1.0 ? QString::number(v, 'f', 1) : QString::number(v, 'f', 0)));
        js.on = (static_cast<int>(i) == m_jogStepIndex);
        m_jogSteps.push_back(js);
    }
    m_jogPosOutOfBed = false;
    if (m_controller && m_controller->lastPosition().has_value()) {
        const auto& sessionProfile = m_controller->profile();
        const geometry::PointUm devPos = machine::calibration::workToDevicePosition(
            *m_controller->lastPosition(), sessionProfile.hardware, sessionProfile.user);
        m_jogPosOutOfBed = !machine::calibration::isPositionWithinBed(
            *m_controller->lastPosition(), sessionProfile.hardware, sessionProfile.user);
        m_jogPos = text(tr("X %1 mm   Y %2 mm")
            .arg(units::umToMm(devPos.x), 0, 'f', 2)
            .arg(units::umToMm(devPos.y), 0, 'f', 2));
    } else {
        m_jogPos = text(tr("Waiting for position\xE2\x80\xA6"));
    }

    m_homeHasNote = !m_homeNote.isEmpty();
    m_homeNoteBound = text(m_homeNote);
    m_homeNoteCls = m_homeNoteIsError ? "hz-notice err" : "hz-notice warn";

    if (m_hasSensors) {
        m_homeDoneTitle = text(tr("Home confirmed at the %1 corner.").arg(cornerName));
        m_homeDoneText = text(tr("Machine position (0, 0) is anchored at the limit switches (Start From: Absolute Coords)."));
    } else if (m_manualZeroSent) {
        m_homeDoneTitle = text(tr("Zero (0, 0) set at the %1 corner (G92 X0 Y0).").arg(cornerName));
        m_homeDoneText = text(tr("Controller work coordinates are now (0, 0) for this session. Always park the head at this corner before powering on in future sessions."));
    } else {
        m_homeDoneTitle = text(tr("Corner (0, 0) confirmed at %1.").arg(cornerName));
        m_homeDoneText = text(tr("Remember to park the laser head at this corner before powering the controller on."));
    }

    // ---- Step 4: Laser ----
    m_laser.rebuild();
    m_writingFw = (m_pendingWriteCode >= 0);
    m_canEnableLaserMode = ready && !busyJob && m_laser.modeDetected && !m_laser.mode;
    m_laserHasNote = !m_laserNote.isEmpty();
    m_laserNoteBound = text(m_laserNote);
    m_laserNoteCls = m_laserNoteIsError ? "hz-notice err" : "hz-notice info";

    // ---- Step 5: Summary ----
    m_finishedBound = m_finished;
    m_summary.clear();
    const auto addSum = [&](const QString& k, const QString& v,
                            const QString& badge = {}, const char* badgeCls = "hz-badge ok") {
        CalSummaryRow r;
        r.k = text(k);
        r.v = text(v);
        r.hasBadge = !badge.isEmpty();
        r.badge = text(badge);
        r.badgeCls = badgeCls;
        m_summary.push_back(r);
    };
    addSum(tr("Controller"), fwName);
    addSum(tr("Workspace"), tr("%1 \xC3\x97 %2 mm")
        .arg(units::umToMm(m_draftProfile.hardware.bed.widthUm), 0, 'f', 0)
        .arg(units::umToMm(m_draftProfile.hardware.bed.heightUm), 0, 'f', 0));
    addSum(tr("X/Y movement"),
           axisOk ? orientationSummary(m_draftProfile.hardware) : tr("Not verified"),
           axisOk ? tr("Confirmed") : tr("Pending"),
           axisOk ? "hz-badge ok" : "hz-badge warn");
    addSum(tr("Home / Reference"),
           m_hasSensors
               ? tr("Home switches \xC2\xB7 %1").arg(cornerName)
               : (m_manualZeroSent
                      ? tr("Manual zero (G92) \xC2\xB7 %1").arg(cornerName)
                      : tr("Manual corner \xC2\xB7 %1").arg(cornerName)),
           m_homeDone ? tr("Confirmed") : tr("Not set"),
           m_homeDone ? "hz-badge ok" : "hz-badge warn");
    addSum(tr("Start From"), startFromDisplayName(m_draftProfile.user.startFrom));
    addSum(tr("Laser mode ($32)"),
           m_laser.mode ? tr("Enabled") : tr("Disabled"),
           m_laser.mode ? QString() : tr("Recommended: on"),
           "hz-badge warn");
    addSum(tr("Power scale ($31 \xE2\x80\x93 $30)"),
           QStringLiteral("S%1 \xE2\x80\x93 S%2")
               .arg(QString::fromUtf8(m_laser.min.c_str()),
                    QString::fromUtf8(m_laser.max.c_str())));

    m_changes.clear();
    for (const auto& ch : m_eepromChanges) {
        m_changes.push_back(CalParamRow{
            text(QStringLiteral("$%1").arg(ch.code)),
            text(QStringLiteral("%1 \xE2\x86\x92 %2  (%3)")
                     .arg(formatSettingNumber(ch.fromValue),
                          formatSettingNumber(ch.toValue),
                          ch.label))
        });
    }
    m_noChanges = m_changes.empty();
    m_changesCount = text(tr("%n setting(s)", nullptr, int(m_changes.size())));
    m_manualRefNote = !m_hasSensors && m_homeDone;

    // ---- Footer & gates ----
    const bool step0Ready = ready && !busyJob && !alarmed && !m_readingFw
        && m_checks[0] && m_checks[1] && m_checks[2];
    const bool step1Ready = ready && !busyJob && axisOk;
    const bool step2Ready = m_homeDone && !m_homeBusy;
    const bool step3Ready = !m_writingFw;
    const bool step4Ready = true;
    const std::array<bool, 5> stepReady = {step0Ready, step1Ready, step2Ready, step3Ready, step4Ready};

    m_movingBound = moving || m_writingFw || m_zeroingWorkCoords;
    m_backDisabled = (m_step == 0) || moving || m_writingFw || m_zeroingWorkCoords || m_finished;
    m_nextDisabled = !stepReady[std::size_t(m_step)] || moving || m_writingFw || m_zeroingWorkCoords;
    m_nextLabel = text(m_step == 4
        ? (m_finished ? tr("Close") : tr("Finish & Save"))
        : tr("Continue"));
    m_cancelLabel = text(m_finished ? tr("Close") : tr("Cancel"));

    if (moving) {
        m_footerNote = text(tr("Machine is moving. Press Stop to halt it."));
    } else if (m_writingFw) {
        m_footerNote = text(tr("Writing setting to controller\xE2\x80\xA6"));
    } else if (m_finished) {
        m_footerNote = "";
    } else if (!stepReady[std::size_t(m_step)]) {
        switch (m_step) {
            case 0:
                if (!ready) m_footerNote = text(tr("Connect to the machine to begin."));
                else if (busyJob) m_footerNote = text(tr("Wait for or stop the active job."));
                else if (alarmed) m_footerNote = text(tr("Unlock the controller ($X) to continue."));
                else m_footerNote = text(tr("Confirm all three safety checks to continue."));
                break;
            case 1:
                m_footerNote = text(tr("Verify both X and Y movement to continue."));
                break;
            case 2:
                m_footerNote = text(m_hasSensors
                    ? tr("Run and confirm the homing test to continue.")
                    : tr("Set your manual reference corner to continue."));
                break;
            default:
                m_footerNote = "";
                break;
        }
    } else {
        m_footerNote = "";
    }
}

void MachineCalibrationScreen::saveAndFinish()
{
    m_laser.applyToProfile(m_draftProfile);

    // Preserve any existing initial firmware backup; only seed if empty.
    if (!m_currentFwValues.isEmpty()) {
        if (m_draftProfile.firmwareBackup.isEmpty())
            m_draftProfile.firmwareBackup = m_initialFwValues.isEmpty() ? m_currentFwValues : m_initialFwValues;
        m_draftProfile.firmwareValues = m_currentFwValues;
    }
    if (!m_currentFwTextValues.isEmpty()) {
        if (m_draftProfile.firmwareTextBackup.isEmpty())
            m_draftProfile.firmwareTextBackup = m_currentFwTextValues;
        m_draftProfile.firmwareTextValues = m_currentFwTextValues;
    }

    const bool orientationChanged = machine::calibration::hardwareOrientationChanged(
        m_originalProfile.hardware, m_draftProfile.hardware);

    restoreSafetyPolicy();

    if (machine::isVirtualMachine(m_draftProfile.id)) {
        m_finishedNote = text(tr("Verified on the Hazor Virtual Machine (its built-in profile is not overwritten)."));
    } else {
        m_draftProfile.calibration.verified = true;
        MachineStore::instance().updateProfile(m_draftProfile);
        if (m_controller && m_controller->profile().id == m_draftProfile.id) {
            m_controller->updateFirmwareSnapshot(
                m_draftProfile.firmwareValues, m_draftProfile.firmwareBackup,
                m_draftProfile.firmwareTextValues, m_draftProfile.firmwareTextBackup);
            m_controller->setPlacement(m_draftProfile.user.startFrom, m_draftProfile.user.jobOrigin);
            m_controller->markCalibrationVerified();
        }
        m_finishedNote = text(orientationChanged
            ? tr("Profile saved with your verified axis orientation and origin.")
            : tr("Profile saved with your verified settings."));
        emit machineCalibrated(m_draftProfile.id, orientationChanged);
    }

    m_finished = true;
    refresh();
}

// ------------------------------------------------------------------ callbacks

void MachineCalibrationScreen::evGoStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1 || isMoving() || m_finished) return;
    const int target = arguments[0].Get<int>(-1);
    if (target < 0 || target > m_maxStep || target >= 5) return;
    m_step = target;
    refresh();
}

void MachineCalibrationScreen::evGoBack(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_step <= 0 || isMoving() || m_finished) return;
    --m_step;
    refresh();
}

void MachineCalibrationScreen::evGoNext(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (isMoving() || m_pendingWriteCode >= 0) return;
    if (m_step == 4) {
        if (m_finished) {
            emit closeRequested();
            return;
        }
        saveAndFinish();
        return;
    }
    ++m_step;
    m_maxStep = std::max(m_maxStep, m_step);
    refresh();
}

void MachineCalibrationScreen::evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (isMoving()) return;
    emit closeRequested();
}

void MachineCalibrationScreen::evConnectMachine(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_controller) return;
    if (m_controller->profile().id != m_draftProfile.id)
        emit requestSetActive(m_draftProfile.id);
    if (m_controller->connectionState() == ConnectionState::Disconnected)
        emit requestConnect();
    refresh();
}

void MachineCalibrationScreen::evUnlockAlarm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!isLiveReadyForProfile() || isJobBusy()) return;
    m_controller->clearAlarm();
    refresh();
}

void MachineCalibrationScreen::evRereadFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    startFirmwareRead();
}

void MachineCalibrationScreen::evStopMotion(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_controller) return;
    m_controller->stopJob();
    finishActiveMotion(false, tr("Movement stopped (feed hold and reset). The head may not have returned to its start point."));
}

void MachineCalibrationScreen::evAxisRun(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!isLiveReadyForProfile() || isJobBusy() || isAlarmed() || isMoving()) return;
    const units::Micron dist = units::mmToUm(kAxisTestDistanceMm);
    // Work space: +X is right, -Y is toward back (up on screen).
    const geometry::PointUm delta = (m_activeAxis == Axis::X)
        ? geometry::PointUm{dist, 0}
        : geometry::PointUm{0, -dist};
    m_lastAxisWorkDelta = delta;

    AxisState& st = (m_activeAxis == Axis::X) ? m_axisX : m_axisY;
    st.phase = AxisPhase::Moving;
    st.note.clear();
    sendDraftJog(delta, kAxisTestFeedMmPerMin, MotionKind::AxisForward);
}

void MachineCalibrationScreen::handleAxisAnswer(AxisAnswer answer)
{
    if (isMoving()) return;
    AxisState& st = (m_activeAxis == Axis::X) ? m_axisX : m_axisY;
    if (st.phase != AxisPhase::Ask) return;

    m_pendingAxisAnswer = answer;
    st.phase = AxisPhase::Returning;
    const geometry::PointUm returnDelta{-m_lastAxisWorkDelta.x, -m_lastAxisWorkDelta.y};
    sendDraftJog(returnDelta, kAxisTestFeedMmPerMin, MotionKind::AxisReturn);
}

void MachineCalibrationScreen::evAxisAnswerYes(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    handleAxisAnswer(AxisAnswer::Yes);
}

void MachineCalibrationScreen::evAxisAnswerReversed(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    handleAxisAnswer(AxisAnswer::Reversed);
}

void MachineCalibrationScreen::evAxisAnswerSwapped(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    handleAxisAnswer(AxisAnswer::Swapped);
}

void MachineCalibrationScreen::evAxisRetestAll(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (isMoving()) return;
    m_axisX = {};
    m_axisY = {};
    m_activeAxis = Axis::X;
    refresh();
}

void MachineCalibrationScreen::evToggleHomeMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (isMoving() || m_pendingWriteCode >= 0 || m_zeroingWorkCoords) return;
    m_homeModeOverridden = true;
    m_hasSensors = !m_hasSensors;
    m_homePhase = HomePhase::Idle;
    m_homeDone = false;
    m_manualZeroSent = false;
    m_homeNote.clear();
    m_homeNoteIsError = false;
    if (m_hasSensors && m_currentFwValues.contains(23)) {
        m_selectedCorner = machine::calibration::cornerFromHomingMask(
            static_cast<int>(std::llround(m_currentFwValues.value(23))));
    } else if (!m_hasSensors) {
        m_selectedCorner = m_draftProfile.hardware.origin;
    }
    refresh();
}

void MachineCalibrationScreen::evPickCorner(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1 || isMoving() || m_pendingWriteCode >= 0 || m_zeroingWorkCoords) return;
    const int idx = arguments[0].Get<int>(-1);
    if (idx < 0 || idx >= int(kCornerOrder.size())) return;
    const OriginCorner picked = kCornerOrder[std::size_t(idx)];

    if (m_hasSensors) {
        if (m_homePhase != HomePhase::PickCorner) return;
        const int existing = m_currentFwValues.contains(23)
            ? static_cast<int>(std::llround(m_currentFwValues.value(23)))
            : 0;
        const int nextMask = machine::calibration::homingMaskForCorner(picked, existing);
        if (nextMask == existing && m_currentFwValues.contains(23)) {
            m_homePhase = HomePhase::Idle;
            m_homeNote = tr("$23 is already set to %1 (%2). Run the homing test again.")
                             .arg(nextMask)
                             .arg(machine::calibration::cornerDisplayName(picked));
            m_homeNoteIsError = false;
            refresh();
            return;
        }
        writeFirmwareSetting(23, nextMask, tr("homing direction"));
    } else {
        m_selectedCorner = picked;
        m_homeDone = false;
        m_manualZeroSent = false;
        m_homeNote.clear();
        refresh();
    }
}

void MachineCalibrationScreen::evRunHoming(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!isLiveReadyForProfile() || isJobBusy() || isMoving() || m_pendingWriteCode >= 0) return;
    m_homePhase = HomePhase::Running;
    m_homeDone = false;
    m_homeNote.clear();
    m_homeNoteIsError = false;

    m_activeMotion = MotionKind::Homing;
    m_motionSeenActive = false;
    m_motionAcked = false;
    m_motionSettleTimer.stop();
    m_motionTimeoutTimer.start(60000);

    m_controller->home();
    refresh();
}

void MachineCalibrationScreen::evHomeConfirmYes(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    const int mask23 = m_currentFwValues.contains(23)
        ? static_cast<int>(std::llround(m_currentFwValues.value(23)))
        : machine::calibration::homingMaskForCorner(m_selectedCorner, 0);
    const OriginCorner corner = machine::calibration::cornerFromHomingMask(mask23);

    machine::calibration::setOriginPreservingAxisDirections(m_draftProfile.hardware, corner);
    m_draftProfile.user.startFrom = StartFrom::AbsoluteCoords;
    m_selectedCorner = corner;
    m_homePhase = HomePhase::Idle;
    m_homeDone = true;
    m_homeNote.clear();
    refresh();
}

void MachineCalibrationScreen::evHomeConfirmNo(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_homePhase = HomePhase::PickCorner;
    m_homeDone = false;
    m_homeNote.clear();
    refresh();
}

void MachineCalibrationScreen::sendManualJog(int xSteps, int ySteps)
{
    if (!isLiveReadyForProfile() || isJobBusy() || isAlarmed() || isMoving()) return;
    const int idx = std::clamp(m_jogStepIndex, 0, int(kManualJogStepsMm.size()) - 1);
    const units::Micron step = units::mmToUm(kManualJogStepsMm[std::size_t(idx)]);
    m_homeNote.clear();
    m_homeNoteIsError = false;
    // Screen directions: +X right, -Y toward back (up).
    sendDraftJog(geometry::PointUm{xSteps * step, ySteps * step}, kManualJogFeedMmPerMin, MotionKind::ManualJog);
}

void MachineCalibrationScreen::evManualJogXp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(1, 0);
}

void MachineCalibrationScreen::evManualJogXm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(-1, 0);
}

void MachineCalibrationScreen::evManualJogYp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(0, -1);
}

void MachineCalibrationScreen::evManualJogYm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(0, 1);
}

void MachineCalibrationScreen::evManualJogXmYp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(-1, -1);
}

void MachineCalibrationScreen::evManualJogXpYp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(1, -1);
}

void MachineCalibrationScreen::evManualJogXmYm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(-1, 1);
}

void MachineCalibrationScreen::evManualJogXpYm(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    sendManualJog(1, 1);
}

void MachineCalibrationScreen::evPickJogStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int idx = arguments[0].Get<int>(-1);
    if (idx < 0 || idx >= int(kManualJogStepsMm.size())) return;
    m_jogStepIndex = idx;
    refresh();
}

void MachineCalibrationScreen::evSetManualHome(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!isLiveReadyForProfile() || isJobBusy() || isMoving() || m_zeroingWorkCoords) return;

    const QString cornerName = machine::calibration::cornerDisplayName(m_selectedCorner);
    const QString msg = tr(
        "Is the laser head physically positioned at the %1 (0, 0) corner of the bed?\n\n"
        "Hazor will zero the controller's work position here (G92 X0 Y0) so coordinates stay "
        "non-negative and inside the safety envelope for this session. "
        "This clears when the machine is powered off — for daily use, always park the head at "
        "this corner before turning the machine on.")
        .arg(cornerName);
    const int picked = AppMessageDialog::choice(
        nullptr, tr("Confirm Machine Zero (0, 0)"), msg, AppMessageDialog::Icon::Question,
        {
            {tr("Cancel"), QMessageBox::RejectRole},
            {tr("Yes, Set (0, 0) Here"), QMessageBox::AcceptRole},
        },
        /*defaultIndex=*/0);
    if (picked != 1)
        return;

    m_homeNote.clear();
    m_homeNoteIsError = false;
    m_zeroingWorkCoords = true;
    refresh();

    if (!m_controller->sendConsoleCommand(QStringLiteral("G92 X0 Y0"))) {
        resolveManualZero(false, tr("Controller is unavailable or busy."));
        return;
    }
    m_zeroWorkTimer.start(3500);
}

void MachineCalibrationScreen::evConfirmManualCornerOnly(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!isLiveReadyForProfile() || isMoving() || m_zeroingWorkCoords) return;

    const QString cornerName = machine::calibration::cornerDisplayName(m_selectedCorner);
    if (m_controller && m_controller->lastPosition().has_value()) {
        const auto& sessionProfile = m_controller->profile();
        if (!machine::calibration::isPositionWithinBed(
                *m_controller->lastPosition(), sessionProfile.hardware, sessionProfile.user)) {
            m_homeNote = tr(
                "The controller's current position is outside the bed (negative coordinates), "
                "which would trigger the safety layer. Click \"Set Zero (0, 0) Here\" at the %1 "
                "corner, or power the machine off, move the head to %1 by hand, and power it back on.")
                .arg(cornerName);
            m_homeNoteIsError = true;
            refresh();
            return;
        }
    }

    const QString msg = tr(
        "Confirm that the laser head is parked at (or was powered on at) the %1 (0, 0) corner?")
        .arg(cornerName);
    const int picked = AppMessageDialog::choice(
        nullptr, tr("Confirm (0, 0) Corner"), msg, AppMessageDialog::Icon::Question,
        {
            {tr("Cancel"), QMessageBox::RejectRole},
            {tr("Yes, It Is at (0, 0)"), QMessageBox::AcceptRole},
        },
        /*defaultIndex=*/0);
    if (picked != 1)
        return;

    if (m_controller)
        m_controller->clearWorkOrigin();
    machine::calibration::setOriginPreservingAxisDirections(m_draftProfile.hardware, m_selectedCorner);
    m_draftProfile.user.startFrom = StartFrom::AbsoluteCoords;
    m_homeDone = true;
    m_manualZeroSent = false;
    m_homeNote.clear();
    m_homeNoteIsError = false;
    refresh();
}

void MachineCalibrationScreen::evEnableLaserMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    writeFirmwareSetting(32, 1, tr("laser mode"));
}
