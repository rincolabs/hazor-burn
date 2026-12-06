#include "ui/machine/rml/MachineWizardScreen.hpp"

#include "controller/backends/grbl/GrblDialect.hpp"
#include "machine/profile/MachineStore.hpp"
#include "presets/MachineModelStore.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Variant.h>

#include <QStringList>

#include <algorithm>

using machineui::ConnState;
using machineui::DeviceRow;
using machineui::PendingRow;
using machineui::StepRow;
using machineui::String;
using machineui::SummaryGroup;
using machineui::SummaryRow;

namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

QString qstr(const String& value)
{
    return QString::fromUtf8(value.c_str());
}

// Same presets the old manual step offered: $23's grbl 1.1 default first, then
// the classic pre-1.1 rates.
const QStringList& baudPresets()
{
    static const QStringList presets = {"115200", "9600", "57600", "38400", "19200", "4800"};
    return presets;
}

QString makerText(const DiscoveredPort& port)
{
    if (!port.manufacturer.isEmpty())
        return port.manufacturer;
    return port.description.isEmpty() ? MachineWizardScreen::tr("Unknown vendor") : port.description;
}

} // namespace

MachineWizardScreen::MachineWizardScreen(QObject* parent) : RmlUiScreen(parent)
{
    resetForm();

    // Keeps DeviceDiscovery's hotplug polling alive for as long as the wizard
    // is open, independent of whether a scan is running right now.
    DeviceDiscovery::instance().subscribe();

    MachineDiscovery& discovery = MachineDiscovery::instance();
    connect(&discovery, &MachineDiscovery::scanStarted, this, &MachineWizardScreen::onScanStarted);
    connect(&discovery, &MachineDiscovery::scanFinished, this, &MachineWizardScreen::onScanFinished);
    connect(&discovery, &MachineDiscovery::probing, this, &MachineWizardScreen::onProbing);
    connect(&discovery, &MachineDiscovery::machineFound, this, [this](const DiscoveredMachine&) {
        rebuildCandidates();
        refresh();
    });
    connect(&discovery, &MachineDiscovery::machineLost, this, [this](const QString&) {
        rebuildCandidates();
        refresh();
    });
    connect(&discovery, &MachineDiscovery::portRejected, this, &MachineWizardScreen::onPortRejected);

    connect(&m_identifier, &GrblIdentifier::succeeded, this, &MachineWizardScreen::onIdentifySucceeded);
    connect(&m_identifier, &GrblIdentifier::failed, this, &MachineWizardScreen::onIdentifyFailed);

    m_scanning = discovery.isScanning();
    rebuildCandidates();
    rebuild();
}

void MachineWizardScreen::resetForm()
{
    m_name.clear();
    m_model = machineui::ModelPickerModel();
    m_model.rebuild(MachineModelStore::instance().models());
    m_ws = machineui::WorkspaceModel();
    m_laser = machineui::LaserModel();
    m_conn = machineui::ConnectionModel();
    m_conn.heading = "Manual connection";
    m_conn.baud = text(baudPresets().first());

    // Any edit in a shared panel can move this screen's own state (what the
    // footer says, whether Continue is allowed, what the summary shows), so
    // they all come back through one rebuild.
    m_ws.onEdited = [this]() { refresh(); };
    m_laser.onEdited = [this]() { refresh(); };
    m_conn.onEdited = [this]() { refresh(); };
}

MachineWizardScreen::~MachineWizardScreen()
{
    // Whatever was already found stays cached for the next time the wizard is
    // opened; only Refresh Devices rescans from scratch.
    MachineDiscovery::instance().cancel();
    DeviceDiscovery::instance().unsubscribe();
}

void MachineWizardScreen::setReassociateProfile(const MachineProfile& profile)
{
    m_reassociate = true;
    m_profile = profile;
    m_name = text(profile.name);
    m_model.loadFromProfile(profile, MachineModelStore::instance().models());
    m_ws.user = profile.user;
    m_ws.loadFromHardware(profile.hardware);
    m_ws.confirmed = true; // an existing profile's dimensions were confirmed once already
    m_laser.loadFromSettings(profile.controllerSettings);
    m_conn.loadFromProfile(profile);
    rebuild();
}

