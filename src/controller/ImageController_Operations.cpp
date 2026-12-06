#include "ImageController.hpp"

#include "Commands.hpp"
#include "core/AdjustmentTypes.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "core/RasterProcessData.hpp"
#include "operations/OperationSemanticColors.hpp"
#include "machine/profile/MachineStore.hpp"
#include "presets/PresetStore.hpp"
#include "presets/RuntimePresetService.hpp"

#include <algorithm>
#include <optional>

namespace {
// Field-by-field rather than a defaulted OperationParams::operator== (which
// would touch a header several other translation units include): the only
// caller is saveOperationChainAsFlowPreset()'s "reuse an identical preset"
// check, just below.
bool sameParams(const OperationParams& a, const OperationParams& b)
{
    return a.speedMmPerSec == b.speedMmPerSec && a.power01 == b.power01
        && a.minPower01 == b.minPower01 && a.passes == b.passes
        && a.powerMode == b.powerMode && a.airAssist == b.airAssist
        && a.kerfMm == b.kerfMm && a.kerfDirection == b.kerfDirection
        && a.cutDirection == b.cutDirection
        && a.perforationEnabled == b.perforationEnabled
        && a.perforationCutMm == b.perforationCutMm
        && a.perforationSkipMm == b.perforationSkipMm
        && a.overcutMm == b.overcutMm
        && a.startPauseMs == b.startPauseMs && a.endPauseMs == b.endPauseMs
        && a.dpi == b.dpi
        && a.scan == b.scan && a.overscanMm == b.overscanMm
        && a.scanAngleDeg == b.scanAngleDeg && a.crossHatch == b.crossHatch
        && a.extended == b.extended;
}

// The object ids an assignment gesture actually names, from the flat indices
// the UI selected. A grouper is not one of them: it expands to the paths
// inside it (objops::collectOperationTargets -- see that header for why the
// container's own id is never stored), so checking an operation with a group
// selected sets it on the group's paths, and selecting any one of them
// afterwards shows that operation checked.
//
// `mintMissingIds` is the difference between the two directions: assigning
// has to give a target an identity to be referenced BY, while unassigning an
// object that never had one has nothing to remove.
// When `compatibleWith` is provided, only targets compatible with that
// operation are returned (image layers only for Engrave / ImageRaster;
// vector targets only for non-ImageRaster operations), and `hadAnyTargets`
// reports whether the selection contained any operation targets before
// filtering so callers can distinguish "nothing selected" from "every
// selected object was incompatible".
std::vector<ObjectRef> operationTargetRefs(Document& doc,
                                           const std::vector<int>& flatIndices,
                                           bool mintMissingIds,
                                           const Operation* compatibleWith = nullptr,
                                           bool* hadAnyTargets = nullptr)
{
    std::vector<LayerTreeNode*> targets;
    targets.reserve(flatIndices.size());
    for (int flatIndex : flatIndices) {
        if (LayerTreeNode* node = doc.nodeAt(flatIndex))
            objops::collectOperationTargets(*node, targets);
    }
    if (hadAnyTargets)
        *hadAnyTargets = !targets.empty();

    std::vector<ObjectRef> refs;
    refs.reserve(targets.size());
    for (LayerTreeNode* node : targets) {
        if (compatibleWith && !objops::isCompatibleWithOperation(*node, *compatibleWith))
            continue;
        if (node->id == kInvalidObjectId) {
            if (!mintMissingIds) continue;
            // Defensive fallback -- §C.3's "assign on creation" is primarily
            // enforced by Document::insertNodeAt(); every node reachable here
            // (selectable in the UI) already went through it and has an id.
            node->id = doc.allocateObjectId();
        }
        refs.push_back(ObjectRef{node->id});
    }
    // Repeats are left to AssignObjectsCommand/UnassignObjectsCommand, which
    // both already ignore an id they have seen -- and cannot occur anyway
    // while the selection holds its invariant.
    return refs;
}
} // namespace

