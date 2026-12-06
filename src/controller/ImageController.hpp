#pragma once

#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QRectF>
#include <QColor>
#include <QSize>
#include <QHash>
#include <QStringList>
#include <memory>
#include <string>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>
#include <atomic>
#include "core/Document.hpp"
#include "core/Clipboard.hpp"
#include "operations/Operation.hpp"
#include "core/LayerEffect.hpp"
#include "presets/PresetTypes.hpp"
#include "controller/CommandHistory.hpp"
#include "trace/ImageTracer.hpp"
#include "transform/ObjectArray.hpp"
#include "transform/TestGrid.hpp"

// One entry of the adjustment stack the Prepare Image dialog hands back.
// `sourceIndex` points into the object's ORIGINAL clipped adjustment children
// (-1 for a newly added one), which is what lets an existing adjustment keep
// its mask and its name across an Apply that reordered the stack.
struct ImagePrepAdjustment {
    AdjustmentData data;
    bool visible = true;
    int sourceIndex = -1;
};
#include "text/TextTypes.hpp"
#include "core/ShapeTypes.hpp"
#include "shape/PathOps.hpp"
#include "tools/ToolCall.hpp"
#include "async/AsyncJob.hpp"
#include "agent/AgentConfig.hpp"
#include "color/ColorProfile.hpp"
#include "smartobject/SmartObjectRenderService.hpp"

namespace cv { class Mat; }
namespace nlohmann { class json; }
class ImageGenProvider;
class DocumentContainer;
class LayerTreeNode;
struct InpaintResult;
struct InpaintError;
struct GradientApplication;

enum class ResizeInterpolation {
    Nearest,
    Bilinear,
    Bicubic,
    BicubicAutomatic,
    Lanczos
};

enum class CanvasAnchor {
    TopLeft,
    TopCenter,
    TopRight,
    MiddleLeft,
    Center,
    MiddleRight,
    BottomLeft,
    BottomCenter,
    BottomRight
};

struct ImageResizeOptions {
    QSize targetSize;
    bool resampleImage = true;
    bool scaleStyles = true;
    ResizeInterpolation interpolation = ResizeInterpolation::BicubicAutomatic;
    bool updateResolution = false;
    double resolutionDpi = 300.0;
};

struct CanvasResizeOptions {
    QSize targetSize;
    CanvasAnchor anchor = CanvasAnchor::Center;
    QColor extensionColor = Qt::transparent;
    bool fillExtension = false;
};

class ImageController : public QObject {
    Q_OBJECT

public:
    explicit ImageController(QObject* parent = nullptr);
    ~ImageController() override;

    void setDocument(Document* doc);
    Document* document() const { return m_doc; }
    CommandHistory& history() { return m_history; }

    // ── Smart Objects ────────────────────────────────────────────────────
    // The .hburn this controller's document belongs to, and which document of it
    // this controller edits. Needed to resolve a Smart Object's docId; the
    // container is shared (never owned) so the controller cannot outlive-dangle
    // on it.
    void setDocumentContainer(std::shared_ptr<DocumentContainer> container,
                              const SmartObjectDocId& docId);
    DocumentContainer* documentContainer() const { return m_container.get(); }
    const std::shared_ptr<DocumentContainer>& documentContainerPtr() const { return m_container; }
    const SmartObjectDocId& documentId() const { return m_docId; }

    // Re-renders every STALE instance of `docId` anywhere in the container,
    // then — once each render commits — chains to the documents those instances
    // live in. The cascade is chained BY COMMIT, not merely ordered at
    // enqueue time: if the outer document rendered concurrently with the inner
    // one, its snapshot would still hold the inner instance's old pixels and it
    // would bake stale content. Both outcomes of that race are bad (re-render
    // thrash with a visible flash, or a permanently stale instance), so the
    // next level is only scheduled after the previous one has committed.
    // `force` re-renders even instances that look up to date — used when the
    // user explicitly commits content and expects to see it propagate now.
    void refreshSmartObjectInstances(const SmartObjectDocId& docId, bool force = false);
    // Every document in the container. `afterLoad` marks the pass as "this is
    // regenerating what is already on disk", so its commits do not flag any
    // document as unsaved.
    void refreshAllSmartObjectInstances(bool afterLoad = false);

    // Commits the isolated working copy a content tab has been editing into the
    // document it stands for, and pushes it through to every instance at once.
    // This — not an edit in the content tab — is the moment the project's
    // content actually changes; the caller is what marks the project unsaved.
    // False when `docId` has no open edit session, or no stored document.
    bool commitSmartObjectEditSession(const SmartObjectDocId& docId);

    // The payload of the instance at `flatIndex`, or null when that layer is
    // not a Smart Object. Returned as shared_ptr<const ...>: callers read it,
    // they never mutate through it (see SmartObjectData.hpp).
    std::shared_ptr<const SmartObjectData> smartObjectDataAt(int flatIndex) const;
    SmartObjectDocId smartObjectDocIdAt(int flatIndex) const;
    // How many instances in the whole container display the same document as
    // the instance at `flatIndex` (for the Properties page). 0 when not a
    // Smart Object.
    int smartObjectInstanceCountAt(int flatIndex) const;
    // Resolved absolute path of a Linked instance, empty otherwise.
    QString smartObjectLinkedPathAt(int flatIndex) const;

    // Moves the selected nodes into a NEW document in the container and leaves
    // a single instance in their place, as one undo step. Returns the
    // instance's flat index, or -1.
    int convertToSmartObject(const std::vector<int>& flatIndices);
    // Places another .hburn as a Smart Object. Embedded imports a private copy of
    // its documents into this container; Linked keeps referencing the file.
    int placeEmbeddedDocument(const QString& path);
    int placeLinkedDocument(const QString& path);

    // Duplicates the instance with an INDEPENDENT copy of its document (fresh
    // docId), as opposed to Ctrl+J, which shares the same document. A Linked
    // instance's copy comes back Embedded: a private copy is the only form of
    // "independent" when the content lives in someone else's file.
    int newSmartObjectViaCopy(int flatIndex);
    // Replaces the content every instance of this document shows. On a Linked
    // instance it is a relink; on an Embedded one the stored document is
    // swapped under the same docId, so all instances follow at once.
    bool replaceSmartObjectContents(int flatIndex, const QString& path);
    // Re-points a Linked instance at another file.
    bool relinkSmartObject(int flatIndex, const QString& path);
    // "Update Modified Content": re-reads a Linked file and re-renders. There
    // is no file watcher anywhere in Hazor, so this is the explicit refresh.
    bool updateSmartObjectContent(int flatIndex);
    // Storage conversion. These move documents between containers and change
    // what gets persisted — they are not payload swaps, which is why they are
    // three operations and not one flag.
    bool convertSmartObjectToLinked(int flatIndex, const QString& path);
    bool convertSmartObjectToEmbedded(int flatIndex);

