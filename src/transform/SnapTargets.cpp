#include "SnapTargets.hpp"

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "transform/ObjectBounds.hpp"

#include <QLineF>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <limits>

namespace snaptargets {

namespace {

// Indexing budget: past this the index stops growing rather than stalling a
// drag's first mouse move; what was indexed still works (truncated()).
constexpr int kMaxItems = 20000;
// Per-object guard against one pathological path (a traced bitmap) eating the
// whole frame budget on its own.
constexpr size_t kMaxSegmentsPerItem = 8000;
// Flattening budget for the chords intersections are solved on: document
// pixels plus a hard depth — controlled approximation, not rasterization.
constexpr double kChordToleranceDocPx = 0.25;
constexpr int kMaxChordDepth = 4;
constexpr size_t kMaxIntersectionTests = 200000;
constexpr size_t kMaxIntersectionsPerPair = 64;
// Two solutions closer than this are one crossing reported twice — the usual
// cause being a path vertex sitting exactly on the other curve, so both
// chords meeting there solve. Document px.
constexpr double kCrossingMergeDocPx = 0.5;
// Curve projection: a coarse scan the bisection refines. 12 samples bracket
// the arc closely enough for any segment that survived the bounds test.
constexpr int kProjectionSamples = 12;
constexpr int kProjectionRefinements = 6;

const QRectF kLayerQuad(-1.0, -1.0, 2.0, 2.0);

QTransform ndcToDocumentTransform(const QSize& docSize)
{
    const qreal halfW = docSize.width() * 0.5;
    const qreal halfH = docSize.height() * 0.5;
    return QTransform(halfW, 0.0, 0.0, -halfH, halfW, halfH);
}

QPointF cubicAt(const Segment& s, double t)
{
    const double u = 1.0 - t;
    const double a = u * u * u;
    const double b = 3.0 * u * u * t;
    const double c = 3.0 * u * t * t;
    const double d = t * t * t;
    return QPointF(a * s.p0.x() + b * s.c1.x() + c * s.c2.x() + d * s.p1.x(),
                   a * s.p0.y() + b * s.c1.y() + c * s.c2.y() + d * s.p1.y());
}

QRectF segmentBounds(const Segment& s)
{
    // The control polygon's hull bounds the curve, which is all a spatial
    // reject needs and costs no subdivision.
    const qreal minX = s.line ? std::min(s.p0.x(), s.p1.x())
                              : std::min(std::min(s.p0.x(), s.p1.x()), std::min(s.c1.x(), s.c2.x()));
    const qreal maxX = s.line ? std::max(s.p0.x(), s.p1.x())
                              : std::max(std::max(s.p0.x(), s.p1.x()), std::max(s.c1.x(), s.c2.x()));
    const qreal minY = s.line ? std::min(s.p0.y(), s.p1.y())
                              : std::min(std::min(s.p0.y(), s.p1.y()), std::min(s.c1.y(), s.c2.y()));
    const qreal maxY = s.line ? std::max(s.p0.y(), s.p1.y())
                              : std::max(std::max(s.p0.y(), s.p1.y()), std::max(s.c1.y(), s.c2.y()));
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
}

Segment makeLine(const QPointF& a, const QPointF& b)
{
    Segment s;
    s.p0 = a;
    s.p1 = b;
    s.c1 = a + (b - a) / 3.0;
    s.c2 = a + (b - a) * (2.0 / 3.0);
    s.line = true;
    s.bounds = segmentBounds(s);
    return s;
}

Segment makeCubic(const QPointF& p0, const QPointF& c1, const QPointF& c2, const QPointF& p1)
{
    Segment s;
    s.p0 = p0;
    s.c1 = c1;
    s.c2 = c2;
    s.p1 = p1;
    s.line = false;
    s.bounds = segmentBounds(s);
    return s;
}

double controlFlatness(const QPointF& p0, const QPointF& c1, const QPointF& c2, const QPointF& p1)
{
    const QLineF chord(p0, p1);
    const double len = chord.length();
    if (len < 1e-9)
        return std::max(QLineF(p0, c1).length(), QLineF(p0, c2).length());
    const double dx = chord.dx() / len;
    const double dy = chord.dy() / len;
    auto perp = [&](const QPointF& p) {
        return std::abs((p.x() - p0.x()) * dy - (p.y() - p0.y()) * dx);
    };
    return std::max(perp(c1), perp(c2));
}

void appendChords(const QPointF& p0, const QPointF& c1, const QPointF& c2, const QPointF& p1,
                  int depth, std::vector<QPointF>& out)
{
    if (depth >= kMaxChordDepth
        || controlFlatness(p0, c1, c2, p1) <= kChordToleranceDocPx) {
        out.push_back(p1);
        return;
    }
    const QPointF p01 = (p0 + c1) * 0.5;
    const QPointF p12 = (c1 + c2) * 0.5;
    const QPointF p23 = (c2 + p1) * 0.5;
    const QPointF p012 = (p01 + p12) * 0.5;
    const QPointF p123 = (p12 + p23) * 0.5;
    const QPointF mid = (p012 + p123) * 0.5;
    appendChords(p0, p01, p012, mid, depth + 1, out);
    appendChords(mid, p123, p23, p1, depth + 1, out);
}

bool segmentIntersection(const QPointF& a0, const QPointF& a1,
                         const QPointF& b0, const QPointF& b1,
                         QPointF& out)
{
    const double rx = a1.x() - a0.x();
    const double ry = a1.y() - a0.y();
    const double sx = b1.x() - b0.x();
    const double sy = b1.y() - b0.y();
    const double denom = rx * sy - ry * sx;
    if (std::abs(denom) < 1e-12)
        return false;
    const double t = ((b0.x() - a0.x()) * sy - (b0.y() - a0.y()) * sx) / denom;
    const double u = ((b0.x() - a0.x()) * ry - (b0.y() - a0.y()) * rx) / denom;
    if (t < 0.0 || t > 1.0 || u < 0.0 || u > 1.0)
        return false;
    out = QPointF(a0.x() + t * rx, a0.y() + t * ry);
    return true;
}

std::uint64_t pairKey(int a, int b)
{
    const std::uint32_t lo = static_cast<std::uint32_t>(std::min(a, b));
    const std::uint32_t hi = static_cast<std::uint32_t>(std::max(a, b));
    return (static_cast<std::uint64_t>(hi) << 32) | lo;
}

bool isObjectContainer(const LayerTreeNode* node)
{
    // A Layer container is organisation, never an object of its own, so it
    // contributes no box — its children do (LayerTreeNode::GroupRole).
    return node->type == LayerTreeNode::Type::Group
           && node->groupRole != LayerTreeNode::GroupRole::Layer;
}

} // namespace

SnapTargetIndex::SnapTargetIndex(const Document& doc,
                                const std::vector<const LayerTreeNode*>& excluded)
{
    m_documentSize = doc.size;
    if (m_documentSize.isEmpty())
        return;
    m_ndcToDoc = ndcToDocumentTransform(m_documentSize);

    std::unordered_set<const LayerTreeNode*> excludedSet;
    excludedSet.reserve(excluded.size() * 2 + 1);
    for (const LayerTreeNode* node : excluded) {
        if (node)
            excludedSet.insert(node);
    }

    for (const auto& root : doc.roots)
        collect(doc, root.get(), excludedSet);

    m_details.resize(m_items.size());
    m_visitStamp.assign(m_items.size(), 0);
    buildSpatialIndex();
}

void SnapTargetIndex::collect(const Document& doc,
                              const LayerTreeNode* node,
                              const std::unordered_set<const LayerTreeNode*>& excluded)
{
    if (!node || !node->visible || excluded.count(node) > 0)
        return;
    if (static_cast<int>(m_items.size()) >= kMaxItems) {
        m_truncated = true;
        return;
    }

    if (node->type == LayerTreeNode::Type::Layer && node->layer) {
        const QTransform frame = objbounds::ndcFrame(node, m_documentSize, objbounds::kUiBBox);
        const QRectF bounds = m_ndcToDoc.map(frame.map(QPolygonF(kLayerQuad))).boundingRect();
        if (bounds.isEmpty())
            return;
        Item item;
        item.node = node;
        item.bounds = bounds.normalized();
        item.hasGeometry = node->layer->shapeData != nullptr;
        m_items.push_back(item);
        return;
    }

    if (node->type != LayerTreeNode::Type::Group)
        return;

    const size_t firstChild = m_items.size();
    for (const auto& child : node->children)
        collect(doc, child.get(), excluded);

    if (!isObjectContainer(node) || m_items.size() == firstChild)
        return;

    // The group as ONE object: the union of what its children contributed, so
    // the box offered is the box the canvas draws around the group.
    QRectF united = m_items[firstChild].bounds;
    for (size_t i = firstChild + 1; i < m_items.size(); ++i)
        united = united.united(m_items[i].bounds);
    if (united.isEmpty() || static_cast<int>(m_items.size()) >= kMaxItems)
        return;
    Item item;
    item.node = node;
    item.bounds = united;
    item.hasGeometry = false;
    m_items.push_back(item);
}

void SnapTargetIndex::buildSpatialIndex()
{
    if (m_items.empty())
        return;

    m_extent = m_items.front().bounds;
    for (const Item& item : m_items)
        m_extent = m_extent.united(item.bounds);
    m_extent = m_extent.united(QRectF(0.0, 0.0, m_documentSize.width(), m_documentSize.height()));

    // One cell per ~1/64 of the longest side, so a band query (a
    // long-distance edge alignment) touches a column, not the whole index.
    const qreal longest = std::max(m_extent.width(), m_extent.height());
    m_cellSize = std::max<qreal>(1.0, longest / 64.0);
    m_cellsX = std::max(1, static_cast<int>(std::ceil(m_extent.width() / m_cellSize)) + 1);
    m_cellsY = std::max(1, static_cast<int>(std::ceil(m_extent.height() / m_cellSize)) + 1);
    m_cells.assign(static_cast<size_t>(m_cellsX) * m_cellsY, {});

    for (size_t i = 0; i < m_items.size(); ++i) {
        const QRectF& b = m_items[i].bounds;
        const int x0 = std::clamp(static_cast<int>((b.left() - m_extent.left()) / m_cellSize), 0, m_cellsX - 1);
        const int x1 = std::clamp(static_cast<int>((b.right() - m_extent.left()) / m_cellSize), 0, m_cellsX - 1);
        const int y0 = std::clamp(static_cast<int>((b.top() - m_extent.top()) / m_cellSize), 0, m_cellsY - 1);
        const int y1 = std::clamp(static_cast<int>((b.bottom() - m_extent.top()) / m_cellSize), 0, m_cellsY - 1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x)
                m_cells[static_cast<size_t>(y) * m_cellsX + x].push_back(static_cast<int>(i));
        }
    }
}

