#pragma once

#include "machine/profile/MachineProfile.hpp"
#include "presets/PresetTypes.hpp"
#include "ui/rmlui/RmlUiScreen.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

#include <QString>
#include <QVariantMap>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class MachineController;

namespace Rml {
class Event;
}

namespace presetui {

using Rml::String;

// The six categories (feat-preset-manager.md's five, plus Machines --
// CLAUDE.md's correction: a catalogued model is cadastrada once, separately
// from any registered machine that points at it).
enum class PresetCategory { Models, Materials, Operations, Flows, Positions, Macros };

// One row of the left-hand Library nav.
struct CategoryNavRow {
    String label;
    String sub;
    String count;
    bool current = false;
    bool locked = false;
};

// One row of the list pane, generic across every category -- the markup
// never sees which category it is browsing, only name/sub/tag.
struct ListRow {
    String name;
    String sub;
    String tag;
    bool hasTag = false;
    String tagCls;
    bool selected = false;
    bool locked = false;
};

// A generic combo-popup option (machine/model/material pickers): value is
// the id as decimal text, matching machineui::ComboOption's own shape. Kept
// separate (not reused from machineui) so presets/ui does not depend on the
// machine screens' own view-model file for an unrelated reason.
struct PickerOption {
    String value;
    String label;
    bool selected = false;
};

// A filter chip ("All", a material category, an operation type...).
struct FilterChip {
    String label;
    bool on = false;
};

// One line of a delete confirmation's reference list ("Flow 'X' will lose
// this step").
struct RefRow {
    String text;
};

// One row of a material's derived "Processing presets" list.
struct MaterialOpRow {
    String type;
    String typeCls;
    String name;
    String summary;
};

// One row of a flow's step list (an ordered reference to an OperationPreset).
struct FlowStepRow {
    String name;
    String typeBadge;
    String typeBadgeCls;
    String summary;
    bool enabled = true;
    bool upOff = false;
    bool downOff = false;
};

// One of the Position detail's mini-map dots (another saved position, drawn
// as a plain marker so the one being edited stands out).
struct PointDot {
    String left, top;
};

// One row of the macro step list.
struct MacroStepRow {
    String n;
    String kind;
    String kindCls;
    String summary;
    bool enabled = true;
    String color;
    String border, background; // the selected row's highlight -- a style value, not a class, since it is computed per row
    bool upOff = false;
    bool downOff = false;
};

// ── per-category detail drafts ──────────────────────────────────────────
// Same shape as machineui::WorkspaceModel: editable fields go through a
// getter + a setter that applies the edit and calls onEdited(), so the
// owning screen can re-derive everything (dirty badge, validation, Save
// gating) the same way on every field, in every category.
//
// Every setter ignores a write that changes nothing (ConnectionModel::
// setDialect does the same). That is not an optimisation: a data-bound
// <select> resolves its options on the document's first update and writes
// the result straight back through the binding, so without the guard the
// dialog would come up already "edited" -- and an edited dialog refuses to
// switch category, machine or list row.

struct ModelDraft {
    String name, manufacturer, opticalWatts, notes;
    std::function<void()> onEdited;

    String getName() { return name; }
    void setName(const String& v) { if (v == name) return; name = v; if (onEdited) onEdited(); }
    String getManufacturer() { return manufacturer; }
    void setManufacturer(const String& v) { if (v == manufacturer) return; manufacturer = v; if (onEdited) onEdited(); }
    String getOpticalWatts() { return opticalWatts; }
    void setOpticalWatts(const String& v) { if (v == opticalWatts) return; opticalWatts = v; if (onEdited) onEdited(); }
    String getNotes() { return notes; }
    void setNotes(const String& v) { if (v == notes) return; notes = v; if (onEdited) onEdited(); }
};

struct MaterialDraft {
    String name, category, type, thicknessMm, widthMm, heightMm, notes, tags;
    std::function<void()> onEdited;

