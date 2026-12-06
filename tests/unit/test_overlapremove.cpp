#define BOOST_TEST_MODULE overlapremove
#include <boost/test/included/unit_test.hpp>

#include "cam/planning/OverlapRemove.hpp"

#include <cmath>
#include <vector>

namespace {

cam::OverlapRemovalSettings on()
{
    cam::OverlapRemovalSettings s;
    s.enabled = true;
    return s;
}

// One group per call, so two calls are two different contours -- which is
// what this pass compares. Returns the group index.
std::uint32_t addGroup(cam::Toolpath& tp, OperationId op = 1)
{
    cam::ToolpathGroup group;
    group.sourceOperation = op;
    tp.groups.push_back(group);
    return static_cast<std::uint32_t>(tp.groups.size() - 1);
}

void addLine(cam::Toolpath& tp, std::uint32_t group, geometry::PointUm a, geometry::PointUm b,
             std::uint16_t pass = 0)
{
    cam::SegmentRecord rec;
    rec.geom = cam::LineSeg{a, b};
    rec.groupIndex = group;
    rec.passIndex = pass;
    tp.segments.push_back(rec);
}

std::vector<cam::LineSeg> lines(const cam::Toolpath& tp)
{
    std::vector<cam::LineSeg> out;
    for (const cam::SegmentRecord& rec : tp.segments)
        if (const auto* l = std::get_if<cam::LineSeg>(&rec.geom)) out.push_back(*l);
    return out;
}

double totalLengthUm(const cam::Toolpath& tp)
{
    double sum = 0.0;
    for (const cam::LineSeg& l : lines(tp)) {
        const double dx = static_cast<double>(l.b.x - l.a.x);
        const double dy = static_cast<double>(l.b.y - l.a.y);
        sum += std::sqrt(dx * dx + dy * dy);
    }
    return sum;
}

} // namespace

// The feature itself: two parts butted along one edge. The edge is one
// segment of each contour, and exactly one of the two survives.
BOOST_AUTO_TEST_CASE(a_shared_edge_is_cut_once)
{
    cam::Toolpath tp;
    const std::uint32_t left = addGroup(tp);
    addLine(tp, left, {0, 0}, {10000, 0});
    addLine(tp, left, {10000, 0}, {10000, 10000}); // the shared edge
    addLine(tp, left, {10000, 10000}, {0, 10000});
    addLine(tp, left, {0, 10000}, {0, 0});

    const std::uint32_t right = addGroup(tp);
    addLine(tp, right, {10000, 0}, {20000, 0});
    addLine(tp, right, {20000, 0}, {20000, 10000});
    addLine(tp, right, {20000, 10000}, {10000, 10000});
    addLine(tp, right, {10000, 10000}, {10000, 0}); // the same line, written backwards

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 7u);
    BOOST_TEST(tp.overlapRemoval.segmentsRemoved == 1u);
    BOOST_TEST(tp.overlapRemoval.segmentsTrimmed == 0u);
    BOOST_TEST(tp.overlapRemoval.removedLengthUm == 10000.0, boost::test_tools::tolerance(1.0));
}

// Opposite direction is still the same line: an exporter's winding order is
// not a reason to burn an edge twice.
BOOST_AUTO_TEST_CASE(direction_does_not_matter)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {10000, 0}, {0, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 1u);
}

// Partial overlap: the part already burned is cut out and the rest is kept,
// with the surviving end left exactly where it was.
BOOST_AUTO_TEST_CASE(a_partial_overlap_is_trimmed_not_dropped)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {6000, 0}, {16000, 0});

    cam::removeOverlappingLines(tp, on());

    const auto kept = lines(tp);
    BOOST_TEST(kept.size() == 2u);
    if (kept.size() == 2u) {
        BOOST_TEST(kept[0].a == (geometry::PointUm{0, 0}));
        BOOST_TEST(kept[0].b == (geometry::PointUm{10000, 0}));
        BOOST_TEST(kept[1].a == (geometry::PointUm{10000, 0}));
        BOOST_TEST(kept[1].b == (geometry::PointUm{16000, 0}));
    }
    BOOST_TEST(tp.overlapRemoval.segmentsTrimmed == 1u);
    BOOST_TEST(tp.overlapRemoval.segmentsRemoved == 0u);
}

