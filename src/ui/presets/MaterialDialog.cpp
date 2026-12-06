#include "ui/presets/MaterialDialog.hpp"

#include "ui/rmlui/RmlUiDialog.hpp"
#include "ui/rmlui/RmlUiTheme.hpp"

#include "geometry/Units.hpp"
#include "machine/profile/MachineStore.hpp"
#include "operations/OperationLabels.hpp"
#include "presets/MaterialStore.hpp"
#include "presets/RuntimePresetService.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Variant.h>

#include <utility>

namespace presetui {
namespace {

String text(const QString& value)
{
    return value.toUtf8().constData();
}

} // namespace

MaterialDialogScreen::MaterialDialogScreen(MachineId machineId,
                                           MaterialId currentMaterialId,
                                           std::vector<Operation> existingOperations,
                                           QObject* parent)
    : RmlUiScreen(parent)
    , m_machineId(machineId)
    , m_currentMaterialId(currentMaterialId)
    , m_operations(std::move(existingOperations))
{
    m_panelMaterial.setMachine(m_machineId);
    m_panelMaterial.setCurrentMaterial(m_currentMaterialId);
    m_panelMaterial.selectMaterial(m_currentMaterialId);
    m_panelMaterial.onChanged = [this]() { refresh(); };

    connect(&MaterialStore::instance(), &MaterialStore::changed,
            this, [this]() { refresh(); });

    rebuild();
}

QString MaterialDialogScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/material/material-dialog.rml");
}

QString MaterialDialogScreen::modelName() const
{
    return QStringLiteral("project_material");
}

QString MaterialDialogScreen::windowTitle() const
{
    return tr("Project Material");
}

QSize MaterialDialogScreen::preferredSize() const
{
    return QSize(900, 720);
}

void MaterialDialogScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
}

void MaterialDialogScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    m_panelMaterial.bind(constructor);

    if (auto h = constructor.RegisterStruct<MaterialImpactRow>()) {
        h.RegisterMember("name", &MaterialImpactRow::name);
        h.RegisterMember("effect", &MaterialImpactRow::effect);
        h.RegisterMember("color", &MaterialImpactRow::color);
    }
    constructor.RegisterArray<Rml::Vector<MaterialImpactRow>>();

    constructor.Bind("machine_line", &m_machineLine);
    constructor.Bind("cur_label", &m_curLabel);
    constructor.Bind("cur_swatch", &m_curSwatch);
    constructor.Bind("has_current", &m_hasCurrent);
    constructor.Bind("show_impact", &m_showImpact);
    constructor.Bind("ops_count", &m_opsCount);
    constructor.BindFunc("update_ops",
        [this](Rml::Variant& v) { v = m_updateOps; },
        [this](const Rml::Variant& v) { setUpdateOps(v.Get<bool>(false)); });
    constructor.Bind("update_help", &m_updateHelp);
    constructor.Bind("impact", &m_impact);
    constructor.Bind("footer_note", &m_footerNote);
    constructor.Bind("apply_disabled", &m_applyDisabled);
    constructor.Bind("apply_label", &m_applyLabel);

    constructor.BindEventCallback("clear_material", &MaterialDialogScreen::evClearMaterial, this);
    constructor.BindEventCallback("apply", &MaterialDialogScreen::evApply, this);
    constructor.BindEventCallback("cancel", &MaterialDialogScreen::evCancel, this);
}

void MaterialDialogScreen::setUpdateOps(bool value)
{
    if (m_updateOps == value)
        return;
    m_updateOps = value;
    refresh();
}

