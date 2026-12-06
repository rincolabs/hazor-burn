#include "shape/PathDedup.hpp"

#include "shape/PathOps.hpp"

#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace pathdedup {
namespace {

// One outline of a candidate, normalized so that two copies of the same
// contour become the same vertex list: consecutive coincident points are
// dropped, and a contour that returns to its start is marked closed with that
// repeated final point removed. Without the second step the SAME loop written
// once with an explicit ClosePath and once with a final LineTo back to the
// origin would differ by one vertex.
struct Contour {
    std::vector<QPointF> points;
    bool closed = false;
};

struct Fingerprint {
    std::vector<Contour> contours;
    QRectF bounds;          // millimetres, from the vertices themselves
    int vertexCount = 0;    // across every contour
    bool usable = false;
};

// Chebyshev ("same box"), not Euclidean. Marginally more permissive and
// cheaper, but the reason is consistency: the bounding-box pre-filter and the
// sweep's early exit compare per-axis distances, and a vertex test on a
// different metric than its own pre-filter can reject a pair the filter
// admitted — which would make the result depend on sort order.
bool samePoint(const QPointF& a, const QPointF& b, double tol)
{
    return std::abs(a.x() - b.x()) <= tol && std::abs(a.y() - b.y()) <= tol;
}

bool boundsMatch(const QRectF& a, const QRectF& b, double tol)
{
    return std::abs(a.left() - b.left()) <= tol
        && std::abs(a.top() - b.top()) <= tol
        && std::abs(a.right() - b.right()) <= tol
        && std::abs(a.bottom() - b.bottom()) <= tol;
}

Fingerprint fingerprintOf(const Candidate& candidate, const Tolerance& tol)
{
    Fingerprint fingerprint;

    // Mapped into millimetres and flattened in ONE step, so the tolerance is
    // spent in the space the comparison happens in — pathops owns that
    // contract and this module does not reimplement it.
    const QPainterPath flat = pathops::flattenToPainterPath(
        candidate.path, candidate.localToMm, tol.flattenMm);

    Contour current;
    auto flush = [&]() {
        if (current.points.size() >= 2) {
            if (samePoint(current.points.front(), current.points.back(), tol.matchMm)) {
                current.closed = true;
                current.points.pop_back();
            }
            if (current.points.size() >= 2)
                fingerprint.contours.push_back(current);
        }
        current = Contour();
    };

    for (int i = 0; i < flat.elementCount(); ++i) {
        const QPainterPath::Element element = flat.elementAt(i);
        const QPointF point(element.x, element.y);
        if (element.type == QPainterPath::MoveToElement) {
            flush();
            current.points.push_back(point);
            continue;
        }
        // flattenToPainterPath emits line segments only, so every remaining
        // element is an on-curve vertex.
        if (current.points.empty()
            || !samePoint(current.points.back(), point, tol.matchMm)) {
            current.points.push_back(point);
        }
    }
    flush();

    bool first = true;
    for (const Contour& contour : fingerprint.contours) {
        fingerprint.vertexCount += static_cast<int>(contour.points.size());
        for (const QPointF& point : contour.points) {
            if (first) {
                fingerprint.bounds = QRectF(point, point);
                first = false;
                continue;
            }
            fingerprint.bounds.setLeft(std::min(fingerprint.bounds.left(), point.x()));
            fingerprint.bounds.setRight(std::max(fingerprint.bounds.right(), point.x()));
            fingerprint.bounds.setTop(std::min(fingerprint.bounds.top(), point.y()));
            fingerprint.bounds.setBottom(std::max(fingerprint.bounds.bottom(), point.y()));
        }
    }
    fingerprint.usable = fingerprint.vertexCount >= kMinVertices;
    return fingerprint;
}

// Walks `a` forward against `b` starting at `b[offset]` and stepping by `step`
// (+1 forward, -1 reversed), wrapping around. The wrap only ever engages for a
// closed contour: the two offsets an open contour is tried at keep the index
// inside the range for its whole length.
bool sequenceMatches(const Contour& a, const Contour& b, int offset, int step,
                     double tol)
{
    const int n = static_cast<int>(a.points.size());
    for (int i = 0; i < n; ++i) {
        int j = (offset + step * i) % n;
        if (j < 0) j += n;
        if (!samePoint(a.points[i], b.points[j], tol))
            return false;
    }
    return true;
}

bool contoursMatch(const Contour& a, const Contour& b, double tol)
{
    if (a.closed != b.closed) return false;
    if (a.points.size() != b.points.size()) return false;

    const int n = static_cast<int>(a.points.size());
    if (!a.closed) {
        // An open contour has two ends and therefore exactly two readings.
        return sequenceMatches(a, b, 0, 1, tol)
            || sequenceMatches(a, b, n - 1, -1, tol);
    }

    // A closed copy may start at any vertex and run either way, which is 2n
    // readings. Only the rotations whose vertex actually coincides with a's
    // first vertex can match, and for real geometry that is one of them — so
    // this is linear in practice and quadratic only for an outline that
    // deliberately stacks vertices on one spot.
    for (int k = 0; k < n; ++k) {
        if (!samePoint(a.points[0], b.points[k], tol))
            continue;
        if (sequenceMatches(a, b, k, 1, tol) || sequenceMatches(a, b, k, -1, tol))
            return true;
    }
    return false;
}

bool fingerprintsMatch(const Fingerprint& a, const Fingerprint& b, double tol)
{
    if (a.contours.size() != b.contours.size()) return false;
    if (a.vertexCount != b.vertexCount) return false;

    // Contour ORDER is not part of the identity: one exporter writes a part's
    // outline before its holes and another after, and both are the same part.
    // Paired greedily — first match wins — which is exact unless two contours
    // of ONE object coincide with each other. Two that do are a duplicate
    // INSIDE one object, and this module reports whole objects.
    std::vector<bool> used(b.contours.size(), false);
    for (const Contour& contour : a.contours) {
        bool found = false;
        for (std::size_t j = 0; j < b.contours.size(); ++j) {
            if (used[j]) continue;
            if (!contoursMatch(contour, b.contours[j], tol)) continue;
            used[j] = true;
            found = true;
            break;
        }
        if (!found) return false;
    }
    return true;
}

} // namespace

