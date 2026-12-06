#define BOOST_TEST_MODULE path_offset
#include <boost/test/included/unit_test.hpp>

#include "shape/PathOps.hpp"

#include <QPointF>
#include <QRectF>
#include <QTransform>

#include <cmath>
#include <limits>
#include <vector>

// pathops::offsetShapes -- the editor's Offset Shapes (Path > Offset Shapes),
// the operation a keychain is made of: grow the artwork's silhouette into a
// cuttable body.
//
// What these cases exist to pin is everything that makes this NOT
// geometry/Offset.hpp's kerf compensation, because the two are offsets of the
// same geometry that must behave differently:
//
//   * kerf offsets each closed subpath as its own Clipper2 group, so offsets
//     that overlap never merge. Here they MUST merge -- that is what makes the
//     letters of a name come out as one body
//     (touching_offsets_weld_into_one_region);
//   * kerf needs ContourRole to be told which contour is a hole, because
//     Clipper2 normalises a one-loop group's winding and so grows every loop.
//     Here the whole selection is resolved into ONE oriented region first, so
//     a hole moves opposite to its outline with nothing having to say so
//     (a_hole_moves_opposite_to_its_outline);
//   * kerf passes an OPEN subpath through untouched, since a stroke has no
//     inside. Here it is outlined into a closed ribbon, which is what turns a
//     signature into a part (an_open_path_becomes_a_closed_ribbon).
//
// Everything is authored in DOCUMENT MILLIMETRES and asserted in them: the
// operands' localToNdc is set to the clip space's own mmToNdc, so
// `localToNdc * ndcToMm` is the identity and the millimetres the test writes
// are the millimetres Clipper2 sees.

