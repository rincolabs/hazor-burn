#pragma once

#include <QSize>
#include <QSizeF>
#include <QPointF>
#include <QRect>
#include <QString>
#include <QTransform>
#include <QColor>
#include <algorithm>
#include <cmath>
#include <memory>
#include <set>
#include <vector>
#include "CanvasDisplayMode.hpp"
#include "LayerTreeNode.hpp"
#include "ObjectId.hpp"
#include "SelectionMask.hpp"
#include "operations/Operation.hpp"
#include "RenderScheduler.hpp"
#include "PerformanceConfig.hpp"
#include "GuideManager.hpp"
#include "color/ColorProfile.hpp"
#include "color/SoftProofSettings.hpp"

namespace cv { class Mat; }

class Document {
public:
    QString name = "My new document";
    // The canvas in PIXELS. This is the editor's internal coordinate grid:
    // layer rasters, tiles, selection, channels, guides, snapping and both
    // compositors are all denominated in it. Derived from physicalSizeMm ×
    // resolutionDpi at creation, and the authority for everything downstream.
    QSize size;
    // The RASTER resolution of that grid — how finely the physical work area
    // is sampled for editing, preview and export. NOT a statement about
    // physical extent: changing it with resampling off is a legitimate
    // operation that keeps every pixel and restates the physical size.
    double resolutionDpi = 300.0;
    QString colorMode = QStringLiteral("RGB Color");
    int bitDepth = 8;

    // ── Physical extent ──────────────────────────────────────
    // The work area in MILLIMETRES, and the primary truth about how big this
    // document physically is. `size` is a sampling of it; this is the thing
    // being sampled.
    //
    // Why it is stored rather than computed as size/dpi×25.4: that round trip
    // is lossy. 300 mm at 300 DPI is 3543.307 px, which `size` has to round to
    // 3543 — and 3543 px back at 300 DPI is 299.974 mm. Recomputing on every
    // query would let that drift compound across resolution changes, crops and
    // canvas resizes, so a job sent to a machine would be millimetre-accurate
    // only by luck. Keeping the nominal value the user asked for means preview
    // resolution can be changed freely without ever moving the work area.
    //
    // Invariant: physicalSizeMm is the nominal value when the user stated one
    // (New Document in mm/cm/in, or a future physical-size edit); it is
    // re-derived from `size` and `resolutionDpi` exactly when the PIXEL
    // dimensions change — Image Size with resampling, Canvas Size, crop —
    // because then the physical extent genuinely changed too. Call
    // syncPhysicalSizeFromPixels() from those paths, never per query.
    QSizeF physicalSizeMm;

    static constexpr double kMmPerInch = 25.4;

    // Pixel dimensions that sample `physicalSizeMm` at `dpi`. Returns an
    // invalid size when there is no physical extent recorded.
    static QSize pixelSizeForPhysical(const QSizeF& physicalMm, double dpi)
    {
        if (physicalMm.isEmpty() || dpi <= 0.0)
            return {};
        return QSize(
            std::max(1, static_cast<int>(std::lround(physicalMm.width() / kMmPerInch * dpi))),
            std::max(1, static_cast<int>(std::lround(physicalMm.height() / kMmPerInch * dpi))));
    }

    // Restates the physical extent from the current pixel grid. For callers
    // that changed `size` (or `resolutionDpi` while resampling): the new pixel
    // dimensions ARE the new physical truth there.
    void syncPhysicalSizeFromPixels()
    {
        if (size.isEmpty() || resolutionDpi <= 0.0)
            return;
        physicalSizeMm = QSizeF(size.width()  * kMmPerInch / resolutionDpi,
                                size.height() * kMmPerInch / resolutionDpi);
    }

    // Fills in physicalSizeMm for a document that carries none — a project
    // saved before the field existed, or one built from pixels alone. Never
    // overwrites a value that is already there.
    void ensurePhysicalSize()
    {
        if (physicalSizeMm.isEmpty())
            syncPhysicalSizeFromPixels();
    }

