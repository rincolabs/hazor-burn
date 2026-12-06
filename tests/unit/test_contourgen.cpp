#define BOOST_TEST_MODULE contourgen
#include <boost/test/included/unit_test.hpp>

#include "cam/vector/ContourGen.hpp"

#include <cmath>
#include <numeric>

// cam/vector/ContourGen: the three Line-mode treatments of a contour that
// each need the WHOLE polyline before they can decide anything -- cut
// direction (signed area), overcut (re-walking the start after the end) and
// perforation (cumulative arc length).
//
// The claims worth pinning are the ones a reader cannot check by eye:
// which winding sign means "clockwise", that perforation conserves the arc
// length it says it does, and that a contour shorter than one dash period
// does not vanish.

namespace {

// A 1000 µm square wound so that it runs CLOCKWISE ON THE CANVAS: right
// along the top, down the right side, left along the bottom, up the left.
// Work space has y growing downward, so "down the right side" is +y.
geometry::Path clockwiseSquare()
{
    geometry::Path p;
    p.moveTo({0, 0});
    p.lineTo({1000, 0});
    p.lineTo({1000, 1000});
    p.lineTo({0, 1000});
    p.close();
    return p;
}

geometry::Path counterClockwiseSquare()
{
    geometry::Path p;
    p.moveTo({0, 0});
    p.lineTo({0, 1000});
    p.lineTo({1000, 1000});
    p.lineTo({1000, 0});
    p.close();
    return p;
}

std::vector<geometry::PointUm> pointsOf(const geometry::Path& path, bool closed)
{
    const auto ranges = path.subpaths();
    BOOST_REQUIRE(!ranges.empty());
    return cam::contourPoints(path, ranges.front(), closed);
}

double runLength(const cam::ContourRun& run)
{
    double total = 0.0;
    for (std::size_t i = 0; i + 1 < run.size(); ++i) {
        const double dx = static_cast<double>(run[i + 1].x - run[i].x);
        const double dy = static_cast<double>(run[i + 1].y - run[i].y);
        total += std::sqrt(dx * dx + dy * dy);
    }
    return total;
}

double totalLength(const std::vector<cam::ContourRun>& runs)
{
    return std::accumulate(runs.begin(), runs.end(), 0.0,
                           [](double acc, const cam::ContourRun& r) { return acc + runLength(r); });
}

cam::ContourOptions perforated(units::Micron cutUm, units::Micron skipUm, bool closed = true)
{
    cam::ContourOptions o;
    o.closed = closed;
    o.perforation = true;
    o.perforationCutUm = cutUm;
    o.perforationSkipUm = skipUm;
    return o;
}

} // namespace

// ---------------------------------------------------------------- the walk

// A source path states closure with a ClosePath marker, not by repeating its
// first point -- so the polyline has to grow the closing point or the last
// edge is never cut (a square comes out as three sides).
BOOST_AUTO_TEST_CASE(closed_contour_gains_its_closing_point)
{
    const auto closed = pointsOf(clockwiseSquare(), /*closed=*/true);
    BOOST_TEST(closed.size() == 5u);
    BOOST_TEST(closed.front() == closed.back());

    const auto open = pointsOf(clockwiseSquare(), /*closed=*/false);
    BOOST_TEST(open.size() == 4u);
    BOOST_TEST(open.front() != open.back());
}

// --------------------------------------------------------- the winding sign

// THE convention, stated once and pinned here because it is not the
// textbook one: work space has y growing downward, so a positive shoelace
// sum is clockwise as the user sees it, not counter-clockwise.
BOOST_AUTO_TEST_CASE(positive_signed_area_is_clockwise_on_the_canvas)
{
    BOOST_TEST(cam::doubleSignedArea(pointsOf(clockwiseSquare(), true)) > 0.0);
    BOOST_TEST(cam::doubleSignedArea(pointsOf(counterClockwiseSquare(), true)) < 0.0);
}

BOOST_AUTO_TEST_CASE(cut_direction_reverses_only_when_it_disagrees)
{
    cam::ContourOptions wantCw;
    wantCw.closed = true;
    wantCw.direction = CutDirection::Clockwise;

    // Already clockwise: left exactly as drawn.
    const auto kept = cam::buildContourRuns(pointsOf(clockwiseSquare(), true), wantCw);
    BOOST_REQUIRE(kept.size() == 1u);
    BOOST_TEST(kept.front() == pointsOf(clockwiseSquare(), true));

    // Counter-clockwise asked to be clockwise: reversed, and now clockwise.
    const auto flipped = cam::buildContourRuns(pointsOf(counterClockwiseSquare(), true), wantCw);
    BOOST_REQUIRE(flipped.size() == 1u);
    BOOST_TEST(cam::doubleSignedArea(flipped.front()) > 0.0);
    // Same geometry, opposite order -- not a different shape.
    BOOST_TEST(runLength(flipped.front()) == runLength(pointsOf(counterClockwiseSquare(), true)));
}

// An open path has two ends and no inside, so there is no clockwise about
// it. Reversing one would only change which end the head starts from, and
// that is TravelOptimize's call rather than this stage's.
BOOST_AUTO_TEST_CASE(cut_direction_leaves_an_open_path_alone)
{
    geometry::Path open;
    open.moveTo({0, 0});
    open.lineTo({1000, 0});
    open.lineTo({1000, 1000});

    cam::ContourOptions options;
    options.closed = false;
    options.direction = CutDirection::CounterClockwise;

    const auto runs = cam::buildContourRuns(pointsOf(open, false), options);
    BOOST_REQUIRE(runs.size() == 1u);
    BOOST_TEST(runs.front() == pointsOf(open, false));
}

