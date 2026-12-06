#define BOOST_TEST_MODULE offset
#include <boost/test/included/unit_test.hpp>

#include "geometry/Offset.hpp"

namespace {

geometry::Path square(geometry::PointUm origin, units::Micron size)
{
    geometry::Path p;
    p.moveTo(origin);
    p.lineTo({origin.x + size, origin.y});
    p.lineTo({origin.x + size, origin.y + size});
    p.lineTo({origin.x, origin.y + size});
    p.close();
    return p;
}

} // namespace

// CAM-ARCHITECTURE.md §G.5 kerf_offset_closed_open: a closed square grown
// outward by a miter join matches the analytic expectation exactly (a
// square's corners are already 90°, so Clipper2's miter offset for a
// square is exact, not an approximation).
BOOST_AUTO_TEST_CASE(closed_square_grows_outward_by_exact_amount)
{
    const geometry::Path src = square({0, 0}, 1000);
    const geometry::Path grown = geometry::offsetPath(src, 100, geometry::OffsetDirection::Outward);
    const geometry::RectUm bounds = grown.bounds();
    BOOST_TEST(!bounds.isEmpty());
    BOOST_TEST(bounds.left == -100);
    BOOST_TEST(bounds.top == -100);
    BOOST_TEST(bounds.right == 1100);
    BOOST_TEST(bounds.bottom == 1100);
}

BOOST_AUTO_TEST_CASE(closed_square_shrinks_inward_by_exact_amount)
{
    const geometry::Path src = square({0, 0}, 1000);
    const geometry::Path shrunk = geometry::offsetPath(src, 100, geometry::OffsetDirection::Inward);
    const geometry::RectUm bounds = shrunk.bounds();
    BOOST_TEST(!bounds.isEmpty());
    BOOST_TEST(bounds.left == 100);
    BOOST_TEST(bounds.top == 100);
    BOOST_TEST(bounds.right == 900);
    BOOST_TEST(bounds.bottom == 900);
}

// An open path has no inside/outside -- CAM-ARCHITECTURE.md §G.5's
// kerf_offset_closed_open expects it unchanged, not an error and not a
// (meaningless) offset.
BOOST_AUTO_TEST_CASE(open_path_passes_through_unchanged)
{
    geometry::Path src;
    src.moveTo({0, 0});
    src.lineTo({1000, 0});
    src.lineTo({1000, 1000});
    // Deliberately no close().

    const geometry::Path result = geometry::offsetPath(src, 100, geometry::OffsetDirection::Outward);
    const auto ranges = result.subpaths();
    BOOST_TEST(ranges.size() == 1u);
    if (!ranges.empty()) BOOST_TEST(!ranges.front().closed);

    const geometry::RectUm bounds = result.bounds();
    BOOST_TEST(bounds.left == 0);
    BOOST_TEST(bounds.top == 0);
    BOOST_TEST(bounds.right == 1000);
    BOOST_TEST(bounds.bottom == 1000);
}

// A shrink large enough to collapse the whole polygon is a legitimate
// Clipper2 result (an empty solution), not an error -- "nothing left to
// cut", not a crash or a garbage path.
BOOST_AUTO_TEST_CASE(oversized_inward_offset_collapses_cleanly)
{
    const geometry::Path src = square({0, 0}, 100);
    const geometry::Path collapsed = geometry::offsetPath(src, 1000, geometry::OffsetDirection::Inward);
    BOOST_TEST(collapsed.isEmpty());
}
