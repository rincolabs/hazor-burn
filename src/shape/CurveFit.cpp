#include "CurveFit.hpp"

#include <QPolygonF>

#include <algorithm>
#include <array>
#include <cmath>

namespace curvefit {
namespace {

using Cubic = std::array<QPointF, 4>;

constexpr double kPi = 3.14159265358979323846;

// Recursion guard for split-and-refit. Total work is O(points * depth), so
// this caps the STACK, not the result: a range still unfitted at the cap is
// emitted as the polyline it already is, which costs nodes but no accuracy.
constexpr int kMaxDepth = 24;
// Reparameterisation passes before giving up and splitting -- Schneider's
// four.
constexpr int kMaxIterations = 4;
// How far past the tolerance a fit may be and still be worth
// reparameterising rather than splitting. Chosen by measurement: 100 is
// where the node count stops improving, and it still skips the passes on
// the ranges that cost the most -- the first attempt at a 50 000-point
// contour, which is out by the radius of the whole shape.
constexpr double kIterationBand = 100.0;
// Newton steps spent finding the parameter at which the curve is CLOSEST to
// a sample. Three is plenty from a chord-length guess, and the result only
// ever has to be good enough to compare against a micron-scale budget.
constexpr int kProjectionSteps = 3;

double dot(const QPointF& a, const QPointF& b) { return a.x() * b.x() + a.y() * b.y(); }

double lengthOf(const QPointF& v) { return std::hypot(v.x(), v.y()); }

bool isNullVec(const QPointF& v) { return v.x() == 0.0 && v.y() == 0.0; }

QPointF unitOf(const QPointF& v)
{
    const double len = lengthOf(v);
    return len > 0.0 ? QPointF(v.x() / len, v.y() / len) : QPointF(0.0, 0.0);
}

QPointF negated(const QPointF& v) { return QPointF(-v.x(), -v.y()); }

// Perpendicular distance from `p` to the infinite line through a-b; the
// straight distance to `a` when the chord is degenerate.
double distanceToChord(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0.0)
        return lengthOf(p - a);
    const double cross = (p.x() - a.x()) * dy - (p.y() - a.y()) * dx;
    return std::abs(cross) / std::sqrt(len2);
}

QPointF bezierAt(const Cubic& b, double t)
{
    const double mt = 1.0 - t;
    const double w0 = mt * mt * mt;
    const double w1 = 3.0 * mt * mt * t;
    const double w2 = 3.0 * mt * t * t;
    const double w3 = t * t * t;
    return QPointF(b[0].x() * w0 + b[1].x() * w1 + b[2].x() * w2 + b[3].x() * w3,
                   b[0].y() * w0 + b[1].y() * w1 + b[2].y() * w2 + b[3].y() * w3);
}

// True when both control points sit on the chord, i.e. the cubic IS the
// straight segment it spans and should be written as one.
bool isStraightCubic(const Cubic& b, double tol)
{
    return distanceToChord(b[1], b[0], b[3]) <= tol
        && distanceToChord(b[2], b[0], b[3]) <= tol;
}

// ── Contour cleanup ─────────────────────────────────────────────────────────

// Duplicate points and vertices that lie on their neighbours' chord carry no
// information, and both make the turn angle at the vertices either side of
// them meaningless -- which is what every decision below is made on.
std::vector<QPointF> prepareContour(const std::vector<QPointF>& in, bool closed,
                                    double mergeTol)
{
    std::vector<QPointF> pts;
    pts.reserve(in.size());
    for (const QPointF& p : in) {
        if (!pts.empty() && lengthOf(p - pts.back()) <= mergeTol)
            continue;
        pts.push_back(p);
    }
    if (closed) {
        while (pts.size() > 1 && lengthOf(pts.front() - pts.back()) <= mergeTol)
            pts.pop_back();
    }
    const int n = static_cast<int>(pts.size());
    if (n < 3)
        return pts;

    std::vector<QPointF> kept;
    kept.reserve(pts.size());
    for (int i = 0; i < n; ++i) {
        if (!closed && (i == 0 || i == n - 1)) {
            kept.push_back(pts[i]);
            continue;
        }
        // The previous KEPT point, so a run of collinear vertices collapses
        // to its two ends in one pass; the next point is read from the input,
        // which only ever makes the test more conservative.
        const QPointF& prev = kept.empty() ? pts[(i + n - 1) % n] : kept.back();
        const QPointF& next = pts[(i + 1) % n];
        if (distanceToChord(pts[i], prev, next) <= mergeTol)
            continue;
        kept.push_back(pts[i]);
    }
    if (static_cast<int>(kept.size()) < (closed ? 3 : 2))
        return pts;
    return kept;
}

// ── Segmentation: where the fit is not allowed to run through ───────────────

struct Segmentation {
    std::vector<char> breakAt;   // vertex i ends one run and starts the next
    std::vector<char> straight;  // edge i (pts[i] -> pts[i+1]) is a line
};

double turnDegrees(const std::vector<QPointF>& pts, int i, bool closed)
{
    const int n = static_cast<int>(pts.size());
    if (!closed && (i == 0 || i == n - 1))
        return 0.0;
    const QPointF a = unitOf(pts[i] - pts[(i + n - 1) % n]);
    const QPointF b = unitOf(pts[(i + 1) % n] - pts[i]);
    if (isNullVec(a) || isNullVec(b))
        return 0.0;
    return std::acos(std::clamp(dot(a, b), -1.0, 1.0)) * 180.0 / kPi;
}

Segmentation segmentContour(const std::vector<QPointF>& pts, bool closed,
                            const FitParams& params)
{
    const int n = static_cast<int>(pts.size());
    const int edges = closed ? n : n - 1;

    Segmentation seg;
    seg.breakAt.assign(n, 0);
    seg.straight.assign(std::max(edges, 0), 0);

    std::vector<double> turn(n, 0.0);
    for (int i = 0; i < n; ++i)
        turn[i] = turnDegrees(pts, i, closed);

    for (int i = 0; i < n; ++i) {
        if (!closed && (i == 0 || i == n - 1)) {
            seg.breakAt[i] = 1;   // an open end is a run boundary by definition
            continue;
        }
        if (turn[i] >= params.cornerAngleDeg) {
            seg.breakAt[i] = 1;
            continue;
        }
        // A shallow corner reads as a corner only against a smoother
        // neighbourhood: the same 20 degrees is a mitre between two long
        // edges and one step of a coarse arc, and only the neighbours say
        // which.
        if (turn[i] >= params.cornerRelativeFloorDeg) {
            const double neighbour = std::max(turn[(i + n - 1) % n], turn[(i + 1) % n]);
            if (turn[i] >= params.cornerRelative * std::max(neighbour, 1e-9))
                seg.breakAt[i] = 1;
        }
    }

    // The flat sides, found by length. A sampled curve spends vertices at a
    // rate its curvature sets, so its chords are all of the same order; a
    // side that is straight has no reason to carry any interior vertex at
    // all and comes out many times longer.
    //
    // Measured against BOTH the immediate neighbours and the contour's
    // median edge, because neither test alone is enough. Clipper2 lays a
    // round join down as alternating long and short steps -- here, 486 µm
    // and 95 µm around a 12 mm ring -- so the neighbour ratio alone calls
    // every second chord of a perfectly circular arc a straight side and
    // leaves the fitter nothing longer than two points to work with. Against
    // the median those same chords are 1:1, while the 10 mm side of an
    // offset square is thirty times it.
    std::vector<double> lengths(static_cast<std::size_t>(std::max(edges, 0)), 0.0);
    for (int i = 0; i < edges; ++i)
        lengths[static_cast<std::size_t>(i)] = lengthOf(pts[(i + 1) % n] - pts[i]);
    std::vector<double> sorted = lengths;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const double median = sorted.empty() ? 0.0 : sorted[sorted.size() / 2];

    // Snapshot the corner breaks before marking straight sides so an edge
    // meeting another straight side at a corner and an arc tangentially at its
    // other end (e.g. a D-shape or a single rounded corner) is compared only
    // against neighbours on its smooth side, not against the adjacent straight
    // side across the corner.
    const std::vector<char> cornerBreak = seg.breakAt;

    for (int i = 0; i < edges; ++i) {
        const int j = (i + 1) % n;
        const double len = lengths[static_cast<std::size_t>(i)];
        if (!(len > 0.0))
            continue;
        if (median > 0.0 && len < params.straightRatio * median)
            continue;
        double neighbour = 0.0;
        if ((closed || i > 0) && !cornerBreak[i])
            neighbour = std::max(neighbour, lengthOf(pts[i] - pts[(i + n - 1) % n]));
        if ((closed || i + 2 < n) && !cornerBreak[j])
            neighbour = std::max(neighbour, lengthOf(pts[(j + 1) % n] - pts[j]));
        if (!(neighbour > 0.0))
            continue;
        if (len >= params.straightRatio * neighbour) {
            seg.straight[i] = 1;
            seg.breakAt[i] = 1;
            seg.breakAt[j] = 1;
        }
    }
    return seg;
}

// ── Schneider's fit ─────────────────────────────────────────────────────────

// Chord-length parameterisation of pts[first..last] onto 0..1 -- the standard
// first guess at where each sample sits on the curve, refined afterwards by
// Newton-Raphson.
std::vector<double> chordParameters(const std::vector<QPointF>& pts, int first, int last)
{
    const int count = last - first + 1;
    std::vector<double> u(static_cast<std::size_t>(count), 0.0);
    for (int i = 1; i < count; ++i)
        u[i] = u[i - 1] + lengthOf(pts[first + i] - pts[first + i - 1]);
    const double total = u[count - 1];
    if (total > 0.0) {
        for (int i = 1; i < count; ++i)
            u[i] /= total;
    } else {
        for (int i = 1; i < count; ++i)
            u[i] = static_cast<double>(i) / static_cast<double>(count - 1);
    }
    u[count - 1] = 1.0;
    return u;
}

// Least squares for the two control-arm lengths, with the endpoints and both
// tangent DIRECTIONS fixed (Schneider's generateBezier).
Cubic generateBezier(const std::vector<QPointF>& pts, int first, int last,
                     const std::vector<double>& u, const QPointF& tHat1,
                     const QPointF& tHat2)
{
    const QPointF p0 = pts[first];
    const QPointF p3 = pts[last];
    const int count = last - first + 1;

    double c00 = 0.0, c01 = 0.0, c11 = 0.0, x0 = 0.0, x1 = 0.0;
    for (int i = 0; i < count; ++i) {
        const double t = u[static_cast<std::size_t>(i)];
        const double mt = 1.0 - t;
        const double b0 = mt * mt * mt;
        const double b1 = 3.0 * mt * mt * t;
        const double b2 = 3.0 * mt * t * t;
        const double b3 = t * t * t;
        const QPointF a0 = tHat1 * b1;
        const QPointF a1 = tHat2 * b2;
        c00 += dot(a0, a0);
        c01 += dot(a0, a1);
        c11 += dot(a1, a1);
        const QPointF target = pts[first + i] - (p0 * (b0 + b1) + p3 * (b2 + b3));
        x0 += dot(a0, target);
        x1 += dot(a1, target);
    }

    const double chord = lengthOf(p3 - p0);
    const double det = c00 * c11 - c01 * c01;
    double alphaL = 0.0;
    double alphaR = 0.0;
    if (std::abs(det) > 1e-12) {
        alphaL = (x0 * c11 - x1 * c01) / det;
        alphaR = (c00 * x1 - c01 * x0) / det;
    }
    // A degenerate or back-to-front solution means the samples say nothing
    // about arm length; Wu/Barsky's third-of-the-chord is the fallback
    // Schneider uses, and the error test below decides whether it was good
    // enough. The cap is the same guard read the other way: a least-squares
    // arm far longer than the chord is a loop, not a fit.
    const double floorLen = chord * 1e-6;
    if (!(alphaL > floorLen) || !(alphaR > floorLen)) {
        alphaL = chord / 3.0;
        alphaR = chord / 3.0;
    }
    const double cap = chord * 3.0;
    alphaL = std::min(alphaL, cap);
    alphaR = std::min(alphaR, cap);

    return Cubic{p0, p0 + tHat1 * alphaL, p3 + tHat2 * alphaR, p3};
}

// A cubic's first and second derivative control points. Hoisted out of the
// Newton step because the step runs thousands of times per curve and they
// do not change between them.
struct Hodograph {
    std::array<QPointF, 3> first;
    std::array<QPointF, 2> second;