void SnapTargetIndex::query(const QRectF& region, std::vector<int>& out) const
{
    if (m_items.empty() || m_cells.empty() || region.isNull())
        return;

    const int x0 = std::clamp(static_cast<int>((region.left() - m_extent.left()) / m_cellSize), 0, m_cellsX - 1);
    const int x1 = std::clamp(static_cast<int>((region.right() - m_extent.left()) / m_cellSize), 0, m_cellsX - 1);
    const int y0 = std::clamp(static_cast<int>((region.top() - m_extent.top()) / m_cellSize), 0, m_cellsY - 1);
    const int y1 = std::clamp(static_cast<int>((region.bottom() - m_extent.top()) / m_cellSize), 0, m_cellsY - 1);

    ++m_visitEpoch;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            for (int idx : m_cells[static_cast<size_t>(y) * m_cellsX + x]) {
                if (m_visitStamp[idx] == m_visitEpoch)
                    continue;
                m_visitStamp[idx] = m_visitEpoch;
                if (m_items[idx].bounds.intersects(region))
                    out.push_back(idx);
            }
        }
    }
}

const SnapTargetIndex::Detail& SnapTargetIndex::detail(int item) const
{
    Detail& d = m_details[static_cast<size_t>(item)];
    if (d.built)
        return d;
    d.built = true;

    const Item& it = m_items[static_cast<size_t>(item)];
    if (!it.hasGeometry || !it.node || !it.node->layer || !it.node->layer->shapeData)
        return d;

    const ShapeData& data = *it.node->layer->shapeData;
    const QTransform localToDoc = objbounds::geometryToNdc(it.node, m_documentSize) * m_ndcToDoc;

    QPointF current;
    QPointF subpathStart;
    bool open = false;
    auto pushAnchor = [&](const QPointF& p) {
        if (!d.anchors.empty() && QLineF(d.anchors.back(), p).length() < 1e-6)
            return;
        d.anchors.push_back(p);
    };

    for (const PathCommand& cmd : data.path.commands) {
        if (d.segments.size() >= kMaxSegmentsPerItem)
            break;
        switch (cmd.type) {
        case PathCommandType::MoveTo: {
            current = localToDoc.map(cmd.p1);
            subpathStart = current;
            open = true;
            pushAnchor(current);
            break;
        }
        case PathCommandType::LineTo: {
            const QPointF p = localToDoc.map(cmd.p1);
            if (open)
                d.segments.push_back(makeLine(current, p));
            current = p;
            open = true;
            pushAnchor(current);
            break;
        }
        case PathCommandType::QuadTo: {
            const QPointF ctrl = localToDoc.map(cmd.p1);
            const QPointF end = localToDoc.map(cmd.p2);
            if (open) {
                const QPointF c1 = current + (ctrl - current) * (2.0 / 3.0);
                const QPointF c2 = end + (ctrl - end) * (2.0 / 3.0);
                d.segments.push_back(makeCubic(current, c1, c2, end));
            }
            current = end;
            open = true;
            pushAnchor(current);
            break;
        }
        case PathCommandType::CubicTo: {
            const QPointF c1 = localToDoc.map(cmd.p1);
            const QPointF c2 = localToDoc.map(cmd.p2);
            const QPointF end = localToDoc.map(cmd.p3);
            if (open)
                d.segments.push_back(makeCubic(current, c1, c2, end));
            current = end;
            open = true;
            pushAnchor(current);
            break;
        }
        case PathCommandType::ClosePath: {
            if (open && QLineF(current, subpathStart).length() > 1e-6)
                d.segments.push_back(makeLine(current, subpathStart));
            current = subpathStart;
            open = false;
            break;
        }
        }
    }
    return d;
}