    String getName() { return name; }
    void setName(const String& v) { if (v == name) return; name = v; if (onEdited) onEdited(); }
    String getCategory() { return category; }
    void setCategory(const String& v) { if (v == category) return; category = v; if (onEdited) onEdited(); }
    String getType() { return type; }
    void setType(const String& v) { if (v == type) return; type = v; if (onEdited) onEdited(); }
    String getThicknessMm() { return thicknessMm; }
    void setThicknessMm(const String& v) { if (v == thicknessMm) return; thicknessMm = v; if (onEdited) onEdited(); }
    String getWidthMm() { return widthMm; }
    void setWidthMm(const String& v) { if (v == widthMm) return; widthMm = v; if (onEdited) onEdited(); }
    String getHeightMm() { return heightMm; }
    void setHeightMm(const String& v) { if (v == heightMm) return; heightMm = v; if (onEdited) onEdited(); }
    String getNotes() { return notes; }
    void setNotes(const String& v) { if (v == notes) return; notes = v; if (onEdited) onEdited(); }
    String getTags() { return tags; }
    void setTags(const String& v) { if (v == tags) return; tags = v; if (onEdited) onEdited(); }
};

struct OperationDraft {
    String name;
    String process; // "cut" | "score" | "engrave"
    // "" = any mode (a recipe for the process, which is what every imported
    // LaserGRBL row is); otherwise "line" | "fill" | "fill_offset" |
    // "image_raster". Only ever non-empty when process is "engrave".
    String mode;
    String materialId; // "0" = generic
    String speedMmPerSec, powerPct, minPowerPct, passes;
    String powerMode; // "default" | "constant" | "dynamic"
    String kerfMm;
    String kerfDirection; // "auto" | "outward" | "inward"
    String cutDirection;  // "auto" | "cw" | "ccw"
    bool airAssist = false;
    bool perforation = false;
    String perforationCutMm, perforationSkipMm, overcutMm;
    String startPauseMs, endPauseMs;
    String intervalMm, scan, overscanMm, scanAngleDeg;
    bool crossHatch = false;
    String description, notes, tags;
    std::function<void()> onEdited;