QString MachineWizardScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/machine/wizard.rml");
}

QString MachineWizardScreen::modelName() const
{
    return QStringLiteral("add_machine");
}

QString MachineWizardScreen::windowTitle() const
{
    return m_reassociate ? tr("Reassociate Controller") : tr("Add Machine");
}

QSize MachineWizardScreen::preferredSize() const
{
    return QSize(1020, 650);
}

void MachineWizardScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    machineui::registerFormTypes(constructor);

    if (auto handle = constructor.RegisterStruct<StepRow>()) {
        handle.RegisterMember("n", &StepRow::n);
        handle.RegisterMember("label", &StepRow::label);
        handle.RegisterMember("sub", &StepRow::sub);
        handle.RegisterMember("current", &StepRow::current);
        handle.RegisterMember("done", &StepRow::done);
        handle.RegisterMember("locked", &StepRow::locked);
    }
    constructor.RegisterArray<Rml::Vector<StepRow>>();

    if (auto handle = constructor.RegisterStruct<DeviceRow>()) {
        handle.RegisterMember("title", &DeviceRow::title);
        handle.RegisterMember("sub", &DeviceRow::sub);
        handle.RegisterMember("badge", &DeviceRow::badge);
        handle.RegisterMember("badge_cls", &DeviceRow::badgeCls);
        handle.RegisterMember("detail", &DeviceRow::detail);
        handle.RegisterMember("detail_cls", &DeviceRow::detailCls);
        handle.RegisterMember("selected", &DeviceRow::selected);
        handle.RegisterMember("locked", &DeviceRow::locked);
        handle.RegisterMember("show_detail", &DeviceRow::showDetail);
    }
    constructor.RegisterArray<Rml::Vector<DeviceRow>>();

    if (auto handle = constructor.RegisterStruct<SummaryRow>()) {
        handle.RegisterMember("k", &SummaryRow::k);
        handle.RegisterMember("v", &SummaryRow::v);
    }
    constructor.RegisterArray<Rml::Vector<SummaryRow>>();

    if (auto handle = constructor.RegisterStruct<SummaryGroup>()) {
        handle.RegisterMember("title", &SummaryGroup::title);
        handle.RegisterMember("mr", &SummaryGroup::mr);
        handle.RegisterMember("rows", &SummaryGroup::rows);
    }
    constructor.RegisterArray<Rml::Vector<SummaryGroup>>();

    if (auto handle = constructor.RegisterStruct<PendingRow>()) {
        handle.RegisterMember("text", &PendingRow::text);
    }
    constructor.RegisterArray<Rml::Vector<PendingRow>>();

    constructor.Bind("header_title", &m_headerTitle);
    constructor.Bind("step_counter", &m_stepCounter);
    constructor.Bind("steps", &m_steps);
    constructor.Bind("is_step1", &m_isStep1);
    constructor.Bind("is_step2", &m_isStep2);
    constructor.Bind("is_step3", &m_isStep3);
    constructor.Bind("is_step4", &m_isStep4);
    constructor.Bind("scanning", &m_scanning);
    constructor.Bind("scan_label", &m_scanLabel);
    constructor.Bind("devices", &m_devices);
    constructor.Bind("show_empty", &m_showEmpty);
    constructor.Bind("manual_open", &m_manualOpen);
    constructor.Bind("manual_prompt", &m_manualPrompt);
    constructor.Bind("manual_btn_cls", &m_manualButtonCls);
    constructor.Bind("fw_name", &m_firmwareName);
    constructor.Bind("gen_name", &m_savedName);
    constructor.Bind("name", &m_name);
    constructor.Bind("name_input_cls", &m_nameInputCls);
    constructor.Bind("summary", &m_summary);
    constructor.Bind("pending", &m_pending);
    constructor.Bind("has_pending", &m_hasPending);
    constructor.Bind("show_fw", &m_showFirmware);
    constructor.Bind("fw_toggle_label", &m_firmwareToggleLabel);
    constructor.Bind("saved", &m_saved);
    constructor.Bind("footer_note", &m_footerNote);
    constructor.Bind("continue_label", &m_continueLabel);
    constructor.Bind("cancel_label", &m_cancelLabel);
    constructor.Bind("continue_disabled", &m_continueDisabled);
    constructor.Bind("back_disabled", &m_backDisabled);
    constructor.Bind("model", &m_model);
    constructor.Bind("ws", &m_ws);
    constructor.Bind("laser", &m_laser);
    constructor.Bind("conn", &m_conn);
    constructor.Bind("fw", &m_fw);

    constructor.BindEventCallback("refresh", &MachineWizardScreen::evRefresh, this);
    constructor.BindEventCallback("pick", &MachineWizardScreen::evPick, this);
    constructor.BindEventCallback("toggle_manual", &MachineWizardScreen::evToggleManual, this);
    constructor.BindEventCallback("identify", &MachineWizardScreen::evIdentify, this);
    constructor.BindEventCallback("next_port", &MachineWizardScreen::evNextPort, this);
    constructor.BindEventCallback("next_baud", &MachineWizardScreen::evNextBaud, this);
    constructor.BindEventCallback("pick_port", &MachineWizardScreen::evPickPort, this);
    constructor.BindEventCallback("pick_baud", &MachineWizardScreen::evPickBaud, this);
    constructor.BindEventCallback("close_combos", &MachineWizardScreen::evCloseCombos, this);
    constructor.BindEventCallback("toggle_model_picker", &MachineWizardScreen::evToggleModelPicker, this);
    constructor.BindEventCallback("pick_model", &MachineWizardScreen::evPickModel, this);
    constructor.BindEventCallback("go_step", &MachineWizardScreen::evGoStep, this);
    constructor.BindEventCallback("go_next", &MachineWizardScreen::evGoNext, this);
    constructor.BindEventCallback("go_back", &MachineWizardScreen::evGoBack, this);
    constructor.BindEventCallback("cancel", &MachineWizardScreen::evCancel, this);
    constructor.BindEventCallback("toggle_fw", &MachineWizardScreen::evToggleFirmware, this);
    constructor.BindEventCallback("set_origin", &MachineWizardScreen::evSetOrigin, this);
    constructor.BindEventCallback("refresh_firmware", &MachineWizardScreen::evRefreshFirmware, this);
}