    // The canvas backdrop shown/composited beneath the layer stack where no
    // layer covers it — a "virtual" Background, not a pixel layer. It is
    // editable from Canvas Properties without creating or filling a layer, so
    // a brand new document still opens with an empty layer tree.
    // An invalid colour (or alpha 0) means no backdrop: the checkerboard shows
    // through instead, exactly like a document whose real layers are
    // transparent there. Baked into DocumentCompositor::composite()'s output
    // (export/flatten/Merge Visible); GPUViewport's live decorations draw it
    // separately, behind the reference grid, so the grid stays visible on an
    // otherwise-blank canvas.
    //
    // Defaults to invalid/no-backdrop, NOT white: this field only means
    // something for a brand-new document (set by
    // ImageController::initializeDocumentBackground from the New Document
    // dialog's choice). Opened images and loaded projects must keep whatever
    // transparency their real layers actually have — defaulting this to white
    // would silently paint over it.
    QColor backgroundColor;

    std::vector<std::unique_ptr<LayerTreeNode>> roots;
    int activeFlatIndex = 0;
    std::set<int> selectedFlatIndices;

    // The group the canvas is currently editing *inside* — the third piece of
    // selection state, independent of the other two:
    //
    //   activeFlatIndex / selectedFlatIndices  what is selected
    //   editingGroupId                         at which level of the hierarchy
    //
    // kInvalidObjectId means the document root: a click then resolves to a
    // top-level object or group, which is the Illustrator/Inkscape default.
    // Double-clicking a group descends (sets this to that group's id), so a
    // click inside now picks the group's own children; Esc ascends to the
    // group's parent. Nothing about the tree changes — it is purely which
    // level a canvas click is answered at.
    //
    // An ObjectId and not a flat index or a pointer, per the layer-reference
    // invariant: group/ungroup, reorder and undo all reshuffle flat indices,
    // and LayerTreeStateCommand reinstalls *clones* of the tree, which would
    // leave a pointer dangling. Always resolve it through editingGroup().
    ObjectId editingGroupId = kInvalidObjectId;

    // Nodes detached from the tree that still own live GL names. The code that
    // removes a layer runs in ImageController, which has no current GL context
    // and so cannot free them; destroying the node there would lose the names
    // for good. Park the node here instead and let the renderer reap it on the
    // next sync, when a context is current. Only nodes that are genuinely
    // being discarded belong here -- a node the caller reinserts (undo/redo,
    // reorder) keeps its textures and must not be retired.
    std::vector<std::unique_ptr<LayerTreeNode>> retiredNodes;

    float zoom = 1.0f;
    // The zoom an animated zoom is easing toward; equal to `zoom` whenever the
    // view is not mid-glide, which CanvasView::paintGL enforces once per frame
    // so no zoom writer has to maintain it. Content-resolution decisions key on
    // this rather than on `zoom` so an animated zoom only moves the viewport
    // transform: a shape layer is rasterized once, at the resolution the gesture
    // ends on, instead of once per eased frame.
    float zoomTarget = 1.0f;
    QPointF panOffset;

    SelectionMask selection;
    GuideManager guideManager;

    // ── Performance ──────────────────────────────────────────
    PerformanceConfig perfConfig;
    core::RenderScheduler scheduler;
    int tileSize() const { return perfConfig.tileSize; }

    // ── Cache generation (Phase 5) ───────────────────────────
    uint64_t compositionGeneration = 0;
    uint64_t displayGeneration = 0;
    uint64_t colorStateGeneration = 0;
    // Laser operations/toolpaths (CAM-ARCHITECTURE.md §A.5.1). Editing an
    // operation's power, reordering operations, or recomputing a toolpath
    // changes no pixels — bump ONLY this, never compositionGeneration,
    // or every power-slider drag would invalidate ProjectionCache/RenderCache
    // for nothing.
    uint64_t camGeneration = 0;

