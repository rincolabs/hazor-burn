#pragma once

#include "PresetTypes.hpp"

#include <QObject>
#include <vector>

// Operation presets, flow presets, positions and macros for every machine --
// one store, because they are persisted together (machine-presets.json) and
// share one id counter, in the same singleton + load-in-constructor shape as
// MachineStore/MaterialStore. Materials and machine models live in their own
// stores (global, not per-machine).
//
// Built-in OperationPresets belong to a MachineModel, not a machine, so
// every query that must see them takes `modelId` explicitly rather than this
// store reaching into MachineStore to resolve MachineProfile::modelId itself
// -- the caller already has the profile loaded (it is showing the machine
// picker) and presets/ has no other reason to depend on machine/profile.
// Pass kInvalidMachineModelId to see only user presets.
class PresetStore : public QObject {
    Q_OBJECT

public:
    static PresetStore& instance();

    // ── Operation presets ───────────────────────────────────────────────
    // Built-in (for modelId) + user (for machineId), merged.
    std::vector<OperationPreset> operationPresets(MachineId machineId, MachineModelId modelId) const;
    // materialId == kInvalidMaterialId are the generic ones.
    std::vector<OperationPreset> operationsForMaterial(
        MachineId machineId, MachineModelId modelId, MaterialId materialId) const;
    std::vector<OperationPreset> genericOperations(MachineId machineId, MachineModelId modelId) const;
    const OperationPreset* operationById(OperationPresetId id) const;

    OperationPresetId addOperationPreset(OperationPreset preset);
    bool updateOperationPreset(const OperationPreset& preset);
    bool removeOperationPreset(OperationPresetId id);

    // User flows (any machine) that step through this preset -- for a
    // delete confirmation that must say what else would change.
    std::vector<OperationFlowPreset> flowsReferencingOperation(OperationPresetId id) const;

    // Every user-owned operation preset bound to `materialId`, across all
    // machines (feat-preset-manager.md revision §4's material delete flow).
    std::vector<OperationPreset> operationsForMaterialAnyMachine(MaterialId materialId) const;
    // "Keep operations": clears materialId on each of the above.
    void detachMaterialFromOperations(MaterialId materialId);
    // "Delete operations": removes each of the above (and prunes them out of
    // any flow step). Returns the removed ids.
    std::vector<OperationPresetId> deleteOperationsForMaterial(MaterialId materialId);

    // ── Flow presets (machine-scoped; no built-in flows) ────────────────
    std::vector<OperationFlowPreset> flowPresets(MachineId machineId) const;
    const OperationFlowPreset* flowById(FlowPresetId id) const;
    FlowPresetId addFlowPreset(OperationFlowPreset preset);
    bool updateFlowPreset(const OperationFlowPreset& preset);
    bool removeFlowPreset(FlowPresetId id);

    // ── Positions (machine-scoped) ──────────────────────────────────────
    std::vector<MachinePosition> positions(MachineId machineId) const;
    const MachinePosition* positionById(PositionId id) const;
    PositionId addPosition(MachinePosition position);
    bool updatePosition(const MachinePosition& position);
    bool removePosition(PositionId id);

    // Macros (any machine) with a GoTo step naming this position.
    std::vector<MachineMacro> macrosReferencingPosition(PositionId id) const;

    // ── Macros (machine-scoped) ─────────────────────────────────────────
    std::vector<MachineMacro> macros(MachineId machineId) const;
    const MachineMacro* macroById(MacroId id) const;
    MacroId addMacro(MachineMacro macro);
    bool updateMacro(const MachineMacro& macro);
    bool removeMacro(MacroId id);

signals:
    void changed();

private:
    PresetStore();
    void load();
    void save() const;
    std::uint64_t allocateId();

    std::vector<OperationPreset> m_operations; // user-owned only; builtins come from BuiltinPresetCatalog
    std::vector<OperationFlowPreset> m_flows;
    std::vector<MachinePosition> m_positions;
    std::vector<MachineMacro> m_macros;
    std::uint64_t m_lastId = 0; // shared counter across the four kinds above
};
