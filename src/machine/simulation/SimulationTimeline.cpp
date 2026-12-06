#include "SimulationTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sim {

namespace {

// How far a merged sample may sit off the segment's line, and how much its
// speed may differ, before the segment has to be broken. Both are below what
// the viewport can draw or the timeline can be seeked to, so merging costs
// nothing visible -- while a cruise at constant feed collapses from hundreds of
// samples into one segment.
constexpr double kOffLineToleranceUm = 20.0;
constexpr double kSpeedTolerance = 0.02;
constexpr double kPowerTolerance = 0.5;

double lengthUm(geometry::PointUm a, geometry::PointUm b)
{
    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);

    return std::sqrt(dx * dx + dy * dy);
}

bool canMerge(const TimelineSegment& segment, const TimelineSegment& next)
{
    if (segment.laserOn != next.laserOn)
        return false;
    if (std::abs(segment.power - next.power) > kPowerTolerance)
        return false;
    if (segment.duration() <= 0.0 || next.duration() <= 0.0)
        return false;

    const double ax = static_cast<double>(segment.to.x - segment.from.x);
    const double ay = static_cast<double>(segment.to.y - segment.from.y);
    const double bx = static_cast<double>(next.to.x - segment.from.x);
    const double by = static_cast<double>(next.to.y - segment.from.y);
    const double aLen = std::sqrt(ax * ax + ay * ay);
    if (aLen <= 0.0)
        return false;

    // Reversing direction is never a merge, however short the overshoot.
    if (ax * (bx - ax) + ay * (by - ay) < 0.0)
        return false;
    if (std::abs(ax * by - ay * bx) / aLen > kOffLineToleranceUm)
        return false;

    const double segmentSpeed = aLen / segment.duration();
    const double nextSpeed = lengthUm(segment.to, next.to) / next.duration();
    const double reference = std::max(segmentSpeed, nextSpeed);

    return reference <= 0.0 || std::abs(segmentSpeed - nextSpeed) <= kSpeedTolerance * reference;
}

} // namespace

SimulationTimeline SimulationTimeline::fromTrace(const std::vector<MotionSample>& samples)
{
    SimulationTimeline timeline;
    timeline.append(samples);

    return timeline;
}

void SimulationTimeline::append(const std::vector<MotionSample>& samples)
{
    for (const MotionSample& sample : samples) {
        if (m_hasLast)
            addSample(m_last, sample);
        m_last = sample;
        m_hasLast = true;
    }
}

void SimulationTimeline::addSample(const MotionSample& from, const MotionSample& to)
{
    if (to.seconds < from.seconds)
        return;

    const double distance = lengthUm(from.pos, to.pos);
    if (distance <= 0.0)
        return;

    m_travelledUm += distance;
    if (from.laserOn)
        m_burnedUm += distance;

    // The state of the stretch is the state it STARTED in: the trace samples
    // the beam switching as closely as its resolution allows, so the switch
    // belongs to the stretch that follows, not the one that led to it.
    const TimelineSegment candidate{from.seconds, to.seconds, from.pos, to.pos,
                                    from.power, from.laserOn};

    if (!m_segments.empty() && canMerge(m_segments.back(), candidate)) {
        TimelineSegment& last = m_segments.back();
        last.to = candidate.to;
        last.endSeconds = candidate.endSeconds;
    } else {
        m_segments.push_back(candidate);
    }
}

TimelineState SimulationTimeline::stateAt(double seconds) const
{
    TimelineState state;

    if (m_segments.empty())
        return state;

    if (seconds <= m_segments.front().startSeconds) {
        state.pos = m_segments.front().from;
        state.power = m_segments.front().power;
        state.laserOn = m_segments.front().laserOn;
        return state;
    }
    if (seconds >= m_segments.back().endSeconds) {
        state.pos = m_segments.back().to;
        state.segmentIndex = m_segments.size();
        return state;
    }

    const auto it = std::upper_bound(m_segments.begin(), m_segments.end(), seconds,
                                     [](double value, const TimelineSegment& segment) {
                                         return value < segment.startSeconds;
                                     });
    const std::size_t index = static_cast<std::size_t>(it - m_segments.begin()) - 1;
    const TimelineSegment& segment = m_segments[index];

    const double span = segment.duration();
    const double t = span > 0.0 ? std::clamp((seconds - segment.startSeconds) / span, 0.0, 1.0) : 1.0;

    state.pos = geometry::PointUm{
        segment.from.x + static_cast<units::Micron>(std::llround((segment.to.x - segment.from.x) * t)),
        segment.from.y + static_cast<units::Micron>(std::llround((segment.to.y - segment.from.y) * t))};
    state.power = segment.power;
    state.laserOn = segment.laserOn;
    state.segmentIndex = index;

    return state;
}

std::optional<double> SimulationTimeline::nearestInstant(geometry::PointUm position,
                                                         double fromSeconds, double windowSeconds,
                                                         double toleranceUm,
                                                         std::optional<double> expectedSeconds,
                                                         double timePenaltyUmPerSec) const
{
    if (m_segments.empty())
        return std::nullopt;

    const double start = std::max(0.0, fromSeconds);
    const double end = start + std::max(0.0, windowSeconds);

    // Where the playhead already is; the search never reaches behind it.
    auto it = std::upper_bound(m_segments.begin(), m_segments.end(), start,
                               [](double value, const TimelineSegment& segment) {
                                   return value < segment.startSeconds;
                               });
    std::size_t index = it == m_segments.begin()
                            ? 0
                            : static_cast<std::size_t>(it - m_segments.begin()) - 1;

    double bestCost = std::numeric_limits<double>::infinity();
    std::optional<double> bestSeconds;

    for (; index < m_segments.size() && m_segments[index].startSeconds <= end; ++index) {
        const TimelineSegment& segment = m_segments[index];
        if (segment.endSeconds + 1e-9 < start)
            continue;

        // Restrict projection to the portion of the segment that falls inside
        // [start, end] so a long segment straddling either boundary neither
        // projects behind the anchor nor escapes past the window.
        const double span = segment.duration();
        const double tMin = span > 0.0
                                ? std::clamp((start - segment.startSeconds) / span, 0.0, 1.0)
                                : 0.0;
        const double tMax = span > 0.0
                                ? std::clamp((end - segment.startSeconds) / span, 0.0, 1.0)
                                : 1.0;

        // Closest point on the segment to the reported position, as a
        // fraction along it -- the head is somewhere INSIDE a move when the
        // report lands, not at either end of it.
        const double ax = static_cast<double>(segment.to.x - segment.from.x);
        const double ay = static_cast<double>(segment.to.y - segment.from.y);
        const double px = static_cast<double>(position.x - segment.from.x);
        const double py = static_cast<double>(position.y - segment.from.y);
        const double lengthSquared = ax * ax + ay * ay;
        const double rawT = lengthSquared > 0.0 ? (ax * px + ay * py) / lengthSquared : tMin;
        const double t = std::clamp(rawT, tMin, tMax);

        const double dx = px - ax * t;
        const double dy = py - ay * t;
        const double distance = std::sqrt(dx * dx + dy * dy);
        if (distance >= toleranceUm)
            continue;

        const double seconds = segment.startSeconds + span * t;
        if (seconds + 1e-9 < start || seconds > end + 1e-9)
            continue;

        const double cost = expectedSeconds
                                ? distance + timePenaltyUmPerSec * std::abs(seconds - *expectedSeconds)
                                : distance;
        if (cost >= bestCost)
            continue;

        bestCost = cost;
        bestSeconds = seconds;
    }

    return bestSeconds;
}

} // namespace sim
