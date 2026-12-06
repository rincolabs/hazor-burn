#include "ContourGen.hpp"

#include <algorithm>
#include <cmath>

namespace cam {

namespace {

double segmentLength(geometry::PointUm a, geometry::PointUm b)
{
    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);
    return std::sqrt(dx * dx + dy * dy);
}

geometry::PointUm lerp(geometry::PointUm a, geometry::PointUm b, double t)
{
    return geometry::PointUm{
        a.x + static_cast<units::Micron>(std::llround(static_cast<double>(b.x - a.x) * t)),
        a.y + static_cast<units::Micron>(std::llround(static_cast<double>(b.y - a.y) * t))};
}

// Cut direction. Only meaningful for a closed contour: an open one has two
// ends and no inside, so there is no clockwise about it -- reversing it would
// just change which end the head starts from, which is TravelOptimize's
// decision to make and not this one's.
void applyDirection(std::vector<geometry::PointUm>& pts, const ContourOptions& options)
{
    if (!options.closed || options.direction == CutDirection::Auto || pts.size() < 3)
        return;
    const bool isClockwise = doubleSignedArea(pts) > 0.0;
    const bool wantClockwise = options.direction == CutDirection::Clockwise;
    if (isClockwise != wantClockwise)
        std::reverse(pts.begin(), pts.end());
}

// Overcut: keep cutting past the start point, back along the contour's own
// first edges, so the end of the pass overlaps its beginning. Without it the
// last fraction of a millimetre is cut by a beam that is already ramping
// down against a gantry that is already decelerating, and the part stays
// attached by a sliver.
//
// Closed only, for the obvious reason: there is nothing to overlap on an
// open path, whose end is where the user drew it.
void applyOvercut(std::vector<geometry::PointUm>& pts, units::Micron overcutUm)
{
    if (overcutUm <= 0 || pts.size() < 2)
        return;

    double remaining = static_cast<double>(overcutUm);
    for (std::size_t i = 0; i + 1 < pts.size() && remaining > 0.0; ++i) {
        const double len = segmentLength(pts[i], pts[i + 1]);
        if (len <= 0.0)
            continue;
        if (len >= remaining) {
            pts.push_back(lerp(pts[i], pts[i + 1], remaining / len));
            return;
        }
        pts.push_back(pts[i + 1]);
        remaining -= len;
    }
    // Fell off the end: the requested overcut is longer than the contour
    // itself, so the pass has now gone all the way round a second time and
    // stops there rather than looping. A contour that short with an overcut
    // that long is a mis-set parameter, not a case to serve exactly.
}

// Perforation: alternate `cutUm` of burn and `skipUm` of nothing along the
// contour's arc length, splitting a segment wherever a span boundary falls
// inside it. Measured along the path rather than per-segment, so a curve
// (already flattened into many short segments) dashes evenly instead of
// restarting the pattern at every vertex.
std::vector<ContourRun> perforate(const std::vector<geometry::PointUm>& pts,
                                  units::Micron cutUm, units::Micron skipUm)
{
    const double cut = static_cast<double>(cutUm);
    const double period = cut + static_cast<double>(skipUm);

    std::vector<ContourRun> runs;
    ContourRun current;
    const auto flush = [&]() {
        // A run of one point is a boundary that landed exactly on a vertex;
        // it carries no length and would emit a zero-length segment.
        if (current.size() >= 2)
            runs.push_back(std::move(current));
        current.clear();
    };

    double traveled = 0.0;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        const double segLen = segmentLength(pts[i], pts[i + 1]);
        if (segLen <= 0.0)
            continue;

        double done = 0.0;
        while (done < segLen) {
            const double phase = std::fmod(traveled + done, period);
            const bool inCut = phase < cut;
            // Never zero: inside a cut span this is cut - phase > 0, and
            // inside a skip span it is period - phase >= skip > 0. Both
            // require cut > 0 and skip > 0, which the caller guarantees.
            const double spanLeft = inCut ? cut - phase : period - phase;
            const double step = std::min(spanLeft, segLen - done);
            if (step <= 0.0)
                break; // unreachable by the above; a hard stop beats a hang

            if (inCut) {
                if (current.empty())
                    current.push_back(lerp(pts[i], pts[i + 1], done / segLen));
                current.push_back(lerp(pts[i], pts[i + 1], (done + step) / segLen));
            } else {
                flush();
            }
            done += step;
        }
        traveled += segLen;
    }
    flush();
    return runs;
}

} // namespace

