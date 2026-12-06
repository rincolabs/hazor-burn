#include "PathOps.hpp"
#include "shape/CurveFit.hpp"
#include "shape/VectorPathPainter.hpp"

#include "geometry/Units.hpp"

#include <clipper2/clipper.h>

#include <QLineF>
#include <QPolygonF>

#include <iterator>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pathops {
namespace {

// De Casteljau recursion guard. 2^18 segments per curve is far more than any
// sane tolerance asks for and keeps a degenerate (cusp, zero-length chord)
// curve from recursing forever.
constexpr int kMaxSubdivision = 18;

// Below this the operand is treated as having no area at all, in mm² — a
// knife drawn as a single click, a zero-size rectangle. Keeps a degenerate
// operand from silently emptying an Intersection.
constexpr double kMinAreaMm2 = 1e-9;

bool nearlyEqual(const QPointF& a, const QPointF& b, double tol)
{
    return std::abs(a.x() - b.x()) <= tol && std::abs(a.y() - b.y()) <= tol;
}

// Perpendicular distance from `p` to the infinite line through a,b; the
// straight distance to `a` when the chord is degenerate.
double distanceToChord(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0.0)
        return QLineF(a, p).length();
    const double cross = (p.x() - a.x()) * dy - (p.y() - a.y()) * dx;
    return std::abs(cross) / std::sqrt(len2);
}

QPointF mid(const QPointF& a, const QPointF& b)
{
    return QPointF((a.x() + b.x()) * 0.5, (a.y() + b.y()) * 0.5);
}

// Adaptive flattening by De Casteljau bisection. The flatness test uses the
// control points' offset from the chord, which bounds the real curve deviation
// from above (3/4 of it for a cubic, 1/2 for a quad) — so comparing it
// directly against `tol` is conservative: the emitted polyline is always
// inside the requested tolerance, never outside it.
void flattenCubic(QPainterPath& out,
                  const QPointF& p0, const QPointF& p1,
                  const QPointF& p2, const QPointF& p3,
                  double tol, int depth)
{
    const double d = std::max(distanceToChord(p1, p0, p3),
                              distanceToChord(p2, p0, p3));
    if (d <= tol || depth >= kMaxSubdivision) {
        out.lineTo(p3);
        return;
    }
    const QPointF a = mid(p0, p1);
    const QPointF b = mid(p1, p2);
    const QPointF c = mid(p2, p3);
    const QPointF d1 = mid(a, b);
    const QPointF e = mid(b, c);
    const QPointF f = mid(d1, e);
    flattenCubic(out, p0, a, d1, f, tol, depth + 1);
    flattenCubic(out, f, e, c, p3, tol, depth + 1);
}

void flattenQuad(QPainterPath& out,
                 const QPointF& p0, const QPointF& p1, const QPointF& p2,
                 double tol, int depth)
{
    if (distanceToChord(p1, p0, p2) <= tol || depth >= kMaxSubdivision) {
        out.lineTo(p2);
        return;
    }
    const QPointF a = mid(p0, p1);
    const QPointF b = mid(p1, p2);
    const QPointF c = mid(a, b);
    flattenQuad(out, p0, a, c, tol, depth + 1);
    flattenQuad(out, c, b, p2, tol, depth + 1);
}

} // namespace

QPainterPath flattenToPainterPath(const VectorPath& path, const QTransform& xf,
                                  double tol)
{
    QPainterPath out;
    out.setFillRule(path.fillRule);
    QPointF current;
    bool haveCurrent = false;

    for (const PathCommand& cmd : path.commands) {
        switch (cmd.type) {
        case PathCommandType::MoveTo:
            current = xf.map(cmd.p1);
            out.moveTo(current);
            haveCurrent = true;
            break;
        case PathCommandType::LineTo:
            if (!haveCurrent) { current = xf.map(cmd.p1); out.moveTo(current); haveCurrent = true; break; }
            current = xf.map(cmd.p1);
            out.lineTo(current);
            break;
        case PathCommandType::QuadTo: {
            if (!haveCurrent) break;
            const QPointF c = xf.map(cmd.p1);
            const QPointF e = xf.map(cmd.p2);
            flattenQuad(out, current, c, e, tol, 0);
            current = e;
            break;
        }
        case PathCommandType::CubicTo: {
            if (!haveCurrent) break;
            const QPointF c1 = xf.map(cmd.p1);
            const QPointF c2 = xf.map(cmd.p2);
            const QPointF e = xf.map(cmd.p3);
            flattenCubic(out, current, c1, c2, e, tol, 0);
            current = e;
            break;
        }
        case PathCommandType::ClosePath:
            out.closeSubpath();
            // Qt leaves the current point at the subpath start after a close.
            current = out.currentPosition();
            break;
        }
    }
    return out;
}

