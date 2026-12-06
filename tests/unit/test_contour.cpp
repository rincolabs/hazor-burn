#define BOOST_TEST_MODULE contour
#include <boost/test/included/unit_test.hpp>

#include "geometry/Contour.hpp"
#include "geometry/Offset.hpp"

#include <algorithm>
#include <vector>

// Contour roles and the kerf that depends on them -- P-17/P-19 of the 2026-11
// layer/group/path study, phase 4 items 22, 23 and 26.
//
// The kerf cases are a CHARACTERISATION, written before the fix: a ring -- an
// outer contour with a hole in it, 20 mm across with a 10 mm hole -- cut with
// kerf, measured in BOTH winding senses, since the two are the same part and
// differ only in how the file happened to wind the hole. Each carries a
// NEGATIVE CONTROL performing the pre-fix call (geometry::offsetPath with one
// Outward direction, which is what ToolpathBuilder did for every closed
// contour) and asserts it is wrong -- test_vector_structure.cpp's convention.
//
// WHAT THE CHARACTERISATION FOUND, and it corrects the study: P-19 supposed
// the error was winding-dependent, so present in half of files by accident.
// It is not. Clipper2 normalises each group against its lowest path's
// orientation, and offsetPath hands it one loop per group, so `Outward` grows
// every closed contour however it was wound -- see
// the_pre_fix_offset_grew_every_hole_in_either_winding below. The error is
// unconditional, and its magnitude is TWO KERFS on a hole's finished
// diameter: the cut loop lands a kerf too wide, and the beam then eats
// another half kerf outward on each side.

namespace {

constexpr units::Micron kOuter = 20000;   // 20 mm
constexpr units::Micron kHole = 10000;    // 10 mm
constexpr units::Micron kHalfKerf = 100;  // a 0.2 mm beam

// A square loop centred on the origin. `positive` selects the winding: the
// vertex order is reversed for the negative one, which is the only difference
// between the two ring fixtures below.
void appendSquare(geometry::Path& path, units::Micron size, bool positive)
{
    const units::Micron h = size / 2;
    std::vector<geometry::PointUm> corners = {
        {-h, -h}, {h, -h}, {h, h}, {-h, h},
    };
    if (!positive)
        std::reverse(corners.begin(), corners.end());

    path.moveTo(corners[0]);
    for (std::size_t i = 1; i < corners.size(); ++i)
        path.lineTo(corners[i]);
    path.close();
}

// Outer contour always positively wound; `holePositive` decides whether the
// hole runs against it (the usual file) or with it (the even-odd file that
// promises nothing).
geometry::Path ring(bool holePositive)
{
    geometry::Path path;
    appendSquare(path, kOuter, /*positive=*/true);
    appendSquare(path, kHole, holePositive);
    return path;
}

geometry::RectUm boundsOfSubpath(const geometry::Path& path,
                                 const geometry::Path::SubpathRange& range)
{
    geometry::RectUm bounds;
    for (std::size_t i = range.begin; i < range.end; ++i) {
        const geometry::PathElement& command = path.commands()[i];
        if (command.type != geometry::PathElementType::MoveTo
            && command.type != geometry::PathElementType::LineTo)
            continue;
        const geometry::RectUm vertex =
            geometry::RectUm::fromPoints(command.point, command.point);
        bounds = bounds.isEmpty() ? vertex : bounds.united(vertex);
    }
    return bounds;
}

// The width of the SMALLEST loop in `path` -- the hole, in every fixture
// here. Measured rather than indexed because an offset may re-emit loops in
// a different order, or split one into several.
units::Micron smallestLoopWidth(const geometry::Path& path)
{
    units::Micron smallest = 0;
    for (const auto& range : path.subpaths()) {
        const geometry::RectUm bounds = boundsOfSubpath(path, range);
        if (bounds.isEmpty()) continue;
        if (smallest == 0 || bounds.width() < smallest)
            smallest = bounds.width();
    }
    return smallest;
}

units::Micron largestLoopWidth(const geometry::Path& path)
{
    units::Micron largest = 0;
    for (const auto& range : path.subpaths()) {
        const geometry::RectUm bounds = boundsOfSubpath(path, range);
        largest = std::max(largest, bounds.width());
    }
    return largest;
}

} // namespace

