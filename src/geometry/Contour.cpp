#include "Contour.hpp"

#include <clipper2/clipper.core.h>

#include <cstddef>
#include <vector>

namespace geometry {

namespace {

struct Loop {
    Clipper2Lib::Path64 polygon;
    Clipper2Lib::Point64 centroid{0, 0};
    RectUm bounds;
    bool closed = false;
    bool positive = true;   // signed-area sign, i.e. the authored winding
};

// The subpath's own on-curve vertices, in order. A trailing vertex repeating
// the first is dropped so a closing edge of zero length never reaches
// Clipper2 -- same normalisation Offset.cpp's subpathVertices performs, for
// the same reason.
Loop loopOf(const Path& path, const Path::SubpathRange& range)
{
    Loop loop;
    loop.closed = range.closed;

    const std::vector<PathElement>& commands = path.commands();
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const PathElement& command = commands[i];
        if (command.type != PathElementType::MoveTo
            && command.type != PathElementType::LineTo)
            continue;
        loop.polygon.push_back(Clipper2Lib::Point64{command.point.x, command.point.y});
        const RectUm vertex = RectUm::fromPoints(command.point, command.point);
        loop.bounds = loop.bounds.isEmpty() ? vertex : loop.bounds.united(vertex);
    }
    if (loop.polygon.size() > 1
        && loop.polygon.front().x == loop.polygon.back().x
        && loop.polygon.front().y == loop.polygon.back().y)
        loop.polygon.pop_back();

    if (!loop.polygon.empty()) {
        long long sx = 0;
        long long sy = 0;
        for (const Clipper2Lib::Point64& p : loop.polygon) {
            sx += p.x;
            sy += p.y;
        }
        const auto n = static_cast<long long>(loop.polygon.size());
        loop.centroid = Clipper2Lib::Point64{sx / n, sy / n};
        loop.positive = Clipper2Lib::Area(loop.polygon) >= 0.0;
    }
    return loop;
}

// `a` strictly encloses `b`'s extent -- a cheap reject before the real
// point-in-polygon test, which also stops two identical loops from each
// claiming to contain the other. Lifted from InnerFirst's
// boundsStrictlyContain so the two derivations cannot disagree.
bool boundsStrictlyContain(const RectUm& a, const RectUm& b)
{
    return a.left <= b.left && a.top <= b.top && a.right >= b.right && a.bottom >= b.bottom
        && (a.left != b.left || a.top != b.top || a.right != b.right || a.bottom != b.bottom);
}

bool contains(const Loop& outer, const Loop& inner)
{
    if (outer.polygon.size() < 3 || inner.polygon.empty()) return false;
    if (!boundsStrictlyContain(outer.bounds, inner.bounds)) return false;
    // One representative point, exactly as computeInnerFirst does, and for
    // the reason §B.3 gives: real laser-cut nesting is cleanly nested or
    // disjoint, never partially overlapping. IsOn counts as contained, so a
    // hole whose centroid lands on a shared edge is not dropped.
    return Clipper2Lib::PointInPolygon(inner.centroid, outer.polygon)
        != Clipper2Lib::PointInPolygonResult::IsOutside;
}

} // namespace

std::vector<ContourRole> deriveContourRoles(const Path& path, bool evenOdd)
{
    const std::vector<Path::SubpathRange> ranges = path.subpaths();
    std::vector<ContourRole> roles(ranges.size(), ContourRole::Outer);
    if (ranges.size() < 2) return roles;   // one contour is never a hole

    std::vector<Loop> loops;
    loops.reserve(ranges.size());
    for (const Path::SubpathRange& range : ranges)
        loops.push_back(loopOf(path, range));

    for (std::size_t i = 0; i < loops.size(); ++i) {
        if (!loops[i].closed) continue;

        // Depth, and the INNERMOST container -- the parent. Both come out of
        // the same scan: the parent is the container with the smallest
        // extent, which for cleanly nested loops is the one immediately
        // around i.
        int depth = 0;
        std::size_t parent = loops.size();
        for (std::size_t j = 0; j < loops.size(); ++j) {
            if (i == j || !loops[j].closed) continue;
            if (!contains(loops[j], loops[i])) continue;
            ++depth;
            if (parent == loops.size()
                || boundsStrictlyContain(loops[parent].bounds, loops[j].bounds))
                parent = j;
        }
        if (depth % 2 == 0) continue;   // outside, or nested an even number deep

        // Odd depth means unfilled under even-odd. Under nonzero it means
        // unfilled only if this loop runs against its container; a loop wound
        // the same way is an island inside filled material, not a hole.
        if (evenOdd
            || (parent < loops.size() && loops[i].positive != loops[parent].positive))
            roles[i] = ContourRole::Hole;
    }
    return roles;
}

} // namespace geometry
