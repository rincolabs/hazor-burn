#define BOOST_TEST_MODULE object_array
#include <boost/test/included/unit_test.hpp>

#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "operations/OperationStore.hpp"
#include "transform/ObjectArray.hpp"

#include <QImage>
#include <algorithm>
#include <cmath>
#include <limits>
#include <ostream>
#include <unordered_map>
#include <vector>

namespace objarray {
inline std::ostream& operator<<(std::ostream& os, Kind kind)
{
    switch (kind) {
    case Kind::Grid:   return os << "Grid";
    case Kind::Radial: return os << "Radial";
    }
    return os << static_cast<int>(kind);
}

inline std::ostream& operator<<(std::ostream& os, Fit fit)
{
    switch (fit) {
    case Fit::Ok:      return os << "Ok";
    case Fit::Clamped: return os << "Clamped";
    case Fit::NoRoom:  return os << "NoRoom";
    case Fit::Overflows: return os << "Overflows";
    }
    return os << static_cast<int>(fit);
}
} // namespace objarray

namespace {

std::unique_ptr<LayerTreeNode> makeLeaf(const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Layer;
    node->name = name;
    node->layer = std::make_shared<Layer>();
    node->layer->owner = node.get();
    node->layer->cpuImage = QImage(16, 16, QImage::Format_RGBA8888);
    node->layer->cpuImage.fill(Qt::transparent);
    return node;
}

std::unique_ptr<LayerTreeNode> makeGroup(LayerTreeNode::GroupRole role,
                                         const QString& name)
{
    auto node = std::make_unique<LayerTreeNode>();
    node->type = LayerTreeNode::Type::Group;
    node->groupRole = role;
    node->name = name;
    return node;
}

void adopt(LayerTreeNode& parent, std::unique_ptr<LayerTreeNode> child)
{
    child->parent = &parent;
    parent.children.push_back(std::move(child));
}

void mintMissingIds(Document& doc, LayerTreeNode& root)
{
    if (root.id == kInvalidObjectId)
        root.id = doc.allocateObjectId();
    for (auto& child : root.children) {
        if (child)
            mintMissingIds(doc, *child);
    }
}

Operation makeOp(OperationId id, OperationProcess process, OperationMode mode,
                 const std::vector<ObjectId>& objects)
{
    Operation op;
    op.id = id;
    op.process = process;
    op.mode = mode;
    for (ObjectId obj : objects)
        op.objects.push_back(ObjectRef{obj});
    return op;
}

// Boost's tolerance() is RELATIVE, so it degenerates into exact equality the
// moment the expected value is zero -- and a radial offset taken through half a
// turn is radius * sin(M_PI) = 6e-15, not 0. Coordinates expected to VANISH are
// therefore checked against an absolute millimetre epsilon. (Angles are not:
// i * stepDeg is exact arithmetic, never a trig result.)
bool isZeroMm(double mm)
{
    return std::abs(mm) < 1e-9;
}

bool containsRef(const std::vector<ObjectRef>& refs, ObjectId id)
{
    return std::any_of(refs.begin(), refs.end(),
                       [id](const ObjectRef& r) { return r.id == id; });
}

} // namespace

