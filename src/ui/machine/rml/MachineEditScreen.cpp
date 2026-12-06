#include "ui/machine/rml/MachineEditScreen.hpp"

#include "controller/backends/grbl/GrblDialect.hpp"
#include "controller/backends/grbl/GrblSettingsCatalog.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/profile/MachineStore.hpp"
#include "machine/transport/DeviceDiscovery.hpp"
#include "presets/MachineModelStore.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Variant.h>

#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>
#include <QTextStream>

using machineui::ConnState;
using machineui::FirmwareWriteState;
using machineui::String;
using machineui::TabRow;

namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

QString qstr(const String& value)
{
    return QString::fromUtf8(value.c_str());
}

const QStringList& baudPresets()
{
    static const QStringList presets = {"115200", "9600", "57600", "38400", "19200", "4800"};
    return presets;
}

QString dialectName(const QString& id)
{
    if (id == QLatin1String("fluidnc"))
        return MachineEditScreen::tr("GRBL");
    for (const GrblDialect* dialect : allGrblDialects()) {
        if (dialect->id == id)
            return dialect->displayName;
    }
    return MachineEditScreen::tr("GRBL");
}

} // namespace

MachineEditScreen::MachineEditScreen(const MachineProfile& profile, MachineController* controller, QObject* parent)
    : RmlUiScreen(parent)
    , m_profile(profile)
    , m_controller(controller)
{
    m_conn.heading = "Connection";
    m_ws.onEdited = [this]() { refresh(); };
    m_laser.onEdited = [this]() { refresh(); };
    m_conn.onEdited = [this]() { refresh(); };
    m_fwSettings.onEdited = [this]() { refresh(); };

    connect(&m_identifier, &GrblIdentifier::succeeded, this, &MachineEditScreen::onIdentifySucceeded);
    connect(&m_identifier, &GrblIdentifier::failed, this, &MachineEditScreen::onIdentifyFailed);

    // The port list feeds the Connection tab's port dropdown.
    DeviceDiscovery::instance().subscribe();
    connect(&DeviceDiscovery::instance(), &DeviceDiscovery::portsChanged, this, [this]() { refresh(); });

    if (m_controller) {
        // Both just change whether "Write to EEPROM" is allowed right now
        // (canWriteFirmwareLive()); a plain refresh() re-reads it.
        connect(m_controller, &MachineController::connectionStateChanged, this, [this]() { refresh(); });
        connect(m_controller, &MachineController::lifecycleStateChanged, this, [this]() { refresh(); });
        connect(m_controller, &MachineController::protocolLine, this, &MachineEditScreen::onFirmwareConsoleMessage);
    }
    m_fwWriteTimeoutTimer.setSingleShot(true);
    connect(&m_fwWriteTimeoutTimer, &QTimer::timeout, this, &MachineEditScreen::onFirmwareWriteTimeout);
    m_fwReadTimeoutTimer.setSingleShot(true);
    connect(&m_fwReadTimeoutTimer, &QTimer::timeout, this, &MachineEditScreen::onFirmwareReadTimeout);

    loadFromProfile();
    rebuild();
}

MachineEditScreen::~MachineEditScreen()
{
    DeviceDiscovery::instance().unsubscribe();
}

void MachineEditScreen::loadFromProfile()
{
    m_name = text(m_profile.name);
    m_model.loadFromProfile(m_profile, MachineModelStore::instance().models());
    m_ws.user = m_profile.user;
    m_ws.loadFromHardware(m_profile.hardware);
    // A saved profile's dimensions were confirmed when it was created; editing
    // one of them is what makes that claim stale again.
    m_ws.confirmed = true;
    m_laser.loadFromSettings(m_profile.controllerSettings);
    m_conn.loadFromProfile(m_profile);
    // Offline until something says otherwise: this dialog does not open a port
    // on its own, it is the user who asks for an identification.
    m_conn.state = ConnState::Idle;
    m_conn.firmware = text(dialectName(m_profile.backendModel));
    m_fwSettings.loadFromProfile(m_profile);
    if (m_controller && m_controller->profile().id == m_profile.id
        && m_controller->connectionState() == ConnectionState::Ready) {
        const auto& dev = m_controller->device();
        if (!dev.firmwareTextValues.isEmpty() || !dev.firmwareValues.isEmpty())
            m_fwSettings.applyReadResult(dev.firmwareValues, dev.firmwareTextValues);
    }
    m_savedValues = machineui::captureValues(m_name, m_model, m_ws, m_laser, m_conn);
}