// A line crossing the middle of an already-burned one keeps BOTH ends: the
// covered span is punched out, not the whole segment.
BOOST_AUTO_TEST_CASE(a_middle_overlap_leaves_two_fragments)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {4000, 0}, {6000, 0});
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    const auto kept = lines(tp);
    BOOST_TEST(kept.size() == 3u);
    if (kept.size() == 3u) {
        BOOST_TEST(kept[1].a == (geometry::PointUm{0, 0}));
        BOOST_TEST(kept[1].b == (geometry::PointUm{4000, 0}));
        BOOST_TEST(kept[2].a == (geometry::PointUm{6000, 0}));
        BOOST_TEST(kept[2].b == (geometry::PointUm{10000, 0}));
    }
}

// Three parts in a row: the shared edges go once each, not once in total --
// the pass compares against what is KEPT, so the second part's trimmed
// survivor still covers the third part's edge.
BOOST_AUTO_TEST_CASE(three_collinear_copies_leave_one_burn)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 1u);
    BOOST_TEST(tp.overlapRemoval.segmentsRemoved == 2u);
}

// Tolerance is a MILLIMETRE distance between the lines, and it is a real
// threshold on both sides of itself.
BOOST_AUTO_TEST_CASE(tolerance_decides_what_counts_as_the_same_line)
{
    cam::OverlapRemovalSettings s = on();
    s.toleranceMm = 0.05; // 50um

    cam::Toolpath inside;
    addLine(inside, addGroup(inside), {0, 0}, {10000, 0});
    addLine(inside, addGroup(inside), {0, 40}, {10000, 40});
    cam::removeOverlappingLines(inside, s);
    BOOST_TEST(lines(inside).size() == 1u);

    cam::Toolpath outside;
    addLine(outside, addGroup(outside), {0, 0}, {10000, 0});
    addLine(outside, addGroup(outside), {0, 60}, {10000, 60});
    cam::removeOverlappingLines(outside, s);
    BOOST_TEST(lines(outside).size() == 2u);
}

// Two lines that merely cross, and two that are parallel but far apart, are
// untouched -- there is no overlap to remove in either.
BOOST_AUTO_TEST_CASE(crossing_and_parallel_lines_are_left_alone)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 5000}, {10000, 5000});
    addLine(tp, addGroup(tp), {5000, 0}, {5000, 10000});
    addLine(tp, addGroup(tp), {0, 9000}, {10000, 9000});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 3u);
    BOOST_TEST(tp.overlapRemoval.removedLengthUm == 0.0);
}

// Diagonals work the same way, which is the case the grid index is easiest
// to get wrong (a long segment crosses many cells).
BOOST_AUTO_TEST_CASE(a_shared_diagonal_edge_is_cut_once)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {100000, 100000});
    addLine(tp, addGroup(tp), {100000, 100000}, {0, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 1u);
}

// A SECOND PASS IS NOT AN OVERLAP. `passes = 2` on a thick cut means the
// line is traced twice on purpose.
BOOST_AUTO_TEST_CASE(passes_of_one_operation_are_never_merged)
{
    cam::Toolpath tp;
    const std::uint32_t a = addGroup(tp);
    const std::uint32_t b = addGroup(tp);
    addLine(tp, a, {0, 0}, {10000, 0}, 0);
    addLine(tp, b, {0, 0}, {10000, 0}, 0); // same pass, different contour: removed
    addLine(tp, a, {0, 0}, {10000, 0}, 1);
    addLine(tp, b, {0, 0}, {10000, 0}, 1); // same again, one pass later

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 2u);
    BOOST_TEST(tp.overlapRemoval.segmentsRemoved == 2u);
}