    Layer* activeLayer() const;
    int activeLayerIndex() const { return m_doc ? m_doc->activeFlatIndex : -1; }
    void deselectActive() { setActiveNode(-1); }

    void newLayer();
    // Seeds a brand-new, still empty document with its canvas backdrop colour
    // (`fill`; an invalid colour means transparent) — Document::backgroundColor,
    // not a layer, so the document opens with an empty layer tree and an empty
    // Undo history. Leaves the document with nothing selected. No-op on a
    // document that already has a layer.
    void initializeDocumentBackground(const QColor& fill);
    // The Properties colour picker previews without adding history entries;
    // accepting it records one undoable change from `before` to `after`.
    void previewDocumentBackgroundColor(const QColor& color);
    void setDocumentBackgroundColor(const QColor& before, const QColor& after);
    void newGroup();
    // Dissolves the selected Group node(s) (or the active node when it is a
    // group), promoting their children into the group's parent at the same
    // visual slot. One atomic LayerTreeStateCommand so undo restores the group.
    void ungroupSelectedNodes();
    // Creates an adjustment layer (adjustmentType is an id from
    // adjustments::registry(), e.g. "grayscale") above the active node, or at
    // the top of the stack when nothing is selected. Names follow the
    // incremental pattern "Grayscale", "Grayscale 2", ...
    // `initialParams` seeds the adjustment payload; empty means the
    // adjustment's own defaults.
    void addAdjustmentLayer(const QString& adjustmentType,
                            const QVariantMap& initialParams = {});
    // Single Layer Mode: nests an adjustment under a Pixel/Text/Shape layer so
    // it only affects that layer's render; the adjustment's mask is re-mapped
    // from document space into the target layer's pixel space.
    void moveAdjustmentToLayer(int adjFlatIndex, int targetLayerFlatIndex);
    // Back to Normal Mode: detaches the adjustment from its parent layer and
    // re-inserts it into the stack at insertFlatIndex (mask re-mapped to
    // document space).
    void moveAdjustmentToStack(int adjFlatIndex, int insertFlatIndex);

    // ── Adjustment params editing (Curves editor) ──
    // Live, undo-less param update while dragging: replaces the node's
    // adjustment params, invalidates the cache and repaints. The editor pushes a
    // single AdjustmentParamsCommand on gesture commit.
    void updateAdjustmentParamsLive(int flatIndex, const QVariantMap& params);
    // Commit one history step: `before`/`after` are full param maps captured by
    // the editor around the gesture. Applies `after` and pushes the command.
    void commitAdjustmentParams(int flatIndex, const QVariantMap& before,
                                const QVariantMap& after, const QString& label);
    // Brackets a live composite drag so the canvas renders through the GPU
    // per-layer compositor (fast) instead of a full CPU projection recomposite
    // every frame, and the layer panel holds its last frame instead of re-baking
    // thumbnails per step. The editor calls true on gesture begin, false on
    // commit. Also used by the Layer Styles dialog's slider drags, which mutate
    // the composite per frame in exactly the same way.
    void setAdjustmentLiveEdit(bool active) {
        m_liveCompositeEdit = active;
        emit adjustmentLiveEditChanged(active);
        // A style bake still running when the gesture ENDS is a wait the user
        // should see; one in the middle of the gesture must not raise a modal
        // dialog over the slider being dragged.
        updateStyleBakeProgress();
    }

    // Renderer → UI: a layer-style bake (StyleBakePool) started or finished.
    // Wired from CanvasView. Not every bake is a wait worth reporting, so this
    // only surfaces
    // the app's delayed progress dialog while a Layer Styles edit is waiting
    // for its result and no live gesture is in progress. The 220 ms delay in
    // MainWindow::beginProgressDelayed keeps it invisible on layers whose bake
    // is quick.
    void setStyleBakeBusy(bool busy);
    void removeNode(int flatIndex);
    void duplicateNode(int flatIndex);
    void renameNode(int flatIndex, const QString& name);
    void setActiveNode(int flatIndex);
    void setMultiSelectNode(int flatIndex, bool addToSelection);
    void selectNodeRange(int fromFlat, int toFlat);
    void selectAllNodes();
    void removeSelectedNodes();
    void setSelectedIndices(const std::set<int>& indices);
    std::vector<int> selectedIndices() const;
    void setNodeTransforms(const std::vector<int>& flatIndices,
                           const std::vector<QTransform>& newTransforms,
                           const std::vector<QTransform>& oldTransforms,
                           const QString& name = QString());
    int addGuide(GuideOrientation orientation, qreal position);
    void moveGuide(int index, qreal position, qreal oldPosition);
    void removeGuide(int index);
    void clearGuides();
    void setNodeOpacity(int flatIndex, float opacity);
    void beginNodeOpacity(int flatIndex);
    void previewNodeOpacity(int flatIndex, float opacity);
    void commitNodeOpacity(int flatIndex, float opacity);
    // Fill Opacity — the layer's own content, leaving its layer styles at full
    // strength (LayerTreeNode::fillOpacity, docs/RENDER-PIPELINE.md §4.7). Same
    // four-call shape as opacity, so a drag is one history step: begin on
    // press, preview per step, commit on release. A Group has no Fill and these
    // are no-ops on one.
    void setNodeFillOpacity(int flatIndex, float fillOpacity);
    void beginNodeFillOpacity(int flatIndex);
    void previewNodeFillOpacity(int flatIndex, float fillOpacity);
    void commitNodeFillOpacity(int flatIndex, float fillOpacity);
    void setNodeVisibility(int flatIndex, bool visible);
    // Solo/isolate (Alt+Click eye): hides every node outside the target's branch
    // (ancestors + the target subtree) and force-shows its ancestors so it
    // composites; a second call restores the snapshot. Transient view state, not
    // pushed to undo — reversible by toggling again.
    void toggleSoloVisibility(int flatIndex);
    bool isSoloVisibilityActive() const { return m_soloActive; }
    void setNodeBlendMode(int flatIndex, BlendMode mode);
    // A Group's compositing model (Isolated / Pass Through). Shares the blend
    // mode's control and history label because the two are one choice — see
    // LayerTreeNode::GroupBlendMode. No-op on non-Group nodes.
    void setNodeGroupBlendMode(int flatIndex, LayerTreeNode::GroupBlendMode mode);
    // ── Clipping masks (LayerTreeNode::clipped) ──
    // A clipped Layer node draws only where the base layer below it is opaque.
    // Pure composite state: nothing is baked, so one history step is a flag flip
    // per node. One Ctrl+Alt+G toggle, so one entry point:
    //  - a clipped layer in the selection  → release it
    //  - a base with a run clipped to it   → release the whole run
    //  - anything else with a base below   → clip it
    // Nodes without a resolvable base (the bottom of a container, a group below)
    // are skipped; canCreateClippingMask reports that so the UI can grey out.
    void toggleClippingMask(const std::vector<int>& flatIndices);
    bool isClippingMask(int flatIndex) const;       // the node is clipped
    bool isClippingMaskBase(int flatIndex) const;   // a run is clipped to it
    bool canCreateClippingMask(int flatIndex) const;

