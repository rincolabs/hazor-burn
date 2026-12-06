#pragma once

#include "machine/profile/MachineProfile.hpp"
#include "presets/PresetTypes.hpp"

class QWidget;
class MachineController;

// Selection mode's entry point for the rest of the application
// (feat-preset-manager.md's "Selection mode"): hosts PresetManagerScreen in
// an RmlUiDialog restricted to one category, and returns only the chosen
// preset's stable id -- never a copy of its parameters, per the design.
// 0 (kInvalid*) means the user cancelled.
namespace PresetPicker {

// `jobMaterialId` orders the list by the invoking job's material (revision
// §5): the job's material first, then generic presets, then everything
// else. kInvalidMaterialId when the job has none.
OperationPresetId pickOperation(QWidget* parent, MachineId machineId,
    MaterialId jobMaterialId = kInvalidMaterialId, MachineController* controller = nullptr);

PositionId pickPosition(QWidget* parent, MachineId machineId, MachineController* controller = nullptr);

FlowPresetId pickFlow(QWidget* parent, MachineId machineId);

} // namespace PresetPicker