QString MachineEditScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/machine/edit.rml");
}

QString MachineEditScreen::modelName() const
{
    return QStringLiteral("edit_machine");
}

QString MachineEditScreen::windowTitle() const
{
    return tr("Edit Machine");
}

QSize MachineEditScreen::preferredSize() const
{
    return QSize(900, 650);
}

void MachineEditScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    machineui::registerFormTypes(constructor);
    machineui::registerFirmwareSettingsTypes(constructor);

    if (auto handle = constructor.RegisterStruct<TabRow>()) {
        handle.RegisterMember("label", &TabRow::label);
        handle.RegisterMember("current", &TabRow::current);
        handle.RegisterMember("dot", &TabRow::dot);
        handle.RegisterMember("dot_cls", &TabRow::dotCls);
    }
    constructor.RegisterArray<Rml::Vector<TabRow>>();

    constructor.Bind("title", &m_title);
    constructor.Bind("subtitle", &m_subtitle);
    constructor.Bind("conn_badge", &m_connBadge);
    constructor.Bind("conn_badge_cls", &m_connBadgeCls);
    constructor.Bind("tabs", &m_tabs);
    constructor.Bind("is_general", &m_isGeneral);
    constructor.Bind("is_workspace", &m_isWorkspace);
    constructor.Bind("is_laser", &m_isLaser);
    constructor.Bind("is_connection", &m_isConnection);
    constructor.Bind("is_firmware", &m_isFirmware);
    constructor.Bind("name", &m_name);
    constructor.Bind("name_input_cls", &m_nameInputCls);
    constructor.Bind("model", &m_model);
    constructor.Bind("footer_note", &m_footerNote);
    constructor.Bind("cancel_label", &m_cancelLabel);
    constructor.Bind("save_disabled", &m_saveDisabled);
    constructor.Bind("ws", &m_ws);
    constructor.Bind("laser", &m_laser);
    constructor.Bind("conn", &m_conn);
    constructor.Bind("fws", &m_fwSettings);

    constructor.BindEventCallback("select_tab", &MachineEditScreen::evSelectTab, this);
    constructor.BindEventCallback("save", &MachineEditScreen::evSave, this);
    constructor.BindEventCallback("cancel", &MachineEditScreen::evCancel, this);
    constructor.BindEventCallback("identify", &MachineEditScreen::evIdentify, this);
    constructor.BindEventCallback("next_port", &MachineEditScreen::evNextPort, this);
    constructor.BindEventCallback("next_baud", &MachineEditScreen::evNextBaud, this);
    constructor.BindEventCallback("pick_port", &MachineEditScreen::evPickPort, this);
    constructor.BindEventCallback("pick_baud", &MachineEditScreen::evPickBaud, this);
    constructor.BindEventCallback("close_combos", &MachineEditScreen::evCloseCombos, this);
    constructor.BindEventCallback("set_origin", &MachineEditScreen::evSetOrigin, this);
    constructor.BindEventCallback("toggle_model_picker", &MachineEditScreen::evToggleModelPicker, this);
    constructor.BindEventCallback("pick_model", &MachineEditScreen::evPickModel, this);

    constructor.BindEventCallback("fw_set_value", &MachineEditScreen::evFwSetValue, this);
    constructor.BindEventCallback("fw_toggle_bool", &MachineEditScreen::evFwToggleBool, this);
    constructor.BindEventCallback("fw_flip_bit_x", &MachineEditScreen::evFwFlipBitX, this);
    constructor.BindEventCallback("fw_flip_bit_y", &MachineEditScreen::evFwFlipBitY, this);
    constructor.BindEventCallback("fw_flip_bit_z", &MachineEditScreen::evFwFlipBitZ, this);
    constructor.BindEventCallback("fw_revert", &MachineEditScreen::evFwRevert, this);
    constructor.BindEventCallback("fw_set_group", &MachineEditScreen::evFwSetGroup, this);
    constructor.BindEventCallback("fw_discard", &MachineEditScreen::evFwDiscard, this);
    constructor.BindEventCallback("fw_ask_write", &MachineEditScreen::evFwAskWrite, this);
    constructor.BindEventCallback("fw_cancel_write", &MachineEditScreen::evFwCancelWrite, this);
    constructor.BindEventCallback("fw_do_write", &MachineEditScreen::evFwDoWrite, this);
    constructor.BindEventCallback("fw_read", &MachineEditScreen::evRefreshFirmware, this);
    constructor.BindEventCallback("fw_import", &MachineEditScreen::evFwImport, this);
    constructor.BindEventCallback("fw_export", &MachineEditScreen::evFwExport, this);
    constructor.BindEventCallback("fw_toggle_connect", &MachineEditScreen::evFwToggleConnect, this);
}

void MachineEditScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
}

// ---------------------------------------------------------------------- model

bool MachineEditScreen::isDirty() const
{
    return !(machineui::captureValues(m_name, m_model, m_ws, m_laser, m_conn) == m_savedValues);
}

void MachineEditScreen::rebuild()
{
    m_title = qstr(m_name).trimmed().isEmpty() ? text(tr("Untitled machine")) : m_name;
    // Composed as UTF-8 rather than through QStringLiteral: that macro builds
    // UTF-16 from the narrow literal byte by byte, which turns an escaped
    // multi-byte character into mojibake.
    m_subtitle = text(dialectName(m_profile.backendModel)) + " \xC2\xB7 "
        + (m_conn.port.empty() ? text(tr("no port")) : m_conn.port);

    switch (m_conn.state) {
        case ConnState::Ok:
            m_connBadge = text(tr("Connected"));
            m_connBadgeCls = "hz-badge ok";
            break;
        case ConnState::Busy:
            m_connBadge = text(tr("Connecting\xE2\x80\xA6"));
            m_connBadgeCls = "hz-badge info";
            break;
        case ConnState::Fail:
            m_connBadge = text(tr("Offline"));
            m_connBadgeCls = "hz-badge err";
            break;
        case ConnState::Idle:
            m_connBadge = text(tr("Not connected"));
            m_connBadgeCls = "hz-badge";
            break;
    }

    m_ws.rebuild();
    m_laser.rebuild();
    m_conn.rebuild();

    m_fwSettings.canWriteLive = canWriteFirmwareLive();
    m_fwSettings.liveBlockedReason.clear();
    m_fwSettings.connectDisabled = !m_controller;
    if (!m_controller) {
        m_fwSettings.connectLabel = text(tr("Connect"));
        m_fwSettings.liveBlockedReason = text(tr("No machine connection available in this session."));
    } else {
        const bool isThisProfile = m_controller->profile().id == m_profile.id;
        const ConnectionState liveState = isThisProfile ? m_controller->connectionState() : ConnectionState::Disconnected;
        m_fwSettings.connectLabel = text(liveState == ConnectionState::Disconnected ? tr("Connect") : tr("Disconnect"));
        if (!m_fwSettings.canWriteLive) {
            m_fwSettings.liveBlockedReason = liveState == ConnectionState::Ready
                ? text(tr("Wait for the current job to finish before writing settings."))
                : text(tr("Connect to this machine to read or write settings."));
        }
    }
    m_fwSettings.rebuild();

    // A dot is "there is something here to look at": laser mode off is a
    // warning, a connection that failed is an error.
    const QString labels[5] = {tr("General"), tr("Workspace"), tr("Laser"), tr("Connection"), tr("Firmware")};
    const bool dots[5] = {false, false, !m_laser.mode, m_conn.state == ConnState::Fail, false};
    const bool errors[5] = {false, false, false, true, false};
    m_tabs.clear();
    for (int index = 0; index < 5; ++index) {
        TabRow row;
        row.label = text(labels[index]);
        row.current = index == m_tab;
        row.dot = dots[index];
        row.dotCls = errors[index] ? "hz-tab-dot err" : "hz-tab-dot";
        m_tabs.push_back(row);
    }

    m_isGeneral = m_tab == 0;
    m_isWorkspace = m_tab == 1;
    m_isLaser = m_tab == 2;
    m_isConnection = m_tab == 3;
    m_isFirmware = m_tab == 4;

    m_nameInputCls = qstr(m_name).trimmed().isEmpty() ? "hz-input invalid" : "hz-input";

    const bool dirty = isDirty();
    m_footerNote = dirty ? text(tr("Unsaved changes")) : text(tr("All changes saved"));
    // A name is the one thing the machine picker cannot do without; a model
    // is the one thing the built-in presets cannot do without.
    m_saveDisabled = !dirty || qstr(m_name).trimmed().isEmpty()
        || m_model.selectedId == kInvalidMachineModelId;
    m_cancelLabel = dirty ? text(tr("Discard")) : text(tr("Close"));
}