// SCORE THEN CUT. Two operations deliberately burning the same line with
// different power survive as the two passes the user set up.
BOOST_AUTO_TEST_CASE(two_operations_on_one_line_are_never_merged)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp, /*op=*/1), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp, /*op=*/2), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 2u);
    BOOST_TEST(tp.overlapRemoval.removedLengthUm == 0.0);
}

// A contour that overlaps ITSELF is deliberate -- an overcut runs past its
// own start to close the cut cleanly -- so one group is never compared
// against itself.
BOOST_AUTO_TEST_CASE(a_contours_own_overcut_survives)
{
    cam::Toolpath tp;
    const std::uint32_t g = addGroup(tp);
    addLine(tp, g, {0, 0}, {10000, 0});
    addLine(tp, g, {10000, 0}, {10000, 10000});
    addLine(tp, g, {10000, 10000}, {0, 10000});
    addLine(tp, g, {0, 10000}, {0, 0});
    addLine(tp, g, {0, 0}, {2000, 0}); // the overcut, back over the first segment

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 5u);
    BOOST_TEST(tp.overlapRemoval.removedLengthUm == 0.0);
}

// Below the minimum-overlap threshold nothing is cut out: splitting a
// contour over a hair's width of shared line costs more travel than the cut
// it saves.
BOOST_AUTO_TEST_CASE(an_overlap_under_the_minimum_is_ignored)
{
    cam::OverlapRemovalSettings s = on();
    s.minOverlapMm = 0.5;

    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {9800, 0}, {20000, 0}); // 0.2mm of shared line

    cam::removeOverlappingLines(tp, s);

    BOOST_TEST(lines(tp).size() == 2u);
    BOOST_TEST(totalLengthUm(tp) == 20200.0, boost::test_tools::tolerance(1.0));
}

// What is left of a trimmed line is dropped when it is shorter than the
// fragment threshold, for the same reason.
BOOST_AUTO_TEST_CASE(a_leftover_stub_under_the_minimum_is_dropped)
{
    cam::OverlapRemovalSettings s = on();
    s.minOverlapMm = 0.1;
    s.minFragmentMm = 0.5;

    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {9800, 0}, {10000, 0}); // 0.2mm, fully covered anyway
    addLine(tp, addGroup(tp), {0, 0}, {10200, 0});    // 0.2mm would be left over

    cam::removeOverlappingLines(tp, s);

    BOOST_TEST(lines(tp).size() == 1u);
    BOOST_TEST(tp.overlapRemoval.segmentsRemoved == 2u);
}

// Disabled is a true no-op, including the report.
BOOST_AUTO_TEST_CASE(disabled_changes_nothing)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, cam::OverlapRemovalSettings{});

    BOOST_TEST(lines(tp).size() == 2u);
    BOOST_TEST(tp.overlapRemoval.segmentsRemoved == 0u);
    BOOST_TEST(tp.overlapRemoval.removedLengthUm == 0.0);
}

// Non-line segments pass through untouched and in order: a raster engraving
// is not something this pass has any opinion about.
BOOST_AUTO_TEST_CASE(other_segment_kinds_pass_through)
{
    cam::Toolpath tp;
    const std::uint32_t raster = addGroup(tp);
    cam::SegmentRecord rec;
    cam::RasterSeg seg;
    seg.origin = geometry::PointUm{1000, 1000};
    rec.geom = seg;
    rec.groupIndex = raster;
    tp.segments.push_back(rec);

    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});
    addLine(tp, addGroup(tp), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(tp.segments.size() == 2u);
    BOOST_TEST(std::holds_alternative<cam::RasterSeg>(tp.segments.front().geom));
}