    // Editing locks. setNodesLockBit toggles one LockFlag bit across a
    // (multi-)selection to a consistent on/off state; setNodeLockFlags sets the
    // full flag set on a single node. Both record one undoable history step.
    void setNodesLockBit(const std::vector<int>& flatIndices, int flagBit, bool on);
    void setNodeLockFlags(int flatIndex, int newFlags);
    void previewLayerEffects(int flatIndex, const std::vector<LayerEffect>& effects);
    void commitLayerEffects(int flatIndex,
                            const std::vector<LayerEffect>& beforeEffects,
                            const std::vector<LayerEffect>& afterEffects);
    // Layer-style clipboard (non-destructive; routed through commitLayerEffects
    // so each carries undo + Lock-All gating).
    void copyLayerEffects(int flatIndex);       // store the node's effects
    void pasteLayerEffects();                    // apply to every selected node
    void clearLayerEffects(int flatIndex);       // remove all effects
    void toggleAllLayerEffects(int flatIndex);   // enable/disable the whole stack
    bool hasCopiedEffects() const { return !m_copiedEffects.empty(); }
    void reorderNode(int fromFlat, int toFlat);
    void moveNodeIntoGroup(int nodeFlatIndex, int groupFlatIndex);

    // ── Hierarchy, organization and vector operations ───────
    // (ImageController_Vector.cpp)
    //
    // Every one of these is a single history step: one logical action the user
    // took is one Undo, no matter how many nodes it rearranged or how many
    // paths it rewrote. They all go through LayerTreeStateCommand, whose
    // snapshots are copy-on-write, so grouping or reordering a heavy document
    // costs no pixel copies.

    // Hierarchical selection context (Document::editingGroupId). Entering a
    // group changes only which level a canvas click resolves at — never the
    // tree, never the selection's membership — so these are deliberately NOT
    // undoable: Undo should not replay navigation.
    void enterGroup(int groupFlatIndex);
    void exitGroup();
    // Puts the context in step with a selection made somewhere that does not
    // speak in hierarchy levels (the layer panel, Ctrl+click, a tool).
    void syncEditingGroupToSelection();
    int editingGroupFlatIndex() const;

    // Creates an empty Layer container (a Group whose role is
    // LayerTreeNode::GroupRole::Layer) at the top of the document root, and
    // makes it the editing context. Organization, not a unit: clicks are
    // answered by what is inside it and it never becomes the selection itself.
    void newLayerContainer();
    // Ctrl+G. Groups the selection — including nested groups, which the older
    // newGroup() path silently skipped — into one new Group placed at the
    // topmost selected node's slot, preserving each member's visual placement
    // even when they came from different parents.
    void groupSelectedNodes();
    // Promotes the selection out of its enclosing group into that group's
    // parent, keeping visual placement. The group itself survives if other
    // children remain.
    void moveSelectedNodesOutOfGroup();
    // Reparents the selection into `targetFlatIndex` (a Group), or to the
    // document root when it is < 0. Visual placement preserved.
    void moveSelectedNodesToParent(int targetFlatIndex);

    // Stacking order within each node's own parent.
    enum class OrderCommand { BringToFront, BringForward, SendBackward, SendToBack };
    void reorderSelectedNodes(OrderCommand command);

    // Layer-panel drag & drop onto a gap in the stack. `toFlat` is a drop
    // cursor in the CURRENT flat order with insertNodeAt's meaning — "land
    // immediately above whatever sits there" — and the selection follows it,
    // reparenting if the drop point belongs to a different container.
    //
    // reorderNode() is the single-node counterpart and stays as it is. It
    // cannot serve a multi-selection: it pushes one history entry per node, so
    // undoing a four-object drag would take four Ctrl+Z and would step through
    // intermediate documents the user never saw.
    void reorderSelectedNodesTo(int toFlat);

    // Even spacing across the selection's extent. Centres mode equalises the
    // distance between object centres; Gaps mode equalises the empty space
    // between their edges, which is what "distribute" means for objects of
    // differing size.
    enum class DistributeMode {
        HorizontalCentres, VerticalCentres, HorizontalGaps, VerticalGaps
    };
    void distributeSelectedNodes(DistributeMode mode);

    // ── Path operations on the vector selection ──
    // Combine is NOT Union: it makes one compound object out of many contours
    // and leaves the areas alone. Break Apart is its inverse.
    void combineSelectedPaths();
    void breakApartSelectedPaths();
    // Union / Difference / Intersection / Exclusion. For the order-sensitive
    // ops the BOTTOM-most selected object is the subject and everything above
    // it operates on it — the same stacking rule Inkscape and Illustrator use,
    // so "what gets subtracted" is predictable from the layer panel.
    void applyBooleanOperation(pathops::BooleanOp op);
    // Division cuts the bottom object's AREA into independent filled regions;
    // Cut Path cuts its CONTOURS and keeps the pieces as (open) paths.
    void divideSelectedPaths();
    void cutSelectedPaths();

    // ── Offset Shapes ──
    // A contour parallel to the selection's silhouette — the "grow the artwork
    // into a cuttable body" gesture a keychain is made of. The geometry is
    // pathops::offsetShapes(); what lives here is the DOCUMENT half: where the
    // new outline lands in the stack, whether the artwork survives it, and what
    // happens to the operations that were cutting the artwork.
    struct OffsetRequest {
        pathops::OffsetParams params;
        // Off by default, as in every editor that has this command: the
        // artwork is normally what gets engraved INSIDE the outline, so
        // consuming it would destroy half the part.
        bool deleteOriginals = false;
    };
    bool offsetSelectedPaths(const OffsetRequest& request);
    // The same geometry with nothing applied: no nodes, no history, no
    // signals. This is what the dialog's live preview draws, so it has to be
    // callable on every parameter change.
    pathops::OffsetResult previewSelectedPathOffset(
        const pathops::OffsetParams& params) const;
    // Offset needs ONE shape, unlike the booleans' two.
    bool canOffsetSelection() const;
    // Freezes parametric primitives into plain editable paths.
    void convertSelectionToPaths();
    // Reverses path direction — which for CAM decides which way the head
    // travels around the contour.
    void reverseSelectedPaths();

