#pragma once

#include "Units.hpp"
#include "PointUm.hpp"
#include <QPointF>

// Resolves the canvas anisotropy (CAM-ARCHITECTURE.md §A.3.2) at the
// document-pixel -> work-space boundary. Canvas NDC -> document px is NOT
// this class's job: it already exists in the compositors' img<->canvas
// chain and depends on Document, which geom_lib must not include (§C.1 —
// geom_lib links Qt6::Core only). This class only does px <-> work-space
// micron, at a given resolutionDpi; the next stage, work-space -> device
// native, is machine::MachineView, composed by the caller (§C.4's full
// chain is split across these two classes for exactly that dependency
// reason, not because the math is split).
namespace geometry {

class WorkSpaceMapping {
public:
    explicit WorkSpaceMapping(double resolutionDpi) : m_dpi(resolutionDpi) {}

    PointUm pxToWork(double xPx, double yPx) const
    {
        return PointUm{units::pxToUm(xPx, m_dpi), units::pxToUm(yPx, m_dpi)};
    }

    QPointF workToPx(PointUm workUm) const
    {
        return QPointF(units::umToPx(workUm.x, m_dpi), units::umToPx(workUm.y, m_dpi));
    }

    double resolutionDpi() const { return m_dpi; }

private:
    double m_dpi;
};

} // namespace geometry