// ── Item 23: the roles themselves ──────────────────────────────────────────

// Under even-odd, nesting depth alone decides -- which is the case that makes
// orientation useless as a test, because such a file is free to wind its
// holes either way. Both fixtures must give the same answer.
BOOST_AUTO_TEST_CASE(even_odd_reads_nesting_depth_whatever_the_winding)
{
    for (const bool holePositive : {true, false}) {
        BOOST_TEST_CONTEXT("holePositive=" << holePositive) {
            const auto roles = geometry::deriveContourRoles(ring(holePositive),
                                                            /*evenOdd=*/true);
            BOOST_REQUIRE_EQUAL(roles.size(), 2u);
            BOOST_TEST((roles[0] == geometry::ContourRole::Outer));
            BOOST_TEST((roles[1] == geometry::ContourRole::Hole));
        }
    }
}

// Under nonzero the inner loop has to run AGAINST its container to be a hole,
// which is how every authoring tool writes one. A loop wound the same way is
// an island inside filled material, not a hole -- there is no correct kerf
// direction for it, and Outer is the one that keeps the enclosing part at its
// drawn size.
BOOST_AUTO_TEST_CASE(nonzero_requires_the_hole_to_run_against_its_container)
{
    const auto opposed = geometry::deriveContourRoles(ring(/*holePositive=*/false),
                                                      /*evenOdd=*/false);
    BOOST_REQUIRE_EQUAL(opposed.size(), 2u);
    BOOST_TEST((opposed[1] == geometry::ContourRole::Hole));

    const auto aligned = geometry::deriveContourRoles(ring(/*holePositive=*/true),
                                                      /*evenOdd=*/false);
    BOOST_REQUIRE_EQUAL(aligned.size(), 2u);
    BOOST_TEST((aligned[1] == geometry::ContourRole::Outer));
}

// A single contour is never a hole, however it is wound -- there is nothing
// for it to be inside of.
BOOST_AUTO_TEST_CASE(a_lone_contour_is_always_outer)
{
    for (const bool positive : {true, false}) {
        geometry::Path path;
        appendSquare(path, kOuter, positive);
        const auto roles = geometry::deriveContourRoles(path, /*evenOdd=*/true);
        BOOST_REQUIRE_EQUAL(roles.size(), 1u);
        BOOST_TEST((roles[0] == geometry::ContourRole::Outer));
    }
}

// Two side-by-side contours are two parts, not a part with a hole.
BOOST_AUTO_TEST_CASE(disjoint_contours_are_both_outer)
{
    geometry::Path path;
    path.moveTo({0, 0});
    path.lineTo({1000, 0});
    path.lineTo({1000, 1000});
    path.close();
    path.moveTo({5000, 0});
    path.lineTo({6000, 0});
    path.lineTo({6000, 1000});
    path.close();

    const auto roles = geometry::deriveContourRoles(path, /*evenOdd=*/true);
    BOOST_REQUIRE_EQUAL(roles.size(), 2u);
    BOOST_TEST((roles[0] == geometry::ContourRole::Outer));
    BOOST_TEST((roles[1] == geometry::ContourRole::Outer));
}

// Depth 2 is solid again: a part, a hole in it, and an island in the hole.
BOOST_AUTO_TEST_CASE(nesting_two_deep_is_solid_again)
{
    geometry::Path path;
    appendSquare(path, 30000, true);
    appendSquare(path, 20000, false);
    appendSquare(path, 10000, true);

    const auto roles = geometry::deriveContourRoles(path, /*evenOdd=*/true);
    BOOST_REQUIRE_EQUAL(roles.size(), 3u);
    BOOST_TEST((roles[0] == geometry::ContourRole::Outer));
    BOOST_TEST((roles[1] == geometry::ContourRole::Hole));
    BOOST_TEST((roles[2] == geometry::ContourRole::Outer));
}