namespace {

PathCommand makeCommand(PathCommandType type, const QPointF& p1 = {},
                        const QPointF& p2 = {}, const QPointF& p3 = {})
{
    PathCommand cmd;
    cmd.type = type;
    cmd.p1 = p1;
    cmd.p2 = p2;
    cmd.p3 = p3;
    return cmd;
}

// The on-curve end point of a command (ClosePath has none of its own).
QPointF endpointOf(const PathCommand& cmd)
{
    switch (cmd.type) {
    case PathCommandType::MoveTo:
    case PathCommandType::LineTo:  return cmd.p1;
    case PathCommandType::QuadTo:  return cmd.p2;
    case PathCommandType::CubicTo: return cmd.p3;
    case PathCommandType::ClosePath: break;
    }
    return {};
}

// Signed area of a polygon; sign carries orientation (positive = CCW in a
// Y-up frame). Only used for magnitude comparisons and emptiness tests here,
// so the frame's handedness does not matter.
double signedArea(const QPolygonF& poly)
{
    const int n = poly.size();
    if (n < 3) return 0.0;
    double acc = 0.0;
    for (int i = 0; i < n; ++i) {
        const QPointF& a = poly[i];
        const QPointF& b = poly[(i + 1) % n];
        acc += a.x() * b.y() - b.x() * a.y();
    }
    return acc * 0.5;
}

double totalArea(const QPainterPath& path)
{
    double acc = 0.0;
    for (const QPolygonF& poly : path.toSubpathPolygons())
        acc += std::abs(signedArea(poly));
    return acc;
}

// Splits a possibly multi-region path into one path per connected filled
// region, each carrying its own holes. Even-odd nesting depth decides what is
// a hole: a contour enclosed by an odd number of others is a hole of the
// smallest contour enclosing it, and depth 2 is an island inside a hole, which
// is why this counts depth instead of just asking "is it inside something".
std::vector<QPainterPath> splitIntoRegions(const QPainterPath& path)
{
    const QList<QPolygonF> contours = path.toSubpathPolygons();
    std::vector<QPainterPath> regions;
    if (contours.isEmpty())
        return regions;

    const int n = contours.size();
    std::vector<int> depth(n, 0);
    std::vector<double> area(n, 0.0);
    for (int i = 0; i < n; ++i)
        area[i] = std::abs(signedArea(contours[i]));

    auto containsContour = [&](int outer, int inner) {
        if (outer == inner) return false;
        const QPolygonF& o = contours[outer];
        const QPolygonF& in = contours[inner];
        if (in.isEmpty() || o.size() < 3) return false;
        if (area[outer] <= area[inner]) return false;
        if (!o.boundingRect().contains(in.boundingRect())) return false;
        // A vertex can sit exactly on the outer edge after clipping; the
        // centroid of the first edge is a cheap way off the boundary.
        const QPointF probe = in.size() > 1 ? mid(in[0], in[1]) : in[0];
        return o.containsPoint(probe, Qt::OddEvenFill);
    };

    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            if (containsContour(j, i))
                ++depth[i];
        }
    }

    // Each odd-depth contour attaches to the smallest even-depth contour that
    // encloses it.
    std::vector<QPainterPath> outers;
    std::vector<int> outerOf(n, -1);
    for (int i = 0; i < n; ++i) {
        if (depth[i] % 2 == 0) {
            outerOf[i] = static_cast<int>(outers.size());
            QPainterPath p;
            p.setFillRule(Qt::OddEvenFill);
            p.addPolygon(contours[i]);
            p.closeSubpath();
            outers.push_back(p);
        }
    }
    if (outers.empty())
        return regions;

    for (int i = 0; i < n; ++i) {
        if (depth[i] % 2 == 0) continue;
        int best = -1;
        double bestArea = std::numeric_limits<double>::max();
        for (int j = 0; j < n; ++j) {
            if (depth[j] != depth[i] - 1) continue;
            if (!containsContour(j, i)) continue;
            if (area[j] < bestArea) { bestArea = area[j]; best = j; }
        }
        if (best < 0 || outerOf[best] < 0) continue;
        QPainterPath& target = outers[outerOf[best]];
        target.addPolygon(contours[i]);
        target.closeSubpath();
    }

    regions.reserve(outers.size());
    for (QPainterPath& p : outers) {
        if (totalArea(p) > kMinAreaMm2)
            regions.push_back(std::move(p));
    }
    return regions;
}

// ── Cut Path helpers ────────────────────────────────────────────────────────
// A crossing of one of the subject's flattened segments.
struct Crossing {
    int segment = 0;   // index of the subject segment that was crossed
    double t = 0.0;    // parameter along that segment, 0..1
    QPointF point;
};

// Proper segment/segment crossing. Collinear overlaps are deliberately NOT
// reported: a shared edge is not a place to cut, and reporting its endpoints
// would shed zero-length fragments all along it.
bool segmentCrossing(const QPointF& a1, const QPointF& a2,
                     const QPointF& b1, const QPointF& b2,
                     double eps, double& tOut, QPointF& pOut)
{
    const double rx = a2.x() - a1.x();
    const double ry = a2.y() - a1.y();
    const double sx = b2.x() - b1.x();
    const double sy = b2.y() - b1.y();
    const double denom = rx * sy - ry * sx;
    const double scale = std::max({std::abs(rx), std::abs(ry),
                                   std::abs(sx), std::abs(sy), eps});
    if (std::abs(denom) <= eps * scale)
        return false;   // parallel or collinear
    const double qpx = b1.x() - a1.x();
    const double qpy = b1.y() - a1.y();
    const double t = (qpx * sy - qpy * sx) / denom;
    const double u = (qpx * ry - qpy * rx) / denom;
    if (t < 0.0 || t > 1.0 || u < 0.0 || u > 1.0)
        return false;
    tOut = t;
    pOut = QPointF(a1.x() + t * rx, a1.y() + t * ry);
    return true;
}

} // namespace

// ── ClipSpace ───────────────────────────────────────────────────────────────

ClipSpace::ClipSpace(QSize documentSizePx, double resolutionDpi)
{
    if (documentSizePx.isEmpty() || resolutionDpi <= 0.0)
        return;

    const double wMm = units::pxToMm(documentSizePx.width(), resolutionDpi);
    const double hMm = units::pxToMm(documentSizePx.height(), resolutionDpi);
    if (!(wMm > 0.0) || !(hMm > 0.0))
        return;

    m_sizeMm = QSizeF(wMm, hMm);
    // x: -1..1 -> 0..wMm;  y: -1..1 -> hMm..0 (NDC is Y-up, document is Y-down)
    m_ndcToMm = QTransform(wMm * 0.5, 0.0,
                           0.0, -hMm * 0.5,
                           wMm * 0.5, hMm * 0.5);
    bool invertible = false;
    m_mmToNdc = m_ndcToMm.inverted(&invertible);
    m_valid = invertible;
}