    String getName() { return name; }
    void setName(const String& v) { if (v == name) return; name = v; if (onEdited) onEdited(); }
    String getSpeedMmPerSec() { return speedMmPerSec; }
    void setSpeedMmPerSec(const String& v) { if (v == speedMmPerSec) return; speedMmPerSec = v; if (onEdited) onEdited(); }
    String getPowerPct() { return powerPct; }
    void setPowerPct(const String& v) { if (v == powerPct) return; powerPct = v; if (onEdited) onEdited(); }
    String getMinPowerPct() { return minPowerPct; }
    void setMinPowerPct(const String& v) { if (v == minPowerPct) return; minPowerPct = v; if (onEdited) onEdited(); }
    String getPasses() { return passes; }
    void setPasses(const String& v) { if (v == passes) return; passes = v; if (onEdited) onEdited(); }
    String getKerfMm() { return kerfMm; }
    void setKerfMm(const String& v) { if (v == kerfMm) return; kerfMm = v; if (onEdited) onEdited(); }
    String getKerfDirection() { return kerfDirection; }
    void setKerfDirection(const String& v) { if (v == kerfDirection) return; kerfDirection = v; if (onEdited) onEdited(); }
    String getCutDirection() { return cutDirection; }
    void setCutDirection(const String& v) { if (v == cutDirection) return; cutDirection = v; if (onEdited) onEdited(); }
    bool getPerforation() { return perforation; }
    void setPerforation(bool v) { if (v == perforation) return; perforation = v; if (onEdited) onEdited(); }
    String getPerforationCutMm() { return perforationCutMm; }
    void setPerforationCutMm(const String& v) { if (v == perforationCutMm) return; perforationCutMm = v; if (onEdited) onEdited(); }
    String getPerforationSkipMm() { return perforationSkipMm; }
    void setPerforationSkipMm(const String& v) { if (v == perforationSkipMm) return; perforationSkipMm = v; if (onEdited) onEdited(); }
    String getOvercutMm() { return overcutMm; }
    void setOvercutMm(const String& v) { if (v == overcutMm) return; overcutMm = v; if (onEdited) onEdited(); }
    String getStartPauseMs() { return startPauseMs; }
    void setStartPauseMs(const String& v) { if (v == startPauseMs) return; startPauseMs = v; if (onEdited) onEdited(); }
    String getEndPauseMs() { return endPauseMs; }
    void setEndPauseMs(const String& v) { if (v == endPauseMs) return; endPauseMs = v; if (onEdited) onEdited(); }
    bool getAirAssist() { return airAssist; }
    void setAirAssist(bool v) { if (v == airAssist) return; airAssist = v; if (onEdited) onEdited(); }
    String getIntervalMm() { return intervalMm; }
    void setIntervalMm(const String& v) { if (v == intervalMm) return; intervalMm = v; if (onEdited) onEdited(); }
    String getScan() { return scan; }
    void setScan(const String& v) { if (v == scan) return; scan = v; if (onEdited) onEdited(); }
    String getOverscanMm() { return overscanMm; }
    void setOverscanMm(const String& v) { if (v == overscanMm) return; overscanMm = v; if (onEdited) onEdited(); }
    String getScanAngleDeg() { return scanAngleDeg; }
    void setScanAngleDeg(const String& v) { if (v == scanAngleDeg) return; scanAngleDeg = v; if (onEdited) onEdited(); }
    bool getCrossHatch() { return crossHatch; }
    void setCrossHatch(bool v) { if (v == crossHatch) return; crossHatch = v; if (onEdited) onEdited(); }
    String getDescription() { return description; }
    void setDescription(const String& v) { if (v == description) return; description = v; if (onEdited) onEdited(); }
    String getNotes() { return notes; }
    void setNotes(const String& v) { if (v == notes) return; notes = v; if (onEdited) onEdited(); }
    String getTags() { return tags; }
    void setTags(const String& v) { if (v == tags) return; tags = v; if (onEdited) onEdited(); }
};

struct FlowDraft {
    String name, description, notes;
    std::function<void()> onEdited;

    String getName() { return name; }
    void setName(const String& v) { if (v == name) return; name = v; if (onEdited) onEdited(); }
    String getDescription() { return description; }
    void setDescription(const String& v) { if (v == description) return; description = v; if (onEdited) onEdited(); }
    String getNotes() { return notes; }
    void setNotes(const String& v) { if (v == notes) return; notes = v; if (onEdited) onEdited(); }
};

struct PositionDraft {
    String name, description;
    String positionType; // "parking" | "loading" | "focus" | "custom"
    String xMm, yMm, notes;
    std::function<void()> onEdited;

    String getName() { return name; }
    void setName(const String& v) { if (v == name) return; name = v; if (onEdited) onEdited(); }
    String getDescription() { return description; }
    void setDescription(const String& v) { if (v == description) return; description = v; if (onEdited) onEdited(); }
    String getPositionType() { return positionType; }
    void setPositionType(const String& v) { if (v == positionType) return; positionType = v; if (onEdited) onEdited(); }
    String getXMm() { return xMm; }
    void setXMm(const String& v) { if (v == xMm) return; xMm = v; if (onEdited) onEdited(); }
    String getYMm() { return yMm; }
    void setYMm(const String& v) { if (v == yMm) return; yMm = v; if (onEdited) onEdited(); }
    String getNotes() { return notes; }
    void setNotes(const String& v) { if (v == notes) return; notes = v; if (onEdited) onEdited(); }
};

struct MacroDraft {
    String name, description, notes;
    std::function<void()> onEdited;

