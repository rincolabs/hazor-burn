#include "FillGen.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace cam {

namespace {

struct Edge { geometry::PointUm a, b; };

std::vector<Edge> closedSubpathEdges(const geometry::Path& path)
{
    std::vector<Edge> edges;
    const auto& commands = path.commands();
    for (const geometry::Path::SubpathRange& range : path.subpaths()) {
        if (!range.closed) continue; // open subpaths bound no area (§B.7)

        geometry::PointUm start{0, 0}, prev{0, 0};
        bool have = false;
        for (std::size_t i = range.begin; i < range.end; ++i) {
            const geometry::PathElement& cmd = commands[i];
            if (cmd.type == geometry::PathElementType::MoveTo) {
                start = cmd.point;
                prev = cmd.point;
                have = true;
            } else if (cmd.type == geometry::PathElementType::LineTo) {
                if (have) edges.push_back({prev, cmd.point});
                prev = cmd.point;
                have = true;
            }
            // QuadTo/CubicTo unreachable post-flatten; ClosePath carries no point.
        }
        if (have && prev != start) edges.push_back({prev, start}); // the implicit closing edge
    }
    return edges;
}

// The scanline itself, over edges that are already in the frame where the
// hatch runs along one axis. Unchanged from the axis-aligned-only version
// this file started as -- see generateHatch() for why the two cardinal
// angles still reach it without any rotation at all.
std::vector<HatchLine> hatchFromEdges(const std::vector<Edge>& edges,
                                      units::Micron pitchUm, bool horizontal)
{
    std::vector<HatchLine> lines;
    if (edges.empty()) return lines;

    units::Micron lo = std::numeric_limits<units::Micron>::max();
    units::Micron hi = std::numeric_limits<units::Micron>::min();
    for (const Edge& e : edges) {
        const units::Micron a = horizontal ? e.a.y : e.a.x;
        const units::Micron b = horizontal ? e.b.y : e.b.x;
        lo = std::min({lo, a, b});
        hi = std::max({hi, a, b});
    }
    if (lo > hi) return lines;

    // Classic even-odd scanline fill: at each scan coordinate, intersect
    // every edge that straddles it, sort the crossing points, and pair
    // them up (1st-2nd on, 3rd-4th on, ...).
    //
    // The straddle test is HALF-OPEN (`edgeLo <= scan < edgeHi`), the rule
    // every scanline rasterizer uses, because parity is what pairing
    // depends on. A closed-closed test (the previous rule) counts BOTH
    // edges meeting at a vertex that sits exactly on the scanline, and at
    // the WIDEST point of a shape -- a diamond's left/right vertex -- those
    // two edges contribute the same crossing value twice, so even-odd reads
    // "enter, immediately exit" and the entire span to the opposite vertex
    // is classified as outside: the shape's widest row vanished from the
    // fill. (The old comment defended the double count as harmless. It is,
    // at a SHARP vertex -- a local extremum in the scan axis, where both
    // edges really do leave on the same side. It is not at an extremum in
    // the OTHER axis, which is exactly where a fill can least afford a gap.)
    //
    // Half-open means every region's leading boundary row belongs to the
    // fill and its trailing one does not, consistently for outer contours
    // and holes alike. The one scanline that rule leaves with nothing is
    // `scan == hi`: nothing lies beyond it, so no edge can straddle it and
    // a shape whose extent the pitch divides exactly would lose its own
    // closing edge. There is no parity to preserve at the global extreme
    // (no further region can start there), so that final scanline takes the
    // crossings of the edges that END on it -- the boundary itself.
    // Alternate sweep direction on every non-empty scanline (serpentine /
    // bidirectional hatch): each row starts at the side the previous row
    // finished on, eliminating full-width rapid
    // return strokes between consecutive lines.
    bool reverseRow = false;
    for (units::Micron scan = lo; scan <= hi; scan += pitchUm) {
        const bool closingScan = scan == hi;
        std::vector<double> crossings;
        for (const Edge& e : edges) {
            const units::Micron ca = horizontal ? e.a.y : e.a.x;
            const units::Micron cb = horizontal ? e.b.y : e.b.x;
            if (ca == cb) continue; // parallel to the scan direction, no single crossing
            const units::Micron edgeLo = std::min(ca, cb);
            const units::Micron edgeHi = std::max(ca, cb);
            if (scan < edgeLo) continue;
            if (closingScan ? scan > edgeHi : scan >= edgeHi) continue;

            const double t = static_cast<double>(scan - ca) / static_cast<double>(cb - ca);
            const units::Micron oa = horizontal ? e.a.x : e.a.y;
            const units::Micron ob = horizontal ? e.b.x : e.b.y;
            crossings.push_back(static_cast<double>(oa) + t * static_cast<double>(ob - oa));
        }
        std::sort(crossings.begin(), crossings.end());

        std::vector<HatchLine> rowLines;
        for (std::size_t i = 0; i + 1 < crossings.size(); i += 2) {
            const auto o1 = static_cast<units::Micron>(std::llround(crossings[i]));
            const auto o2 = static_cast<units::Micron>(std::llround(crossings[i + 1]));
            if (o1 == o2) continue; // a vertex coincidence, not a real span
            if (horizontal)
                rowLines.push_back({geometry::PointUm{o1, scan}, geometry::PointUm{o2, scan}});
            else
                rowLines.push_back({geometry::PointUm{scan, o1}, geometry::PointUm{scan, o2}});
        }
        if (rowLines.empty())
            continue;
        if (reverseRow) {
            std::reverse(rowLines.begin(), rowLines.end());
            for (HatchLine& line : rowLines)
                std::swap(line.first, line.second);
        }
        lines.insert(lines.end(), rowLines.begin(), rowLines.end());
        reverseRow = !reverseRow;
    }
    return lines;
}

// Rotation in work space (x right, y DOWN), about `pivot`. Rotating about
// the geometry's own centre rather than about the work-space origin keeps the
// coordinates small while the trigonometry runs, so the µm rounding at the
// end is the only error that survives: a shape 300 mm from the origin would
// otherwise carry that offset through a sin/cos product for nothing.
geometry::PointUm rotateAbout(geometry::PointUm p, geometry::PointUm pivot,
                              double cosA, double sinA)
{
    const double dx = static_cast<double>(p.x - pivot.x);
    const double dy = static_cast<double>(p.y - pivot.y);
    return geometry::PointUm{
        pivot.x + static_cast<units::Micron>(std::llround(dx * cosA - dy * sinA)),
        pivot.y + static_cast<units::Micron>(std::llround(dx * sinA + dy * cosA))};
}

} // namespace