// ── objarray::buildPlan ─────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(grid_fills_rows_first_with_partial_last_row)
{
    objarray::Params params;
    params.count = 8;
    params.grid.gapMm = 5.0;

    // Cell 20x10 mm, pitch 25x15 mm. Width 80 mm fits floor((80+5)/25) = 3 cols.
    // 8 parts -> 3 rows (3, 3, 2).
    const objarray::Plan plan = objarray::buildPlan(params, QSizeF(20.0, 10.0), QSizeF(80.0, 100.0), QPointF());

    BOOST_TEST(plan.fit == objarray::Fit::Ok);
    BOOST_TEST(plan.requested == 8);
    BOOST_TEST(plan.placed == 8);
    BOOST_TEST(plan.columns == 3);
    BOOST_TEST(plan.rows == 3);
    BOOST_TEST(!plan.isEmpty());
    BOOST_TEST(plan.copies() == 7);
    BOOST_REQUIRE(plan.parts.size() == 8u);

    // Source stays at (0, 0); last part is col 1, row 2 -> (25, 30).
    BOOST_TEST(plan.parts[0].offsetMm.x() == 0.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[0].offsetMm.y() == 0.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[2].offsetMm.x() == 50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[2].offsetMm.y() == 0.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[7].offsetMm.x() == 25.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[7].offsetMm.y() == 30.0, boost::test_tools::tolerance(1e-9));
    // A grid is translations only: anything else would spin the parts on the
    // sheet, and the consumer composes rotationDeg unconditionally.
    for (const objarray::Placement& part : plan.parts)
        BOOST_TEST(part.rotationDeg == 0.0, boost::test_tools::tolerance(1e-9));

    // Full width of 3 cols = 20 + 2*25 = 70; height of 3 rows = 10 + 2*15 = 40.
    BOOST_TEST(plan.totalMm.width() == 70.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.totalMm.height() == 40.0, boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(grid_zero_gap_and_exact_floating_fit)
{
    objarray::Params params;
    params.count = 5;
    params.grid.gapMm = 0.0;

    const objarray::Plan zeroGap =
        objarray::buildPlan(params, QSizeF(20.0, 15.0), QSizeF(100.0, 100.0), QPointF());
    BOOST_TEST(zeroGap.fit == objarray::Fit::Ok);
    BOOST_TEST(zeroGap.columns == 5);
    BOOST_TEST(zeroGap.rows == 1);
    BOOST_TEST(zeroGap.totalMm.width() == 100.0, boost::test_tools::tolerance(1e-9));

    // Exact IEEE-754 edge: 5 parts of 10.0 mm with 0.2 mm gap span 50.8 mm.
    // Without tolerance, (50.8 + 0.2) / 10.2 can floor to 4.
    params.grid.gapMm = 0.2;
    const objarray::Plan exact =
        objarray::buildPlan(params, QSizeF(10.0, 10.0), QSizeF(50.8, 10.0), QPointF());
    BOOST_TEST(exact.fit == objarray::Fit::Ok);
    BOOST_TEST(exact.columns == 5);
    BOOST_TEST(exact.placed == 5);
}

BOOST_AUTO_TEST_CASE(grid_clamps_to_budget_and_handles_no_room_for_copies)
{
    objarray::Params params;
    params.count = 20;
    params.grid.gapMm = 5.0;

    // 30x30 cell, pitch 35: budget 100x70 fits 3 cols (30+5+30+5+30 = 100) x
    // 2 rows (30+5+30 = 65) = 6 parts.
    const objarray::Plan clamped =
        objarray::buildPlan(params, QSizeF(30.0, 30.0), QSizeF(100.0, 70.0), QPointF());
    BOOST_TEST(clamped.fit == objarray::Fit::Clamped);
    BOOST_TEST(clamped.columns == 3);
    BOOST_TEST(clamped.rows == 2);
    BOOST_TEST(clamped.placed == 6);
    BOOST_TEST(clamped.copies() == 5);

    // Part wider than remaining budget still keeps the source as part 1.
    const objarray::Plan tight =
        objarray::buildPlan(params, QSizeF(50.0, 50.0), QSizeF(30.0, 30.0), QPointF());
    BOOST_TEST(tight.fit == objarray::Fit::Clamped);
    BOOST_TEST(tight.placed == 1);
    BOOST_TEST(tight.isEmpty());
    BOOST_TEST(tight.copies() == 0);
}

BOOST_AUTO_TEST_CASE(grid_negative_gap_zero_pitch_and_negative_pitch_stay_sane)
{
    objarray::Params params;
    params.count = 5;

    // Overlapping artwork with positive pitch: cell 10, gap -8 -> pitch 2.
    params.grid.gapMm = -8.0;
    const objarray::Plan overlap =
        objarray::buildPlan(params, QSizeF(10.0, 10.0), QSizeF(100.0, 100.0), QPointF());
    BOOST_TEST(overlap.fit == objarray::Fit::Ok);
    BOOST_TEST(overlap.placed == 5);
    BOOST_TEST(overlap.totalMm.width() == 18.0, boost::test_tools::tolerance(1e-9));

    // Zero pitch: copies stack on source, span equals cell size.
    params.grid.gapMm = -10.0;
    const objarray::Plan stacked =
        objarray::buildPlan(params, QSizeF(10.0, 10.0), QSizeF(100.0, 100.0), QPointF());
    BOOST_TEST(stacked.fit == objarray::Fit::Ok);
    BOOST_TEST(stacked.placed == 5);
    BOOST_TEST(stacked.totalMm.width() == 10.0, boost::test_tools::tolerance(1e-9));

    // Negative pitch (gap deeper than cell): totalMm must remain positive,
    // reporting the union span (10 + 4 * |-5| = 30), never a negative width.
    params.grid.gapMm = -15.0;
    const objarray::Plan negPitch =
        objarray::buildPlan(params, QSizeF(10.0, 10.0), QSizeF(100.0, 100.0), QPointF());
    BOOST_TEST(negPitch.fit == objarray::Fit::Ok);
    BOOST_TEST(negPitch.placed == 5);
    BOOST_TEST(negPitch.totalMm.width() == 30.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(negPitch.totalMm.height() == 10.0, boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(grid_tiny_positive_pitch_does_not_overflow_int)
{
    objarray::Params params;
    params.count = 2000;
    // Pitch = 1e-9 mm against a 10,000 mm budget would overflow int32 if
    // cellsThatFit() did not cap against `requested`.
    params.grid.gapMm = -10.0 + 1e-9;

    const objarray::Plan plan =
        objarray::buildPlan(params, QSizeF(10.0, 10.0), QSizeF(10000.0, 10000.0), QPointF());
    BOOST_TEST(plan.fit == objarray::Fit::Ok);
    BOOST_TEST(plan.placed == 2000);
    BOOST_TEST(plan.parts.size() == 2000u);
    BOOST_TEST(plan.totalMm.width() >= 10.0);
}

BOOST_AUTO_TEST_CASE(empty_cell_and_default_plan_report_zero_copies)
{
    objarray::Plan empty;
    BOOST_TEST(empty.isEmpty());
    BOOST_TEST(empty.copies() == 0);

    objarray::Params params;
    params.count = 5;
    const objarray::Plan noRoom =
        objarray::buildPlan(params, QSizeF(0.0, 10.0), QSizeF(100.0, 100.0), QPointF());
    BOOST_TEST(noRoom.fit == objarray::Fit::NoRoom);
    BOOST_TEST(noRoom.isEmpty());
    BOOST_TEST(noRoom.copies() == 0);

    params.kind = objarray::Kind::Radial;
    const objarray::Plan radialNoRoom =
        objarray::buildPlan(params, QSizeF(0.0, 0.0), QSizeF(100.0, 100.0), QPointF());
    BOOST_TEST(radialNoRoom.fit == objarray::Fit::NoRoom);
    BOOST_TEST(radialNoRoom.copies() == 0);
}

BOOST_AUTO_TEST_CASE(radial_full_turn_divides_by_count_and_rotates_about_the_pivot)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 4;
    params.radial.radiusMm = 50.0;
    params.radial.sweepDeg = 360.0;
    params.radial.rotateParts = true;

    // Parked well inside a 300 mm sheet so the ring has room all round and the
    // fit stays Ok -- this case is about the geometry, not the overflow check.
    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));

    BOOST_TEST(plan.kind == objarray::Kind::Radial);
    BOOST_TEST(plan.fit == objarray::Fit::Ok);
    BOOST_TEST(plan.placed == 4);
    BOOST_TEST(plan.copies() == 3);
    BOOST_REQUIRE(plan.parts.size() == 4u);
    // A full turn shares the circle out by COUNT, so nothing is stacked on the
    // source: 4 parts over 360 deg is every 90 deg, not every 120.
    BOOST_TEST(plan.stepDeg == 90.0, boost::test_tools::tolerance(1e-9));
    // Grid-only fields stay zero rather than claiming a meaningless 1x1.
    BOOST_TEST(plan.columns == 0);
    BOOST_TEST(plan.rows == 0);

    // The pivot is directly BELOW the cell's centre (Y is downward), which puts
    // the source at the top of the ring.
    BOOST_TEST(isZeroMm(plan.pivotMm.x()));
    BOOST_TEST(plan.pivotMm.y() == 50.0, boost::test_tools::tolerance(1e-9));

    // The source never moves and never turns.
    BOOST_TEST(isZeroMm(plan.parts[0].offsetMm.x()));
    BOOST_TEST(isZeroMm(plan.parts[0].offsetMm.y()));
    BOOST_TEST(plan.parts[0].rotationDeg == 0.0, boost::test_tools::tolerance(1e-9));

    // Quarter turn clockwise about a pivot 50 mm below: the centre lands level
    // with the pivot and 50 mm to its right.
    BOOST_TEST(plan.parts[1].offsetMm.x() == 50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[1].offsetMm.y() == 50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[1].rotationDeg == 90.0, boost::test_tools::tolerance(1e-9));

    // Half turn: straight through the pivot to the far side, two radii down.
    BOOST_TEST(isZeroMm(plan.parts[2].offsetMm.x()));
    BOOST_TEST(plan.parts[2].offsetMm.y() == 100.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[2].rotationDeg == 180.0, boost::test_tools::tolerance(1e-9));

    BOOST_TEST(plan.parts[3].offsetMm.x() == -50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[3].offsetMm.y() == 50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[3].rotationDeg == 270.0, boost::test_tools::tolerance(1e-9));

    // The turned copies stand in a box of their own: the 20x10 cell at 90 deg
    // spans 10 wide by 20 tall, so the ring reaches 55 mm either side of the
    // source's centre horizontally and from -5 to +105 vertically.
    BOOST_TEST(plan.totalMm.width() == 110.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.totalMm.height() == 110.0, boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(radial_partial_arc_puts_a_part_on_both_ends)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 5;
    params.radial.radiusMm = 40.0;
    params.radial.sweepDeg = 180.0;

    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(10.0, 10.0), QSizeF(400.0, 400.0), QPointF(150.0, 100.0));

    BOOST_TEST(plan.fit == objarray::Fit::Ok);
    BOOST_REQUIRE(plan.parts.size() == 5u);
    // An open arc divides by count-1, so the last part sits ON the 180 deg end
    // rather than one step short of it: 5 parts over 180 deg is every 45.
    BOOST_TEST(plan.stepDeg == 45.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[4].rotationDeg == 180.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(isZeroMm(plan.parts[4].offsetMm.x()));
    BOOST_TEST(plan.parts[4].offsetMm.y() == 80.0, boost::test_tools::tolerance(1e-9));

    // 45 deg round a 40 mm radius: (40 sin45, 40 (1 - cos45)).
    BOOST_TEST(plan.parts[1].offsetMm.x() == 28.2842712474619,
               boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[1].offsetMm.y() == 11.715728752538098,
               boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(radial_negative_sweep_runs_anti_clockwise)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 3;
    params.radial.radiusMm = 30.0;
    params.radial.sweepDeg = -180.0;

    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(10.0, 10.0), QSizeF(400.0, 400.0), QPointF(150.0, 100.0));

    BOOST_TEST(plan.stepDeg == -90.0, boost::test_tools::tolerance(1e-9));
    BOOST_REQUIRE(plan.parts.size() == 3u);
    // Mirror of the clockwise quarter turn: left of the pivot, not right.
    BOOST_TEST(plan.parts[1].offsetMm.x() == -30.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[1].offsetMm.y() == 30.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[1].rotationDeg == -90.0, boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(radial_upright_parts_still_travel_the_ring)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 4;
    params.radial.radiusMm = 50.0;
    params.radial.sweepDeg = 360.0;
    // A ring of identical tags: they go round, they do not turn.
    params.radial.rotateParts = false;

    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));

    BOOST_REQUIRE(plan.parts.size() == 4u);
    for (const objarray::Placement& part : plan.parts)
        BOOST_TEST(part.rotationDeg == 0.0, boost::test_tools::tolerance(1e-9));
    // The travel is unchanged -- only the orientation is.
    BOOST_TEST(plan.parts[1].offsetMm.x() == 50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.parts[1].offsetMm.y() == 50.0, boost::test_tools::tolerance(1e-9));

    // Every box stays 20x10, so the ring is wider (2*50 + 20) and no taller
    // than the turned one (2*50 + 10).
    BOOST_TEST(plan.totalMm.width() == 120.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.totalMm.height() == 110.0, boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(radial_zero_radius_spins_every_copy_in_place)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 4;
    params.radial.radiusMm = 0.0;
    params.radial.sweepDeg = 360.0;

    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));

    BOOST_TEST(plan.fit == objarray::Fit::Ok);
    BOOST_REQUIRE(plan.parts.size() == 4u);
    BOOST_TEST(isZeroMm(plan.pivotMm.y()));
    for (const objarray::Placement& part : plan.parts) {
        BOOST_TEST(isZeroMm(part.offsetMm.x()));
        BOOST_TEST(isZeroMm(part.offsetMm.y()));
    }
    BOOST_TEST(plan.parts[1].rotationDeg == 90.0, boost::test_tools::tolerance(1e-9));
    // A pinwheel: the 20x10 cell turned through a quarter is 10x20, so the
    // union of the four is square.
    BOOST_TEST(plan.totalMm.width() == 20.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.totalMm.height() == 20.0, boost::test_tools::tolerance(1e-9));
}

BOOST_AUTO_TEST_CASE(radial_overflow_reports_but_never_thins_the_ring)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 8;
    params.radial.radiusMm = 100.0;
    params.radial.sweepDeg = 360.0;

    // A 200 mm ring on a 100 mm sheet, measured from its corner: it leaves the
    // material on every side.
    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(100.0, 100.0), QPointF());

    BOOST_TEST(plan.fit == objarray::Fit::Overflows);
    // Overflows is a warning, not a clamp: a rosette missing three of its
    // petals is not a smaller rosette.
    BOOST_TEST(plan.placed == 8);
    BOOST_TEST(plan.requested == 8);
    BOOST_TEST(plan.copies() == 7);
    BOOST_TEST(plan.parts.size() == 8u);

    // The same ring with room around it is not a warning.
    const objarray::Plan roomy = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(600.0, 600.0), QPointF(290.0, 150.0));
    BOOST_TEST(roomy.fit == objarray::Fit::Ok);
    BOOST_TEST(roomy.placed == 8);
}