// ------------------------------------------------------------------ overcut

BOOST_AUTO_TEST_CASE(overcut_extends_past_the_start_point)
{
    cam::ContourOptions options;
    options.closed = true;
    options.overcutUm = 300;

    const auto runs = cam::buildContourRuns(pointsOf(clockwiseSquare(), true), options);
    BOOST_REQUIRE(runs.size() == 1u);
    // 4 x 1000 µm of square, plus 300 µm back along the first edge.
    BOOST_TEST(runLength(runs.front()) == 4300.0);
    // And it ends ON that first edge, 300 µm along it.
    BOOST_TEST(runs.front().back() == (geometry::PointUm{300, 0}));
}

// There is nothing to overlap on an open path: its end is where the user
// drew it, and extending it would cut material they did not ask for.
BOOST_AUTO_TEST_CASE(overcut_does_not_apply_to_an_open_path)
{
    geometry::Path open;
    open.moveTo({0, 0});
    open.lineTo({1000, 0});

    cam::ContourOptions options;
    options.closed = false;
    options.overcutUm = 300;

    const auto runs = cam::buildContourRuns(pointsOf(open, false), options);
    BOOST_REQUIRE(runs.size() == 1u);
    BOOST_TEST(runLength(runs.front()) == 1000.0);
}

// -------------------------------------------------------------- perforation

// The whole point of the feature: the material keeps exactly the fraction of
// the contour the two lengths describe. 400 cut / 100 skip over a 4000 µm
// square is 8 periods exactly, so 8 x 400 = 3200 µm burns.
BOOST_AUTO_TEST_CASE(perforation_conserves_the_cut_fraction)
{
    const auto pts = pointsOf(clockwiseSquare(), true);
    const auto runs = cam::buildContourRuns(pts, perforated(400, 100));

    BOOST_TEST(runs.size() == 8u);
    BOOST_TEST(totalLength(runs) == 3200.0, boost::test_tools::tolerance(1.0));
}

// Measured along the PATH, not restarted per segment: a dash that begins on
// one edge of the square has to continue round the corner onto the next,
// which is what makes a flattened curve dash evenly instead of resetting the
// pattern at every vertex.
BOOST_AUTO_TEST_CASE(perforation_runs_across_a_corner)
{
    const auto pts = pointsOf(clockwiseSquare(), true);
    // 1500 cut / 500 skip: the first dash is 1500 µm long and the top edge is
    // only 1000, so it must turn the first corner and carry 500 µm down the
    // right-hand side.
    const auto runs = cam::buildContourRuns(pts, perforated(1500, 500));
    BOOST_REQUIRE(!runs.empty());
    BOOST_TEST(runLength(runs.front()) == 1500.0, boost::test_tools::tolerance(1.0));
    BOOST_TEST(runs.front().back() == (geometry::PointUm{1000, 500}));
}

// A contour shorter than a single cut span is NOT dropped: it burns solid.
// Getting this wrong would make small geometry silently disappear from a job
// the moment perforation is switched on.
BOOST_AUTO_TEST_CASE(perforation_keeps_a_contour_shorter_than_one_dash)
{
    geometry::Path tiny;
    tiny.moveTo({0, 0});
    tiny.lineTo({200, 0});

    const auto runs = cam::buildContourRuns(pointsOf(tiny, false), perforated(1000, 500, false));
    BOOST_REQUIRE(runs.size() == 1u);
    BOOST_TEST(runLength(runs.front()) == 200.0);
}

// Either length at zero means "off" rather than some invented minimum: a
// zero skip is a solid line and a zero cut burns nothing, and reading either
// literally would leave the arc-length walk standing still.
BOOST_AUTO_TEST_CASE(a_zero_length_disables_perforation)
{
    OperationParams params;
    params.perforationEnabled = true;
    params.perforationCutMm = 2.0;
    params.perforationSkipMm = 0.0;
    BOOST_TEST(!cam::contourOptionsFrom(params, true).perforation);

    params.perforationCutMm = 0.0;
    params.perforationSkipMm = 2.0;
    BOOST_TEST(!cam::contourOptionsFrom(params, true).perforation);

    params.perforationCutMm = 2.0;
    BOOST_TEST(cam::contourOptionsFrom(params, true).perforation);
}

// Overcut closes the seam where a pass meets its own start. A perforated
// contour has no such seam -- it is deliberately full of gaps -- so
// extending the last dash past the start would just lay a stray one on top
// of the first.
BOOST_AUTO_TEST_CASE(overcut_is_ignored_while_perforating)
{
    cam::ContourOptions options = perforated(400, 100);
    options.overcutUm = 1000;

    const auto withOvercut = cam::buildContourRuns(pointsOf(clockwiseSquare(), true), options);
    const auto without = cam::buildContourRuns(pointsOf(clockwiseSquare(), true),
                                               perforated(400, 100));
    BOOST_TEST(withOvercut.size() == without.size());
    BOOST_TEST(totalLength(withOvercut) == totalLength(without), boost::test_tools::tolerance(1.0));
}

// Defaults are off, which is what lets ToolpathBuilder keep emitting the
// path's own points for every job that never touches these fields.
BOOST_AUTO_TEST_CASE(default_params_are_an_identity)
{
    const OperationParams params;
    BOOST_TEST(cam::contourOptionsAreIdentity(cam::contourOptionsFrom(params, true)));

    const auto pts = pointsOf(clockwiseSquare(), true);
    const auto runs = cam::buildContourRuns(pts, cam::contourOptionsFrom(params, true));
    BOOST_REQUIRE(runs.size() == 1u);
    BOOST_TEST(runs.front() == pts);
}