void MachineWizardScreen::documentLoaded(Rml::ElementDocument*)
{
    // First visit, or a previous one that found nothing: look now. A wizard
    // opened again while results are still cached just shows them.
    MachineDiscovery& discovery = MachineDiscovery::instance();
    if (!discovery.isScanning() && discovery.machines().empty())
        discovery.start();
    else
        refresh();
}

// ------------------------------------------------------------------ discovery

void MachineWizardScreen::onScanStarted()
{
    m_scanning = true;
    m_probingLocation.clear();
    m_rejections.clear();
    rebuildCandidates();
    refresh();
}

void MachineWizardScreen::onScanFinished()
{
    m_scanning = false;
    m_probingLocation.clear();
    rebuildCandidates();
    // Nothing answered: the manual connection is the only way forward, so it
    // opens itself rather than hiding behind a button.
    if (m_candidates.empty())
        m_manualOpen = true;
    if (m_conn.port.empty()) {
        const auto& ports = DeviceDiscovery::instance().ports();
        if (!ports.empty())
            m_conn.port = text(ports.front().systemLocation);
    }
    refresh();
}

void MachineWizardScreen::onProbing(const QString& location)
{
    m_probingLocation = location;
    m_scanning = true;
    refresh();
}

void MachineWizardScreen::onPortRejected(const QString& location, GrblIdentifyFailureReason reason,
                                         const QString& detail)
{
    // Most rejections are just "not a GRBL controller" -- expected noise from
    // the rest of the system's serial ports. Only the ones the user can do
    // something about become a card.
    if (reason != GrblIdentifyFailureReason::PermissionDenied && reason != GrblIdentifyFailureReason::Busy)
        return;

    const QString reasonText = reason == GrblIdentifyFailureReason::PermissionDenied
#ifdef Q_OS_WIN
        ? tr("Hazor Burn could not open this port. Close any other program using it or check device access "
             "and press Refresh Devices.")
#else
        ? tr("Hazor Burn may not open this port. Grant access to this serial device (for example by "
             "adding your user to the right group) and press Refresh Devices.")
#endif
        : tr("Port is in use by another program. Close it and press Refresh Devices.");
    m_rejections.insert(location, detail.isEmpty() ? reasonText : reasonText + QStringLiteral(" (") + detail + QLatin1Char(')'));
    rebuildCandidates();
    refresh();
}