    // ── Array ──
    // Replicates the selection across the material: the "one part becomes a
    // sheet of parts" gesture. Where the copies go is objarray::buildPlan()
    // (pure arithmetic in millimetres); what lives here is the DOCUMENT half —
    // cloning the subtrees, placing them, and the one thing that makes this a
    // tool rather than a repeated Ctrl+J:
    //
    // THE OPERATION MEMBERSHIPS ARE MIRRORED, NEVER DECIDED. An object may
    // belong to several operations at once (a Cut for its outline and an
    // Engrave for its artwork), and which ones is the user's call. So each
    // copy is inscribed in exactly the operations the SOURCE already belongs
    // to, read through operationsReferencing(): three operations in, three
    // operations out; none in, none out. The helper never creates an
    // operation, never drops one, and never guesses which of several was
    // meant. This is deliberately the opposite of duplicateNode(), where a
    // copy inherits nothing on purpose (CAM-ARCHITECTURE.md §C.3) — a bare
    // duplicate is a new object the user has said nothing about yet, while an
    // array of twenty is a request to repeat a part that is already set up,
    // and twenty unassigned copies would be twenty manual assignments.
    struct ArrayRequest {
        objarray::Params params;
    };
    // Creates the copies as ONE history step (the tree insert and every
    // membership together), so a single Undo takes the whole sheet back out.
    // Returns how many copies were created, 0 when nothing was.
    int arraySelectedObjects(const ArrayRequest& request);
    // The plan with nothing applied: no nodes, no history, no signals. Drives
    // the dialog's readout, so it has to be callable on every keystroke.
    objarray::Plan previewSelectedObjectArray(const objarray::Params& params) const;
    // The plan's cell outlines in canvas NDC, for the live canvas overlay —
    // plus, for a radial plan, a cross on the ring's centre, which no part
    // passes through and which the radius is otherwise unverifiable without.
    std::vector<VectorPath> objectArrayPreviewPaths(const objarray::Params& params) const;
    // Any selected object can be arrayed — a path, a text, an image, a group,
    // a compound part. Unlike the path operations this needs no geometry at
    // all, only something selected that occupies space.
    bool canArraySelection() const;

    // ── Test Generator ──
    // The material test: a cols x rows matrix of cells, each burning with a
    // different (X, Y) parameter pair, with the values burned alongside so
    // the operator reads the winning recipe off the material rather than off
    // the screen (feat-test-generator.md). testgrid::buildPlan() is the
    // arithmetic (pure, millimetres); this is the DOCUMENT half -- creating
    // the shape and text nodes, one Operation per cell plus one for the
    // labels, and the single history step that makes the whole block one
    // Undo. Unlike Array there is no selection to act on: this creates art
    // from nothing, so the only gate is a document being open.
    struct TestGridRequest {
        testgrid::Params params;      // params.labels gates the Labels group/operation too
        OperationProcess cellProcess = OperationProcess::Engrave;
        OperationMode cellMode = OperationMode::Fill;
        OperationParams baseParams;    // fixed params -- what is on neither axis
        MaterialId materialId = kInvalidMaterialId;
        OperationMode labelMode = OperationMode::Fill; // Engrave / Fill or Engrave / Line
        OperationParams labelParams;   // recipe for burning the labels
    };
    // Creates the Group ("Material Test N" -> Cells + Labels), one Operation
    // per cell and one for the labels, as ONE history step. Returns how many
    // cells were created, 0 when nothing was (operationBlocked() explains
    // why: no document, Interval on a Line-only cell mode, a generated speed
    // of zero, or a plan that is Empty/TooMany).
    int generateTestGrid(const TestGridRequest& request);
    // The plan with nothing applied -- no nodes, no history, no signals.
    // Drives the dialog's readout on every keystroke.
    testgrid::Plan previewTestGrid(const testgrid::Params& params) const;
    // The plan's cell outlines in canvas NDC for the live canvas overlay,
    // plus the block's outer rectangle (plan.boundsMm) whenever labels or a
    // title are on, so the operator sees on the sheet exactly when and why
    // they would overflow the border.
    std::vector<VectorPath> testGridPreviewPaths(const testgrid::Params& params) const;

    // ── Duplicate paths ──
    // What a duplicate IS lives in shape/PathDedup.hpp (pure geometry). This
    // is the DOCUMENT half of the question: which objects are compared, which
    // copy survives, and what happens to the operations that were cutting the
    // ones that do not.
    //
    // Both act on the SELECTION, falling back to the whole document only when
    // the selection holds no vector object at all — so the post-import prompt
    // (where the import's own nodes are what is selected) scopes itself to
    // the file that just arrived, while the menu and the toolbar button with
    // nothing selected mean "the whole job".
    struct DuplicatePathReport {
        int duplicateObjects = 0;    // objects that would be removed
        int distinctGeometries = 0;  // ...spread over this many repeated shapes
        bool isEmpty() const { return duplicateObjects <= 0; }
    };
    // Reports without changing anything, so a caller can ask before it
    // prompts. Flattens the candidate geometry — not for a per-keystroke
    // path; see duplicateCandidateCount() for UI enablement.
    DuplicatePathReport findDuplicatePaths() const;
    // Removes them as ONE history step, re-pointing the CAM operations that
    // referenced a deleted copy at the one that stayed. Returns how many
    // objects were removed.
    int removeDuplicatePaths();
    // Objects that WOULD BE COMPARED — not how many are duplicates. A plain
    // tree walk with no geometry work, which is what makes it safe to call on
    // every selection change to gate the menu entry.
    int duplicateCandidateCount() const;

    // Imports any registered vector interchange format (vectorImportManager())
    // as document geometry: the file's group/layer nesting becomes Group nodes,
    // each drawable element becomes a shape layer, curves survive as curves
    // (one exact affine map of the control points, never a resample). A file
    // that states real units is placed at that physical size; one that states
    // none is fitted to the document. One history step.
    bool importVectorDocument(const QString& filePath, QString* errorMessage = nullptr);

    // Trace Image's outlines placed over the image object they were traced
    // from. `shapes` are in that object's own pixel space (Y-down, pixel
    // corners on integers -- trace/ImageTracer.hpp) and `sourceRectPx` is the
    // rectangle of it they cover, which is the EFFECTED image rect when the
    // object carries adjustments. The image itself is left alone: on a laser
    // the picture is normally still wanted as the engrave under the cut.
    // One history step; the new group ends up selected.
    bool importTracedPaths(ObjectId sourceImage, const QRectF& sourceRectPx,
                           const std::vector<trace::TracedShape>& shapes,
                           QString* errorMessage = nullptr);