    String getName() { return name; }
    void setName(const String& v) { if (v == name) return; name = v; if (onEdited) onEdited(); }
    String getDescription() { return description; }
    void setDescription(const String& v) { if (v == description) return; description = v; if (onEdited) onEdited(); }
    String getNotes() { return notes; }
    void setNotes(const String& v) { if (v == notes) return; notes = v; if (onEdited) onEdited(); }
};

// The currently-selected macro step's editable copy: synced from
// m_macSteps[selected] on selection change, written back into it (and
// m_macSteps' own QVariantMap) on every edit.
struct MacroStepDraft {
    String axis;          // Move: "X" | "Y"
    String distanceMm;     // Move
    String feedMmPerMin;   // Move
    String moveMode;       // Move: "relative" | "absolute"
    String powerPct;       // Power
    String ms;              // Dwell
    String command, expect; // Send
    String condition;       // Wait: "idle" | "bufferEmpty"
    String timeoutMs;       // Wait
    std::function<void()> onEdited;

    String getAxis() { return axis; }
    void setAxis(const String& v) { if (v == axis) return; axis = v; if (onEdited) onEdited(); }
    String getDistanceMm() { return distanceMm; }
    void setDistanceMm(const String& v) { if (v == distanceMm) return; distanceMm = v; if (onEdited) onEdited(); }
    String getFeedMmPerMin() { return feedMmPerMin; }
    void setFeedMmPerMin(const String& v) { if (v == feedMmPerMin) return; feedMmPerMin = v; if (onEdited) onEdited(); }
    String getMoveMode() { return moveMode; }
    void setMoveMode(const String& v) { if (v == moveMode) return; moveMode = v; if (onEdited) onEdited(); }
    String getPowerPct() { return powerPct; }
    void setPowerPct(const String& v) { if (v == powerPct) return; powerPct = v; if (onEdited) onEdited(); }
    String getMs() { return ms; }
    void setMs(const String& v) { if (v == ms) return; ms = v; if (onEdited) onEdited(); }
    String getCommand() { return command; }
    void setCommand(const String& v) { if (v == command) return; command = v; if (onEdited) onEdited(); }
    String getExpect() { return expect; }
    void setExpect(const String& v) { if (v == expect) return; expect = v; if (onEdited) onEdited(); }
    String getCondition() { return condition; }
    void setCondition(const String& v) { if (v == condition) return; condition = v; if (onEdited) onEdited(); }
    String getTimeoutMs() { return timeoutMs; }
    void setTimeoutMs(const String& v) { if (v == timeoutMs) return; timeoutMs = v; if (onEdited) onEdited(); }
};

// Why the screen is open: full management, or a restricted picker invoked
// from elsewhere (feat-preset-manager.md's "Selection mode" -- not a
// separate screen, a variation of this one).
enum class PresetManagerMode { Manage, SelectOperation, SelectPosition, SelectFlow };

// The view model behind src/resources/rmlui/presets/manager.rml, ported from
// the design canvas' PresetManager.dc.html.
class PresetManagerScreen final : public RmlUiScreen {
    Q_OBJECT

public:
    // `jobMaterialId` orders an Operation picker by the invoking job's
    // material (revision §5); kInvalidMaterialId when there is none or the
    // mode is not SelectOperation. `controller` (optional) is what
    // Capture/Go to position talk to; nullptr disables them with a reason.
    explicit PresetManagerScreen(PresetManagerMode mode, MachineId initialMachineId,
                                MaterialId jobMaterialId = kInvalidMaterialId,
                                MachineController* controller = nullptr, QObject* parent = nullptr);

