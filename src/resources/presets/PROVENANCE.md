# lasergrbl-materials.psh (vendored source)

Upstream: https://github.com/arkypita/LaserGRBL
File: `LaserGRBL/StandardMaterials.psh`
License: GNU General Public License, version 3 or later. Also copied to
`licenses/LaserGRBL-GPL-3.0.txt` at the repo root.

Hazor Burn is GPL-3.0, so this is a straightforward same-license vendoring,
no "or later" caveat needed.

## What is vendored

The whole file, unmodified -- an XML `MaterialDB` document (the `.psh`
extension is LaserGRBL's own; the content is parsed by
`System.Data.DataSet.ReadXml()` on their side, per
`LaserGRBL/PSHelper/MaterialDB.cs`). One `<Materials>` row per
(controller model, material, thickness, action) combination it ships
test-cut settings for: 906 rows across 37 models, 153 distinct material
names, at the time this was copied.

## What reads it, and how the compiled table is produced

Nothing at app runtime reads this file -- it is not a Qt resource and
`BuiltinPresetCatalog` never parses XML. `scripts/generate-builtin-presets.py`
reads it directly off disk, once, offline, and writes
`src/presets/BuiltinPresetData.{hpp,cpp}`: a compiled C++ table of
`MachineModel`/`Material`/`OperationPreset` literals that `BuiltinPresetCatalog`
just copies into its three vectors on first use. The mapping from LaserGRBL's
five columns (Model, Material, Thickness, Action, Power/Speed/Cycles) to
those three types lives in that one script; re-syncing this file from
upstream means re-running it and committing the regenerated
`BuiltinPresetData.cpp`, nothing else.

The script also drops any row whose `Thickness` does not parse as a plain
millimetre number (see "Known lossy edges" below) -- those rows never make
it into the compiled table, rather than being filtered back out at display
time on every run.

## What the compiled table is NOT

Manufacturer data only. Every `OperationPreset` in it is a setting LaserGRBL
shipped for a named machine model; there are 340 of them, one per surviving
row of the reference.

The generator used to also write an APPROXIMATED Cut/Engrave pair for every
(model, material) combination -- some 2 400 further presets, from a per-power-tier
formula of its own. Those are gone from this table (feat-preset-calc.md): the
same arithmetic now lives in
[`RuntimePresetGenerator.cpp`](../../presets/RuntimePresetGenerator.cpp) and
runs per machine, in memory, for every material in the library including the
user's own. Two reasons it had to move:

- A preset in this table reads as something a manufacturer measured. Mixing
  guesses in with no way to tell them apart meant the badge saying
  "Built-in" was making a claim about half the catalogue that was not true.
- Baking them offline could only ever cover the materials and models that
  existed the last time the script ran, and keyed them to a MODEL when the
  thing being estimated from is a machine's actual laser.

What stays here is 110 models, 153 materials (deduplicated to canonical clean
names; a handful of which the script seeds from `STANDARD_MATERIALS`, since the
runtime calculator carries per-material numbers for them) and those 340
manufacturer presets.

So: everything left in this table is measured, and nothing that is merely
estimated claims to be. This file is the only measured preset data in the
application.

## This file is also what the runtime calculator was audited against

Its 340 cut rows are settings someone verified produce a cut on a named
machine, which makes them the only ground truth available for checking
[`RuntimePresetGenerator`](../../presets/RuntimePresetGenerator.cpp). That
audit found a real defect and the fix is fitted to these rows — read
`kDoseCoefficient` there for the fit and what it replaced.

Two limits of this file as ground truth, both worth knowing before trusting
a result derived from it:

- **It locates no threshold.** Every row is a known-*good* setting. Only one
  of the 340 records a failure to cut, and 34 warn about flame or scorching,
  so an unknown number of them sit well above what was strictly needed.
  Agreement with these rows means "matches known practice", never "will cut".
- **Its spread is wide and mostly unexplained.** Holding machine *and*
  material family constant, the rows still disagree with each other by a
  factor of ~1.6. Machine identity explains almost none of it and the
  defocus notes explain none. Air assist is recorded nowhere, material
  colour and species only inside the free-text name. No model over
  (watts, material category, thickness) can do better than that spread.

## Its 520 engrave rows never reach the application

Engraving has no thickness to state, so LaserGRBL leaves that column as "-"
— and the thickness filter above drops every one of those rows. The
consequences are worth stating plainly rather than leaving to be discovered:
the built-in catalogue contains **no** manufacturer engrave setting at all
(all 340 surviving presets are cuts), and the engrave half of the runtime
calculator has nothing to be validated against. Recovering them means
letting a material exist without a thickness, which `Material::thicknessNote`
already has a field for.

## Material names are translated to English

The reference is multilingual: Spanish rows make up a good part of it, and a
few material names are machine identifiers rather than names
(`Colored_A4_Paper`). `MATERIAL_DISPLAY_NAME_EN` in the generator maps those
to English for the DISPLAY NAME only.

The id key is untouched, deliberately: a `Material::id` is an FNV-1a hash of
the SOURCE name plus the thickness, and rekeying it would orphan every user
preset and every saved project that points at one. The consequence is that
two source spellings of one material stay two catalogue rows that now read
the same ("Cuero" and "Leather" are both "Leather") -- they always were two
rows, and reading alike is more honest about what the reference contains
than reading as two different materials.

A material's CATEGORY is derived from the English name, falling back to the
source text, because the keyword lists in `category_for_material_name()` are
English and a row that reads "Plywood" has to land in Plywood rather than in
Other. Unlike the id, a category is not a reference anything holds, so
correcting one costs nothing.

## Known lossy edges of the import, by design

- `Thickness` is free text ("3mm", "5", "-", "250 g/mq", a paper weight).
  Values that parse as a plain millimetre number become `Material::thicknessMm`;
  a row whose `Thickness` does not parse as one is dropped entirely by the
  generator -- "-" and an unparsed unit are both "not a measurement", not
  "zero millimetres", and a material with no thickness has nothing to filter
  or label it by.
- `Speed` is LaserGRBL's mm/min; converted once, on import, to
  `OperationParams::speedMmPerSec` (÷60) -- the one speed unit the rest of
  Hazor Burn's UI already shows (`OperationCard.cpp`).
- `Action` is only ever "Cut" or "Engrave" in this file, and it names a
  PROCESS and not a strategy. "Cut" maps to `OperationProcess::Cut`;
  "Engrave" to `OperationProcess::Engrave` with **no mode**
  (`OperationPreset::mode` left empty): the file says how much power, how
  fast and how many passes, and nothing at all about whether that engraving
  is a line pass, a hatch, concentric insets or a dithered photo. Picking
  one of the four on its behalf would be inventing a decision the source
  never made, so a preset built from these rows is a generic recipe and the
  operation it creates opens on the process's default mode, switchable on
  the card.
- Kerf, min power, air assist, dither, scan and overscan are not columns in
  this file and are left at `OperationParams`' own defaults -- the source
  does not speak to them, and inventing a number here would be a claim
  LaserGRBL never made.
