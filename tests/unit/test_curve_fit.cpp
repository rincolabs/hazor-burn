#define BOOST_TEST_MODULE curve_fit
#include <boost/test/included/unit_test.hpp>

#include "shape/CurveFit.hpp"

#include <QPointF>
#include <QRectF>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

// curvefit -- the return trip from a flattened geometry result: a polyline in,
// lines and Béziers out.
//
// The operation that needs it is Offset Shapes. Clipper2 answers in vertices,
// so offsetting a 10 mm circle comes back as a ring of ~130 of them where the
// artwork had four cubics -- heavy to draw, heavy to hit-test, and with no
// handle left to drag. These cases pin the three things that makes the fit
// safe to run on a cut part's outline:
//
//   * it reproduces the SHAPE (a_circle_is_refitted_within_the_tolerance),
//   * it does not round a CORNER or bend a STRAIGHT side
//     (a_rectangle_keeps_its_corners, a_rounded_rectangle_keeps_its_flat_sides),
//   * it does not invent CURVATURE the source never had
//     (a_coarse_polygon_is_not_rounded_into_a_circle) -- the failure mode
//     Schneider's algorithm has on its own, because its error is measured at
//     the input vertices and a smooth curve runs through every corner of a
//     polygon exactly while bulging between them.
//
// Everything is authored in millimetres, the units pathops hands the fitter.

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<QPointF> circlePoints(const QPointF& center, double radius, int count)
{
    std::vector<QPointF> pts;
    pts.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        const double a = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(count);
        pts.push_back(center + QPointF(radius * std::cos(a), radius * std::sin(a)));
    }
    return pts;
}

// Quarter arc from `from` to `to` about `center`, sampled every ~2 degrees --
// what flattening a corner join produces. The start point is skipped so runs
// can be concatenated.
void appendQuarter(std::vector<QPointF>& out, const QPointF& center, double radius,
                   double startDeg, double endDeg)
{
    constexpr int kSteps = 45;
    for (int i = 1; i <= kSteps; ++i) {
        const double a = (startDeg + (endDeg - startDeg) * i / kSteps) * kPi / 180.0;
        out.push_back(center + QPointF(radius * std::cos(a), radius * std::sin(a)));
    }
}

