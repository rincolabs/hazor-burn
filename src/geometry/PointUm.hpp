#pragma once

#include "Units.hpp"

#include <QMetaType>
#include <ostream>

// A point in work-space micrometres (CAM-ARCHITECTURE.md §C.4/§C.7). Integer
// coordinates so CAM comparisons (equality, sort order for travel
// optimization, hashing for containment) are exact — see Units.hpp.
namespace geometry {

struct PointUm {
    units::Micron x = 0;
    units::Micron y = 0;

    bool operator==(const PointUm& o) const { return x == o.x && y == o.y; }
    bool operator!=(const PointUm& o) const { return !(*this == o); }

    PointUm operator+(const PointUm& o) const { return {x + o.x, y + o.y}; }
    PointUm operator-(const PointUm& o) const { return {x - o.x, y - o.y}; }
};

// Needed for BOOST_TEST's failure-message formatting (tests/unit/test_machineview.cpp);
// also just generally useful for logging/debugging.
inline std::ostream& operator<<(std::ostream& os, const PointUm& p)
{
    return os << '(' << p.x << ", " << p.y << ')';
}

} // namespace geometry

// IDeviceSession's signals cross a thread boundary via queued connections
// (CAM-ARCHITECTURE.md §C.9 -- Spooler/sessions live on their own QThread);
// a queued connection needs the argument type registered with QMetaType.
Q_DECLARE_METATYPE(geometry::PointUm)