const std::vector<QPointF>& SnapTargetIndex::anchors(int item) const
{
    return detail(item).anchors;
}

const std::vector<Segment>& SnapTargetIndex::segments(int item) const
{
    return detail(item).segments;
}

const std::vector<QPointF>& SnapTargetIndex::intersections(int itemA, int itemB) const
{
    static const std::vector<QPointF> kEmpty;
    if (itemA == itemB)
        return kEmpty;

    const std::uint64_t key = pairKey(itemA, itemB);
    auto cached = m_intersections.find(key);
    if (cached != m_intersections.end())
        return cached->second;

    std::vector<QPointF>& out = m_intersections[key];
    const std::vector<Segment>& a = segments(itemA);
    const std::vector<Segment>& b = segments(itemB);
    if (a.empty() || b.empty())
        return out;

    std::vector<QPointF> chordsA;
    std::vector<QPointF> chordsB;
    size_t tests = 0;
    for (const Segment& sa : a) {
        for (const Segment& sb : b) {
            if (!sa.bounds.intersects(sb.bounds))
                continue;
            chordsA.clear();
            chordsA.push_back(sa.p0);
            if (sa.line)
                chordsA.push_back(sa.p1);
            else
                appendChords(sa.p0, sa.c1, sa.c2, sa.p1, 0, chordsA);
            chordsB.clear();
            chordsB.push_back(sb.p0);
            if (sb.line)
                chordsB.push_back(sb.p1);
            else
                appendChords(sb.p0, sb.c1, sb.c2, sb.p1, 0, chordsB);

            for (size_t i = 1; i < chordsA.size(); ++i) {
                for (size_t j = 1; j < chordsB.size(); ++j) {
                    if (++tests > kMaxIntersectionTests)
                        return out;
                    QPointF hit;
                    if (!segmentIntersection(chordsA[i - 1], chordsA[i],
                                             chordsB[j - 1], chordsB[j], hit))
                        continue;
                    const bool duplicate = std::any_of(out.begin(), out.end(),
                        [&hit](const QPointF& p) {
                            return QLineF(p, hit).length() < kCrossingMergeDocPx;
                        });
                    if (duplicate)
                        continue;
                    out.push_back(hit);
                    if (out.size() >= kMaxIntersectionsPerPair)
                        return out;
                }
            }
        }
    }
    return out;
}