    QString documentPath() const override;
    QString modelName() const override;
    QString windowTitle() const override;
    QSize preferredSize() const override;
    void bindModel(Rml::DataModelConstructor& constructor) override;
    void documentLoaded(Rml::ElementDocument* document) override;

signals:
    // Selection mode's result -- the hosting dialog (PresetPicker) listens
    // for the one it asked for and closes itself. Never more than a stable
    // id, per the design: "a selecao continua devolvendo apenas a
    // referencia estavel".
    void operationPicked(OperationPresetId id);
    void positionPicked(PositionId id);
    void flowPicked(FlowPresetId id);

private:
    void rebuild();
    void refresh();
    void selectMachine(MachineId id);
    void selectCategory(PresetCategory category);
    void selectItem(std::uint64_t id);
    void loadDraftFromSelection();
    void makeBlankDraft();
    bool isDirty() const { return m_dirty || m_isNew; }

    void createNew();
    void duplicateCurrent();
    void saveCurrent();
    void revertCurrent();
    void confirmDelete();

    void rebuildCategoryNav();
    void rebuildList();
    void rebuildDetail();
    void rebuildModelDetail();
    void rebuildMaterialDetail();
    void rebuildOperationDetail();
    void rebuildFlowDetail();
    void rebuildPositionDetail();
    void rebuildMacroDetail();
    void rebuildMacroStepRows();
    void rebuildMacroStepEditor();

    std::vector<MachineModel> models() const;
    std::vector<Material> materials() const;
    MachineModelId activeModelId() const;

    // The three independent preset categories (feat-preset-calc.md §6),
    // merged for display: built-in manufacturer recipes and the user's own
    // (PresetStore) plus the ones calculated for this machine
    // (RuntimePresetService). One place, so every list, count, filter and
    // detail panel in this screen sees the same library.
    std::vector<OperationPreset> operationPresets() const;
    std::vector<OperationPreset> operationsForMaterial(MaterialId materialId) const;
    const OperationPreset* operationById(OperationPresetId id) const;

    // Owned by the library rather than the user -- a catalogued built-in or
    // a runtime-calculated preset. Read-only either way: Duplicate is the
    // one path from one into something editable.
    bool isCurrentLibraryOwned() const;
    bool isCurrentCalculated() const;
    void syncMacroStepDraftFromSelection();
    void applyMacroStepDraftToSelection();
    // Every draft's onEdited() lands here. `owner` is the category the edited
    // draft belongs to: the six detail panels are all <include>d into one
    // document, so the five that are not on screen keep their bindings live
    // and write back to their drafts too -- an edit from one of those is the
    // binding talking, never a person.
    void markEdited(PresetCategory owner);
    // The one gate every navigation goes through while a draft is open:
    // true when the caller may proceed. Asks with Qt's standard
    // Save/Discard/Cancel box -- refusing the click in silence is what made
    // the dialog read as broken rather than as protecting an edit.
    bool confirmDiscardChanges();
    void discardDraft();
    QString draftName() const;