// ── Subpath structure ───────────────────────────────────────────────────────

std::vector<Subpath> subpaths(const VectorPath& path)
{
    std::vector<Subpath> out;
    const int count = static_cast<int>(path.commands.size());
    int i = 0;
    while (i < count) {
        if (path.commands[i].type != PathCommandType::MoveTo) {
            // Geometry that starts without a MoveTo (hand-built or migrated):
            // treat the run up to the next MoveTo as one subpath anyway rather
            // than dropping it.
            Subpath sp;
            sp.begin = i;
            while (i < count && path.commands[i].type != PathCommandType::MoveTo) {
                if (path.commands[i].type == PathCommandType::ClosePath)
                    sp.closed = true;
                ++i;
            }
            sp.end = i;
            out.push_back(sp);
            continue;
        }
        Subpath sp;
        sp.begin = i;
        ++i;
        while (i < count && path.commands[i].type != PathCommandType::MoveTo) {
            if (path.commands[i].type == PathCommandType::ClosePath)
                sp.closed = true;
            ++i;
        }
        sp.end = i;
        out.push_back(sp);
    }
    return out;
}

bool hasClosedSubpath(const VectorPath& path)
{
    for (const Subpath& sp : subpaths(path)) {
        if (sp.closed) return true;
    }
    return false;
}

bool allSubpathsClosed(const VectorPath& path)
{
    const auto list = subpaths(path);
    if (list.empty()) return false;
    for (const Subpath& sp : list) {
        if (!sp.closed) return false;
    }
    return true;
}

void refreshClosedFlag(VectorPath& path)
{
    path.closed = hasClosedSubpath(path);
}

// ── Exact conversions ───────────────────────────────────────────────────────

VectorPath transformed(const VectorPath& path, const QTransform& xf)
{
    VectorPath out = path;
    for (PathCommand& cmd : out.commands) {
        switch (cmd.type) {
        case PathCommandType::MoveTo:
        case PathCommandType::LineTo:
            cmd.p1 = xf.map(cmd.p1);
            break;
        case PathCommandType::QuadTo:
            cmd.p1 = xf.map(cmd.p1);
            cmd.p2 = xf.map(cmd.p2);
            break;
        case PathCommandType::CubicTo:
            cmd.p1 = xf.map(cmd.p1);
            cmd.p2 = xf.map(cmd.p2);
            cmd.p3 = xf.map(cmd.p3);
            break;
        case PathCommandType::ClosePath:
            break;
        }
    }
    out.localBounds = toPainterPath(out).boundingRect();
    return out;
}

QPainterPath toPainterPath(const VectorPath& path)
{
    return vectorpath::toPainterPath(path);
}

VectorPath fromPainterPath(const QPainterPath& painter, const Tolerance& tol)
{
    VectorPath result;
    result.fillRule = painter.fillRule();

    const int count = painter.elementCount();
    QPointF subpathStart;
    int subpathFirstCommand = -1;

    // Qt has no distinct "close" element: closeSubpath() appends a LineTo back
    // to the subpath's start point. So a subpath is closed exactly when its
    // last on-curve point returns to its first, and that returning LineTo is
    // redundant once a ClosePath command carries the same meaning.
    auto finishSubpath = [&]() {
        if (subpathFirstCommand < 0) return;
        const int first = subpathFirstCommand;
        if (static_cast<int>(result.commands.size()) - first < 2) return;
        PathCommand& last = result.commands.back();
        if (!nearlyEqual(endpointOf(last), subpathStart, tol.mergeMm)) return;
        if (last.type == PathCommandType::LineTo)
            result.commands.pop_back();
        result.commands.push_back(makeCommand(PathCommandType::ClosePath));
    };

    for (int i = 0; i < count; ++i) {
        const QPainterPath::Element& e = painter.elementAt(i);
        if (e.isMoveTo()) {
            finishSubpath();
            subpathStart = QPointF(e.x, e.y);
            subpathFirstCommand = static_cast<int>(result.commands.size());
            result.commands.push_back(makeCommand(PathCommandType::MoveTo, subpathStart));
        } else if (e.isLineTo()) {
            result.commands.push_back(makeCommand(PathCommandType::LineTo, QPointF(e.x, e.y)));
        } else if (e.isCurveTo()) {
            // CurveTo is always followed by exactly two CurveToData elements.
            if (i + 2 >= count) break;
            const QPainterPath::Element& d1 = painter.elementAt(i + 1);
            const QPainterPath::Element& d2 = painter.elementAt(i + 2);
            result.commands.push_back(makeCommand(PathCommandType::CubicTo,
                                                  QPointF(e.x, e.y),
                                                  QPointF(d1.x, d1.y),
                                                  QPointF(d2.x, d2.y)));
            i += 2;
        }
    }
    finishSubpath();

    result.nodeTypes.assign(result.commands.size(), PathNodeType::Corner);
    VectorPath simple = simplified(result, tol.mergeMm);
    refreshClosedFlag(simple);
    simple.localBounds = toPainterPath(simple).boundingRect();
    return simple;
}

