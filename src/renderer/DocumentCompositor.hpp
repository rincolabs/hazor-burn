#pragma once
#include "RenderContext.hpp"
#include <QImage>
#include <set>

class Document;
class LayerTreeNode;
enum class BlendMode;

class DocumentCompositor {
public:
    // Composites `stage` over `target` (both ARGB32_Premultiplied, same
    // canvas grid) with a node's blend mode, opacity and Fill Opacity — the one
    // CPU execution of the blend spec (renderer/BlendRules.hpp): modes QPainter
    // implements run through the raster engine, the rest per pixel through
    // blendmath. Public so the tools that blend into layer pixels (the
    // gradient tool) blend exactly like the projection does.
    //
    // `fillOpacity` is the layer's Fill as the *compositor* has to apply it
    // (LayerTreeNode::compositeFillOpacity) — plain coverage for most modes,
    // a term inside the formula for eight of them (docs/RENDER-PIPELINE.md
    // §4.7). 1 leaves the composite exactly as it was before Fill existed.
    static void compositeStage(QImage& target, const QImage& stage,
                               BlendMode mode, float opacity,
                               float fillOpacity = 1.0f);

    // Renders all visible layers into a single QImage at doc's native size.
    // Single source of truth for CPU compositing — used by Export, Flatten, and
    // any other operation that needs a pixel-accurate flattened image.
    static QImage composite(const Document* doc, const RenderContext& ctx);

    // rawPixelNode: when non-null (and included by flatIndex), that node is
    // rendered from its raw stored pixels instead of its baked effected image
    // — its own layer effects and Single-Layer-Mode (clipped) adjustments are
    // skipped. Clone/heal sampling passes the paint destination layer here:
    // those effects re-apply live at render time regardless, so baking them
    // into the sample too would double them. See drawLayerNode.
    static QImage compositeOnlyFlatIndex(const Document* doc, int flatIndex,
                                         const RenderContext& ctx,
                                         const LayerTreeNode* rawPixelNode = nullptr);
    static QImage compositeFromFlatIndex(const Document* doc, int flatIndex,
                                         const RenderContext& ctx,
                                         const LayerTreeNode* rawPixelNode = nullptr);

    // Renders only the given Layer nodes, in their real stacking order, using the
    // exact same pipeline as the full composite (blend modes, opacity, masks,
    // clipped Single-Layer-Mode adjustments baked via computeEffectedImage). When
    // applyAdjustments is true, visible Normal-Mode adjustment siblings are also
    // applied to the composited subset; pass false to consume only the included
    // layers and their own clipped adjustments (e.g. Merge Down). The visual
    // source of truth for layer-merge operations.
    //
    // ancestorGroupsDirect: when true, groups reached by the filtered walk
    // composite their children directly — no isolation, so group opacity/blend/
    // effects are NOT baked into the result pixels. Use it when the merge result
    // stays nested inside those groups (Merge Down of two siblings): the group
    // properties remain live on the tree and would otherwise apply twice. Only
    // valid when every traversed group is a common ancestor of all included
    // layers. Unrelated to GroupBlendMode::PassThrough — this flag overrides
    // whatever compositing model the groups themselves ask for.
    static QImage compositeSubset(const Document* doc,
                                  const std::set<const LayerTreeNode*>& includeLayers,
                                  bool applyAdjustments,
                                  const RenderContext& ctx,
                                  bool ancestorGroupsDirect = false);

};