double distanceToSegment(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const QPointF ab = b - a;
    const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
    if (len2 <= 0.0)
        return std::hypot(p.x() - a.x(), p.y() - a.y());
    double t = ((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / len2;
    t = std::clamp(t, 0.0, 1.0);
    const QPointF proj = a + ab * t;
    return std::hypot(p.x() - proj.x(), p.y() - proj.y());
}

double distanceToPolyline(const QPointF& p, const std::vector<QPointF>& poly, bool closed)
{
    double best = std::numeric_limits<double>::max();
    const std::size_t n = poly.size();
    for (std::size_t i = 0; i + 1 < n; ++i)
        best = std::min(best, distanceToSegment(p, poly[i], poly[i + 1]));
    if (closed && n > 1)
        best = std::min(best, distanceToSegment(p, poly[n - 1], poly[0]));
    return best;
}

QPointF cubicAt(const QPointF& p0, const QPointF& p1, const QPointF& p2,
                const QPointF& p3, double t)
{
    const double mt = 1.0 - t;
    return p0 * (mt * mt * mt) + p1 * (3.0 * mt * mt * t)
         + p2 * (3.0 * mt * t * t) + p3 * (t * t * t);
}

// The fitted path walked back out as a dense polyline, so a deviation can be
// measured against the source without trusting the fitter's own numbers.
std::vector<QPointF> sampled(const VectorPath& path, int perSegment = 48)
{
    std::vector<QPointF> out;
    QPointF current;
    QPointF start;
    for (const PathCommand& cmd : path.commands) {
        switch (cmd.type) {
        case PathCommandType::MoveTo:
            current = cmd.p1;
            start = cmd.p1;
            out.push_back(current);
            break;
        case PathCommandType::LineTo:
            out.push_back(cmd.p1);
            current = cmd.p1;
            break;
        case PathCommandType::CubicTo:
            for (int i = 1; i <= perSegment; ++i)
                out.push_back(cubicAt(current, cmd.p1, cmd.p2, cmd.p3,
                                      static_cast<double>(i) / perSegment));
            current = cmd.p3;
            break;
        case PathCommandType::QuadTo:
            out.push_back(cmd.p2);
            current = cmd.p2;
            break;
        case PathCommandType::ClosePath:
            out.push_back(start);
            current = start;
            break;
        }
    }
    return out;
}

// Symmetric worst-case distance between the fit and the polyline it replaces:
// neither may wander off the other.
double deviationMm(const VectorPath& fitted, const std::vector<QPointF>& source, bool closed)
{
    const std::vector<QPointF> curve = sampled(fitted);
    double worst = 0.0;
    for (const QPointF& p : curve)
        worst = std::max(worst, distanceToPolyline(p, source, closed));
    for (const QPointF& p : source)
        worst = std::max(worst, distanceToPolyline(p, curve, false));
    return worst;
}

int countOf(const VectorPath& path, PathCommandType type)
{
    int count = 0;
    for (const PathCommand& cmd : path.commands) {
        if (cmd.type == type) ++count;
    }
    return count;
}

VectorPath fitted(const std::vector<QPointF>& points, bool closed,
                  const curvefit::FitParams& params = {})
{
    VectorPath out;
    curvefit::appendFittedContour(out, points, closed, params);
    return out;
}

} // namespace

BOOST_AUTO_TEST_CASE(a_circle_is_refitted_within_the_tolerance)
{
    // 180 vertices is what flattening a 10 mm circle at a 5 µm tolerance
    // costs -- the input Offset Shapes actually hands over.
    const std::vector<QPointF> circle = circlePoints(QPointF(50.0, 50.0), 10.0, 180);
    const VectorPath path = fitted(circle, true);

    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::LineTo), 0);
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::ClosePath), 1);
    // Four cubics is the textbook circle, and four is what halving a
    // contour that will not fit converges on. The bound is a little loose
    // so an honest change of tolerance does not fail here, but not loose
    // enough to hide the regression it guards: splitting at the
    // worst-fitting sample instead doubles this.
    const int cubics = countOf(path, PathCommandType::CubicTo);
    BOOST_CHECK_GE(cubics, 3);
    BOOST_CHECK_LE(cubics, 6);
    BOOST_CHECK_LT(deviationMm(path, circle, true), 0.01);
}

BOOST_AUTO_TEST_CASE(every_node_of_a_refitted_circle_is_smooth)
{
    const std::vector<QPointF> circle = circlePoints(QPointF(0.0, 0.0), 25.0, 240);
    const VectorPath path = fitted(circle, true);

    BOOST_REQUIRE_EQUAL(path.commands.size(), path.nodeTypes.size());
    // Including the seam: a contour with no corner is fitted as one cycle, so
    // the node it starts on is no different from any other. A Corner there is
    // the classic refit artefact -- a visible crease at 3 o'clock.
    for (std::size_t i = 0; i < path.commands.size(); ++i) {
        if (path.commands[i].type == PathCommandType::ClosePath) continue;
        BOOST_CHECK((path.nodeTypes[i] == PathNodeType::Smooth));
    }
}

BOOST_AUTO_TEST_CASE(a_rectangle_keeps_its_corners)
{
    const std::vector<QPointF> rect = {QPointF(10.0, 10.0), QPointF(50.0, 10.0),
                                       QPointF(50.0, 30.0), QPointF(10.0, 30.0)};
    const VectorPath path = fitted(rect, true);

    // MoveTo + three LineTo + ClosePath: the fourth side IS the close.
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::CubicTo), 0);
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::LineTo), 3);
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::ClosePath), 1);
    BOOST_CHECK_LT(deviationMm(path, rect, true), 1e-9);
}