void MachineEditScreen::refresh()
{
    rebuild();
    refreshModel();
}

void MachineEditScreen::save()
{
    const QString name = qstr(m_name).trimmed();
    if (name.isEmpty() || !isDirty() || m_model.selectedId == kInvalidMachineModelId)
        return;

    m_profile.name = name;
    m_model.applyToProfile(m_profile);
    m_ws.applyToProfile(m_profile);
    m_laser.applyToProfile(m_profile);
    m_conn.applyToProfile(m_profile);
    MachineStore::instance().updateProfile(m_profile);

    m_savedValues = machineui::captureValues(m_name, m_model, m_ws, m_laser, m_conn);
    emit machineSaved(m_profile.id);
    refresh();
}

// ------------------------------------------------------------- identification

void MachineEditScreen::startIdentify()
{
    const QString port = normalizeSerialPortLocation(qstr(m_conn.port));
    const int baud = m_conn.baudRate();
    if (port.isEmpty() || baud <= 0 || m_identifier.isRunning())
        return;

    m_conn.state = ConnState::Busy;
    m_conn.failureText.clear();
    refresh();
    m_identifier.start(port, {baud});
}

void MachineEditScreen::onIdentifySucceeded(GrblIdentifyResult result)
{
    // A bonus, not this tab's only way in any more (see
    // startFirmwareReadLive()): the Connection tab's own handshake reads
    // `$$` too, so there is no reason to let the offline copy go stale when
    // it already has fresh values in hand.
    m_firmwareSettings = result.rawSettings;
    m_fwSettings.applyReadResult(m_firmwareSettings.raw, m_firmwareSettings.rawText);
    persistFirmwareSnapshot();
    m_conn.state = ConnState::Ok;
    if (!result.firmware.name.isEmpty()) {
        m_conn.firmware = text(result.firmware.version.isEmpty()
                                   ? result.firmware.name
                                   : result.firmware.name + QLatin1Char(' ') + result.firmware.version);
    }
    m_conn.buildInfo = text(result.firmware.buildInfo);
    if (result.baudRate > 0)
        m_conn.baud = text(QString::number(result.baudRate));
    refresh();
}

void MachineEditScreen::onIdentifyFailed(GrblIdentifyResult result)
{
    m_conn.state = ConnState::Fail;
    switch (result.failureReason) {
        case GrblIdentifyFailureReason::PermissionDenied:
            m_conn.failureText = text(tr("Permission denied opening this port. Grant access to this serial "
                                         "device and try again."));
            break;
        case GrblIdentifyFailureReason::Busy:
            m_conn.failureText = text(tr("This port is already in use by another program or session."));
            break;
        case GrblIdentifyFailureReason::NotFound:
            m_conn.failureText = text(tr("This device is no longer available. It may have been disconnected."));
            break;
        case GrblIdentifyFailureReason::Disconnected:
            m_conn.failureText = text(tr("The connection was lost while identifying the controller."));
            break;
        case GrblIdentifyFailureReason::Timeout:
        case GrblIdentifyFailureReason::Unknown:
            m_conn.failureText = text(tr("No response from a GRBL controller on this port at %1 baud.")
                                          .arg(qstr(m_conn.baud)));
            break;
    }
    if (!result.failureDetail.isEmpty())
        m_conn.failureText += text(QStringLiteral(" ") + result.failureDetail);
    refresh();
}