    explicit Hodograph(const Cubic& bez)
    {
        for (int i = 0; i < 3; ++i)
            first[i] = (bez[i + 1] - bez[i]) * 3.0;
        for (int i = 0; i < 2; ++i)
            second[i] = (first[i + 1] - first[i]) * 2.0;
    }
};

// One Newton-Raphson step towards the parameter where `bez` is closest to `p`.
double refineParameter(const Cubic& bez, const Hodograph& d, const QPointF& p, double u)
{
    const double mt = 1.0 - u;
    const QPointF q = bezierAt(bez, u);
    const QPointF q1 = d.first[0] * (mt * mt) + d.first[1] * (2.0 * mt * u)
                     + d.first[2] * (u * u);
    const QPointF q2 = d.second[0] * mt + d.second[1] * u;
    const QPointF diff = q - p;

    const double denominator = dot(q1, q1) + dot(diff, q2);
    if (std::abs(denominator) < 1e-12)
        return u;
    return u - dot(diff, q1) / denominator;
}

// How far `p` really is from the curve, starting the search at `uGuess`.
//
// Measuring |Q(u_i) - p_i| at the parameter a sample was ASSIGNED -- what
// Schneider's published error does -- conflates two different mistakes: the
// curve being in the wrong place, and the sample being parameterised at the
// wrong point ALONG a curve that is otherwise perfect. The second is the
// larger by far on an arc (chord-length parameterisation of a quarter circle
// is off by a percent or so, which on a 16 mm arc is 150 µm of pure
// tangential slide) and it would have this fitter splitting a textbook
// four-cubic circle into dozens of pieces chasing an error that is not
// there. Projecting onto the curve first measures the distance that actually
// matters.
double distanceToCurve(const Cubic& bez, const Hodograph& d, const QPointF& p,
                       double uGuess)
{
    double u = std::clamp(uGuess, 0.0, 1.0);
    for (int step = 0; step < kProjectionSteps; ++step)
        u = std::clamp(refineParameter(bez, d, p, u), 0.0, 1.0);
    return lengthOf(bezierAt(bez, u) - p);
}

// How far `bez` strays from the polyline, measured at the sample VERTICES and
// at the EDGE MIDPOINTS between them. The midpoints are what stop a fit from
// inventing curvature: a least-squares cubic runs through the corners of a
// polygon exactly and bulges between them, and only a sample off the vertices
// can see that. They are scored after `slack`, because the chord of a
// genuinely flattened arc sits one flattening sagitta inside the curve and
// must not be read as the same mistake.
double fitError(const std::vector<QPointF>& pts, int first, int last,
                const Cubic& bez, const std::vector<double>& u, double slack)
{
    const Hodograph d(bez);
    double worst = 0.0;
    for (int i = first + 1; i < last; ++i)
        worst = std::max(worst, distanceToCurve(bez, d, pts[i],
                                                u[static_cast<std::size_t>(i - first)]));
    for (int i = first; i < last; ++i) {
        const QPointF chordMid = (pts[i] + pts[i + 1]) * 0.5;
        const double midU = (u[static_cast<std::size_t>(i - first)]
                             + u[static_cast<std::size_t>(i + 1 - first)]) * 0.5;
        worst = std::max(worst, distanceToCurve(bez, d, chordMid, midU) - slack);
    }
    return worst;
}

// Where to cut a range that would not fit: at its MIDDLE, by arc length.
//
// Schneider cuts at the worst-fitting sample instead, which is the right
// answer when the thing being fitted has a feature to find -- and the wrong
// one here, because the corners have already been cut out by the
// segmentation pass and what is left is smooth. On smooth data the
// worst-error point is wherever the failed fit happens to bulge, usually
// well off centre, so the recursion chips small pieces off one end and pays
// a node for each: a plain circle came out in 8 cubics that way and comes
// out in the textbook 4 by halving.
int bisectionIndex(int first, int last, const std::vector<double>& u)
{
    int split = first + 1;
    double best = 2.0;
    for (int i = first + 1; i < last; ++i) {
        const double distance = std::abs(u[static_cast<std::size_t>(i - first)] - 0.5);
        if (distance < best) {
            best = distance;
            split = i;
        }
    }
    return split;
}

// The tangent at a split point, pointing BACK along the curve -- the end
// tangent of the range to its left and (negated) the start tangent of the one
// to its right, which is what makes the two halves meet smoothly.
//
// Weighted by the two step lengths rather than averaged, because the samples
// either side are rarely the same distance away: Clipper2 lays a round join
// down as alternating long and short steps, and the plain midpoint chord of
// a 486 µm step and a 98 µm one points a whole degree off the real tangent
// -- which a fit downstream cannot recover from and pays for in extra
// splits. This is the standard second-order derivative on a non-uniform
// grid, h2^2*(p[c]-p[c-1]) + h1^2*(p[c+1]-p[c]), negated to point back.
QPointF backTangent(const QPointF& previous, const QPointF& current,
                    const QPointF& next)
{
    const QPointF back = previous - current;
    const QPointF forward = current - next;
    const double h1 = lengthOf(back);
    const double h2 = lengthOf(forward);
    if (h1 > 0.0 && h2 > 0.0) {
        const QPointF tangent = unitOf(back * (h2 * h2) + forward * (h1 * h1));
        if (!isNullVec(tangent))
            return tangent;
    }
    const QPointF fallback = unitOf(back + forward);
    return isNullVec(fallback) ? unitOf(back) : fallback;
}

QPointF centerTangent(const std::vector<QPointF>& pts, int center)
{
    return backTangent(pts[center - 1], pts[center], pts[center + 1]);
}

struct Emitted {
    Cubic bez;
    // True when this segment continues the previous one through a tangent the
    // fit ENFORCED -- i.e. the anchor between them is a smooth node, not a
    // corner that happens to look straight.
    bool smoothStart = false;
};

void emitStraight(std::vector<Emitted>& out, const QPointF& a, const QPointF& b,
                  bool smoothStart)
{
    const QPointF third = (b - a) / 3.0;
    out.push_back(Emitted{Cubic{a, a + third, b - third, b}, smoothStart});
}

void fitRecursive(const std::vector<QPointF>& pts, int first, int last,
                  const QPointF& tHat1, const QPointF& tHat2,
                  const FitParams& params, int depth, bool smoothStart,
                  std::vector<Emitted>& out)
{
    const double tol = params.toleranceMm;

    if (last - first == 1) {
        // Two points carry no shape of their own, so the only question is
        // whether the tangents inherited from the neighbouring ranges bow the
        // segment off its chord. Past the budget, the chord is the honest
        // answer. (Control-point distance bounds the curve's own deviation
        // from above, so this test is conservative.)
        const QPointF a = pts[first];
        const QPointF b = pts[last];
        const double arm = lengthOf(b - a) / 3.0;
        const Cubic bez{a, a + tHat1 * arm, b + tHat2 * arm, b};
        if (isStraightCubic(bez, tol))
            out.push_back(Emitted{bez, smoothStart});
        else
            emitStraight(out, a, b, smoothStart);
        return;
    }

    std::vector<double> u = chordParameters(pts, first, last);
    Cubic bez = generateBezier(pts, first, last, u, tHat1, tHat2);
    double error = fitError(pts, first, last, bez, u, params.chordSlackMm);

    // The control-arm solution depends on where the samples are assumed to
    // sit, so moving them onto the curve and re-solving is a real
    // improvement, not just bookkeeping. Only worth the passes when the fit
    // is in the same world as the budget, though: a range out by a hundred
    // times is not one cubic however it is parameterised, and iterating it
    // four times before splitting is the single most expensive thing this
    // file can do on a dense contour.
    for (int pass = 0;
         pass < kMaxIterations && error > tol && error < tol * kIterationBand; ++pass) {
        const Hodograph d(bez);
        for (int i = first + 1; i < last; ++i) {
            const std::size_t slot = static_cast<std::size_t>(i - first);
            const double refined = refineParameter(bez, d, pts[i], u[slot]);
            // Kept inside the range and strictly ordered: a
            // reparameterisation that crosses its neighbour is not a
            // parameterisation any more.
            const double ceiling = 1.0 - 1e-9;
            const double floorU = std::min(u[slot - 1] + 1e-9, ceiling);
            u[slot] = std::clamp(refined, floorU, ceiling);
        }
        bez = generateBezier(pts, first, last, u, tHat1, tHat2);
        error = fitError(pts, first, last, bez, u, params.chordSlackMm);
    }
    if (error <= tol) {
        out.push_back(Emitted{bez, smoothStart});
        return;
    }

    if (depth >= kMaxDepth) {
        // Out of stack budget: hand back the polyline itself rather than a
        // curve known to miss. Exact, just verbose.
        for (int i = first; i < last; ++i)
            emitStraight(out, pts[i], pts[i + 1], i > first ? false : smoothStart);
        return;
    }

    const int split = bisectionIndex(first, last, u);
    const QPointF center = centerTangent(pts, split);
    fitRecursive(pts, first, split, tHat1, center, params, depth + 1, smoothStart, out);
    fitRecursive(pts, split, last, negated(center), tHat2, params, depth + 1, true, out);
}

// The tangent at one END of a run, pointing INTO it: `step` is +1 at the
// start and -1 at the end.
//
// Taken over two samples, not one. The direction of the first chord is a
// whole half-step of the sampling away from the true tangent -- 1 degree on
// an arc stepped at 2 -- and a least-squares fit cannot recover from a
// tangent it is given, only shorten the arm: a quarter circle of 10 mm
// radius fitted off a single chord misses by 15 µm where the same fit off
// the one-sided second-order estimate below misses by under 1. Spelt for a
// non-uniform grid for the reason centerTangent gives: h2*(2*h1+h2)*d1 -
// h1^2*d2, which collapses to the familiar -3p0 + 4p1 - p2 on even steps.
//
// The guard keeps the cheap chord when the two disagree wildly, which is
// what a cusp or a noisy pair of samples looks like.
QPointF runEndTangent(const std::vector<QPointF>& run, int index, int step)
{
    const QPointF d1 = run[index + step] - run[index];
    const QPointF chord = unitOf(d1);
    const int third = index + 2 * step;
    if (third < 0 || third >= static_cast<int>(run.size()))
        return chord;
    const QPointF d2 = run[third] - run[index + step];
    const double h1 = lengthOf(d1);
    const double h2 = lengthOf(d2);
    if (!(h1 > 0.0) || !(h2 > 0.0))
        return chord;
    const QPointF refined = unitOf(d1 * (h2 * (2.0 * h1 + h2)) - d2 * (h1 * h1));
    if (isNullVec(refined) || dot(refined, chord) < 0.866)
        return chord;
    return refined;
}

// Fits one open run of points, whose end tangents are read from its own ends
// unless the caller supplies them (the seam of a corner-free closed contour).
void fitRun(const std::vector<QPointF>& run, const FitParams& params,
            bool smoothStart, std::vector<Emitted>& out,
            const QPointF* startTangent = nullptr, const QPointF* endTangent = nullptr)
{
    const int last = static_cast<int>(run.size()) - 1;
    if (last < 1)
        return;
    const QPointF tHat1 = startTangent ? *startTangent : runEndTangent(run, 0, 1);
    const QPointF tHat2 = endTangent ? *endTangent : runEndTangent(run, last, -1);
    fitRecursive(run, 0, last, tHat1, tHat2, params, 0, smoothStart, out);
}

} // namespace