VectorPath simplified(const VectorPath& path, double mergeTol)
{
    if (mergeTol <= 0.0 || path.commands.empty())
        return path;

    VectorPath out;
    out.fillRule = path.fillRule;
    out.closed = path.closed;

    for (const Subpath& sp : subpaths(path)) {
        if (sp.begin >= sp.end) continue;
        const PathCommand& head = path.commands[sp.begin];
        if (head.type != PathCommandType::MoveTo) {
            // Not a well-formed subpath; copy it through untouched.
            for (int i = sp.begin; i < sp.end; ++i)
                out.commands.push_back(path.commands[i]);
            continue;
        }

        bool onlyLines = true;
        for (int i = sp.begin + 1; i < sp.end && onlyLines; ++i) {
            const PathCommandType t = path.commands[i].type;
            if (t == PathCommandType::QuadTo || t == PathCommandType::CubicTo)
                onlyLines = false;
        }

        if (onlyLines && sp.closed) {
            // A closed polygon is a cyclic vertex ring, so the MoveTo vertex is
            // no more special than any other: simplifying it cyclically is what
            // lets a union of two rectangles come back with four corners even
            // when the clipper happened to start the contour mid-edge.
            std::vector<QPointF> ring;
            ring.push_back(head.p1);
            for (int i = sp.begin + 1; i < sp.end; ++i) {
                if (path.commands[i].type == PathCommandType::LineTo)
                    ring.push_back(path.commands[i].p1);
            }
            while (ring.size() > 1 && nearlyEqual(ring.front(), ring.back(), mergeTol))
                ring.pop_back();

            // Duplicate vertices first: a collinearity test on a zero-length
            // edge is meaningless.
            for (std::size_t i = 0; i < ring.size() && ring.size() > 3;) {
                const QPointF& next = ring[(i + 1) % ring.size()];
                if (nearlyEqual(ring[i], next, mergeTol))
                    ring.erase(ring.begin() + static_cast<long>(i));
                else
                    ++i;
            }
            bool removed = true;
            while (removed && ring.size() > 3) {
                removed = false;
                for (std::size_t i = 0; i < ring.size(); ++i) {
                    const std::size_t prev = (i + ring.size() - 1) % ring.size();
                    const std::size_t next = (i + 1) % ring.size();
                    if (distanceToChord(ring[i], ring[prev], ring[next]) <= mergeTol) {
                        ring.erase(ring.begin() + static_cast<long>(i));
                        removed = true;
                        break;
                    }
                }
            }
            if (ring.size() < 3) continue;
            out.commands.push_back(makeCommand(PathCommandType::MoveTo, ring.front()));
            for (std::size_t i = 1; i < ring.size(); ++i)
                out.commands.push_back(makeCommand(PathCommandType::LineTo, ring[i]));
            out.commands.push_back(makeCommand(PathCommandType::ClosePath));
            continue;
        }

        // Mixed or open subpath: merge only runs of consecutive LineTo
        // commands, leaving every curve exactly as it was.
        std::vector<PathCommand> kept;
        kept.push_back(head);
        QPointF current = head.p1;
        for (int i = sp.begin + 1; i < sp.end; ++i) {
            const PathCommand& cmd = path.commands[i];
            if (cmd.type == PathCommandType::ClosePath) {
                kept.push_back(cmd);
                continue;
            }
            if (cmd.type != PathCommandType::LineTo) {
                kept.push_back(cmd);
                current = endpointOf(cmd);
                continue;
            }
            if (nearlyEqual(cmd.p1, current, mergeTol))
                continue;   // zero-length segment
            // Fold into the previous LineTo when the vertex between them adds
            // no shape (prev -> current -> cmd.p1 is a straight run).
            if (kept.size() >= 2 && kept.back().type == PathCommandType::LineTo) {
                const QPointF before = endpointOf(kept[kept.size() - 2]);
                if (distanceToChord(current, before, cmd.p1) <= mergeTol) {
                    kept.back().p1 = cmd.p1;
                    current = cmd.p1;
                    continue;
                }
            }
            kept.push_back(cmd);
            current = cmd.p1;
        }
        if (kept.size() < 2) continue;
        for (const PathCommand& cmd : kept)
            out.commands.push_back(cmd);
    }

    out.nodeTypes.assign(out.commands.size(), PathNodeType::Corner);
    out.localBounds = toPainterPath(out).boundingRect();
    return out;
}

// ── Compound-path operations ────────────────────────────────────────────────

VectorPath combine(const std::vector<Operand>& operands, Qt::FillRule fillRule)
{
    VectorPath out;
    out.fillRule = fillRule;
    bool anyClosed = false;

    for (const Operand& operand : operands) {
        const VectorPath ndc = transformed(operand.path, operand.localToNdc);
        for (const Subpath& sp : subpaths(ndc)) {
            if (sp.begin >= sp.end) continue;
            // Each operand's subpaths are appended verbatim. No boolean
            // resolution happens here: Combine builds ONE object out of many
            // contours, which is a different question from what area they
            // enclose together — that is Union's job.
            for (int i = sp.begin; i < sp.end; ++i)
                out.commands.push_back(ndc.commands[i]);
            if (sp.closed) anyClosed = true;
        }
    }

    out.closed = anyClosed;
    out.nodeTypes.assign(out.commands.size(), PathNodeType::Corner);
    out.localBounds = toPainterPath(out).boundingRect();
    return out;
}

std::vector<VectorPath> breakApart(const VectorPath& path)
{
    std::vector<VectorPath> out;
    for (const Subpath& sp : subpaths(path)) {
        if (sp.end - sp.begin < 2) continue;
        VectorPath piece;
        piece.fillRule = path.fillRule;
        piece.closed = sp.closed;
        for (int i = sp.begin; i < sp.end; ++i) {
            piece.commands.push_back(path.commands[i]);
            if (i < static_cast<int>(path.nodeTypes.size()))
                piece.nodeTypes.push_back(path.nodeTypes[i]);
        }
        piece.nodeTypes.resize(piece.commands.size(), PathNodeType::Corner);
        piece.localBounds = toPainterPath(piece).boundingRect();
        out.push_back(std::move(piece));
    }
    return out;
}