BOOST_AUTO_TEST_CASE(radial_array_of_one_is_inert_and_warns_about_nothing)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 1;
    // Wildly off the sheet, which is irrelevant: nothing is being added, so a
    // badly parked source is the user's business and not a warning.
    params.radial.radiusMm = 500.0;

    const objarray::Plan plan = objarray::buildPlan(
        params, QSizeF(10.0, 10.0), QSizeF(100.0, 100.0), QPointF());

    BOOST_TEST(plan.fit == objarray::Fit::Ok);
    BOOST_TEST(plan.placed == 1);
    BOOST_TEST(plan.stepDeg == 0.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.isEmpty());
    BOOST_TEST(plan.copies() == 0);
}

BOOST_AUTO_TEST_CASE(radial_negative_full_turn_and_clamped_inputs)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 4;
    params.radial.radiusMm = 50.0;
    params.radial.sweepDeg = -360.0;
    params.radial.rotateParts = true;

    const objarray::Plan ccw = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));
    BOOST_TEST(ccw.fit == objarray::Fit::Ok);
    BOOST_TEST(ccw.stepDeg == -90.0, boost::test_tools::tolerance(1e-9));
    BOOST_REQUIRE(ccw.parts.size() == 4u);
    BOOST_TEST(ccw.parts[1].offsetMm.x() == -50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(ccw.parts[1].offsetMm.y() == 50.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(ccw.parts[1].rotationDeg == -90.0, boost::test_tools::tolerance(1e-9));

    // Sweeps past +-360 clamp to a full turn; negative radius clamps to 0.
    params.radial.sweepDeg = 720.0;
    params.radial.radiusMm = -30.0;
    const objarray::Plan clamped = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));
    BOOST_TEST(clamped.stepDeg == 90.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(isZeroMm(clamped.pivotMm.y()));
    for (const objarray::Placement& part : clamped.parts) {
        BOOST_TEST(isZeroMm(part.offsetMm.x()));
        BOOST_TEST(isZeroMm(part.offsetMm.y()));
    }

    // Non-finite parameters never leak NaNs into the plan.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    params.radial.radiusMm = nan;
    params.radial.sweepDeg = nan;
    const objarray::Plan nonFinite = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));
    BOOST_TEST(nonFinite.placed == 4);
    BOOST_TEST(std::isfinite(nonFinite.stepDeg));
    BOOST_TEST(std::isfinite(nonFinite.totalMm.width()));
    BOOST_TEST(std::isfinite(nonFinite.totalMm.height()));
    for (const objarray::Placement& part : nonFinite.parts) {
        BOOST_TEST(std::isfinite(part.offsetMm.x()));
        BOOST_TEST(std::isfinite(part.offsetMm.y()));
        BOOST_TEST(std::isfinite(part.rotationDeg));
    }

    const objarray::Plan nanCell = objarray::buildPlan(
        params, QSizeF(nan, 10.0), QSizeF(300.0, 300.0), QPointF(100.0, 100.0));
    BOOST_TEST(nanCell.fit == objarray::Fit::NoRoom);
}

