#include "InnerFirst.hpp"

#include <clipper2/clipper.core.h>
#include <variant>

namespace cam {

namespace {

struct GroupShape {
    geometry::RectUm bounds;
    Clipper2Lib::Path64 polygon; // pass-0 vertices only; every pass re-emits the same geometry
    Clipper2Lib::Point64 centroid;
};

geometry::PointUm endpointOf(const Segment& geom, bool wantB)
{
    if (const auto* line = std::get_if<LineSeg>(&geom))
        return wantB ? line->b : line->a;
    if (const auto* travel = std::get_if<TravelSeg>(&geom))
        return wantB ? travel->b : travel->a;
    return geometry::PointUm{0, 0}; // not a line-like segment -- contributes nothing to a group's shape
}

std::vector<GroupShape> collectGroupShapes(const Toolpath& toolpath)
{
    std::vector<GroupShape> shapes(toolpath.groups.size());
    std::vector<bool> started(toolpath.groups.size(), false);

    for (const SegmentRecord& rec : toolpath.segments) {
        if (rec.passIndex != 0) continue; // every pass repeats the same geometry
        if (!std::holds_alternative<LineSeg>(rec.geom)) continue;
        const std::uint32_t g = rec.groupIndex;
        if (g >= shapes.size() || !toolpath.groups[g].closed) continue;

        const geometry::PointUm a = endpointOf(rec.geom, false);
        const geometry::PointUm b = endpointOf(rec.geom, true);
        if (!started[g]) {
            shapes[g].polygon.push_back(Clipper2Lib::Point64{a.x, a.y});
            shapes[g].bounds = geometry::RectUm::fromPoints(a, a);
            started[g] = true;
        }
        shapes[g].polygon.push_back(Clipper2Lib::Point64{b.x, b.y});
        shapes[g].bounds = shapes[g].bounds.united(geometry::RectUm::fromPoints(a, b));
    }

    for (GroupShape& shape : shapes) {
        if (shape.polygon.empty()) continue;
        long long sx = 0, sy = 0;
        for (const auto& p : shape.polygon) { sx += p.x; sy += p.y; }
        shape.centroid = Clipper2Lib::Point64{sx / static_cast<long long>(shape.polygon.size()),
                                               sy / static_cast<long long>(shape.polygon.size())};
    }
    return shapes;
}

// A's bounds strictly contain B's -- a cheap reject before the real
// (centroid-in-polygon) test, and also rejects two identical/equal-sized
// shapes from claiming to contain each other.
bool boundsStrictlyContain(const geometry::RectUm& a, const geometry::RectUm& b)
{
    return a.left <= b.left && a.top <= b.top && a.right >= b.right && a.bottom >= b.bottom &&
           (a.left != b.left || a.top != b.top || a.right != b.right || a.bottom != b.bottom);
}

} // namespace

void computeInnerFirst(Toolpath& toolpath)
{
    for (ToolpathGroup& g : toolpath.groups) {
        g.contains.clear();
        g.inside.clear();
    }

    const std::vector<GroupShape> shapes = collectGroupShapes(toolpath);

    for (std::size_t a = 0; a < toolpath.groups.size(); ++a) {
        if (!toolpath.groups[a].closed || shapes[a].polygon.size() < 3) continue;
        for (std::size_t b = 0; b < toolpath.groups.size(); ++b) {
            if (a == b || !toolpath.groups[b].closed || shapes[b].polygon.size() < 3) continue;
            if (!boundsStrictlyContain(shapes[a].bounds, shapes[b].bounds)) continue;

            // One representative point (B's centroid) against A's polygon
            // (§B.3's own simplification target for the common case: real
            // laser-cut nesting is either cleanly nested or disjoint, not
            // partially overlapping) -- IsOn counts as contained too, so a
            // hole whose centroid lands exactly on a shared edge is not
            // silently dropped from the relation.
            const auto result = Clipper2Lib::PointInPolygon(shapes[b].centroid, shapes[a].polygon);
            if (result == Clipper2Lib::PointInPolygonResult::IsOutside) continue;

            toolpath.groups[a].contains.push_back(static_cast<std::uint32_t>(b));
            toolpath.groups[b].inside.push_back(static_cast<std::uint32_t>(a));
        }
    }
}

} // namespace cam
