#include "LayerCompositor.hpp"
#include "GPUViewport.hpp"
#include "renderer/VectorRasterPass.hpp"
#include "renderer/VectorPassDebug.hpp"
#include "core/AdjustmentTypes.hpp"
#include "core/HueSaturationData.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ViewportCamera.hpp"
#include "core/RenderScheduler.hpp"

#include <QOpenGLFunctions>
#include <QOpenGLContext>
#include <QDebug>
#include <QSize>

#include <array>

// Per-frame compositor tracing. These run for every layer on every composite,
// so they are gated behind an env flag (BLEND_DEBUG=1) to keep brush strokes
// fluid — the logging is preserved, just off by default. The idiom evaluates the
// "<<" chain only when enabled, costing nothing on the hot path otherwise.
namespace {
const bool gBlendDebug = qEnvironmentVariableIntValue("BLEND_DEBUG") != 0;
}
#define BLENDDBG() if (!gBlendDebug) {} else qDebug()

// VEC_DEBUG tally for the live path: what this compositor drew versus what it
// handed to the vector pass. File scope because renderNodes recurses and this
// class is constructed per frame; it is GL-bound, so UI thread only.
namespace {
struct LiveTally {
    int drawn = 0;
    int handedToVectorPass = 0;
    int noTexture = 0;
    int groups = 0;
};
LiveTally gLiveTally;
}

static QMatrix4x4 layerRectSubMatrix(const QRect& bounds, const QSize& baseSize)
{
    const float baseW = static_cast<float>(baseSize.width());
    const float baseH = static_cast<float>(baseSize.height());
    const float left = static_cast<float>(bounds.x()) / baseW * 2.0f - 1.0f;
    const float right = static_cast<float>(bounds.x() + bounds.width()) / baseW * 2.0f - 1.0f;
    const float top = 1.0f - static_cast<float>(bounds.y()) / baseH * 2.0f;
    const float bottom = 1.0f - static_cast<float>(bounds.y() + bounds.height()) / baseH * 2.0f;

    QMatrix4x4 m;
    m.translate((left + right) * 0.5f, (top + bottom) * 0.5f);
    m.scale((right - left) * 0.5f, (top - bottom) * 0.5f);
    return m;
}

// `quad` overrides the layer rect the mask is aligned to. It is only passed for
// a padded filter preview, whose quad covers more than the layer's own base rect
// (see the preview block in renderNodes); everything else asks for the layer's
// mask target bounds by leaving it null.
static bool maskOverlayGeometry(const Layer* layer,
                                QMatrix4x4* mvpSubMatrix,
                                QVector2D* maskUvOffset,
                                QVector2D* maskUvScale,
                                const QRect& quad = QRect())
{
    if (!layer || !mvpSubMatrix || !maskUvOffset || !maskUvScale)
        return false;

    const QSize base = layer->rasterBaseSize();
    const int mW = layer->maskImage.width();
    const int mH = layer->maskImage.height();
    if (layer->isShapeLayer()) {
        mvpSubMatrix->setToIdentity();
        *maskUvOffset = QVector2D(0.0f, 0.0f);
        *maskUvScale = QVector2D(1.0f, 1.0f);
        return mW > 0 && mH > 0;
    }

    const QRect bounds = quad.isEmpty() ? layer->maskTargetBounds() : quad;
    if (base.width() <= 0 || base.height() <= 0 || mW <= 0 || mH <= 0 || bounds.isEmpty())
        return false;

    *mvpSubMatrix = layerRectSubMatrix(bounds, base);
    *maskUvOffset = QVector2D(static_cast<float>(bounds.left() - layer->maskOrigin.x()) / mW,
                              static_cast<float>(bounds.top() - layer->maskOrigin.y()) / mH);
    *maskUvScale = QVector2D(static_cast<float>(bounds.width()) / mW,
                             static_cast<float>(bounds.height()) / mH);
    return true;
}

void LayerCompositor::composite(Document* doc,
                                 const QMatrix4x4& viewMvp,
                                 const QPointF& canvasHalfExtents,
                                 bool editingMask,
                                 bool grayscaleMaskView,
                                 bool hasPreview,
                                 unsigned int previewTexture,
                                 const QRect& previewLayerRect,
                                 bool forceFullResLod,
                                 bool liveEdit,
                                 bool showMaskOverlay,
                                 float maskOverlayOpacity,
                                 GPUViewport* gpu)
{
    Q_UNUSED(grayscaleMaskView);
    // No frame may inherit the previous frame's clipping-mask capture: the base
    // may have been painted on, masked, moved or faded since. This also clears
    // the arm, which the main shader shares with the canvas decorations and the
    // projection display.
    gpu->resetClipAlpha();

    BLENDDBG() << "[BLENDBUG] composite roots=" << doc->roots.size()
             << "editingMask=" << editingMask
             << "hasPreview=" << hasPreview;

    // Straight to the screen target: the stack is drawn where it is seen, at the
    // resolution it is seen at. There is no document-space buffer under the live
    // composite any more, so nothing downsamples a zoomed-in object to the
    // document's pixel density and magnifies it back.
    gLiveTally = LiveTally{};
    renderNodes(doc->roots, doc, viewMvp, canvasHalfExtents,
                editingMask, hasPreview, previewTexture, previewLayerRect,
                forceFullResLod, liveEdit,
                showMaskOverlay, maskOverlayOpacity, gpu);
    VECDBG() << "LayerCompositor drew=" << gLiveTally.drawn
             << " groups=" << gLiveTally.groups
             << " handedToVectorPass=" << gLiveTally.handedToVectorPass
             << " skippedNoTexture=" << gLiveTally.noTexture
             << " roots=" << doc->roots.size()
             << " flat=" << doc->flatCount();
}