BOOST_AUTO_TEST_CASE(radial_overflow_checks_all_four_edges_and_allows_exact_flush)
{
    objarray::Params params;
    params.kind = objarray::Kind::Radial;
    params.count = 4;
    params.radial.radiusMm = 50.0;
    params.radial.sweepDeg = 360.0;
    params.radial.rotateParts = true;

    // 20x10 cell turned every 90 deg around radius 50 spans 110x110 mm:
    // horizontally [centreX - 55, centreX + 55], vertically [centreY - 5, centreY + 105].
    // On a 110x110 sheet with top-left at (45, 0), centre is (55, 5), so the
    // ring sits exactly flush with all four edges: [0, 110] x [0, 110].
    const objarray::Plan flush = objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(110.0, 110.0), QPointF(45.0, 0.0));
    BOOST_TEST(flush.fit == objarray::Fit::Ok);

    // Nudging 1 mm past each edge triggers Fit::Overflows.
    BOOST_TEST(objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(110.0, 110.0), QPointF(44.0, 0.0)).fit
        == objarray::Fit::Overflows);  // left
    BOOST_TEST(objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(110.0, 110.0), QPointF(46.0, 0.0)).fit
        == objarray::Fit::Overflows);  // right
    BOOST_TEST(objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(110.0, 110.0), QPointF(45.0, -1.0)).fit
        == objarray::Fit::Overflows);  // top
    BOOST_TEST(objarray::buildPlan(
        params, QSizeF(20.0, 10.0), QSizeF(110.0, 110.0), QPointF(45.0, 1.0)).fit
        == objarray::Fit::Overflows);  // bottom
}