BOOST_AUTO_TEST_CASE(a_rounded_rectangle_keeps_its_flat_sides)
{
    // The shape an offset of a rectangle with round joins comes back as:
    // four straight sides and four densely sampled quarter arcs.
    const double r = 4.0;
    const QRectF box(10.0, 10.0, 60.0, 40.0);
    std::vector<QPointF> contour;
    contour.push_back(QPointF(box.left() + r, box.top()));
    contour.push_back(QPointF(box.right() - r, box.top()));
    appendQuarter(contour, QPointF(box.right() - r, box.top() + r), r, -90.0, 0.0);
    contour.push_back(QPointF(box.right(), box.bottom() - r));
    appendQuarter(contour, QPointF(box.right() - r, box.bottom() - r), r, 0.0, 90.0);
    contour.push_back(QPointF(box.left() + r, box.bottom()));
    appendQuarter(contour, QPointF(box.left() + r, box.bottom() - r), r, 90.0, 180.0);
    contour.push_back(QPointF(box.left(), box.top() + r));
    appendQuarter(contour, QPointF(box.left() + r, box.top() + r), r, 180.0, 270.0);

    const VectorPath path = fitted(contour, true);

    // Each flat side survives as ONE segment, and each arc as a cubic or
    // two -- not as 45 line segments. (Four LineTo, not three: the contour
    // ends on an arc, so the ClosePath absorbs no side.)
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::LineTo), 4);
    BOOST_CHECK_GE(countOf(path, PathCommandType::CubicTo), 4);
    BOOST_CHECK_LE(countOf(path, PathCommandType::CubicTo), 12);
    BOOST_CHECK_LT(deviationMm(path, contour, true), 0.01);
}

BOOST_AUTO_TEST_CASE(a_coarse_polygon_is_not_rounded_into_a_circle)
{
    // A regular 20-gon turns 18 degrees per vertex -- under any corner
    // threshold, and perfectly uniform, so nothing in the neighbourhood says
    // "corner". A least-squares fit scored at the vertices alone passes
    // through all twenty and bulges a quarter of a millimetre between them.
    const std::vector<QPointF> polygon = circlePoints(QPointF(0.0, 0.0), 20.0, 20);
    const VectorPath path = fitted(polygon, true);

    BOOST_CHECK_LT(deviationMm(path, polygon, true), 0.02);
    // ...and it stays a polygon: twenty sides, not a handful of arcs.
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::CubicTo), 0);
    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::LineTo), 19);
}

BOOST_AUTO_TEST_CASE(an_open_contour_stays_open_and_keeps_its_ends)
{
    std::vector<QPointF> wave;
    for (int i = 0; i <= 200; ++i) {
        const double x = i * 0.25;
        wave.push_back(QPointF(x, 20.0 + 8.0 * std::sin(x * kPi / 25.0)));
    }
    const VectorPath path = fitted(wave, false);

    BOOST_CHECK_EQUAL(countOf(path, PathCommandType::ClosePath), 0);
    BOOST_REQUIRE(!path.commands.empty());
    BOOST_CHECK((path.commands.front().type == PathCommandType::MoveTo));
    BOOST_CHECK_SMALL(std::hypot(path.commands.front().p1.x() - wave.front().x(),
                                 path.commands.front().p1.y() - wave.front().y()), 1e-9);
    const PathCommand& last = path.commands.back();
    const QPointF endpoint = last.type == PathCommandType::CubicTo ? last.p3 : last.p1;
    BOOST_CHECK_SMALL(std::hypot(endpoint.x() - wave.back().x(),
                                 endpoint.y() - wave.back().y()), 1e-9);
    BOOST_CHECK_LT(deviationMm(path, wave, false), 0.01);
    // Four sine periods in ~25 nodes rather than 200.
    BOOST_CHECK_LT(path.commands.size(), 30u);
}

BOOST_AUTO_TEST_CASE(a_sharp_corner_survives_as_a_corner)
{
    // Two arcs meeting at a right angle -- an offset's mitred join. The
    // corner must come back as an anchor ON the corner, not as a curve
    // cutting it off.
    std::vector<QPointF> contour;
    for (int i = 0; i <= 60; ++i)
        contour.push_back(QPointF(10.0 + i * 0.5, 10.0 + 0.0001 * i * i));
    const QPointF corner = contour.back();
    for (int i = 1; i <= 60; ++i)
        contour.push_back(QPointF(corner.x() - 0.0001 * i * i, corner.y() + i * 0.5));

    const VectorPath path = fitted(contour, false);

    double closest = std::numeric_limits<double>::max();
    bool isCornerNode = false;
    for (std::size_t i = 0; i < path.commands.size(); ++i) {
        const PathCommand& cmd = path.commands[i];
        if (cmd.type == PathCommandType::ClosePath) continue;
        const QPointF anchor = cmd.type == PathCommandType::CubicTo ? cmd.p3 : cmd.p1;
        const double d = std::hypot(anchor.x() - corner.x(), anchor.y() - corner.y());
        if (d < closest) {
            closest = d;
            isCornerNode = i < path.nodeTypes.size()
                && path.nodeTypes[i] == PathNodeType::Corner;
        }
    }
    BOOST_CHECK_SMALL(closest, 1e-9);
    BOOST_CHECK(isCornerNode);
}

