#define BOOST_TEST_MODULE traveloptimize
#include <boost/test/included/unit_test.hpp>

#include "cam/planning/TravelOptimize.hpp"

namespace {

std::uint32_t addLineGroup(cam::Toolpath& tp, geometry::PointUm a, geometry::PointUm b)
{
    const auto groupIdx = static_cast<std::uint32_t>(tp.groups.size());
    tp.groups.push_back(cam::ToolpathGroup{});
    cam::SegmentRecord rec;
    rec.geom = cam::LineSeg{a, b};
    rec.groupIndex = groupIdx;
    tp.segments.push_back(rec);
    return groupIdx;
}

} // namespace

// Greedy nearest-neighbour (CAM-ARCHITECTURE.md §B.3): starting from the
// work-space origin, the closest group is visited first, then the next
// closest to wherever that one ended, etc.
BOOST_AUTO_TEST_CASE(nearest_group_first)
{
    cam::Toolpath tp;
    const std::uint32_t far = addLineGroup(tp, {10000, 0}, {10010, 0});
    const std::uint32_t near = addLineGroup(tp, {100, 0}, {110, 0});
    const std::uint32_t mid = addLineGroup(tp, {5000, 0}, {5010, 0});

    cam::optimizeTravel(tp);

    BOOST_TEST(tp.segments.size() == 3u);
    if (tp.segments.size() == 3u) {
        BOOST_TEST(tp.segments[0].groupIndex == near);
        BOOST_TEST(tp.segments[1].groupIndex == mid);
        BOOST_TEST(tp.segments[2].groupIndex == far);
    }
}

// A group may be reached from either end -- reversed=true means the FAR
// end (b) was closer to the current head than the near end (a).
BOOST_AUTO_TEST_CASE(a_group_is_reversed_when_its_far_end_is_closer)
{
    cam::Toolpath tp;
    addLineGroup(tp, {1000, 0}, {0, 0}); // head starts at (0,0) -- the "b" end is already right there

    cam::optimizeTravel(tp);

    BOOST_TEST(tp.segments.size() == 1u);
    if (!tp.segments.empty()) BOOST_TEST(tp.segments[0].reversed == true);
}

// Inner-first (ToolpathGroup::contains/inside) overrides raw distance: an
// outer group placed right next to the head must still wait for the
// (much farther) group it contains.
BOOST_AUTO_TEST_CASE(inner_first_constraint_overrides_distance)
{
    cam::Toolpath tp;
    const std::uint32_t outerClose = addLineGroup(tp, {10, 0}, {20, 0});
    const std::uint32_t innerFar = addLineGroup(tp, {50000, 0}, {50010, 0});
    tp.groups[outerClose].contains.push_back(innerFar);
    tp.groups[innerFar].inside.push_back(outerClose);

    cam::optimizeTravel(tp);

    BOOST_TEST(tp.segments.size() == 2u);
    if (tp.segments.size() == 2u) {
        BOOST_TEST(tp.segments[0].groupIndex == innerFar);
        BOOST_TEST(tp.segments[1].groupIndex == outerClose);
    }
}

// Sequencing starts from where the head ACTUALLY is, which is the machine's
// own origin in work space -- the point the canvas draws its marker at, and
// not necessarily work (0,0). MachineController passes
// machineOriginMarker().home; defaulting it meant that on a machine homing to
// any corner but the canvas's top-left the job opened with a full-bed rapid
// to the group FARTHEST from the head.
BOOST_AUTO_TEST_CASE(sequencing_starts_from_the_machines_own_origin)
{
    const auto firstGroupFrom = [](geometry::PointUm startAt) {
        cam::Toolpath tp;
        const std::uint32_t nearTopLeft = addLineGroup(tp, {100, 100}, {110, 110});
        const std::uint32_t nearBottomRight = addLineGroup(tp, {299000, 299000}, {299010, 299010});
        cam::optimizeTravel(tp, startAt);
        BOOST_REQUIRE(tp.segments.size() == 2u);
        return tp.segments[0].groupIndex == nearTopLeft ? QStringLiteral("topLeft")
             : tp.segments[0].groupIndex == nearBottomRight ? QStringLiteral("bottomRight")
             : QStringLiteral("neither");
    };

    BOOST_TEST(firstGroupFrom({0, 0}) == QStringLiteral("topLeft"));
    BOOST_TEST(firstGroupFrom({300000, 300000}) == QStringLiteral("bottomRight"));
}

// ToolpathGroup::fixedOrder is the generator saying "do not turn this
// around". Two things depend on it, and both are silent failures without it:
// a forced OperationParams::cutDirection, which a reversal undoes, and
// asymmetric start/end pauses, whose dwells would swap ends.
//
// The same geometry as a_group_is_reversed_when_its_far_end_is_closer -- the
// far end is sitting on the head -- so the ONLY reason it is not reversed
// here is the flag.
BOOST_AUTO_TEST_CASE(a_fixed_order_group_is_never_reversed)
{
    cam::Toolpath tp;
    addLineGroup(tp, {1000, 0}, {0, 0});
    tp.groups[0].fixedOrder = true;

    cam::optimizeTravel(tp);

    BOOST_TEST(tp.segments.size() == 1u);
    if (!tp.segments.empty()) BOOST_TEST(tp.segments[0].reversed == false);
}

// Only the REVERSAL is forbidden, not the sequencing: a fixed-order group
// still competes for its place in the order on the distance to its start.
BOOST_AUTO_TEST_CASE(fixed_order_still_sequences_by_distance)
{
    cam::Toolpath tp;
    const std::uint32_t far = addLineGroup(tp, {10000, 0}, {10010, 0});
    const std::uint32_t near = addLineGroup(tp, {100, 0}, {110, 0});
    tp.groups[far].fixedOrder = true;
    tp.groups[near].fixedOrder = true;

    cam::optimizeTravel(tp);

    BOOST_TEST_REQUIRE(tp.segments.size() == 2u);
    BOOST_TEST(tp.segments[0].groupIndex == near);
    BOOST_TEST(tp.segments[1].groupIndex == far);
}
