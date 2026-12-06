#include "renderer/VectorRasterPass.hpp"

#include "renderer/VectorPassDebug.hpp"

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "engine/ShapeVectorRenderer.hpp"
#include "shape/CamShapeStyle.hpp"
#include "shape/CompoundFill.hpp"
#include "text/TextGeometry.hpp"

#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>

namespace render {

bool VectorRasterPass::camActiveFor(const Fragment& fragment, const Document& doc)
{
    // Both halves have to agree: the document is in CAM mode AND the thing
    // being drawn is the canvas. A thumbnail, a .hburn render or a CAM
    // preparation builds a fragment with the flag off and therefore never
    // bakes contour lines and stipple dots into a file — which is what
    // Document::composeCamStyle used to mean on the projection snapshot.
    return fragment.composeCamStyle && doc.displayMode == CanvasDisplayMode::Cam;
}

bool VectorRasterPass::ownsNode(const LayerTreeNode& node, bool camActive)
{
    if (node.type != LayerTreeNode::Type::Layer || !node.layer)
        return false;
    const Layer& layer = *node.layer;

    /*
     * The two exceptions that keep a per-object surface alive.
     *
     * A layer mask and an effected pipeline (layer effects / Single-Layer-Mode
     * adjustments) both need a surface to apply themselves TO, and this pass
     * has none — it paints straight into a surface it shares with every other
     * object. Those nodes stay on the sprite path they are on today until the
     * vector mask replaces the raster one. The set is small and hand-made:
     * "vector objects that carry a mask or an adjustment".
     */
    if (!layer.maskImage.isNull() || node.usesEffectedPipeline())
        return false;

    if (layer.shapeData)
        return true;

    // A text layer is its own raster in Original mode and the image path draws
    // it, unchanged. Only the CAM outline is geometry this pass can produce.
    return layer.isTextLayer() && camActive;
}

void VectorRasterPass::paintTile(QPainter& painter, const Fragment& fragment,
                                 const QRect& tileRect, const Document& doc,
                                 const NodeFilter& include)
{
    m_stats = Stats{};
    if (tileRect.isEmpty() || doc.size.isEmpty() || doc.roots.empty()) {
        VECDBG() << "paintTile BAILED tile=" << tileRect << " docSize=" << doc.size
                 << " roots=" << doc.roots.size();
        return;
    }

    Context ctx;
    ctx.doc = &doc;
    ctx.canvasToDevice = fragment.canvasToScreen;
    ctx.tileRect = tileRect;
    ctx.camActive = camActiveFor(fragment, doc);
    ctx.zoom = doc.zoomTarget;
    // Only the canvas resolves CAM styles, and only on the UI thread — the
    // resolver reads the active Theme (renderer/CamStyleResolver.hpp). Every
    // other caller paints a fragment with the flag off and so never touches
    // it, which is what lets DocumentCompositor run this on a worker.
    if (ctx.camActive)
        m_camStyles.sync(doc);
    ctx.include = include ? &include : nullptr;

    painter.save();
    // The fragment's affine is the WHOLE mapping to this painter's device, so
    // whatever the painter arrived with is replaced rather than composed.
    painter.resetTransform();
    // Aliased clip, applied in device pixels on a pixel-aligned rect: the
    // coverage of a path crossing the boundary is computed from the complete
    // path on both sides and cut exactly at the pixel edge, so two tiles sum
    // to one antialiased edge instead of leaving a seam.
    painter.setClipRect(tileRect, Qt::ReplaceClip);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setWorldTransform(ctx.canvasToDevice, false);

    paintNodes(painter, ctx, doc.roots, 1.0f);

    painter.restore();

    VECDBG() << "paintTile tile=" << tileRect << " camActive=" << ctx.camActive
             << " fragCam=" << fragment.composeCamStyle
             << " docMode=" << int(doc.displayMode)
             << " zoom=" << ctx.zoom
             << " xf=[" << ctx.canvasToDevice.m11() << "," << ctx.canvasToDevice.m22()
             << " dx=" << ctx.canvasToDevice.dx() << " dy=" << ctx.canvasToDevice.dy() << "]"
             << " | seen=" << m_stats.seen
             << " painted=" << m_stats.painted()
             << " (shape=" << m_stats.shapes << " text=" << m_stats.texts
             << " compound=" << m_stats.compounds << ")"
             << " skipped: invisible=" << m_stats.invisible
             << " notOwned=" << m_stats.notOwned
             << " filtered=" << m_stats.filtered
             << " emptyPath=" << m_stats.emptyPath
             << " culled=" << m_stats.culled;
}

void VectorRasterPass::paintNodes(QPainter& painter, const Context& ctx,
                                  const std::vector<std::unique_ptr<LayerTreeNode>>& nodes,
                                  float inheritedOpacity)
{
    // Back to front — the same order LayerCompositor::renderNodes draws in:
    // index 0 is the top of the stack, so the walk runs down from the end.
    for (int i = static_cast<int>(nodes.size()) - 1; i >= 0; --i) {
        const LayerTreeNode* node = nodes[i].get();
        if (!node)
            continue;
        if (!node->visible) {
            if (node->type == LayerTreeNode::Type::Layer) {
                ++m_stats.seen;
                ++m_stats.invisible;
                VECDBG2() << "invisible \"" << node->name << "\" (visible=false)";
            }
            continue;
        }

        const float opacity = inheritedOpacity * node->opacity * node->compositeFillOpacity();
        if (opacity <= 0.0f) {
            if (node->type == LayerTreeNode::Type::Layer) {
                ++m_stats.seen;
                ++m_stats.invisible;
                VECDBG2() << "invisible \"" << node->name << "\" opacity=" << opacity;
            }
            continue;
        }

        if (node->type == LayerTreeNode::Type::Group) {
            // A compound path is ONE part: its interior is painted once, from
            // the merged geometry of every contour, under the contours that
            // bound it. This is why LayerTreeNode::compoundFill's cached
            // sprite has nothing left to do — the fill is just a path with the
            // part's fill rule, painted in the same sweep as everything else.
            if (node->isCompoundPath())
                paintCompoundFill(painter, ctx, *node, opacity);
            paintNodes(painter, ctx, node->children, opacity);
            continue;
        }
        if (node->type != LayerTreeNode::Type::Layer)
            continue;
        ++m_stats.seen;
        if (!ownsNode(*node, ctx.camActive)) {
            ++m_stats.notOwned;
            VECDBG2() << "notOwned \"" << node->name << "\" shapeData="
                      << bool(node->layer && node->layer->shapeData)
                      << " text=" << bool(node->layer && node->layer->isTextLayer())
                      << " mask=" << bool(node->layer && !node->layer->maskImage.isNull())
                      << " effected=" << node->usesEffectedPipeline();
            continue;
        }
        if (ctx.include && !(*ctx.include)(node)) {
            ++m_stats.filtered;
            VECDBG2() << "filtered \"" << node->name << "\"";
            continue;
        }

        if (node->layer->shapeData)
            paintShape(painter, ctx, *node, opacity);
        else
            paintTextOutline(painter, ctx, *node, opacity);
    }
}

void VectorRasterPass::paintShape(QPainter& painter, const Context& ctx,
                                  const LayerTreeNode& node, float opacity)
{
    const ShapeData& data = *node.layer->shapeData;
    const QPainterPath path = ShapeVectorRenderer::visualPath(node, data, ctx.doc->size);
    if (path.isEmpty()) {
        ++m_stats.emptyPath;
        VECDBG2() << "emptyPath \"" << node.name << "\" (shape)";
        return;
    }

    const camstyle::Style cam = ctx.camActive ? m_camStyles.styleFor(node) : camstyle::Style{};
    const camstyle::Metrics metrics = camstyle::metricsFor(ctx.zoom);
    const double ndcPerPx = camstyle::ndcPerDocPx(ctx.doc->size);
    const double camStrokeNdc = cam.key ? metrics.strokeDocPx * cam.contourWeight * ndcPerPx : 0.0;

    const double margin = cam.key ? camStrokeNdc * 0.5
                                  : (data.style.strokeEnabled ? data.style.strokeWidth * 0.5 : 0.0);
    if (!visibleInTile(ctx, path, margin)) {
        ++m_stats.culled;
        VECDBG2() << "culled \"" << node.name << "\" ndc=" << path.boundingRect()
                  << " device=" << ctx.canvasToDevice.mapRect(path.boundingRect())
                  << " tile=" << ctx.tileRect;
        return;
    }
    ++m_stats.shapes;
    VECDBG2() << "shape \"" << node.name << "\" camKey=" << cam.key
              << " opacity=" << opacity
              << " device=" << ctx.canvasToDevice.mapRect(path.boundingRect());

    painter.setOpacity(opacity);
    painter.setRenderHint(QPainter::Antialiasing, cam.key ? true : data.style.antiAlias);

    if (cam.key) {
        // Same two marks as the sprite drew, in the same order: the Fill
        // operation's stipple inside the operation's contour.
        if (cam.hasStipple && data.path.closed && !node.isCompoundContour()) {
            camstyle::fillStipple(painter, path, cam.stipple,
                                  metrics.pitchDocPx * ndcPerPx,
                                  metrics.dotDocPx * ndcPerPx);
        }
        if (cam.hasContour)
            camstyle::strokeContour(painter, path, cam.contour, camStrokeNdc, cam.dashed);
        return;
    }

    // A contour paints no fill of its own; the part already painted it.
    if (data.path.closed && data.style.fillEnabled && !node.isCompoundContour())
        painter.fillPath(path, data.style.fillColor);

    if (data.style.strokeEnabled && data.style.strokeWidth > 0.0) {
        QPen pen(data.style.strokeColor);
        pen.setWidthF(data.style.strokeWidth);
        pen.setJoinStyle(Qt::RoundJoin);
        pen.setCapStyle(data.path.closed ? Qt::SquareCap : Qt::RoundCap);
        painter.strokePath(path, pen);
    }
}

void VectorRasterPass::paintTextOutline(QPainter& painter, const Context& ctx,
                                        const LayerTreeNode& node, float opacity)
{
    const camstyle::Style cam = m_camStyles.styleFor(node);
    if (cam.key == 0) {
        ++m_stats.emptyPath;
        VECDBG2() << "noCamStyle \"" << node.name << "\" (text)";
        return;
    }

    // textgeom has already folded the layer's placement into the outlines, so
    // unlike a shape there is no localToCanvas left to compose here.
    const QPainterPath path = textgeom::visualPath(node);
    if (path.isEmpty()) {
        ++m_stats.emptyPath;
        VECDBG2() << "emptyPath \"" << node.name << "\" (text)";
        return;
    }

    const camstyle::Metrics metrics = camstyle::metricsFor(ctx.zoom);
    const double ndcPerPx = camstyle::ndcPerDocPx(ctx.doc->size);
    const double strokeNdc = metrics.strokeDocPx * cam.contourWeight * ndcPerPx;
    if (!visibleInTile(ctx, path, strokeNdc * 0.5)) {
        ++m_stats.culled;
        VECDBG2() << "culled \"" << node.name << "\" (text) device="
                  << ctx.canvasToDevice.mapRect(path.boundingRect())
                  << " tile=" << ctx.tileRect;
        return;
    }
    ++m_stats.texts;
    VECDBG2() << "text \"" << node.name << "\" device="
              << ctx.canvasToDevice.mapRect(path.boundingRect());

    painter.setOpacity(opacity);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // The path's own fill rule is what keeps the counter of an 'O' a hole and
    // not a dot field.
    if (cam.hasStipple) {
        camstyle::fillStipple(painter, path, cam.stipple,
                              metrics.pitchDocPx * ndcPerPx,
                              metrics.dotDocPx * ndcPerPx);
    }
    if (cam.hasContour)
        camstyle::strokeContour(painter, path, cam.contour, strokeNdc, cam.dashed);
}

void VectorRasterPass::paintCompoundFill(QPainter& painter, const Context& ctx,
                                         const LayerTreeNode& group, float opacity)
{
    const compoundfill::Paint paint = compoundfill::paintOf(group);
    const camstyle::Style cam = ctx.camActive ? m_camStyles.styleFor(group) : camstyle::Style{};

    // In CAM mode the operation decides, not the imported fill: a part owned
    // by a Fill operation is stippled whether or not its SVG had a fill.
    if (cam.key ? !cam.hasStipple : !paint.enabled) {
        VECDBG2() << "compound \"" << group.name << "\" no fill (camKey=" << cam.key
                  << " paintEnabled=" << paint.enabled << ")";
        return;
    }

    const QPainterPath merged = ctx.include
        ? compoundfill::mergedNdcPath(group, ctx.doc->size, *ctx.include)
        : compoundfill::mergedNdcPath(group, ctx.doc->size);
    if (merged.isEmpty() || !visibleInTile(ctx, merged, 0.0)) {
        VECDBG2() << "compound \"" << group.name << "\" skipped empty=" << merged.isEmpty()
                  << " device=" << ctx.canvasToDevice.mapRect(merged.boundingRect())
                  << " tile=" << ctx.tileRect;
        return;
    }
    ++m_stats.compounds;
    VECDBG2() << "compound \"" << group.name << "\" device="
              << ctx.canvasToDevice.mapRect(merged.boundingRect());

    painter.setOpacity(opacity);
    painter.setRenderHint(QPainter::Antialiasing, cam.key ? true : paint.antiAlias);

    if (cam.key) {
        const camstyle::Metrics metrics = camstyle::metricsFor(ctx.zoom);
        const double ndcPerPx = camstyle::ndcPerDocPx(ctx.doc->size);
        camstyle::fillStipple(painter, merged, cam.stipple,
                              metrics.pitchDocPx * ndcPerPx,
                              metrics.dotDocPx * ndcPerPx);
        return;
    }
    painter.fillPath(merged, paint.color);
}

bool VectorRasterPass::visibleInTile(const Context& ctx, const QPainterPath& ndcPath,
                                     double marginNdc)
{
    const double margin = std::max(marginNdc, 0.0);
    QRectF bounds = ndcPath.boundingRect();
    bounds.adjust(-margin, -margin, margin, margin);

    // One device pixel of slack, which also gives an axis-aligned line — zero
    // height or zero width, and very common in imported CAD — an area to
    // intersect with. Without it QRectF::intersects() would cull every
    // horizontal and vertical segment in the drawing.
    const QRectF device = ctx.canvasToDevice.mapRect(bounds).adjusted(-1.0, -1.0, 1.0, 1.0);
    return device.intersects(QRectF(ctx.tileRect));
}

}  // namespace render
