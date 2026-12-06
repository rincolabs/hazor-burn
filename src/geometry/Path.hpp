#pragma once

#include "PointUm.hpp"
#include "RectUm.hpp"
#include <vector>
#include <cstddef>

// Subpath-aware vector geometry in work-space micron (CAM-ARCHITECTURE.md
// §G.3). Mirrors MeerK40t's Geomstr convention (§B.8): a MoveTo that is not
// the first command starts an implicit new subpath — travel between
// subpaths is implied by the gap, never stored in a separate container
// type. This is what lets Hazor's single-VectorPath-per-layer model
// (§A.3.5) hold many disjoint subpaths without inventing one.
namespace geometry {

enum class PathElementType { MoveTo, LineTo, QuadTo, CubicTo, ClosePath };

struct PathElement {
    PathElementType type = PathElementType::MoveTo;
    PointUm point;    // end point (MoveTo/LineTo/QuadTo/CubicTo); unused by ClosePath
    PointUm control1; // QuadTo's control point, or CubicTo's first control point
    PointUm control2; // CubicTo's second control point only
};

class Path {
public:
    void moveTo(PointUm p);
    void lineTo(PointUm p);
    void quadTo(PointUm control, PointUm end);
    void cubicTo(PointUm control1, PointUm control2, PointUm end);
    void close();

    const std::vector<PathElement>& commands() const { return m_commands; }
    bool isEmpty() const { return m_commands.empty(); }

    // A half-open [begin,end) index range into commands(), one per implicit
    // subpath (a run starting at a MoveTo and continuing to the next one,
    // or to the end).
    struct SubpathRange {
        std::size_t begin = 0;
        std::size_t end = 0;
        bool closed = false;
    };
    std::vector<SubpathRange> subpaths() const;

    // Conservative (control-point-inclusive, not the tighter on-curve)
    // bounds — exact for line segments, a safe over-estimate for curves.
    // Good enough for job-bounds/validation (§C.9); stage 2's Flatten
    // should run before anything needs tight bounds.
    RectUm bounds() const;

private:
    std::vector<PathElement> m_commands;
};

} // namespace geometry