// ------------------------------------------------------------------- callbacks

void MachineEditScreen::evSelectTab(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int tab = arguments[0].Get<int>(-1);
    if (tab < 0 || tab >= int(m_tabs.size()))
        return;
    m_tab = tab;
    refresh();
}

void MachineEditScreen::evSave(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    save();
}

void MachineEditScreen::evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!isDirty()) {
        emit closeRequested();
        return;
    }

    // "Discard": back to the machine as it is stored, without closing -- the
    // user asked to drop the edits, not to leave.
    const ConnState state = m_conn.state;
    const String firmware = m_conn.firmware;
    const String buildInfo = m_conn.buildInfo;
    const String failureText = m_conn.failureText;
    loadFromProfile();
    // What an identification attempt found out is not an edit, so it survives.
    m_conn.state = state;
    m_conn.firmware = firmware;
    m_conn.buildInfo = buildInfo;
    m_conn.failureText = failureText;
    refresh();
}

void MachineEditScreen::evIdentify(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    startIdentify();
}

void MachineEditScreen::evNextPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_conn.portOpen = !m_conn.portOpen;
    m_conn.baudOpen = false;
    refresh();
}

void MachineEditScreen::evNextBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_conn.baudOpen = !m_conn.baudOpen;
    m_conn.portOpen = false;
    refresh();
}

void MachineEditScreen::evPickPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_conn.ports.size()))
        return;
    const auto& opt = m_conn.ports[std::size_t(index)];
    if (opt.disabled)
        return;
    m_conn.portOpen = false;
    m_conn.setPort(opt.value);
    refresh();
}

void MachineEditScreen::evPickBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_conn.bauds.size()))
        return;
    const auto& opt = m_conn.bauds[std::size_t(index)];
    m_conn.baudOpen = false;
    m_conn.setBaud(opt.value);
    refresh();
}

void MachineEditScreen::evCloseCombos(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_conn.portOpen && !m_conn.baudOpen && !m_model.open)
        return;
    m_conn.portOpen = false;
    m_conn.baudOpen = false;
    m_model.open = false;
    refresh();
}

void MachineEditScreen::evToggleModelPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_model.open = !m_model.open;
    refresh();
}

void MachineEditScreen::evPickModel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_model.options.size()))
        return;
    m_model.selectedId = qstr(m_model.options[std::size_t(index)].value).toULongLong();
    m_model.open = false;
    m_model.rebuild(MachineModelStore::instance().models());
    refresh();
}

void MachineEditScreen::evSetOrigin(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_ws.corners.size()))
        return;
    m_ws.origin = m_ws.corners[std::size_t(index)].id;
    refresh();
}

void MachineEditScreen::evRefreshFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    // The button is disabled unless canWriteFirmwareLive() anyway (see
    // read_disabled); the guard here is only so a stale click already in
    // flight when the connection drops is a no-op, not a bad `$$`.
    if (canWriteFirmwareLive())
        startFirmwareReadLive();
}

void MachineEditScreen::evFwToggleConnect(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_controller)
        return;
    const bool isThisProfile = m_controller->profile().id == m_profile.id;
    const bool connected = isThisProfile && m_controller->connectionState() != ConnectionState::Disconnected;
    if (connected) {
        emit requestDisconnect();
    } else {
        // Mirrors the Manage Machines list's own two-step "Set Active" then
        // "Connect": this button just does both in one click when editing a
        // machine that is not the active one yet.
        if (!isThisProfile)
            emit requestSetActive(m_profile.id);
        emit requestConnect();
    }
    refresh();
}

// ------------------------------------------------------------ Firmware write

