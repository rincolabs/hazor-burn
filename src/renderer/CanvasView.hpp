#pragma once

#include <QOpenGLWidget>
#include <QPointF>
#include <QColor>
#include <QCursor>
#include <QElapsedTimer>
#include <QTimer>
#include <QImage>
#include <QPainterPath>
#include <QVariantMap>
#include <QTabletEvent>
#include <QLabel>
#include <QTimer>
#include <QRect>
#include <QFutureWatcher>
#include <unordered_map>
#include <vector>
#include <memory>
#include <functional>
#include <cstdint>
#include <limits>
#include <algorithm>
#include <optional>

#include "engine/ColorSamplerService.hpp"
#include "core/SelectionMask.hpp"
#include "core/GuideTypes.hpp"
#include "transform/TransformTypes.hpp"
#include "text/TextEditorController.hpp"
#include "text/TextTypes.hpp"
#include "core/ShapeTypes.hpp"
#include "shape/ShapeIconLibrary.hpp"
#include "gradient/GradientTypes.hpp"
#include "RenderParams.hpp" // MachineWorkAreaOverlay, pushed straight through
#include "TileRenderer.hpp"
#include "PointerInputEvent.hpp"
#include "CanvasInputState.hpp"
#include "transform/MeasureProbe.hpp"
#include "transform/SnapEngine.hpp"
#include "transform/SnapTargets.hpp"
#include "transform/TransformController.hpp"
#include "processing/PreviewRenderer.hpp"

class Document;
class Layer;
class LayerTreeNode;
class ImageController;
class GPUViewport;
class SelectionDragOverlay;
class ShapePreviewOverlay;
class DistortPreviewOverlay;
class SelectRadiusOverlay;
class GradientDragOverlay;
class PathEditOverlay;
class MeasureOverlay;
class GoToPositionOverlay;
class RulerGuideOverlay;
class QDragEnterEvent;
class QDragMoveEvent;
class QDragLeaveEvent;
class QDropEvent;
class QScrollBar;

class CanvasView : public QOpenGLWidget {
    Q_OBJECT

public:
    // Skew is an independent tool: it is "distort edit mode" with two internal
    // modes (Distort/Perspective). Selecting it immediately begins a distort
    // session on the active layer; leaving it cancels the session.
    // The values are cross-cast with ToolsPanel::ToolId, so the two enums are
    // one numbering and change together.
    enum class Tool { Move = 0, Select = 1, Zoom = 2, Hand = 3, Text = 4, Crop = 5, FillBucket = 6, Eyedropper = 7, Shape = 8, Gradient = 9, Skew = 10, Pen = 11, Node = 12, Measure = 13, GoToPosition = 14 };

    explicit CanvasView(Document* doc, ImageController* controller = nullptr,
                        QWidget* parent = nullptr);
    ~CanvasView() override;

    void setImageController(ImageController* ctrl) { m_controller = ctrl; }
    void setTool(Tool t);
    // The tool the user actually picked in the toolbar. The toolbar, options bar
    // and all persistent tool state mirror THIS. A temporary contextual shortcut
    // (e.g. Alt over a paint tool) never changes it. Kept named currentTool() for
    // the many existing call-sites that mean "the selected tool".
    Tool currentTool() const { return m_currentTool; }
    Tool selectedTool() const { return m_currentTool; }
    // The tool that should actually process canvas input and drive the cursor
    // right now — the temporary override if one is armed, otherwise the selected
    // tool. Use this for event dispatch and cursor, never for toolbar/state sync.
    Tool effectiveTool() const {
        return m_temporaryOverrideTool ? *m_temporaryOverrideTool : m_currentTool;
    }

    void setEditingMask(bool editing);
    bool isEditingMask() const { return m_editingMask; }
    // MainWindow::ViewMode == Prepare or Burn (CAM-ARCHITECTURE.md
    // §A.5.2/§C.11) -- Burn is where a job is submitted, and it used to be
    // the one view with no preview of what would be submitted.
    void setShowToolpaths(bool show);
    bool showToolpaths() const { return m_showToolpaths; }
    // The selected machine's bed/origin/axis directions. The bed outline is a
    // CAM preview decoration; the origin marker remains visible independently.
    // MainWindow owns the MachineProfile and derives this (the renderer knows
    // nothing about MachineStore).
    void setWorkArea(const MachineWorkAreaOverlay& workArea);
    // View-state toggle migrated off keyPressEvent so the ShortcutManager owns
    // the key ("\") — centralized and remappable. Keeps its own gate.
    void toggleMaskRubylith();   // "\": needs the active layer to have a mask

    // ── Candidate-geometry preview ──
    // Paths in canvas NDC drawn as a dashed outline on top of the canvas,
    // without being in the document at all: what a dialog that is about to
    // CREATE geometry shows while its parameters are still being chosen
    // (Path > Offset Shapes). The document is untouched, so there is nothing
    // to undo if the dialog is cancelled.
    void setGeometryPreview(const std::vector<VectorPath>& ndcPaths);
    void clearGeometryPreview();
    // Re-projects the last preview for the current zoom/pan. The preview is
    // held in SCREEN space, so a modeless dialog -- which leaves panning and
    // zooming available -- has to be able to ask for this.
    void reprojectGeometryPreview();


    // Fit the document inside the viewport (used when opening an image so large
    // images aren't shown at an over-zoomed 100%). Never upscales past 100%.
    // If the widget has no valid size yet, the fit is deferred to the first
    // resizeGL.
    void fitToView();
    void zoomToOriginal();
    void setZoom(float zoom);
    void zoomIn();
    void zoomOut();
    // Enable/disable overscroll. Caches the (global) preference
    // for this canvas and immediately re-clamps the current pan. MainWindow calls
    // this on every tab when the View > Overscroll toggle changes.
    void setOverscrollEnabled(bool enabled);
    bool isTextEditing() const { return m_currentTool == Tool::Text && m_textToolState == TextToolState::Editing; }
    bool beginTextLayerEdit(int flatIndex, int charIndex = -1, bool selectWord = false);
    void finishContextualTextEdit();
    bool isContextualTextEditing() const { return m_contextualTextEdit; }
    void setGrayscaleMaskView(bool enabled);
    bool isGrayscaleMaskView() const { return m_grayscaleMaskView; }

    // The Measure tool's read-out settings (unit, precision, which annotations
    // to draw), owned by the options bar. Changing them re-measures rather
    // than only re-labels: the minimum-span filter decides which gaps are
    // worth a label at all, so the answer itself depends on them.
    void setMeasureOptions(const measure::Options& options);
    const measure::Options& measureOptions() const { return m_measureOptions; }
    // Drops the current measurement. Esc, and leaving the tool.
    void clearMeasurement();
    bool hasMeasurement() const { return m_measureStartDoc.has_value(); }

    // What the Go To Position tool may tell the operator about the machine it
    // is aiming at: why a click will not move the head (empty when it will),
    // and a caution a move is honoured in spite of. LABELS ONLY -- the canvas
    // never gates on these. A click always leaves here as
    // goToPositionRequested() and MainWindow, which owns the
    // MachineController, is the single place that decides whether it reaches
    // the machine; a second gate in the renderer would be a second policy to
    // keep in step.
    void setGoToPositionStatus(const QString& blockedReason, const QString& caution);
    // The move was actually commanded, so the point earns its marker. Called
    // back by whoever honoured goToPositionRequested() rather than set when
    // the click happens: a marker drawn for a refused click would claim the
    // head went somewhere it never did.
    void noteGoToPositionSent(geometry::PointUm workUm);
    // Drops the marker left at the last point the head was sent to. Esc, and
    // leaving the tool.
    void clearGoToPositionTarget();

