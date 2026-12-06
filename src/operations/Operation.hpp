#pragma once

#include "ObjectRef.hpp"
#include "OperationParams.hpp"
#include <QString>
#include <QColor>
#include <array>
#include <cstdint>
#include <vector>

// Answers CAM-ARCHITECTURE.md §C.5 / feat-cam-arch.md §7: an Operation is
// NOT a layer node. Operations live in a parallel list on Document
// (Document::operations) with their own, independent order, because one
// tree cannot express two independent orderings (design layers vs.
// operations) of the same objects without one of them being a fiction.

using OperationId = std::uint64_t;
inline constexpr OperationId kInvalidOperationId = 0;

// An operation's identity is TWO axes, not one list.
//
// The PROCESS is what the operation is for -- what the user reaches for --
// and the MODE is the strategy that carries it out. The single flat
// OperationType this replaces (Cut/Score/Fill/OffsetFill/Image) mixed the
// two, and the cost was that Engrave had nowhere to live: engraving is a
// process with four execution strategies, so the flat list could only offer
// three of them under names that described the strategy and never the
// intent. A preset, likewise, had to claim a strategy to name a process --
// which is why every LaserGRBL "Engrave" recipe had to be imported as a
// type nothing could generate.
enum class OperationProcess { Cut, Score, Engrave };

// Cut and Score are vector passes and have only Line. Engrave has all four:
// Line (outline), Fill (scanline hatch), FillOffset (concentric inset
// contours) and ImageRaster (a dithered/modulated pixel burn).
//
// Dots is legacy, readable but never selectable: no stage generates it, and
// before it was recorded as unsupported ToolpathBuilder let it fall through
// to the contour branch -- so "dot this" burned the outline of the artwork.
// A saved file may still carry one; JobValidator refuses such a job by name.
// It comes back as a selectable mode together with a dot generator.
enum class OperationMode { Line, Fill, FillOffset, ImageRaster, Dots };

// Can this pair exist at all, including one read back from an older file?
inline bool isOperationIdentityValid(OperationProcess process, OperationMode mode)
{
    return process == OperationProcess::Engrave ? true : mode == OperationMode::Line;
}

// Can the user pick it? Narrower than the above by exactly one entry (Dots),
// for the reason the enum documents.
inline bool isOperationModeSelectable(OperationProcess process, OperationMode mode)
{
    return isOperationIdentityValid(process, mode) && mode != OperationMode::Dots;
}

inline OperationMode defaultOperationMode(OperationProcess process)
{
    // Fill is the engrave a user means by default; the other three are
    // deliberate choices (an outline pass, concentric insets, a photo).
    return process == OperationProcess::Engrave ? OperationMode::Fill : OperationMode::Line;
}

// Every mode a process offers, in the order the pickers show them. The ONE
// list: the card's Mode combo, the Add menu's Engrave submenu and the preset
// editor's mode row all read it, so a mode cannot exist in one picker and
// not another.
inline const std::vector<OperationMode>& selectableOperationModes(OperationProcess process)
{
    static const std::vector<OperationMode> lineOnly{OperationMode::Line};
    static const std::vector<OperationMode> engrave{
        OperationMode::Line, OperationMode::Fill,
        OperationMode::FillOffset, OperationMode::ImageRaster,
    };
    return process == OperationProcess::Engrave ? engrave : lineOnly;
}

inline const std::array<OperationProcess, 3>& allOperationProcesses()
{
    static const std::array<OperationProcess, 3> processes{
        OperationProcess::Cut, OperationProcess::Score, OperationProcess::Engrave,
    };
    return processes;
}

struct Operation {
    OperationId id = kInvalidOperationId;
    // Always a valid pair (isOperationIdentityValid): the readers below
    // branch on `mode` alone for generation and on `process` alone for
    // intent, and neither re-checks the other.
    OperationProcess process = OperationProcess::Cut;
    OperationMode mode = OperationMode::Line;
    QString name;
    // Stable semantic identity colour. It is assigned from the process/mode
    // pair's fixed palette at creation time and persisted so reordering never
    // changes which shade identifies this operation.
    QColor color;
    bool enabled = true; // "output" in MeerK40t terms
    OperationParams params;
    std::vector<ObjectRef> objects; // ORDER IS NOT EXECUTION ORDER; see Document::operations for that
    // Which Material (presets/PresetTypes.hpp's MaterialId, same
    // std::uint64_t read through a different name at the UI layer -- this
    // header stays below src/presets in the dependency graph) this
    // operation belongs to, per feat-preset-manager.md's revision §1: by id
    // only, never a parameter copy. 0 means generic (any material).
    std::uint64_t materialId = 0;
};
