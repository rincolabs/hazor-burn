#pragma once

#include "PointUm.hpp"
#include <algorithm>
#include <limits>

// An axis-aligned rect in work-space micrometres. Used for job/layer bounds
// (CAM-ARCHITECTURE.md §C.7 — Ruida needs the whole job's bounds before it can
// emit a header, §B.13) and for bed-area checks in JobValidator (§C.9).
namespace geometry {

struct RectUm {
    // Inverted ("nothing merged in yet") rather than all-zero: a toolpath is
    // built almost entirely out of axis-aligned line segments and single
    // points (fromPoints() below), which are legitimately zero-width and/or
    // zero-height — an all-zero default would make isEmpty()/united() treat
    // every one of those as "empty" and overwrite the running bounds with
    // just the last segment instead of accumulating (caught by
    // tests/unit/test_toolpath.cpp). This sentinel is only ever "empty" by
    // construction, never by a real fromPoints() result (which always has
    // left<=right, top<=bottom).
    units::Micron left = std::numeric_limits<units::Micron>::max();
    units::Micron top = std::numeric_limits<units::Micron>::max();
    units::Micron right = std::numeric_limits<units::Micron>::min();
    units::Micron bottom = std::numeric_limits<units::Micron>::min();

    bool isEmpty() const { return right < left || bottom < top; }
    // Precondition: !isEmpty() — on the default sentinel these underflow.
    units::Micron width() const { return right - left; }
    units::Micron height() const { return bottom - top; }

    static RectUm fromPoints(PointUm a, PointUm b)
    {
        return RectUm{std::min(a.x, b.x), std::min(a.y, b.y),
                      std::max(a.x, b.x), std::max(a.y, b.y)};
    }

    // Smallest rect containing both `this` and `o`. An empty operand is
    // ignored rather than folded in, so accumulating bounds over a sequence
    // of segments starting from a default-constructed (empty) RectUm works
    // without a separate "first segment" branch.
    RectUm united(const RectUm& o) const
    {
        if (isEmpty()) return o;
        if (o.isEmpty()) return *this;
        return RectUm{std::min(left, o.left), std::min(top, o.top),
                      std::max(right, o.right), std::max(bottom, o.bottom)};
    }

    bool contains(PointUm p) const
    {
        return p.x >= left && p.x <= right && p.y >= top && p.y <= bottom;
    }
};

} // namespace geometry
