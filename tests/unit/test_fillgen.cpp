#define BOOST_TEST_MODULE fillgen
#include <boost/test/included/unit_test.hpp>

#include "cam/vector/FillGen.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace {

geometry::Path closedSquare(geometry::PointUm origin, units::Micron size)
{
    geometry::Path p;
    p.moveTo(origin);
    p.lineTo({origin.x + size, origin.y});
    p.lineTo({origin.x + size, origin.y + size});
    p.lineTo({origin.x, origin.y + size});
    p.close();
    return p;
}

std::vector<cam::HatchLine> linesAtY(const std::vector<cam::HatchLine>& lines, units::Micron y)
{
    std::vector<cam::HatchLine> out;
    for (const auto& l : lines)
        if (l.first.y == y && l.second.y == y) out.push_back(l);
    return out;
}

} // namespace

// A plain square at a pitch that lands exactly on its top/middle/bottom
// edges produces one full-width line per scanline.
BOOST_AUTO_TEST_CASE(solid_square_one_line_per_scanline)
{
    const geometry::Path square = closedSquare({0, 0}, 1000);
    const auto lines = cam::generateHatch(square, 500, /*angleDeg=*/0.0);
    BOOST_TEST(lines.size() == 3u); // y = 0, 500, 1000

    for (units::Micron y : {0, 500, 1000}) {
        const auto atY = linesAtY(lines, y);
        BOOST_TEST(atY.size() == 1u);
        if (!atY.empty()) {
            BOOST_TEST(std::min(atY[0].first.x, atY[0].second.x) == 0);
            BOOST_TEST(std::max(atY[0].first.x, atY[0].second.x) == 1000);
        }
    }
}

// An open path bounds no area -- no hatch lines at all, not an error.
BOOST_AUTO_TEST_CASE(open_path_produces_no_hatch)
{
    geometry::Path open;
    open.moveTo({0, 0});
    open.lineTo({1000, 0});
    open.lineTo({1000, 1000}); // no close()
    BOOST_TEST(cam::generateHatch(open, 100, 0.0).empty());
}

// A donut (outer square + an inner closed "hole" subpath, §B.7's even-odd
// rule): a scanline through the hole's Y-span splits into two segments
// (the ring's two sides); a scanline outside it stays a single
// full-width segment. This is the behavior that justifies running the
// even-odd test over ALL of an object's closed subpaths together instead
// of per-subpath.
BOOST_AUTO_TEST_CASE(donut_hole_splits_the_scanline_in_two)
{
    geometry::Path donut = closedSquare({0, 0}, 2000);
    const geometry::Path hole = closedSquare({500, 500}, 1000);
    for (const auto& cmd : hole.commands()) {
        switch (cmd.type) {
            case geometry::PathElementType::MoveTo: donut.moveTo(cmd.point); break;
            case geometry::PathElementType::LineTo: donut.lineTo(cmd.point); break;
            case geometry::PathElementType::ClosePath: donut.close(); break;
            default: break;
        }
    }

    const auto lines = cam::generateHatch(donut, 250, /*angleDeg=*/0.0);

    const auto throughHole = linesAtY(lines, 1000); // hole spans y in [500,1500]
    BOOST_TEST(throughHole.size() == 2u);
    if (throughHole.size() == 2u) {
        std::vector<units::Micron> xs = {throughHole[0].first.x, throughHole[0].second.x,
                                          throughHole[1].first.x, throughHole[1].second.x};
        std::sort(xs.begin(), xs.end());
        const std::vector<units::Micron> expected = {0, 500, 1500, 2000};
        BOOST_TEST(xs == expected, boost::test_tools::per_element());
    }

    const auto outsideHole = linesAtY(lines, 250); // above the hole entirely
    BOOST_TEST(outsideHole.size() == 1u);
    if (outsideHole.size() == 1u) {
        BOOST_TEST(std::min(outsideHole[0].first.x, outsideHole[0].second.x) == 0);
        BOOST_TEST(std::max(outsideHole[0].first.x, outsideHole[0].second.x) == 2000);
    }
}

// `horizontal=false` sweeps columns instead of rows -- the transposed
// twin of solid_square_one_line_per_scanline.
BOOST_AUTO_TEST_CASE(vertical_axis_hatches_columns)
{
    const geometry::Path square = closedSquare({0, 0}, 1000);
    const auto lines = cam::generateHatch(square, 500, /*angleDeg=*/90.0);
    BOOST_TEST(lines.size() == 3u);
    for (const auto& l : lines) {
        BOOST_TEST(l.first.x == l.second.x); // vertical lines: constant X
    }
}

