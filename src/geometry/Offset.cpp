#include "Offset.hpp"

#include <clipper2/clipper.h>

namespace geometry {

namespace {

Clipper2Lib::Path64 toClipperPath(const std::vector<PointUm>& pts)
{
    Clipper2Lib::Path64 out;
    out.reserve(pts.size());
    for (const PointUm& p : pts) out.push_back(Clipper2Lib::Point64{p.x, p.y});
    return out;
}

// The subpath's own vertices, in order -- MoveTo's point first, then each
// LineTo's. QuadTo/CubicTo never reach here (stage 2's Flatten already ran,
// §C.6); ClosePath carries no point of its own. A trailing vertex that
// repeats the first one is dropped so Clipper2 never sees a zero-length
// closing edge.
std::vector<PointUm> subpathVertices(const Path& path, const Path::SubpathRange& range)
{
    std::vector<PointUm> pts;
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const PathElement& cmd = path.commands()[i];
        if (cmd.type == PathElementType::MoveTo || cmd.type == PathElementType::LineTo)
            pts.push_back(cmd.point);
    }
    if (pts.size() > 1 && pts.front() == pts.back()) pts.pop_back();
    return pts;
}

// Copies the subpath through verbatim. Used for anything with no
// inside/outside to offset against: an open subpath, or a loop degenerate
// enough that offsetting it is meaningless (a line segment or a single
// point) -- CAM-ARCHITECTURE.md §G.5's kerf_offset_closed_open.
void appendUnchanged(Path& result, const std::vector<PointUm>& verts, bool closed)
{
    result.moveTo(verts.front());
    for (std::size_t i = 1; i < verts.size(); ++i) result.lineTo(verts[i]);
    if (closed) result.close();
}

// Inflates one closed loop by `delta` and appends every resulting loop.
//
// A self-intersecting offset (a large inward kerf on a small or narrow shape)
// can split into several output loops, or vanish entirely -- both are
// legitimate Clipper2 results, not errors. An empty solution means "nothing
// left to cut".
void appendInflated(Path& result, const std::vector<PointUm>& verts, double delta)
{
    const Clipper2Lib::Paths64 solution = Clipper2Lib::InflatePaths(
        Clipper2Lib::Paths64{toClipperPath(verts)}, delta,
        Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon);

    for (const Clipper2Lib::Path64& outPath : solution) {
        if (outPath.empty()) continue;
        result.moveTo(PointUm{outPath.front().x, outPath.front().y});
        for (std::size_t i = 1; i < outPath.size(); ++i)
            result.lineTo(PointUm{outPath[i].x, outPath[i].y});
        result.close();
    }
}

} // namespace

Path offsetPath(const Path& path, units::Micron offsetUm, OffsetDirection direction)
{
    Path result;
    const double delta = direction == OffsetDirection::Outward
        ? static_cast<double>(offsetUm) : -static_cast<double>(offsetUm);

    for (const Path::SubpathRange& range : path.subpaths()) {
        const std::vector<PointUm> verts = subpathVertices(path, range);
        if (verts.empty()) continue;

        if (!range.closed || verts.size() < 3) {
            appendUnchanged(result, verts, range.closed);
            continue;
        }
        appendInflated(result, verts, delta);
    }

    return result;
}

Path offsetContours(const Path& path, units::Micron offsetUm,
                    const std::vector<ContourRole>& roles, ContourRole fallback)
{
    Path result;
    const std::vector<Path::SubpathRange> ranges = path.subpaths();

    for (std::size_t index = 0; index < ranges.size(); ++index) {
        const Path::SubpathRange& range = ranges[index];
        const std::vector<PointUm> verts = subpathVertices(path, range);
        if (verts.empty()) continue;

        if (!range.closed || verts.size() < 3) {
            appendUnchanged(result, verts, range.closed);
            continue;
        }

        // Grow an outer contour, shrink a hole. No orientation correction is
        // needed and none must be added: appendInflated hands Clipper2 ONE
        // loop as its own group, and for EndType::Polygon Clipper2 normalises
        // a group against its lowest path's winding (clipper.offset.cpp's
        // `is_reversed`), so a positive delta expands whatever way the loop
        // was authored. Measuring the signed area here and flipping the delta
        // by it would undo that normalisation and shrink every reversed
        // contour -- which is the shape of the bug, read backwards.
        const ContourRole role = index < roles.size() ? roles[index] : fallback;
        appendInflated(result, verts, role == ContourRole::Outer
                                          ? static_cast<double>(offsetUm)
                                          : -static_cast<double>(offsetUm));
    }

    return result;
}

} // namespace geometry
