#pragma once

#include "PresetTypes.hpp"

#include <vector>

// Hazor's own built-in preset data -- generated once by
// scripts/generate-builtin-presets.py from the vendored LaserGRBL reference
// database (src/resources/presets/lasergrbl-materials.psh; see its
// PROVENANCE.md). The app never parses that reference at runtime: this is
// the one and only place it is read, offline, by the generator. Re-run the
// script and replace BuiltinPresetData.cpp to re-sync from an updated
// reference -- nothing else needs to change.
namespace builtin_preset_data {

void load(std::vector<MachineModel>& models, std::vector<Material>& materials,
          std::vector<OperationPreset>& operationPresets);

} // namespace builtin_preset_data