namespace {

// 1000 x 1000 px at 254 dpi -- exactly 100 x 100 mm, so a millimetre is
// 1/50 of an NDC unit and every number below reads as a real measurement.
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

void appendRect(VectorPath& path, const QRectF& r)
{
    PathCommand move;
    move.type = PathCommandType::MoveTo;
    move.p1 = r.topLeft();
    path.commands.push_back(move);
    for (const QPointF& p : {r.topRight(), r.bottomRight(), r.bottomLeft()}) {
        PathCommand line;
        line.type = PathCommandType::LineTo;
        line.p1 = p;
        path.commands.push_back(line);
    }
    PathCommand close;
    close.type = PathCommandType::ClosePath;
    path.commands.push_back(close);
}

VectorPath rectPath(const QRectF& r)
{
    VectorPath path;
    appendRect(path, r);
    path.closed = true;
    return path;
}

// Outer square with a concentric square hole, even-odd -- the representation a
// letter 'O' or a washer arrives in.
VectorPath ringPath(const QRectF& outer, const QRectF& hole)
{
    VectorPath path;
    appendRect(path, outer);
    appendRect(path, hole);
    path.fillRule = Qt::OddEvenFill;
    path.closed = true;
    return path;
}

// A circle the way the editor authors one: four cubics, exactly what
// ShapePresetFactory::createEllipse emits. This is the shape the offset used
// to hand back as a hundred-and-thirty-vertex polygon.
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

VectorPath polylinePath(const std::vector<QPointF>& points)
{
    VectorPath path;
    for (std::size_t i = 0; i < points.size(); ++i) {
        PathCommand cmd;
        cmd.type = i == 0 ? PathCommandType::MoveTo : PathCommandType::LineTo;
        cmd.p1 = points[i];
        path.commands.push_back(cmd);
    }
    path.closed = false;
    return path;
}

// A result path, back in document millimetres.
VectorPath inMm(const VectorPath& ndcPath)
{
    return pathops::transformed(ndcPath, space().ndcToMm());
}

QRectF boundsMm(const VectorPath& ndcPath)
{
    return pathops::toPainterPath(inMm(ndcPath)).boundingRect();
}

// The path walked out at a fixed, fine step. Deliberately NOT
// QPainterPath::toSubpathPolygons(): Qt flattens a Bézier to within 0.5 of
// the path's own units, which here is half a MILLIMETRE, and since the
// results carry real curves that is far too coarse to measure an area
// against a one-percent budget -- it turns a 2 mm round cap into three
// chords and loses more than a square millimetre.
std::vector<std::vector<QPointF>> sampledContoursMm(const VectorPath& ndcPath)
{
    std::vector<std::vector<QPointF>> contours;
    std::vector<QPointF> out;
    QPointF current;
    for (const PathCommand& cmd : inMm(ndcPath).commands) {
        switch (cmd.type) {
        case PathCommandType::MoveTo:
            if (out.size() > 2) contours.push_back(out);
            out.clear();
            out.push_back(cmd.p1);
            current = cmd.p1;
            break;
        case PathCommandType::LineTo:
            out.push_back(cmd.p1);
            current = cmd.p1;
            break;
        case PathCommandType::QuadTo:
            out.push_back(cmd.p2);
            current = cmd.p2;
            break;
        case PathCommandType::CubicTo: {
            constexpr int kSteps = 64;
            for (int i = 1; i <= kSteps; ++i) {
                const double t = static_cast<double>(i) / kSteps;
                const double mt = 1.0 - t;
                out.push_back(current * (mt * mt * mt) + cmd.p1 * (3.0 * mt * mt * t)
                              + cmd.p2 * (3.0 * mt * t * t) + cmd.p3 * (t * t * t));
            }
            current = cmd.p3;
            break;
        }
        case PathCommandType::ClosePath:
            break;
        }
    }
    if (out.size() > 2) contours.push_back(out);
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

// Distance from `target` to the closest anchor of the path, in millimetres --
// how a test asks "did a vertex actually land on the mitred corner".
double closestVertexMm(const VectorPath& ndcPath, const QPointF& target)
{
    double best = std::numeric_limits<double>::max();
    for (const PathCommand& cmd : inMm(ndcPath).commands) {
        if (cmd.type == PathCommandType::ClosePath) continue;
        const QPointF p = cmd.type == PathCommandType::CubicTo ? cmd.p3
                        : cmd.type == PathCommandType::QuadTo  ? cmd.p2
                                                               : cmd.p1;
        best = std::min(best, std::hypot(p.x() - target.x(), p.y() - target.y()));
    }
    return best;
}

bool rectCloseTo(const QRectF& got, const QRectF& want, double tolMm = 0.05)
{
    return std::abs(got.left() - want.left()) <= tolMm
        && std::abs(got.top() - want.top()) <= tolMm
        && std::abs(got.right() - want.right()) <= tolMm
        && std::abs(got.bottom() - want.bottom()) <= tolMm;
}

int countOf(const VectorPath& path, PathCommandType type)
{
    int count = 0;
    for (const PathCommand& cmd : path.commands) {
        if (cmd.type == type) ++count;
    }
    return count;
}

// Every ANCHOR's distance from `center`, in millimetres -- how a test asks
// "is this actually a circle of the right radius" without flattening it
// again. Control points are deliberately not measured: they sit off the
// curve by construction.
std::vector<double> anchorRadiiMm(const VectorPath& ndcPath, const QPointF& centerMm)
{
    std::vector<double> radii;
    for (const PathCommand& cmd : inMm(ndcPath).commands) {
        if (cmd.type == PathCommandType::ClosePath) continue;
        const QPointF p = cmd.type == PathCommandType::CubicTo ? cmd.p3
                        : cmd.type == PathCommandType::QuadTo  ? cmd.p2
                                                               : cmd.p1;
        radii.push_back(std::hypot(p.x() - centerMm.x(), p.y() - centerMm.y()));
    }
    return radii;
}

pathops::OffsetParams outwardBy(double mm)
{
    pathops::OffsetParams params;
    params.distanceMm = mm;
    params.side = pathops::OffsetSide::Outward;
    return params;
}

} // namespace

BOOST_AUTO_TEST_CASE(outward_grows_the_silhouette_by_the_distance)
{
    const VectorPath square = rectPath(QRectF(20.0, 20.0, 10.0, 10.0));
    const pathops::OffsetResult result = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), outwardBy(2.0));

    BOOST_REQUIRE_EQUAL(result.outward.size(), 1u);
    BOOST_CHECK(result.inward.empty());
    // Every edge moved out 2 mm; the corners became quarter-circles of radius
    // 2 mm, which still reach the expanded box at the axis-aligned extremes.
    BOOST_CHECK(rectCloseTo(boundsMm(result.outward.front()),
                            QRectF(18.0, 18.0, 14.0, 14.0)));
}

