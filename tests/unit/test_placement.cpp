#define BOOST_TEST_MODULE placement
#include <boost/test/included/unit_test.hpp>

#include "cam/planning/Placement.hpp"
#include "cam/raster/DitheredRaster.hpp"
#include "machine/jobs/JobPlacement.hpp"

#include <memory>
#include <variant>

// Job placement (feat-audid-origin.md §1-2): Start From modes and nine-dot
// Job Origin as found in industry-standard software, applied as one shift to a built Toolpath.

namespace {

cam::JobSnapshot squareSnapshot(units::Micron left, units::Micron top, units::Micron size)
{
    cam::JobSnapshot snapshot;
    cam::JobOperationSnapshot op;
    op.sourceOperation = 1;
    op.process = OperationProcess::Cut;
    op.params.speedMmPerSec = 20.0;
    op.params.power01 = 0.5;

    cam::JobObjectSnapshot obj;
    obj.sourceObject = 1;
    obj.path.moveTo({left, top});
    obj.path.lineTo({left + size, top});
    obj.path.lineTo({left + size, top + size});
    obj.path.lineTo({left, top + size});
    obj.path.close();
    obj.closed = true;
    op.objects.push_back(obj);
    snapshot.operations.push_back(op);
    return snapshot;
}

MachineProfile profile300()
{
    MachineProfile profile;
    profile.hardware.bed.widthUm = 300000;
    profile.hardware.bed.heightUm = 300000;
    profile.hardware.origin = machine::OriginCorner::TopLeft;
    return profile;
}

cam::Toolpath lineToolpath()
{
    cam::Toolpath tp;
    tp.settings.push_back(OperationParams{});
    cam::SegmentRecord rec;
    rec.geom = cam::LineSeg{{10000, 20000}, {30000, 40000}};
    tp.segments.push_back(rec);
    cam::SegmentRecord raster;
    cam::RasterSeg seg;
    seg.origin = {50000, 60000};
    raster.geom = seg;
    tp.segments.push_back(raster);
    tp.bounds = geometry::RectUm{10000, 20000, 30000, 40000};
    tp.outline = {cam::Point{10000, 20000}, cam::Point{30000, 20000},
                  cam::Point{30000, 40000}, cam::Point{10000, 40000}};
    return tp;
}

} // namespace

// The nine anchors, named in the canvas frame (Y down): "bottom" is the
// larger Y, exactly as the operator reads the selector.
BOOST_AUTO_TEST_CASE(the_nine_job_origins_name_the_bounding_box_points)
{
    const geometry::RectUm bounds{100, 200, 300, 600};
    using cam::JobOrigin;
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::TopLeft) == geometry::PointUm{100, 200}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::TopCenter) == geometry::PointUm{200, 200}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::TopRight) == geometry::PointUm{300, 200}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::CenterLeft) == geometry::PointUm{100, 400}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::Center) == geometry::PointUm{200, 400}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::CenterRight) == geometry::PointUm{300, 400}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::BottomLeft) == geometry::PointUm{100, 600}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::BottomCenter) == geometry::PointUm{200, 600}));
    BOOST_TEST((cam::jobOriginPoint(bounds, JobOrigin::BottomRight) == geometry::PointUm{300, 600}));
}

// Every coordinate the IR carries moves together, so what is drawn, framed
// and compiled after the shift is the same job somewhere else.
BOOST_AUTO_TEST_CASE(translating_a_toolpath_moves_every_coordinate_it_carries)
{
    cam::Toolpath tp = lineToolpath();
    cam::translateToolpath(tp, {5000, -1000});

    const auto& line = std::get<cam::LineSeg>(tp.segments[0].geom);
    BOOST_TEST((line.a == geometry::PointUm{15000, 19000}));
    BOOST_TEST((line.b == geometry::PointUm{35000, 39000}));
    const auto& raster = std::get<cam::RasterSeg>(tp.segments[1].geom);
    BOOST_TEST((raster.origin == geometry::PointUm{55000, 59000}));
    BOOST_TEST(tp.bounds.left == 15000);
    BOOST_TEST(tp.bounds.right == 35000);
    BOOST_TEST(tp.bounds.top == 19000);
    BOOST_TEST(tp.bounds.bottom == 39000);
    BOOST_TEST((tp.outline[0] == geometry::PointUm{15000, 19000}));
    BOOST_TEST((tp.outline[2] == geometry::PointUm{35000, 39000}));

    // The sentinel-empty rect is left alone rather than "shifted" into a
    // rect that is no longer empty.
    cam::Toolpath empty;
    cam::translateToolpath(empty, {5000, 5000});
    BOOST_TEST(empty.bounds.isEmpty());
}

