#pragma once

#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QTransform>

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Document;
class LayerTreeNode;

// The candidate SUPPLY for Snap to Objects: which other objects could a
// gesture snap to, and where exactly are their references.
//
// Built once per gesture, not per mouse move, and deliberately layered so a
// document with thousands of paths costs a thousand *bounding boxes* rather
// than a thousand flattened paths:
//
//   1. Construction indexes one AABB per eligible object into a uniform grid.
//      That is the whole per-document cost, and it is what answers the
//      1-D references (edges, centres) — those are legitimately
//      long-distance, so they are queried as a BAND across the document
//      rather than as a neighbourhood.
//   2. Real geometry (anchors, curve segments) is flattened LAZILY, per item,
//      the first time a query actually comes near that item. A path on the
//      other side of the canvas is never converted.
//   3. Path intersections are computed lazily per PAIR of nearby items and
//      memoised, so dragging back and forth over the same crossing solves it
//      once.
//
// Everything here is DOCUMENT PIXELS (Y down), the space SnapEngine resolves
// in. Transforms of the object and of every group above it are already folded
// in, so a rotated child of a scaled group reports the geometry the canvas
// draws.
namespace snaptargets {

// One curve piece. A straight segment is stored as a cubic whose controls sit
// on the chord, so projection and intersection each need one code path.
struct Segment {
    QPointF p0;
    QPointF c1;
    QPointF c2;
    QPointF p1;
    bool line = true;
    QRectF bounds;
};

struct Item {
    const LayerTreeNode* node = nullptr;
    QRectF bounds;               // document-space AABB of the drawn box
    bool hasGeometry = false;    // a shape layer: real nodes/curves to offer
};

// One place an arbitrary probe segment cuts indexed geometry. `t` is the
// parameter along the probe (0 at its start, 1 at its end) rather than a
// distance, because that is what orders crossings ALONG the probe without
// re-deriving anything — which is the whole question the measure tool asks.
struct Crossing {
    QPointF point;
    double t = 0.0;
    int item = -1;
};

// The nearest point found on a curve, with the squared document distance that
// made it the nearest.
struct Projection {
    QPointF point;
    qreal distanceSq = 0.0;
    bool valid = false;
};

class SnapTargetIndex {
public:
    // `excluded` is the active selection: the moving object and its siblings
    // must not be their own snap targets. Exclusion covers whole subtrees.
    SnapTargetIndex(const Document& doc,
                    const std::vector<const LayerTreeNode*>& excluded);

    bool isEmpty() const { return m_items.empty(); }
    const std::vector<Item>& items() const { return m_items; }
    // Everything the index covers, document px. Band queries (an edge
    // alignment is legitimately long-distance) span this on the free axis.
    const QRectF& extent() const { return m_extent; }
    // True when the document exceeded the indexing budget and only the items
    // indexed before the cap are offered as targets.
    bool truncated() const { return m_truncated; }

    // Item indices whose AABB intersects `region`. Appends; caller clears.
    void query(const QRectF& region, std::vector<int>& out) const;

    const std::vector<QPointF>& anchors(int item) const;
    const std::vector<Segment>& segments(int item) const;
    // Crossings between two items' geometry. Unordered pair, memoised.
    const std::vector<QPointF>& intersections(int itemA, int itemB) const;

    // Nearest point of `item`'s geometry to `p`, searched only inside
    // `maxDistance` (document px) so a far item costs one bounds test.
    Projection project(int item, const QPointF& p, qreal maxDistance) const;

    // Every point where the segment a->b cuts indexed geometry, ordered along
    // the probe and de-duplicated. Shares intersections()' chord flattening,
    // tolerance and merge radius, so a crossing the measure tool labels and a
    // crossing the snap engine offers are the same point rather than two
    // answers that disagree in the last decimal.
    //
    // Not memoised, unlike intersections(): the probe is a different segment
    // on every mouse move, so there is no pair to key a cache on.
    std::vector<Crossing> crossings(const QPointF& a, const QPointF& b) const;

private:
    struct Detail {
        std::vector<QPointF> anchors;
        std::vector<Segment> segments;
        bool built = false;
    };

    void collect(const Document& doc,
                 const LayerTreeNode* node,
                 const std::unordered_set<const LayerTreeNode*>& excluded);
    void buildSpatialIndex();
    const Detail& detail(int item) const;

    std::vector<Item> m_items;
    mutable std::vector<Detail> m_details;
    mutable std::unordered_map<std::uint64_t, std::vector<QPointF>> m_intersections;

    QTransform m_ndcToDoc;
    QSize m_documentSize;
    QRectF m_extent;
    qreal m_cellSize = 1.0;
    int m_cellsX = 1;
    int m_cellsY = 1;
    std::vector<std::vector<int>> m_cells;
    mutable std::vector<std::uint32_t> m_visitStamp;
    mutable std::uint32_t m_visitEpoch = 0;
    bool m_truncated = false;
};

} // namespace snaptargets