    void setSelectType(SelectType t);
    void setSelectMode(SelectMode m) { m_selectMode = m; }
    void setSelectAntiAlias(bool enabled) { m_selectAntiAlias = enabled; }
    void setQuickSelectTolerance(float t) { m_quickSelectTolerance = t; }
    // Quick Selection's dab DIAMETER in document pixels. It used to read the
    // brush engine's size, which is why it needs its own now; the cursor circle
    // and the dab both derive from this one value.
    void setQuickSelectSize(float diameterPx);
    float quickSelectSize() const { return m_quickSelectSize; }
    // Null region = re-upload the whole mask texture; a valid region uploads
    // only that subrect (used by quick-select dabs).
    void markSelectMaskDirty(const QRect& region = QRect());

    void cleanupDocumentLayers();
    void syncLayersToGpu();

    void showPreview(const QString& toolName, const QVariantMap& params);
    void clearPreview();
    bool hasPreview() const { return m_hasPreview; }

    void setTextFont(const QFont& font);
    void setTextSize(int size);
    void setTextBold(bool bold);
    void setTextItalic(bool italic);
    void setTextUnderline(bool underline);
    void setTextStrikethrough(bool strikethrough);
    void setTextColor(const QColor& color);
    void setTextAlign(int align);

    // ── Live text colour preview ──
    // A colour dialog has to recolour the selected text while it is still open
    // and still leave a single undo step behind. previewTextColor() snapshots
    // the text layer on its first call and then recolours it without touching
    // history; endTextColorPreview(true) pushes that one step, false restores
    // the snapshot. Both are no-ops when there is no editable text layer, so a
    // caller can bracket a colour dialog unconditionally.
    void previewTextColor(const QColor& color);
    void endTextColorPreview(bool keep);
    void setTextTracking(double tracking);
    void setTextLeading(double leading);

    // Fills the character/paragraph style at the current caret (or the active
    // text layer when not editing). Returns false when there is no text layer.
    bool currentTextContext(TextSpan& outChar, ParagraphStyle& outPara);

    QPointF screenToImage(QPointF screenPos, Layer* layer);
    QPointF screenToCanvasNdc(QPointF screenPos) const;
    QPointF documentToScreen(QPointF docPos) const;
    QRectF documentRectToScreen(const QRectF& docRect) const;

    // When tightToContent is true, hit-testing uses the layer's painted (dab)
    // bounds instead of its full image rect — matching the transform outline.
    int pickLayerAtScreenPos(QPointF screenPos, bool tightToContent = false);

    void setFillBucketTolerance(int t) { m_fillBucketTolerance = t; }
    void setFillBucketColor(const QColor& c) { m_fillBucketColor = c; }

    void setGradientDefinition(const GradientDefinition& definition);
    void setGradientBlendMode(BlendMode mode) { m_gradientBlendMode = mode; }
    void setGradientOpacity(float opacity) { m_gradientOpacity = std::clamp(opacity, 0.0f, 1.0f); }

    void setEyedropperSampleMode(SampleMode mode) { m_eyedropperSampleMode = mode; }
    void setEyedropperSampleSize(SampleSize size) { m_eyedropperSampleSize = size; }
    SampleMode eyedropperSampleMode() const { return m_eyedropperSampleMode; }
    SampleSize eyedropperSampleSize() const { return m_eyedropperSampleSize; }

    // Samples the document under a viewport position honouring the eyedropper's
    // current sample mode and size. Shared by the Eyedropper tool and by the
    // colour dialogs' eyedropper (setColorPickArmed).
    QColor eyedropperSampleColor(QPointF screenPos);

    // ── Colour-dialog eyedropper ──
    // Armed by ColorPickerDialog: a left press/drag anywhere on the canvas
    // samples the pixel under the cursor and reports it through colorPickSampled
    // (continuously, so the dialog can preview) and colorPickFinished (on
    // release). Picks fire regardless of the active tool — a colour dialog must
    // not require the Eyedropper tool to be selected — and the press is consumed
    // so the real tool never sees it. A tool switch or a document swap disarms
    // and emits colorPickCancelled so the dialog un-presses its button.
    void setColorPickArmed(bool armed);
    bool colorPickArmed() const { return m_colorPickArmed; }

    // ── Curves editor image pick ──
    // Arms the Curves editor's eyedropper/target tools (0 = disarmed; 1=black,
    // 2=gray, 3=white one-shot; 4=target drag). A left-click reports the
    // document-space position via curvesPickRequested / curvesTargetBegan,
    // regardless of the active tool; the editor samples its bypassed input
    // composite there.
    void setCurvesPickMode(int mode);
    int curvesPickMode() const { return m_curvesPickMode; }

    // ── Hue/Saturation editor eyedropper ──
    // Arms the canvas to sample the active Hue/Saturation adjustment's INPUT
    // colour (0 = disarmed; 1 = main/recenter, 2 = add to range, 3 = subtract).
    // Main is a one-shot click; add/subtract are press-drag-release gestures.
    // Picks fire regardless of the active tool. Switching tool or pressing Esc
    // disarms and emits hueSatPickCancelled so the editor unchecks its button.
    void setHueSatPickMode(int mode);
    int hueSatPickMode() const { return m_hueSatPickMode; }

    // While an adjustment layer (e.g. Curves) is being dragged in the Properties
    // panel, render through the GPU per-layer compositor (liveEdit) instead of
    // recompositing the whole document on the CPU every frame. Committed on
    // gesture end, when the projection recomposites once.
    void setAdjustmentLiveEdit(bool on);

    // ── Shape tool ──
    void setShapeType(int type);
    void setShapeFillColor(const QColor& c);
    void setShapeFillEnabled(bool enabled);
    void setShapeStrokeColor(const QColor& c);
    void setShapeStrokeEnabled(bool enabled);
    void setShapeStrokeWidth(float w);
    void setShapeOpacity(float opacity);
    void setShapeCornerRadius(float r);
    void setShapeSides(int s);
    void setShapeAntiAlias(bool aa);
    void setCustomShapeIcon(const ShapeIconInfo& icon);

    // ── SVG path tools ──
    void setPenMode(int mode);
    void finishPenPath();
    void closePenPath();
    void insertPathNode();
    void removeSelectedPathNodes();
    void setSelectedPathNodeType(int type);
    void convertSelectedPathSegment(bool curved);
    void toggleSelectedPathClosed();
    void splitSelectedPath();
    void joinSelectedPathNodes();
    void reverseSelectedPath();
    bool penPathActive() const { return m_penActive; }

    void setAutoSelect(bool enabled);
    void setAutoSelectGroup(bool group);
    void setShowTransformControls(bool show);
    void setCropAspectRatio(const QSizeF& ratio);
    void setCropGuideType(int type);
    void setCropOverlayOpacity(float opacity);
    void setCropStraightenAngle(float angle);
    void setCropCustomSize(int w, int h);
    void resetCrop();
    void commitCropAction();
    void cancelCrop();
    bool isCropActive() const { return m_cropActive; }
    bool beginFreeTransform();
    void commitFreeTransform();
    void cancelFreeTransform();
    bool isFreeTransformActive() const { return m_freeTransformActive; }