// ── Operation inheritance across subtrees (Groups & CompoundPaths) ──────────

BOOST_AUTO_TEST_CASE(group_clone_mirrors_child_operations_not_group_id)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    // A keychain grouped as one part: artwork (Engrave) + outline (Cut).
    // Following objops::isOperationTarget, the Group holds no operation itself;
    // its children do.
    auto group = makeGroup(LayerTreeNode::GroupRole::Group, QStringLiteral("Keychain"));
    auto artwork = makeLeaf(QStringLiteral("Artwork"));
    auto outline = makeLeaf(QStringLiteral("Outline"));
    LayerTreeNode* artworkPtr = artwork.get();
    LayerTreeNode* outlinePtr = outline.get();
    adopt(*group, std::move(artwork));
    adopt(*group, std::move(outline));
    mintMissingIds(doc, *group);

    const OperationId engraveId = doc.allocateOperationId();
    const OperationId cutId = doc.allocateOperationId();
    doc.operations.push_back(makeOp(engraveId, OperationProcess::Engrave,
                                    OperationMode::Fill, {artworkPtr->id}));
    doc.operations.push_back(makeOp(cutId, OperationProcess::Cut,
                                    OperationMode::Line, {outlinePtr->id}));

    auto copy = group->clone(/*preserveName=*/true);
    copy->clearIdsRecursive();
    mintMissingIds(doc, *copy);

    BOOST_REQUIRE(copy->children.size() == 2u);
    const ObjectId copyArtworkId = copy->children[0]->id;
    const ObjectId copyOutlineId = copy->children[1]->id;
    BOOST_TEST(copy->id != group->id);
    BOOST_TEST(copyArtworkId != artworkPtr->id);
    BOOST_TEST(copyOutlineId != outlinePtr->id);

    const auto opsByObject = buildObjectToOperationsIndex(doc.operations);
    std::unordered_map<OperationId, std::vector<ObjectRef>> toAssign;
    objops::collectMirroredMemberships(*group, *copy, opsByObject, toAssign);

    BOOST_REQUIRE(toAssign.count(engraveId) == 1u);
    BOOST_REQUIRE(toAssign.count(cutId) == 1u);
    BOOST_TEST(toAssign[engraveId].size() == 1u);
    BOOST_TEST(containsRef(toAssign[engraveId], copyArtworkId));
    BOOST_TEST(toAssign[cutId].size() == 1u);
    BOOST_TEST(containsRef(toAssign[cutId], copyOutlineId));
    BOOST_TEST(!containsRef(toAssign[engraveId], copy->id));
    BOOST_TEST(!containsRef(toAssign[cutId], copy->id));
}