// ── Boolean-area operations ─────────────────────────────────────────────────

namespace {

// Qt offers no XOR, and QPainterPath::simplified() is a winding-rule
// resolution (union-like), not an exclusion. (A ∪ B) \ (A ∩ B) is the
// definition, built from the three primitives Qt does have.
QPainterPath exclusiveOr(const QPainterPath& a, const QPainterPath& b)
{
    return a.united(b).subtracted(a.intersected(b));
}

// Flattened, millimetre-space operand paths. Operands with no meaningful area
// are dropped; `space` must be valid.
std::vector<QPainterPath> operandsInMm(const std::vector<Operand>& operands,
                                       const ClipSpace& space,
                                       const Tolerance& tol)
{
    std::vector<QPainterPath> out;
    out.reserve(operands.size());
    for (const Operand& operand : operands) {
        QPainterPath mm = flattenToPainterPath(
            operand.path, operand.localToNdc * space.ndcToMm(), tol.flattenMm);
        if (mm.isEmpty())
            continue;
        // An open contour still bounds an area for the clipper (it closes it
        // implicitly), which is what makes Union of a half-drawn path behave
        // the way Illustrator's Pathfinder does. Only a genuinely degenerate
        // operand is dropped.
        if (totalArea(mm) <= kMinAreaMm2)
            continue;
        out.push_back(std::move(mm));
    }
    return out;
}

// A polyline-only MILLIMETRE-space result -> the NDC VectorPath the document
// stores, REFITTED to lines and Béziers on the way (shape/CurveFit.hpp).
//
// Every operation in this module that goes through an area engine comes back
// in vertices, and the file header says why that cannot be where it stops: on
// an arc no three vertices are collinear, so merging collinear runs recovers
// nothing and a circle that went in as four cubics comes out as a fence of
// hundreds of corner nodes -- heavy to draw, heavy to hit-test, and with no
// handle left to drag.
//
// Run HERE, in millimetres and before the map to NDC, so the tolerance means
// a distance in the material rather than a fraction of the document. Mapping
// afterwards is exact: an affine map of a Bézier is the Bézier of the mapped
// control points.
//
// `Tolerance::fitMm == 0` keeps the old verbatim route -- the polyline as the
// engine emitted it, collinear runs merged in NDC.
VectorPath mmResultToNdc(const QPainterPath& mm, const ClipSpace& space,
                         const Tolerance& tol)
{
    if (tol.fitMm > 0.0) {
        curvefit::FitParams fit;
        fit.toleranceMm = tol.fitMm;
        // The polyline was flattened at flattenMm, so that is exactly how far
        // inside the true curve its chords are allowed to sit.
        fit.chordSlackMm = tol.flattenMm;
        fit.mergeMm = tol.mergeMm;
        return transformed(curvefit::fitPolylinePath(mm, fit), space.mmToNdc());
    }

    // mergeMm is millimetres; NDC spans the document's longer side in two
    // units, so convert rather than reusing the number.
    const double mmPerNdc = std::max(space.documentSizeMm().width(),
                                     space.documentSizeMm().height()) * 0.5;
    Tolerance ndcTol = tol;
    ndcTol.mergeMm = mmPerNdc > 0.0 ? tol.mergeMm / mmPerNdc : 0.0;
    return fromPainterPath(space.mmToNdc().map(mm), ndcTol);
}

} // namespace

bool boolean(BooleanOp op,
             const std::vector<Operand>& operands,
             const ClipSpace& space,
             const Tolerance& tol,
             VectorPath& out)
{
    if (!space.isValid() || operands.size() < 2)
        return false;

    const std::vector<QPainterPath> mm = operandsInMm(operands, space, tol);
    if (mm.size() < 2)
        return false;

    QPainterPath acc = mm.front();
    for (std::size_t i = 1; i < mm.size(); ++i) {
        switch (op) {
        case BooleanOp::Union:        acc = acc.united(mm[i]); break;
        case BooleanOp::Difference:   acc = acc.subtracted(mm[i]); break;
        case BooleanOp::Intersection: acc = acc.intersected(mm[i]); break;
        case BooleanOp::Exclusion:    acc = exclusiveOr(acc, mm[i]); break;
        }
        if (acc.isEmpty())
            return false;
    }

    if (totalArea(acc) <= kMinAreaMm2)
        return false;

    VectorPath result = mmResultToNdc(acc, space, tol);
    if (result.commands.empty())
        return false;
    // Qt's clipper resolves areas into non-overlapping nested contours without
    // guaranteeing opposite winding between outer contours and holes (e.g.
    // concentric Difference emits both contours with the same orientation).
    // Even-odd resolves every nesting depth by parity alone — matching
    // divide() and offsetShapes() — so holes stay hollow on screen, in
    // geometry::deriveContourRoles() (CAM kerf), and in subsequent offsets.
    result.fillRule = Qt::OddEvenFill;
    result.closed = true;
    out = std::move(result);
    return true;
}

namespace {

// Shared tail of divide() and offsetShapes(): mm-space regions -> NDC
// VectorPaths.
std::vector<VectorPath> regionsToNdcPaths(const std::vector<QPainterPath>& regions,
                                          const ClipSpace& space,
                                          const Tolerance& tol)
{
    std::vector<VectorPath> out;
    out.reserve(regions.size());
    for (const QPainterPath& region : regions) {
        VectorPath piece = mmResultToNdc(region, space, tol);
        if (piece.commands.empty()) continue;
        piece.fillRule = Qt::OddEvenFill;   // outer + holes, as built
        piece.closed = true;
        out.push_back(std::move(piece));
    }
    return out;
}

} // namespace