// A pause belongs to the cut it brackets. When the cut it bracketed is gone
// because every millimetre of it was already burned, the pause goes with it
// rather than parking the head somewhere for a second.
BOOST_AUTO_TEST_CASE(pauses_of_an_emptied_contour_are_dropped)
{
    cam::Toolpath tp;
    const std::uint32_t first = addGroup(tp);
    addLine(tp, first, {0, 0}, {10000, 0});

    const std::uint32_t copy = addGroup(tp);
    cam::SegmentRecord dwell;
    dwell.geom = cam::DwellSeg{geometry::PointUm{0, 0}, 500.0};
    dwell.groupIndex = copy;
    tp.segments.push_back(dwell);
    addLine(tp, copy, {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(tp.segments.size() == 1u);
    BOOST_TEST(std::holds_alternative<cam::LineSeg>(tp.segments.front().geom));
}

// And when the contour survives shorter, its start pause moves to where the
// cut now begins instead of to where it used to.
BOOST_AUTO_TEST_CASE(a_start_pause_follows_the_trimmed_start)
{
    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {0, 0}, {4000, 0});

    const std::uint32_t trimmed = addGroup(tp);
    cam::SegmentRecord dwell;
    dwell.geom = cam::DwellSeg{geometry::PointUm{0, 0}, 500.0};
    dwell.groupIndex = trimmed;
    tp.segments.push_back(dwell);
    addLine(tp, trimmed, {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(tp.segments.size() == 3u);
    if (tp.segments.size() == 3u) {
        const auto* moved = std::get_if<cam::DwellSeg>(&tp.segments[1].geom);
        BOOST_TEST(moved != nullptr);
        if (moved) BOOST_TEST(moved->at == (geometry::PointUm{4000, 0}));
    }
}

// Nothing is ever emptied completely: the FIRST copy of a line is always the
// one kept, so a document made entirely of stacked duplicates still burns.
BOOST_AUTO_TEST_CASE(the_job_can_never_be_emptied)
{
    cam::Toolpath tp;
    for (int i = 0; i < 20; ++i)
        addLine(tp, addGroup(tp), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(tp, on());

    BOOST_TEST(lines(tp).size() == 1u);
}

// Collinearity must not depend on which segment was seen first or amplify a
// 1-2 um tilt over a 100 mm neighbour into a false rejection.
BOOST_AUTO_TEST_CASE(collinearity_is_symmetric_for_short_segment_on_long_edge)
{
    cam::Toolpath longFirst;
    addLine(longFirst, addGroup(longFirst), {0, 0}, {100000, 0});
    addLine(longFirst, addGroup(longFirst), {50000, 0}, {51000, 2}); // 2 um off, well inside 50 um
    cam::removeOverlappingLines(longFirst, on());
    BOOST_TEST(lines(longFirst).size() == 1u);
    BOOST_TEST(longFirst.overlapRemoval.segmentsRemoved == 1u);

    cam::Toolpath shortFirst;
    addLine(shortFirst, addGroup(shortFirst), {50000, 0}, {51000, 2});
    addLine(shortFirst, addGroup(shortFirst), {0, 0}, {100000, 0});
    cam::removeOverlappingLines(shortFirst, on());
    BOOST_TEST(lines(shortFirst).size() == 3u);
    BOOST_TEST(shortFirst.overlapRemoval.segmentsTrimmed == 1u);
    BOOST_TEST(shortFirst.overlapRemoval.removedLengthUm == 1000.0,
               boost::test_tools::tolerance(5.0));
}

// A tiny segment crossing a long line at a steep angle stays within tolUm at
// both ends, but it is NOT parallel and must never punch a notch out of the
// line it crosses.
BOOST_AUTO_TEST_CASE(tiny_crossing_segment_does_not_notch_long_line)
{
    cam::OverlapRemovalSettings s = on();
    s.minOverlapMm = 0.0;
    s.minFragmentMm = 0.0;

    cam::Toolpath tp;
    addLine(tp, addGroup(tp), {5000, 4970}, {5000, 5030}); // 60 um vertical crossing
    addLine(tp, addGroup(tp), {0, 5000}, {10000, 5000});

    cam::removeOverlappingLines(tp, s);

    BOOST_TEST(lines(tp).size() == 2u);
    BOOST_TEST(tp.overlapRemoval.removedLengthUm == 0.0);
}

// Short contiguous pieces covering a shared edge must merge BEFORE the
// minimum-overlap threshold is checked, and a short segment covered in full
// (such as a flattened curve chord on a shared arc) is dropped whole.
BOOST_AUTO_TEST_CASE(subdivided_pieces_merge_and_fully_covered_short_chords_drop)
{
    cam::OverlapRemovalSettings s = on();
    s.minOverlapMm = 0.5;

    cam::Toolpath subdivided;
    const std::uint32_t g1 = addGroup(subdivided);
    for (int i = 0; i < 10; ++i)
        addLine(subdivided, g1, {i * 200, 0}, {(i + 1) * 200, 0}); // 10 x 0.2 mm = 2.0 mm
    addLine(subdivided, addGroup(subdivided), {0, 0}, {10000, 0});

    cam::removeOverlappingLines(subdivided, s);

    const auto kept = lines(subdivided);
    BOOST_REQUIRE_EQUAL(kept.size(), 11u);
    BOOST_TEST(kept.back().a == (geometry::PointUm{2000, 0}));
    BOOST_TEST(kept.back().b == (geometry::PointUm{10000, 0}));

    cam::Toolpath shortChord;
    addLine(shortChord, addGroup(shortChord), {0, 0}, {300, 0}); // 0.3 mm < 0.5 mm
    addLine(shortChord, addGroup(shortChord), {0, 0}, {300, 0});
    cam::removeOverlappingLines(shortChord, s);
    BOOST_TEST(lines(shortChord).size() == 1u);
    BOOST_TEST(shortChord.overlapRemoval.segmentsRemoved == 1u);
}

// Removing an interior edge from a closed contour rotates the remaining chain
// past the gap so TravelOptimize does not insert an avoidable rapid across the
// part, while respecting fixedOrder when authored start/end must stay put.
BOOST_AUTO_TEST_CASE(closed_contour_with_removed_middle_edge_rotates_to_stay_contiguous)
{
    auto buildPair = [](bool fixedOrder) {
        cam::Toolpath tp;
        addLine(tp, addGroup(tp), {10000, 0}, {10000, 10000});

        const std::uint32_t sq = addGroup(tp);
        tp.groups[sq].closed = true;
        tp.groups[sq].fixedOrder = fixedOrder;
        addLine(tp, sq, {20000, 10000}, {10000, 10000}); // seg 0
        addLine(tp, sq, {10000, 10000}, {10000, 0});     // seg 1 (shared, removed)
        addLine(tp, sq, {10000, 0}, {20000, 0});         // seg 2
        addLine(tp, sq, {20000, 0}, {20000, 10000});     // seg 3
        cam::removeOverlappingLines(tp, on());
        return tp;
    };

    const cam::Toolpath rotated = buildPair(/*fixedOrder=*/false);
    const auto rotLines = lines(rotated);
    BOOST_REQUIRE_EQUAL(rotLines.size(), 4u);
    // Group 1's three surviving segments are contiguous: seg 2 -> seg 3 -> seg 0.
    BOOST_TEST(rotLines[1].b == rotLines[2].a);
    BOOST_TEST(rotLines[2].b == rotLines[3].a);

    const cam::Toolpath fixed = buildPair(/*fixedOrder=*/true);
    const auto fixedLines = lines(fixed);
    BOOST_REQUIRE_EQUAL(fixedLines.size(), 4u);
    // fixedOrder keeps seg 0 first even though it leaves a gap before seg 2.
    BOOST_TEST(fixedLines[1].a == (geometry::PointUm{20000, 10000}));
}
