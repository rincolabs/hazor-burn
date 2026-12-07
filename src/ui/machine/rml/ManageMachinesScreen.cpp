#include "ui/machine/rml/ManageMachinesScreen.hpp"

#include "geometry/Units.hpp"
#include "machine/calibration/CalibrationHelpers.hpp"
#include "machine/profile/MachineStore.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "ui/AppMessageDialog.hpp"
#include "ui/machine/rml/MachineCalibrationScreen.hpp"
#include "ui/machine/rml/MachineEditScreen.hpp"
#include "ui/machine/rml/MachineWizardScreen.hpp"
#include "ui/rmlui/RmlUiDialog.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Variant.h>

using machineui::ManageMachineRow;
using machineui::String;

namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

} // namespace

ManageMachinesScreen::ManageMachinesScreen(MachineController* controller, QObject* parent)
    : RmlUiScreen(parent)
    , m_controller(controller)
{
    rebuild();
}

QString ManageMachinesScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/machine/manage.rml");
}

QString ManageMachinesScreen::modelName() const
{
    return QStringLiteral("manage_machines");
}

QString ManageMachinesScreen::windowTitle() const
{
    return tr("Manage Machines");
}

QSize ManageMachinesScreen::preferredSize() const
{
    return QSize(680, 520);
}

void ManageMachinesScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    if (auto handle = constructor.RegisterStruct<ManageMachineRow>()) {
        handle.RegisterMember("name", &ManageMachineRow::name);
        handle.RegisterMember("detail", &ManageMachineRow::detail);
        handle.RegisterMember("badge", &ManageMachineRow::badge);
        handle.RegisterMember("badge_cls", &ManageMachineRow::badgeCls);
        handle.RegisterMember("is_active", &ManageMachineRow::isActive);
        handle.RegisterMember("is_virtual", &ManageMachineRow::isVirtual);
        handle.RegisterMember("uncalibrated", &ManageMachineRow::uncalibrated);
        handle.RegisterMember("toggle_label", &ManageMachineRow::toggleLabel);
    }
    constructor.RegisterArray<Rml::Vector<ManageMachineRow>>();

    constructor.Bind("rows", &m_rows);
    constructor.Bind("machine_count", &m_machineCount);

    constructor.BindEventCallback("add", &ManageMachinesScreen::evAdd, this);
    constructor.BindEventCallback("toggle_connection", &ManageMachinesScreen::evToggleConnection, this);
    constructor.BindEventCallback("set_active", &ManageMachinesScreen::evSetActive, this);
    constructor.BindEventCallback("edit", &ManageMachinesScreen::evEdit, this);
    constructor.BindEventCallback("calibrate", &ManageMachinesScreen::evCalibrate, this);
    constructor.BindEventCallback("reassociate", &ManageMachinesScreen::evReassociate, this);
    constructor.BindEventCallback("remove", &ManageMachinesScreen::evRemove, this);
    constructor.BindEventCallback("close_dialog", &ManageMachinesScreen::evClose, this);
}

void ManageMachinesScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
}

void ManageMachinesScreen::setActiveMachine(MachineId id, ConnectionState state)
{
    m_activeId = id;
    m_activeState = state;
    refresh();
}

void ManageMachinesScreen::refresh()
{
    rebuild();
    refreshModel();
}

void ManageMachinesScreen::rebuild()
{
    m_rows.clear();
    m_rowIds.clear();

    const auto& profiles = MachineStore::instance().profiles();
    for (const MachineProfile& profile : profiles) {
        const bool isVirtual = machine::isVirtualMachine(profile.id);
        const bool isActive = profile.id == m_activeId;

        ManageMachineRow row;
        row.name = text(profile.name);
        row.isVirtual = isVirtual;
        row.isActive = isActive;
        row.uncalibrated = machine::calibration::requiresCalibration(profile);
        row.detail = text(tr("%1  \xC2\xB7  %2 \xC3\x97 %3 mm")
            .arg(isVirtual ? tr("Simulated grblHAL") : tr("Diode Laser"))
            .arg(units::umToMm(profile.hardware.bed.widthUm), 0, 'f', 0)
            .arg(units::umToMm(profile.hardware.bed.heightUm), 0, 'f', 0));

        if (isActive) {
            switch (m_activeState) {
                case ConnectionState::Disconnected:
                    row.badge = text(tr("Disconnected")); row.badgeCls = "hz-badge"; break;
                case ConnectionState::Connecting:
                    row.badge = text(tr("Connecting\xE2\x80\xA6")); row.badgeCls = "hz-badge warn"; break;
                case ConnectionState::Connected:
                    row.badge = text(tr("Connected")); row.badgeCls = "hz-badge info"; break;
                case ConnectionState::Validating:
                    row.badge = text(tr("Validating\xE2\x80\xA6")); row.badgeCls = "hz-badge warn"; break;
                case ConnectionState::Ready:
                    row.badge = text(tr("Ready")); row.badgeCls = "hz-badge ok"; break;
            }
            row.toggleLabel = text(m_activeState == ConnectionState::Disconnected ? tr("Connect") : tr("Disconnect"));
        } else {
            row.badge = text(tr("Not connected"));
            row.badgeCls = "hz-badge";
        }

        m_rows.push_back(row);
        m_rowIds.push_back(profile.id);
    }

    m_machineCount = text(tr("%n registered machine(s)", nullptr, int(profiles.size())));
}