// A hatch at θ and one at θ+180 are the SAME set of lines: only the
// direction each is traversed differs, and that is a travel-ordering
// concern. Folding the angle into [0,180) is also what lets the two
// cardinal cases be recognised at all, so a user who types 180 or -90 gets
// the untouched axis-aligned path rather than a rotation.
BOOST_AUTO_TEST_CASE(angles_fold_into_a_half_turn)
{
    const geometry::Path square = closedSquare({0, 0}, 1000);
    const auto zero = cam::generateHatch(square, 500, 0.0);

    BOOST_TEST(cam::generateHatch(square, 500, 180.0) == zero);
    BOOST_TEST(cam::generateHatch(square, 500, -180.0) == zero);
    BOOST_TEST(cam::generateHatch(square, 500, 360.0) == zero);

    const auto ninety = cam::generateHatch(square, 500, 90.0);
    BOOST_TEST(cam::generateHatch(square, 500, 270.0) == ninety);
    BOOST_TEST(cam::generateHatch(square, 500, -90.0) == ninety);
}

// An arbitrary angle rotates into the hatch frame, scans, and rotates back.
// What has to hold is that the lines really do run at the angle asked for
// and really do stay inside the shape -- the scanline itself is already
// covered by the cardinal cases, which exercise the identical code.
BOOST_AUTO_TEST_CASE(diagonal_hatch_runs_at_the_requested_angle)
{
    const geometry::Path square = closedSquare({0, 0}, 10000);
    const auto lines = cam::generateHatch(square, 1000, 45.0);
    BOOST_REQUIRE(!lines.empty());

    for (const auto& l : lines) {
        const double dx = static_cast<double>(l.second.x - l.first.x);
        const double dy = static_cast<double>(l.second.y - l.first.y);
        // 45 degrees counter-clockwise on a y-down canvas: dy = -dx.
        BOOST_TEST(std::abs(dx) > 0.0);
        BOOST_TEST(std::abs(dx + dy) < 2.0); // µm rounding, nothing more

        // Inside the square, within the same rounding.
        for (const geometry::PointUm& p : {l.first, l.second}) {
            BOOST_TEST(p.x >= -2);
            BOOST_TEST(p.y >= -2);
            BOOST_TEST(p.x <= 10002);
            BOOST_TEST(p.y <= 10002);
        }
    }
}

// Perpendicular families are genuinely perpendicular -- the property
// ToolpathBuilder's cross-hatch relies on when it runs the generator twice
// at scanAngleDeg and scanAngleDeg + 90.
BOOST_AUTO_TEST_CASE(perpendicular_angles_give_perpendicular_lines)
{
    const geometry::Path square = closedSquare({0, 0}, 10000);
    const auto first = cam::generateHatch(square, 2000, 30.0);
    const auto second = cam::generateHatch(square, 2000, 120.0);
    BOOST_REQUIRE(!first.empty());
    BOOST_REQUIRE(!second.empty());

    const auto direction = [](const cam::HatchLine& l) {
        const double dx = static_cast<double>(l.second.x - l.first.x);
        const double dy = static_cast<double>(l.second.y - l.first.y);
        const double len = std::sqrt(dx * dx + dy * dy);
        return std::pair<double, double>{dx / len, dy / len};
    };
    const auto a = direction(first.front());
    const auto b = direction(second.front());
    BOOST_TEST(std::abs(a.first * b.first + a.second * b.second) < 0.01); // dot ~ 0
}

// Serpentine bidirectional hatch: consecutive scanlines alternate sweep
// direction so the head steps directly from the end of row N to the start of
// row N+1 instead of making a full-width rapid return on every line.
BOOST_AUTO_TEST_CASE(hatch_alternates_direction_between_rows)
{
    const geometry::Path square = closedSquare({0, 0}, 1000);
    const auto lines = cam::generateHatch(square, 500, /*angleDeg=*/0.0);
    BOOST_REQUIRE(lines.size() == 3u);
    BOOST_TEST(lines[0].first.x < lines[0].second.x); // row 0: L -> R
    BOOST_TEST(lines[1].first.x > lines[1].second.x); // row 1: R -> L
    BOOST_TEST(lines[2].first.x < lines[2].second.x); // row 2: L -> R
}