// Absolute Coords never shifts; the other two put the anchor ON the
// reference, whatever the reference is.
BOOST_AUTO_TEST_CASE(the_placement_delta_follows_the_start_from_mode)
{
    const geometry::RectUm bounds{10000, 20000, 30000, 40000};

    machine::JobPlacement absolute;
    absolute.startFrom = StartFrom::AbsoluteCoords;
    absolute.jobOrigin = cam::JobOrigin::Center;
    absolute.reference = {150000, 150000};
    BOOST_TEST((machine::placementDelta(bounds, absolute) == geometry::PointUm{0, 0}));

    machine::JobPlacement user;
    user.startFrom = StartFrom::UserOrigin;
    user.jobOrigin = cam::JobOrigin::Center;
    user.reference = {150000, 150000};
    BOOST_TEST((machine::placementDelta(bounds, user) == geometry::PointUm{130000, 120000}));

    machine::JobPlacement current;
    current.startFrom = StartFrom::CurrentPosition;
    current.jobOrigin = cam::JobOrigin::BottomRight;
    current.reference = {100000, 100000};
    BOOST_TEST((machine::placementDelta(bounds, current) == geometry::PointUm{70000, 60000}));

    // Nothing to anchor: no shift, rather than a shift computed from the
    // sentinel edges.
    BOOST_TEST((machine::placementDelta(geometry::RectUm{}, user) == geometry::PointUm{0, 0}));
}

// The whole stage-3/4 pipeline, placed: a square drawn at the canvas's
// top-left ends up centred on the user origin, with its bounds and outline
// agreeing with its segments.
BOOST_AUTO_TEST_CASE(plan_job_places_the_job_origin_point_on_the_reference)
{
    machine::JobPlacement placement;
    placement.startFrom = StartFrom::UserOrigin;
    placement.jobOrigin = cam::JobOrigin::Center;
    placement.reference = {150000, 100000};
    placement.headStart = placement.reference;

    geometry::PointUm delta;
    const cam::Toolpath tp = machine::planJob(squareSnapshot(0, 0, 20000), profile300(),
                                              placement, {}, nullptr, &delta);
    BOOST_REQUIRE(!tp.segments.empty());
    BOOST_TEST((delta == geometry::PointUm{140000, 90000}));
    BOOST_TEST(tp.bounds.left == 140000);
    BOOST_TEST(tp.bounds.right == 160000);
    BOOST_TEST(tp.bounds.top == 90000);
    BOOST_TEST(tp.bounds.bottom == 110000);
    BOOST_TEST((cam::jobOriginPoint(tp.bounds, cam::JobOrigin::Center) == placement.reference));

    geometry::RectUm fromSegments;
    for (const cam::SegmentRecord& rec : tp.segments) {
        const auto& line = std::get<cam::LineSeg>(rec.geom);
        fromSegments = fromSegments.united(geometry::RectUm::fromPoints(line.a, line.b));
    }
    BOOST_TEST(fromSegments.left == tp.bounds.left);
    BOOST_TEST(fromSegments.bottom == tp.bounds.bottom);
    BOOST_TEST((tp.outline[0] == geometry::PointUm{140000, 90000}));

    // Absolute Coords: the same snapshot stays where it was drawn.
    machine::JobPlacement absolute;
    absolute.startFrom = StartFrom::AbsoluteCoords;
    absolute.reference = {150000, 100000};
    const cam::Toolpath fixed = machine::planJob(squareSnapshot(0, 0, 20000), profile300(),
                                                 absolute, {}, nullptr, &delta);
    BOOST_TEST((delta == geometry::PointUm{0, 0}));
    BOOST_TEST(fixed.bounds.left == 0);
    BOOST_TEST(fixed.bounds.right == 20000);
}