Report findDuplicates(const std::vector<Candidate>& candidates, const Tolerance& tol)
{
    Report report;
    if (candidates.size() < 2)
        return report;

    std::vector<Fingerprint> prints;
    prints.reserve(candidates.size());
    for (const Candidate& candidate : candidates)
        prints.push_back(fingerprintOf(candidate, tol));

    // Sorted on invariants that need NO tolerance, which is what lets the
    // sweep below stop early instead of comparing everything with everything:
    // two outlines that disagree on contour count or vertex count can never
    // coincide, and once the sorted left edge has moved further than the
    // tolerance, nothing after it can coincide either.
    std::vector<int> order;
    order.reserve(candidates.size());
    for (int i = 0; i < static_cast<int>(candidates.size()); ++i) {
        if (prints[i].usable)
            order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](int l, int r) {
        const Fingerprint& a = prints[l];
        const Fingerprint& b = prints[r];
        if (a.contours.size() != b.contours.size())
            return a.contours.size() < b.contours.size();
        if (a.vertexCount != b.vertexCount)
            return a.vertexCount < b.vertexCount;
        if (a.bounds.left() != b.bounds.left())
            return a.bounds.left() < b.bounds.left();
        if (a.bounds.top() != b.bounds.top())
            return a.bounds.top() < b.bounds.top();
        return candidates[l].key < candidates[r].key;
    });

    std::vector<bool> claimed(candidates.size(), false);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const int ai = order[i];
        if (claimed[ai]) continue;
        const Fingerprint& a = prints[ai];

        std::vector<int> keys;
        for (std::size_t j = i + 1; j < order.size(); ++j) {
            const int bi = order[j];
            const Fingerprint& b = prints[bi];
            if (a.contours.size() != b.contours.size()) break;
            if (a.vertexCount != b.vertexCount) break;
            if (b.bounds.left() - a.bounds.left() > tol.matchMm) break;
            if (claimed[bi]) continue;
            if (!boundsMatch(a.bounds, b.bounds, tol.matchMm)) continue;
            if (!fingerprintsMatch(a, b, tol.matchMm)) continue;
            claimed[bi] = true;
            keys.push_back(candidates[bi].key);
        }
        if (keys.empty()) continue;

        claimed[ai] = true;
        keys.push_back(candidates[ai].key);
        // The keeper is the lowest key in the group, which is the caller's
        // policy (see Candidate::key) — NOT whichever member the sweep
        // happened to start from. The two differ: true duplicates may sit
        // within a tolerance of each other on the sort key, so sort order
        // alone does not decide who survives.
        std::sort(keys.begin(), keys.end());
        DuplicateGroup group;
        group.keeper = keys.front();
        group.duplicates.assign(keys.begin() + 1, keys.end());
        report.groups.push_back(std::move(group));
    }

    return report;
}

} // namespace pathdedup