BOOST_AUTO_TEST_CASE(inward_shrinks_it_and_can_consume_it_entirely)
{
    const VectorPath square = rectPath(QRectF(20.0, 20.0, 10.0, 10.0));

    pathops::OffsetParams params = outwardBy(2.0);
    params.side = pathops::OffsetSide::Inward;
    const pathops::OffsetResult shrunk = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), params);
    BOOST_REQUIRE_EQUAL(shrunk.inward.size(), 1u);
    BOOST_CHECK(shrunk.outward.empty());
    BOOST_CHECK(rectCloseTo(boundsMm(shrunk.inward.front()),
                            QRectF(22.0, 22.0, 6.0, 6.0)));

    // Wider than half the shape: an empty result is the right answer, not an
    // error -- there is nothing left to cut.
    params.distanceMm = 6.0;
    const pathops::OffsetResult gone = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), params);
    BOOST_CHECK(gone.isEmpty());
}

BOOST_AUTO_TEST_CASE(touching_offsets_weld_into_one_region)
{
    // 1 mm apart, so a 2 mm offset on each side overlaps: this is the letters
    // of a name becoming a single body.
    const std::vector<pathops::Operand> close = {
        operandOf(rectPath(QRectF(10.0, 20.0, 10.0, 10.0))),
        operandOf(rectPath(QRectF(21.0, 20.0, 10.0, 10.0))),
    };
    const pathops::OffsetResult welded = pathops::offsetShapes(
        close, space(), pathops::Tolerance(), outwardBy(2.0));
    BOOST_REQUIRE_EQUAL(welded.outward.size(), 1u);
    BOOST_CHECK(rectCloseTo(boundsMm(welded.outward.front()),
                            QRectF(8.0, 18.0, 25.0, 14.0)));

    // 20 mm apart: still two parts, so still two objects.
    const std::vector<pathops::Operand> apart = {
        operandOf(rectPath(QRectF(10.0, 20.0, 10.0, 10.0))),
        operandOf(rectPath(QRectF(40.0, 20.0, 10.0, 10.0))),
    };
    const pathops::OffsetResult separate = pathops::offsetShapes(
        apart, space(), pathops::Tolerance(), outwardBy(2.0));
    BOOST_CHECK_EQUAL(separate.outward.size(), 2u);
}

BOOST_AUTO_TEST_CASE(a_hole_moves_opposite_to_its_outline)
{
    // 20 mm square with a 10 mm square hole. An outward offset of 2 mm has to
    // GROW the outline to 24 mm and SHRINK the hole to 6 mm -- the single
    // question geometry::offsetPath cannot answer, since it grows both.
    const VectorPath ring = ringPath(QRectF(20.0, 20.0, 20.0, 20.0),
                                     QRectF(25.0, 25.0, 10.0, 10.0));
    const pathops::OffsetResult result = pathops::offsetShapes(
        {operandOf(ring)}, space(), pathops::Tolerance(), outwardBy(2.0));

    BOOST_REQUIRE_EQUAL(result.outward.size(), 1u);
    const VectorPath& body = result.outward.front();
    BOOST_CHECK(rectCloseTo(boundsMm(body), QRectF(18.0, 18.0, 24.0, 24.0)));

    const std::vector<VectorPath> contours = pathops::breakApart(body);
    BOOST_REQUIRE_EQUAL(contours.size(), 2u);
    const QRectF outer = boundsMm(contours[0]);
    const QRectF hole = boundsMm(contours[1]);
    BOOST_CHECK(rectCloseTo(outer, QRectF(18.0, 18.0, 24.0, 24.0)));
    BOOST_CHECK(rectCloseTo(hole, QRectF(27.0, 27.0, 6.0, 6.0)));
}

