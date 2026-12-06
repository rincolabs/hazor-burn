#pragma once

#include "renderer/CamStyleResolver.hpp"
#include "renderer/ScreenStore.hpp"

#include <QRect>
#include <functional>
#include <memory>
#include <vector>

class Document;
class LayerTreeNode;
class QPainter;
class QPainterPath;

namespace render {

/*
 * VectorRasterPass — THE vector rasterizer.
 *
 * One walk of the layer tree, one QPainter, the shape's own fill and stroke (or
 * the CAM re-style) painted straight into the caller's surface. There is no
 * per-object image, no per-object texture and no per-object FBO on this path:
 * the pixels of the vector content exist once, at the resolution the caller
 * asked for.
 *
 * Two callers, one code path. The canvas calls it at screen resolution through
 * a ScreenStore; DocumentCompositor calls it at whatever resolution its stage
 * needs (thumbnail, .hburn, CAM preparation). That is what replaces the old
 * "both compositors must match pixel for pixel" obligation with something
 * stronger — it is the same code, so there is nothing to drift.
 *
 * Tiling contract (exception 5 of the plan): a tile is a CLIP, never a cut.
 * Geometry is always handed to the painter whole and the tile rectangle is
 * applied as an aliased device-space clip, so the antialiased coverage of a
 * path crossing a tile boundary is computed from the complete path on both
 * sides and the two halves sum to the whole. Clipping the path itself would
 * leave a faint seam along every boundary.
 */
class VectorRasterPass
{
public:
    // Same predicate shape DocumentCompositor and compoundfill already filter
    // with, so a filtered composite (merge, clone sampling, a subset) narrows
    // the vector pass the same way it narrows everything else. Empty = all.
    using NodeFilter = std::function<bool(const LayerTreeNode*)>;

    /*
     * Paint everything of `doc` that this pass owns into `tileRect`.
     *
     * `fragment.canvasToScreen` is the WHOLE mapping from canvas NDC to
     * `painter`'s device; any transform the painter arrives with is replaced.
     * `tileRect` is in that device's pixels.
     */
    void paintTile(QPainter& painter, const Fragment& fragment, const QRect& tileRect,
                   const Document& doc, const NodeFilter& include = {});

    /*
     * Does this pass draw `node`? The compositors ask so they can skip it —
     * exactly one of the two must draw any given node.
     *
     * `camActive` is the fragment's CAM flag resolved against the document;
     * it is what decides a TEXT node, which belongs to this pass only while
     * CAM mode is restyling it into an outline (in Original mode a text layer
     * is its own raster and the image path draws it, unchanged).
     */
    static bool ownsNode(const LayerTreeNode& node, bool camActive);

    // The fragment flag resolved against the document, in one place so the
    // pass and its callers cannot disagree about what "CAM" means this frame.
    static bool camActiveFor(const Fragment& fragment, const Document& doc);

    /*
     * Per-call tally, for VEC_DEBUG (renderer/VectorPassDebug.hpp).
     *
     * Every number here is a reason a node did NOT reach the painter, which is
     * the only way a log can tell "the walk never saw it" apart from "the walk
     * drew it and the pixels went somewhere else".
     */
    struct Stats
    {
        int seen = 0;        // layer nodes walked
        int invisible = 0;   // hidden, or opacity folded to zero
        int notOwned = 0;    // belongs to the image path
        int filtered = 0;    // the caller's NodeFilter rejected it
        int emptyPath = 0;   // geometry produced nothing
        int culled = 0;      // bbox outside the tile
        int shapes = 0;      // painted
        int texts = 0;
        int compounds = 0;
        int painted() const { return shapes + texts + compounds; }
    };
    const Stats& stats() const { return m_stats; }

private:
    struct Context
    {
        const Document* doc = nullptr;
        QTransform canvasToDevice;
        QRect tileRect;
        bool camActive = false;
        float zoom = 1.0f;
        const NodeFilter* include = nullptr;
    };

    void paintNodes(QPainter& painter, const Context& ctx,
                    const std::vector<std::unique_ptr<LayerTreeNode>>& nodes,
                    float inheritedOpacity);
    void paintShape(QPainter& painter, const Context& ctx, const LayerTreeNode& node,
                    float opacity);
    void paintTextOutline(QPainter& painter, const Context& ctx, const LayerTreeNode& node,
                          float opacity);
    void paintCompoundFill(QPainter& painter, const Context& ctx, const LayerTreeNode& group,
                           float opacity);

    // Culling. `ndcPath` is in canvas NDC; the answer is whether anything it
    // covers can land inside the tile.
    static bool visibleInTile(const Context& ctx, const QPainterPath& ndcPath,
                              double marginNdc);

    camstyle::Resolver m_camStyles;
    Stats m_stats;
};

}  // namespace render