    // ── Laser operations (§C.5) ──────────────────────────────
    // A SEPARATE list from the layer tree, not operation nodes inside it
    // (feat-cam-arch.md §7): operations reorder independently of design
    // layers, and one tree cannot express two independent orderings of the
    // same objects. ORDER IS EXECUTION ORDER. Objects are referenced by
    // ObjectId (never a raw LayerTreeNode*), resolved through nodeById().
    std::vector<Operation> operations;
    // Project material selected in the Operation Flow panel (presets/
    // PresetTypes.hpp's MaterialId, stored as std::uint64_t so core/ stays
    // below presets/ in the dependency graph). 0 means no material selected.
    std::uint64_t materialId = 0;

    OperationId allocateOperationId() { return ++m_lastOperationId; }
    void ensureOperationIdAtLeast(OperationId id)
    {
        if (id > m_lastOperationId) m_lastOperationId = id;
    }

    // Deleting an object must leave no operation holding a dangling
    // reference (§C.5) — called from the SAME Command as the node removal
    // (ImageController) so undo restores both the node and its operation
    // membership together. Returns whether anything actually changed, so a
    // no-op removal does not bump camGeneration for nothing (§A.5.1).
    bool removeObjectFromOperations(ObjectId id)
    {
        bool changed = false;
        for (auto& op : operations) {
            auto& objs = op.objects;
            auto it = std::remove_if(objs.begin(), objs.end(),
                                     [id](const ObjectRef& r) { return r.id == id; });
            if (it != objs.end()) {
                objs.erase(it, objs.end());
                changed = true;
            }
        }
        if (changed) bumpCamViewGeneration();
        return changed;
    }

    // ── Canvas display mode — editor-only view state ──────────
    // Original vs CAM (core/CanvasDisplayMode.hpp). A pure visualization
    // toggle: it re-styles how vector objects are DRAWN and touches no
    // geometry, style, operation link or pixel. Intentionally NOT persisted
    // by ProjectFileService, like maskOverlayVisible below.
    CanvasDisplayMode displayMode = CanvasDisplayMode::Cam;

    // Set ONLY on the projection snapshot (ProjectionCache::makeSnapshot):
    // the CAM re-style belongs to the canvas, not to export, flatten, merge
    // or clone sampling, which all composite the live document where this
    // stays false. Two readers, both in the compositor: the skip that keeps
    // the projection from drawing what the canvas' vector pass is about to
    // draw, and the IMAGE object's bake — the engraving its preparation
    // produces, drawn instead of the photo (renderer/CamRasterBake.hpp).
    bool composeCamStyle = false;

    // Also set ONLY on the projection snapshot. The canvas draws its own
    // vector content, once, at SCREEN resolution, through
    // renderer/VectorRasterPass — so the projection must not draw it a second
    // time at document resolution underneath. Every other consumer of
    // DocumentCompositor (export, flatten, merge, clone sampling, thumbnail,
    // .hburn) leaves this false and gets the vector content composited in, from
    // that same rasterizer at its own resolution. Retires with the projection.
    bool canvasProjection = false;

    // An operation edit the CAM VIEW reads (membership, enabled, type,
    // colour, the operation list itself). In CAM mode that re-styles pixels,
    // so it is a composition change too; a power/speed edit is not and keeps
    // bumping camGeneration alone (architecture invariant 4).
    void bumpCamViewGeneration()
    {
        ++camGeneration;
        if (displayMode == CanvasDisplayMode::Cam)
            ++compositionGeneration;
    }

    // ── Mask overlay (rubylith) — editor-only view state ──────
    // On-demand red overlay for inspecting the active layer's mask. Off by
    // default; a pure visualization toggle that never touches mask data and is
    // intentionally NOT persisted by ProjectFileService.
    bool maskOverlayVisible = false;
    float maskOverlayOpacity = 0.5f;  // 0..1, default 50%

    // Monotonic object ids. Never reused — m_lastObjectId is primed to the max
    // id seen on load (see ensureObjectIdAtLeast(), called from
    // ProjectFileService) so a freshly created object after a load can never
    // collide with a restored one.
    ObjectId allocateObjectId() { return ++m_lastObjectId; }
    void ensureObjectIdAtLeast(ObjectId id)
    {
        if (id > m_lastObjectId) m_lastObjectId = id;
    }