void LayerCompositor::renderNodes(
    const std::vector<std::unique_ptr<LayerTreeNode>>& nodes,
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
    const LayerTreeNode* soleNode)
{
    QOpenGLFunctions* gl = QOpenGLContext::currentContext()
                               ? QOpenGLContext::currentContext()->functions()
                               : nullptr;
    if (!gl) return;

    // Canvas NDC → the screen's clip space: pan/zoom plus the canvas→viewport
    // footprint canvasHalfExtents (= docPx / viewportPx). Every quad below is
    // positioned in canvas NDC and then multiplied by this. There is only one
    // target now — the screen — so a quad's MVP is the whole mapping instead of
    // one half of it, with the view applied later on a composite-back.
    QMatrix4x4 targetBase;
    targetBase.translate(static_cast<float>(doc->panOffset.x()),
                         static_cast<float>(doc->panOffset.y()));
    targetBase.scale(doc->zoom);
    targetBase.scale(static_cast<float>(canvasHalfExtents.x()),
                     static_cast<float>(canvasHalfExtents.y()));

    // The CAM re-style is on while the canvas is in CAM mode: the live canvas
    // IS the canvas, so the fragment flag VectorRasterPass keys on is true by
    // construction here. It decides which nodes this compositor must leave
    // alone — a text layer belongs to the vector pass only while CAM is
    // turning it into an outline.
    const bool camActive = doc->displayMode == CanvasDisplayMode::Cam;

    // A compound part's interior is painted by the vector pass, from the
    // part's merged geometry with its own fill rule, in the same sweep as its
    // contours. There is nothing for LayerTreeNode::compoundFill's sprite to
    // do any more (it is deleted with the rest of the sprite machinery).

    for (int i = static_cast<int>(nodes.size()) - 1; i >= 0; --i) {
        auto* node = nodes[i].get();
        if (!node->visible) continue;
        // Clip-alpha capture: this pass renders one base and nothing else. The
        // check sits above the Adjustment and Group branches so a Group base is
        // reached by it too, and its children are then drawn by the recursive
        // call, which clears the filter.
        if (soleNode && node != soleNode) continue;

        // ── Normal-Mode adjustment: full-canvas pass over the backdrop ──
        // Everything below this node in the current scope is already in the
        // render target; the pass re-draws the canvas quad with the adjustment
        // applied. Known limits on live frames, both settled by the CPU
        // projection (the source of truth) the moment the interaction ends:
        // a non-Normal blend mode on the adjustment node renders as Normal,
        // and the backdrop it reads is the screen target — the layers below
        // it plus whatever canvas decoration shows through them, since there
        // is no isolated stack buffer to read instead.
        if (node->type == LayerTreeNode::Type::Adjustment) {
            if (!node->isAdjustmentLayer()) continue;
            auto* lyr = node->layer.get();

            if (lyr && (lyr->maskTextureOutdated || lyr->maskTextureId == 0)
                && !lyr->maskImage.isNull()) {
                gpu->uploadMaskTexture(lyr);
            }

            const bool hasMask = lyr && lyr->maskVisible
                && lyr->maskTextureId != 0 && !lyr->maskImage.isNull()
                && lyr->maskDensity > 0.0f;

            // Canvas quad MVP (same construction as the layer draws below).
            // Single-Layer-Mode adjustments never arrive here: they are children
            // of a Layer node, which the walk below draws from its baked
            // effectedTexture without descending into them.
            const QMatrix4x4 mvp = targetBase;
            QVector2D maskUvScale(1.0f, 1.0f);
            QVector2D maskUvOffset(0.0f, 0.0f);
            // Map the canvas quad's UVs onto the document-space mask buffer
            // (the mask can be larger than the document, with a non-zero
            // origin).
            if (hasMask) {
                const float mw = static_cast<float>(lyr->maskImage.width());
                const float mh = static_cast<float>(lyr->maskImage.height());
                maskUvScale = QVector2D(doc->size.width() / mw,
                                        doc->size.height() / mh);
                maskUvOffset = QVector2D(-lyr->maskOrigin.x() / mw,
                                         -lyr->maskOrigin.y() / mh);
            }

            GLint vp[4] = {0, 0, doc->size.width(), doc->size.height()};
            gl->glGetIntegerv(GL_VIEWPORT, vp);

            // Build the per-channel LUT texture payload. Curves and Color
            // Balance both resolve to per-channel transfer LUTs; Color Balance
            // also flags the luma-restoring pass applied in the shader.
            std::array<unsigned char, 256 * 4> curveLut{};
            const unsigned char* curveLutPtr = nullptr;
            bool preserveLuminosity = false;
            {
                std::array<unsigned char, 256> r{}, g{}, b{};
                const bool haveLut =
                    adjustments::buildCurveLuts(*node->adjustment, r, g, b)
                    || adjustments::buildToneLuts(*node->adjustment, r, g, b)
                    || adjustments::buildColorBalanceLuts(*node->adjustment, r, g, b,
                                                          preserveLuminosity);
                if (haveLut) {
                    for (int i = 0; i < 256; ++i) {
                        curveLut[i * 4 + 0] = r[i];
                        curveLut[i * 4 + 1] = g[i];
                        curveLut[i * 4 + 2] = b[i];
                        curveLut[i * 4 + 3] = 255;
                    }
                    curveLutPtr = curveLut.data();
                }
            }

            // Hue/Saturation resolves to per-range slider uniforms (Master + 6
            // hue bands) + the global Colorize flag, mirroring the CPU model.
            std::array<float, huesaturation::kRangeCount> hsHue{}, hsSat{}, hsLight{};
            // 6 bands × vec4 (outerStart, innerStart, innerEnd, outerEnd).
            std::array<float, huesaturation::kBandCount * 4> hsBandRange{};
            const float* hsHuePtr = nullptr;
            const float* hsSatPtr = nullptr;
            const float* hsLightPtr = nullptr;
            const float* hsBandRangePtr = nullptr;
            bool hsColorize = false;
            if (node->adjustment->type == QLatin1String("huesaturation")) {
                const auto hs = huesaturation::HueSaturationData::fromParams(
                    node->adjustment->params);
                for (int i = 0; i < huesaturation::kRangeCount; ++i) {
                    hsHue[i]   = static_cast<float>(hs.ranges[i].hue);
                    hsSat[i]   = static_cast<float>(hs.ranges[i].saturation);
                    hsLight[i] = static_cast<float>(hs.ranges[i].lightness);
                }
                // Zero a disabled band's sliders so it is a no-op on the GPU too
                // (the CPU model skips disabled bands — keep parity).
                for (int i = 0; i < huesaturation::kBandCount; ++i) {
                    const huesaturation::HueRange& b = hs.bands[i];
                    if (!b.enabled) {
                        hsHue[i + 1] = hsSat[i + 1] = hsLight[i + 1] = 0.0f;
                    }
                    hsBandRange[i * 4 + 0] = b.outerStart;
                    hsBandRange[i * 4 + 1] = b.innerStart;
                    hsBandRange[i * 4 + 2] = b.innerEnd;
                    hsBandRange[i * 4 + 3] = b.outerEnd;
                }
                hsColorize = hs.colorize;
                hsHuePtr = hsHue.data();
                hsSatPtr = hsSat.data();
                hsLightPtr = hsLight.data();
                hsBandRangePtr = hsBandRange.data();
            }

            // Fill fades the adjustment's contribution to the composite while
            // its parameters stay as they are (§4.7). An Adjustment node is
            // never a clipping base (LayerTreeNode::canBeClipBase), so the
            // sole-node suppression the layer draws below need does not apply
            // here, and it never splits its Fill with a style bake either —
            // compositeFillOpacity() is the whole of it.
            gpu->drawAdjustmentPass(adjustments::shaderId(node->adjustment->type),
                                    node->opacity,
                                    node->compositeFillOpacity(),
                                    hasMask ? lyr->maskTextureId : 0,
                                    hasMask,
                                    lyr ? lyr->maskDensity : 1.0f,
                                    maskUvScale, maskUvOffset,
                                    mvp, vp[2], vp[3],
                                    preserveLuminosity, curveLutPtr,
                                    hsHuePtr, hsSatPtr, hsLightPtr, hsColorize,
                                    hsBandRangePtr);

            // Rubylith overlay while editing this adjustment's mask.
            if (showMaskOverlay && lyr && lyr->maskTextureId != 0
                && !lyr->maskImage.isNull() && node == doc->activeNode()) {
                gpu->renderRubylithOverlay(lyr->maskTextureId, 1, mvp,
                                           maskOverlayOpacity,
                                           maskUvOffset, maskUvScale);
            }
            continue;
        }

        if (node->type == LayerTreeNode::Type::Group) {
            // The children merge straight into the screen target. A group's own
            // blend and opacity would need the group composed as one unit in a
            // buffer of its own first; that buffer is what this phase removes,
            // so they are left to the CPU projection (DocumentCompositor), the
            // visual source of truth, which still applies all three merge
            // models. Each child's accumulatedTransform() already carries its
            // ancestor groups, so the group's own transform needs nothing here.
            BLENDDBG() << "[GroupCompose] name=" << node->name
                     << "blendMode=" << static_cast<int>(node->blendMode)
                     << "opacity=" << node->opacity
                     << "groupAccum=" << node->accumulatedTransform()
                     << "halfExtents=" << canvasHalfExtents
                     << "docSize=" << doc->size
                     << "zoom=" << doc->zoom
                     << "pan=" << doc->panOffset;
            ++gLiveTally.groups;
            renderNodes(node->children, doc, viewMvp, canvasHalfExtents,
                        editingMask, hasPreview, previewTexture, previewLayerRect,
                        forceFullResLod, liveEdit,
                        showMaskOverlay, maskOverlayOpacity, gpu);
            continue;
        }

        if (!node->layer) continue;
        // Exactly one of the two draws any given node: everything the vector
        // pass owns is drawn there, at screen resolution, with no sprite and
        // no texture of its own.
        if (render::VectorRasterPass::ownsNode(*node, camActive)) {
            ++gLiveTally.handedToVectorPass;
            VECDBG2() << "live hands \"" << node->name << "\" to the vector pass";
            continue;
        }
        {
            const bool wouldSkip = !node->layer->textureId
                                && !node->layer->rasterStorage.isEnabled();
            BLENDDBG() << "[BLENDBUG] layer=" << node->name
                     << "blendMode=" << static_cast<int>(node->blendMode)
                     << "needsShaderBlend=" << gpu->needsShaderBlend(static_cast<int>(node->blendMode))
                     << "textureId=" << node->layer->textureId
                     << "rasterStorage=" << node->layer->rasterStorage.isEnabled()
                     << "tiledSystem=" << node->layer->tiledSystem
                     << "textureOutdated=" << node->layer->textureOutdated
                     << "cpuImage=" << node->layer->cpuImage.size()
                     << "cpuNull=" << node->layer->cpuImage.isNull()
                     << "=> " << (wouldSkip ? "SKIP (no texture, no rasterStorage)" : "draw");
        }
        if (!node->layer->textureId && !node->layer->rasterStorage.isEnabled()) {
            ++gLiveTally.noTexture;
            VECDBG2() << "live skips \"" << node->name
                      << "\" (no textureId, no rasterStorage) shape="
                      << bool(node->layer->shapeData)
                      << " text=" << node->layer->isTextLayer()
                      << " mask=" << !node->layer->maskImage.isNull()
                      << " effected=" << node->usesEffectedPipeline();
            continue;
        }

        // Ensure the GPU mask texture exists before it is sampled. A mask created
        // on an already-uploaded layer (textureId != 0) only lives on the CPU
        // until some edit forces a sync — without this the rubylith overlay could
        // never see it (maskTextureId == 0). Also covers re-upload after undo
        // restored the CPU mask (maskTextureOutdated).
        if ((node->layer->maskTextureOutdated || node->layer->maskTextureId == 0)
            && !node->layer->maskImage.isNull()) {
            gpu->uploadMaskTexture(node->layer.get());
            // The mask is part of the styled/effected bake, so a CPU-side mask
            // change must rebuild it — not just re-upload the mask texture.
            if (node->usesEffectedPipeline())
                node->invalidateEffects();
        }

        // ── Clipping mask (docs/RENDER-PIPELINE.md §4.6) ──
        // The clip multiplies this layer's source alpha by the BASE layer's own
        // alpha — captured into its own buffer, never read from the current
        // render target, which already holds every layer below. Mirrors
        // DocumentCompositor::renderNodesFiltered, which resolves the base with
        // the same LayerTreeNode predicates.
        //
        // The buffer is SCREEN-sized, because the shader looks the clip up at
        // gl_FragCoord: capture and consumer have to be the same space, and the
        // capture pass goes through this very function, i.e. the same screen
        // MVP as the draws that read it.
        bool clipArmed = false;
        if (node->isClippedLayer()) {
            const LayerTreeNode* base =
                LayerTreeNode::resolveClipBase(nodes, static_cast<size_t>(i));
            if (base) {
                // A hidden base hides its whole run (its alpha is zero
                // everywhere) — the CPU path skips the layer for the same reason.
                if (!base->visible) continue;
                GLint clipVp[4] = {0, 0, 0, 0};
                gl->glGetIntegerv(GL_VIEWPORT, clipVp);
                if (gpu->clipAlphaOwner() != base
                    && gpu->beginClipAlphaCapture(clipVp[2], clipVp[3], base)) {
                    renderNodes(nodes, doc, viewMvp, canvasHalfExtents, editingMask,
                                hasPreview, previewTexture, previewLayerRect,
                                forceFullResLod, liveEdit,
                                /*showMaskOverlay=*/false, maskOverlayOpacity, gpu,
                                /*soleNode=*/base);
                    gpu->endClipAlphaCapture();
                    gpu->mainProgram()->bind();
                    gpu->bindMainVao();
                }
                // The owner check also covers a failed capture: without a buffer
                // holding this base's alpha the layer is drawn unclipped, which
                // is the same fallback the data model uses for an unresolvable
                // base. Better a too-wide layer than a blank one.
                clipArmed = (gpu->clipAlphaOwner() == base);
            }
        }

        // Fill Opacity for the draws below (docs/RENDER-PIPELINE.md §4.7).
        // LayerTreeNode::compositeFillOpacity() reads 1 for a layer whose Fill
        // is already baked into its styled base, so it cannot be applied twice.
        //
        // A sole-node render is the clipping-mask alpha capture and nothing
        // else, and a clip reads the base's *silhouette*: fading the base's
        // content does not shrink the shape the layers above it clip to — the
        // base's own opacity is folded into that alpha (§4.6), its Fill is not.
        const float fillOpacity = soleNode ? 1.0f : node->compositeFillOpacity();

        // Every draw below merges this layer straight into the target, so the
        // clip is armed across all of them (tiles included — the clip is indexed
        // in document space, so a per-tile quad samples the right texels) and
        // disarmed again before the loop moves on.
        gpu->setClipAlphaEnabled(clipArmed);

        // ── Compute per-layer MVP ──
        // Single-Layer-Mode adjustment children are not walked: they are baked
        // into effectedTexture (picked up as hasEffects below), which is what
        // the CPU compositor draws too.
        QTransform totalTransform = node->accumulatedTransform();
        if (node->layer->shapeSpriteRenderable())
            totalTransform = node->layer->shapeCache.spriteTransform;

        QMatrix4x4 mvp = targetBase * qTransformToMatrix4x4(totalTransform);
        QMatrix4x4 baseMvp = mvp; // save before effect transforms for rubylith overlay

        ++gLiveTally.drawn;
        VECDBG2() << "live draws \"" << node->name << "\" shape="
                  << bool(node->layer->shapeData)
                  << " text=" << node->layer->isTextLayer()
                  << " spriteRenderable=" << node->layer->shapeSpriteRenderable()
                  << " tex=" << node->layer->textureId
                  << " accum=" << node->accumulatedTransform()
                  << " totalTransform=" << totalTransform;

        BLENDDBG() << "[LayerDraw] name=" << node->name
                 << "accum=" << node->accumulatedTransform()
                 << "totalTransform=" << totalTransform
                 << "desk=" << gpu->deskNdc()
                 << "mvp.col3(translate)=" << mvp.column(3)
                 << "mvp.row0=" << mvp.row(0)
                 << "mvp.row1=" << mvp.row(1);

        // ── Texture selection ──
        bool usePreview = hasPreview && previewTexture
            && node == doc->activeNode();
        // Effected pipeline covers layer effects and Single-Layer-Mode
        // adjustments — both are baked into effectedTexture (mask included).
        bool hasEffects = !usePreview && node->usesEffectedPipeline()
            && node->effectedTexture;
        // CAM mode draws an IMAGE object as the engraving its preparation
        // produces (renderer/CamRasterBake.hpp), so the bake replaces the
        // node's SOURCE and nothing else: same quad, same mask, same opacity,
        // same blend, and the CPU projection substitutes it in the same place
        // (DocumentCompositor::buildLayerStage). It covers the effected bake
        // too, being derived from it.
        //
        // A live filter preview wins: that texture is the drag the user is
        // watching, and the bake of the committed pixels is a frame behind it
        // by definition. A stroke IN FLIGHT on this very node wins for the
        // same reason — its dabs land in the layer's own pixels, which the
        // bake would hide until the stroke's command invalidated it, so the
        // user would be painting blind. (forceFullResLod IS "a paint tool is
        // active": GPUViewport::render passes paintToolActive into it. The
        // liveEdit half is what keeps this to the gesture itself — a merely
        // SELECTED brush is not an edit, and the settled projection knows
        // nothing of either flag, so only a frame the projection does not
        // serve anyway is allowed to disagree with it.)
        const bool paintingThisNode =
            liveEdit && forceFullResLod && node == doc->activeNode();
        const bool hasCamBake = camActive && !usePreview && !paintingThisNode
            && node->camRasterBake.key != 0
            && node->camRasterBake.texture != 0;
        GLuint texId = node->layer->textureId;

        // Decide LOD for tiled layers (not effects/preview)
        core::RenderScheduler::LOD activeLod = core::RenderScheduler::LOD::Full;
        if (node->layer->tiledSystem && !usePreview && !hasEffects && !hasCamBake
            && !forceFullResLod) {
            activeLod = doc->scheduler.decideLOD(doc->zoom, doc->tileSize());
            if (activeLod != core::RenderScheduler::LOD::Full) {
                texId = gpu->lodTextureId(node->layer.get(), activeLod);
            }
        }

        if (hasEffects)
            texId = node->effectedTexture;
        if (hasCamBake)
            texId = node->camRasterBake.texture;
        if (usePreview)
            texId = previewTexture;

        const bool shapeSpriteActive = node->layer->shapeSpriteRenderable();
        QSize baseTextureSize = node->layer->rasterBaseSize();
        if (shapeSpriteActive) {
            baseTextureSize = node->layer->shapeCache.image.size();
        }

        // ── Padded filter preview ──
        // A filter whose effect reaches past the layer bounds is previewed on a
        // source padded to the rect the committed filter will grow the layer to
        // (CanvasView::showPreview + ImageController::growLayerForFilter), so the
        // preview is drawn on that same, larger quad — otherwise the preview
        // keeps showing the crop the applied result no longer has. The mask is
        // aligned to the wider quad below for the same reason.
        const bool previewQuadExpanded = usePreview
            && baseTextureSize.width() > 0 && baseTextureSize.height() > 0
            && !previewLayerRect.isEmpty()
            && previewLayerRect != QRect(QPoint(0, 0), baseTextureSize);
        const QRect maskQuad = previewQuadExpanded ? previewLayerRect : QRect();
        if (previewQuadExpanded)
            mvp = mvp * layerRectSubMatrix(previewLayerRect, baseTextureSize);

        bool shapeEffectTransformApplied = false;
        if (hasEffects && shapeSpriteActive
            && baseTextureSize.width() > 0
            && baseTextureSize.height() > 0) {
            // effectedTextureBounds(), never effectedImageBounds(): this must
            // place the texture that is actually bound, and the *Image* variant
            // rebuilds the bake inline (full-res composite + mask + blur) when
            // the node is dirty — which is exactly its state while StyleBakePool
            // is baking the new params on a worker. That inline rebuild was the
            // UI-thread stall during a Layer Styles drag.
            const QRectF bounds = node->effectedTextureBounds();
            const QTransform& spriteXf = node->layer->shapeCache.spriteTransform;
            const double baseW = baseTextureSize.width();
            const double baseH = baseTextureSize.height();
            const double scaleX = bounds.width() / baseW;
            const double scaleY = bounds.height() / baseH;
            const double localCenterX = -1.0 + (bounds.left() + bounds.right()) / baseW;
            const double localCenterY = 1.0 - (bounds.top() + bounds.bottom()) / baseH;

            QTransform effectWorld;
            effectWorld.setMatrix(
                spriteXf.m11() * scaleX, spriteXf.m12() * scaleX, 0.0,
                spriteXf.m21() * scaleY, spriteXf.m22() * scaleY, 0.0,
                spriteXf.m31() + spriteXf.m11() * localCenterX + spriteXf.m21() * localCenterY,
                spriteXf.m32() + spriteXf.m12() * localCenterX + spriteXf.m22() * localCenterY,
                1.0);

            totalTransform = effectWorld;

            mvp = targetBase * qTransformToMatrix4x4(totalTransform);
            shapeEffectTransformApplied = true;
        }

        if ((hasEffects || hasCamBake) && baseTextureSize.width() > 0
            && baseTextureSize.height() > 0
            && !shapeEffectTransformApplied) {
            // See above: bounds of the bound texture, no inline rebuild. The
            // CAM bake reports the bounds it was UPLOADED from for the same
            // reason — its own are already the next bake's while that one is
            // still waiting for a sync.
            const QRectF bounds = hasCamBake ? node->camRasterBake.uploadedBounds
                                             : node->effectedTextureBounds();
            const double baseW = baseTextureSize.width();
            const double baseH = baseTextureSize.height();
            const double left = -1.0 + 2.0 * bounds.left() / baseW;
            const double right = -1.0 + 2.0 * bounds.right() / baseW;
            const double top = 1.0 - 2.0 * bounds.top() / baseH;
            const double bottom = 1.0 - 2.0 * bounds.bottom() / baseH;

            QMatrix4x4 effectLocal;
            effectLocal.translate(static_cast<float>((left + right) * 0.5),
                                  static_cast<float>((top + bottom) * 0.5),
                                  0.0f);
            effectLocal.scale(static_cast<float>((right - left) * 0.5),
                              static_cast<float>((top - bottom) * 0.5),
                              1.0f);
            mvp = mvp * effectLocal;
        }

        // Both checks also require a CPU-side mask: after an undo removes the
        // mask the stale GPU texture id must not resurrect it on live frames
        // (the CPU projection — the source of truth — no longer applies it).
        bool hasMask = !hasEffects
            && node->layer->maskVisible
            && node->layer->maskTextureId != 0
            && !node->layer->maskImage.isNull();
        bool layerHasMask = node->layer->maskTextureId != 0
            && !node->layer->maskImage.isNull();
        if (node->layer->isShapeLayer() && layerHasMask) {
            BLENDDBG() << "[MASK-SHAPE live.pre]"
                     << "node=" << node->name
                     << "shapeSpriteActive=" << shapeSpriteActive
                     << "hasEffects=" << hasEffects
                     << "hasMask=" << hasMask
                     << "layerHasMask=" << layerHasMask
                     << "docSize=" << doc->size
                     << "baseTextureSize=" << baseTextureSize
                     << "rasterBaseSize=" << node->layer->rasterBaseSize()
                     << "cpuImage=" << node->layer->cpuImage.size()
                     << "shapeCacheSize=" << node->layer->shapeCache.image.size()
                     << "maskSize=" << node->layer->maskImage.size()
                     << "maskOrigin=" << node->layer->maskOrigin
                     << "maskTargetBounds=" << node->layer->maskTargetBounds()
                     << "accum=" << node->accumulatedTransform()
                     << "totalTransform=" << totalTransform
                     << "shapeSpriteTransform=" << node->layer->shapeCache.spriteTransform
                     << "mvp.row0=" << mvp.row(0)
                     << "mvp.row1=" << mvp.row(1)
                     << "defaultMaskUvScale=" << QVector2D(1.0f, 1.0f)
                     << "defaultMaskUvOffset=" << QVector2D(0.0f, 0.0f);
        }
        auto logShapeRuby = [&](const char* branch,
                                const QMatrix4x4& sub,
                                const QVector2D& rubyOff,
                                const QVector2D& rubyScl) {
            if (!node->layer->isShapeLayer())
                return;
            const QMatrix4x4 rubyMvp = baseMvp * sub;
            BLENDDBG() << "[MASK-SHAPE ruby.draw]"
                     << "branch=" << branch
                     << "node=" << node->name
                     << "editingMask=" << editingMask
                     << "shapeSpriteActive=" << shapeSpriteActive
                     << "baseTextureSize=" << baseTextureSize
                     << "rasterBaseSize=" << node->layer->rasterBaseSize()
                     << "cpuImage=" << node->layer->cpuImage.size()
                     << "maskSize=" << node->layer->maskImage.size()
                     << "maskOrigin=" << node->layer->maskOrigin
                     << "maskTargetBounds=" << node->layer->maskTargetBounds()
                     << "accum=" << node->accumulatedTransform()
                     << "shapeSpriteTransform=" << node->layer->shapeCache.spriteTransform
                     << "baseMvp.row0=" << baseMvp.row(0)
                     << "baseMvp.row1=" << baseMvp.row(1)
                     << "sub.row0=" << sub.row(0)
                     << "sub.row1=" << sub.row(1)
                     << "rubyMvp.row0=" << rubyMvp.row(0)
                     << "rubyMvp.row1=" << rubyMvp.row(1)
                     << "rubyUvOffset=" << rubyOff
                     << "rubyUvScale=" << rubyScl;
        };

        // ── Draw ──
        if (node->layer->rasterStorage.isEnabled() && !usePreview && !hasEffects
            && !hasCamBake) {
            BLENDDBG() << "[BLENDBUG] draw layer=" << node->name << "path=RASTER-STORAGE"
                     << "shaderBlend=" << gpu->needsShaderBlend(static_cast<int>(node->blendMode))
                     << "hasMask=" << hasMask;
            if (node->layer->pendingGpuUpload || node->layer->textureOutdated) {
                gpu->uploadDirtyRasterTiles(node->layer.get());
                node->layer->pendingGpuUpload = false;
                node->layer->textureOutdated = false;
            }

            // Which document region needs tiles: what the viewport can see, in
            // document pixels. The target is the screen in every case now, so
            // there is no second region a desk buffer would have asked for.
            core::ViewportCamera tmpCam;
            tmpCam.zoom = doc->zoom;
            tmpCam.panOffset = doc->panOffset;
            tmpCam.canvasHalfExtents = canvasHalfExtents;
            const QRectF vpPix = tmpCam.visiblePixelRect(
                doc->size.width(), doc->size.height());

            auto tiles = gpu->computeRasterTilesForLayer(
                node->layer.get(),
                doc->size.width(), doc->size.height(),
                vpPix, mvp);

            // A non-Normal blend must go through the blend shader even WITH a
            // mask: the shader samples the mask per tile (uHasMask + the tile's
            // own mask UVs) exactly like the flat FLAT-SHADERBLEND path. Routing
            // the masked case to applyFixedBlend() below instead lost the blend
            // mode entirely — applyFixedBlend only implements Normal — so a
            // masked dab layer rendered SourceOver on the GPU while the CPU
            // projection (DocumentCompositor) applied both mask and blend,
            // diverging on every non-Normal mode.
            const bool shaderBlend = gpu->needsShaderBlend(static_cast<int>(node->blendMode));
            if (shaderBlend) {
                GLint vp[4] = {0, 0, doc->size.width(), doc->size.height()};
                gl->glGetIntegerv(GL_VIEWPORT, vp);
                for (const auto& tile : tiles) {
                    gpu->drawShaderBlend(tile.textureId,
                                         hasMask ? node->layer->maskTextureId : 0,
                                         tile.mvp,
                                         static_cast<int>(node->blendMode),
                                         node->opacity,
                                         fillOpacity,
                                         hasMask,
                                         node->layer->maskDensity,
                                         vp[2],
                                         vp[3],
                                         tile.maskUvScale,
                                         tile.maskUvOffset);
                }
            } else {
                gpu->applyFixedBlend(static_cast<int>(node->blendMode));
                gpu->mainProgram()->bind();
                gpu->bindMainVao();
                for (const auto& tile : tiles) {
                    gpu->setMainUniforms(tile.mvp, node->opacity, hasMask,
                                         node->layer->maskDensity, fillOpacity);
                    gpu->setMainTexture(GL_TEXTURE0, tile.textureId);
                    gpu->setUVUniforms(tile.uvScale, tile.uvOffset);
                    gpu->setMaskUVUniforms(tile.maskUvScale, tile.maskUvOffset);
                    if (hasMask) {
                        gl->glActiveTexture(GL_TEXTURE1);
                        gl->glBindTexture(GL_TEXTURE_2D, node->layer->maskTextureId);
                    }
                    gl->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                }
            }

            if (showMaskOverlay && layerHasMask && node == doc->activeNode()) {
                const auto* lyr = node->layer.get();
                QMatrix4x4 sub;
                QVector2D rubyOff;
                QVector2D rubyScl;
                if (maskOverlayGeometry(lyr, &sub, &rubyOff, &rubyScl)) {
                    logShapeRuby("rasterStorage", sub, rubyOff, rubyScl);
                    gpu->renderRubylithOverlay(lyr->maskTextureId, 1, baseMvp * sub,
                                               maskOverlayOpacity, rubyOff, rubyScl);
                }
            }
            gpu->setClipAlphaEnabled(false);
            continue;
        }

        if (gpu->needsShaderBlend(static_cast<int>(node->blendMode))) {
            GLint vp[4] = {0, 0, doc->size.width(), doc->size.height()};
            gl->glGetIntegerv(GL_VIEWPORT, vp);
            BLENDDBG() << "[BLENDBUG] draw layer=" << node->name << "path=FLAT-SHADERBLEND"
                     << "texId=" << texId << "hasMask=" << hasMask
                     << "tiledSystem=" << node->layer->tiledSystem
                     << "vp=" << vp[0] << vp[1] << vp[2] << vp[3];
            QVector2D maskOff(0.0f, 0.0f);
            QVector2D maskScl(1.0f, 1.0f);
            if (hasMask) {
                QMatrix4x4 maskSub;
                maskOverlayGeometry(node->layer.get(), &maskSub, &maskOff, &maskScl,
                                    maskQuad);
            }
            gpu->drawShaderBlend(texId,
                                 hasMask ? node->layer->maskTextureId : 0,
                                 mvp,
                                 static_cast<int>(node->blendMode),
                                 node->opacity,
                                 fillOpacity,
                                 hasMask,
                                 node->layer->maskDensity,
                                 vp[2],
                                 vp[3],
                                 maskScl,
                                 maskOff);
            if (showMaskOverlay && layerHasMask && node == doc->activeNode()) {
                const auto* lyr = node->layer.get();
                QMatrix4x4 sub;
                QVector2D rubyOff;
                QVector2D rubyScl;
                if (maskOverlayGeometry(lyr, &sub, &rubyOff, &rubyScl)) {
                    logShapeRuby("shaderBlend", sub, rubyOff, rubyScl);
                    gpu->renderRubylithOverlay(lyr->maskTextureId, 1, baseMvp * sub, maskOverlayOpacity, rubyOff, rubyScl);
                }
            }

        } else {
            // Simple blend path (Normal, Multiply, Screen, Darken, Lighten)
            BLENDDBG() << "[BLENDBUG] draw layer=" << node->name << "path=FLAT-SIMPLE-FIXED"
                     << "texId=" << texId << "tiledSystem=" << node->layer->tiledSystem;
            gpu->applyFixedBlend(static_cast<int>(node->blendMode));

            {
                GLint rvp[4] = {0,0,0,0};
                gl->glGetIntegerv(GL_VIEWPORT, rvp);
                BLENDDBG() << "[simpleDraw] node=" << node->name
                         << "tiled=" << node->layer->tiledSystem
                         << "rasterStorage=" << node->layer->rasterStorage.isEnabled()
                         << "cpuImage=" << node->layer->cpuImage.size()
                         << "realVp=" << rvp[0] << rvp[1] << rvp[2] << rvp[3]
                         << "mvp.row0=" << mvp.row(0) << "mvp.row1=" << mvp.row(1);
            }

            gpu->mainProgram()->bind();
            gpu->bindMainVao();
            gpu->setMainUniforms(mvp, node->opacity, hasMask,
                                 node->layer->maskDensity, fillOpacity);
            gpu->setMainTexture(GL_TEXTURE0, texId);
            gpu->setUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));

            if (hasMask) {
                // The mask buffer can be larger than the layer base (expanded
                // layers, pasted/duplicated masks with a non-zero origin): map
                // quad UVs into mask UVs with the same bounds math the rubylith
                // overlay uses, instead of assuming a 1:1 base-sized mask.
                // (The tiled branch below resets these to identity — its mask
                // UVs are baked per instance.)
                QMatrix4x4 maskSub;
                QVector2D maskOff;
                QVector2D maskScl;
                if (maskOverlayGeometry(node->layer.get(), &maskSub, &maskOff, &maskScl,
                                        maskQuad))
                    gpu->setMaskUVUniforms(maskScl, maskOff);
                gl->glActiveTexture(GL_TEXTURE1);
                gl->glBindTexture(GL_TEXTURE_2D, node->layer->maskTextureId);
            }

            // The tile instances are placed inside `mvp` and carry UVs relative
            // to the base rect, so a widened preview quad has to be drawn as the
            // single quad it is.
            if (node->layer->tiledSystem && !previewQuadExpanded) {
                // Tiled draw
                if (node->layer->pendingGpuUpload) {
                    gpu->uploadDirtyTiles(node->layer.get());
                    node->layer->pendingGpuUpload = false;
                }

                // Upload dirty LOD levels for the current LOD
                if (activeLod != core::RenderScheduler::LOD::Full)
                    gpu->uploadDirtyMipmaps(node->layer.get());

                // See the raster-storage path above: one region, the screen's.
                core::ViewportCamera tmpCam;
                tmpCam.zoom = doc->zoom;
                tmpCam.panOffset = doc->panOffset;
                tmpCam.canvasHalfExtents = canvasHalfExtents;
                const QRectF vpPix = tmpCam.visiblePixelRect(
                    doc->size.width(), doc->size.height());

                auto tiles = gpu->computeTilesForLayer(
                    node->layer.get(),
                    doc->size.width(), doc->size.height(),
                    vpPix, mvp, activeLod);

                if (!tiles.empty()) {
                    gpu->setMainTexture(GL_TEXTURE0, texId);
                    if (hasMask) {
                        gl->glActiveTexture(GL_TEXTURE1);
                        gl->glBindTexture(GL_TEXTURE_2D, node->layer->maskTextureId);
                    }
                    // Instanced rendering: single draw call for all tiles
                    gpu->setUVUniforms(QVector2D(1.0f, 1.0f), QVector2D(0.0f, 0.0f));
                    gpu->uploadInstanceData(tiles);
                    gpu->drawInstanced(static_cast<int>(tiles.size()));
                }
            } else {
                gl->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }

            if (showMaskOverlay && layerHasMask && node == doc->activeNode()) {
                const auto* lyr = node->layer.get();
                QMatrix4x4 sub;
                QVector2D rubyOff;
                QVector2D rubyScl;
                if (maskOverlayGeometry(lyr, &sub, &rubyOff, &rubyScl)) {
                    logShapeRuby("simple", sub, rubyOff, rubyScl);
                    gpu->renderRubylithOverlay(lyr->maskTextureId, 1, baseMvp * sub, maskOverlayOpacity, rubyOff, rubyScl);
                }
            }
        }
        gpu->setClipAlphaEnabled(false);
    }
}