void MachineWizardScreen::rebuildCandidates()
{
    m_candidates.clear();

    if (m_manual)
        m_candidates.push_back(*m_manual);

    for (const DiscoveredMachine& machine : MachineDiscovery::instance().machines()) {
        if (m_manual && m_manual->location == machine.port.systemLocation)
            continue; // the manual entry already stands for this port
        Candidate candidate;
        candidate.location = machine.port.systemLocation;
        candidate.firmwareName = machine.firmware.name.isEmpty()
            ? tr("GRBL controller")
            : (machine.firmware.version.isEmpty()
                   ? machine.firmware.name
                   : machine.firmware.name + QLatin1Char(' ') + machine.firmware.version);
        candidate.maker = makerText(machine.port);
        candidate.build = machine.firmware.buildInfo.isEmpty()
            ? tr("Controller recognized over a real GRBL handshake.")
            : machine.firmware.buildInfo;
        candidate.baudRate = machine.baudRate;
        candidate.usable = true;
        candidate.laserEvidence = machine.recognition == MachineRecognition::LaserMachine;
        candidate.firmware = machine.firmware;
        candidate.settings = machine.settings;
        candidate.rawSettings = machine.rawSettings;
        candidate.port = machine.port;
        m_candidates.push_back(candidate);
    }

    for (auto it = m_rejections.constBegin(); it != m_rejections.constEnd(); ++it) {
        Candidate candidate;
        candidate.location = it.key();
        candidate.firmwareName = tr("Unknown device");
        candidate.build = it.value();
        candidate.usable = false;
        for (const DiscoveredPort& port : DeviceDiscovery::instance().ports()) {
            if (port.systemLocation != it.key())
                continue;
            candidate.port = port;
            candidate.maker = makerText(port);
            break;
        }
        m_candidates.push_back(candidate);
    }

    m_selected = -1;
    for (std::size_t i = 0; i < m_candidates.size(); ++i) {
        if (m_candidates[i].location == m_selectedLocation && m_candidates[i].usable)
            m_selected = int(i);
    }
}

const MachineWizardScreen::Candidate* MachineWizardScreen::selectedCandidate() const
{
    if (m_selected < 0 || m_selected >= int(m_candidates.size()))
        return nullptr;
    return &m_candidates[std::size_t(m_selected)];
}

void MachineWizardScreen::selectCandidate(int index)
{
    if (index < 0 || index >= int(m_candidates.size()))
        return;
    const Candidate candidate = m_candidates[std::size_t(index)];
    if (!candidate.usable)
        return;

    m_selectedLocation = candidate.location;
    m_selected = index;
    // Trading one machine for another invalidates every step after this one:
    // the dimensions and the power range belonged to the old controller.
    m_maxStep = 1;

    m_conn.port = text(candidate.location);
    if (candidate.baudRate > 0)
        m_conn.baud = text(QString::number(candidate.baudRate));
    m_conn.firmware = text(candidate.firmwareName);
    m_conn.buildInfo = text(candidate.firmware.buildInfo);
    m_conn.state = ConnState::Ok;

    m_laser.loadFromSettings(candidate.settings);
    m_fw.rebuild(candidate.rawSettings);

    // Reassociating keeps the physical profile it was opened with: only the
    // controller underneath it is being replaced.
    if (!m_reassociate) {
        m_ws.loadFromSettings(candidate.settings);
        if (!candidate.firmwareName.isEmpty())
            m_name = text(tr("%1 Laser").arg(candidate.firmwareName));
    }
}