    // ── Capability queries (UI enablement) ──
    // Counted the same way the operations themselves collect operands, so an
    // action is enabled exactly when it would do something.
    int selectedVectorPathCount() const;
    bool canBreakApartSelection() const;
    bool canConvertSelectionToPaths() const;
    bool canGroupSelection() const;
    bool canUngroupSelection() const;
    bool canMoveSelectionOutOfGroup() const;

    void setEditingMask(bool editing);
    bool isEditingMask() const { return m_editingMask; }

    // ── Canvas display mode (Original / CAM) — per-document view state ──
    // A visualization toggle only: no geometry, style, operation link or pixel
    // is touched, so it is deliberately NOT a Command and pushes no history.
    void setCanvasDisplayMode(CanvasDisplayMode mode);
    void toggleCanvasDisplayMode();
    CanvasDisplayMode canvasDisplayMode() const;

    // ── Mask overlay (rubylith) — per-document view state ──
    void setMaskOverlayVisible(bool visible);
    void toggleMaskOverlay();
    bool isMaskOverlayVisible() const;
    void setMaskOverlayOpacity(float opacity);   // 0..1
    float maskOverlayOpacity() const;
    void pushMaskEditSnapshot(const QString& name, int flatIndex, QImage before,
                              QPoint beforeOrigin = QPoint(0,0), QPoint afterOrigin = QPoint(0,0));

    void setLayerTransform(int flatIndex, const QTransform& transform,
                           const QTransform* oldTransform = nullptr);
    QPointF screenToImage(QPointF screenPos, Layer* layer,
                          float zoom, QPointF panOffset, QPointF canvasHalfExtents,
                          QSize viewportSize);

    // The rect, in layer pixels, the layer buffer must cover for `toolName` not
    // to crop its own output — see FilterProcessor::outwardReach. Clamped to the
    // part of layer space this document can ever show, so a canvas-sized layer
    // keeps its exact current result while a smaller or scaled-down one gets the
    // room the effect needs. Returns the current image rect when nothing has to
    // grow. `imageSize`/`contentBounds` describe the pixels the filter will run
    // on (the flushed composite for a dab layer), not necessarily cpuImage.
    QRect filterTargetRect(const Layer* layer, const QSize& imageSize,
                           const QRect& contentBounds,
                           const std::string& toolName,
                           const QVariantMap& params) const;
    void syncLayerToGpu(Layer* layer);
    void syncLayerFromGpu(Layer* layer);
    void syncLayerMaskToGpu(Layer* layer);
    void syncLayerMaskFromGpu(Layer* layer);
    // revealAll=true fills the new mask white (shows everything); false fills it
    // black (hides everything) — the standard Alt+Click on the add-mask button.
    void addLayerMask(int flatIndex, bool revealAll = true);
    void removeLayerMask(int flatIndex);
    void applyLayerMask(int flatIndex);
    void setLayerMaskEnabled(int flatIndex, bool enabled);
    bool hasLayerMask(int flatIndex) const;
    bool isLayerMaskEnabled(int flatIndex) const;
    void toggleLayerMask(int flatIndex);
    void loadMaskToSelection(int flatIndex);
    // Loads the layer mask into the document selection with a boolean combine
    // rule (Add/Subtract/Intersect). Replace falls back to loadMaskToSelection.
    // Ctrl(+Shift/+Alt)+Click on a mask thumbnail — the conventional combine rule.
    void combineMaskToSelection(int flatIndex, SelectMode mode);
    void createMaskFromSelection(int flatIndex);
    void invertLayerMask(int flatIndex);
    void setMaskDensity(int flatIndex, float density);
    void setMaskFeather(int flatIndex, float radius);
    void beginMaskFeather(int flatIndex);
    void previewMaskFeather(int flatIndex, float radius);
    void commitMaskFeather(int flatIndex, float radius);
    void copyLayerMask(int flatIndex);
    void pasteLayerMask(int flatIndex);
    void clearLayerMask(int flatIndex);
    bool hasCopiedMask() const { return !m_copiedMask.isNull(); }

    void pushLayerSnapshot(const QString& name, int flatIndex, QImage before);
    void pushRasterTileSnapshot(const QString& name, int flatIndex,
                                std::vector<core::RasterTileChange> changes);
    void pushCommand(std::unique_ptr<Command> cmd);
    bool convertDocumentToProfile(const ColorProfile& destinationProfile,
                                  const ColorConversionOptions& options = {});
    void fillActiveLayer(const QColor& color);
    bool applyGradient(const GradientApplication& application);
    // Mask-target variant: renders the gradient as a grayscale ramp into the
    // active layer's mask (black hides / white reveals), clipped to the active
    // selection. Called by applyGradient when the mask is the edit target.
    bool applyGradientToMask(const GradientApplication& application);
    // Mask-target Fill (Paint Bucket): writes a grayscale value (color luminance)
    // into the active layer's mask. With an active selection it fills (feather-
    // aware) within it; otherwise it flood-fills from layerPos with tolerance.
    // layerPos is in layer-pixel coords; tolerance is 0..1.
    bool applyFillBucketToMask(const QPoint& layerPos, const QColor& color,
                               float tolerance);
    bool resizeImage(const ImageResizeOptions& options);
    bool resizeCanvas(const CanvasResizeOptions& options);
    bool resizeImageAsync(const ImageResizeOptions& options);
    bool resizeCanvasAsync(const CanvasResizeOptions& options);
    void resizeDocument(const QSize& newSize);
    void cropDocument(const QRect& cropRect);
    bool cropDocumentAsync(const QRect& cropRect);
    void mergeLayers(int srcFlat, int dstFlat);
    void mergeVisibleLayers();
    void flattenImage();
    bool mergeLayersAsync(int srcFlat, int dstFlat);
    bool mergeVisibleLayersAsync();
    bool flattenImageAsync();
    // Flat index of the layer Merge Down should fold the active layer into: the
    // next real Layer node below srcFlat, skipping srcFlat's own clipped
    // adjustment children. Returns -1 when there is no layer below.
    int mergeDownTargetFlat(int srcFlat) const;
    void rasterizeNode(int flatIndex);
    bool isLayerEmpty(int flatIndex) const;
    void flushGpuChanges();

    // ── Generative Fill (src/ai/) ──
    enum class GenFillMode { FillSelection, FillAsNewLayer };
    // Preset (kind==Generative) used to build the image-gen provider.
    void setGenerativePreset(const AgentConfig& preset);
    bool hasGenerativePreset() const { return m_hasGenerativePreset; }
    // Requires an active selection. Runs asynchronously; results are applied
    // when the provider finishes. Optional overrides default to the preset.
    void generativeFill(const QString& prompt, GenFillMode mode,
                        const QString& negativePrompt = QString(),
                        double strength = -1.0, int steps = -1, int seed = -2);