BOOST_AUTO_TEST_CASE(degenerate_contours_append_nothing)
{
    BOOST_CHECK(fitted({}, true).commands.empty());
    BOOST_CHECK(fitted({QPointF(1.0, 1.0)}, true).commands.empty());
    // Three copies of one point are one point, and a closed contour needs
    // three distinct ones to bound anything.
    BOOST_CHECK(fitted({QPointF(1.0, 1.0), QPointF(1.0, 1.0), QPointF(1.0, 1.0)}, true)
                    .commands.empty());
    // Two distinct points are a segment, open or not.
    const VectorPath line = fitted({QPointF(0.0, 0.0), QPointF(10.0, 0.0)}, false);
    BOOST_CHECK_EQUAL(countOf(line, PathCommandType::LineTo), 1);
    BOOST_CHECK_EQUAL(countOf(line, PathCommandType::CubicTo), 0);
}

BOOST_AUTO_TEST_CASE(a_single_rounded_corner_keeps_adjacent_straight_sides_straight)
{
    // A rectangle [35..70] x [10..70] with ONE rounded top-right corner (r = 30,
    // center (40, 40)):
    //   top:    (35, 10) -> (40, 10)  5 mm, meets 60 mm left side at 90 deg
    //   arc:    (40, 10) -> (70, 40)  r = 30 quarter-arc, tangent at both ends
    //   right:  (70, 40) -> (70, 70)  30 mm, meets 35 mm bottom side at 90 deg
    //   bottom: (70, 70) -> (35, 70)  35 mm
    //   left:   (35, 70) -> (35, 10)  60 mm
    // Both straight sides touching the arc also touch a longer straight side
    // across a 90-degree corner, so neither passes `len >= 3 * max(prev, next)`
    // unless corners bound the neighbour comparison.
    std::vector<QPointF> contour;
    contour.push_back(QPointF(35.0, 10.0));
    contour.push_back(QPointF(40.0, 10.0));
    appendQuarter(contour, QPointF(40.0, 40.0), 30.0, -90.0, 0.0);
    contour.push_back(QPointF(70.0, 70.0));
    contour.push_back(QPointF(35.0, 70.0));

    const VectorPath path = fitted(contour, true);

    // Every point on the 5 mm top edge (35 <= x <= 39.9, y < 15) and the 30 mm
    // right edge (x > 65, 40.1 <= y <= 70) must stay dead straight, not bowed
    // into a cubic shared with the arc.
    double maxTopErr = 0.0;
    double maxRightErr = 0.0;
    for (const QPointF& p : sampled(path)) {
        if (p.x() >= 35.0 && p.x() <= 39.9 && p.y() < 15.0)
            maxTopErr = std::max(maxTopErr, std::abs(p.y() - 10.0));
        if (p.x() > 65.0 && p.y() >= 40.1 && p.y() <= 70.0)
            maxRightErr = std::max(maxRightErr, std::abs(p.x() - 70.0));
    }
    BOOST_CHECK_SMALL(maxTopErr, 1e-6);
    BOOST_CHECK_SMALL(maxRightErr, 1e-6);
    // Four straight sides (ClosePath absorbs at most one -> >= 3 LineTo), and
    // the isolated quarter-arc fits cleanly in a cubic or two.
    BOOST_CHECK_GE(countOf(path, PathCommandType::LineTo), 3);
    BOOST_CHECK_GE(countOf(path, PathCommandType::CubicTo), 1);
    BOOST_CHECK_LE(countOf(path, PathCommandType::CubicTo), 2);
    // Midpoints of chords on an r = 30 arc are budgeted at toleranceMm + chordSlackMm (15 µm).
    BOOST_CHECK_LT(deviationMm(path, contour, true), 0.015);
}