std::vector<VectorPath> divide(const Operand& subject,
                               const std::vector<Operand>& knives,
                               const ClipSpace& space,
                               const Tolerance& tol)
{
    if (!space.isValid() || knives.empty())
        return {};

    const std::vector<QPainterPath> subjectMm = operandsInMm({subject}, space, tol);
    if (subjectMm.empty())
        return {};
    const std::vector<QPainterPath> knivesMm = operandsInMm(knives, space, tol);
    if (knivesMm.empty())
        return {};

    // Every knife splits every surviving cell in two: the part inside it and
    // the part outside. Iterating that over all knives yields the cells of the
    // arrangement restricted to the subject — so three overlapping circles
    // divide into all seven regions, not just three.
    std::vector<QPainterPath> cells{subjectMm.front()};
    for (const QPainterPath& knife : knivesMm) {
        std::vector<QPainterPath> next;
        for (const QPainterPath& cell : cells) {
            const QPainterPath inside = cell.intersected(knife);
            const QPainterPath outside = cell.subtracted(knife);
            if (!inside.isEmpty() && totalArea(inside) > kMinAreaMm2)
                next.push_back(inside);
            if (!outside.isEmpty() && totalArea(outside) > kMinAreaMm2)
                next.push_back(outside);
        }
        if (next.empty())
            return {};
        cells = std::move(next);
    }

    // A cell can still be several disconnected patches (a ring cut by a chord);
    // the user asked for independent objects, so split them.
    std::vector<QPainterPath> regions;
    for (const QPainterPath& cell : cells) {
        for (QPainterPath& region : splitIntoRegions(cell))
            regions.push_back(std::move(region));
    }
    if (regions.size() < 2)
        return {};   // the knives never actually divided anything
    return regionsToNdcPaths(regions, space, tol);
}

std::vector<VectorPath> cutPath(const Operand& subject,
                                const std::vector<Operand>& knives,
                                const ClipSpace& space,
                                const Tolerance& tol)
{
    if (!space.isValid() || knives.empty())
        return {};

    // Cut Path works on CONTOURS, not on filled area, so unlike divide() a
    // zero-area operand (an open path, a straight line) is a perfectly valid
    // subject and a perfectly valid knife. Hence the manual flattening here
    // instead of operandsInMm().
    const QPainterPath subjectMm = flattenToPainterPath(
        subject.path, subject.localToNdc * space.ndcToMm(), tol.flattenMm);
    if (subjectMm.isEmpty())
        return {};

    std::vector<QPolygonF> knifeContours;
    for (const Operand& knife : knives) {
        const QPainterPath mm = flattenToPainterPath(
            knife.path, knife.localToNdc * space.ndcToMm(), tol.flattenMm);
        for (const QPolygonF& poly : mm.toSubpathPolygons()) {
            if (poly.size() >= 2)
                knifeContours.push_back(poly);
        }
    }
    if (knifeContours.empty())
        return {};

    const double eps = tol.mergeMm;
    std::vector<QPolygonF> pieces;

    for (const QPolygonF& contour : subjectMm.toSubpathPolygons()) {
        if (contour.size() < 2) continue;
        // toSubpathPolygons() repeats the first point on a closed contour.
        const bool closed = contour.size() > 2
            && nearlyEqual(contour.front(), contour.back(), eps);
        QPolygonF ring = contour;
        if (closed) ring.removeLast();
        const int vertexCount = ring.size();
        const int segmentCount = closed ? vertexCount : vertexCount - 1;
        if (segmentCount < 1) continue;

        std::vector<Crossing> crossings;
        for (int s = 0; s < segmentCount; ++s) {
            const QPointF& a1 = ring[s];
            const QPointF& a2 = ring[(s + 1) % vertexCount];
            for (const QPolygonF& knife : knifeContours) {
                for (int k = 0; k + 1 < knife.size(); ++k) {
                    double t = 0.0;
                    QPointF p;
                    if (!segmentCrossing(a1, a2, knife[k], knife[k + 1], eps, t, p))
                        continue;
                    crossings.push_back({s, t, p});
                }
            }
        }

        if (crossings.empty()) {
            // Untouched by the knives — pass it through as it was.
            QPolygonF piece = ring;
            if (closed) piece.append(ring.front());
            pieces.push_back(piece);
            continue;
        }

        std::sort(crossings.begin(), crossings.end(),
                  [](const Crossing& a, const Crossing& b) {
                      return a.segment != b.segment ? a.segment < b.segment
                                                    : a.t < b.t;
                  });
        // Two knives crossing at the same point would otherwise shed a
        // zero-length fragment between them.
        crossings.erase(std::unique(crossings.begin(), crossings.end(),
                                    [eps](const Crossing& a, const Crossing& b) {
                                        return nearlyEqual(a.point, b.point, eps);
                                    }),
                        crossings.end());

        // Walk the contour once, emitting an arc per span between crossings.
        // On a closed contour the final arc wraps around to the first
        // crossing, so k cuts produce exactly k pieces; on an open one the
        // head and tail stubs make k+1.
        QPolygonF arc;
        std::vector<QPolygonF> arcs;
        arc.append(closed ? crossings.front().point : ring.front());
        std::size_t nextCrossing = 0;
        const int startSegment = closed ? crossings.front().segment : 0;
        const double startT = closed ? crossings.front().t : 0.0;
        if (closed) nextCrossing = 1;

        for (int step = 0; step < segmentCount; ++step) {
            const int s = closed ? (startSegment + step) % segmentCount : step;
            const QPointF& a2 = ring[(s + 1) % vertexCount];
            // Crossings on this segment, in order, skipping the one we started
            // on and any at a parameter we have already passed.
            for (std::size_t c = nextCrossing; c < crossings.size(); ++c) {
                if (crossings[c].segment != s) continue;
                if (closed && s == startSegment && crossings[c].t < startT) continue;
                arc.append(crossings[c].point);
                if (arc.size() >= 2) arcs.push_back(arc);
                arc.clear();
                arc.append(crossings[c].point);
                nextCrossing = c + 1;
            }
            // Entering the next segment: its start vertex joins the arc unless
            // a crossing already landed there.
            if (!closed && s + 1 >= segmentCount) {
                arc.append(a2);
            } else if (arc.isEmpty() || !nearlyEqual(arc.back(), a2, eps)) {
                arc.append(a2);
            }
        }
        if (closed) {
            // Close the loop back onto the first crossing point.
            if (!nearlyEqual(arc.back(), crossings.front().point, eps))
                arc.append(crossings.front().point);
        }
        if (arc.size() >= 2) arcs.push_back(arc);

        for (QPolygonF& a : arcs) {
            if (a.size() >= 2)
                pieces.push_back(std::move(a));
        }
    }

    if (pieces.size() < 2)
        return {};

    std::vector<VectorPath> out;
    out.reserve(pieces.size());
    for (const QPolygonF& piece : pieces) {
        // addPolygon leaves the subpath OPEN, so a piece reads as closed only
        // when it genuinely returns to where it started -- the convention
        // both the refit and fromPainterPath resolve closedness by.
        QPainterPath mm;
        mm.addPolygon(piece);
        VectorPath vp = mmResultToNdc(mm, space, tol);
        if (vp.commands.size() < 2) continue;
        // Cut Path keeps its results as PATHS: an arc between two crossings is
        // open, and closing it would invent an edge the user never drew (and
        // that a cutter would then burn).
        refreshClosedFlag(vp);
        out.push_back(std::move(vp));
    }
    return out;
}