    using JsonMap = std::unordered_map<std::string, JsonValue>;
    bool executeTool(const std::string& toolName, const JsonMap& params);
    bool executeToolChain(const std::vector<std::pair<std::string, JsonMap>>& chain);
    void cancelLongOperation(uint64_t jobId);

    bool checkDestructiveOp(Layer* layer);
    bool checkMaskEditable(Layer* layer);
    // True when any visible layer is fully locked (Lock All) — used by the UI to
    // disable document-wide merge/flatten that the controller would refuse.
    bool anyFullyLockedVisibleLayer() const { return anyFullyLockedLayer(true); }

    void copy();
    void paste();
    bool hasClipboard() const;

    void createTextLayer(const QString& initialText, const TextBox& box,
                         QPointF canvasNdcPos, float fontSize = 32.0f,
                         const QColor& color = Qt::black);
    void updateTextLayer(int flatIndex, const TextLayerData& data);
    void applyTextStyle(int flatIndex, const TextSpan& style, bool toSelection);
    // Returns true when an undo entry was pushed; false when the text data is
    // unchanged (callers that also changed the transform must then commit the
    // transform themselves).
    bool commitTextEdit(int flatIndex, const TextLayerData& before,
                        const QTransform& beforeTransform = QTransform());
    bool importExternalImages(const QStringList& paths, const QPointF& dropCanvasNdc);
    bool importImage(const QImage& img, const QString& name);

    void createShapeLayer(const ShapeData& data);
    void modifyShapeLayer(int flatIndex, const ShapeData& newData);

    // ── Live shape-data editing (colour dialogs) ──
    // A colour dialog hands over dozens of intermediate values but deserves a
    // single undo step, so it follows the same contract the Curves editor uses
    // for adjustment params: begin snapshots the layer, previewShapeData applies
    // values without touching history, and end pushes one ModifyShapeCommand
    // (keep = true) or puts the snapshot back (keep = false). begin on a layer
    // that already has an open session is a no-op, so the fill and stroke
    // dialogs can be open at the same time.
    void beginShapeDataPreview(int flatIndex);
    void previewShapeData(const ShapeData& data);
    void endShapeDataPreview(bool keep);
    bool shapeDataPreviewActive() const { return m_shapePreviewActive; }
    void bakeShapeTransform(int flatIndex, const QTransform& beforeTransform);
    // Re-render a shape descendant at its effective WORLD scale/rotation (parent
    // group chain included), keeping its on-screen appearance unchanged. Mutates
    // the node in place and does NOT push an undo command — the caller captures
    // before/after and bundles it (used when committing a group transform).
    bool bakeShapeLayerResolutionInPlace(int flatIndex);

    cv::Mat makeLayerMask(Layer* layer) const;
    // Projects the document selection into the layer's MASK pixel space (size =
    // maskImage, offset = maskOrigin). Returns 0..255 coverage (selection value)
    // or an empty Mat when there is no mask / selection. Mirrors the affine in
    // createMaskFromSelection; used to edit the mask through the active selection.
    cv::Mat selectionInMaskSpace(Layer* layer) const;
    // Per-pixel weighted blend dst = lerp(dst, src, mask/255). copyTo treats
    // any mask value ≥ 1 as 100%, which silently discards feathered edges
    // when applying filters/fill/flip through a selection.
    static void blendByMask(cv::Mat& dst, const cv::Mat& src, const cv::Mat& mask);
    // Selected pixels of `layer` baked into document space (rotation/shear
    // included). Used by copy/float on rotated layers, where mapping only the
    // AABB corner drops the rotation. Returns false when nothing is selected.
    bool extractSelectedDocRegion(Layer* layer, cv::Mat& outCropped,
                                  QPointF& outDocPos) const;
    // Multiplies the alpha of a layer-pixel-space CV_8UC4 image by the layer's
    // visible mask (maskImage × maskDensity, placed at maskOrigin). No-op when
    // the layer has no visible mask. Keeps copied pixels consistent with the
    // composited appearance, which hides masked-away regions.
    void applyLayerMaskToCvImage(Layer* layer, cv::Mat& rgbaLayerSpace) const;
    void markLayerDirty(Layer* layer, const QRect& rect = QRect());

    // ── Laser operations (CAM-ARCHITECTURE.md §C.5) ──────────
    // Operations panel entry points. Document::operations is the one
    // authoritative state (feat-cam-arch.md §8) — every edit here is a
    // Command, same as a layer edit (invariant 5).
    // `mode` must be one the process offers (isOperationIdentityValid); it
    // is corrected to defaultOperationMode() rather than trusted, so no
    // caller can mint a Cut that fills. When `m_doc->materialId` is set and
    // `machineId` is provided, initializes the new operation's parameters
    // from the starting preset for (machineId, m_doc->materialId, process).
    OperationId createOperation(OperationProcess process, OperationMode mode,
                                const QString& name, MachineId machineId = kInvalidMachineId);
    // Sets the project's active material (Document::materialId). When
    // `updateExistingOperations` is true and a material is selected, any
    // existing operation with a matching starting preset for
    // (machineId, materialId, op.process) gets those parameters applied.
    void setProjectMaterial(MaterialId materialId,
                            MachineId machineId = kInvalidMachineId,
                            bool updateExistingOperations = false);
    // Instantiates a new Operation from an OperationPreset (feat-preset-
    // manager.md): a field-for-field copy of the preset's process/mode/
    // params/materialId, taken once, at creation -- editing the preset
    // afterwards does not reach back into this Operation, same as any other
    // preset system in this app (gradients, brushes). A preset with no mode
    // is a generic recipe for its process and lands on that process's
    // default mode. kInvalidOperationId if the preset id does not resolve.
    OperationId createOperationFromPreset(OperationPresetId presetId);
    // Instantiates one new Operation per enabled step of an
    // OperationFlowPreset, in order, as a single undo group. Returns the
    // created ids (execution order), empty if the flow id does not resolve.
    std::vector<OperationId> applyOperationFlow(FlowPresetId flowId);
    // The reverse direction: Document::operations (current order IS
    // execution order) becomes a new OperationFlowPreset for `machineId`.
    // Each step reuses an existing OperationPreset that would recreate the
    // same operation -- same process/mode, params and materialId -- rather than
    // minting a duplicate -- "reusing an identical preset when there is
    // one" (feat-preset-manager.md). kInvalidFlowPresetId on an empty chain.
    FlowPresetId saveOperationChainAsFlowPreset(MachineId machineId, const QString& flowName) const;
    void deleteOperation(OperationId operationId);
    // Lazily mints an ObjectId for any referenced node that still has none
    // (defensive: every node reachable from the layer tree already has one
    // by the time it can be selected, via Document::insertNodeAt — see
    // ObjectId.hpp — but an assignment entry point is the natural last line
    // of defense for §C.3's "assign on creation").
    void assignObjectsToOperation(OperationId operationId,
                                  const std::vector<int>& flatIndices);
    void unassignObjectsFromOperation(OperationId operationId,
                                      const std::vector<int>& flatIndices);
    void reorderOperation(int fromIndex, int toIndex);
    void setOperationParams(OperationId operationId, const OperationParams& params);
    // Switches an operation's execution strategy in place (the Mode field on
    // the card). The process does not change, so this is only ever one of
    // the modes that process offers; the identity colour is re-picked with
    // it, because the colour IS the mode in the Engrave family.
    void setOperationMode(OperationId operationId, OperationMode mode);
    void setOperationEnabled(OperationId operationId, bool enabled);

