#pragma once

#include "geometry/PointUm.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "operations/OperationParams.hpp"
#include "operations/Operation.hpp"

#include <QString>
#include <QVariantMap>
#include <cstdint>
#include <optional>
#include <vector>

// The preset library (feat-preset-manager.md): reusable, named configurations
// a machine's owner builds up once and reaches for repeatedly, as distinct
// from Document::operations (a project's own, disposable chain). All ids are
// stable and persisted; kInvalid* is never allocated.
//
// Built-in vs. user (PresetOrigin) is not just a display badge: a built-in id
// has its top bit set (see BuiltinPresetCatalog.cpp's fnv1a64-derived ids) so
// the stores can refuse to write or delete one by construction, not by a UI
// button remembering to ask.

using MachineModelId = std::uint64_t;
using MaterialId = std::uint64_t;
using OperationPresetId = std::uint64_t;
using FlowPresetId = std::uint64_t;
using PositionId = std::uint64_t;
using MacroId = std::uint64_t;

inline constexpr MachineModelId kInvalidMachineModelId = 0;
inline constexpr MaterialId kInvalidMaterialId = 0;
inline constexpr OperationPresetId kInvalidOperationPresetId = 0;
inline constexpr FlowPresetId kInvalidFlowPresetId = 0;
inline constexpr PositionId kInvalidPositionId = 0;
inline constexpr MacroId kInvalidMacroId = 0;

// The one bit every *Store uses to tell a catalogued id from an allocated
// one, without a second lookup: BuiltinPresetCatalog is the only source of
// ids with this bit set, and it never collides with a store's own counter
// (that counter starts at 1 and would need 2^63 allocations to reach it).
inline constexpr std::uint64_t kBuiltinIdBit = std::uint64_t(1) << 63;

inline bool isBuiltinPresetId(std::uint64_t id) { return (id & kBuiltinIdBit) != 0; }

// The same trick one bit down, for the third category (feat-preset-calc.md
// §1.2): a RUNTIME CALCULATED preset, which RuntimePresetGenerator derives
// from the active machine and a material and which exists only in memory.
// Bit 63 must be CLEAR for one of these -- a built-in id takes its low 63
// bits from a hash and so may well have bit 62 set, which is why the test
// below reads both bits rather than just this one. A store's own counter
// starts at 1 and would need 2^62 allocations to reach it.
inline constexpr std::uint64_t kCalculatedIdBit = std::uint64_t(1) << 62;

inline bool isCalculatedPresetId(std::uint64_t id)
{
    return (id & kBuiltinIdBit) == 0 && (id & kCalculatedIdBit) != 0;
}

// Neither the user's to edit nor the user's to delete: the catalog owns a
// Builtin, the generator owns a Calculated. Duplicate is the one path from
// either into something editable.
inline bool isLibraryOwnedPresetId(std::uint64_t id)
{
    return isBuiltinPresetId(id) || isCalculatedPresetId(id);
}

// Builtin = a manufacturer recipe from the compiled catalog; Calculated = an
// estimate this application derived at runtime for the active machine
// (never persisted anywhere); User = saved by hand. The three are
// independent sources that coexist -- none ever overwrites another
// (feat-preset-calc.md §1).
enum class PresetOrigin { Builtin, Calculated, User };

// A catalogued machine model (e.g. "Two Trees TS2-10") -- distinct from a
// MachineProfile (CLAUDE.md: "cadastro de maquinas... nao eh o mesmo que o
// machine"), which is a registered, physical machine that POINTS AT one of
// these (MachineProfile::modelId). Builtin models come from Hazor's own
// compiled catalog (BuiltinPresetCatalog, generated from the LaserGRBL
// reference database -- see BuiltinPresetData.cpp); a user may also add
// one for a machine the catalog does not know.
struct MachineModel {
    MachineModelId id = kInvalidMachineModelId;
    QString name;
    QString manufacturer;
    double opticalWatts = 0.0; // 0 = not specified
    QString notes;
    PresetOrigin origin = PresetOrigin::User;
};