void ManageMachinesScreen::openAdd()
{
    auto* screen = new MachineWizardScreen();
    connect(screen, &MachineWizardScreen::machineSaved, this, [this](MachineId id) {
        emit machineSelected(id);
        refresh();
    });
    // nullptr parent: an RmlUiScreen is a QObject with no widget of its own
    // (see PresetManagerScreen::confirmDiscardChanges for the same call).
    auto* dialog = new RmlUiDialog(screen, nullptr);
    dialog->exec();
    dialog->deleteLater();
}

void ManageMachinesScreen::openEdit(MachineId id)
{
    const MachineProfile* profile = MachineStore::instance().profileById(id);
    if (!profile) return;
    auto* screen = new MachineEditScreen(*profile, m_controller);
    connect(screen, &MachineEditScreen::machineSaved, this, [this](MachineId savedId) {
        refresh();
        emit machineUpdated(savedId);
    });
    // The Firmware tab's own Connect/Disconnect button: forwarded to the
    // exact signals this screen's own per-row button already uses, so
    // MainWindow's existing handlers do the one resync (MachinePanel, the
    // bottom panel, this screen's rows) there is to do.
    connect(screen, &MachineEditScreen::requestSetActive, this,
            [this](MachineId activeId) { emit machineSelected(activeId); });
    connect(screen, &MachineEditScreen::requestConnect, this, [this]() { emit connectRequested(); });
    connect(screen, &MachineEditScreen::requestDisconnect, this, [this]() { emit disconnectRequested(); });
    auto* dialog = new RmlUiDialog(screen, nullptr);
    dialog->exec();
    dialog->deleteLater();
}

void ManageMachinesScreen::openCalibrate(MachineId id)
{
    const MachineProfile* profile = MachineStore::instance().profileById(id);
    if (!profile) return;
    auto* screen = new MachineCalibrationScreen(*profile, m_controller);
    connect(screen, &MachineCalibrationScreen::machineCalibrated, this,
            [this](MachineId savedId, bool orientationChanged) {
        refresh();
        if (orientationChanged)
            emit machineUpdated(savedId);
    });
    connect(screen, &MachineCalibrationScreen::requestSetActive, this,
            [this](MachineId activeId) { emit machineSelected(activeId); });
    connect(screen, &MachineCalibrationScreen::requestConnect, this,
            [this]() { emit connectRequested(); });
    auto* dialog = new RmlUiDialog(screen, nullptr);
    dialog->exec();
    dialog->deleteLater();
}

void ManageMachinesScreen::openReassociate(MachineId id)
{
    const MachineProfile* profile = MachineStore::instance().profileById(id);
    if (!profile) return;
    auto* screen = new MachineWizardScreen();
    screen->setReassociateProfile(*profile);
    connect(screen, &MachineWizardScreen::machineSaved, this, [this](MachineId savedId) {
        refresh();
        emit machineUpdated(savedId);
    });
    auto* dialog = new RmlUiDialog(screen, nullptr);
    dialog->exec();
    dialog->deleteLater();
}

void ManageMachinesScreen::removeMachine(MachineId id)
{
    const MachineProfile* profile = MachineStore::instance().profileById(id);
    if (!profile) return;
    // Removal never touches documents/projects built with this machine --
    // MachineStore::removeProfile() only ever drops the profile entry itself.
    if (!AppMessageDialog::confirm(nullptr, tr("Remove Machine"),
            tr("Remove \"%1\"? This cannot be undone. Documents and projects created with this "
               "machine are not affected.").arg(profile->name)))
        return;
    MachineStore::instance().removeProfile(id);
    refresh();
}

void ManageMachinesScreen::evAdd(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    openAdd();
}

void ManageMachinesScreen::evToggleConnection(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_activeState == ConnectionState::Disconnected) emit connectRequested();
    else emit disconnectRequested();
}

void ManageMachinesScreen::evSetActive(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_rowIds.size())) return;
    emit machineSelected(m_rowIds[std::size_t(index)]);
}

void ManageMachinesScreen::evEdit(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_rowIds.size())) return;
    openEdit(m_rowIds[std::size_t(index)]);
}

void ManageMachinesScreen::evCalibrate(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_rowIds.size())) return;
    openCalibrate(m_rowIds[std::size_t(index)]);
}

void ManageMachinesScreen::evReassociate(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_rowIds.size())) return;
    openReassociate(m_rowIds[std::size_t(index)]);
}

void ManageMachinesScreen::evRemove(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_rowIds.size())) return;
    removeMachine(m_rowIds[std::size_t(index)]);
}

void ManageMachinesScreen::evClose(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    emit closeRequested();
}
