#define BOOST_TEST_MODULE simulation_timeline
#include <boost/test/included/unit_test.hpp>

#include "machine/simulation/SimulationTimeline.hpp"

// SimulationTimeline turns the firmware's motion trace into something
// addressable by time. Pure: no firmware runs here, the trace is fabricated,
// so what is pinned is the collapsing rule and the seek.

namespace {

MotionSample sample(double seconds, units::Micron x, units::Micron y, bool laserOn,
                    double power = 0.0)
{
    return MotionSample{seconds, geometry::PointUm{x, y}, power, laserOn};
}

// A straight 10 mm beam-on move at a steady 10 mm/s, sampled every millimetre.
std::vector<MotionSample> steadyLine()
{
    std::vector<MotionSample> samples;
    for (int i = 0; i <= 10; ++i)
        samples.push_back(sample(i * 0.1, i * 1000, 0, true, 500.0));

    return samples;
}

} // namespace

BOOST_AUTO_TEST_CASE(empty_trace_has_no_timeline)
{
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace({});

    BOOST_TEST(timeline.isEmpty());
    BOOST_TEST(timeline.duration() == 0.0);
    // Seeking an empty timeline is a question with no answer, not a crash.
    BOOST_TEST(timeline.stateAt(5.0).segmentIndex == 0u);
}