std::vector<Crossing> SnapTargetIndex::crossings(const QPointF& a, const QPointF& b) const
{
    std::vector<Crossing> out;
    const double probeX = b.x() - a.x();
    const double probeY = b.y() - a.y();
    const double probeLengthSq = probeX * probeX + probeY * probeY;
    if (probeLengthSq < 1e-12)
        return out;

    // An exactly axis-aligned probe has a degenerate bounding rect, and
    // QRectF::intersects() reports nothing for a zero-height band — which
    // would make the tool blind along precisely the two directions it is
    // used in most. Half a document pixel of thickness fixes that without
    // widening what counts as a hit: the chord test below is still exact.
    QRectF region = QRectF(a, b).normalized();
    region.adjust(-kCrossingMergeDocPx, -kCrossingMergeDocPx,
                  kCrossingMergeDocPx, kCrossingMergeDocPx);

    std::vector<int> candidates;
    query(region, candidates);

    // Gathering is its own scope so spending the test budget can abandon all
    // three loops with a plain return and still reach the ordering below:
    // a truncated answer must come back sorted and merged like any other.
    [&] {
        std::vector<QPointF> chords;
        size_t tests = 0;
        for (int item : candidates) {
            for (const Segment& s : segments(item)) {
                if (!s.bounds.intersects(region))
                    continue;
                chords.clear();
                chords.push_back(s.p0);
                if (s.line)
                    chords.push_back(s.p1);
                else
                    appendChords(s.p0, s.c1, s.c2, s.p1, 0, chords);

                for (size_t i = 1; i < chords.size(); ++i) {
                    if (++tests > kMaxIntersectionTests)
                        return;
                    QPointF hit;
                    if (!segmentIntersection(a, b, chords[i - 1], chords[i], hit))
                        continue;
                    const double t = ((hit.x() - a.x()) * probeX
                                      + (hit.y() - a.y()) * probeY) / probeLengthSq;
                    out.push_back({hit, t, item});
                }
            }
        }
    }();

    // Ordered along the probe, then merged — in 1-D, because every solution
    // lies on the probe, so the parametric gap IS the distance between them.
    std::sort(out.begin(), out.end(),
              [](const Crossing& lhs, const Crossing& rhs) { return lhs.t < rhs.t; });
    const double probeLength = std::sqrt(probeLengthSq);
    auto last = std::unique(out.begin(), out.end(),
        [probeLength](const Crossing& lhs, const Crossing& rhs) {
            return std::abs(rhs.t - lhs.t) * probeLength < kCrossingMergeDocPx;
        });
    out.erase(last, out.end());
    return out;
}