// ── Offset ──────────────────────────────────────────────────────────────────

namespace {

// Clipper2's work space here is the integer MICRON unit geometry/Units.hpp
// defines for CAM (§C.4), reached from this module's millimetre clip space.
// Integer coordinates are what Clipper2's offset engine is written to be exact
// in, and borrowing the project's one mm<->µm authority means the editor's
// offset and the kerf offset quantize identically — the same drawn edge lands
// on the same µm in both.
Clipper2Lib::Point64 toWorkPoint(const QPointF& mm)
{
    return Clipper2Lib::Point64{units::mmToUm(mm.x()), units::mmToUm(mm.y())};
}

Clipper2Lib::Path64 toWorkPath(const QPolygonF& poly)
{
    Clipper2Lib::Path64 out;
    out.reserve(poly.size());
    for (const QPointF& p : poly)
        out.push_back(toWorkPoint(p));
    return out;
}

QPainterPath fromWorkPaths(const Clipper2Lib::Paths64& paths)
{
    QPainterPath out;
    out.setFillRule(Qt::OddEvenFill);
    for (const Clipper2Lib::Path64& path : paths) {
        if (path.size() < 3) continue;
        QPolygonF poly;
        poly.reserve(static_cast<int>(path.size()));
        for (const Clipper2Lib::Point64& p : path)
            poly.append(QPointF(units::umToMm(p.x), units::umToMm(p.y)));
        out.addPolygon(poly);
        out.closeSubpath();
    }
    return out;
}

Clipper2Lib::JoinType clipperJoin(OffsetJoin join)
{
    switch (join) {
    case OffsetJoin::Round: return Clipper2Lib::JoinType::Round;
    case OffsetJoin::Miter: return Clipper2Lib::JoinType::Miter;
    case OffsetJoin::Bevel: return Clipper2Lib::JoinType::Bevel;
    }
    return Clipper2Lib::JoinType::Round;
}

// Not rounded through mmToUm: a flatten budget finer than a micron would
// quantize to 0, and Clipper2 reads 0 as "use your own default" rather than
// "be exact". Kept as a real-valued µm so the budget degrades smoothly.
double arcToleranceUm(const Tolerance& tol)
{
    return tol.flattenMm * static_cast<double>(units::kMicronPerMm);
}

// The operands resolved into what Clipper2's offset engine needs: ONE oriented
// region for everything that bounds an area, plus the open strokes kept aside.
struct OffsetInput {
    Clipper2Lib::Paths64 region;
    Clipper2Lib::Paths64 strokes;
};

OffsetInput collectOffsetInput(const std::vector<Operand>& operands,
                               const ClipSpace& space, const Tolerance& tol)
{
    OffsetInput input;
    for (const Operand& operand : operands) {
        const QPainterPath mm = flattenToPainterPath(
            operand.path, operand.localToNdc * space.ndcToMm(), tol.flattenMm);
        if (mm.isEmpty())
            continue;

        Clipper2Lib::Paths64 closed;
        for (const QPolygonF& poly : mm.toSubpathPolygons()) {
            if (poly.size() < 2) continue;
            // toSubpathPolygons() repeats the first point on a closed contour —
            // the same test cutPath() uses, so the Qt convention is read one
            // way in this module rather than two.
            const bool isClosed = poly.size() > 2
                && nearlyEqual(poly.front(), poly.back(), tol.mergeMm);
            QPolygonF ring = poly;
            if (isClosed) ring.removeLast();
            if (isClosed) {
                if (ring.size() >= 3)
                    closed.push_back(toWorkPath(ring));
            } else if (ring.size() >= 2) {
                input.strokes.push_back(toWorkPath(ring));
            }
        }
        if (closed.empty())
            continue;

        // Resolved against the OPERAND's own fill rule, which is what decides
        // whether its inner contour is a hole or a second island. The union
        // also supplies the one thing flattening cannot promise and that the
        // offset engine depends on: consistently oriented outer/hole contours.
        // Without it a hole wound the same way as its outline GROWS with the
        // outline instead of shrinking — the defect geometry/Offset.hpp's
        // offsetContours() had to be written around, and that is avoidable
        // here because here the whole region is one body.
        const Clipper2Lib::FillRule rule =
            operand.path.fillRule == Qt::OddEvenFill
                ? Clipper2Lib::FillRule::EvenOdd
                : Clipper2Lib::FillRule::NonZero;
        Clipper2Lib::Paths64 oriented = Clipper2Lib::Union(closed, rule);
        input.region.insert(input.region.end(),
                            std::make_move_iterator(oriented.begin()),
                            std::make_move_iterator(oriented.end()));
    }

    // The operands merged into one region. NonZero because each one's holes now
    // run opposite to their outline, so they cancel to zero and stay holes.
    // Overlapping operands fuse HERE, before a single edge moves, which is what
    // makes the offset of a word follow the word's silhouette instead of each
    // letter's.
    if (!input.region.empty())
        input.region = Clipper2Lib::Union(input.region, Clipper2Lib::FillRule::NonZero);
    return input;
}

// `region` inflated by the signed `delta`, with `strokes` outlined and welded
// in. Two executions rather than one because a group's end type is fixed when
// it is added, and these two need different ones.
Clipper2Lib::Paths64 inflate(const Clipper2Lib::Paths64& region,
                             const Clipper2Lib::Paths64& strokes,
                             double delta, const OffsetParams& params,
                             const Tolerance& tol)
{
    Clipper2Lib::Paths64 solution;
    if (!region.empty()) {
        Clipper2Lib::ClipperOffset off(params.miterLimit, arcToleranceUm(tol));
        off.AddPaths(region, clipperJoin(params.join), Clipper2Lib::EndType::Polygon);
        off.Execute(delta, solution);
    }
    if (strokes.empty())
        return solution;

    // A stroke has no inside, so what it offsets to is the ribbon swept by a
    // pen of radius `delta` — EndType::Round, hence a closed outline of width
    // 2 * delta with round ends.
    Clipper2Lib::Paths64 ribbons;
    Clipper2Lib::ClipperOffset off(params.miterLimit, arcToleranceUm(tol));
    off.AddPaths(strokes, clipperJoin(params.join), Clipper2Lib::EndType::Round);
    off.Execute(std::abs(delta), ribbons);
    if (ribbons.empty())
        return solution;
    if (solution.empty())
        return ribbons;

    // Welded AFTER the inflation, never before: a ribbon merged into the region
    // first would be grown a second time and come out twice as wide.
    solution.insert(solution.end(),
                    std::make_move_iterator(ribbons.begin()),
                    std::make_move_iterator(ribbons.end()));
    return Clipper2Lib::Union(solution, Clipper2Lib::FillRule::NonZero);
}

} // namespace