std::vector<HatchLine> generateHatch(const geometry::Path& path, units::Micron pitchUm,
                                     double angleDeg)
{
    if (pitchUm <= 0) return {};

    const std::vector<Edge> edges = closedSubpathEdges(path);
    if (edges.empty()) return {};

    // A hatch at θ and one at θ+180 are the same set of lines -- only the
    // direction each is traversed differs, and that is TravelOptimize's
    // concern, not this function's. Folding the angle into [0,180) first is
    // what lets the two cardinal cases below be recognised at all.
    double angle = std::fmod(angleDeg, 180.0);
    if (angle < 0.0) angle += 180.0;

    // The exact original paths, bit for bit, for the only two angles that
    // existed before this parameter did. Worth the special case: every
    // pre-angle Fill in every file is one of these two, and a rotation by
    // 0 or 90 degrees is not the identity once it has been through llround.
    constexpr double kCardinalEpsilonDeg = 1e-9;
    if (angle < kCardinalEpsilonDeg || angle > 180.0 - kCardinalEpsilonDeg)
        return hatchFromEdges(edges, pitchUm, /*horizontal=*/true);
    if (std::abs(angle - 90.0) < kCardinalEpsilonDeg)
        return hatchFromEdges(edges, pitchUm, /*horizontal=*/false);

    // Rotate the geometry INTO the hatch frame, hatch it horizontally there,
    // and rotate the resulting endpoints back out.
    //
    // The angle is canvas-counter-clockwise, so a line at θ has work-space
    // direction (cos θ, -sin θ) -- y grows downward. Applying the standard
    // work-space rotation by +θ to that gives (cos 0, sin 0) = (1, 0), i.e.
    // exactly the horizontal the scanline wants; coming back out is -θ.
    const double radians = angle * std::acos(-1.0) / 180.0;
    const double cosA = std::cos(radians);
    const double sinA = std::sin(radians);

    geometry::PointUm lo{std::numeric_limits<units::Micron>::max(),
                         std::numeric_limits<units::Micron>::max()};
    geometry::PointUm hi{std::numeric_limits<units::Micron>::min(),
                         std::numeric_limits<units::Micron>::min()};
    for (const Edge& e : edges) {
        lo.x = std::min({lo.x, e.a.x, e.b.x});
        lo.y = std::min({lo.y, e.a.y, e.b.y});
        hi.x = std::max({hi.x, e.a.x, e.b.x});
        hi.y = std::max({hi.y, e.a.y, e.b.y});
    }
    const geometry::PointUm pivot{lo.x + (hi.x - lo.x) / 2, lo.y + (hi.y - lo.y) / 2};

    std::vector<Edge> rotated;
    rotated.reserve(edges.size());
    for (const Edge& e : edges) {
        rotated.push_back({rotateAbout(e.a, pivot, cosA, sinA),
                           rotateAbout(e.b, pivot, cosA, sinA)});
    }

    std::vector<HatchLine> lines = hatchFromEdges(rotated, pitchUm, /*horizontal=*/true);
    for (HatchLine& line : lines) {
        line.first = rotateAbout(line.first, pivot, cosA, -sinA);
        line.second = rotateAbout(line.second, pivot, cosA, -sinA);
    }
    return lines;
}

} // namespace cam