    // How an IMAGE OBJECT is prepared for engraving (D1) -- the object's own
    // state, not the operation's. Bumps camGeneration only (invariant 4) and
    // reports through operationsChanged(), which is the signal that means
    // "the planned job changed" (canvas overlay, plan invalidation).
    void setRasterProcess(ObjectId objectId, const RasterProcessData& data);
    // One history step for everything the Prepare Image dialog edits: the
    // object's clipped adjustment stack AND its Raster Processing. Apply is a
    // single undo, because the user made a single decision.
    void applyImagePreparation(ObjectId objectId,
                               const std::vector<ImagePrepAdjustment>& adjustments,
                               const RasterProcessData& raster);

    // History management
    void undo();
    void redo();
    void jumpToHistoryState(int targetIndex);
    void clearHistory();
    QStringList historyStateNames() const;

signals:
    void documentChanged();
    void operationsChanged();
    void layerChanged(int flatIndex);
    void activeLayerChanged(int flatIndex);
    void selectionChanged();
    void imageChanged();
    void toolExecuted(const QString& toolName, bool success);
    void clipboardChanged();
    void historyChanged();
    // Toggles the canvas live-edit render path during an adjustment-param drag.
    void adjustmentLiveEditChanged(bool active);
    void maskEditingChanged(bool editing);
    void canvasDisplayModeChanged(CanvasDisplayMode mode);
    void maskOverlayChanged();
    void guidesChanged();
    void operationBlocked(const QString& reason);
    // A Smart Object render landed and every live instance of `docId` in the
    // container was updated. Carries NO command and NO history entry (see
    // docs/SMART-OBJECTS.md): updating a regenerable cache is not a
    // destructive edit, and recording it would fight the invalidation check
    // that triggers it — an undo would restore old pixels, the staleness test
    // would immediately see them and re-render, undoing the undo.
    // `affectedDocuments` are the container documents whose instances changed,
    // so other tabs can repaint.
    // `marksDirty` is false only for the pass that regenerates renders already
    // stored on disk (right after a load); true whenever the render changed
    // because something was edited, in which case the documents it landed in
    // now differ from their files.
    void smartObjectRenderCommitted(SmartObjectDocId docId,
                                    QStringList affectedDocuments,
                                    bool marksDirty);
    // A Linked instance's reference became resolvable, or stopped being so.
    // Panel badge only — not a pixel change and not a history step: the cached
    // render is precisely what stays on screen when a link breaks.
    void smartObjectLinkStateChanged(int flatIndex, bool broken);
    void progressOperationStarted(uint64_t jobId, const QString& message, bool cancelable);
    void progressOperationMessageChanged(uint64_t jobId, const QString& message);
    void progressOperationProgressChanged(uint64_t jobId, int progress);
    void progressOperationFinished(uint64_t jobId);
    void progressOperationCanceled(uint64_t jobId);
    void progressOperationFailed(uint64_t jobId, const QString& error);

private:
    // One shape-raster rebuild: applies `newData` to the shape layer, rebuilds
    // its raster and folds the user transform back on top, reporting the
    // before/after pieces a ModifyShapeCommand needs. Returns false — layer
    // untouched — when the node is not an editable shape layer or the data has
    // no geometry. Shared by modifyShapeLayer (which pushes a command) and by
    // the live preview path (which does not).
    struct ShapeEdit {
        ShapeData before;
        ShapeData applied;
        QImage beforeImage;
        QImage rendered;
        QTransform beforeTransform;
        QTransform afterTransform;
    };
    bool applyShapeDataInPlace(int flatIndex, const ShapeData& newData, ShapeEdit& out);

    // The single landing point for every path operation's outcome
    // (ImageController_Vector.cpp). `consumed` is BOTTOM-most first — its front
    // is the operation's subject, and the results take that node's slot inside
    // that node's parent so the outcome keeps the subject's place in the stack.
    // `results` are canvas-NDC paths. Removes the operands, inserts the
    // results, re-points any CAM operation that referenced an operand, and
    // pushes exactly one history entry.
    // What the results become in the tree. `Siblings` is the default every
    // boolean uses: one object per result, side by side. `CompoundPath` wraps
    // them in a GroupRole::CompoundPath group, which is what "separate this
    // part's contours" produces -- one part, several addressable contours.
    enum class ResultGrouping { Siblings, CompoundPath };
    // `styleSource` overrides where the results take their paint from.
    // Normally the consumed subject carries it, but a TEXT object has no
    // ShapeData at all -- Convert to Path derives one from the text's own
    // character style and passes it here.
    // Convert to Path for one TEXT object -- see the definition for why the
    // derived CAM geometry is what gets converted.
    bool convertTextNodeToPaths(LayerTreeNode* node);
    bool replaceVectorNodes(const std::vector<LayerTreeNode*>& consumed,
                            const std::vector<VectorPath>& results,
                            const QString& label,
                            ResultGrouping grouping = ResultGrouping::Siblings,
                            const ShapeData* styleSource = nullptr);
    // replaceVectorNodes without the destruction: the results are ADDED next
    // to `anchor` and nothing is consumed. `anchor` supplies the parent, the
    // style and the slot — the results land directly BELOW it in the stack.
    // Used by Offset Shapes, the one path operation whose operands normally
    // survive it. `names` is parallel to `results`; a short list reuses its
    // last entry.
    bool insertVectorNodes(LayerTreeNode* anchor,
                           const std::vector<VectorPath>& results,
                           const std::vector<QString>& names,
                           const QString& label);

    // ── Live shape-data preview state (see beginShapeDataPreview) ──
    bool m_shapePreviewActive = false;
    int m_shapePreviewIndex = -1;
    ShapeData m_shapePreviewBefore;
    QImage m_shapePreviewBeforeImage;
    QTransform m_shapePreviewBeforeTransform;