BOOST_AUTO_TEST_CASE(compound_path_mirrors_both_root_and_per_contour_operations)
{
    Document doc;
    doc.size = QSize(1000, 1000);
    doc.resolutionDpi = 96.0;

    auto compound = makeGroup(LayerTreeNode::GroupRole::CompoundPath, QStringLiteral("Washer"));
    auto outer = makeLeaf(QStringLiteral("Outer"));
    auto hole = makeLeaf(QStringLiteral("Hole"));
    LayerTreeNode* outerPtr = outer.get();
    LayerTreeNode* holePtr = hole.get();
    adopt(*compound, std::move(outer));
    adopt(*compound, std::move(hole));
    mintMissingIds(doc, *compound);

    const OperationId engraveAll = doc.allocateOperationId();
    const OperationId cutHole = doc.allocateOperationId();
    const OperationId cutOuter = doc.allocateOperationId();
    doc.operations.push_back(makeOp(engraveAll, OperationProcess::Engrave,
                                    OperationMode::Fill, {compound->id}));
    doc.operations.push_back(makeOp(cutHole, OperationProcess::Cut,
                                    OperationMode::Line, {holePtr->id}));
    doc.operations.push_back(makeOp(cutOuter, OperationProcess::Cut,
                                    OperationMode::Line, {outerPtr->id}));

    auto copy = compound->clone(/*preserveName=*/true);
    copy->clearIdsRecursive();
    mintMissingIds(doc, *copy);

    const auto opsByObject = buildObjectToOperationsIndex(doc.operations);
    std::unordered_map<OperationId, std::vector<ObjectRef>> toAssign;
    objops::collectMirroredMemberships(*compound, *copy, opsByObject, toAssign);

    BOOST_TEST(containsRef(toAssign[engraveAll], copy->id));
    BOOST_TEST(containsRef(toAssign[cutOuter], copy->children[0]->id));
    BOOST_TEST(containsRef(toAssign[cutHole], copy->children[1]->id));
}

// ── LayerTreeNode::clone() regression ───────────────────────────────────────

BOOST_AUTO_TEST_CASE(clone_preserves_shape_sprite_footprint)
{
    auto node = makeLeaf(QStringLiteral("CappedShape"));
    node->layer->shapeSpriteFootprint = QSize(8192, 4096);

    auto copy = node->clone(/*preserveName=*/true);
    BOOST_REQUIRE(copy != nullptr);
    BOOST_REQUIRE(copy->layer != nullptr);
    BOOST_TEST(copy->layer->shapeSpriteFootprint.width() == 8192);
    BOOST_TEST(copy->layer->shapeSpriteFootprint.height() == 4096);
    BOOST_TEST(copy->layer->spriteFootprintPx().width() == 8192);
    BOOST_TEST(copy->layer->spriteFootprintPx().height() == 4096);
}
