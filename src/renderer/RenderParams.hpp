#pragma once

#include "geometry/PointUm.hpp"
#include "geometry/RectUm.hpp"

#include "core/GridTypes.hpp"
#include "transform/TransformTypes.hpp"

#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QElapsedTimer>
#include <vector>

class Document;
class TextEditorController;

// The selected machine's bed, as the canvas can draw it (CAM-ARCHITECTURE.md
// §C.4). Everything here is in WORK-space micron, the same frame the
// toolpath overlay uses, because that is the frame the canvas IS -- the
// device-space numbers behind it (MachineView::deviceCorners()) are what
// `home` and the two axis tips are derived from, and are what makes
// origin/invertX/invertY/swapXY visible: without them a mirrored
// configuration looked identical on screen and only showed up in the
// material.
//
// Filled by MainWindow from the active MachineProfile and pushed through
// CanvasView; zero/`visible == false` when no machine is selected.
struct MachineWorkAreaOverlay {
    bool visible = false;
    units::Micron bedWidthUm = 0;
    units::Micron bedHeightUm = 0;
    // Bed minus the machine's margin -- the area a job may actually use,
    // and exactly what JobValidator enforces (both ask
    // MachineView::usableWorkArea()), so the line a job must stay inside is
    // the line that gets drawn. A RECT, not a size: the keep-out sits at the
    // device's home corner, which on a mirrored axis insets the work-space
    // left/top edges instead of the right/bottom ones.
    geometry::RectUm usableUm;
    // Work-space position of device (0,0): the machine's own origin corner,
    // and the point the origin marker is drawn at. Together with the two
    // tips below this is machineOriginMarker() -- derived there, next to the
    // transform GrblCompiler uses, never recomputed here.
    geometry::PointUm homeUm;
    // Work-space positions a short way along device +X and +Y from home --
    // drawn as two arrows, so the axis directions are visible rather than
    // implied.
    geometry::PointUm xAxisTipUm;
    geometry::PointUm yAxisTipUm;
    // The user origin (feat-audid-origin.md §3), when one has been captured:
    // the spot a User Origin job is placed from. MachineController's own
    // value, in the same work frame as everything above -- it is where the
    // head WAS when Set origin was clicked, mapped back through the same
    // transform the position readout uses.
    bool hasUserOrigin = false;
    geometry::PointUm userOriginUm;
};

struct RenderParams {
    Document* doc = nullptr;

    // ── Projection ──────────────────────────────────────────
    QPointF canvasHalfExtents{1.0f, 1.0f};

    // ── Tool state ──────────────────────────────────────────
    int   currentTool            = 0;
    bool  editingMask            = false;
    bool  grayscaleMaskView      = false;
    bool  showTransformControls  = true;

    // On-demand rubylith overlay of the active layer's mask (decoupled from
    // editingMask). When set, the per-layer compositor draws the red overlay.
    bool  showMaskOverlay        = false;
    float maskOverlayOpacity     = 0.5f;

    // True while an edit is mutating the composite live without bumping the
    // document's compositionGeneration (active brush/eraser stroke, transform
    // or shape drag, text editing). The GPU falls back to its per-layer
    // compositor for these frames instead of the cached CPU projection.
    bool  liveEdit               = false;

    // ── Preview ─────────────────────────────────────────────
    bool        hasPreview       = false;
    unsigned int previewTexture  = 0;
    // Layer-pixel rect previewTexture covers. Wider than the layer's base rect
    // when the previewed filter reaches past the layer bounds — the committed
    // filter grows the layer for that, so the preview is drawn on the same
    // larger quad. See CanvasView::showPreview.
    QRect       previewLayerRect;

    // ── Selection ───────────────────────────────────────────
    int          selectType          = 0;
    QPointF      selectStart;
    QPointF      selectCurrent;
    bool         selectDragging      = false;
    bool         lassoDrawing        = false;
    bool         lassoCanClose       = false;
    std::vector<QPointF>* lassoPoints = nullptr;
    QElapsedTimer*         antTimer   = nullptr;

    // ── Crop ────────────────────────────────────────────────
    QRectF cropRect;
    bool   cropActive         = false;
    int    cropGuideType      = 0;
    float  cropOverlayOpacity = 0.4f;

    // ── Transform / Move ────────────────────────────────────
    bool transformingSelection = false;
    bool  activeMultiTransform  = false;
    float multiBboxCenterX      = 0.0f;
    float multiBboxCenterY      = 0.0f;
    float multiBboxHw           = 1.0f;
    float multiBboxHh           = 1.0f;
    float multiBboxRotation     = 0.0f;
    float multiBboxShear        = 0.0f;
    HandleMode handleMode       = HandleMode::Scale;

    // ── Box Selection ───────────────────────────────────────
    bool    boxSelecting = false;
    QPointF boxSelectStart;
    QPointF boxSelectCurrent;

    // ── Text ────────────────────────────────────────────────
    int   textToolState  = 0;
    int   textLayerIndex = -1;
    TextEditorController* textEditor = nullptr;

    // ── Viewport size (width/height from QOpenGLWidget) ────
    int viewportW = 0;
    int viewportH = 0;

    // ── Reference grid (Properties panel ▸ Document ▸ Grid) ─
    // Drawn as a canvas decoration, behind every layer — see
    // GPUViewport::renderCanvasDecorations.
    GridSettings grid;

    // ── Machine/work-area overlay ───────────────────────────
    // The origin marker is persistent; the bed outline follows showToolpaths.
    MachineWorkAreaOverlay workArea;

    // ── Toolpath preview (CAM-ARCHITECTURE.md §A.5.2/§C.11) ─
    // Set for the Prepare AND Burn views (the one place a job is actually
    // submitted had no preview at all); see GPUViewport::renderToolpathOverlay.
    bool showToolpaths = false;
};