// ------------------------------------------------------- manual identification

void MachineWizardScreen::startManualIdentify()
{
    const QString port = normalizeSerialPortLocation(qstr(m_conn.port));
    const int baud = m_conn.baudRate();
    if (port.isEmpty() || baud <= 0)
        return;

    // One owner of a port at a time: a scan in flight would be probing ports
    // of its own, including possibly this one.
    MachineDiscovery::instance().cancel();
    m_conn.state = ConnState::Busy;
    m_conn.failureText.clear();
    refresh();
    m_identifier.start(port, {baud});
}

void MachineWizardScreen::onIdentifySucceeded(GrblIdentifyResult result)
{
    Candidate candidate;
    candidate.location = normalizeSerialPortLocation(qstr(m_conn.port));
    candidate.firmwareName = result.firmware.name.isEmpty()
        ? tr("GRBL controller")
        : (result.firmware.version.isEmpty()
               ? result.firmware.name
               : result.firmware.name + QLatin1Char(' ') + result.firmware.version);
    candidate.maker = tr("Manual connection");
    candidate.build = result.firmware.buildInfo.isEmpty()
        ? tr("Controller recognized over a real GRBL handshake.")
        : result.firmware.buildInfo;
    candidate.baudRate = result.baudRate;
    candidate.usable = true;
    candidate.laserEvidence = result.settings.laserMode.value.value_or(false);
    candidate.firmware = result.firmware;
    candidate.settings = result.settings;
    candidate.rawSettings = result.rawSettings;
    for (const DiscoveredPort& port : DeviceDiscovery::instance().ports()) {
        if (port.systemLocation != candidate.location)
            continue;
        candidate.port = port;
        break;
    }
    candidate.port.systemLocation = candidate.location;

    m_manual = candidate;
    m_rejections.remove(candidate.location);
    m_selectedLocation = candidate.location;
    rebuildCandidates();
    // rebuildCandidates() resolved the selection by location; re-picking it is
    // what copies the controller's values into the panels.
    if (m_selected >= 0)
        selectCandidate(m_selected);
    m_conn.state = ConnState::Ok;
    refresh();
}

void MachineWizardScreen::onIdentifyFailed(GrblIdentifyResult result)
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

// ---------------------------------------------------------------------- model

bool MachineWizardScreen::canContinue() const
{
    if (m_saved)
        return false;
    switch (m_step) {
        case 1: return selectedCandidate() != nullptr;
        case 2: return m_ws.confirmed && m_ws.widthMm() > 0.0 && m_ws.heightMm() > 0.0;
        case 3: return m_laser.maxDetected || m_laser.maxPower() > 0.0;
        case 4: return !qstr(m_name).trimmed().isEmpty() && m_model.selectedId != kInvalidMachineModelId;
        default: return false;
    }
}