// An open subpath bounds no area, so it is never a hole -- and the returned
// vector still has one entry per subpath, which is what lets a caller index
// it against path.subpaths().
BOOST_AUTO_TEST_CASE(roles_are_one_per_subpath_including_open_ones)
{
    geometry::Path path;
    appendSquare(path, kOuter, true);
    appendSquare(path, kHole, false);
    path.moveTo({-1000, 0});
    path.lineTo({1000, 0});   // an engraving line across the hole, left open

    const auto roles = geometry::deriveContourRoles(path, /*evenOdd=*/true);
    BOOST_REQUIRE_EQUAL(roles.size(), 3u);
    BOOST_TEST((roles[1] == geometry::ContourRole::Hole));
    BOOST_TEST((roles[2] == geometry::ContourRole::Outer));
}

// ── Item 22/26: the kerf, in both winding senses ───────────────────────────

// The characterisation, and the fix. The part is 20 mm across with a 10 mm
// hole; a 0.2 mm beam means every edge moves 0.1 mm, so the finished hole has
// to measure 10 mm whichever way the file wound it -- which means the CUT
// circle is 9.8 mm, since the beam then eats 0.1 mm outward from it on each
// side.
BOOST_AUTO_TEST_CASE(kerf_shrinks_a_hole_in_either_winding_sense)
{
    const units::Micron expectedHole = kHole - 2 * kHalfKerf;   // 9800
    const units::Micron expectedOuter = kOuter + 2 * kHalfKerf; // 20200

    for (const bool holePositive : {false, true}) {
        BOOST_TEST_CONTEXT("holePositive=" << holePositive) {
            const geometry::Path source = ring(holePositive);
            const auto roles = geometry::deriveContourRoles(source, /*evenOdd=*/true);
            const geometry::Path kerfed =
                geometry::offsetContours(source, kHalfKerf, roles);

            BOOST_TEST(smallestLoopWidth(kerfed) == expectedHole);
            BOOST_TEST(largestLoopWidth(kerfed) == expectedOuter);
        }
    }
}

// The negative control, and the actual shape of P-19 -- which is WORSE than
// the study's reading of it.
//
// The study supposed the error was winding-dependent: offsetPath inflates
// along each loop's normal, the normal follows the authored orientation, so a
// hole would come out right or wrong by accident. It is not. Clipper2
// normalises a group against its lowest path's orientation
// (clipper.offset.cpp's `is_reversed`), and offsetPath hands it one loop per
// group, so `Outward` means GROW for every closed contour however it was
// wound. Both fixtures below therefore grow the hole, and the error is
// unconditional: present in every file, not half of them.
BOOST_AUTO_TEST_CASE(the_pre_fix_offset_grew_every_hole_in_either_winding)
{
    const geometry::Path opposed = geometry::offsetPath(
        ring(/*holePositive=*/false), kHalfKerf, geometry::OffsetDirection::Outward);
    const geometry::Path aligned = geometry::offsetPath(
        ring(/*holePositive=*/true), kHalfKerf, geometry::OffsetDirection::Outward);

    // Winding makes no difference -- that is the correction to the diagnosis.
    BOOST_TEST(smallestLoopWidth(opposed) == smallestLoopWidth(aligned));
    // And both are GROWN where they had to shrink: the cut loop ends up
    // 2 * kHalfKerf too wide, so after the beam eats kHalfKerf outward on
    // each side the finished hole is 4 * kHalfKerf -- two whole kerfs --
    // oversize.
    BOOST_TEST(smallestLoopWidth(opposed) == kHole + 2 * kHalfKerf);
    BOOST_TEST(smallestLoopWidth(opposed) - (kHole - 2 * kHalfKerf) == 4 * kHalfKerf);
}

// With no roles supplied, every contour takes the fallback -- so a plain
// single-contour object, which is most of them, behaves exactly as before.
BOOST_AUTO_TEST_CASE(an_empty_role_list_falls_back)
{
    geometry::Path square;
    appendSquare(square, kOuter, /*positive=*/true);

    const geometry::Path grown = geometry::offsetContours(square, kHalfKerf, {});
    BOOST_TEST(largestLoopWidth(grown) == kOuter + 2 * kHalfKerf);

    const geometry::Path shrunk = geometry::offsetContours(
        square, kHalfKerf, {}, geometry::ContourRole::Hole);
    BOOST_TEST(largestLoopWidth(shrunk) == kOuter - 2 * kHalfKerf);
}