    cv::Mat selectionMaskForLayer(int layerWidth, int layerHeight,
                                  const QTransform& layerTransform) const;

    std::vector<LayerTreeNode*> flatten() const
    {
        std::vector<LayerTreeNode*> out;
        LayerTreeNode::flatten(roots, out, 0);
        return out;
    }

    LayerTreeNode* nodeAt(int flatIndex) const
    {
        return LayerTreeNode::findByFlatIndex(roots, flatIndex);
    }

    // MANY flat indices, one walk. nodeAt() per index is O(selection ×
    // document), and the selection overlay resolves every selected index on
    // every animated frame — with a few thousand objects selected (what a
    // vector import leaves behind) that product is what stalls the canvas.
    // Order follows the index order; an out-of-range index is skipped rather
    // than yielding a null entry.
    std::vector<LayerTreeNode*> nodesAt(const std::set<int>& flatIndices) const
    {
        std::vector<LayerTreeNode*> out;
        if (flatIndices.empty())
            return out;
        const auto flat = flatten();
        out.reserve(flatIndices.size());
        for (int index : flatIndices) {
            if (index >= 0 && index < static_cast<int>(flat.size()))
                out.push_back(flat[index]);
        }
        return out;
    }

    // Stable-identity lookup (CAM-ARCHITECTURE.md §C.3), for Operation
    // references (ObjectRef holds an ObjectId, not a flat index — the whole
    // point is surviving a reorder). Linear in node count; fine at
    // CAM-planning cadence (plan/validate/compile), not meant for a per-frame
    // hot path.
    LayerTreeNode* nodeById(ObjectId id) const
    {
        if (id == kInvalidObjectId) return nullptr;
        for (auto* node : flatten()) {
            if (node->id == id) return node;
        }
        return nullptr;
    }

    int flatCount() const
    {
        return static_cast<int>(flatten().size());
    }

    LayerTreeNode* activeNode() const
    {
        return nodeAt(activeFlatIndex);
    }

    Layer* activeLayer() const
    {
        auto* node = activeNode();
        // Adjustment nodes carry a Layer too (mask storage + coordinate
        // space); pixel tools stay blocked by their own node-type gates.
        if (node && (node->type == LayerTreeNode::Type::Layer
                     || node->type == LayerTreeNode::Type::Adjustment))
            return node->layer.get();
        return nullptr;
    }

    int layerCount() const
    {
        int count = 0;
        auto flat = flatten();
        for (auto* node : flat) {
            if (node->type == LayerTreeNode::Type::Layer)
                ++count;
        }
        return count;
    }

    Layer* layerAtFlat(int flatIndex) const
    {
        auto* node = nodeAt(flatIndex);
        if (node && (node->type == LayerTreeNode::Type::Layer
                     || node->type == LayerTreeNode::Type::Adjustment))
            return node->layer.get();
        return nullptr;
    }