bool MachineEditScreen::canWriteFirmwareLive() const
{
    if (!m_controller || m_controller->profile().id != m_profile.id)
        return false;
    if (m_controller->connectionState() != ConnectionState::Ready)
        return false;
    const JobLifecycleState state = m_controller->lifecycleState();
    const bool jobInFlight = state == JobLifecycleState::Running || state == JobLifecycleState::Paused
        || state == JobLifecycleState::Queued || state == JobLifecycleState::Planning
        || state == JobLifecycleState::Compiling;
    return !jobInFlight;
}

void MachineEditScreen::persistFirmwareSnapshot()
{
    // Reads the STORED profile rather than reusing m_profile: every other
    // tab's edits (name, workspace, laser, connection) live in their own
    // models until Save Changes calls applyToProfile(), so m_profile itself
    // still matches what is on disk -- but going through the store again is
    // what keeps that true even if that stops being the case later.
    const MachineProfile* stored = MachineStore::instance().profileById(m_profile.id);
    if (!stored)
        return;
    MachineProfile updated = *stored;
    updated.firmwareValues = m_fwSettings.eepromHash();
    updated.firmwareBackup = m_fwSettings.backupHash();
    updated.firmwareTextValues = m_fwSettings.eepromTextHash();
    updated.firmwareTextBackup = m_fwSettings.backupTextHash();
    MachineStore::instance().updateProfile(updated);
    m_profile.firmwareValues = updated.firmwareValues;
    m_profile.firmwareBackup = updated.firmwareBackup;
    m_profile.firmwareTextValues = updated.firmwareTextValues;
    m_profile.firmwareTextBackup = updated.firmwareTextBackup;
    // Keep the active controller's in-memory profile in sync without dropping
    // the connection, so Preview immediately reflects newly read or written
    // firmware parameters ($110/$111/$120/$121/$11/...) for this machine.
    if (m_controller && m_controller->profile().id == m_profile.id) {
        m_controller->updateFirmwareSnapshot(updated.firmwareValues, updated.firmwareBackup,
                                             updated.firmwareTextValues, updated.firmwareTextBackup);
    }
}

int MachineEditScreen::fwRowCodeAt(int index) const
{
    if (index < 0 || index >= int(m_fwSettings.rows.size()))
        return -1;
    const auto& row = m_fwSettings.rows[std::size_t(index)];
    return row.isHeader ? -1 : row.settingCode;
}

void MachineEditScreen::beginFirmwareWrite()
{
    m_fwSettings.confirming = false;
    if (!canWriteFirmwareLive()) {
        refresh();
        return;
    }
    m_fwWriteQueue = m_fwSettings.modifiedCodes();
    if (m_fwWriteQueue.empty()) {
        refresh();
        return;
    }
    m_fwSettings.writing = true;
    for (int code : m_fwWriteQueue)
        m_fwSettings.status[code] = FirmwareWriteState::Pending;
    refresh();
    sendNextFirmwareWrite();
}

void MachineEditScreen::sendNextFirmwareWrite()
{
    if (m_fwWriteQueue.empty()) {
        m_fwSettings.writing = false;
        m_fwSettings.note = text(tr("Wrote the changed settings to EEPROM."));
        persistFirmwareSnapshot();
        refresh();
        return;
    }

    const int code = m_fwWriteQueue.front();
    m_fwWriteQueue.erase(m_fwWriteQueue.begin());
    m_fwPendingCode = code;

    const auto it = m_fwSettings.values.find(code);
    const QString command =
        QStringLiteral("$%1=%2").arg(code).arg(it != m_fwSettings.values.end() ? qstr(it->second) : QString());
    if (!m_controller || !m_controller->sendConsoleCommand(command)) {
        resolveFirmwarePending(false, tr("Command was not sent: controller is unavailable or busy."));
        return;
    }
    m_fwWriteTimeoutTimer.start(3000);
}

void MachineEditScreen::resolveFirmwarePending(bool ok, const QString& message)
{
    if (m_fwPendingCode < 0)
        return;
    m_fwWriteTimeoutTimer.stop();
    const int code = m_fwPendingCode;
    m_fwPendingCode = -1;
    m_fwSettings.resolveWrite(code, ok, text(message));
    persistFirmwareSnapshot();
    refresh();
    sendNextFirmwareWrite();
}