    // ── Distort / Perspective ──
    // Enter a quad-edit transform mode on the active raster layer. Returns false
    // if the layer is unsupported (text/shape/locked). Commit bakes the warp,
    // cancel restores. Both are routed through commit/cancelFreeTransform too.
    bool beginDistort(TransformMode mode);
    void commitDistort();
    void cancelDistort();
    bool isDistortActive() const { return m_distortActive; }
    TransformMode distortMode() const { return m_distortMode; }
    bool activeLayerSupportsDistort() const;
    // True when the active layer carries a distort/perspective warp that can be
    // reset to its original (undeformed) shape.
    bool activeLayerHasDistort() const;
    // Reset the active distort layer back to its original quad (full quality),
    // as one undo step. Works whether or not an editing session is open.
    void resetDistort();
    void alignLeft();
    void alignCenterH();
    void alignRight();
    void alignTop();
    void alignMiddleV();
    void alignBottom();
    void setAlignTarget(int target);

    // Applies a fully-formed local transform to the active layer as a single undo
    // step, routed through the SAME commit/bake machinery as a manual free
    // transform (text re-bakes its font size, shapes re-render crisp). Used by the
    // Properties panel's numeric W/H/X/Y/rotation fields so transform logic stays
    // centralized and the panel is a pure shortcut. Returns false when the active
    // node can't be transformed (no layer / position-locked).
    bool applyTransformFromPanel(const QTransform& newTransform);
    // Applies one canvas-NDC delta to every transformable selected node as a
    // single history entry — the multi-selection counterpart of
    // applyTransformFromPanel(), which can only target the active node.
    bool applyWorldDeltaToSelection(const QTransform& worldDelta);
    void reloadRulerGuideSettings();

private slots:
    void onPreviewReady(const QImage& image);

signals:
    void toolChanged(int tool);
    // A Move-tool double click asks MainWindow to enter the selected object's
    // explicit edit mode. textCharIndex is -1 for Shape layers.
    void objectEditRequested(int flatIndex, int textCharIndex);
    // A Move-tool double click on an image (raster) layer asks MainWindow to
    // open Prepare Image for Engraving for it.
    void imagePrepareRequested(int flatIndex);
    void selectionInteractionStarted();
    void freeTransformStateChanged(bool active);
    void activeTransformChanged();
    void selectTypeChanged(int type);
    void colorSampled(const QColor& color);
    void backgroundColorSampled(const QColor& color);
    // Curves-editor eyedropper pick: the document-space click position + mode
    // (1=black, 2=gray, 3=white). The editor samples its own bypassed input
    // composite at this position.
    void curvesPickRequested(const QPointF& docPos, int mode);
    // Target (on-image) tool drag: press reports the doc-space position once,
    // drag reports the vertical pixel delta (up = positive), release ends the
    // gesture. The Curves editor turns these into a single curve edit.
    void curvesTargetBegan(const QPointF& docPos);
    void curvesTargetDragged(int dyPixels);
    void curvesTargetEnded();
    // Hue/Saturation eyedropper. Main (mode 1) reports a single click; add/
    // subtract (mode 2/3) report press → 0+ moves → release, which the editor
    // turns into one undo step. docPos is in document pixels.
    void hueSatPickClicked(const QPointF& docPos, int mode);
    void hueSatPickDragBegan(const QPointF& docPos, int mode);
    void hueSatPickDragMoved(const QPointF& docPos);
    void hueSatPickDragEnded();
    // The canvas disarmed the eyedropper itself (tool switch / Esc): the editor
    // should uncheck its eyedropper button.
    void hueSatPickCancelled();
    // Colour-dialog eyedropper: the colour under the cursor while the user
    // drags on the canvas, then once more on release (colorPickFinished).
    // colorPickCancelled reports that the canvas disarmed itself.
    void colorPickSampled(const QColor& color);
    void colorPickFinished(const QColor& color);
    void colorPickCancelled();
    void zoomChanged(float zoom);
    void mouseImageCoordChanged(QPointF imageCoord);
    void toolCallRequested(int tool, QPointF imagePos, QPointF screenPos);
    void externalImagesDropped(const QStringList& paths, QPointF screenPos);
    void undoRequested();
    void redoRequested();
    // Emitted whenever Distort/Perspective starts, commits, or cancels, so the
    // options bar can refresh its button enabled/checked state.
    void distortStateChanged();
    // Emitted while editing text whenever the caret/selection moves or the
    // styling changes, so the options bar can reflect the character/paragraph
    // style at the insertion point.
    void textStyleContextChanged();
    // flatIndex is the leaf object right-clicked on, -1 if the click landed
    // on empty canvas -- so the menu can offer Trace Image / Prepare Image
    // for the object actually under the cursor rather than whatever was last
    // selected.
    void contextMenuRequested(QPoint globalPos, int flatIndex);
    void pathContextChanged(bool hasEditablePath, bool hasSelectedNodes,
                            bool hasSelectedSegment, bool canJoin,
                            bool penActive, bool canClose);
    // The Go To Position tool was clicked at `workUm` -- a point in the
    // application's WORK frame, the one MachineController::moveTo() takes.
    // Emitted whatever the machine's state is, by design: see
    // setGoToPositionStatus().
    void goToPositionRequested(geometry::PointUm workUm);

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int w, int h) override;
    void resizeEvent(QResizeEvent* e) override;
    void showEvent(QShowEvent* event) override;

    void wheelEvent(QWheelEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void tabletEvent(QTabletEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void initQuad();
    void initShaderCheck();

    // Unified pointer pipeline. Both mouseEvent and tabletEvent normalise their
    // native event into a PointerInputEvent (canvasPos/imagePos filled here from
    // the single coordinate path), so a tool and its cursor can never read
    // different positions.
    void fillPointerCanvasCoords(PointerInputEvent& ev, Layer* layer) const;
    void logPointerInput(const PointerInputEvent& ev) const;
    // Non-paint tools still run their existing QMouseEvent logic. Rather than rely
    // on the OS-synthesised mouse (unreliable from some tablet drivers), we build a
    // QMouseEvent from the pen's PointerInputEvent and feed it to our own mouse
    // handlers, so every tool (Hand, Move, Select, Crop, ...) reacts to the pen.
    void dispatchSynthesizedMouse(const PointerInputEvent& ev, QEvent::Type type);
    bool canPaintActiveRasterLayer() const;

    // Centralized entry gate for the pixel-painting tools (Fill Bucket,
    // Gradient). Confirms the canvas is in an editable state and that a
    // paint target exists; when NO layer is selected it auto-creates a
    // transparent, document-sized pixel layer and selects it, opening a grouped
    // undo step named `undoName` so the layer creation folds into the same entry
    // as the paint action (close it with m_controller->history().endMacro()).
    // Returns false when the action must be aborted (no document, a blocking mode
    // such as crop/transform/text-edit, etc.). When a layer is already selected
    // it creates nothing — each tool's own locks / rasterization rules then
    // decide whether the action proceeds — except that a selected RAW Layer
    // first runs the raster-copy gate below, which is the one case that can
    // return false without the canvas being in a blocking mode (the user
    // cancelled the offer).
    bool ensurePaintTargetLayer(const QString& undoName);

    // THE place where "this layer's pixels cannot be painted because it is a RAW
    // Layer" is decided, for every tool that writes straight into the active
    // layer (Fill Bucket, Gradient). ensurePaintTargetLayer() calls it, so no
    // individual tool carries the rule.
    // Shows/hides the Quick Selection radius cursor for the effective tool.
    void updateSelectRadiusOverlay();
    void setViewportCursor(const QCursor& cursor);
    // Sets the hover cursor for the effective tool. Some tools flip their cursor on a
    // held modifier without swapping tools (Alt → Eyedropper), so the cursor
    // depends on the modifier state. The no-arg form reads the live state;
    // the explicit form lets callers pass a settled state (key event filter / focus
    // loss) where the live state is unreliable.
    void updateToolCursor();
    void updateToolCursor(Qt::KeyboardModifiers mods);
    void syncTabletViewportCursor();
    void releaseTabletViewportCursor();
    void updateCanvasRect();
    // Clamps m_doc->panOffset (stored in viewport NDC) to the limits computed by
    // ViewportCamera::clampPan. Single enforcement point: called after every
    // pan/zoom/fit/resize/overscroll change and once per frame in paintGL().
    void clampPanOffset();
    // Same clamp, applied to an arbitrary value instead of m_doc->panOffset —
    // lets the wheel-pan ease target stay valid without touching the live pan.
    QPointF clampedPanOffset(const QPointF& pan) const;
    // Eases m_doc->panOffset toward m_panAnimTarget by one frame's worth, paced
    // by actual elapsed time. Called from paintGL() — riding the widget's own
    // repaint cadence instead of a wall-clock timer, so the glide never asks
    // for frames faster than they can actually be produced. Returns whether it
    // moved panOffset (false once settled or when there is nothing to ease).
    bool advancePanAnimation();
    // Stops any in-flight wheel-pan ease, so a direct pan/zoom/reset never
    // fights a leftover glide on the next frame.
    void cancelPanAnimation();
    // Eases m_doc->zoom toward m_zoomAnimTarget by one frame's worth, in LOG
    // space (see the definition for why), holding the document point recorded
    // in m_zoomAnchorCanvas still under the cursor as it goes. Shares the pan
    // glide's shape: driven from paintGL(), paced by real elapsed time, returns
    // whether it moved zoom.
    bool advanceZoomAnimation();
    // Stops any in-flight zoom ease and parks zoomTarget back on the live zoom.
    void cancelZoomAnimation();
    // Walks `steps` entries along the zoom ladder from the glide's DESTINATION
    // (not the live zoom) and eases toward the result, so a fast wheel spin
    // still lands exactly `steps` entries away instead of short of it.
    // anchorWidgetPos is the widget-space point to pin; nullopt pivots about the
    // canvas centre, which is what the menu/keyboard zoom has always done.
    void stepZoomAnimated(int steps, const std::optional<QPointF>& anchorWidgetPos);
    // Viewport + on-screen canvas size in screen pixels. Returns false when the
    // widget/document is not measurable yet (so callers can no-op).
    bool viewportCanvasMetrics(double& vw, double& vh,
                               double& cw, double& ch) const;
    // Visible geometry outside the page, in the same frame the pan clamp and
    // the scrollbars work in — what makes the reachable desk grow with the
    // drawing. See ViewportCamera::deskRect.
    QRectF contentScaledRect(double cw, double ch) const;
    // Syncs the overlay scrollbars (range/value/visibility/geometry) to the
    // current pan/zoom using the same ViewportCamera::panBounds() as the clamp,
    // so the Hand tool and the bars can never disagree.
    void updateScrollBars();
    // Applies a scrollbar position back to panOffset (then re-clamps).
    void onScrollBarMoved();
    bool hasAnimatedSelectionOverlay() const;
    void updateSelectionAnimation();
    void setupLayerFBO(Layer* layer);
    // Grow a (flattened) raster layer's cpuImage so it spans requiredLayerRect
    // (in layer-pixel coords). Adjusts the node transform to keep the visual
    // position, grows the mask, and re-syncs GPU resources. Reports the pixel
    // offset existing content shifted by, so the caller can remap coordinates.
    // Returns true if the layer actually grew.
    bool expandLayerToRect(LayerTreeNode* node, Layer* layer,
                           const QRect& requiredLayerRect, QPoint* outOffset);
    QPointF screenToDocument(QPointF screenPos);
    void commitTextEdit();
    void rerenderTextLayer();
    void fitTextLayerTransformToImage(LayerTreeNode* node);
    void resizeParagraphTextBoxToTransform(LayerTreeNode* node, bool editing);
    int textLayerCharAt(LayerTreeNode* node, QPointF screenPos);
    TextLayerData* activeTextData();
    bool activeContentEditable() const;
    // Selection-aware character styling (applies to the active selection /
    // insertion point while editing, or the whole layer otherwise).
    void applyTextCharStyle(const std::function<void(TextSpan&)>& fn);
    // Paragraph styling (applies to paragraphs touched by the selection /
    // caret while editing, or all paragraphs otherwise).
    void applyTextParagraphStyle(const std::function<void(ParagraphStyle&)>& fn);
    QRect doQuickSelectDab(const QPointF& docPos);  // returns the touched doc rect
    // Pixel source for quick select / magic wand / magnetic lasso reads:
    // rasterStorage layers keep the truth in tiles, so cpuImage is stale.
    QImage quickToolSourceImage(Layer* layer) const;
    // Pushes a SelectionCommand for a canvas selection gesture (rect/ellipse/
    // lassos/quick select) from the snapshot taken at mouse press; no-ops when
    // the selection did not actually change.
    void pushSelectionGestureUndo(const char* name);
    // Re-projects the in-progress drag overlay after a mid-gesture zoom/pan.
    void reprojectSelectionDragOverlay();
    // ── Polygonal lasso helpers ──
    void polyLassoMousePress(QMouseEvent* e);
    void finalizePolyLasso();
    void cancelPolyLasso();
    void updatePolyLassoOverlay();
    void updateMagneticEdgeMap();
    QPointF documentToLayerImage(QPointF docPos, Layer* layer) const;
    QPointF layerImageToDocument(QPointF imagePos, Layer* layer) const;
    QPointF snapToEdge(QPointF docPos);
    void bakeTextLayerResolution(LayerTreeNode* node);
    // TODO - review
    // Scans |groupNode|'s descendants for Point text and Shape layers, bakes
    // them at the current world scale, and appends TextEditCommand /
    // ModifyShapeCommand entries to |composite|.  Returns true if any child
    // was actually baked (i.e. needed a re-render).
    bool bakeGroupVectorChildrenToComposite(LayerTreeNode* groupNode,
                                            const QString& cmdName,
                                            class CompositeCommand& composite);
    // Bakes a single directly-selected Point-text or Shape node at its current
    // world scale and appends the matching TextEditCommand / ModifyShapeCommand
    // to |composite| (storing |beforeTransform| as the undo transform). Emits
    // layerChanged so the options bar follows the recalculated values. Returns
    // true if the node was a vector layer that got baked.
    bool bakeVectorNodeToComposite(LayerTreeNode* node, int flatIndex,
                                   const QTransform& beforeTransform,
                                   const QString& cmdName,
                                   class CompositeCommand& composite);
    void doAlignLayer(int alignmentType);
    void fillBucket(QPointF screenPos);
    void eyedropperSample(QPointF screenPos, Qt::MouseButton button, Qt::KeyboardModifiers modifiers);
    // Moves/fills the eyedropper's hover read-out (hex + RGBA) for `screenPos`,
    // or hides it when the sample is invalid. Shared by the Eyedropper tool's
    // hover and by the colour-dialog pick drag.
    void updateEyedropperReadout(QPointF screenPos, const QColor& color);
    void hideEyedropperReadout();
    // Which handles the selection frame is showing. Falls back to Scale on its
    // own once the selection changes, so nothing has to remember to reset it.
    HandleMode activeHandleMode() const;
    void setHandleModeForCurrentSelection(HandleMode mode);
    QPointF constrainedGradientPoint(QPointF start, QPointF current,
                                     Qt::KeyboardModifiers modifiers) const;
    void beginGradientDrag(QPointF screenPos);
    void updateGradientDrag(QPointF screenPos, Qt::KeyboardModifiers modifiers);
    void endGradientDrag(QPointF screenPos, Qt::KeyboardModifiers modifiers);
    void cancelGradientDrag();
    LayerTreeNode* freeTransformNode() const;
    void captureMultiResizeStartTransforms();
    std::vector<int> collectTransformableSelectedIndices(bool requireLayer);
    void invalidateMultiOutlineCache();
    std::vector<int> multiSelectionSignature() const;
    bool multiOutlineMatchesSelection() const;
    // Recomputes the cached multi-selection frame (AABB of every transformable
    // participant, groups included). Returns false (cache invalid) when the
    // selection has no transformable participant.
    bool computeMultiSelectionBbox();
    // Group transform (single active group reuses the multi-select bbox engine):
    bool activeIsSingleGroup() const;
    // The group's visual frame, ALWAYS fresh (no cache): the AABB of its leaf
    // descendants computed in the group's LOCAL space, then mapped by the group's
    // accumulatedTransform(). So the frame rotates/scales with the group (like a
    // single layer's frame) and follows any change to the children. *ok is set
    // false when the group has no visible leaf (or a degenerate transform).
    QTransform groupFrameTransform(const LayerTreeNode* group, bool* ok = nullptr) const;
    // World-NDC corners of groupFrameTransform(); empty when not valid.
    QPolygonF groupUnionCorners(const LayerTreeNode* group) const;
    void updateRulerGuideOverlay();
    QPointF canvasToRulerOverlayPoint(QPointF canvasPos) const;
    bool beginGuideInteraction(QPointF screenPos);
    void updateGuideInteraction(QPointF screenPos);
    void finishGuideInteraction(QPointF screenPos);
    bool updateGuideHover(QPointF screenPos);
    QRect cachedLayerVisiblePixelBounds(const Layer* layer) const;
    QPolygonF layerCanvasSnapCorners(const LayerTreeNode* node) const;
    QRectF nodeDocumentBounds(const LayerTreeNode* node) const;

    // ── Hierarchical selection (see the block comment in CanvasView.cpp) ──
    // Every leaf object under the cursor, front-to-back. pickLayerAtScreenPos
    // is the front of this stack; Alt+click walks further down it.
    std::vector<int> pickLayerStackAtScreenPos(QPointF screenPos, bool tightToContent);
    // The leaf's ancestor that sits directly inside Document::editingGroup() —
    // the node a click at the current hierarchy level actually selects.
    // `pierce` (Ctrl) returns the leaf itself.
    LayerTreeNode* resolveClickTarget(int leafFlatIndex, bool pierce) const;
    // Resolves and applies a canvas click. False means the click hit nothing,
    // which is the caller's cue to start a box selection.
    bool applyHierarchicalClick(QPointF screenPos, Qt::KeyboardModifiers mods);
    // Descends one hierarchy level into the group under the cursor.
    bool enterGroupAtScreenPos(QPointF screenPos);
    bool clickHitsSelection(QPointF screenPos);
    int flatIndexOfNode(const LayerTreeNode* node) const;
    double screenLengthToCanvasNdcX(double px) const;

    // Alt+click cycling state: where the cycle started and how deep into the
    // stack of overlapping objects it has walked.
    QPointF m_overlapCycleAnchor;
    int m_overlapCycleIndex = 0;
    QRectF currentTransformDocumentBounds() const;
    QPointF documentDeltaFromScreenDelta(QPointF screenDelta) const;
    QTransform transformWithDocumentDelta(const LayerTreeNode* node,
                                          const QTransform& startTransform,
                                          QPointF deltaDoc) const;
    SnapContext currentSnapContext(const RulerGuideSettings& settings);
    // Candidate supply for Snap to Objects, built once per gesture (see
    // transform/SnapTargets.hpp) and released with the other per-gesture snap
    // caches. The active selection is excluded: an object must not snap to
    // itself or to the objects moving with it.
    void ensureSnapTargets();
    void prepareSnapMoveBounds();
    bool applySnapMoveFromStart(QPointF currentMouseScreen,
                                Qt::KeyboardModifiers modifiers);
    void translateNodeByDocumentDelta(LayerTreeNode* node, QPointF deltaDoc);
    // Realigns a moved node onto whole document pixels. A layer sitting at a
    // fractional document offset is resampled by BOTH compositors for as long as
    // it stays there, so one drag would otherwise leave it permanently soft.
    void snapNodeToPixelGrid(LayerTreeNode* node);
    // A resize's snap as a canvas-NDC frame correction (a scale about the
    // anchor): translating the result would drag the anchor edge along.
    bool resizeSnapFrameCorrection(const QTransform& newTransform,
                                   Qt::KeyboardModifiers modifiers,
                                   QTransform& correction);
    void clearSnapFeedback();
    void clearSnapBoundsCache();
    // Snaps one free document point — what shape creation, the pen tool and
    // node editing need. Returns the point unchanged (and clears the
    // indicators) when snapping is off or suspended.
    QPointF snapDocumentPoint(QPointF documentPoint, Qt::KeyboardModifiers modifiers);
    QPointF snapScreenPoint(QPointF screenPos, Qt::KeyboardModifiers modifiers);
    QPointF snapCanvasNdcPoint(QPointF ndcPoint, Qt::KeyboardModifiers modifiers);
    // Snap correction for a path-node drag, in the path's own local space.
    QPointF pathNodeSnapCorrection(const VectorPath& path, int commandIndex,
                                   const QPointF& delta);

    Document* m_doc;
    ImageController* m_controller = nullptr;
    // selectedTool — the real toolbar tool (see currentTool()/selectedTool()).
    Tool m_currentTool = Tool::Move;
    // temporaryOverrideTool — a tool activated for as long as a contextual
    // shortcut (modifier/key) is held (spring-loaded override). While set, the canvas
    // dispatches input and draws the cursor for THIS tool, but the toolbar,
    // options bar, command history and persistent tool state stay on the
    // selected tool. Resolved centrally by resolveTemporaryOverride() so the
    // rule lives in one place instead of being scattered across the tools.
    std::optional<Tool> m_temporaryOverrideTool;
    // Computes which temporary override (if any) the given modifiers imply for the
    // selected tool. The single source of truth for contextual shortcuts.
    std::optional<Tool> resolveTemporaryOverride(Qt::KeyboardModifiers mods) const;
    // Recomputes the override and, if it changed, refreshes the cursor/preview.
    // Never touches toolbar/history/options bar and never emits toolChanged. Call on
    // modifier key transitions and focus changes. The no-arg form reads the live
    // modifier state; the explicit form is used by the app-wide key event filter,
    // which derives the post-transition state from the event itself (the live state
    // is not yet settled while a modifier's own press/release is being filtered).
    void refreshTemporaryOverride();
    void refreshTemporaryOverride(Qt::KeyboardModifiers mods);
    // Force-disarms every spring-loaded / modifier-held interaction (contextual
    // override + Space pan) and snaps the cursor back to the selected tool. Used on
    // focus loss, where the key-release that would normally disarm them never lands.
    void disarmHeldModifierState();
    QCursor m_cursors[15];
    QCursor m_selectCursors[7]; // indexed by SelectType (0..6)

    bool m_panning = false;
    // Spring-loaded temporary Hand: Space held arms a pan-on-drag without
    // switching the active tool (so an in-progress crop/transform/text session
    // is preserved). Released in keyReleaseEvent.
    bool m_spacePanActive = false;
    bool m_rightButtonDown = false;
    QPointF m_rightPressPos;
    bool m_moving = false;
    QPointF m_lastMousePos;
    QPointF m_lastScreenPos;
    TransformState m_transformState;

    bool m_boxSelecting = false;
    QPointF m_boxSelectStart;
    QPointF m_boxSelectCurrent;
    std::vector<int> m_multiMoveIndices;
    std::vector<QTransform> m_multiMoveStartTransforms;
    std::vector<int> m_multiResizeIndices;
    std::vector<QTransform> m_multiResizeStartTransforms;
    float m_multiResizeGroupBboxHw = 0.0f;
    float m_multiResizeGroupBboxHh = 0.0f;
    QPointF m_multiResizeGroupBboxCenter{0.0f, 0.0f};
    float m_multiResizeGroupBboxRotation = 0.0f;
    // A group's frame leans when the group's own transform does, so the
    // cached frame needs the same four numbers a node's does. A plain
    // multi-selection is an axis-aligned union and leaves this at zero.
    float m_multiResizeGroupBboxShear = 0.0f;
    // The selector's scale/rotate handle state, and the selection it belongs
    // to. A click on an object that is already selected steps it (Inkscape's
    // SelTrans::increaseState); anything that changes the selection drops it
    // back to Scale by signature mismatch alone.
    HandleMode m_handleMode = HandleMode::Scale;
    std::vector<int> m_handleModeSelection;
    // A press that MIGHT be the click that steps the handle mode: it landed
    // inside an already-selected object's box. Only a release without a drag
    // actually steps it.
    bool m_handleModeStepPending = false;
    QPointF m_handleModeStepPressPos;
    bool m_multiResizeGroupBboxValid = false;
    std::vector<int> m_multiResizeGroupSelection;
    // Parent-accumulated transform of each multi-resize participant, captured
    // at gesture start: the world delta M is applied as
    // local' = startLocal * P * M * P^{-1}.
    std::vector<QTransform> m_multiResizeStartParentAccums;
    float m_multiResizeGroupStartHwVis = 0.0f;
    float m_multiResizeGroupStartHhVis = 0.0f;
    QPointF m_multiResizeGroupStartCenterVis{0.0f, 0.0f};
    // Captured at gesture start when resizing/rotating a single group: the
    // group's own local transform (G_start) and its parent-accumulated transform
    // (P), used by the conjugation G_new = G_start * P * M * P^{-1}.
    QTransform m_groupTransformStart;
    QTransform m_groupParentAccum;
    QElapsedTimer m_clickTimer;

    RulerGuideOverlay* m_rulerGuideOverlay = nullptr;
    bool m_guideDragging = false;
    bool m_guideCreating = false;
    GuideOrientation m_guideDragOrientation = GuideOrientation::Vertical;
    int m_guideDragIndex = -1;
    qreal m_guideDragStartPosition = 0.0;
    qreal m_guideDragCurrentPosition = 0.0;
    mutable std::unordered_map<const Layer*, QRect> m_snapVisiblePixelBoundsCache;
    std::vector<int> m_snapMoveIndices;
    std::vector<QTransform> m_snapMoveStartTransforms;
    QRectF m_snapMoveStartDocumentBounds;
    bool m_snapMoveStartDocumentBoundsValid = false;
    // Document bounds captured when a resize starts; used to detect which bbox
    // edges actually move (the rest are the fixed anchor) so resize snap only
    // pulls the moving edges.
    QRectF m_resizeStartDocBounds;
    std::unique_ptr<snaptargets::SnapTargetIndex> m_snapTargets;

    // Unified pointer state: tracks the active device + suppresses the synthetic
    // QMouseEvent the OS emits alongside each QTabletEvent. Replaces the old ad-hoc
    // m_stylusActive guard.
    CanvasInputState m_inputState;
    bool m_inputDebug = false;     // HAZOR_INPUT_DEBUG=1 enables per-event logging
    bool m_tabletViewportCursorOverride = false;
    // True while we re-enter a mouse handler with a QMouseEvent we synthesised from
    // a pen event. Lets those handlers tell our own synthesis from the OS's own
    // (duplicate) synthetic mouse, which we drop.
    bool m_synthesizingMouseFromTablet = false;
    int m_prevViewport[4] = {};

    QPointF m_canvasHalfExtents{1.0f, 1.0f};

    // Cached copy of the global Viewport/overscrollEnabled preference, refreshed
    // in the constructor and via setOverscrollEnabled() so paintGL() never hits
    // QSettings per frame.
    bool m_overscrollEnabled = true;

    // Overlay scrollbars (children of the canvas, hugging the right/bottom edge).
    // m_updatingScrollBars guards the valueChanged → onScrollBarMoved feedback
    // loop while updateScrollBars() pushes values into them.
    QScrollBar* m_hScrollBar = nullptr;
    QScrollBar* m_vScrollBar = nullptr;
    bool m_updatingScrollBars = false;

    // Wheel-pan ease-out: each wheel tick nudges m_panAnimTarget (clamped, so
    // the glide can never aim outside the valid pan range); while m_panAnimating
    // is set, paintGL() eases panOffset toward it a little more each frame and
    // clears it once they match.
    QPointF m_panAnimTarget;
    QElapsedTimer m_panAnimClock;
    bool m_panAnimating = false;

    // Zoom ease-out — same shape as the pan glide above. Ladder steps accumulate
    // into m_zoomAnimTarget and paintGL() eases m_doc->zoom toward it.
    // m_zoomAnchorCanvas is the point to hold still, in canvas-normalised
    // coordinates: that is image space, so it stays valid while both zoom and
    // pan move under it. m_wheelZoomAccum banks sub-notch wheel deltas, because
    // high-resolution wheels and trackpads send far less than 120 units per
    // event and one ladder step per event would make a single gesture fly
    // across the whole zoom range.
    float m_zoomAnimTarget = 1.0f;
    QPointF m_zoomAnchorCanvas;
    QElapsedTimer m_zoomAnimClock;
    bool m_zoomAnimating = false;
    double m_wheelZoomAccum = 0.0;

    // ── Selection state ──
    SelectType m_selectType = SelectType::Rectangular;
    SelectMode m_selectMode = SelectMode::Replace;
    bool m_selectAntiAlias = false;
    QPointF m_selectStart;
    QPointF m_selectCurrent;
    bool m_selectDragging = false;
    bool m_movingSelection = false;
    QPointF m_selectMoveStart;
    QImage m_selectMoveBefore;
    QPoint m_selectMoveCurrentDelta{0, 0};
    QRectF m_selectMoveBoundsBefore;
    bool m_transformingSelection = false;
    QImage m_selectTransformBefore;
    TransformState m_selectTransformState;
    QElapsedTimer m_antTimer;
    QTimer* m_selectAnimTimer = nullptr;

    bool m_quickSelecting = false;
    QImage m_quickSelectSrcImage;
    // Intersect-mode gesture: snapshot of the selection at press; dabs reveal
    // these values instead of writing 255 (Shift+Alt+drag).
    QImage m_quickSelectOriginal;
    float m_quickSelectTolerance = 32.0f;
    // Dab DIAMETER in document pixels, matching the brush-size default this
    // used to borrow so the tool behaves as it did.
    float m_quickSelectSize = 20.0f;

    // Snapshot taken at gesture start for the SelectionCommand pushed when a
    // canvas selection gesture commits.
    QImage m_selectGestureBefore;
    bool m_selectGestureBeforeActive = false;

    std::vector<QPointF> m_lassoPoints;
    bool m_lassoDrawing = false;
    bool m_lassoCanClose = false;

    // ── Polygonal lasso state ──
    // Vertices are stored in document/image coordinates so zoom/pan never alter
    // the saved geometry; screen coordinates are used only for hit-testing the
    // first vertex (close) and for drawing the overlay preview.
    std::vector<QPointF> m_polyLassoPoints;
    QPointF m_polyLassoPreviewDoc;
    SelectMode m_polyLassoMode = SelectMode::Replace;
    bool m_polyLassoDrawing = false;
    bool m_polyLassoCanClose = false;
    bool m_magneticEdgeReady = false;
    int m_magneticEdgeW = 0;
    int m_magneticEdgeH = 0;
    std::vector<float> m_magneticEdgeMap;
    float m_magneticSearchRadius = 12.0f;

    SelectionDragOverlay* m_selectDragOverlay = nullptr;

    bool m_hasPreview = false;
    QImage m_previewImage;
    unsigned int m_previewTexture = 0;
    processing::PreviewRenderer* m_previewRenderer = nullptr;
    LayerTreeNode* m_previewSourceNode = nullptr;
    // Layer-pixel rect the preview covers; wider than the layer's base rect when
    // the previewed filter reaches past the layer bounds (showPreview). Pending
    // until the matching preview image arrives, since the render is async.
    QRect m_previewLayerRect;
    QRect m_previewPendingLayerRect;

    bool m_editingMask = false;
    bool m_showToolpaths = false;
    MachineWorkAreaOverlay m_workArea;
    bool m_grayscaleMaskView = false;
    bool m_pendingFit = false;  // fitToView() requested before a valid size
    bool m_settingEditingMask = false;
    bool m_externalDragActive = false;
    bool m_freeTransformActive = false;
    bool m_freeTransformDirty = false;
    int m_freeTransformFlatIndex = -1;
    QTransform m_freeTransformOriginal;
    // Session-wide capture: every node touched by a gesture during the free
    // transform session, with its FIRST-seen transform. Gestures inside the
    // session never push history; commit consolidates exactly one entry from
    // these starts, and cancel restores them.
    std::vector<int> m_freeTransformSessionIndices;
    std::vector<QTransform> m_freeTransformSessionStartTransforms;

    // ── Distort / Perspective state ──
    // The quad is stored in document-pixel coordinates so zoom/pan never change
    // the geometry. Pixels are baked only on commit (OpenCV warpPerspective);
    // during the drag a projective overlay previews the warp.
    DistortPreviewOverlay* m_distortOverlay = nullptr;
    SelectRadiusOverlay* m_selectRadiusOverlay = nullptr;
    GradientDragOverlay* m_gradientOverlay = nullptr;
    bool m_distortActive = false;
    bool m_distortDirty = false;
    int m_distortFlatIndex = -1;
    TransformMode m_distortMode = TransformMode::Distort;
    TransformQuad m_distortQuad;       // current editable quad (document px)
    TransformQuad m_distortDragStartQuad;
    TransformQuad m_distortLastValidQuad;
    int m_distortDragCorner = -1;
    QPointF m_distortDragStartCorner;
    bool m_distortAxisLocked = false;
    bool m_distortAxisHorizontal = true;
    QTransform m_distortOriginalTransform;
    // Pre-session snapshots (state when distort was entered) — used by cancel and
    // to detect whether the session changed anything at commit.
    QImage m_distortBeforeImage;
    std::shared_ptr<DistortData> m_distortBeforeData;
    // Per-drag snapshots (state at the start of the current handle drag) so each
    // handle movement becomes its own undo step, pushed on release.
    QImage m_distortDragBeforeImage;
    std::shared_ptr<DistortData> m_distortDragBeforeData;
    QTransform m_distortDragBeforeTransform;
    int m_distortSessionSteps = 0; // undo entries pushed during this session
    // DistortData::sourceImage premultiplied, for warpDistort(). Cached because
    // a live drag re-warps every frame while the source never changes, and
    // premultiplying a full-resolution source costs more than the warp itself
    // (the warp is O(preview buffer), the conversion O(source)). Keyed on the
    // source's QImage cache key, so any reassignment invalidates it.
    QImage m_distortPremulSource;
    qint64 m_distortPremulKey = 0;
    void distortMousePress(QMouseEvent* e);
    void distortMouseMove(QMouseEvent* e);
    void distortMouseRelease(QMouseEvent* e);
    void updateDistortOverlay();
    QPolygonF distortQuadToScreen() const;
    void renderDistortLayer(bool highQuality);
    // On-screen LOD scale for the live-drag warp (≤1.0): render no more pixels
    // than the viewport shows so distorting large layers stays responsive.
    double distortPreviewScale(const QRect& footprintDoc) const;

    bool m_autoSelect = true;
    bool m_autoSelectGroup = false;
    bool m_showTransformControls = true;
    int m_alignTarget = 0; // 0=Canvas, 1=Selection

    TextToolState m_textToolState = TextToolState::Idle;
    bool m_contextualTextEdit = false;
    TextEditorController m_textEditor;
    int m_textLayerIndex = -1;
    int m_textDragStart = -1;
    TextLayerData m_textBeforeSnapshot;
    QTransform m_textBeforeTransform;
    // ── Live text colour preview state (see previewTextColor) ──
    // m_textColorPreviewData is the layer the session started on: if the user
    // selects another layer while the dialog is open the session stops instead
    // of recolouring the wrong text.
    bool m_textColorPreview = false;
    int m_textColorPreviewIndex = -1;
    TextLayerData* m_textColorPreviewData = nullptr;
    TextLayerData m_textColorPreviewBefore;
    QTransform m_textColorPreviewTransform;
    QColor m_textColorPreviewColor;
    QPointF m_textCreateStart;
    bool m_textCreatingBox = false;

    // ── Fill Bucket state ──
    int m_fillBucketTolerance = 32;
    QColor m_fillBucketColor = Qt::black;

    // ── Curves editor image-pick state (0 = disarmed) ──
    int m_curvesPickMode = 0;
    bool m_curvesTargetDragging = false;
    double m_curvesTargetStartY = 0.0;

    // ── Colour-dialog eyedropper state (see setColorPickArmed) ──
    bool m_colorPickArmed = false;
    bool m_colorPickDragging = false;

    // ── Hue/Saturation editor eyedropper state ──
    // 0 = disarmed, 1 = main (recenter range, one-shot click), 2 = add range,
    // 3 = subtract range. Add/Subtract support click-drag to sample many hues.
    int m_hueSatPickMode = 0;
    bool m_hueSatDragging = false;
    // True while an adjustment layer is being live-dragged in the Properties panel.
    bool m_adjustmentLiveEdit = false;

    // ── Gradient tool state ──
    GradientDefinition m_gradientDefinition;
    BlendMode m_gradientBlendMode = BlendMode::Normal;
    float m_gradientOpacity = 1.0f;
    bool m_gradientDragging = false;
    QPointF m_gradientStartImage;
    QPointF m_gradientCurrentImage;
    QPointF m_gradientStartScreen;
    QPointF m_gradientCurrentScreen;

    // ── Eyedropper tool state ──
    SampleMode m_eyedropperSampleMode = SampleMode::Composite;
    SampleSize m_eyedropperSampleSize = SampleSize::Point;
    bool m_eyedropperHovering = false;
    QColor m_eyedropperHoverColor;
    QPointF m_eyedropperScreenPos;
    QLabel* m_eyedropperOverlay = nullptr;
    // The colour square inside the read-out. A child of the label, so the
    // label's own geometry and edge-flipping keep working untouched — the room
    // for it comes from the label's extra right padding.
    QLabel* m_eyedropperSwatch = nullptr;
    QLabel* m_transformOverlay = nullptr;

    // ── Crop tool state ──
    enum class CropHandleId { None, TopLeft, Top, TopRight, Right, BottomRight, Bottom, BottomLeft, Left, Inside };
    enum class CropGuideType { None, RuleOfThirds, GoldenRatio, Grid };
    QRectF m_cropRect{ -1.0f, -1.0f, 2.0f, 2.0f };
    bool m_cropActive = false;
    bool m_cropDragging = false;
    CropHandleId m_cropHandle = CropHandleId::None;
    QPointF m_cropDragStart;
    QRectF m_cropDragOrigRect;
    QSizeF m_cropLockedRatio{ 0.0f, 0.0f };
    CropGuideType m_cropGuideType = CropGuideType::RuleOfThirds;
    float m_cropOverlayOpacity = 0.40f;
    float m_cropRotateAngle = 0.0f;
    bool m_cropRotating = false;

    void resetCropToCanvas();
    void commitCrop();
    CropHandleId cropHandleAtScreen(QPointF screenPos) const;
    QCursor cropCursorForHandle(CropHandleId handle) const;

    // ── Shape tool state ──
    void beginShapeDrag(QPointF ndcStart);
    void updateShapeDrag(QPointF ndcCurrent, Qt::KeyboardModifiers mods);
    void endShapeDrag();
    void cancelShapeDrag();
    void renderShapePreview(QPainter& p, const QMatrix4x4& vm, float zoom);
    // Canvas NDC -> this widget's pixels, for the zoom/pan the document is at.
    // Shared by the shape tool's drag preview and setGeometryPreview(), which
    // both hand a QPainterPath to the same screen-space overlay.
    QTransform ndcToScreenTransform() const;
    // The paths setGeometryPreview() was last given, in canvas NDC, so the
    // projection can be redone after a zoom or a pan, plus the transform the
    // overlay currently holds them under -- which is what lets the
    // re-projection run from paintGL() and cost nothing while the view is
    // still.
    std::vector<VectorPath> m_geometryPreviewNdc;
    QTransform m_geometryPreviewXf;

    bool m_shapeDragging = false;
    QPointF m_shapeStartNdc;
    QPointF m_shapeCurrentNdc;
    ShapeData m_shapePreviewData;
    ShapePreviewOverlay* m_shapePreviewOverlay = nullptr;
    ShapeData m_customShapeTemplate;
    QString m_customShapeError;
    bool m_customShapeTemplateValid = false;
    // shape tool options (synced from options bar)
    ShapeToolMode m_shapeToolType = ShapeToolMode::Rectangle;
    QColor m_shapeFillColor{200, 200, 200, 255};
    bool m_shapeFillEnabled = true;
    QColor m_shapeStrokeColor{0, 0, 0, 255};
    bool m_shapeStrokeEnabled = true;
    float m_shapeStrokeWidth = 0.002f;
    float m_shapeOpacity = 1.0f;
    float m_shapeCornerRadius = 0.0f;
    int m_shapeSides = 6;
    bool m_shapeAntiAlias = true;

    // ── Pen / Node path editing state ──
    void beginPenPoint(QPointF screenPos);
    void updatePenPoint(QPointF screenPos);
    void endPenPoint();
    void cancelPenPath();
    void removeLastPenPoint();
    void beginNodeInteraction(QPointF screenPos, Qt::KeyboardModifiers modifiers);
    void updateNodeInteraction(QPointF screenPos);
    void endNodeInteraction();
    void cancelNodeInteraction();
    void updatePathOverlay(QPointF previewScreen = QPointF());
    void updatePathContext();
    QTransform activePathLocalToCanvas() const;
    QPointF screenToActivePathLocal(QPointF screenPos) const;
    QPointF activePathLocalToScreen(QPointF localPos) const;
    int pathNodeAtScreen(QPointF screenPos) const;
    int pathHandleAtScreen(QPointF screenPos, int* side) const;
    int pathSegmentAtScreen(QPointF screenPos, double* t = nullptr) const;
    ShapeData* activeEditableShape() const;
    void markPathNonParametric(ShapeData& data) const;
    bool commitPathMutation(const std::function<bool(VectorPath&)>& mutate);

    // ── Measure tool state ──
    // The probe is stored in DOCUMENT pixels and projected to the screen on
    // every frame, so zooming or panning moves the measurement without
    // re-solving a single intersection. recomputeMeasurement() is the
    // expensive half and runs only when an endpoint or an option changes.
    void beginMeasureProbe(QPointF screenPos, Qt::KeyboardModifiers modifiers);
    void updateMeasureProbe(QPointF screenPos, Qt::KeyboardModifiers modifiers);
    void endMeasureProbe();
    void recomputeMeasurement();
    // The snap index, guaranteed fresh and built under MEASURE's rules.
    void ensureMeasureTargets();
    void updateMeasureOverlay();
    void updateMeasureHover(QPointF screenPos);
    // Which endpoint the cursor is over: 0 start, 1 end, -1 neither. A
    // finished measurement is re-adjustable by its ends, which is the whole
    // reason it outlives the drag that created it.
    int measureKnotAtScreen(QPointF screenPos) const;

    MeasureOverlay* m_measureOverlay = nullptr;
    measure::Options m_measureOptions;
    measure::Result m_measureResult;
    measure::HoverInfo m_measureHover;
    std::optional<QPointF> m_measureStartDoc;
    std::optional<QPointF> m_measureEndDoc;
    // The hover read-out belongs to the CURSOR, not to the document, so it is
    // kept in screen px: a zoom that does not move the mouse must not slide
    // the box out from under the pointer it is annotating.
    QPointF m_measureHoverScreen;
    bool m_measureDragging = false;
    // Document generation the measure tool last read its target index at —
    // see ensureMeasureTargets() for why this one consumer needs it.
    uint64_t m_measureTargetsGeneration = 0;
    // 0 = the start knot is being dragged, 1 = the end knot, -1 = the drag
    // is laying down a fresh probe.
    int m_measureDragKnot = -1;

    // -- Go To Position tool state --
    // The work-space point under the cursor, or nullopt when the canvas
    // cannot name one (no document). Work space and not screen px because
    // that is what the machine is commanded in and what the read-out shows;
    // the projection back to the screen happens every frame in
    // updateGoToPositionOverlay().
    std::optional<geometry::PointUm> goToPositionTargetAt(QPointF screenPos);
    void updateGoToPositionOverlay();

    GoToPositionOverlay* m_goToOverlay = nullptr;
    // Kept in SCREEN px, like the measure hover: a zoom that does not move
    // the mouse must not slide the reticle out from under the pointer.
    std::optional<QPointF> m_goToAimScreen;
    // The last point actually sent, in work space, so the marker stays on
    // that spot on the bed across a zoom or a pan.
    std::optional<geometry::PointUm> m_goToSentWork;
    QString m_goToBlockedReason;
    QString m_goToCaution;

    PathEditOverlay* m_pathOverlay = nullptr;
    ShapeData m_penData;
    ShapeData m_pathGestureBefore;
    QTransform m_pathGestureLocalToCanvas;
    std::vector<int> m_pathSelectedNodes;
    int m_pathSelectedSegment = -1;
    int m_pathEditIndex = -1;
    int m_pathDragNode = -1;
    int m_pathDragHandleSide = -1;
    QPointF m_pathDragStartLocal;
    QPointF m_penPressLocal;
    QPointF m_penOutgoingHandle;
    QPointF m_penPreviewLocal;
    bool m_penHasOutgoingHandle = false;
    bool m_penActive = false;
    bool m_penDraggingPoint = false;
    bool m_pathNodeDragging = false;
    bool m_pathHandleDragging = false;
    bool m_pathGestureChanged = false;
    bool m_pathPreviewSession = false;
    int m_penMode = 0; // 0 = Bezier (click/drag), 1 = polyline

    GPUViewport* m_gpuViewport = nullptr;
};