BOOST_AUTO_TEST_CASE(steady_motion_collapses_to_one_segment)
{
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(steadyLine());

    // Eleven samples, one constant-speed straight line: the ten stretches
    // between them are the same motion and must not be stored ten times.
    BOOST_TEST(timeline.segments().size() == 1u);
    BOOST_TEST(timeline.duration() == 1.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(timeline.burnedDistanceUm() == 10000.0, boost::test_tools::tolerance(1e-6));
}

BOOST_AUTO_TEST_CASE(acceleration_keeps_its_detail)
{
    // Covering 1, 2 then 3 mm in equal times is a machine speeding up, which
    // is exactly the shape a timeline exists to carry: it may not be smoothed
    // into one average.
    std::vector<MotionSample> samples{sample(0.0, 0, 0, true), sample(0.1, 1000, 0, true),
                                      sample(0.2, 3000, 0, true), sample(0.3, 6000, 0, true)};

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(samples);

    BOOST_TEST(timeline.segments().size() == 3u);
}

BOOST_AUTO_TEST_CASE(a_corner_breaks_the_segment)
{
    std::vector<MotionSample> samples{sample(0.0, 0, 0, true), sample(0.1, 1000, 0, true),
                                      sample(0.2, 1000, 1000, true)};

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(samples);

    BOOST_TEST(timeline.segments().size() == 2u);
}

BOOST_AUTO_TEST_CASE(beam_state_splits_burn_from_travel)
{
    // A 10 mm cut, then M5, then a 10 mm rapid away -- shaped the way the
    // firmware actually reports it: the beam-off edge arrives on the first
    // step after the spindle call, which is just past where the cut ended.
    std::vector<MotionSample> samples{sample(0.0, 0, 0, true, 500.0),
                                      sample(1.0, 10000, 0, true, 500.0),
                                      sample(1.005, 10050, 0, false),
                                      sample(1.5, 10050, 10000, false)};

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(samples);

    // Two, not three: the 50 um carrying the switch is the same motion at the
    // same speed as the cut before it, so it merges into it rather than
    // becoming a segment of its own.
    BOOST_TEST(timeline.segments().size() == 2u);
    BOOST_TEST(timeline.segments()[0].laserOn);
    BOOST_TEST(!timeline.segments().back().laserOn);
    // Both stretches count as travelled; only the beam-on ones as burned. The
    // stretch carrying the switch is credited to the state it began in, so the
    // burn overshoots by at most the one sample it took to notice -- 50 um
    // here, against a 10 mm cut.
    BOOST_TEST(timeline.travelledDistanceUm() == 20050.0, boost::test_tools::tolerance(1e-6));
    BOOST_TEST(timeline.burnedDistanceUm() - 10000.0 <= 50.0);
    BOOST_TEST(timeline.burnedDistanceUm() >= 10000.0);
}

BOOST_AUTO_TEST_CASE(seek_lands_on_the_matching_state)
{
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(steadyLine());

    const sim::TimelineState half = timeline.stateAt(0.5);
    BOOST_TEST(half.pos.x == 5000);
    BOOST_TEST(half.pos.y == 0);
    BOOST_TEST(half.laserOn);
    BOOST_TEST(half.power == 500.0);
}

BOOST_AUTO_TEST_CASE(seek_is_symmetric_in_both_directions)
{
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(steadyLine());

    // Scrubbing backwards is the case the old preview could not do at all:
    // the same instant has to produce the same state however it was reached.
    const sim::TimelineState forward = timeline.stateAt(0.25);
    const sim::TimelineState afterEnd = timeline.stateAt(0.9);
    const sim::TimelineState backward = timeline.stateAt(0.25);

    BOOST_TEST(afterEnd.pos.x == 9000);
    BOOST_TEST(backward.pos.x == forward.pos.x);
    BOOST_TEST(backward.pos.y == forward.pos.y);
    BOOST_TEST(backward.segmentIndex == forward.segmentIndex);
}

BOOST_AUTO_TEST_CASE(seek_clamps_to_the_ends)
{
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(steadyLine());

    // A slider at either end, and a timeline asked about an instant outside
    // itself, are the same question: the first and last states.
    BOOST_TEST(timeline.stateAt(-10.0).pos.x == 0);
    BOOST_TEST(timeline.stateAt(1e6).pos.x == 10000);
    BOOST_TEST(timeline.stateAt(1e6).segmentIndex == timeline.segments().size());
}

BOOST_AUTO_TEST_CASE(segment_index_advances_with_time)
{
    std::vector<MotionSample> samples{sample(0.0, 0, 0, true), sample(0.1, 1000, 0, true),
                                      sample(0.2, 1000, 1000, true),
                                      sample(0.3, 0, 1000, true)};

    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(samples);

    BOOST_TEST(timeline.segments().size() == 3u);
    // What the viewport draws as already burned is [0, segmentIndex).
    BOOST_TEST(timeline.stateAt(0.05).segmentIndex == 0u);
    BOOST_TEST(timeline.stateAt(0.15).segmentIndex == 1u);
    BOOST_TEST(timeline.stateAt(0.25).segmentIndex == 2u);
}

BOOST_AUTO_TEST_CASE(nearest_instant_prefers_temporally_consistent_pass_on_closed_loop)
{
    // A 4-second closed square starting and ending at (0, 0) -- the exact
    // geometry a second run hits when the head starts at the previous run's
    // end point. A 20 um offset near t=0 is slightly closer to the closing
    // corner at t=4.0 than to the start at t=0.0, so pure spatial matching
    // jumps straight to the end of the job; with expectedSeconds it stays at
    // the start.
    std::vector<MotionSample> samples{
        sample(0.0, 0, 0, true),
        sample(1.0, 10000, 0, true),
        sample(2.0, 10000, 10000, true),
        sample(3.0, 0, 10000, true),
        sample(4.0, 0, 20, true),
    };
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(samples);

    const auto matched = timeline.nearestInstant(
        geometry::PointUm{0, 20}, /*fromSeconds=*/0.0, /*windowSeconds=*/5.0,
        /*toleranceUm=*/1500.0, /*expectedSeconds=*/0.1, /*timePenaltyUmPerSec=*/500.0);
    BOOST_REQUIRE(matched.has_value());
    BOOST_TEST(*matched < 0.2);
}

BOOST_AUTO_TEST_CASE(nearest_instant_clamps_long_segment_to_search_window)
{
    // One 10-second steady cruise from x=0 to x=100mm.
    std::vector<MotionSample> samples{sample(0.0, 0, 0, true), sample(10.0, 100000, 0, true)};
    const sim::SimulationTimeline timeline = sim::SimulationTimeline::fromTrace(samples);

    // Position at x=50mm (t=5s) must NOT be matched inside [0s, 2s] because
    // the projection clamped to t=2s is 30mm away (> 1.5mm tolerance).
    const auto tooFar = timeline.nearestInstant(
        geometry::PointUm{50000, 0}, /*fromSeconds=*/0.0, /*windowSeconds=*/2.0,
        /*toleranceUm=*/1500.0, /*expectedSeconds=*/1.0);
    BOOST_TEST(!tooFar.has_value());

    // Searching inside the middle of the same long segment still finds t=5s.
    const auto mid = timeline.nearestInstant(
        geometry::PointUm{50000, 0}, /*fromSeconds=*/3.0, /*windowSeconds=*/4.0,
        /*toleranceUm=*/1500.0, /*expectedSeconds=*/5.0);
    BOOST_REQUIRE(mid.has_value());
    BOOST_TEST(*mid == 5.0, boost::test_tools::tolerance(1e-6));
}