void MachineEditScreen::onFirmwareConsoleMessage(DeviceConsoleMessageKind kind, QString message)
{
    if (kind != DeviceConsoleMessageKind::Response && kind != DeviceConsoleMessageKind::Error)
        return;
    const QString trimmed = message.trimmed();

    if (m_fwReadingLive) {
        // `$$`'s reply is a run of "$n=v" lines, same shape GrblSession's own
        // GrblLineKind::Setting parses, closed by one "ok" -- see
        // GrblStatusParser if this ever needs to recognise more than that.
        static const QRegularExpression settingLine(QStringLiteral("^\\$(\\d+)=(.*)$"));
        const QRegularExpressionMatch match = settingLine.match(trimmed);
        if (match.hasMatch()) {
            const int code = match.captured(1).toInt();
            const QString valueText = match.captured(2);
            bool ok = false;
            const double value = valueText.toDouble(&ok);
            m_fwReadTextBuffer.insert(code, valueText);
            if (ok)
                m_fwReadBuffer.insert(code, value);
            return;
        }
        if (trimmed.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0)
            finishFirmwareReadLive(true);
        else if (trimmed.startsWith(QStringLiteral("error"), Qt::CaseInsensitive))
            finishFirmwareReadLive(false);
        // Anything else (a status report, welcome text, ...) is chatter the
        // live session produces on its own and is not part of this reply.
        return;
    }

    if (m_fwPendingCode < 0)
        return;
    // "ok"/"error:N" is flow control for whatever line is outstanding and
    // nothing else -- a status report (`<Idle|...>`) arrives through the
    // same signal and must NOT be mistaken for our reply. See GrblSession's
    // own HandshakeStage comment for what assuming otherwise cost there.
    if (trimmed.compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0)
        resolveFirmwarePending(true, QString());
    else if (trimmed.startsWith(QStringLiteral("error"), Qt::CaseInsensitive))
        resolveFirmwarePending(false, trimmed);
}

void MachineEditScreen::onFirmwareWriteTimeout()
{
    resolveFirmwarePending(false, tr("No reply from the controller."));
}

void MachineEditScreen::startFirmwareReadLive()
{
    if (m_fwReadingLive)
        return;
    m_fwReadBuffer.clear();
    m_fwReadTextBuffer.clear();
    m_fwReadingLive = true;
    m_fwSettings.reading = true;
    m_fwSettings.note.clear();
    refresh();

    if (!m_controller || !m_controller->sendConsoleCommand(QStringLiteral("$$"))) {
        finishFirmwareReadLive(false);
        return;
    }
    m_fwReadTimeoutTimer.start(5000);
}

void MachineEditScreen::finishFirmwareReadLive(bool ok)
{
    if (!m_fwReadingLive)
        return;
    m_fwReadTimeoutTimer.stop();
    m_fwReadingLive = false;
    m_fwSettings.reading = false;
    if (ok && !m_fwReadTextBuffer.isEmpty()) {
        m_fwSettings.applyReadResult(m_fwReadBuffer, m_fwReadTextBuffer);
        m_fwSettings.note = text(tr("Read %1 settings from the controller.").arg(m_fwReadTextBuffer.size()));
        persistFirmwareSnapshot();
    } else {
        m_fwSettings.note = text(tr("Could not read settings from the controller."));
    }
    m_fwReadBuffer.clear();
    m_fwReadTextBuffer.clear();
    refresh();
}

void MachineEditScreen::onFirmwareReadTimeout()
{
    finishFirmwareReadLive(false);
}