ContourOptions contourOptionsFrom(const OperationParams& params, bool closed)
{
    ContourOptions options;
    options.closed = closed;
    options.direction = params.cutDirection;
    options.overcutUm = units::mmToUm(std::max(0.0, params.overcutMm));
    // Both lengths have to be positive for the pattern to advance -- a zero
    // skip is a solid line and a zero cut burns nothing, and either one read
    // literally would make the arc-length walk stand still. Treated as "off"
    // rather than clamped to some invented minimum, which is also what the
    // user means by leaving a length at zero.
    options.perforationCutUm = units::mmToUm(std::max(0.0, params.perforationCutMm));
    options.perforationSkipUm = units::mmToUm(std::max(0.0, params.perforationSkipMm));
    options.perforation = params.perforationEnabled && options.perforationCutUm > 0
        && options.perforationSkipUm > 0;
    return options;
}

bool contourOptionsAreIdentity(const ContourOptions& options)
{
    return options.direction == CutDirection::Auto && options.overcutUm <= 0
        && !options.perforation;
}

std::vector<geometry::PointUm> contourPoints(const geometry::Path& path,
                                             const geometry::Path::SubpathRange& range,
                                             bool closed)
{
    std::vector<geometry::PointUm> pts;
    const auto& commands = path.commands();
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const geometry::PathElement& cmd = commands[i];
        switch (cmd.type) {
            case geometry::PathElementType::MoveTo:
                // A second MoveTo inside one subpath cannot happen
                // (Path::subpaths() splits on it); the first one starts the
                // polyline, and a repeat would restart it the same way the
                // old walk did.
                pts.assign(1, cmd.point);
                break;
            case geometry::PathElementType::LineTo:
                if (pts.empty())
                    pts.push_back(cmd.point);
                else if (pts.back() != cmd.point)
                    pts.push_back(cmd.point);
                break;
            case geometry::PathElementType::ClosePath:
                // A marker only -- Path::subpaths() already folded it into
                // SubpathRange::closed, and the closing edge is appended
                // once below rather than here, so a subpath carrying several
                // ClosePath markers still gets exactly one.
                break;
            case geometry::PathElementType::QuadTo:
            case geometry::PathElementType::CubicTo:
                break; // unreachable post-flatten (§C.6)
        }
    }
    if (closed && pts.size() >= 2 && pts.back() != pts.front())
        pts.push_back(pts.front());
    return pts;
}

double doubleSignedArea(const std::vector<geometry::PointUm>& pts)
{
    // Summed in double rather than in int64: a bed-sized contour reaches
    // ~1e6 µm per axis, so the terms are ~1e12 and the sum ~1e13 -- well
    // inside double's 53-bit exact-integer range, which is what makes the
    // SIGN trustworthy even though the magnitude is never used.
    double sum = 0.0;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        sum += static_cast<double>(pts[i].x) * static_cast<double>(pts[i + 1].y)
             - static_cast<double>(pts[i + 1].x) * static_cast<double>(pts[i].y);
    }
    // Closes the ring when the caller's list does not repeat its first point.
    if (pts.size() >= 2 && pts.back() != pts.front()) {
        sum += static_cast<double>(pts.back().x) * static_cast<double>(pts.front().y)
             - static_cast<double>(pts.front().x) * static_cast<double>(pts.back().y);
    }
    return sum;
}

std::vector<ContourRun> buildContourRuns(std::vector<geometry::PointUm> pts,
                                         const ContourOptions& options)
{
    if (pts.size() < 2)
        return {};

    applyDirection(pts, options);

    // Order matters, and this is the only order that means anything:
    //
    //  - direction first, because overcut continues along the contour's
    //    first edges and which edges those are depends on which way it runs;
    //  - perforation LAST, because it is the step that breaks one polyline
    //    into several, and the two before it operate on one.
    //
    // Overcut is skipped entirely when perforating: the point of an overcut
    // is to close the seam where the pass meets its own start, and a
    // perforated contour has no such seam -- it is deliberately full of
    // gaps, and extending the last one past the start would just add a
    // stray dash on top of the first.
    if (!options.perforation && options.closed)
        applyOvercut(pts, options.overcutUm);

    if (options.perforation)
        return perforate(pts, options.perforationCutUm, options.perforationSkipUm);

    std::vector<ContourRun> runs;
    runs.push_back(std::move(pts));
    return runs;
}

} // namespace cam
