#include "Placement.hpp"

#include "../Toolpath.hpp"
#include "../raster/DitheredRaster.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <variant>

namespace cam {

geometry::PointUm jobOriginPoint(const geometry::RectUm& bounds, JobOrigin origin)
{
    // Midpoints in double, then rounded once: an odd-width rect's centre is
    // half a micron off either way, and truncating (left + right) / 2 would
    // bias every centred job towards the top-left by that half micron.
    const auto midpoint = [](units::Micron a, units::Micron b) {
        return static_cast<units::Micron>(
            std::llround((static_cast<double>(a) + static_cast<double>(b)) * 0.5));
    };
    const units::Micron midX = midpoint(bounds.left, bounds.right);
    const units::Micron midY = midpoint(bounds.top, bounds.bottom);

    switch (origin) {
        case JobOrigin::TopLeft:      return {bounds.left, bounds.top};
        case JobOrigin::TopCenter:    return {midX, bounds.top};
        case JobOrigin::TopRight:     return {bounds.right, bounds.top};
        case JobOrigin::CenterLeft:   return {bounds.left, midY};
        case JobOrigin::Center:       return {midX, midY};
        case JobOrigin::CenterRight:  return {bounds.right, midY};
        case JobOrigin::BottomLeft:   return {bounds.left, bounds.bottom};
        case JobOrigin::BottomCenter: return {midX, bounds.bottom};
        case JobOrigin::BottomRight:  return {bounds.right, bounds.bottom};
    }
    return {bounds.left, bounds.top};
}

void translateToolpath(Toolpath& toolpath, geometry::PointUm delta)
{
    if (delta.x == 0 && delta.y == 0) return;

    const auto shift = [delta](geometry::PointUm& p) {
        p.x += delta.x;
        p.y += delta.y;
    };

    for (SegmentRecord& record : toolpath.segments) {
        std::visit([&](auto& seg) {
            using T = std::decay_t<decltype(seg)>;
            if constexpr (std::is_same_v<T, LineSeg> || std::is_same_v<T, TravelSeg>) {
                shift(seg.a);
                shift(seg.b);
            } else if constexpr (std::is_same_v<T, ArcSeg>) {
                shift(seg.a);
                shift(seg.b);
                shift(seg.mid);
            } else if constexpr (std::is_same_v<T, QuadSeg>) {
                shift(seg.a);
                shift(seg.c);
                shift(seg.b);
            } else if constexpr (std::is_same_v<T, CubicSeg>) {
                shift(seg.a);
                shift(seg.c1);
                shift(seg.c2);
                shift(seg.b);
            } else if constexpr (std::is_same_v<T, RasterSeg>) {
                // The scan is generated from `origin` at compile time
                // (RasterScanParams::origin), so moving the origin moves
                // every sample with it; the buffer itself is position-free.
                shift(seg.origin);
            } else if constexpr (std::is_same_v<T, DwellSeg>) {
                shift(seg.at);
            } else if constexpr (std::is_same_v<T, ControlOp>) {
                // Home/PhysicalHome carry no position worth shifting, but
                // `at` is harmless to move for them and meaningful for Goto.
                shift(seg.at);
            }
        }, record.geom);
    }

    if (!toolpath.bounds.isEmpty()) {
        toolpath.bounds.left += delta.x;
        toolpath.bounds.right += delta.x;
        toolpath.bounds.top += delta.y;
        toolpath.bounds.bottom += delta.y;
    }
    for (Point& corner : toolpath.outline) shift(corner);
}

geometry::RectUm motionBounds(const Toolpath& toolpath)
{
    geometry::RectUm bounds = toolpath.bounds;
    for (const SegmentRecord& record : toolpath.segments) {
        if (const auto* raster = std::get_if<RasterSeg>(&record.geom)) {
            if (!raster->source || raster->source->width <= 0 || raster->source->height <= 0)
                continue;
            const units::Micron overscan = std::max<units::Micron>(0, raster->overscan);
            const geometry::PointUm p0 = raster->origin;
            const geometry::PointUm p1{
                raster->origin.x + raster->stepX * raster->source->width,
                raster->origin.y + raster->stepY * raster->source->height,
            };
            geometry::RectUm r = geometry::RectUm::fromPoints(p0, p1);
            const bool alongX = raster->method == ScanMethod::HorizontalBidirectional
                             || raster->method == ScanMethod::HorizontalUnidirectional;
            const bool alongY = raster->method == ScanMethod::VerticalBidirectional
                             || raster->method == ScanMethod::VerticalUnidirectional;
            if (alongX) {
                const units::Micron step = std::llabs(raster->stepX);
                r.left -= overscan + step;
                r.right += overscan + step;
            } else if (alongY) {
                const units::Micron step = std::llabs(raster->stepY);
                r.top -= overscan + step;
                r.bottom += overscan + step;
            }
            bounds = bounds.united(r);
        } else if (const auto* control = std::get_if<ControlOp>(&record.geom)) {
            if (control->kind == ControlOp::Goto)
                bounds = bounds.united(geometry::RectUm::fromPoints(control->at, control->at));
        }
    }
    return bounds;
}

} // namespace cam