    void evToggleMachinePicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPickMachine(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evCloseCombos(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSelectCategory(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evSelectChip(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evToggleThicknessPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSelectThickness(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evToggleMaterialFilterPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSelectMaterialFilter(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evToggleSourceFilterPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSelectSourceFilter(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evQueryChanged(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&);
    void evShowOtherMaterials(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSelectItem(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evCreateNew(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evDuplicate(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSave(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evRevert(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evAskDelete(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evCancelDelete(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evConfirmDelete(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evKeepOperations(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evClose(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evSelectPreset(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    void evMatBrowseImage(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evMatClearImage(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evMatNewOperation(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    void evOpPickProcess(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evOpPickMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evOpPickPowerMode(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evOpToggleMaterialPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evOpPickMaterial(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);

    void evPosCapture(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evPosGoTo(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);

    void evFlowToggleAddPicker(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evFlowAddStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFlowToggleStep(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments);
    void evFlowMoveUp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFlowMoveDown(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evFlowRemoveStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);

    void evMacAddType(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&);
    void evMacAddStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&);
    void evMacSelectStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evMacToggleStep(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments);
    void evMacMoveUp(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evMacMoveDown(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evMacDuplicateStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evMacRemoveStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);
    void evMacPickStepPosition(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments);

    // --- fixed state ---
    PresetManagerMode m_mode;
    MaterialId m_jobMaterialId;
    MachineController* m_controller = nullptr;

    // --- navigation state ---
    MachineId m_machineId = kInvalidMachineId;
    bool m_machinePickerOpen = false;
    PresetCategory m_category = PresetCategory::Materials;
    QString m_query;
    QString m_chip = QStringLiteral("All");
    QString m_thicknessFilter = QStringLiteral("any");
    bool m_thicknessPickerOpen = false;
    // Operations' own second filter (revision §3): "all", "generic", or a
    // material id as decimal text.
    QString m_operationMaterialFilter = QStringLiteral("all");
    bool m_materialFilterPickerOpen = false;
    // And its third (feat-preset-calc.md §6, "apresentar as tres categorias
    // de maneira independente"): "all", "builtin", "calculated" or "user".
    QString m_operationSourceFilter = QStringLiteral("all");
    bool m_sourceFilterPickerOpen = false;
    // Revision §5's picker order (job material -> generic -> others, the
    // last shown only on request): relevant only in SelectOperation mode
    // with a job material, so this starts open for every other case.
    bool m_showOtherMaterials = false;

    // --- selection / editing state ---
    std::uint64_t m_selectedId = 0;
    bool m_isNew = false;
    bool m_dirty = false;
    bool m_confirmingDelete = false;
    QString m_note;
    int m_selectedStepIndex = 0; // macro step editor

    ModelDraft m_modelDraft;
    MaterialDraft m_matDraft;
    OperationDraft m_opDraft;
    FlowDraft m_flowDraft;
    PositionDraft m_posDraft;
    MacroDraft m_macDraft;
    MacroStepDraft m_macStepDraft;
    std::vector<MacroStep> m_macSteps;
    std::vector<OperationFlowStep> m_flowSteps;
    QString m_matImageFile; // the SAVED material's imageFile, as of the last load
    // unset = no pending change; "" = clear the image; otherwise an absolute
    // source path chosen via Browse, not yet copied -- saveCurrent() is the
    // one place that calls MaterialStore::setMaterialImage(), so Revert
    // (which never touches the store) also throws this away for free.
    std::optional<QString> m_matPendingImage;
    bool m_opMaterialPickerOpen = false;
    bool m_flowAddPickerOpen = false;
    // Rml::String, not QString: this one is data-bound ("add_type"), and
    // RmlUi can only bind types its Variant knows -- a QString binding is
    // rejected at construction and the <select> loses its model value.
    String m_addStepType = "move";

    // --- bound model (derived; rebuilt by rebuild()/refresh()) ---
    String m_dialogTitle, m_dialogSub;
    String m_machineLabel;
    Rml::Vector<PickerOption> m_machineOptions;
    // Whether the selected machine's catalogued model (MachineProfile::modelId)
    // is unset -- the one setting that decides whether this machine sees any
    // built-in operation preset at all: the LaserGRBL catalogue keys every
    // recipe by machine model, since its power/speed numbers only mean
    // anything for a given laser. Changed in Machine Edit -- General, not here.
    bool m_showNoModelBanner = false;
    String m_noModelNote;
    bool m_showLibrary = true;
    Rml::Vector<CategoryNavRow> m_cats;
    String m_searchPlaceholder;
    String m_queryBound;
    Rml::Vector<FilterChip> m_chips;
    // A combo rather than the mockup's chip row: the shipped material
    // catalogue carries some forty distinct thicknesses, far past what a
    // wrapping row of buttons can show in a 330dp column.
    bool m_showThicknessFilter = false;
    String m_thicknessLabel;
    Rml::Vector<PickerOption> m_thicknessOptions;
    bool m_showMaterialFilter = false;
    String m_materialFilterLabel;
    Rml::Vector<PickerOption> m_materialFilterOptions;
    bool m_showSourceFilter = false;
    String m_sourceFilterLabel;
    Rml::Vector<PickerOption> m_sourceFilterOptions;
    Rml::Vector<ListRow> m_items;
    std::vector<std::uint64_t> m_itemIds; // parallel to m_items -- the one source evSelectItem() reads
    bool m_emptyList = false;
    String m_emptyTitle, m_emptyText;
    bool m_lockList = false;
    bool m_showOtherMaterialsBanner = false;
    String m_otherMaterialsNote;

    bool m_noSel = true, m_hasSel = false;
    String m_detailTitle, m_detailId, m_detailBadge, m_detailBadgeCls;
    bool m_lockActions = false; // isNew or builtin
    bool m_readOnly = false;    // builtin: no Save/Delete at all

    String m_deleteText, m_deleteLabel;
    Rml::Vector<RefRow> m_deleteRefs;
    bool m_materialHasOps = false; // gates Keep/Delete vs. a plain confirm

    bool m_isModel = false, m_isMat = false, m_isOp = false, m_isFlow = false, m_isPos = false, m_isMac = false;

    Rml::Vector<MaterialOpRow> m_matOps;
    bool m_matNoOps = false;
    String m_matGenericNote;
    String m_matImagePath;
    bool m_matHasImage = false;

    Rml::Vector<PickerOption> m_opProcessOptions;
    // Engrave's four strategies plus the "Any" entry, empty for the two
    // line-only processes -- the row hides itself rather than offering a
    // choice of one.
    Rml::Vector<PickerOption> m_opModeOptions;
    bool m_opShowMode = false;
    Rml::Vector<PickerOption> m_opPowerModeOptions;
    // Which parameter groups the form shows, derived from the mode the
    // preset would actually run as (opDraftMode). One gate per group rather
    // than one for everything: an angle means nothing to a photo and an
    // overscan means nothing to a hatch, and a field that cannot act is the
    // same lie whichever direction it points.
    bool m_opShowLine = false;   // Line: kerf/cut direction, perforation, overcut, pauses
    bool m_opShowFill = false;   // Fill / Fill Offset: interval
    bool m_opShowHatch = false;  // Fill only: angle, cross-hatch
    bool m_opShowRaster = false; // Image Raster: scan, overscan, min power
    String m_opMaterialLabel;
    Rml::Vector<PickerOption> m_opMaterialOptions;
    Rml::Vector<String> m_opErrors;
    Rml::Vector<String> m_opUsedBy;
    bool m_opNotUsed = true;

    String m_posOriginName;
    String m_bedLeft, m_bedTop, m_bedWidth, m_bedHeight, m_bedLabel;
    Rml::Vector<PointDot> m_otherPoints;
    String m_pointLeft, m_pointTop, m_pointColor;
    bool m_captureDisabled = true, m_goDisabled = true;
    String m_goLabel, m_goHint;

    Rml::Vector<FlowStepRow> m_flowStepRows;
    bool m_flowNoSteps = false;
    String m_flowAddLabel;
    Rml::Vector<PickerOption> m_flowAddOptions;

    Rml::Vector<MacroStepRow> m_macStepRows;
    bool m_macNoSteps = false;
    bool m_macHasStep = false;
    String m_macStepHeader, m_macStepClassLabel, m_macStepClassCls;
    bool m_macIsMove = false, m_macIsGoTo = false, m_macIsPower = false,
         m_macIsDwell = false, m_macIsSend = false, m_macIsWait = false;
    String m_macStepError;
    bool m_macStepHasError = false;
    Rml::Vector<PickerOption> m_macPositionOptions;
    String m_macRunHint;
    bool m_macRunDisabled = true;

    String m_meta;
    bool m_revertDisabled = true, m_saveDisabled = true;
    String m_revertLabel;
    String m_footerNote, m_closeLabel;
    bool m_selectMode = false, m_selectDisabled = true;
    String m_selectLabel;
};

} // namespace presetui