void MachineWizardScreen::rebuild()
{
    const Candidate* selected = selectedCandidate();

    m_headerTitle = text(windowTitle());
    m_stepCounter = text(tr("Step %1 of 4").arg(m_step));
    m_isStep1 = m_step == 1;
    m_isStep2 = m_step == 2;
    m_isStep3 = m_step == 3;
    m_isStep4 = m_step == 4;

    // ---------- step column
    const QString shortPort = selected
        ? normalizeSerialPortLocation(selected->location).remove(QStringLiteral("/dev/"))
        : QString();
    const String subs[4] = {
        selected ? text(selected->firmwareName) + " \xC2\xB7 " + text(shortPort)
                 : text(tr("Find and identify")),
        m_maxStep > 1 ? m_ws.w + " \xC3\x97 " + m_ws.h + " mm" : text(tr("Area and origin")),
        m_maxStep > 2 ? (m_laser.max.empty() ? String("?") : m_laser.max) + text(tr(" S max"))
                      : text(tr("Power and mode")),
        m_saved ? text(tr("Saved")) : text(tr("Review")),
    };
    const String labels[4] = {text(tr("Connect")), text(tr("Workspace")), text(tr("Laser")),
                              text(tr("Name & Save"))};
    m_steps.clear();
    for (int i = 0; i < 4; ++i) {
        const int n = i + 1;
        StepRow row;
        row.n = std::to_string(n);
        row.label = labels[i];
        row.sub = subs[i];
        row.current = n == m_step;
        row.done = !row.current && (n < m_maxStep || n < m_step || m_saved);
        row.locked = n > m_maxStep || m_saved;
        m_steps.push_back(row);
    }

    // ---------- step 1
    m_devices.clear();
    for (std::size_t i = 0; i < m_candidates.size(); ++i) {
        const Candidate& candidate = m_candidates[i];
        const bool isSelected = int(i) == m_selected;
        DeviceRow row;
        row.title = text(candidate.firmwareName);
        row.sub = candidate.baudRate > 0
            ? text(tr("%1 \xC2\xB7 %2 baud \xC2\xB7 %3").arg(candidate.location)
                       .arg(candidate.baudRate).arg(candidate.maker))
            : text(tr("%1 \xC2\xB7 %2").arg(candidate.location, candidate.maker));
        if (!candidate.usable) {
            row.badge = text(tr("Unavailable"));
            row.badgeCls = "hz-badge err";
        } else if (candidate.laserEvidence) {
            row.badge = text(tr("Laser Detected"));
            row.badgeCls = "hz-badge ok";
        } else {
            row.badge = text(tr("No Laser Evidence"));
            row.badgeCls = "hz-badge warn";
        }
        row.selected = isSelected;
        row.locked = !candidate.usable;
        row.showDetail = isSelected || !candidate.usable;
        row.detail = text(candidate.build);
        row.detailCls = candidate.usable ? "hz-card-detail" : "hz-card-detail err";
        m_devices.push_back(row);
    }

    const int found = int(m_candidates.size());
    if (m_scanning) {
        m_scanLabel = m_probingLocation.isEmpty()
            ? text(tr("Scanning serial ports\xE2\x80\xA6"))
            : text(tr("Checking %1\xE2\x80\xA6").arg(m_probingLocation));
    } else {
        m_scanLabel = found == 0 ? text(tr("No devices found"))
                                 : text(found == 1 ? tr("1 device found") : tr("%1 devices found").arg(found));
    }
    m_showEmpty = !m_scanning && m_candidates.empty();
    m_manualPrompt = (!m_candidates.empty() && !m_scanning) ? text(tr("Machine not listed?"))
                                                            : text(tr("Know the port already?"));
    m_manualButtonCls = m_manualOpen ? "hz-btn sm on" : "hz-btn sm";

    // ---------- steps 2 to 4
    m_ws.rebuild();
    m_laser.rebuild();
    m_conn.rebuild();
    m_fw.canRefresh = false; // the wizard reads the handshake's values, it does not re-ask
    m_fw.rebuild(selected ? selected->rawSettings : GrblSettings());

    m_firmwareName = selected ? text(selected->firmwareName) : text(tr("the controller"));
    m_nameInputCls = qstr(m_name).trimmed().isEmpty() ? "hz-input invalid" : "hz-input";
    m_savedName = m_name.empty() ? text(tr("The machine")) : m_name;

    QStringList orientation;
    if (m_ws.invX) orientation << tr("Invert X");
    if (m_ws.invY) orientation << tr("Invert Y");
    if (m_ws.swap) orientation << tr("Swap X/Y");

    m_summary.clear();
    SummaryGroup connection;
    connection.title = text(tr("Connection"));
    connection.mr = "12dp";
    connection.rows = {
        {text(tr("Controller")), selected ? text(selected->firmwareName) : String("\xE2\x80\x93")},
        {text(tr("Port")), selected ? text(selected->location) : String("\xE2\x80\x93")},
        {text(tr("Baud")), selected && selected->baudRate > 0 ? text(QString::number(selected->baudRate))
                                                              : String("\xE2\x80\x93")},
    };
    m_summary.push_back(connection);

    SummaryGroup workspace;
    workspace.title = text(tr("Workspace"));
    workspace.mr = "12dp";
    workspace.rows = {
        {text(tr("Area")), m_ws.w + " \xC3\x97 " + m_ws.h + " mm"},
        {text(tr("Origin")), m_ws.originLabel},
        {text(tr("Axes")), orientation.isEmpty() ? text(tr("Standard")) : text(orientation.join(QStringLiteral(", ")))},
    };
    m_summary.push_back(workspace);

    SummaryGroup laser;
    laser.title = text(tr("Laser"));
    laser.mr = "0dp";
    laser.rows = {
        {text(tr("Max power")), (m_laser.max.empty() ? String("?") : m_laser.max) + " S"
                                   + (m_laser.maxDetected ? String() : text(tr(" (manual)")))},
        {text(tr("Min power")), m_laser.min + " S"},
        {text(tr("Laser mode")), m_laser.mode ? text(tr("Enabled")) : text(tr("Disabled"))},
    };
    m_summary.push_back(laser);

    m_pending.clear();
    if (!m_laser.mode)
        m_pending.push_back({text(tr("Laser Mode ($32) is off. Send $32=1 from the console."))});
    if (!m_laser.maxDetected)
        m_pending.push_back({text(tr("Maximum power ($30) was entered by hand. Run a power test to confirm it."))});
    if (selected && !selected->laserEvidence)
        m_pending.push_back({text(tr("No laser evidence was found on this controller. Check that the laser is "
                                      "wired to the PWM output."))});
    m_hasPending = !m_pending.empty();

    m_firmwareToggleLabel = m_showFirmware
        ? text(tr("Hide firmware parameters"))
        : text(tr("Show firmware parameters (motion, travel, homing)"));

    // ---------- footer
    const bool allowed = canContinue();
    const QString hints[4] = {
        tr("Select a device to continue."),
        tr("Confirm the dimensions to continue."),
        tr("Enter the maximum power to continue."),
        tr("Enter a name to save."),
    };
    m_footerNote = (m_saved || allowed) ? String() : text(hints[m_step - 1]);
    m_continueLabel = m_step == 4 ? (m_saved ? text(tr("Saved")) : text(tr("Save Machine")))
                                  : text(tr("Continue"));
    m_continueDisabled = !allowed;
    m_backDisabled = m_step == 1 || m_saved;
    m_cancelLabel = m_saved ? text(tr("Add another")) : text(tr("Cancel"));
}