OffsetResult offsetShapes(const std::vector<Operand>& operands,
                          const ClipSpace& space,
                          const Tolerance& tol,
                          const OffsetParams& params)
{
    OffsetResult result;
    if (!space.isValid() || operands.empty() || params.distanceMm <= 0.0)
        return result;

    const OffsetInput input = collectOffsetInput(operands, space, tol);
    const Clipper2Lib::Paths64 strokes =
        params.outlineOpenPaths ? input.strokes : Clipper2Lib::Paths64{};
    if (input.region.empty() && strokes.empty())
        return result;

    const double delta = params.distanceMm * static_cast<double>(units::kMicronPerMm);
    if (!(delta > 0.0))
        return result;
    auto regionsOf = [&](const Clipper2Lib::Paths64& solution) {
        return regionsToNdcPaths(splitIntoRegions(fromWorkPaths(solution)), space, tol);
    };

    if (params.side != OffsetSide::Inward)
        result.outward = regionsOf(inflate(input.region, strokes, delta, params, tol));
    if (params.side != OffsetSide::Outward) {
        // The strokes sit this one out: there is no ribbon yet for an inward
        // offset to take area away from, and inventing one at +delta just to
        // shrink it back would make Inward mean something different for an open
        // subpath than it means for every closed one.
        result.inward = regionsOf(inflate(input.region, {}, -delta, params, tol));
    }
    return result;
}

// ── Primitive -> path ───────────────────────────────────────────────────────

bool isConvertibleToPath(const ShapeData& data)
{
    return data.metadata.presetId != QLatin1String("path")
        || data.metadata.parametricEditable
        || !data.metadata.parameters.isEmpty();
}

bool convertToPath(ShapeData& data)
{
    if (!isConvertibleToPath(data))
        return false;
    // The VectorPath already IS the primitive's geometry — ShapePresetFactory
    // generated real Move/Line/Cubic commands, never a parametric description
    // evaluated at render time — so nothing about appearance, position or
    // transform changes here. All that goes away is the metadata that lets the
    // shape REGENERATE itself (a rounded rectangle recomputing its corners on
    // resize, the shape tool reopening its parameter controls), which is
    // exactly what makes the nodes freely editable afterwards.
    data.metadata.presetId = QStringLiteral("path");
    data.metadata.parameters.clear();
    data.metadata.parametricEditable = false;
    return true;
}

} // namespace pathops