    std::unique_ptr<LayerTreeNode> takeNodeAt(int flatIndex)
    {
        auto* node = nodeAt(flatIndex);
        if (!node) return nullptr;

        auto detach = [](std::vector<std::unique_ptr<LayerTreeNode>>& siblings,
                         LayerTreeNode* target) -> std::unique_ptr<LayerTreeNode> {
            for (auto it = siblings.begin(); it != siblings.end(); ++it) {
                if (it->get() == target) {
                    auto ptr = std::move(*it);
                    siblings.erase(it);
                    return ptr;
                }
            }
            return nullptr;
        };

        // Removing a Single-Layer-Mode adjustment changes only its parent layer's
        // adjustment BAKE — the parent's own pixels/mask/layer-style (its styled
        // base) are untouched. Invalidate just the bake, NOT the styled base:
        // invalidateEffects() would mark styledBaseTextureOutdated and force the
        // expensive layer-style blur to re-run synchronously on the UI thread in
        // syncLayersToGpu (froze the app when clipping/removing an adjustment on a
        // large styled layer). Invalidate before detaching (detach clears parent).
        auto invalidateLayerParent = [](LayerTreeNode* taken) {
            if (taken && taken->parent
                && taken->parent->type == LayerTreeNode::Type::Layer) {
                taken->parent->thumbnailDirty = true;
                taken->parent->invalidateEffectedBake();
            }
        };

        if (node->parent) {
            invalidateLayerParent(node);
            if (auto ptr = detach(node->parent->children, node)) {
                ptr->parent = nullptr;
                return ptr;
            }
        }

        if (auto ptr = detach(roots, node)) {
            ptr->parent = nullptr;
            return ptr;
        }

        // Fallback for stale parent pointers after complex reorders.
        std::vector<std::vector<std::unique_ptr<LayerTreeNode>>*> stacks;
        for (auto& root : roots) {
            if (root && !root->children.empty())
                stacks.push_back(&root->children);
        }

        while (!stacks.empty()) {
            auto* siblings = stacks.back();
            stacks.pop_back();
            if (!siblings) continue;
            for (auto it = siblings->begin(); it != siblings->end(); ++it) {
                if (it->get() == node) {
                    auto ptr = std::move(*it);
                    siblings->erase(it);
                    if (ptr) ptr->parent = nullptr;
                    return ptr;
                }
                if ((*it) && !(*it)->children.empty())
                    stacks.push_back(&(*it)->children);
            }
        }

        return nullptr;
    }

    int insertNodeAt(int flatIndex, std::unique_ptr<LayerTreeNode> newNode)
    {
        if (!newNode) return -1;

        // Mint ids for this subtree before it enters the tree — the single
        // choke point every insertion path goes through (new layer/group/
        // adjustment, paste, undo re-insert, reorder). A node that already
        // carries a valid id (undo restoring a removed node; a clone made
        // with preserve semantics) is left untouched, so re-insertion never
        // reallocates. A node with no id yet (freshly constructed, or
        // explicitly cleared by clearIdsRecursive() for a duplicate/paste)
        // gets one here, exactly once (§C.3).
        std::vector<LayerTreeNode*> pending{newNode.get()};
        while (!pending.empty()) {
            LayerTreeNode* n = pending.back();
            pending.pop_back();
            if (n->id == kInvalidObjectId)
                n->id = allocateObjectId();
            for (auto& child : n->children)
                if (child) pending.push_back(child.get());
        }

        if (flatIndex >= flatCount() || flatIndex < 0) {
            newNode->parent = nullptr;
            roots.push_back(std::move(newNode));
            return flatCount() - 1;
        }

        auto* target = nodeAt(flatIndex);
        if (!target) {
            newNode->parent = nullptr;
            roots.push_back(std::move(newNode));
            return flatCount() - 1;
        }

        // Only adjustment layers may nest under a Layer node (Single Layer
        // Mode). Any other node aimed inside a layer's child list is
        // redirected to insert above that layer instead — this keeps every
        // insertion path (reorder, undo/redo, paste, new layer) free of
        // invalid nesting.
        if (newNode->type != LayerTreeNode::Type::Adjustment) {
            while (target->parent
                   && target->parent->type == LayerTreeNode::Type::Layer)
                target = target->parent;
        }

        auto& siblings = target->parent ? target->parent->children : roots;
        for (auto it = siblings.begin(); it != siblings.end(); ++it) {
            if (it->get() == target) {
                LayerTreeNode* inserted = newNode.get();
                newNode->parent = target->parent;
                // Joining a Layer node's child list (Single-Layer-Mode
                // adjustments) changes only that layer's adjustment BAKE, not its
                // styled base (its own pixels/mask/layer-style). Invalidate the
                // bake only — invalidateEffects() would force the layer-style blur
                // to re-run on the UI thread in syncLayersToGpu (froze the app when
                // clipping an adjustment onto a large styled layer).
                if (target->parent
                    && target->parent->type == LayerTreeNode::Type::Layer) {
                    target->parent->thumbnailDirty = true;
                    target->parent->invalidateEffectedBake();
                }
                siblings.insert(it, std::move(newNode));
                // The actual flat position can differ from `flatIndex` when
                // the insert was redirected out of a layer's child list.
                auto flat = flatten();
                for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
                    if (flat[i] == inserted)
                        return i;
                }
                return flatIndex;
            }
        }