void MachineWizardScreen::refresh()
{
    rebuild();
    refreshModel();
}

bool MachineWizardScreen::finish()
{
    if (m_saving || m_saved)
        return false; // never persist twice from repeated clicks
    const QString name = qstr(m_name).trimmed();
    if (name.isEmpty() || m_model.selectedId == kInvalidMachineModelId)
        return false;

    m_saving = true;
    MachineProfile profile = m_profile;
    profile.name = name;

    // Every reading the handshake took, then the user's own answers on top of
    // them -- the panels know which of their values were detected and which
    // were typed, and stamp the provenance accordingly.
    if (const Candidate* selected = selectedCandidate()) {
        profile.controllerSettings = selected->settings;
        // Keep the full numeric `$$` snapshot collected during discovery so
        // the Firmware tab and offline Preview immediately have the real
        // motion parameters ($110/$111/$120/$121/$11/$12/...) even before
        // the user opens Edit Machine or connects again.
        if (!selected->rawSettings.raw.isEmpty()) {
            profile.firmwareValues = selected->rawSettings.raw;
            if (profile.firmwareBackup.isEmpty())
                profile.firmwareBackup = selected->rawSettings.raw;
        }
        if (!selected->rawSettings.rawText.isEmpty()) {
            profile.firmwareTextValues = selected->rawSettings.rawText;
            if (profile.firmwareTextBackup.isEmpty())
                profile.firmwareTextBackup = selected->rawSettings.rawText;
        }
        if (selected->baudRate > 0)
            profile.transport.baudRate = selected->baudRate;
        // Device identity comes from USB enumeration, not from the GRBL
        // protocol: capture it whenever the port is still listed.
        if (!selected->port.serialNumber.isEmpty() || !selected->port.byIdPath.isEmpty()) {
            profile.device.vendorId = selected->port.vendorId;
            profile.device.productId = selected->port.productId;
            profile.device.serialNumber = selected->port.serialNumber;
            profile.device.portPathHint = selected->port.byIdPath;
            profile.device.manufacturer = selected->port.manufacturer;
            profile.device.description = selected->port.description;
        }
    }
    m_model.applyToProfile(profile);
    m_conn.applyToProfile(profile);
    m_laser.applyToProfile(profile);
    if (!m_reassociate)
        m_ws.applyToProfile(profile);
    if (profile.backendModel.isEmpty())
        profile.backendModel = grbl11Dialect().id;

    MachineId id = profile.id;
    if (id != kInvalidMachineId)
        MachineStore::instance().updateProfile(profile);
    else
        id = MachineStore::instance().addProfile(profile);

    profile.id = id;
    m_profile = profile;
    m_saved = true;
    m_saving = false;
    emit machineSaved(id);
    refresh();
    return true;
}

