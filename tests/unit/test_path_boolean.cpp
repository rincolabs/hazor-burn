#define BOOST_TEST_MODULE path_boolean
#include <boost/test/included/unit_test.hpp>

#include "shape/PathOps.hpp"

#include <QPointF>
#include <QRectF>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <vector>

// pathops::boolean / divide / cutPath -- what the area operations hand back
// to the DOCUMENT, as opposed to whether they resolved the right area.
//
// Qt's clipper resolves polygons, so every one of these leaves Bézier space
// on the way in and has to be given curves back on the way out
// (shape/CurveFit.hpp). That round trip is what these cases pin, because it
// is the half that decides whether the result is an object a user can edit:
//
//   * a curved operand comes back CURVED, in a handful of nodes rather than
//     the hundred-odd vertices the clipper answered in;
//   * a straight edge comes back STRAIGHT, to the micron, including the
//     corners where two rectangles met;
//   * the points the operation itself CHOSE -- a crossing, the end of a cut
//     arc -- are still where it put them.
//
// Everything is authored in DOCUMENT MILLIMETRES and asserted in them: each
// operand's localToNdc is the clip space's own mmToNdc, so `localToNdc *
// ndcToMm` is the identity and the numbers below are real measurements.

namespace {

constexpr double kPi = 3.14159265358979323846;

// 1000 x 1000 px at 254 dpi -- exactly 100 x 100 mm.
const pathops::ClipSpace& space()
{
    static const pathops::ClipSpace s(QSize(1000, 1000), 254.0);
    return s;
}

pathops::Operand operandOf(const VectorPath& mmPath)
{
    pathops::Operand operand;
    operand.path = mmPath;
    operand.localToNdc = space().mmToNdc();
    return operand;
}

VectorPath rectPath(const QRectF& r)
{
    VectorPath path;
    const auto add = [&](PathCommandType type, const QPointF& p) {
        PathCommand cmd;
        cmd.type = type;
        cmd.p1 = p;
        path.commands.push_back(cmd);
    };
    add(PathCommandType::MoveTo, r.topLeft());
    add(PathCommandType::LineTo, r.topRight());
    add(PathCommandType::LineTo, r.bottomRight());
    add(PathCommandType::LineTo, r.bottomLeft());
    PathCommand close;
    close.type = PathCommandType::ClosePath;
    path.commands.push_back(close);
    path.closed = true;
    return path;
}

// Four cubics, exactly as ShapePresetFactory::createEllipse emits them.
VectorPath circlePath(const QPointF& center, double radius)
{
    constexpr double kKappa = 0.5522847498307936;
    const double o = radius * kKappa;
    const QPointF top(center.x(), center.y() - radius);
    const QPointF right(center.x() + radius, center.y());
    const QPointF bottom(center.x(), center.y() + radius);
    const QPointF left(center.x() - radius, center.y());

    const auto cubic = [](const QPointF& c1, const QPointF& c2, const QPointF& end) {
        PathCommand cmd;
        cmd.type = PathCommandType::CubicTo;
        cmd.p1 = c1;
        cmd.p2 = c2;
        cmd.p3 = end;
        return cmd;
    };

    VectorPath path;
    PathCommand move;
    move.type = PathCommandType::MoveTo;
    move.p1 = top;
    path.commands.push_back(move);
    path.commands.push_back(cubic(top + QPointF(o, 0.0), right - QPointF(0.0, o), right));
    path.commands.push_back(cubic(right + QPointF(0.0, o), bottom + QPointF(o, 0.0), bottom));
    path.commands.push_back(cubic(bottom - QPointF(o, 0.0), left + QPointF(0.0, o), left));
    path.commands.push_back(cubic(left - QPointF(0.0, o), top - QPointF(o, 0.0), top));
    PathCommand close;
    close.type = PathCommandType::ClosePath;
    path.commands.push_back(close);
    path.closed = true;
    return path;
}

VectorPath linePath(const QPointF& from, const QPointF& to)
{
    VectorPath path;
    PathCommand move;
    move.type = PathCommandType::MoveTo;
    move.p1 = from;
    path.commands.push_back(move);
    PathCommand line;
    line.type = PathCommandType::LineTo;
    line.p1 = to;
    path.commands.push_back(line);
    path.closed = false;
    return path;
}

VectorPath inMm(const VectorPath& ndcPath)
{
    return pathops::transformed(ndcPath, space().ndcToMm());
}

QRectF boundsMm(const VectorPath& ndcPath)
{
    return pathops::toPainterPath(inMm(ndcPath)).boundingRect();
}

int countOf(const VectorPath& path, PathCommandType type)
{
    int count = 0;
    for (const PathCommand& cmd : path.commands) {
        if (cmd.type == type) ++count;
    }
    return count;
}

QPointF anchorOf(const PathCommand& cmd)
{
    return cmd.type == PathCommandType::CubicTo ? cmd.p3
         : cmd.type == PathCommandType::QuadTo  ? cmd.p2
                                                : cmd.p1;
}

std::vector<QPointF> anchorsMm(const VectorPath& ndcPath)
{
    std::vector<QPointF> out;
    for (const PathCommand& cmd : inMm(ndcPath).commands) {
        if (cmd.type == PathCommandType::ClosePath) continue;
        out.push_back(anchorOf(cmd));
    }
    return out;
}

// The path sampled at a fixed fine step. Deliberately not
// QPainterPath::toSubpathPolygons(): Qt flattens a Bézier to within 0.5 of
// the path's own units -- half a millimetre here -- which is far too coarse
// to measure a curved result against.
std::vector<std::vector<QPointF>> sampledContoursMm(const VectorPath& ndcPath)
{
    std::vector<std::vector<QPointF>> contours;
    std::vector<QPointF> current;
    QPointF at;
    for (const PathCommand& cmd : inMm(ndcPath).commands) {
        switch (cmd.type) {
        case PathCommandType::MoveTo:
            if (current.size() > 2) contours.push_back(current);
            current.clear();
            current.push_back(cmd.p1);
            at = cmd.p1;
            break;
        case PathCommandType::LineTo:
        case PathCommandType::QuadTo:
            current.push_back(anchorOf(cmd));
            at = anchorOf(cmd);
            break;
        case PathCommandType::CubicTo: {
            constexpr int kSteps = 64;
            for (int i = 1; i <= kSteps; ++i) {
                const double t = static_cast<double>(i) / kSteps;
                const double mt = 1.0 - t;
                current.push_back(at * (mt * mt * mt) + cmd.p1 * (3.0 * mt * mt * t)
                                  + cmd.p2 * (3.0 * mt * t * t) + cmd.p3 * (t * t * t));
            }
            at = cmd.p3;
            break;
        }
        case PathCommandType::ClosePath:
            break;
        }
    }
    if (current.size() > 2) contours.push_back(current);
    return contours;
}

double areaMm2(const VectorPath& ndcPath)
{
    double acc = 0.0;
    for (const std::vector<QPointF>& poly : sampledContoursMm(ndcPath)) {
        double sum = 0.0;
        const std::size_t n = poly.size();
        for (std::size_t i = 0; i < n; ++i) {
            const QPointF& a = poly[i];
            const QPointF& b = poly[(i + 1) % n];
            sum += a.x() * b.y() - b.x() * a.y();
        }
        acc += std::abs(sum * 0.5);
    }
    return acc;
}

bool rectCloseTo(const QRectF& got, const QRectF& want, double tolMm = 0.05)
{
    return std::abs(got.left() - want.left()) <= tolMm
        && std::abs(got.top() - want.top()) <= tolMm
        && std::abs(got.right() - want.right()) <= tolMm
        && std::abs(got.bottom() - want.bottom()) <= tolMm;
}

double distanceMm(const QPointF& a, const QPointF& b)
{
    return std::hypot(a.x() - b.x(), a.y() - b.y());
}

// How far the closest anchor is from `target` -- how a test asks "did the
// operation's own vertex survive the refit".
double closestAnchorMm(const VectorPath& ndcPath, const QPointF& target)
{
    double best = std::numeric_limits<double>::max();
    for (const QPointF& anchor : anchorsMm(ndcPath))
        best = std::min(best, distanceMm(anchor, target));
    return best;
}

} // namespace

