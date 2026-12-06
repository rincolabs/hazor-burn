#define BOOST_TEST_MODULE innerfirst
#include <boost/test/included/unit_test.hpp>

#include "cam/planning/InnerFirst.hpp"
#include <algorithm>

namespace {

void addClosedSquareGroup(cam::Toolpath& tp, geometry::PointUm origin, units::Micron size)
{
    const auto groupIdx = static_cast<std::uint32_t>(tp.groups.size());
    cam::ToolpathGroup g;
    g.closed = true;
    tp.groups.push_back(g);

    const geometry::PointUm a = origin;
    const geometry::PointUm b{origin.x + size, origin.y};
    const geometry::PointUm c{origin.x + size, origin.y + size};
    const geometry::PointUm d{origin.x, origin.y + size};
    for (auto [p, q] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, d}, std::pair{d, a}}) {
        cam::SegmentRecord rec;
        rec.geom = cam::LineSeg{p, q};
        rec.groupIndex = groupIdx;
        tp.segments.push_back(rec);
    }
}

} // namespace

// CAM-ARCHITECTURE.md §B.3: a nested square must be recorded as contained
// by its outer one, and the outer one recorded as containing it.
BOOST_AUTO_TEST_CASE(nested_square_is_contained)
{
    cam::Toolpath tp;
    addClosedSquareGroup(tp, {0, 0}, 2000);   // group 0: outer
    addClosedSquareGroup(tp, {500, 500}, 1000); // group 1: inner, fully inside group 0

    cam::computeInnerFirst(tp);

    BOOST_TEST(tp.groups[0].contains.size() == 1u);
    if (!tp.groups[0].contains.empty()) BOOST_TEST(tp.groups[0].contains[0] == 1u);
    BOOST_TEST(tp.groups[1].inside.size() == 1u);
    if (!tp.groups[1].inside.empty()) BOOST_TEST(tp.groups[1].inside[0] == 0u);
    BOOST_TEST(tp.groups[1].contains.empty());
    BOOST_TEST(tp.groups[0].inside.empty());
}

// Two disjoint squares (side by side, no overlap) have no containment
// relation at all.
BOOST_AUTO_TEST_CASE(disjoint_squares_have_no_relation)
{
    cam::Toolpath tp;
    addClosedSquareGroup(tp, {0, 0}, 1000);
    addClosedSquareGroup(tp, {5000, 0}, 1000);

    cam::computeInnerFirst(tp);

    BOOST_TEST(tp.groups[0].contains.empty());
    BOOST_TEST(tp.groups[0].inside.empty());
    BOOST_TEST(tp.groups[1].contains.empty());
    BOOST_TEST(tp.groups[1].inside.empty());
}

// computeInnerFirst() must overwrite, not accumulate, on a second call.
BOOST_AUTO_TEST_CASE(recomputing_does_not_accumulate)
{
    cam::Toolpath tp;
    addClosedSquareGroup(tp, {0, 0}, 2000);
    addClosedSquareGroup(tp, {500, 500}, 1000);

    cam::computeInnerFirst(tp);
    cam::computeInnerFirst(tp);

    BOOST_TEST(tp.groups[0].contains.size() == 1u);
    BOOST_TEST(tp.groups[1].inside.size() == 1u);
}
