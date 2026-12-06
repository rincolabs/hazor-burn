#pragma once

#include <QMatrix4x4>
#include <QPointF>
#include <QRect>
#include <QTransform>
#include <vector>
#include <memory>

class Document;
class LayerTreeNode;
class GPUViewport;

class LayerCompositor {
public:
    LayerCompositor() = default;

    // Main entry: walks all visible layers bottom→top straight into the screen
    // target, handling blend modes, masks, and delegating tile draws to
    // GPUViewport.
    void composite(Document* doc,
                   const QMatrix4x4& viewMvp,
                   const QPointF& canvasHalfExtents,
                   bool editingMask,
                   bool grayscaleMaskView,
                   bool hasPreview,
                   unsigned int previewTexture,
                   // Layer-pixel rect the preview texture covers. Larger than the
                   // layer's base rect when the filter being previewed reaches
                   // past the layer bounds and the committed version will grow
                   // the layer for it (ImageController::growLayerForFilter), so
                   // the preview has to be placed on the same, larger quad.
                   // Empty/base-sized => plain base-rect preview.
                   const QRect& previewLayerRect,
                   bool forceFullResLod,
                   // An edit is in flight (stroke, drag, text editing) — this
                   // frame is one of a gesture, not a settled document. Only
                   // the CAM image bake reads it, to stand aside while the
                   // pixels under it are being painted (renderNodes).
                   bool liveEdit,
                   bool showMaskOverlay,
                   float maskOverlayOpacity,
                   GPUViewport* gpu);

private:
    // soleNode: when non-null, every node but that one is skipped. Used to
    // re-render a single clipping base into the clip-alpha buffer through the
    // very same draw code the stack uses, so the alpha the clip reads cannot
    // disagree with the pixels the base actually shows (§4.6). Its own
    // opacity/mask stay in — alphaBase includes them — while its blend mode has
    // no effect on the alpha reaching a transparent buffer, so nothing has to be
    // overridden for the capture.
    //
    // A Group base works through the very same mechanism: the filter runs before
    // the Group branch, so the group's children follow with the filter cleared.
    // Over the transparent capture buffer that reduces to "the group's own
    // content", which is what DocumentCompositor's buildGroupStage builds.
    void renderNodes(const std::vector<std::unique_ptr<LayerTreeNode>>& nodes,
                     Document* doc,
                     const QMatrix4x4& viewMvp,
                     const QPointF& canvasHalfExtents,
                     bool editingMask,
                     bool hasPreview,
                     unsigned int previewTexture,
                     const QRect& previewLayerRect,
                     bool forceFullResLod,
                     bool liveEdit,
                     bool showMaskOverlay,
                     float maskOverlayOpacity,
                     GPUViewport* gpu,
                     const LayerTreeNode* soleNode = nullptr);
};