// Two overlapping rectangles have no curve anywhere in them, and the refit
// has to leave them alone: the union is an L of eight corners, and every one
// of them lands on the millimetre it was drawn on. The vertices Qt's clipper
// leaves in the MIDDLE of a straight edge (where the other rectangle's side
// crossed it) are gone, which is the collinear merge doing its old job.
BOOST_AUTO_TEST_CASE(a_union_of_rectangles_keeps_its_corners_and_nothing_else)
{
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Union,
        {operandOf(rectPath(QRectF(10.0, 10.0, 30.0, 20.0))),
         operandOf(rectPath(QRectF(30.0, 20.0, 30.0, 20.0)))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    BOOST_CHECK_EQUAL(countOf(out, PathCommandType::CubicTo), 0);
    BOOST_CHECK_EQUAL(countOf(out, PathCommandType::ClosePath), 1);
    // Eight corners: a MoveTo, seven LineTo, and the eighth side IS the close.
    const std::vector<QPointF> anchors = anchorsMm(out);
    BOOST_REQUIRE_EQUAL(anchors.size(), 8u);

    const std::vector<QPointF> expected = {
        {10.0, 10.0}, {40.0, 10.0}, {40.0, 20.0}, {60.0, 20.0},
        {60.0, 40.0}, {30.0, 40.0}, {30.0, 30.0}, {10.0, 30.0},
    };
    for (const QPointF& corner : expected)
        BOOST_CHECK_SMALL(closestAnchorMm(out, corner), 1e-6);
}

// The case the refit exists for. Two 12 mm circles, 16 mm apart: Qt answers
// in ~230 vertices, and what the document keeps is a handful of cubics.
BOOST_AUTO_TEST_CASE(a_union_of_circles_comes_back_as_curves)
{
    const QPointF leftCenter(40.0, 50.0);
    const QPointF rightCenter(56.0, 50.0);
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Union,
        {operandOf(circlePath(leftCenter, 12.0)),
         operandOf(circlePath(rightCenter, 12.0))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    BOOST_CHECK_GT(countOf(out, PathCommandType::CubicTo), 0);
    BOOST_CHECK_EQUAL(countOf(out, PathCommandType::LineTo), 0);
    BOOST_CHECK_LE(out.commands.size(), 20u);
    BOOST_CHECK_EQUAL(out.commands.size(), out.nodeTypes.size());
    // Smooth where the fit carried a tangent through, which is most of a
    // contour made of two arcs.
    BOOST_CHECK_GT(std::count(out.nodeTypes.begin(), out.nodeTypes.end(),
                              PathNodeType::Smooth), 0);

    BOOST_CHECK(rectCloseTo(boundsMm(out), QRectF(28.0, 38.0, 40.0, 24.0), 0.02));
    // Every anchor is still ON one of the two circles.
    for (const QPointF& anchor : anchorsMm(out)) {
        const double onLeft = std::abs(distanceMm(anchor, leftCenter) - 12.0);
        const double onRight = std::abs(distanceMm(anchor, rightCenter) - 12.0);
        BOOST_CHECK_SMALL(std::min(onLeft, onRight), 0.02);
    }
}

// A curve and a straight edge in one result: the arc is refitted, the cut
// edge stays dead straight, and the two places they meet stay corners.
BOOST_AUTO_TEST_CASE(a_difference_keeps_the_cut_edge_straight)
{
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Difference,
        {operandOf(circlePath(QPointF(50.0, 50.0), 15.0)),
         operandOf(rectPath(QRectF(50.0, 30.0, 30.0, 40.0)))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    // The left half-disc: arcs, and a diameter that is one straight run.
    BOOST_CHECK_GT(countOf(out, PathCommandType::CubicTo), 0);
    BOOST_CHECK_LE(out.commands.size(), 10u);
    BOOST_CHECK(rectCloseTo(boundsMm(out), QRectF(35.0, 35.0, 15.0, 30.0), 0.02));
    BOOST_CHECK_SMALL(closestAnchorMm(out, QPointF(50.0, 35.0)), 0.01);
    BOOST_CHECK_SMALL(closestAnchorMm(out, QPointF(50.0, 65.0)), 0.01);

    // Nothing bulges past the knife: the straight edge is straight, whether
    // it was written as a LineTo or absorbed into the ClosePath.
    for (const std::vector<QPointF>& contour : sampledContoursMm(out)) {
        for (const QPointF& p : contour)
            BOOST_CHECK_LE(p.x(), 50.0 + 0.01);
    }
    // Half of pi r^2.
    BOOST_CHECK_CLOSE(areaMm2(out), 0.5 * kPi * 15.0 * 15.0, 0.5);
}

// Division hands back one object per region, and each one is refitted on its
// own -- the halves of a cut disc are curves, not fans of vertices.
BOOST_AUTO_TEST_CASE(division_returns_curved_pieces)
{
    const std::vector<VectorPath> pieces = pathops::divide(
        operandOf(circlePath(QPointF(50.0, 50.0), 15.0)),
        {operandOf(rectPath(QRectF(50.0, 20.0, 40.0, 60.0)))},
        space(), pathops::Tolerance());

    BOOST_REQUIRE_EQUAL(pieces.size(), 2u);
    double total = 0.0;
    for (const VectorPath& piece : pieces) {
        BOOST_CHECK_GT(countOf(piece, PathCommandType::CubicTo), 0);
        BOOST_CHECK_LE(piece.commands.size(), 10u);
        BOOST_CHECK(pathops::allSubpathsClosed(piece));
        total += areaMm2(piece);
    }
    BOOST_CHECK_CLOSE(total, kPi * 15.0 * 15.0, 0.5);
}

// Cut Path's results are OPEN, and where they open is the whole point: the
// two ends are the crossings the cut found, and a fit never runs through the
// end of a contour, so they survive exactly.
BOOST_AUTO_TEST_CASE(cut_path_keeps_its_cut_ends)
{
    const std::vector<VectorPath> pieces = pathops::cutPath(
        operandOf(circlePath(QPointF(50.0, 50.0), 15.0)),
        {operandOf(linePath(QPointF(20.0, 50.0), QPointF(80.0, 50.0)))},
        space(), pathops::Tolerance());

    BOOST_REQUIRE_EQUAL(pieces.size(), 2u);
    for (const VectorPath& piece : pieces) {
        BOOST_CHECK(!piece.closed);
        BOOST_CHECK_EQUAL(countOf(piece, PathCommandType::ClosePath), 0);
        BOOST_CHECK_GT(countOf(piece, PathCommandType::CubicTo), 0);
        BOOST_CHECK_LE(piece.commands.size(), 8u);

        const std::vector<QPointF> anchors = anchorsMm(piece);
        BOOST_REQUIRE(anchors.size() >= 2);
        const QPointF first = anchors.front();
        const QPointF last = anchors.back();
        const double toLeft = std::min(distanceMm(first, QPointF(35.0, 50.0)),
                                       distanceMm(last, QPointF(35.0, 50.0)));
        const double toRight = std::min(distanceMm(first, QPointF(65.0, 50.0)),
                                        distanceMm(last, QPointF(65.0, 50.0)));
        BOOST_CHECK_SMALL(toLeft, 0.001);
        BOOST_CHECK_SMALL(toRight, 0.001);
    }
}

// The escape hatch, and the measurement of what it buys: with fitMm at zero
// the same union comes back as the clipper's own polyline.
BOOST_AUTO_TEST_CASE(refitting_can_be_switched_off)
{
    const std::vector<pathops::Operand> circles = {
        operandOf(circlePath(QPointF(40.0, 50.0), 12.0)),
        operandOf(circlePath(QPointF(56.0, 50.0), 12.0)),
    };

    pathops::Tolerance raw;
    raw.fitMm = 0.0;
    VectorPath polyline;
    BOOST_REQUIRE(pathops::boolean(pathops::BooleanOp::Union, circles, space(),
                                   raw, polyline));
    BOOST_CHECK_EQUAL(countOf(polyline, PathCommandType::CubicTo), 0);
    BOOST_CHECK_GT(polyline.commands.size(), 100u);

    VectorPath fitted;
    BOOST_REQUIRE(pathops::boolean(pathops::BooleanOp::Union, circles, space(),
                                   pathops::Tolerance(), fitted));
    BOOST_CHECK_LT(fitted.commands.size() * 10, polyline.commands.size());
    // ...and the two are the same shape, which is the only reason the first
    // is worth giving up.
    BOOST_CHECK(rectCloseTo(boundsMm(fitted), boundsMm(polyline), 0.02));
    BOOST_CHECK_CLOSE(areaMm2(fitted), areaMm2(polyline), 0.1);
}

BOOST_AUTO_TEST_CASE(difference_with_concentric_hole_stays_hollow)
{
    const QPointF center(50.0, 50.0);
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Difference,
        {operandOf(circlePath(center, 20.0)),
         operandOf(circlePath(center, 10.0))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    BOOST_CHECK(out.fillRule == Qt::OddEvenFill);
    BOOST_CHECK_EQUAL(pathops::subpaths(out).size(), 2u);
    BOOST_CHECK_GT(countOf(out, PathCommandType::CubicTo), 0);
    BOOST_CHECK_LE(out.commands.size(), 20u);

    const QPainterPath painter = pathops::toPainterPath(inMm(out));
    // Ring material at radius 15 is filled; centre hole at radius 0 is hollow.
    BOOST_CHECK(painter.contains(QPointF(65.0, 50.0)));
    BOOST_CHECK(!painter.contains(center));

    // Downstream consumers that read VectorPath::fillRule (e.g. offsetShapes,
    // which resolves operands under their own fill rule before offsetting)
    // must also preserve the hole instead of sealing it into a solid disc.
    pathops::Operand donut;
    donut.path = out;
    donut.localToNdc = QTransform();
    pathops::OffsetParams params;
    params.distanceMm = 2.0;
    params.side = pathops::OffsetSide::Outward;
    const pathops::OffsetResult offset = pathops::offsetShapes(
        {donut}, space(), pathops::Tolerance(), params);
    BOOST_REQUIRE_EQUAL(offset.outward.size(), 1u);
    BOOST_CHECK_EQUAL(pathops::subpaths(offset.outward.front()).size(), 2u);
    BOOST_CHECK(!pathops::toPainterPath(inMm(offset.outward.front())).contains(center));
}

BOOST_AUTO_TEST_CASE(exclusion_with_three_concentric_circles_alternates_ring_and_island)
{
    const QPointF center(50.0, 50.0);
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Exclusion,
        {operandOf(circlePath(center, 30.0)),
         operandOf(circlePath(center, 20.0)),
         operandOf(circlePath(center, 10.0))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    BOOST_CHECK(out.fillRule == Qt::OddEvenFill);
    BOOST_CHECK_EQUAL(pathops::subpaths(out).size(), 3u);
    const QPainterPath painter = pathops::toPainterPath(inMm(out));
    BOOST_CHECK(painter.contains(QPointF(75.0, 50.0)));   // outer ring (r=25)
    BOOST_CHECK(!painter.contains(QPointF(65.0, 50.0)));  // middle moat (r=15)
    BOOST_CHECK(painter.contains(center));                // inner island (r=0)
}

BOOST_AUTO_TEST_CASE(three_operand_difference_preserves_hole)
{
    const QPointF center(50.0, 50.0);
    // Outer r=20 minus inner r=10 minus top-right rect cutting the ring.
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Difference,
        {operandOf(circlePath(center, 20.0)),
         operandOf(circlePath(center, 10.0)),
         operandOf(rectPath(QRectF(50.0, 20.0, 30.0, 30.0)))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    const QPainterPath painter = pathops::toPainterPath(inMm(out));
    BOOST_CHECK(!painter.contains(center));                // inner hole
    BOOST_CHECK(!painter.contains(QPointF(60.0, 40.0)));   // cut quadrant
    BOOST_CHECK(painter.contains(QPointF(35.0, 50.0)));    // surviving left ring
    BOOST_CHECK(painter.contains(QPointF(50.0, 65.0)));    // surviving bottom ring
}

BOOST_AUTO_TEST_CASE(three_operand_difference_keeps_two_separate_holes)
{
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Difference,
        {operandOf(rectPath(QRectF(10.0, 10.0, 80.0, 80.0))),
         operandOf(circlePath(QPointF(35.0, 50.0), 10.0)),
         operandOf(circlePath(QPointF(65.0, 50.0), 10.0))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    BOOST_CHECK_EQUAL(pathops::subpaths(out).size(), 3u);
    const QPainterPath painter = pathops::toPainterPath(inMm(out));
    BOOST_CHECK(painter.contains(QPointF(50.0, 50.0)));    // bridge between holes
    BOOST_CHECK(!painter.contains(QPointF(35.0, 50.0)));   // left hole
    BOOST_CHECK(!painter.contains(QPointF(65.0, 50.0)));   // right hole
}

BOOST_AUTO_TEST_CASE(union_forming_d_shape_keeps_straight_sides_straight)
{
    // Semicircle on the left (r = 25) + 26x50 rectangle on the right, meeting
    // tangentially at (50, 25) and (50, 75). The top and bottom straight sides
    // are 26 mm next to the 50 mm right side, so a naive max-neighbour ratio
    // misses them unless corners bound the neighbour test.
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Union,
        {operandOf(circlePath(QPointF(50.0, 50.0), 25.0)),
         operandOf(rectPath(QRectF(50.0, 25.0, 26.0, 50.0)))},
        space(), pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    double maxStraightErr = 0.0;
    for (const std::vector<QPointF>& contour : sampledContoursMm(out)) {
        for (const QPointF& p : contour) {
            if (p.x() > 50.5) {
                const double err = std::min({std::abs(p.y() - 25.0),
                                             std::abs(p.y() - 75.0),
                                             std::abs(p.x() - 76.0)});
                maxStraightErr = std::max(maxStraightErr, err);
            }
        }
    }
    BOOST_CHECK_SMALL(maxStraightErr, 1e-4);
    BOOST_CHECK_GE(countOf(out, PathCommandType::LineTo), 2);
    BOOST_CHECK_GT(countOf(out, PathCommandType::CubicTo), 0);
    BOOST_CHECK_LE(out.commands.size(), 12u);
    BOOST_CHECK(rectCloseTo(boundsMm(out), QRectF(25.0, 25.0, 51.0, 50.0), 0.02));
    BOOST_CHECK_SMALL(closestAnchorMm(out, QPointF(76.0, 25.0)), 1e-4);
    BOOST_CHECK_SMALL(closestAnchorMm(out, QPointF(76.0, 75.0)), 1e-4);
    BOOST_CHECK_SMALL(closestAnchorMm(out, QPointF(50.0, 25.0)), 0.02);
    BOOST_CHECK_SMALL(closestAnchorMm(out, QPointF(50.0, 75.0)), 0.02);
}

BOOST_AUTO_TEST_CASE(non_square_document_refits_in_millimetres)
{
    // 400 x 100 mm document (4:1 aspect ratio): fitting must happen in
    // isotropic millimetres before mapping into NDC.
    const pathops::ClipSpace wide(QSize(4000, 1000), 254.0);
    const auto wideOperand = [&](const VectorPath& mmPath) {
        pathops::Operand op;
        op.path = mmPath;
        op.localToNdc = wide.mmToNdc();
        return op;
    };

    const QPointF leftCenter(180.0, 50.0);
    const QPointF rightCenter(196.0, 50.0);
    VectorPath out;
    const bool ok = pathops::boolean(
        pathops::BooleanOp::Union,
        {wideOperand(circlePath(leftCenter, 12.0)),
         wideOperand(circlePath(rightCenter, 12.0))},
        wide, pathops::Tolerance(), out);

    BOOST_REQUIRE(ok);
    BOOST_CHECK_GT(countOf(out, PathCommandType::CubicTo), 0);
    BOOST_CHECK_LE(out.commands.size(), 20u);

    const VectorPath mmOut = pathops::transformed(out, wide.ndcToMm());
    const QRectF bounds = pathops::toPainterPath(mmOut).boundingRect();
    BOOST_CHECK(rectCloseTo(bounds, QRectF(168.0, 38.0, 40.0, 24.0), 0.02));
}