void MachineEditScreen::importFirmwareFile()
{
    const QString path = QFileDialog::getOpenFileName(nullptr, tr("Import Firmware Settings"), QString(),
        tr("Text Files (*.txt *.nc *.gcode);;All Files (*)"));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        m_fwSettings.note = text(tr("Could not open \"%1\".").arg(QFileInfo(path).fileName()));
        refresh();
        return;
    }

    // "$n=value", same shape LaserGRBL/the console accept -- one setting per
    // line, a trailing comment or blank line ignored.
    static const QRegularExpression lineRe(QStringLiteral("^\\$(\\d+)\\s*=\\s*(.*?)\\s*$"));
    int imported = 0;
    QTextStream stream(&file);
    while (!stream.atEnd()) {
        const QString line = stream.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char(';')))
            continue;
        const QRegularExpressionMatch match = lineRe.match(line);
        if (!match.hasMatch())
            continue;
        const int code = match.captured(1).toInt();
        if (!grblSettingByCode(code))
            continue;
        m_fwSettings.values[code] = text(match.captured(2));
        m_fwSettings.status.erase(code);
        m_fwSettings.errors.erase(code);
        ++imported;
    }

    m_fwSettings.note = imported > 0
        ? text(tr("Imported %1 value(s) from \"%2\". Review and write.")
                   .arg(imported)
                   .arg(QFileInfo(path).fileName()))
        : text(tr("No \"$n=value\" lines found in \"%1\".").arg(QFileInfo(path).fileName()));
    refresh();
}

void MachineEditScreen::exportFirmwareFile()
{
    const QString path = QFileDialog::getSaveFileName(
        nullptr, tr("Export Firmware Settings"), QStringLiteral("grbl-settings.txt"),
        tr("Text Files (*.txt);;All Files (*)"));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        m_fwSettings.note = text(tr("Could not write \"%1\".").arg(QFileInfo(path).fileName()));
        refresh();
        return;
    }

    QTextStream stream(&file);
    int count = 0;
    for (const GrblSettingDef& def : grblSettingsCatalog()) {
        const auto it = m_fwSettings.values.find(def.code);
        if (it == m_fwSettings.values.end())
            continue;
        stream << '$' << def.code << '=' << qstr(it->second) << '\n';
        ++count;
    }

    m_fwSettings.note =
        text(tr("Exported %1 setting(s) to \"%2\".").arg(count).arg(QFileInfo(path).fileName()));
    refresh();
}

// --------------------------------------------------------- Firmware callbacks

void MachineEditScreen::evFwSetValue(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int code = fwRowCodeAt(arguments[0].Get<int>(-1));
    if (code < 0)
        return;
    m_fwSettings.setValueText(code, event.GetParameter<Rml::String>("value", Rml::String()));
}

void MachineEditScreen::evFwToggleBool(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int code = fwRowCodeAt(arguments[0].Get<int>(-1));
    if (code < 0)
        return;
    m_fwSettings.setBoolValue(code, event.GetParameter<bool>("data-binding-override-value", false));
}

void MachineEditScreen::evFwFlipBitX(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int code = fwRowCodeAt(arguments[0].Get<int>(-1));
    if (code >= 0)
        m_fwSettings.flipMaskBit(code, 0);
}

void MachineEditScreen::evFwFlipBitY(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int code = fwRowCodeAt(arguments[0].Get<int>(-1));
    if (code >= 0)
        m_fwSettings.flipMaskBit(code, 1);
}

void MachineEditScreen::evFwFlipBitZ(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int code = fwRowCodeAt(arguments[0].Get<int>(-1));
    if (code >= 0)
        m_fwSettings.flipMaskBit(code, 2);
}

void MachineEditScreen::evFwRevert(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int code = fwRowCodeAt(arguments[0].Get<int>(-1));
    if (code >= 0)
        m_fwSettings.revert(code);
}

void MachineEditScreen::evFwSetGroup(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_fwSettings.chips.size()))
        return;
    m_fwSettings.setGroup(m_fwSettings.chips[std::size_t(index)].id);
}

void MachineEditScreen::evFwDiscard(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_fwSettings.discard();
}

void MachineEditScreen::evFwAskWrite(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_fwSettings.writeDisabled)
        return;
    m_fwSettings.confirming = true;
    refresh();
}

void MachineEditScreen::evFwCancelWrite(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_fwSettings.confirming = false;
    refresh();
}

void MachineEditScreen::evFwDoWrite(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    beginFirmwareWrite();
}

void MachineEditScreen::evFwImport(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    importFirmwareFile();
}

void MachineEditScreen::evFwExport(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    exportFirmwareFile();
}
