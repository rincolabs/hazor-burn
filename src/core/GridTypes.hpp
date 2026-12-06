#pragma once

#include "geometry/Units.hpp"

#include <QColor>
#include <QPointF>
#include <QSizeF>
#include <algorithm>

// Persisted app-wide preference for the canvas reference grid (Properties
// panel ▸ Document ▸ Grid). Independent of GuideSettings/RulerSettings: the
// grid is a fixed background pattern, not a draggable alignment aid.
//
// Spacing and origin are MILLIMETRES, the workspace's physical unit, so a
// 10 mm grid is still 10 mm after a resample to another dpi. The renderer and
// Snap to Grid both ask spacingPx()/originPx() for document pixels, which is
// what keeps ONE grid behind the lines you see and the lines you snap to.
// Grid VISIBILITY (showGrid) and Snap to Grid (SnapSettings::snapToGrid) are
// deliberately separate: snapping to a hidden grid is a supported state.
struct GridSettings {
    bool showGrid = true;
    qreal spacingXMm = 10.0;
    qreal spacingYMm = 10.0;
    // Minor cells per major line. Visual hierarchy only — the snap interval is
    // always the spacing above, never a subdivision of it.
    int subdivisions = 5;
    qreal originXMm = 0.0;
    qreal originYMm = 0.0;
    QColor lineColor = QColor(0xDF, 0xDF, 0xDF);

    static constexpr qreal kMinSpacingMm = 0.1;
    static constexpr qreal kMaxSpacingMm = 1000.0;
    static constexpr int kMinSubdivisions = 1;
    static constexpr int kMaxSubdivisions = 20;

    QSizeF spacingPx(double resolutionDpi) const
    {
        const double dpi = resolutionDpi > 0.0 ? resolutionDpi : 300.0;
        return QSizeF(std::max(1e-4, units::mmToPx(clampSpacing(spacingXMm), dpi)),
                      std::max(1e-4, units::mmToPx(clampSpacing(spacingYMm), dpi)));
    }

    QPointF originPx(double resolutionDpi) const
    {
        const double dpi = resolutionDpi > 0.0 ? resolutionDpi : 300.0;
        return QPointF(units::mmToPx(originXMm, dpi), units::mmToPx(originYMm, dpi));
    }

    static qreal clampSpacing(qreal mm)
    {
        return std::clamp<qreal>(mm, kMinSpacingMm, kMaxSpacingMm);
    }

    static GridSettings load();
    static void save(const GridSettings& settings);
};
