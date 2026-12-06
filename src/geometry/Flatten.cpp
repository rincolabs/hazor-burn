#include "Flatten.hpp"

#include <algorithm>
#include <cmath>

namespace geometry {

namespace {

struct Pt { double x, y; };

Pt toPt(PointUm p) { return {double(p.x), double(p.y)}; }

PointUm toUm(Pt p)
{
    return {static_cast<units::Micron>(std::llround(p.x)),
            static_cast<units::Micron>(std::llround(p.y))};
}

Pt lerp(Pt a, Pt b, double t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; }

// Perpendicular distance from p to the infinite line through a-b (falls
// back to the distance from p to a when a==b, which a degenerate curve can
// produce).
double distanceToLine(Pt p, Pt a, Pt b)
{
    const double dx = b.x - a.x, dy = b.y - a.y;
    const double lenSq = dx * dx + dy * dy;
    if (lenSq < 1e-9) {
        const double ex = p.x - a.x, ey = p.y - a.y;
        return std::sqrt(ex * ex + ey * ey);
    }
    const double cross = (p.x - a.x) * dy - (p.y - a.y) * dx;
    return std::abs(cross) / std::sqrt(lenSq);
}

// Caps worst-case recursion for a degenerate/control-point-only curve;
// 2^16 segments is far beyond anything a tolerance-driven subdivision
// should ever need in practice.
constexpr int kMaxDepth = 16;

void subdivideQuad(Pt p0, Pt p1, Pt p2, double toleranceUm, int depth, std::vector<Pt>& out)
{
    if (depth >= kMaxDepth || distanceToLine(p1, p0, p2) <= toleranceUm) {
        out.push_back(p2);
        return;
    }
    const Pt p01 = lerp(p0, p1, 0.5);
    const Pt p12 = lerp(p1, p2, 0.5);
    const Pt mid = lerp(p01, p12, 0.5);
    subdivideQuad(p0, p01, mid, toleranceUm, depth + 1, out);
    subdivideQuad(mid, p12, p2, toleranceUm, depth + 1, out);
}

void subdivideCubic(Pt p0, Pt p1, Pt p2, Pt p3, double toleranceUm, int depth,
                    std::vector<Pt>& out)
{
    const double d1 = distanceToLine(p1, p0, p3);
    const double d2 = distanceToLine(p2, p0, p3);
    if (depth >= kMaxDepth || std::max(d1, d2) <= toleranceUm) {
        out.push_back(p3);
        return;
    }
    const Pt p01 = lerp(p0, p1, 0.5);
    const Pt p12 = lerp(p1, p2, 0.5);
    const Pt p23 = lerp(p2, p3, 0.5);
    const Pt p012 = lerp(p01, p12, 0.5);
    const Pt p123 = lerp(p12, p23, 0.5);
    const Pt mid = lerp(p012, p123, 0.5);
    subdivideCubic(p0, p01, p012, mid, toleranceUm, depth + 1, out);
    subdivideCubic(mid, p123, p23, p3, toleranceUm, depth + 1, out);
}

} // namespace

Path flattenCurves(const Path& path, units::Micron toleranceUm)
{
    Path result;
    Pt current{0, 0};
    const double tol = double(toleranceUm);

    for (const auto& cmd : path.commands()) {
        switch (cmd.type) {
            case PathElementType::MoveTo:
                result.moveTo(cmd.point);
                current = toPt(cmd.point);
                break;
            case PathElementType::LineTo:
                result.lineTo(cmd.point);
                current = toPt(cmd.point);
                break;
            case PathElementType::ClosePath:
                result.close();
                break;
            case PathElementType::QuadTo: {
                std::vector<Pt> pts;
                subdivideQuad(current, toPt(cmd.control1), toPt(cmd.point), tol, 0, pts);
                for (const Pt& p : pts) result.lineTo(toUm(p));
                current = toPt(cmd.point);
                break;
            }
            case PathElementType::CubicTo: {
                std::vector<Pt> pts;
                subdivideCubic(current, toPt(cmd.control1), toPt(cmd.control2), toPt(cmd.point),
                              tol, 0, pts);
                for (const Pt& p : pts) result.lineTo(toUm(p));
                current = toPt(cmd.point);
                break;
            }
        }
    }
    return result;
}

} // namespace geometry
