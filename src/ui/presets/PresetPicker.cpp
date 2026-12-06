#include "ui/presets/PresetPicker.hpp"

#include "ui/presets/PresetManagerScreen.hpp"
#include "ui/rmlui/RmlUiDialog.hpp"

using presetui::PresetManagerMode;
using presetui::PresetManagerScreen;

namespace PresetPicker {

OperationPresetId pickOperation(QWidget* parent, MachineId machineId, MaterialId jobMaterialId,
                                 MachineController* controller)
{
    auto* screen = new PresetManagerScreen(
        PresetManagerMode::SelectOperation, machineId, jobMaterialId, controller);
    OperationPresetId picked = kInvalidOperationPresetId;
    QObject::connect(screen, &PresetManagerScreen::operationPicked, screen,
        [&picked](OperationPresetId id) { picked = id; });

    RmlUiDialog dialog(screen, parent);
    QObject::connect(screen, &PresetManagerScreen::operationPicked, &dialog, &QDialog::accept);
    dialog.exec();
    return picked;
}

PositionId pickPosition(QWidget* parent, MachineId machineId, MachineController* controller)
{
    auto* screen = new PresetManagerScreen(
        PresetManagerMode::SelectPosition, machineId, kInvalidMaterialId, controller);
    PositionId picked = kInvalidPositionId;
    QObject::connect(screen, &PresetManagerScreen::positionPicked, screen,
        [&picked](PositionId id) { picked = id; });

    RmlUiDialog dialog(screen, parent);
    QObject::connect(screen, &PresetManagerScreen::positionPicked, &dialog, &QDialog::accept);
    dialog.exec();
    return picked;
}

FlowPresetId pickFlow(QWidget* parent, MachineId machineId)
{
    auto* screen = new PresetManagerScreen(PresetManagerMode::SelectFlow, machineId);
    FlowPresetId picked = kInvalidFlowPresetId;
    QObject::connect(screen, &PresetManagerScreen::flowPicked, screen,
        [&picked](FlowPresetId id) { picked = id; });

    RmlUiDialog dialog(screen, parent);
    QObject::connect(screen, &PresetManagerScreen::flowPicked, &dialog, &QDialog::accept);
    dialog.exec();
    return picked;
}

} // namespace PresetPicker
