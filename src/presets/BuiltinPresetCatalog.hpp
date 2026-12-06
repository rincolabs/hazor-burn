#pragma once

#include "PresetTypes.hpp"

#include <vector>

// The read-only catalog of Hazor's own built-in presets: a compiled C++
// table (BuiltinPresetData.cpp), not a file read or parsed at runtime.
// That table was generated once, offline, by
// scripts/generate-builtin-presets.py from a vendored reference database
// (src/resources/presets/lasergrbl-materials.psh; see its PROVENANCE.md
// for the mapping and its lossy edges) -- re-syncing from an updated
// reference means re-running the script and nothing else. Built once,
// lazily, the first time any caller asks for it.
//
// Every id here has kBuiltinIdBit set (PresetTypes.hpp) and is DETERMINISTIC
// (an FNV-1a 64-bit hash of a stable key, never a run-to-run counter), so a
// built-in OperationPreset::materialId or MachineProfile::modelId keeps
// meaning the same row across sessions without a side table to maintain.
class BuiltinPresetCatalog {
public:
    static const BuiltinPresetCatalog& instance();

    const std::vector<MachineModel>& models() const { return m_models; }
    const std::vector<Material>& materials() const { return m_materials; }
    const std::vector<OperationPreset>& operationPresets() const { return m_operationPresets; }

    const MachineModel* modelById(MachineModelId id) const;
    const Material* materialById(MaterialId id) const;

private:
    BuiltinPresetCatalog();

    std::vector<MachineModel> m_models;
    std::vector<Material> m_materials;
    std::vector<OperationPreset> m_operationPresets;
};