// ─────────────────────────────────────────────────────────────────────────
// Laser operations (CAM-ARCHITECTURE.md §C.5) — Operations panel CRUD and
// object assignment. Document::operations is the one authoritative state
// (feat-cam-arch.md §8); every edit here is a Command (invariant 5) and goes
// through Document::bumpCamViewGeneration() (§A.5.1) — none of this touches a
// pixel, and the CAM canvas view is the one reader that cares.
//
// Like the layer commands in ImageController.cpp, the first "do" runs
// directly here (not via CommandHistory::push, which never calls
// execute()); the pushed command is the undo/redo replay payload.
// ─────────────────────────────────────────────────────────────────────────

OperationId ImageController::createOperation(OperationProcess process, OperationMode mode,
                                             const QString& name, MachineId machineId)
{
    if (!m_doc) return kInvalidOperationId;

    Operation op;
    op.id = m_doc->allocateOperationId();
    op.process = process;
    op.mode = isOperationModeSelectable(process, mode) ? mode
                                                       : defaultOperationMode(process);
    op.name = name;
    op.color = nextOperationSemanticColor(op.process, op.mode, m_doc->operations);

    if (m_doc->materialId != kInvalidMaterialId) {
        op.materialId = m_doc->materialId;
        if (machineId != kInvalidMachineId) {
            if (const auto preset = RuntimePresetService::instance().startingPresetFor(
                    machineId, m_doc->materialId, op.process)) {
                op.params = preset->params;
            }
        }
    }

    m_doc->operations.push_back(op);
    m_doc->bumpCamViewGeneration();

    m_history.push(std::make_unique<CreateOperationCommand>(
        m_doc, op, tr("Create Operation")));

    emit operationsChanged();
    return op.id;
}