    // Non-destructive flip of a node set as a single rigid area: reflects every
    // target about the union bounding-box centre (canvas NDC) so groups and
    // multi-selections mirror as one block (not each layer about its own
    // centre). Folds a world reflection into each node transform via
    // setNodeTransforms; position-locked nodes are skipped.
    void flipNodesAsUnit(const std::vector<int>& flatIndices, bool horizontal);

    void applyFilterWithSelection(Layer* layer, const std::string& toolName,
                                   const std::function<cv::Mat(const cv::Mat&)>& filter);
    // Grows the layer buffer to `targetRect` (from filterTargetRect) so a
    // spreading filter is not cropped by the layer's own bounds, carrying the
    // node transform, the tile grid and the layer mask along with the shifted
    // pixels. Returns true when the buffer actually grew; *outOffset receives
    // the pixel offset existing content moved by. Must run on a flat cpuImage
    // (rasterStorage flushed), like every other caller of ensureWritableRect.
    bool growLayerForFilter(Layer* layer, const QRect& targetRect,
                            QPoint* outOffset = nullptr);
    void applyFilterTiled(Layer* layer, const std::string& toolName,
                          const JsonMap& params);
    bool canApplyTiled(Layer* layer, const std::string& toolName) const;
    bool runDocumentStateOperationAsync(const QString& progressMessage,
                                        const QString& undoName,
                                        std::function<bool(Document&)> operation);

    static bool isHeavyTool(const std::string& toolName);
    // True when any layer (optionally only visible ones) has Lock All set —
    // used to block document-wide merge/flatten that would consume it.
    bool anyFullyLockedLayer(bool visibleOnly = false) const;
    void onAsyncJobCompleted(uint64_t jobId);
    void onProgressiveBatch(uint64_t jobId, QVector<QRect> tileRects);
    // ── Smart Object rendering ──
    void onSmartObjectRenderFinished(SmartObjectRenderResult result);
    // Which instances a dispatch should consider.
    using SmartObjectInstanceFilter =
        std::function<bool(const Document& host, LayerTreeNode*, const SmartObjectData&)>;
    // Groups the matching STALE instances by render key and dispatches one job
    // per key — not one per instance (see SmartObjectRenderKey). Also refreshes
    // each visited instance's link state. `openLinked` allows loading a Linked
    // target that is not open yet; false keeps the pass I/O-free.
    // Returns the number of jobs dispatched.
    int dispatchSmartObjectRenders(const SmartObjectInstanceFilter& filter,
                                   bool force, bool openLinked, bool marksDirty);
    void requestSmartObjectRenders(const SmartObjectDocId& docId,
                                   bool force, bool marksDirty);
    bool renderLinkedSmartObject(const LayerTreeNode* node, bool force);
    // Embedded → a document of this container; Linked → the target file's
    // document via ContainerRegistry, never a second copy of it.
    std::shared_ptr<Document> resolveSmartObjectDocument(const SmartObjectData& data,
                                                         bool openIfNeeded) const;
    // Cheap existence test, no file read: tells "gone" apart from "not loaded".
    bool smartObjectReferenceExists(const SmartObjectData& data) const;
    void markSmartObjectLinkBroken(LayerTreeNode* node, bool broken);
    // Every document whose instances a dispatch or a commit has to visit: the
    // container's stored documents PLUS the uncommitted working copy of each
    // open edit session. The working copies are in because a nested Smart
    // Object inside one still has to re-render when its own content is
    // committed — and out of everything persistence-related, because they are
    // not part of the file (see DocumentContainer::beginEditSession).
    std::vector<std::pair<SmartObjectDocId, std::shared_ptr<Document>>>
        smartObjectHosts() const;
    static SmartObjectRenderKey smartObjectRenderKey(const SmartObjectData& data,
                                                     const Document& host);
    std::unique_ptr<LayerTreeNode> makeSmartObjectNode(const SmartObjectDocId& docId,
                                                       SmartObjectStorageMode mode,
                                                       const QString& linkedPath,
                                                       const Document& source,
                                                       const QString& name);
    int insertSmartObjectInstance(const SmartObjectDocId& docId,
                                  SmartObjectStorageMode mode,
                                  const QString& linkedPath,
                                  const QString& name,
                                  const QString& commandName);
    SmartObjectRenderService* ensureSmartObjectRenderService();

    std::unique_ptr<SmartObjectRenderService> m_smartObjectRenderService;
    std::shared_ptr<DocumentContainer> m_container;
    SmartObjectDocId m_docId;
    // Newest jobGeneration already committed per key, so a result built from a
    // state the document has already moved past is dropped instead of shown.
    QHash<SmartObjectRenderKey, std::uint64_t> m_committedSmartObjectGenerations;

    Document* m_doc = nullptr;
    CommandHistory m_history;
    bool m_inBatch = false;
    int m_pasteCount = 0;
    bool m_editingMask = false;
    bool m_soloActive = false;
    std::vector<std::pair<int, bool>> m_soloPrevVisibility;  // (flatIndex, visible)
    QImage m_copiedMask;
    QPoint m_copiedMaskOrigin{0, 0};
    std::vector<LayerEffect> m_copiedEffects;   // layer-style clipboard

    QImage m_featherOriginalMask;
    int    m_featherLayerIdx = -1;

    float  m_opacityBefore = -1.0f;
    int    m_opacityLayerIdx = -1;
    float  m_fillOpacityBefore = -1.0f;
    int    m_fillOpacityLayerIdx = -1;

    // ── Layer-style bake progress (see setStyleBakeBusy) ──
    void updateStyleBakeProgress();
    bool m_styleEditPending = false;   // a style edit is waiting for its bake
    bool m_styleBakeBusy = false;
    bool m_liveCompositeEdit = false;  // a slider/curve drag is in progress
    uint64_t m_styleBakeJobId = 0;     // non-zero while the progress op is open
    uint64_t m_styleBakeIdleToken = 0;

    std::unordered_map<uint64_t, std::shared_ptr<AsyncJob>> m_pendingAsyncJobs;
    std::unordered_map<uint64_t, std::shared_ptr<std::atomic_bool>> m_pendingDocumentOperations;
    uint64_t m_nextDocumentOperationId = 1000000;

    // ── Generative Fill state ──
    void onGenerativeFinished(const InpaintResult& result);
    void onGenerativeFailed(const InpaintError& error);

    AgentConfig m_generativePreset;
    bool m_hasGenerativePreset = false;
    ImageGenProvider* m_genProvider = nullptr;
    QRect m_genRect;             // target rect in document/layer pixels
    QImage m_genMaskCrop;        // grayscale mask cropped to m_genRect
    GenFillMode m_genMode = GenFillMode::FillSelection;
    int m_genTargetIndex = -1;
    QImage m_genBefore;          // active-layer snapshot for undo (FillSelection)
    uint64_t m_genJobId = 0;
};