BOOST_AUTO_TEST_CASE(an_open_path_becomes_a_closed_ribbon)
{
    const VectorPath stroke = polylinePath({QPointF(20.0, 50.0), QPointF(40.0, 50.0)});

    pathops::OffsetParams params = outwardBy(2.0);
    params.outlineOpenPaths = true;
    const pathops::OffsetResult ribbon = pathops::offsetShapes(
        {operandOf(stroke)}, space(), pathops::Tolerance(), params);
    BOOST_REQUIRE_EQUAL(ribbon.outward.size(), 1u);
    // 2 mm each side of the 20 mm stroke, plus a round cap of radius 2 mm off
    // each end.
    BOOST_CHECK(rectCloseTo(boundsMm(ribbon.outward.front()),
                            QRectF(18.0, 48.0, 24.0, 4.0)));
    const double expected = 20.0 * 4.0 + M_PI * 4.0;
    BOOST_CHECK_CLOSE(areaMm2(ribbon.outward.front()), expected, 1.0);

    // Switched off, an open subpath contributes nothing -- kerf's answer.
    params.outlineOpenPaths = false;
    const pathops::OffsetResult ignored = pathops::offsetShapes(
        {operandOf(stroke)}, space(), pathops::Tolerance(), params);
    BOOST_CHECK(ignored.isEmpty());
}

BOOST_AUTO_TEST_CASE(both_returns_one_result_set_each_way)
{
    const VectorPath square = rectPath(QRectF(20.0, 20.0, 10.0, 10.0));
    pathops::OffsetParams params = outwardBy(2.0);
    params.side = pathops::OffsetSide::Both;

    const pathops::OffsetResult result = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), params);
    BOOST_REQUIRE_EQUAL(result.outward.size(), 1u);
    BOOST_REQUIRE_EQUAL(result.inward.size(), 1u);
    BOOST_CHECK(rectCloseTo(boundsMm(result.outward.front()),
                            QRectF(18.0, 18.0, 14.0, 14.0)));
    BOOST_CHECK(rectCloseTo(boundsMm(result.inward.front()),
                            QRectF(22.0, 22.0, 6.0, 6.0)));
}

BOOST_AUTO_TEST_CASE(the_corner_style_is_the_one_that_was_asked_for)
{
    const VectorPath square = rectPath(QRectF(20.0, 20.0, 10.0, 10.0));
    const QPointF mitredCorner(18.0, 18.0);

    pathops::OffsetParams miter = outwardBy(2.0);
    miter.join = pathops::OffsetJoin::Miter;
    const pathops::OffsetResult sharp = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), miter);
    BOOST_REQUIRE_EQUAL(sharp.outward.size(), 1u);
    // A 90 degree corner mitres to sqrt(2) * distance, well inside the default
    // limit of 2, so the vertex lands exactly on the expanded corner.
    BOOST_CHECK_SMALL(closestVertexMm(sharp.outward.front(), mitredCorner), 0.01);

    const pathops::OffsetResult round = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), outwardBy(2.0));
    BOOST_REQUIRE_EQUAL(round.outward.size(), 1u);
    // The arc stays a radius short of the mitred corner all the way round:
    // 2 * (sqrt(2) - 1) mm at the closest.
    BOOST_CHECK_GT(closestVertexMm(round.outward.front(), mitredCorner), 0.5);
    // And it takes many segments to approximate, where the mitre takes one.
    BOOST_CHECK_GT(round.outward.front().commands.size(),
                   sharp.outward.front().commands.size());
}

// The defect this file grew for: Clipper2 answers in vertices, so an offset
// curve used to come back as a fence of corner nodes -- ~130 of them for a
// 10 mm circle. Correct to the micron and useless as an object: slow to
// draw, slow to hit-test, and with no handle left to drag.
BOOST_AUTO_TEST_CASE(offsetting_a_curve_gives_back_a_curve)
{
    const QPointF center(50.0, 50.0);
    const VectorPath circle = circlePath(center, 10.0);
    const pathops::OffsetResult result = pathops::offsetShapes(
        {operandOf(circle)}, space(), pathops::Tolerance(), outwardBy(2.0));

    BOOST_REQUIRE_EQUAL(result.outward.size(), 1u);
    const VectorPath& ring = result.outward.front();

    // Real cubics, and few enough to edit: a MoveTo, a handful of curves and
    // a ClosePath.
    BOOST_CHECK_GT(countOf(ring, PathCommandType::CubicTo), 0);
    BOOST_CHECK_EQUAL(countOf(ring, PathCommandType::LineTo), 0);
    BOOST_CHECK_LE(ring.commands.size(), 12u);
    BOOST_CHECK_EQUAL(ring.commands.size(), ring.nodeTypes.size());

    // ...and still a 12 mm circle, to well inside the flatten + fit budget.
    BOOST_CHECK(rectCloseTo(boundsMm(ring), QRectF(38.0, 38.0, 24.0, 24.0), 0.02));
    for (double radius : anchorRadiiMm(ring, center))
        BOOST_CHECK_SMALL(radius - 12.0, 0.02);
}