// A material, cadastrada uma única vez: global, shown by every machine's
// library. What IS per-machine is the set of OperationPresets that name it
// (PresetStore::operationsForMaterial()) -- the material never stores a
// list of them, so there is nothing to keep in sync in that direction.
struct Material {
    MaterialId id = kInvalidMaterialId;
    QString name;
    QString category; // Wood, Plywood, MDF, Acrylic, Leather, Paper, Cardboard, Fabric, Metal, Other
    QString type;      // free text, e.g. "Birch plywood"
    double thicknessMm = 0.0; // 0 = not specified
    // The source text when it did not parse to a plain mm number ("250 g/mq",
    // a paper weight, not a thickness) -- kept rather than discarded, so the
    // import is honest about what it could not read as a measurement.
    QString thicknessNote;
    double widthMm = 0.0;  // 0 = not specified (optional, like the design)
    double heightMm = 0.0;
    QString notes;
    QString tags; // comma-separated
    // Filename inside AppPaths::subDir("materials"); empty = no image. Never
    // an external path -- MaterialStore::setImage() copies the file in, so a
    // moved or deleted source file cannot orphan the reference.
    QString imageFile;
    PresetOrigin origin = PresetOrigin::User;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

// A reusable Operation configuration for one machine (feat-preset-manager.md
// revision §1): `materialId` is optional -- a preset with none is generic and
// usable with any material; one with a materialId belongs to it exclusively.
// `params` is OperationParams verbatim (no parallel fields, per the doc's own
// rule), so applying a preset to a real Operation is a field-for-field copy.
struct OperationPreset {
    OperationPresetId id = kInvalidOperationPresetId;
    // Exactly one of these is set: a user preset carries machineId; a
    // built-in preset (from Hazor's own compiled catalog) carries modelId
    // instead, and is offered to every machine whose profile points at
    // that model.
    MachineId machineId = kInvalidMachineId;
    MachineModelId modelId = kInvalidMachineModelId;
    // The process is always known; the MODE is optional on purpose.
    //
    // A recipe can legitimately speak only to the process: every Engrave
    // row from the LaserGRBL reference this catalog was generated from
    // says "Engrave" and nothing about HOW, and pinning one of the four
    // modes onto them would be inventing a decision the source never made
    // (src/resources/presets/PROVENANCE.md). An empty mode means "any": the
    // operation it creates takes defaultOperationMode(process) and the user
    // switches it on the card. A preset that IS about a strategy -- a photo
    // recipe, a hatch recipe -- sets the mode and recreates it exactly.
    OperationProcess process = OperationProcess::Cut;
    std::optional<OperationMode> mode;
    OperationParams params;
    MaterialId materialId = kInvalidMaterialId; // 0 = generic
    QString name;
    QString description;
    QString notes;
    QString tags;
    PresetOrigin origin = PresetOrigin::User;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

// One step of a flow preset: a REFERENCE to an OperationPreset, never a copy
// of its parameters -- the same "parameters live in the Operation" rule the
// design states for Material, carried over so editing the preset updates
// every flow that uses it.
struct OperationFlowStep {
    OperationPresetId presetId = kInvalidOperationPresetId;
    bool enabled = true;
};

// A saved Operation chain for one machine: order and enablement, preserved.
struct OperationFlowPreset {
    FlowPresetId id = kInvalidFlowPresetId;
    MachineId machineId = kInvalidMachineId;
    QString name;
    QString description;
    QString notes;
    std::vector<OperationFlowStep> steps;
    PresetOrigin origin = PresetOrigin::User;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

enum class PositionType { Parking, Loading, Focus, Custom };

// A saved machine coordinate, in the application's WORK frame (the same
// frame MachineController::jog()/moveTo() and the canvas origin marker use --
// see MachineHardware.hpp's makeMachineView()), not raw device axes.
struct MachinePosition {
    PositionId id = kInvalidPositionId;
    MachineId machineId = kInvalidMachineId;
    QString name;
    QString description;
    PositionType type = PositionType::Custom;
    geometry::PointUm point;
    QString notes;
    PresetOrigin origin = PresetOrigin::User;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

// The six step kinds the design specifies. Each carries an untyped params
// bag keyed by field name -- MeerK40t-style (OperationParams::extended's own
// precedent) because a macro step is structurally a small tagged union, and
// six parallel structs would not read any more clearly than the keys below:
//
//   Move   axis ("X"|"Y"), distanceMm, feedMmPerMin, moveMode ("relative"|"absolute")
//   GoTo   positionId (PositionId, stored as a string key)
//   Power  powerPct
//   Dwell  ms
//   Send   command, expect
//   Wait   condition ("idle"|"bufferEmpty"), timeoutMs
//
// Every value is stored as its STRING form, the one the editor's fields
// bind to: macroStepBlankParams() writes them and presetui::macroStepError()
// validates them, so a round trip through JSON cannot quietly retype one.
enum class MacroStepType { Move, GoTo, Power, Dwell, Send, Wait };

struct MacroStep {
    MacroStepType type = MacroStepType::Move;
    bool enabled = true;
    QVariantMap params;
};

// A named sequence of steps for one machine. Validated and fully editable;
// running it against live hardware is a separate, later feature (the editor
// enforces the same per-step rules a runner would need: a GoTo must name a
// position that exists, a Send must parse as a known command class, etc. --
// see presetui::macroStepError()).
struct MachineMacro {
    MacroId id = kInvalidMacroId;
    MachineId machineId = kInvalidMachineId;
    QString name;
    QString description;
    QString notes;
    std::vector<MacroStep> steps;
    PresetOrigin origin = PresetOrigin::User;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};
