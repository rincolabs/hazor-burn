#pragma once

#include "geometry/PointUm.hpp"
#include "machine/simulator/MotionTrace.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace sim {

// One stretch of motion the head covered at a steady rate, between two
// instants. A single G1 is usually several of these -- accelerating, cruising,
// decelerating -- because the timing comes from the firmware's planner rather
// than from dividing length by feed rate.
struct TimelineSegment {
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    geometry::PointUm from;
    geometry::PointUm to;
    double power = 0.0;
    bool laserOn = false;

    double duration() const { return endSeconds - startSeconds; }
};

// Everything the viewport needs about one instant.
struct TimelineState {
    geometry::PointUm pos;
    double power = 0.0;
    bool laserOn = false;
    // Segments fully behind this instant: the path drawn as already travelled
    // is exactly [0, segmentIndex), plus the partial segment that follows.
    std::size_t segmentIndex = 0;
};

// A job's execution, pre-calculated and addressable by time.
//
// Navigation is a binary search over segment start times, so seeking to any
// instant -- forwards or backwards -- costs the same regardless of how long the
// job is, and never re-runs anything.
class SimulationTimeline {
public:
    SimulationTimeline() = default;

    // Collapses the firmware's motion trace into segments, merging samples
    // while direction and speed hold steady. Cruising at a constant feed is
    // one segment however many samples it took; acceleration keeps its detail.
    static SimulationTimeline fromTrace(const std::vector<MotionSample>& samples);

    bool isEmpty() const { return m_segments.empty(); }
    double duration() const { return m_segments.empty() ? 0.0 : m_segments.back().endSeconds; }
    const std::vector<TimelineSegment>& segments() const { return m_segments; }

    // Clamped to the timeline's bounds, so a slider at either end is valid.
    TimelineState stateAt(double seconds) const;

    // WHERE A RUNNING MACHINE HAS GOT TO, in this timeline's own time.
    //
    // A controller that reports only a position once a second says nothing
    // about which of its planned moves it is in the middle of -- and a job
    // crosses the same point many times. This resolves the ambiguity the only
    // way it can be resolved honestly: by looking FORWARD from where the
    // playhead already is, over a bounded stretch of time, and taking the
    // closest approach in it. A machine cannot have gone backwards, and it
    // cannot have gone further than its own feed rate allows.
    //
    // nullopt when nothing in that window comes within `toleranceUm` -- the
    // head is somewhere this job never goes (a jog, a frame, a park after an
    // alarm), and a playhead moved to the "nearest" such point would be a
    // guess dressed up as telemetry. The caller keeps what it had.
    //
    // When `expectedSeconds` is provided, candidates within `toleranceUm` are
    // scored by spatial distance plus `timePenaltyUmPerSec * |t - expected|`,
    // so a closed path, multi-pass cut or second run starting at the previous
    // run's end point picks the temporally consistent pass instead of jumping
    // forward to a later visit through the same coordinates.
    std::optional<double> nearestInstant(geometry::PointUm position, double fromSeconds,
                                         double windowSeconds, double toleranceUm,
                                         std::optional<double> expectedSeconds = std::nullopt,
                                         double timePenaltyUmPerSec = 500.0) const;

    // Distance the beam was on for, and the total travelled, both in
    // micrometres -- the same split the Job panel's estimate reports.
    double burnedDistanceUm() const { return m_burnedUm; }
    double travelledDistanceUm() const { return m_travelledUm; }

private:
    // Batch by batch, so a caller that drains the trace ring as the run
    // proceeds never has to hold the whole trace: the last sample of one batch
    // is remembered, so a batch boundary is not a segment boundary.
    void append(const std::vector<MotionSample>& samples);
    void addSample(const MotionSample& from, const MotionSample& to);

    std::vector<TimelineSegment> m_segments;
    double m_burnedUm = 0.0;
    double m_travelledUm = 0.0;
    // Where append() left off, so the stretch between two batches is accounted
    // for exactly once.
    MotionSample m_last;
    bool m_hasLast = false;
};

} // namespace sim