// The other half of the same contract: refitting must not bend a side that
// was straight. A keychain's flat edge is one LineTo, not a cubic that bows
// by a few microns.
BOOST_AUTO_TEST_CASE(a_straight_side_stays_one_straight_segment)
{
    const VectorPath square = rectPath(QRectF(20.0, 20.0, 10.0, 10.0));
    const pathops::OffsetResult result = pathops::offsetShapes(
        {operandOf(square)}, space(), pathops::Tolerance(), outwardBy(2.0));

    BOOST_REQUIRE_EQUAL(result.outward.size(), 1u);
    const VectorPath& body = result.outward.front();
    // Four sides and four round corners, and nothing else. The sides count
    // as three or four LineTo depending on which vertex Clipper2 happened to
    // start the contour at: a side that lands last IS the ClosePath.
    const int lines = countOf(body, PathCommandType::LineTo);
    BOOST_CHECK_GE(lines, 3);
    BOOST_CHECK_LE(lines, 4);
    BOOST_CHECK_EQUAL(countOf(body, PathCommandType::CubicTo), 4);
    BOOST_CHECK_LE(body.commands.size(), 11u);

    // The sides are where they belong, to the micron.
    const VectorPath mm = inMm(body);
    int onEdge = 0;
    for (const PathCommand& cmd : mm.commands) {
        if (cmd.type != PathCommandType::LineTo) continue;
        const double x = cmd.p1.x();
        const double y = cmd.p1.y();
        const bool vertical = std::abs(x - 18.0) < 0.001 || std::abs(x - 32.0) < 0.001;
        const bool horizontal = std::abs(y - 18.0) < 0.001 || std::abs(y - 32.0) < 0.001;
        if (vertical || horizontal) ++onEdge;
    }
    BOOST_CHECK_EQUAL(onEdge, lines);
}

BOOST_AUTO_TEST_CASE(results_are_closed_even_odd_paths)
{
    const VectorPath ring = ringPath(QRectF(20.0, 20.0, 20.0, 20.0),
                                     QRectF(25.0, 25.0, 10.0, 10.0));
    const pathops::OffsetResult result = pathops::offsetShapes(
        {operandOf(ring)}, space(), pathops::Tolerance(), outwardBy(2.0));

    BOOST_REQUIRE_EQUAL(result.outward.size(), 1u);
    const VectorPath& body = result.outward.front();
    // Even-odd, so the inner contour reads as a hole and a Fill hatches the
    // ring rather than the disc -- the same contract divide() results carry.
    BOOST_CHECK(body.fillRule == Qt::OddEvenFill);
    BOOST_CHECK(body.closed);
    BOOST_CHECK(pathops::allSubpathsClosed(body));
}

BOOST_AUTO_TEST_CASE(degenerate_requests_produce_nothing)
{
    const VectorPath square = rectPath(QRectF(20.0, 20.0, 10.0, 10.0));

    BOOST_CHECK(pathops::offsetShapes({}, space(), pathops::Tolerance(),
                                      outwardBy(2.0)).isEmpty());
    BOOST_CHECK(pathops::offsetShapes({operandOf(square)}, space(),
                                      pathops::Tolerance(), outwardBy(0.0)).isEmpty());
    BOOST_CHECK(pathops::offsetShapes({operandOf(square)}, space(),
                                      pathops::Tolerance(), outwardBy(-1.0)).isEmpty());
    BOOST_CHECK(pathops::offsetShapes({operandOf(square)}, space(),
                                      pathops::Tolerance(),
                                      outwardBy(std::numeric_limits<double>::quiet_NaN())).isEmpty());
    // An invalid clip space (a document with no size) must not be offset
    // against, the same guard boolean() carries.
    const pathops::ClipSpace invalid(QSize(), 254.0);
    BOOST_CHECK(pathops::offsetShapes({operandOf(square)}, invalid,
                                      pathops::Tolerance(), outwardBy(2.0)).isEmpty());
}