// A negatively-wound lone contour still GROWS when asked to -- the point of
// normalising against the measured signed area rather than trusting the
// delta's sign.
BOOST_AUTO_TEST_CASE(outer_grows_whatever_the_winding)
{
    for (const bool positive : {true, false}) {
        BOOST_TEST_CONTEXT("positive=" << positive) {
            geometry::Path square;
            appendSquare(square, kOuter, positive);
            const geometry::Path grown = geometry::offsetContours(
                square, kHalfKerf, {geometry::ContourRole::Outer});
            BOOST_TEST(largestLoopWidth(grown) == kOuter + 2 * kHalfKerf);
        }
    }
}

// An open subpath has no inside, so kerf does not apply to it -- it must come
// through untouched rather than being closed or offset
// (CAM-ARCHITECTURE.md §G.5's kerf_offset_closed_open).
BOOST_AUTO_TEST_CASE(open_subpaths_pass_through_offset_contours_unchanged)
{
    geometry::Path path;
    appendSquare(path, kOuter, true);
    path.moveTo({-1000, 0});
    path.lineTo({1000, 0});

    const geometry::Path kerfed = geometry::offsetContours(
        path, kHalfKerf, {geometry::ContourRole::Outer, geometry::ContourRole::Outer});

    const auto ranges = kerfed.subpaths();
    BOOST_REQUIRE_EQUAL(ranges.size(), 2u);
    const auto& openRange = ranges[1];
    BOOST_TEST(!openRange.closed);
    const geometry::RectUm bounds = boundsOfSubpath(kerfed, openRange);
    BOOST_TEST(bounds.left == -1000);
    BOOST_TEST(bounds.right == 1000);
}

// A hole small enough to be consumed by its own kerf vanishes cleanly --
// "nothing left to cut", not a crash and not a garbage loop.
BOOST_AUTO_TEST_CASE(an_oversized_kerf_collapses_a_hole_cleanly)
{
    geometry::Path path;
    appendSquare(path, kOuter, true);
    appendSquare(path, 100, false);   // 0.1 mm hole

    const auto roles = geometry::deriveContourRoles(path, /*evenOdd=*/true);
    const geometry::Path kerfed = geometry::offsetContours(path, 500, roles);

    // Only the outer contour survives.
    BOOST_TEST(kerfed.subpaths().size() == 1u);
    BOOST_TEST(largestLoopWidth(kerfed) == kOuter + 1000);
}

// offsetPath's own behaviour must NOT have changed -- generateOffsetFill is
// its other caller, and it is pinned here so a later edit cannot quietly
// redefine the function under it.
//
// What it does: ONE direction for every closed subpath, winding ignored. So a
// ring offset `Inward` closes from both sides -- the outline shrinks AND the
// hole shrinks. That is also a real limitation of Offset Fill on a ringed
// part (the inset contours march into the hole instead of away from it), but
// it is a separate defect from P-19, in a different stage, and is recorded
// here rather than changed as a side effect of the kerf fix.
BOOST_AUTO_TEST_CASE(offset_path_applies_one_direction_to_every_contour)
{
    const geometry::Path inward = geometry::offsetPath(
        ring(/*holePositive=*/false), 500, geometry::OffsetDirection::Inward);

    BOOST_TEST(largestLoopWidth(inward) == kOuter - 1000);   // outline shrank
    BOOST_TEST(smallestLoopWidth(inward) == kHole - 1000);   // ...and so did the hole

    // offsetContours over the same ring is the contrast: the two contours
    // move in OPPOSITE directions, which is what kerf needs.
    const auto roles = geometry::deriveContourRoles(ring(/*holePositive=*/false),
                                                    /*evenOdd=*/true);
    const geometry::Path kerfed =
        geometry::offsetContours(ring(/*holePositive=*/false), 500, roles);
    BOOST_TEST(largestLoopWidth(kerfed) == kOuter + 1000);
    BOOST_TEST(smallestLoopWidth(kerfed) == kHole - 1000);
}