void appendFittedContour(VectorPath& out, const std::vector<QPointF>& points,
                         bool closed, const FitParams& params)
{
    const std::vector<QPointF> pts = prepareContour(points, closed, params.mergeMm);
    const int n = static_cast<int>(pts.size());
    if (n < 2 || (closed && n < 3))
        return;

    const Segmentation seg = segmentContour(pts, closed, params);
    std::vector<Emitted> emitted;

    int firstBreak = -1;
    for (int i = 0; i < n && firstBreak < 0; ++i) {
        if (seg.breakAt[i])
            firstBreak = i;
    }

    if (closed && firstBreak < 0) {
        // No corner and no straight side anywhere: one cyclic fit, with the
        // seam's tangent taken across it so the start node is as smooth as
        // every other. This is the case that gives an offset circle back as
        // four cubics instead of a hundred and thirty line segments.
        std::vector<QPointF> run(pts.begin(), pts.end());
        run.push_back(pts.front());
        // Read ACROSS the seam, by the same weighted rule a split point uses
        // -- the two neighbours of the start vertex are no more evenly
        // spaced than anywhere else on the contour.
        const QPointF endTangent = backTangent(pts[n - 1], pts[0], pts[1]);
        const QPointF startTangent = negated(endTangent);
        fitRun(run, params, true, emitted, &startTangent, &endTangent);
    } else {
        const int start = closed ? firstBreak : 0;
        const int edges = closed ? n : n - 1;
        std::vector<QPointF> run{pts[start]};
        for (int k = 0; k < edges; ++k) {
            const int i = (start + k) % n;
            const int j = (i + 1) % n;
            if (seg.straight[i]) {
                fitRun(run, params, false, emitted);
                emitStraight(emitted, pts[i], pts[j], false);
                run.assign(1, pts[j]);
                continue;
            }
            run.push_back(pts[j]);
            if (seg.breakAt[j]) {
                fitRun(run, params, false, emitted);
                run.assign(1, pts[j]);
            }
        }
        fitRun(run, params, false, emitted);
    }

    if (emitted.empty())
        return;

    const auto typeOf = [](bool smooth) {
        return smooth ? PathNodeType::Smooth : PathNodeType::Corner;
    };
    const std::size_t count = emitted.size();
    // The anchor a closed contour starts on is also the one it ends on, so it
    // is smooth exactly when the first segment continues the last.
    const PathNodeType seamType = typeOf(closed && emitted.front().smoothStart);

    PathCommand move;
    move.type = PathCommandType::MoveTo;
    move.p1 = emitted.front().bez[0];
    out.commands.push_back(move);
    out.nodeTypes.push_back(seamType);

    for (std::size_t k = 0; k < count; ++k) {
        const Cubic& bez = emitted[k].bez;
        const bool isLast = k + 1 == count;
        const PathNodeType type = isLast ? seamType : typeOf(emitted[k + 1].smoothStart);

        if (isStraightCubic(bez, params.mergeMm)) {
            // A straight last segment of a closed contour IS the ClosePath.
            if (isLast && closed)
                break;
            PathCommand line;
            line.type = PathCommandType::LineTo;
            line.p1 = bez[3];
            out.commands.push_back(line);
            out.nodeTypes.push_back(type);
            continue;
        }
        PathCommand cubic;
        cubic.type = PathCommandType::CubicTo;
        cubic.p1 = bez[1];
        cubic.p2 = bez[2];
        cubic.p3 = bez[3];
        out.commands.push_back(cubic);
        out.nodeTypes.push_back(type);
    }

    if (closed) {
        PathCommand close;
        close.type = PathCommandType::ClosePath;
        out.commands.push_back(close);
        out.nodeTypes.push_back(PathNodeType::Corner);
        out.closed = true;
    }
}

VectorPath fitPolylinePath(const QPainterPath& polyline, const FitParams& params)
{
    VectorPath out;
    out.fillRule = polyline.fillRule();
    out.closed = false;

    for (const QPolygonF& contour : polyline.toSubpathPolygons()) {
        if (contour.size() < 2)
            continue;
        const std::vector<QPointF> points(contour.begin(), contour.end());
        // Qt has no close flag on a subpath polygon: a closed contour is one
        // whose last point returns to its first, the convention pathops reads
        // everywhere else.
        const bool closed = points.size() > 2
            && lengthOf(points.front() - points.back()) <= params.mergeMm;
        appendFittedContour(out, points, closed, params);
    }
    return out;
}

} // namespace curvefit