        // Defensive fallback: if target's sibling list changed unexpectedly.
        newNode->parent = nullptr;
        roots.push_back(std::move(newNode));
        return flatCount() - 1;
    }

    // ── Editing context (hierarchical selection level) ───────

    // The group canvas clicks are currently resolved inside, or nullptr for
    // the document root. Also self-heals: a context whose group has been
    // ungrouped, deleted or undone away resolves to nullptr, and the stored id
    // is cleared so the stale value cannot linger.
    LayerTreeNode* editingGroup() const
    {
        if (editingGroupId == kInvalidObjectId) return nullptr;
        auto* node = nodeById(editingGroupId);
        if (!node || !node->isSelectionContainer()) {
            const_cast<Document*>(this)->editingGroupId = kInvalidObjectId;
            return nullptr;
        }
        return node;
    }

    // Enters `group` (nullptr / a non-group clears back to the root).
    void setEditingGroup(const LayerTreeNode* group)
    {
        editingGroupId = (group && group->isSelectionContainer())
            ? group->id : kInvalidObjectId;
    }

    // Leaves the current context for its parent. Returns false when already at
    // the root, which is what tells Esc to clear the selection instead.
    //
    // A top-level Layer container is also a refusal, and deliberately so: the
    // root is where objects sit in front of or behind whole layers, which is
    // what makes "leave a layer for the root" a meaningless place to be.
    // Inkscape states the same rule, with the same reasoning, in
    // sp_select_context_up_one_layer().
    bool exitEditingGroup()
    {
        auto* group = editingGroup();
        if (!group) return false;
        if (!group->parent && group->isSelectionTransparent()) return false;
        setEditingGroup(group->parent);
        return true;
    }

    // Keeps the context no deeper than the node the user just selected: an
    // object selected from the layer panel (or by Ctrl+click) can live outside
    // the current group entirely, and leaving a stale context behind would make
    // the next plain canvas click jump the selection back into the old group.
    // The context becomes the selected node's parent chain — the shallowest
    // container that still holds it.
    void syncEditingGroupTo(const LayerTreeNode* node)
    {
        if (!node) { editingGroupId = kInvalidObjectId; return; }
        auto* group = editingGroup();
        if (group && (node == group || node->isDescendantOf(group)))
            return;   // still inside the current context, leave it alone
        setEditingGroup(node->parent);
    }

    // ── Multi-selection ──────────────────────────────────────

    bool isSelected(int idx) const
    {
        return selectedFlatIndices.count(idx) > 0;
    }

    // THE selection invariant: no selected node may have a selected ancestor.
    //
    // Inkscape enforces it inside the selection itself (ObjectSet::add refuses
    // an object whose ancestor is in the set, and drops the descendants of one
    // being added), so no consumer has to remember. Hazor used to enforce it
    // in the consumers instead — ImageController's selectionRoots() and
    // MainWindow::currentTransformTarget() implemented the same rule twice —
    // which left the rule optional for anything new: a loop over the raw
    // indices would apply a group's transform to the group AND to its own
    // child, i.e. twice, or count one object as two for an average.
    //
    // Both halves of Inkscape's rule reduce to this one pass: whichever of an
    // ancestor and a descendant arrives last, the surviving set is the
    // ancestor. `activeFlatIndex` is pulled back onto a surviving member,
    // because it is what the panels and the Properties page read.
    void normalizeSelection()
    {
        if (selectedFlatIndices.size() < 2) return;

        const auto flat = flatten();
        std::set<const LayerTreeNode*> selected;
        for (int idx : selectedFlatIndices) {
            if (idx >= 0 && idx < static_cast<int>(flat.size()))
                selected.insert(flat[idx]);
        }

        std::set<int> kept;
        for (int idx : selectedFlatIndices) {
            if (idx < 0 || idx >= static_cast<int>(flat.size())) continue;
            const LayerTreeNode* node = flat[idx];
            if (!node) continue;
            bool ancestorSelected = false;
            for (auto* p = node->parent; p; p = p->parent) {
                if (selected.count(p)) { ancestorSelected = true; break; }
            }
            if (!ancestorSelected)
                kept.insert(idx);
        }
        if (kept.size() == selectedFlatIndices.size()) return;

        selectedFlatIndices = std::move(kept);
        if (selectedFlatIndices.empty())
            activeFlatIndex = -1;
        else if (selectedFlatIndices.count(activeFlatIndex) == 0)
            activeFlatIndex = *selectedFlatIndices.rbegin();
    }

    void selectNode(int idx, bool addToSelection = false)
    {
        if (addToSelection) {
            if (selectedFlatIndices.count(idx)) {
                selectedFlatIndices.erase(idx);
                // Keep activeFlatIndex on some selected layer if available
                if (selectedFlatIndices.empty())
                    activeFlatIndex = -1;
                else if (selectedFlatIndices.count(activeFlatIndex) == 0)
                    activeFlatIndex = *selectedFlatIndices.rbegin();
            } else {
                selectedFlatIndices.insert(idx);
                activeFlatIndex = idx;
                normalizeSelection();
            }
        } else {
            selectedFlatIndices.clear();
            activeFlatIndex = idx;
            if (idx >= 0)
                selectedFlatIndices.insert(idx);
        }
    }

    void deselectAll()
    {
        selectedFlatIndices.clear();
        activeFlatIndex = -1;
    }

    void selectRange(int from, int to)
    {
        if (from > to) std::swap(from, to);
        selectedFlatIndices.clear();
        for (int i = from; i <= to; ++i)
            selectedFlatIndices.insert(i);
        activeFlatIndex = to;
        // A range spans whole subtrees: shift-clicking across a group picks up
        // the group and everything inside it, and only the group survives.
        normalizeSelection();
    }

    std::vector<int> selectedList() const
    {
        return {selectedFlatIndices.begin(), selectedFlatIndices.end()};
    }

    ColorProfile colorProfile() const
    {
        return m_colorProfile;
    }

    void setColorProfile(const ColorProfile& profile)
    {
        m_colorProfile = profile.isValid() ? profile : ColorProfile::invalid();
        invalidateDisplayCache();
    }

    ColorProfileSource profileSource() const
    {
        return m_profileSource;
    }

    void setProfileSource(ColorProfileSource source)
    {
        m_profileSource = source;
        if (m_colorProfile.isValid())
            m_colorProfile.setSource(source);
        invalidateDisplayCache();
    }

    bool isColorManaged() const
    {
        return m_colorProfile.isValid();
    }

    void invalidateDisplayCache()
    {
        ++displayGeneration;
    }

    void markColorStateDirty()
    {
        ++colorStateGeneration;
    }

    // ── Soft proof (View > Proof Colors) — display-only preview state ─────
    // Not a destructive op: it never touches pixels or the document profile,
    // only how the composite is transformed for the monitor. Toggling it just
    // invalidates the display cache so the canvas re-derives its display image.
    const SoftProofSettings& softProofSettings() const { return m_softProof; }

    void setSoftProofSettings(const SoftProofSettings& proof)
    {
        m_softProof = proof;
        invalidateDisplayCache();
    }

    bool softProofEnabled() const
    {
        return m_softProof.enabled && m_softProof.proofProfile.isValid();
    }

    void setSoftProofEnabled(bool enabled)
    {
        if (m_softProof.enabled == enabled)
            return;
        m_softProof.enabled = enabled;
        invalidateDisplayCache();
    }

private:
    ObjectId m_lastObjectId = 0;
    OperationId m_lastOperationId = 0;

    ColorProfile m_colorProfile = ColorProfile::sRgb();
    ColorProfileSource m_profileSource = ColorProfileSource::GeneratedDefault;
    SoftProofSettings m_softProof;
};
