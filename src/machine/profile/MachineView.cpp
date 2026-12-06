#include "MachineView.hpp"

#include <algorithm>

namespace machine {

namespace {

bool originFlipsX(OriginCorner origin)
{
    return origin == OriginCorner::TopRight || origin == OriginCorner::BottomRight;
}

bool originFlipsY(OriginCorner origin)
{
    return origin == OriginCorner::BottomLeft || origin == OriginCorner::BottomRight;
}

} // namespace

void MachineView::setDims(units::Micron bedWidth, units::Micron bedHeight)
{
    m_bedWidth = bedWidth;
    m_bedHeight = bedHeight;
}

void MachineView::setMargins(units::Micron marginX, units::Micron marginY)
{
    m_marginX = marginX;
    m_marginY = marginY;
}

void MachineView::configure(OriginCorner origin, bool flipX, bool flipY, bool swapXY)
{
    m_origin = origin;
    m_flipX = flipX;
    m_flipY = flipY;
    m_swapXY = swapXY;
}

bool MachineView::flipsDeviceX() const { return originFlipsX(m_origin) != m_flipX; }

bool MachineView::flipsDeviceY() const { return originFlipsY(m_origin) != m_flipY; }

geometry::PointUm MachineView::toDevice(geometry::PointUm workUm) const
{
    // swapXY first: it decides which bed extent backs each device axis.
    units::Micron ax = m_swapXY ? workUm.y : workUm.x;
    units::Micron ay = m_swapXY ? workUm.x : workUm.y;
    const units::Micron axisLenX = m_swapXY ? m_bedHeight : m_bedWidth;
    const units::Micron axisLenY = m_swapXY ? m_bedWidth : m_bedHeight;

    if (flipsDeviceX()) ax = axisLenX - ax;
    if (flipsDeviceY()) ay = axisLenY - ay;

    return geometry::PointUm{ax + m_marginX, ay + m_marginY};
}

geometry::PointUm MachineView::toWork(geometry::PointUm deviceUm) const
{
    units::Micron ax = deviceUm.x - m_marginX;
    units::Micron ay = deviceUm.y - m_marginY;
    const units::Micron axisLenX = m_swapXY ? m_bedHeight : m_bedWidth;
    const units::Micron axisLenY = m_swapXY ? m_bedWidth : m_bedHeight;

    if (flipsDeviceX()) ax = axisLenX - ax;
    if (flipsDeviceY()) ay = axisLenY - ay;

    return m_swapXY ? geometry::PointUm{ay, ax} : geometry::PointUm{ax, ay};
}

geometry::RectUm MachineView::usableWorkArea() const
{
    const units::Micron axisLenX = m_swapXY ? m_bedHeight : m_bedWidth;
    const units::Micron axisLenY = m_swapXY ? m_bedWidth : m_bedHeight;
    // A margin wider than the axis leaves NOTHING usable, rather than an
    // inverted interval every job would pass by being "smaller" than it.
    const units::Micron nearX = std::min(m_marginX, axisLenX);
    const units::Micron nearY = std::min(m_marginY, axisLenY);
    // fromPoints(), not {near, far}: a flip or a swap permutes which of the
    // two mapped points is the top-left one.
    return geometry::RectUm::fromPoints(toWork({nearX, nearY}),
                                        toWork({axisLenX, axisLenY}));
}

std::array<geometry::PointUm, 4> MachineView::deviceCorners() const
{
    return {
        toDevice({0, 0}),
        toDevice({m_bedWidth, 0}),
        toDevice({m_bedWidth, m_bedHeight}),
        toDevice({0, m_bedHeight}),
    };
}

} // namespace machine