void ImageController::setProjectMaterial(MaterialId materialId,
                                         MachineId machineId,
                                         bool updateExistingOperations)
{
    if (!m_doc) return;
    if (m_doc->materialId == materialId && !updateExistingOperations)
        return;

    const std::uint64_t beforeMaterialId = m_doc->materialId;
    std::vector<Operation> beforeOperations = m_doc->operations;
    std::vector<Operation> afterOperations = m_doc->operations;

    if (updateExistingOperations && materialId != kInvalidMaterialId
        && machineId != kInvalidMachineId) {
        for (Operation& op : afterOperations) {
            if (const auto preset = RuntimePresetService::instance().startingPresetFor(
                    machineId, materialId, op.process)) {
                op.params = preset->params;
                op.materialId = materialId;
            }
        }
    }

    auto cmd = std::make_unique<SetProjectMaterialCommand>(
        m_doc, beforeMaterialId, std::move(beforeOperations),
        materialId, std::move(afterOperations),
        materialId == kInvalidMaterialId ? tr("Remove Project Material")
                                         : tr("Set Project Material"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

OperationId ImageController::createOperationFromPreset(OperationPresetId presetId)
{
    if (!m_doc) return kInvalidOperationId;

    // The preset library has three independent sources (feat-preset-calc.md
    // §1), and a calculated one is in memory only -- PresetStore has never
    // heard of it. Applying one is still a plain field-for-field copy: what
    // lands in the document is an Operation like any other, with no link
    // back to the estimate it came from.
    const OperationPreset* preset = isCalculatedPresetId(presetId)
        ? RuntimePresetService::instance().presetById(presetId)
        : PresetStore::instance().operationById(presetId);
    if (!preset) return kInvalidOperationId;

    Operation op;
    op.id = m_doc->allocateOperationId();
    op.process = preset->process;
    // A preset with no mode is a recipe for the process and says nothing
    // about the strategy (PresetTypes.hpp): it opens on the process's
    // default, which the user then switches on the card.
    op.mode = preset->mode && isOperationModeSelectable(op.process, *preset->mode)
        ? *preset->mode
        : defaultOperationMode(op.process);
    op.name = preset->name;
    op.color = nextOperationSemanticColor(op.process, op.mode, m_doc->operations);
    op.params = preset->params;
    op.materialId = preset->materialId;

    m_doc->operations.push_back(op);
    m_doc->bumpCamViewGeneration();

    m_history.push(std::make_unique<CreateOperationCommand>(
        m_doc, op, tr("Create Operation from Preset")));

    emit operationsChanged();
    return op.id;
}

std::vector<OperationId> ImageController::applyOperationFlow(FlowPresetId flowId)
{
    std::vector<OperationId> created;
    if (!m_doc) return created;

    const OperationFlowPreset* flow = PresetStore::instance().flowById(flowId);
    if (!flow) return created;

    m_history.beginMacro(tr("Apply Flow \"%1\"").arg(flow->name));
    for (const OperationFlowStep& step : flow->steps) {
        if (!step.enabled) continue;
        const OperationId id = createOperationFromPreset(step.presetId);
        if (id != kInvalidOperationId) created.push_back(id);
    }
    m_history.endMacro();
    return created;
}

FlowPresetId ImageController::saveOperationChainAsFlowPreset(MachineId machineId, const QString& flowName) const
{
    if (!m_doc || m_doc->operations.empty()) return kInvalidFlowPresetId;

    const MachineProfile* profile = MachineStore::instance().profileById(machineId);
    const MachineModelId modelId = profile ? MachineModelId(profile->modelId) : kInvalidMachineModelId;
    std::vector<OperationPreset> existing =
        PresetStore::instance().operationPresets(machineId, modelId);

    OperationFlowPreset flowPreset;
    flowPreset.machineId = machineId;
    flowPreset.name = flowName;
    for (const Operation& op : m_doc->operations) {
        const OperationPreset* reuse = nullptr;
        for (const OperationPreset& candidate : existing) {
            // "Would this preset recreate this operation?" -- which is why
            // a generic preset is compared through the mode it would
            // actually produce, not through its empty field.
            const OperationMode candidateMode =
                candidate.mode.value_or(defaultOperationMode(candidate.process));
            if (candidate.process == op.process && candidateMode == op.mode
                && candidate.materialId == op.materialId
                && sameParams(candidate.params, op.params)) {
                reuse = &candidate;
                break;
            }
        }
        OperationPresetId presetId;
        if (reuse) {
            presetId = reuse->id;
        } else {
            OperationPreset fresh;
            fresh.machineId = machineId;
            fresh.process = op.process;
            // Minted FROM a real operation, so the strategy is known and
            // pinned -- unlike an imported catalogue recipe.
            fresh.mode = op.mode;
            fresh.params = op.params;
            fresh.materialId = op.materialId;
            fresh.name = op.name;
            presetId = PresetStore::instance().addOperationPreset(fresh);
            // Also a candidate for the rest of the chain: two identical
            // operations in one flow must end up as two steps pointing at
            // ONE preset, not as two presets with the same numbers.
            fresh.id = presetId;
            existing.push_back(std::move(fresh));
        }
        flowPreset.steps.push_back(OperationFlowStep{presetId, op.enabled});
    }
    return PresetStore::instance().addFlowPreset(flowPreset);
}

void ImageController::deleteOperation(OperationId operationId)
{
    if (!m_doc) return;

    auto& ops = m_doc->operations;
    auto it = std::find_if(ops.begin(), ops.end(),
                           [operationId](const Operation& o) { return o.id == operationId; });
    if (it == ops.end()) return;

    const int index = static_cast<int>(std::distance(ops.begin(), it));
    Operation removed = *it;
    ops.erase(it);
    m_doc->bumpCamViewGeneration();

    m_history.push(std::make_unique<DeleteOperationCommand>(
        m_doc, index, std::move(removed), tr("Delete Operation")));

    emit operationsChanged();
}

void ImageController::assignObjectsToOperation(OperationId operationId,
                                               const std::vector<int>& flatIndices)
{
    if (!m_doc) return;

    const auto it = std::find_if(m_doc->operations.begin(), m_doc->operations.end(),
                                 [operationId](const Operation& o) { return o.id == operationId; });
    if (it == m_doc->operations.end()) return;

    bool hadAnyTargets = false;
    std::vector<ObjectRef> refs =
        operationTargetRefs(*m_doc, flatIndices, /*mintMissingIds=*/true, &(*it), &hadAnyTargets);
    if (refs.empty()) {
        if (hadAnyTargets) {
            emit operationBlocked(it->mode == OperationMode::ImageRaster
                ? tr("Image Raster operations can only be assigned to image layers.")
                : tr("Image layers can only be assigned to Engrave / Image Raster operations."));
        }
        return;
    }

    auto cmd = std::make_unique<AssignObjectsCommand>(
        m_doc, operationId, std::move(refs), tr("Assign to Operation"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

void ImageController::unassignObjectsFromOperation(
    OperationId operationId, const std::vector<int>& flatIndices)
{
    if (!m_doc) return;

    const bool exists = std::any_of(m_doc->operations.begin(), m_doc->operations.end(),
                                    [operationId](const Operation& o) { return o.id == operationId; });
    if (!exists) return;

    std::vector<ObjectRef> refs =
        operationTargetRefs(*m_doc, flatIndices, /*mintMissingIds=*/false);
    if (refs.empty()) return;

    auto cmd = std::make_unique<UnassignObjectsCommand>(
        m_doc, operationId, std::move(refs), tr("Remove from Operation"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

void ImageController::reorderOperation(int fromIndex, int toIndex)
{
    if (!m_doc) return;

    auto& ops = m_doc->operations;
    if (fromIndex < 0 || fromIndex >= static_cast<int>(ops.size())) return;
    // Clamped HERE, not inside the command: undo moves the operation back
    // from where it landed, so the recorded destination has to be the one
    // that actually happened or the inverse is off by the difference.
    const int target = std::clamp(toIndex, 0, static_cast<int>(ops.size()) - 1);
    if (fromIndex == target) return;

    auto cmd = std::make_unique<ReorderOperationsCommand>(
        m_doc, fromIndex, target, tr("Reorder Operations"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

void ImageController::setOperationParams(OperationId operationId, const OperationParams& params)
{
    if (!m_doc) return;

    auto it = std::find_if(m_doc->operations.begin(), m_doc->operations.end(),
                           [operationId](const Operation& o) { return o.id == operationId; });
    if (it == m_doc->operations.end()) return;

    OperationParams before = it->params;
    auto cmd = std::make_unique<SetOperationParamsCommand>(
        m_doc, operationId, std::move(before), params, tr("Set Operation Parameters"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

void ImageController::setOperationMode(OperationId operationId, OperationMode mode)
{
    if (!m_doc) return;

    auto it = std::find_if(m_doc->operations.begin(), m_doc->operations.end(),
                           [operationId](const Operation& o) { return o.id == operationId; });
    if (it == m_doc->operations.end()) return;
    if (!isOperationModeSelectable(it->process, mode)) return;
    if (it->mode == mode) return;

    const bool hasIncompatibleObject = std::any_of(
        it->objects.begin(), it->objects.end(),
        [this, process = it->process, mode](const ObjectRef& ref) {
            const LayerTreeNode* node = m_doc->nodeById(ref.id);
            return node && !objops::isCompatibleWithOperation(*node, process, mode);
        });
    if (hasIncompatibleObject) {
        emit operationBlocked(mode == OperationMode::ImageRaster
            ? tr("Cannot switch to Image Raster while non-image layers are assigned to this operation.")
            : tr("Cannot switch away from Image Raster while image layers are assigned to this operation."));
        return;
    }

    // The new shade is picked against the list as it stands, with this
    // operation still counted under its OLD family -- which is what makes
    // the first Engrave switched from Fill to Image Raster take the base
    // purple rather than the second shade.
    const QColor color = nextOperationSemanticColor(it->process, mode, m_doc->operations);
    auto cmd = std::make_unique<SetOperationModeCommand>(
        m_doc, operationId, it->mode, it->color, mode, color, tr("Set Operation Mode"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

void ImageController::setOperationEnabled(OperationId operationId, bool enabled)
{
    if (!m_doc) return;

    auto it = std::find_if(m_doc->operations.begin(), m_doc->operations.end(),
                           [operationId](const Operation& o) { return o.id == operationId; });
    if (it == m_doc->operations.end()) return;
    if (it->enabled == enabled) return;

    auto cmd = std::make_unique<SetOperationEnabledCommand>(
        m_doc, operationId, enabled, tr("Toggle Operation"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

// ─────────────────────────────────────────────────────────────────────────
// Image objects' own engraving state (feat-image-raster-flow.md D1). The
// object owns its preparation (adjustment layers + Raster Processing); the
// operation owns execution (speed, power, passes, DPI, scan, overscan).
//
// Both report through operationsChanged(), which is the signal that already
// means "the planned job changed": it repaints the toolpath overlay and
// invalidates any validated plan. Nothing here is an Operation edit, but
// every consequence is the same one.
// ─────────────────────────────────────────────────────────────────────────

void ImageController::setRasterProcess(ObjectId objectId, const RasterProcessData& data)
{
    if (!m_doc) return;
    const LayerTreeNode* node = m_doc->nodeById(objectId);
    if (!node) return;

    std::optional<RasterProcessData> before;
    if (node->rasterProcess) before = *node->rasterProcess;

    auto cmd = std::make_unique<SetRasterProcessCommand>(
        m_doc, objectId, std::move(before), data, tr("Set Raster Processing"));
    cmd->execute();
    m_history.push(std::move(cmd));

    emit operationsChanged();
}

void ImageController::applyImagePreparation(ObjectId objectId,
                                           const std::vector<ImagePrepAdjustment>& adjustments,
                                           const RasterProcessData& raster)
{
    if (!m_doc) return;
    LayerTreeNode* node = m_doc->nodeById(objectId);
    if (!node) return;

    // The stack as it stands, in the same order the dialog listed it, so
    // ImagePrepAdjustment::sourceIndex resolves against the same sequence.
    std::vector<const LayerTreeNode*> existing;
    for (const auto& child : node->children) {
        if (child && child->isAdjustmentLayer())
            existing.push_back(child.get());
    }

    std::vector<std::unique_ptr<LayerTreeNode>> before;
    before.reserve(existing.size());
    for (const LayerTreeNode* child : existing)
        before.push_back(child->clone(/*preserveName=*/true));

    std::vector<std::unique_ptr<LayerTreeNode>> after;
    after.reserve(adjustments.size());
    for (const ImagePrepAdjustment& entry : adjustments) {
        if (!adjustments::isKnown(entry.data.type)) continue;

        std::unique_ptr<LayerTreeNode> adj;
        if (entry.sourceIndex >= 0
            && entry.sourceIndex < static_cast<int>(existing.size())) {
            // Reused: the mask the user painted on this adjustment and its
            // name survive a reorder or a parameter edit.
            adj = existing[entry.sourceIndex]->clone(/*preserveName=*/true);
        } else {
            adj = std::make_unique<LayerTreeNode>();
            adj->type = LayerTreeNode::Type::Adjustment;
            adj->name = adjustments::displayName(entry.data.type);
            adj->layer = std::make_shared<Layer>();
            adj->layer->name = adj->name;
            adj->layer->owner = adj.get();
            // Coordinate space only, no mask buffer: a clipped adjustment with
            // no mask applies everywhere, which is what a freshly added one
            // means. See ImageController::addAdjustmentLayer.
            const QRectF bounds = node->baseRenderImageBounds();
            adj->layer->setLogicalSize(bounds.isEmpty()
                ? m_doc->size : bounds.size().toSize());
        }
        adj->adjustment = std::make_shared<AdjustmentData>(entry.data);
        adj->visible = entry.visible;
        after.push_back(std::move(adj));
    }

    std::optional<RasterProcessData> beforeRaster;
    if (node->rasterProcess) beforeRaster = *node->rasterProcess;

    auto cmd = std::make_unique<ImagePreparationCommand>(
        m_doc, objectId, std::move(before), std::move(beforeRaster),
        std::move(after), raster, tr("Prepare Image for Engraving"));
    cmd->execute();
    m_history.push(std::move(cmd));

    const std::vector<LayerTreeNode*> flat = m_doc->flatten();
    for (std::size_t i = 0; i < flat.size(); ++i) {
        if (flat[i] == node) { emit layerChanged(static_cast<int>(i)); break; }
    }
    emit operationsChanged();
    emit imageChanged();
}