// ------------------------------------------------------------------- callbacks

void MachineWizardScreen::evRefresh(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_scanning)
        return;
    m_rejections.clear();
    MachineDiscovery::instance().refresh();
}

void MachineWizardScreen::evPick(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    selectCandidate(arguments[0].Get<int>(-1));
    refresh();
}

void MachineWizardScreen::evToggleManual(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_manualOpen = !m_manualOpen;
    refresh();
}

void MachineWizardScreen::evIdentify(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    startManualIdentify();
}

void MachineWizardScreen::evNextPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_conn.portOpen = !m_conn.portOpen;
    m_conn.baudOpen = false;
    refresh();
}

void MachineWizardScreen::evNextBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_conn.baudOpen = !m_conn.baudOpen;
    m_conn.portOpen = false;
    refresh();
}

void MachineWizardScreen::evPickPort(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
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

void MachineWizardScreen::evPickBaud(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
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

void MachineWizardScreen::evCloseCombos(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_conn.portOpen && !m_conn.baudOpen && !m_model.open)
        return;
    m_conn.portOpen = false;
    m_conn.baudOpen = false;
    m_model.open = false;
    refresh();
}

void MachineWizardScreen::evToggleModelPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_model.open = !m_model.open;
    refresh();
}

void MachineWizardScreen::evPickModel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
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

void MachineWizardScreen::evGoStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int step = arguments[0].Get<int>(-1) + 1;
    if (step < 1 || step > m_maxStep || m_saved)
        return;
    m_step = step;
    refresh();
}

void MachineWizardScreen::evGoNext(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!canContinue())
        return;
    if (m_step == 4) {
        finish();
        return;
    }
    m_step += 1;
    m_maxStep = std::max(m_maxStep, m_step);
    refresh();
}

void MachineWizardScreen::evGoBack(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_step <= 1 || m_saved)
        return;
    m_step -= 1;
    refresh();
}

void MachineWizardScreen::evCancel(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_saved) {
        emit closeRequested();
        return;
    }

    // "Add another": the machine that was just saved stays saved, and the
    // wizard starts over on a blank one.
    m_reassociate = false;
    m_profile = MachineProfile();
    m_step = 1;
    m_maxStep = 1;
    m_manualOpen = false;
    m_showFirmware = false;
    m_saved = false;
    m_selectedLocation.clear();
    m_manual.reset();
    m_rejections.clear();
    resetForm();
    rebuildCandidates();
    refresh();
    MachineDiscovery::instance().refresh();
}

void MachineWizardScreen::evToggleFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_showFirmware = !m_showFirmware;
    refresh();
}

void MachineWizardScreen::evSetOrigin(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1)
        return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_ws.corners.size()))
        return;
    m_ws.origin = m_ws.corners[std::size_t(index)].id;
    refresh();
}

void MachineWizardScreen::evRefreshFirmware(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    // The wizard's firmware panel is the handshake's own reading; re-reading it
    // means identifying again, which is what the Connect step is for.
}
