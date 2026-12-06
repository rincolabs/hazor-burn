#pragma once

#include "RuntimePresetGenerator.hpp"

#include <QHash>
#include <QObject>

#include <optional>
#include <vector>

// The in-memory half of the runtime calculated presets (feat-preset-calc.md
// §3/§5): when a machine is selected or activated, this resolves its
// EFFECTIVE configuration, runs RuntimePresetGenerator over every material
// in the library -- built-in and user alike -- and holds the result for the
// Preset Manager to read.
//
// Nothing here is ever persisted. These presets are not written to the
// built-in table (which is compiled) nor to machine-presets.json (which is
// the user's), and this is not a second preset management system: there is
// no add, no update, no delete. PresetStore remains the one store, and the
// Preset Manager reads the three categories side by side.
//
// ── Why there is no changed() signal ────────────────────────────────────
// Every other store in presets/ has one because it owns state a view has to
// be told about. This owns a CACHE, and its validity is re-tested from the
// inputs on every read: the machine's own calculation parameters and a
// fingerprint of the material catalogue, never the machine id alone (§5).
// So a reader cannot see a stale result, whatever order it happens to run
// in relative to whoever edited a material -- which a revision counter
// bumped from MaterialStore::changed() could not promise, since the Preset
// Manager listens to that same signal and the two orderings differ by
// construction order.
class RuntimePresetService : public QObject {
    Q_OBJECT

public:
    static RuntimePresetService& instance();

    // §3's entry point: a machine just became the active one. Calculating
    // here rather than on first read keeps the Preset Manager's first frame
    // off the work, and is also what makes the results independent of which
    // material the document happens to have selected.
    void machineActivated(MachineId machineId);

    // Every calculated preset for this machine -- two per material, in
    // catalogue order. Empty when the machine is unknown or its profile
    // states no optical power (runtime_presets::canCalculate()): a wattage
    // is the one input nothing can be derived without, and guessing one
    // would be inventing the most consequential number in the result.
    //
    // The reference stays valid until the next recalculation for this
    // machine, which is the contract PresetStore's own pointers carry too.
    const std::vector<OperationPreset>& presetsFor(MachineId machineId) const;

    // By id, across every machine calculated so far -- what resolves a
    // calculated preset a picker handed back (ImageController::
    // createOperationFromPreset()). Only ids with kCalculatedIdBit set can
    // ever match.
    const OperationPreset* presetById(OperationPresetId id) const;

    // Resolves the starting preset for a newly created operation of `process`
    // on `machineId` when `materialId` is selected in the Operation Flow
    // (feat-material-dialog.md §4): prefers the runtime-calculated preset for
    // (machine, material, process), falling back to a catalogued or user
    // preset for that material if the machine has no calculated one.
    std::optional<OperationPreset> startingPresetFor(
        MachineId machineId, MaterialId materialId, OperationProcess process) const;

    // Every process (in Engrave -> Score -> Cut order, matching PanelMaterial's
    // recipe summary) that startingPresetFor() can supply for (machine, material).
    std::vector<OperationProcess> availableProcessesFor(
        MachineId machineId, MaterialId materialId) const;

    // Why this machine has no calculated presets, ready to show, or empty
    // when it has them.
    QString unavailableReason(MachineId machineId) const;

    // The machine reduced to what the calculation reads: hardware.source
    // first, the catalogued MachineModel's optical power as the fallback for
    // a profile that does not state one.
    static runtime_presets::MachineCalc calcFor(const MachineProfile& profile);

private:
    RuntimePresetService() = default;

    struct Entry {
        std::uint64_t fingerprint = 0;
        std::vector<OperationPreset> presets;
    };

    // Returns the up-to-date entry for `machineId`, recalculating when its
    // fingerprint no longer matches. Const because every read goes through
    // it and the cache is an implementation detail, not state a caller is
    // choosing to mutate.
    const Entry& entryFor(MachineId machineId) const;
    static std::uint64_t fingerprintFor(const MachineProfile& profile);

    mutable QHash<MachineId, Entry> m_cache;
};