void MaterialDialogScreen::rebuild()
{
    m_panelMaterial.rebuild();

    const MachineProfile* profile = MachineStore::instance().profileById(m_machineId);
    if (profile) {
        const QString widthText = QString::number(units::umToMm(profile->hardware.bed.widthUm), 'g', 4);
        const QString heightText = QString::number(units::umToMm(profile->hardware.bed.heightUm), 'g', 4);
        m_machineLine = text(
            QString::fromUtf8("%1 \xC2\xB7 %2 \xC3\x97 %3 mm \xC2\xB7 %4")
                .arg(profile->name, widthText, heightText,
                     tr("used as starting values for new operations")));
    } else {
        m_machineLine = text(tr("Used as starting values for new operations"));
    }

    const Material* currentMaterial = MaterialStore::instance().byId(m_currentMaterialId);
    m_hasCurrent = currentMaterial != nullptr;
    if (currentMaterial) {
        m_curLabel = text(formatMaterialLabel(*currentMaterial));
        m_curSwatch = text(rmlui::hex(materialVisualFor(*currentMaterial).swatchColor));
    } else {
        m_curLabel = text(tr("None"));
        m_curSwatch = text(rmlui::hex(rmlui::theme().bgField));
    }

    const MaterialId pickedId = m_panelMaterial.selectedMaterialId();
    const Material* pickedMaterial = MaterialStore::instance().byId(pickedId);
    const bool hasPickedFamily = m_panelMaterial.hasSelectedMaterialFamily();
    const bool complete = pickedMaterial != nullptr;
    const bool changed = (hasPickedFamily && !complete)
        || pickedId != m_currentMaterialId;
    const bool clearing = changed && !hasPickedFamily && !complete;

    m_showImpact = changed && complete && !m_operations.empty();
    m_opsCount = text(tr("%1 in this project").arg(m_operations.size()));
    m_updateHelp = text(m_updateOps
        ? tr("Edited values in these operations will be overwritten.")
        : tr("Off: operations keep their current values. New operations will use the new material."));

    m_impact.clear();
    if (pickedMaterial) {
        const QString thkText = formatMaterialThickness(
            pickedMaterial->thicknessMm, pickedMaterial->thicknessNote);
        for (std::size_t i = 0; i < m_operations.size(); ++i) {
            const Operation& op = m_operations[i];
            const QString processName = operations::processLabel(op.process);
            const QString opTitle = op.name.isEmpty() ? processName : op.name;

            MaterialImpactRow row;
            row.name = text(QString::fromUtf8("%1 \xC2\xB7 %2").arg(i + 1).arg(opTitle));
            const bool hasRecipe = RuntimePresetService::instance()
                .startingPresetFor(m_machineId, pickedId, op.process)
                .has_value();
            if (hasRecipe) {
                row.effect = text(tr("Gets %1 %2 values").arg(pickedMaterial->name, thkText));
                row.color = text(rmlui::hex(rmlui::theme().text));
            } else {
                row.effect = text(tr("Keeps its values (no %1 recipe for %2)")
                                      .arg(processName, pickedMaterial->name));
                row.color = text(rmlui::hex(rmlui::theme().textDim));
            }
            m_impact.push_back(std::move(row));
        }
    }

    if (clearing) {
        m_footerNote = text(tr("The project will have no material. Operations stay as they are."));
    } else if (changed && !complete) {
        m_footerNote = text(tr("Pick a thickness."));
    } else if (changed) {
        m_footerNote = text(tr("Not applied yet."));
    } else {
        m_footerNote.clear();
    }

    m_applyDisabled = !changed || (hasPickedFamily && !complete);
    m_applyLabel = text(clearing ? tr("Remove Material") : tr("Apply"));
}

void MaterialDialogScreen::refresh()
{
    rebuild();
    refreshModel();
}

void MaterialDialogScreen::evClearMaterial(
    Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_panelMaterial.clearSelection();
    m_updateOps = false;
    refresh();
}

void MaterialDialogScreen::evApply(
    Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_applyDisabled)
        return;
    const MaterialId pickedId = m_panelMaterial.selectedMaterialId();
    emit applied(pickedId, m_updateOps && pickedId != kInvalidMaterialId);
}

void MaterialDialogScreen::evCancel(
    Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    emit closeRequested();
}

} // namespace presetui

namespace MaterialDialog {

MaterialDialogResult pick(QWidget* parent,
                          MachineId machineId,
                          MaterialId currentMaterialId,
                          const std::vector<Operation>& existingOperations)
{
    auto* screen = new presetui::MaterialDialogScreen(
        machineId, currentMaterialId, existingOperations);
    MaterialDialogResult result;
    result.materialId = currentMaterialId;

    QObject::connect(screen, &presetui::MaterialDialogScreen::applied, screen,
        [&result](MaterialId id, bool updateExisting) {
            result.accepted = true;
            result.materialId = id;
            result.updateExistingOperations = updateExisting;
        });

    RmlUiDialog dialog(screen, parent);
    QObject::connect(screen, &presetui::MaterialDialogScreen::applied,
                     &dialog, &QDialog::accept);
    dialog.exec();
    return result;
}

} // namespace MaterialDialog
