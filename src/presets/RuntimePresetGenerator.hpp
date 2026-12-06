#pragma once

#include "PresetTypes.hpp"
#include "machine/profile/MachineHardware.hpp"

#include <array>
#include <cstdint>
#include <vector>

// RUNTIME CALCULATED PRESETS (feat-preset-calc.md §1.2/§2) -- the third,
// independent source of operation presets, alongside the manufacturer
// recipes BuiltinPresetCatalog ships and the ones the user saves in
// PresetStore. For every material in the library this estimates exactly two
// settings from the ACTIVE MACHINE's own laser: one cut and one
// engrave/mark. They are suggestions, never certified or calibrated
// numbers, they are never persisted, and they never replace or suppress a
// manufacturer recipe for the same material.
//
// This file is pure and headless on purpose: no stores, no QObject, no I/O.
// Resolving a MachineProfile down to a MachineCalc, caching results and
// reacting to "a machine was selected" all live in RuntimePresetService.
//
// ── Where the numbers come from ──────────────────────────────────────────
// This arithmetic began as the approximation that ran offline inside
// scripts/generate-builtin-presets.py, which baked a derived Cut/Engrave
// pair for every (model, material) pair straight into the compiled built-in
// table. That conflated two different things -- a recipe LaserGRBL measured
// on a bench and a number Hazor guessed -- and it could only ever cover
// materials that existed when the script last ran. Moving it here dropped
// both problems; auditing it then found and fixed a third.
//
// A CUT is sized by a dose model: the light a cut needs per millimetre of
// path, FITTED to the 333 measured cuts in the vendored LaserGRBL reference.
// See kDoseCoefficient in the .cpp for the fit, and for the defect it
// replaced -- the script's per-tier reference dwell had the SIGN of its
// power scaling wrong, which under-dosed every machine in the reference and
// got worse the stronger the laser. The per-material table the script also
// carried is gone for the same reason: it had the same wrong-signed tilt,
// so overriding the fitted formula with it would have reinstated the defect
// for the most common materials.
//
// An ENGRAVE is still a per-tier speed and power, unfitted and unvalidated:
// the reference's 520 measured engrave rows are all dropped by the import's
// thickness filter (engraving has no thickness to state), so there is
// currently nothing to check that half against.
//
// Everything here is an ESTIMATE, and it targets the middle of known-good
// practice rather than the cutting threshold -- the reference says nothing
// about where that is. A calculated preset is a starting point for a test
// cut, which is why the Preset Manager badges it as calculated rather than
// letting it read as a manufacturer recipe.
//
// Metals never get a cut (no diode or CO2 laser cuts metal): their two
// presets are a surface mark and a darker, slower one.
namespace runtime_presets {

// Everything about a machine that changes the result -- which also makes it
// the cache key (§5: the validity test must be the parameters the
// calculation actually used, never the machine id alone).
struct MachineCalc {
    double opticalWatts = 0.0;
    LaserSource::Type laserType = LaserSource::Type::Diode;
    // 0 = unknown, in which case no ceiling is applied. A suggestion faster
    // than the gantry can go is not a suggestion.
    double maxSpeedMmPerSec = 0.0;
};

// True when there is enough to calculate with at all. Optical power is the
// one input nothing can be derived without, and guessing a wattage for a
// machine whose profile does not state one would be inventing the single
// most consequential number in here.
inline bool canCalculate(const MachineCalc& calc) { return calc.opticalWatts > 0.0; }

// The two presets for one material, in a fixed order: [0] is the cut (a
// surface mark for a metal, which no diode or CO2 laser cuts), [1] the
// engrave/mark. Both carry PresetOrigin::Calculated, `machineId` and an id
// that is DETERMINISTIC in (machine, material, slot) -- so the id a picker
// hands back still resolves after a recalculation, and a recalculation
// updates presets in place instead of minting a second set. They sort and
// filter alongside the other two categories with no special case in the
// Preset Manager.
//
// Expects a machine canCalculate() accepts. One it does not is not rejected
// here -- the result is simply the slowest suggestion the model allows,
// which is the safe way to be wrong.
std::array<OperationPreset, 2> presetsFor(const MachineCalc& calc, const Material& material,
                                          MachineId machineId);

// Every material's pair, flattened, or empty for a machine canCalculate()
// rejects. The whole catalogue in one call, which is what §3 asks for: the
// results must not depend on which material the document happens to have
// selected.
std::vector<OperationPreset> presetsForAll(const MachineCalc& calc,
                                           const std::vector<Material>& materials,
                                           MachineId machineId);

// The machine half of the cache's validity test (§5) -- every field of
// MachineCalc folded into one number. RuntimePresetService combines it with
// the material catalogue's own.
std::uint64_t fingerprint(const MachineCalc& calc);

} // namespace runtime_presets
