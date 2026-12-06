#define BOOST_TEST_MODULE estimate
#include <boost/test/included/unit_test.hpp>

#include "cam/planning/Estimate.hpp"

// A single 10mm cut at 10mm/s: cut distance is exact, and with no prior
// head position there is no travel to account for either.
BOOST_AUTO_TEST_CASE(single_cut_segment)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    cam::Toolpath tp;
    tp.settings.push_back(params);
    cam::SegmentRecord rec;
    rec.geom = cam::LineSeg{{0, 0}, {10000, 0}};
    rec.settings = cam::SettingsIndex{0};
    tp.segments.push_back(rec);

    const cam::JobEstimate estimate = cam::estimateJob(tp, 100.0);
    BOOST_TEST(estimate.cutDistanceUm == 10000.0, boost::test_tools::tolerance(1e-6));
    BOOST_TEST(estimate.travelDistanceUm == 0.0, boost::test_tools::tolerance(1e-6));
    BOOST_TEST(estimate.estimatedSeconds == 1.0, boost::test_tools::tolerance(1e-6)); // 10mm / 10mm/s
}

// A gap between two cuts is travel, counted at the caller-supplied rapid
// speed -- CAM-ARCHITECTURE.md §B.2's provide_statistics().
BOOST_AUTO_TEST_CASE(gap_between_cuts_is_travel)
{
    OperationParams params;
    params.speedMmPerSec = 10.0;

    cam::Toolpath tp;
    tp.settings.push_back(params);

    cam::SegmentRecord a;
    a.geom = cam::LineSeg{{0, 0}, {1000, 0}};
    a.settings = cam::SettingsIndex{0};
    tp.segments.push_back(a);

    cam::SegmentRecord b;
    b.geom = cam::LineSeg{{5000, 0}, {6000, 0}}; // 4000 µm gap from (1000,0)
    b.settings = cam::SettingsIndex{0};
    tp.segments.push_back(b);

    const cam::JobEstimate estimate = cam::estimateJob(tp, 100.0);
    BOOST_TEST(estimate.cutDistanceUm == 2000.0, boost::test_tools::tolerance(1e-6));
    BOOST_TEST(estimate.travelDistanceUm == 4000.0, boost::test_tools::tolerance(1e-6));
    // 2mm cut / 10mm/s + 4mm travel / 100mm/s = 0.2 + 0.04
    BOOST_TEST(estimate.estimatedSeconds == 0.24, boost::test_tools::tolerance(1e-6));
}

// Different operations on the same toolpath keep their own speeds -- a
// single job-wide guess would get this wrong.
BOOST_AUTO_TEST_CASE(per_segment_speed_is_respected)
{
    OperationParams fast;
    fast.speedMmPerSec = 20.0;
    OperationParams slow;
    slow.speedMmPerSec = 5.0;

    cam::Toolpath tp;
    tp.settings.push_back(fast);
    tp.settings.push_back(slow);

    cam::SegmentRecord a;
    a.geom = cam::LineSeg{{0, 0}, {10000, 0}}; // 10mm @ 20mm/s = 0.5s
    a.settings = cam::SettingsIndex{0};
    tp.segments.push_back(a);

    cam::SegmentRecord b;
    b.geom = cam::LineSeg{{10000, 0}, {20000, 0}}; // 10mm @ 5mm/s = 2.0s, no travel (contiguous)
    b.settings = cam::SettingsIndex{1};
    tp.segments.push_back(b);

    const cam::JobEstimate estimate = cam::estimateJob(tp, 100.0);
    BOOST_TEST(estimate.estimatedSeconds == 2.5, boost::test_tools::tolerance(1e-6));
}

// A start/end pause costs real time, and the operator's quote depends on it:
// ToolpathBuilder emits one as a DwellSeg, whose field is MILLISECONDS --
// the same unit ControlOp::Wait documents, stated here because the two used
// to reach the same "G4 P" line with only one of them converting.
BOOST_AUTO_TEST_CASE(dwell_milliseconds_are_counted_as_time)
{
    cam::Toolpath tp;
    tp.groups.push_back(cam::ToolpathGroup{});

    cam::SegmentRecord dwell;
    dwell.geom = cam::DwellSeg{{0, 0}, 1500.0}; // 1.5 s, not 1500
    tp.segments.push_back(dwell);

    const cam::JobEstimate estimate = cam::estimateJob(tp);
    BOOST_TEST(estimate.estimatedSeconds == 1.5, boost::test_tools::tolerance(1e-9));
    // A stationary pause moves nothing and cuts nothing.
    BOOST_TEST(estimate.travelDistanceUm == 0.0);
    BOOST_TEST(estimate.cutDistanceUm == 0.0);
}

// The other half of FINDING 8 / rec 18: the compiler was fixed so that a
// DwellSeg and a ControlOp::Wait carrying the same number emit the same
// "G4 P" line, but this stage kept reading `value` as SECONDS -- so the
// machine would have waited 500 ms while the estimate billed 500 s.
//
// Nothing produces a ControlOp::Wait yet, which is exactly why the two have
// to agree before something does.
BOOST_AUTO_TEST_CASE(a_control_wait_costs_the_same_time_as_an_equal_dwell)
{
    const auto secondsFor = [](cam::Segment geom) {
        cam::Toolpath tp;
        tp.groups.push_back(cam::ToolpathGroup{});
        cam::SegmentRecord rec;
        rec.geom = std::move(geom);
        tp.segments.push_back(rec);
        return cam::estimateJob(tp).estimatedSeconds;
    };

    cam::ControlOp wait;
    wait.kind = cam::ControlOp::Wait;
    wait.value = 500.0; // same number, same intent, same unit

    BOOST_TEST(secondsFor(cam::DwellSeg{{0, 0}, 500.0}) == 0.5,
               boost::test_tools::tolerance(1e-9));
    BOOST_TEST(secondsFor(wait) == 0.5, boost::test_tools::tolerance(1e-9));
}