Projection SnapTargetIndex::project(int item, const QPointF& p, qreal maxDistance) const
{
    Projection best;
    if (maxDistance <= 0.0)
        return best;

    const QRectF window(p.x() - maxDistance, p.y() - maxDistance,
                        maxDistance * 2.0, maxDistance * 2.0);
    qreal bestDistSq = maxDistance * maxDistance;

    for (const Segment& s : segments(item)) {
        if (!s.bounds.intersects(window))
            continue;
        if (s.line) {
            const QPointF d = s.p1 - s.p0;
            const qreal lenSq = d.x() * d.x() + d.y() * d.y();
            qreal t = 0.0;
            if (lenSq > 1e-12)
                t = std::clamp(((p.x() - s.p0.x()) * d.x() + (p.y() - s.p0.y()) * d.y()) / lenSq,
                               0.0, 1.0);
            const QPointF candidate = s.p0 + d * t;
            const QPointF diff = candidate - p;
            const qreal distSq = diff.x() * diff.x() + diff.y() * diff.y();
            if (distSq < bestDistSq) {
                bestDistSq = distSq;
                best.point = candidate;
                best.distanceSq = distSq;
                best.valid = true;
            }
            continue;
        }

        // Coarse scan then bisection: deterministic cost per segment, bounded
        // by the caller's tolerance rather than by a subdivision count.
        double bestT = 0.0;
        qreal localBest = std::numeric_limits<qreal>::max();
        for (int i = 0; i <= kProjectionSamples; ++i) {
            const double t = static_cast<double>(i) / kProjectionSamples;
            const QPointF diff = cubicAt(s, t) - p;
            const qreal distSq = diff.x() * diff.x() + diff.y() * diff.y();
            if (distSq < localBest) {
                localBest = distSq;
                bestT = t;
            }
        }
        double step = 1.0 / kProjectionSamples;
        for (int i = 0; i < kProjectionRefinements; ++i) {
            step *= 0.5;
            for (const double t : {bestT - step, bestT + step}) {
                const double clamped = std::clamp(t, 0.0, 1.0);
                const QPointF diff = cubicAt(s, clamped) - p;
                const qreal distSq = diff.x() * diff.x() + diff.y() * diff.y();
                if (distSq < localBest) {
                    localBest = distSq;
                    bestT = clamped;
                }
            }
        }
        if (localBest < bestDistSq) {
            bestDistSq = localBest;
            best.point = cubicAt(s, bestT);
            best.distanceSq = localBest;
            best.valid = true;
        }
    }
    return best;
}

} // namespace snaptargets