// Current Position mode returns the head (beam off) to its start reference at
// the end of the job, so repeat runs do not drift to the last cut segment.
// AbsoluteCoords and UserOrigin do not append a return Goto.
BOOST_AUTO_TEST_CASE(current_position_plan_appends_return_to_start_goto)
{
    machine::JobPlacement placement;
    placement.startFrom = StartFrom::CurrentPosition;
    placement.jobOrigin = cam::JobOrigin::Center;
    placement.reference = {120000, 140000};
    placement.headStart = placement.reference;
    placement.headPositionKnown = true;

    const cam::Toolpath tp = machine::planJob(squareSnapshot(0, 0, 20000), profile300(), placement);
    BOOST_REQUIRE(!tp.segments.empty());
    const auto* ret = std::get_if<cam::ControlOp>(&tp.segments.back().geom);
    BOOST_REQUIRE(ret != nullptr);
    BOOST_TEST(ret->kind == cam::ControlOp::Goto);
    BOOST_TEST((ret->at == placement.reference));
    // Bounds and outline still describe the artwork, not shifted by the return.
    BOOST_TEST(tp.bounds.left == 110000);
    BOOST_TEST(tp.bounds.right == 130000);
    BOOST_TEST(tp.bounds.top == 130000);
    BOOST_TEST(tp.bounds.bottom == 150000);

    // AbsoluteCoords and UserOrigin do not append a return Goto.
    machine::JobPlacement user = placement;
    user.startFrom = StartFrom::UserOrigin;
    const cam::Toolpath userTp = machine::planJob(squareSnapshot(0, 0, 20000), profile300(), user);
    BOOST_REQUIRE(!userTp.segments.empty());
    BOOST_TEST(!std::holds_alternative<cam::ControlOp>(userTp.segments.back().geom));
}

// motionBounds() captures raster overscan and turnaround excursion along the
// scan axis without altering the artwork bounds used for JobOrigin and Frame.
BOOST_AUTO_TEST_CASE(motion_bounds_includes_raster_overscan_and_turnaround)
{
    auto dithered = std::make_shared<cam::DitheredRaster>();
    dithered->width = 50;
    dithered->height = 20;
    dithered->pixels.assign(50 * 20, 255);

    cam::Toolpath tp;
    cam::RasterSeg r;
    r.source = dithered;
    r.origin = {10000, 20000};
    r.stepX = 100;
    r.stepY = 100;
    r.overscan = 3000;
    r.method = ScanMethod::HorizontalBidirectional;
    cam::SegmentRecord rec;
    rec.geom = r;
    tp.segments.push_back(rec);
    tp.bounds = {10000, 20000, 15000, 22000};

    const geometry::RectUm horiz = cam::motionBounds(tp);
    BOOST_TEST(horiz.left == 10000 - 3000 - 100);
    BOOST_TEST(horiz.right == 15000 + 3000 + 100);
    BOOST_TEST(horiz.top == 20000);
    BOOST_TEST(horiz.bottom == 22000);

    // Vertical scan extends Y instead of X.
    std::get<cam::RasterSeg>(tp.segments[0].geom).method = ScanMethod::VerticalBidirectional;
    const geometry::RectUm vert = cam::motionBounds(tp);
    BOOST_TEST(vert.left == 10000);
    BOOST_TEST(vert.right == 15000);
    BOOST_TEST(vert.top == 20000 - 3000 - 100);
    BOOST_TEST(vert.bottom == 22000 + 3000 + 100);
}
