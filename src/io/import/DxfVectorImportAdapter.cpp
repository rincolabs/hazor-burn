#include "DxfVectorImportAdapter.hpp"

#include "shape/PathOps.hpp"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QObject>
#include <QPainterPath>
#include <QPair>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <vector>

#include "drw_interface.h"
#include "libdxfrw.h"

namespace {

// ── Coordinate convention ───────────────────────────────────────────────────
// DXF is Y-up; the import IR is Y-down (ImportedVectorElement::path), because
// ImageController::importVectorDocument applies ONE affine map that includes
// the flip to canvas NDC. So every coordinate is negated in Y on the way in,
// here and nowhere else.
//
// That choice also makes the arc maths fall out for free. Qt places a point of
// QPainterPath::arcTo() at (cx + r*cos(a), cy - r*sin(a)); in Y-negated space
// the centre is (Cx, -Cy), so Qt's angle `a` IS the DXF angle, and a
// counter-clockwise DXF sweep is a positive Qt sweep. No sign table.
QPointF ir(const DRW_Coord& c) { return QPointF(c.x, -c.y); }
QPointF ir(double x, double y) { return QPointF(x, -y); }

constexpr double kRad2Deg = 57.29577951308232;

// Hairline for imported contours. DXF lineweight is a plot property, not
// geometry — a cut file's stroke width is decoration, and a visible hairline
// is more useful than a faithful 0.00 mm default that renders as nothing.
constexpr double kHairlineMm = 0.1;

// INSERT recursion ceiling. A block that (directly or not) inserts itself is
// malformed but readable, and without a ceiling it is an infinite expansion.
constexpr int kMaxInsertDepth = 16;

// Sampling density for the geometry that cannot be converted exactly (a
// rational or high-degree spline). Deliberately fine: at this point the
// approximation is already the error, so the only remaining job is to keep it
// below anything the machine can resolve.
constexpr int kSplineSamplesPerSpan = 24;

// A broken file can have thousands of unreadable entities, and a warning list
// that long is not a diagnostic, it is noise. The COUNTS stay exact.
constexpr int kMaxWarnings = 32;

// ── $INSUNITS -> millimetres ────────────────────────────────────────────────
// Code 70 of $INSUNITS, per the DXF reference. Returning 0 means "the file
// does not say", which the caller must NOT silently resolve: a drawing read as
// inches when it meant millimetres comes out 25.4x too big.
double insUnitsToMm(int code)
{
    switch (code) {
    case 1:  return 25.4;             // inches
    case 2:  return 304.8;            // feet
    case 3:  return 1609344.0;        // miles
    case 4:  return 1.0;              // millimetres
    case 5:  return 10.0;             // centimetres
    case 6:  return 1000.0;           // metres
    case 7:  return 1000000.0;        // kilometres
    case 8:  return 2.54e-5;          // microinches
    case 9:  return 0.0254;           // mils
    case 10: return 914.4;            // yards
    case 11: return 1.0e-7;           // angstroms
    case 12: return 1.0e-6;           // nanometres
    case 13: return 0.001;            // microns
    case 14: return 100.0;            // decimetres
    case 15: return 10000.0;          // decametres
    case 16: return 100000.0;         // hectometres
    case 21: return 304.80061;        // US survey feet
    case 22: return 25.400051;        // US survey inch
    case 23: return 914.40183;        // US survey yard
    case 24: return 1609347.2;        // US survey mile
    default: return 0.0;              // 0 = unitless, or anything unknown
    }
}

// ── AutoCAD Colour Index -> RGB ─────────────────────────────────────────────
// 1-9 and 250-255 are fixed; 10-249 are 24 hues of 15 degrees, each in five
// values, each value in a saturated and a washed-out variant. Generated rather
// than tabulated because the structure IS the specification.
QColor aciColor(int index)
{
    static const QColor kFixed[10] = {
        // Index 0 is BYBLOCK, resolved before this is called.
        QColor(  0,   0,   0), QColor(255,   0,   0), QColor(255, 255,   0),
        QColor(  0, 255,   0), QColor(  0, 255, 255), QColor(  0,   0, 255),
        QColor(255,   0, 255),
        // ACI 7 is "white on black" in CAD. On a white document that is an
        // invisible contour, so it imports as black — the same substitution
        // every CAD viewer with a light background makes.
        QColor(  0,   0,   0),
        QColor(128, 128, 128), QColor(192, 192, 192)
    };
    if (index >= 0 && index <= 9)
        return kFixed[index];
    if (index >= 250 && index <= 255) {
        const int v = 51 + (index - 250) * 204 / 5;
        return QColor(v, v, v);
    }
    if (index < 10 || index > 249)
        return kFixed[7];

    static const int kValue[5]   = {255, 165, 127, 76, 38};
    static const int kWashedMin[5] = {127, 105,  81, 48, 24};
    const int offset = index - 10;
    const int hue = (offset / 10) * 15;
    const int step = (offset % 10) / 2;
    const bool washed = (offset % 2) != 0;
    const int value = kValue[step];
    const int minimum = washed ? kWashedMin[step] : 0;
    return QColor::fromHsv(hue, qRound(255.0 * (1.0 - double(minimum) / value)), value);
}

// ── Non-uniform rational B-spline evaluation ────────────────────────────────
// de Boor, the universal fallback: works for any degree, honours weights, and
// is only ever used where an exact conversion is impossible.
QPointF deBoor(const std::vector<QPointF>& ctrl, const std::vector<double>& w,
               const std::vector<double>& knots, int degree, double t)
{
    int span = degree;
    const int last = static_cast<int>(ctrl.size()) - 1;
    while (span < last && knots[span + 1] <= t)
        ++span;

    std::vector<QPointF> d(degree + 1);
    std::vector<double> dw(degree + 1);
    for (int j = 0; j <= degree; ++j) {
        const int i = span - degree + j;
        const double weight = w.empty() ? 1.0 : w[i];
        d[j] = ctrl[i] * weight;
        dw[j] = weight;
    }
    for (int r = 1; r <= degree; ++r) {
        for (int j = degree; j >= r; --j) {
            const int i = span - degree + j;
            const double denom = knots[i + degree - r + 1] - knots[i];
            const double a = denom > 0.0 ? (t - knots[i]) / denom : 0.0;
            d[j] = d[j - 1] * (1.0 - a) + d[j] * a;
            dw[j] = dw[j - 1] * (1.0 - a) + dw[j] * a;
        }
    }
    return dw[degree] != 0.0 ? d[degree] / dw[degree] : d[degree];
}

// Splits a clamped, non-rational B-spline into its Bézier segments by raising
// every interior knot to full multiplicity (Boehm knot insertion — The NURBS
// Book, A5.6). Exact: the output control points describe the same curve, so a
// degree-3 spline becomes cubics with no tolerance involved at all.
// Returns false when the input is not in the form this handles, which is the
// signal to fall back to sampling.
bool decomposeToBezier(const std::vector<QPointF>& ctrl,
                       const std::vector<double>& knots,
                       int degree,
                       std::vector<std::vector<QPointF>>& segments)
{
    const int n = static_cast<int>(ctrl.size()) - 1;
    const int p = degree;
    if (p < 1 || n < p) return false;
    if (static_cast<int>(knots.size()) != n + p + 2) return false;
    const int m = n + p + 1;
    // Clamped only: an unclamped (periodic) knot vector does not start and end
    // on the curve, and the decomposition below assumes it does.
    for (int i = 1; i <= p; ++i) {
        if (knots[i] != knots[0] || knots[m - i] != knots[m])
            return false;
    }

    std::vector<QPointF> q(p + 1);
    std::vector<QPointF> next(p + 1);
    std::vector<double> alphas(p);
    for (int i = 0; i <= p; ++i)
        q[i] = ctrl[i];

    int a = p;
    int b = p + 1;
    bool hasNext = false;
    while (true) {
        const int saveB = b;
        while (b < m && knots[b + 1] == knots[b])
            ++b;
        const int mult = b - saveB + 1;
        if (mult < p) {
            const double numer = knots[b] - knots[a];
            for (int j = p; j > mult; --j)
                alphas[j - mult - 1] = numer / (knots[a + j] - knots[a]);
            const int r = p - mult;
            for (int j = 1; j <= r; ++j) {
                const int save = r - j;
                const int s = mult + j;
                for (int k = p; k >= s; --k) {
                    const double alpha = alphas[k - s];
                    q[k] = q[k] * alpha + q[k - 1] * (1.0 - alpha);
                }
                if (b < m) {
                    next[save] = q[p];
                    hasNext = true;
                }
            }
        }
        segments.push_back(q);
        if (b >= m) break;

        std::vector<QPointF> start(p + 1);
        if (hasNext) {
            for (int i = 0; i <= p - mult; ++i)
                start[i] = next[i];
        }
        for (int i = p - mult; i <= p; ++i)
            start[i] = ctrl[b - p + i];
        q = start;
        hasNext = false;
        a = b;
        ++b;
    }
    return true;
}

// ── Contour stitching ───────────────────────────────────────────────────────
//
// A DXF entity is not an object. Exporters routinely write one SPLINE per
// Bézier span and one LWPOLYLINE per straight run, so a single contour arrives
// as dozens of entities whose endpoints coincide EXACTLY — the sample
// tmp/import-files-example/Apprentice_Maze_Puzzle_Box.dxf is 9281 entities
// describing 833 contours, and its endpoints match to within 1e-6 mm. The SVG
// of that same drawing holds 835. That agreement is the point: the entity
// count carries no information the drawing meant, so recovering the contour is
// exact rather than a heuristic, and there is nothing for the user to decide.
//
// This is not an optimization. An open one-segment contour cannot be CUT:
// Offset passes a non-closed range through unoffset so kerf silently does
// nothing (geometry/Offset.cpp), FillGen skips it because an open subpath
// bounds no area (cam/vector/FillGen.cpp), and deriveContourRoles answers
// Outer for anything with fewer than two contours (geometry/Contour.cpp) — so
// on an exploded part every hole stops being a hole. Stitching rebuilds the
// contour the exporter took apart; closing the chain is what makes it cuttable.

// `src` appended to `dst` as a CONTINUATION: its leading MoveTo is dropped,
// because that point is where `dst` already ends.
//
// QPainterPath::connectPath() would restate it as a lineTo instead, and nine
// thousand zero-length segments are nine thousand degenerate edges for the
// flattener, the offsetter and the travel planner to carry. The sub-tolerance
// discrepancy between the two endpoints is absorbed here, which is the same
// thing "these are the same point" means everywhere else in the pipeline.
void appendAsContinuation(QPainterPath& dst, const QPainterPath& src)
{
    const int count = src.elementCount();
    for (int i = 0; i < count; ++i) {
        const QPainterPath::Element e = src.elementAt(i);
        switch (e.type) {
        case QPainterPath::MoveToElement:
            // Only ever element 0 — openEndpoints() refuses a multi-subpath
            // primitive, so there is no interior MoveTo to lose here.
            break;
        case QPainterPath::LineToElement:
            dst.lineTo(e.x, e.y);
            break;
        case QPainterPath::CurveToElement: {
            // Always followed by exactly two CurveToData elements.
            if (i + 2 >= count) return;
            const QPainterPath::Element c1 = src.elementAt(i + 1);
            const QPainterPath::Element c2 = src.elementAt(i + 2);
            dst.cubicTo(e.x, e.y, c1.x, c1.y, c2.x, c2.y);
            i += 2;
            break;
        }
        case QPainterPath::CurveToDataElement:
            break;   // consumed with its CurveToElement above
        }
    }
}

bool nearlyAt(const QPointF& a, const QPointF& b, double tol)
{
    return std::abs(a.x() - b.x()) <= tol && std::abs(a.y() - b.y()) <= tol;
}

// The two loose ends of a primitive that is a single OPEN subpath — the only
// shape that can be stitched to a neighbour.
//
// A primitive that already closes (a CIRCLE, a full ELLIPSE, an LWPOLYLINE
// with its closed flag) is a finished contour and has no loose end to offer. A
// multi-subpath primitive is refused because appendAsContinuation() would drop
// its interior MoveTo; nothing this adapter emits is one, and that stays true
// by this check rather than by assumption.
bool openEndpoints(const QPainterPath& path, QPointF& head, QPointF& tail, double tol)
{
    const int count = path.elementCount();
    if (count < 2) return false;
    for (int i = 1; i < count; ++i) {
        if (path.elementAt(i).type == QPainterPath::MoveToElement)
            return false;
    }
    const QPainterPath::Element first = path.elementAt(0);
    const QPainterPath::Element last = path.elementAt(count - 1);
    head = QPointF(first.x, first.y);
    tail = QPointF(last.x, last.y);
    return !nearlyAt(head, tail, tol);
}

// Loose ends live on a grid of the join tolerance, so finding the neighbour of
// a point is a probe of nine cells instead of a scan of every other endpoint.
// With 9281 entities that is the difference between milliseconds and minutes.
using EndCell = QPair<qint64, qint64>;

EndCell cellOf(const QPointF& p, double tol)
{
    return EndCell(static_cast<qint64>(std::llround(p.x() / tol)),
                   static_cast<qint64>(std::llround(p.y() / tol)));
}

// ── What one entity became ──────────────────────────────────────────────────
// Entities are converted to geometry the moment they arrive, in the
// coordinates of whatever they arrived in (the model, or a block definition).
// Keeping geometry rather than the DRW_* object is what lets a BLOCK be
// expanded by an INSERT's matrix without copying libdxfrw's types.
struct DxfPrimitive {
    QPainterPath path;
    QString layer;
    QString name;
    int color = 256;   // ACI; 256 = BYLAYER, 0 = BYBLOCK
};

// The placement of one INSERT, kept as parameters rather than a matrix: the
// block's base point is part of the transform, and the block may not have been
// defined yet when the INSERT is read (nothing in DXF orders the BLOCKS
// section). It is composed in expand(), where the definition is known.
struct DxfInsertRef {
    QString blockName;
    QPointF at;
    double angleDeg = 0.0;
    double scaleX = 1.0;
    double scaleY = 1.0;
    QString layer;
    int color = 256;
};

struct DxfBlockDef {
    QPointF base;
    std::vector<DxfPrimitive> primitives;
    std::vector<DxfInsertRef> inserts;
};

struct DxfLayerInfo {
    int color = 7;
    bool visible = true;
};

class DxfBuilder : public DRW_Interface {
public:
    ImportedVectorDocument document;
    double unitMm = 0.0;

    // ── DRW_Interface: the parts that carry geometry ────────────────────
    void addHeader(const DRW_Header* data) override
    {
        if (!data) return;
        const auto it = data->vars.find("$INSUNITS");
        if (it == data->vars.end() || !it->second) return;
        if (it->second->type() != DRW_Variant::INTEGER) return;
        unitMm = insUnitsToMm(it->second->content.i);
    }

    void addLayer(const DRW_Layer& data) override
    {
        DxfLayerInfo info;
        // A negative colour is how DXF says "layer off"; bit 1 of the flags is
        // "frozen". Both mean the layer is not drawn, which maps onto a
        // LayerTreeNode that imports hidden rather than one that is missing.
        info.color = std::abs(data.color);
        info.visible = data.color >= 0 && (data.flags & 1) == 0;
        m_layers.insert(text(data.name), info);
    }

    void addBlock(const DRW_Block& data) override
    {
        m_blockName = text(data.name);
        DxfBlockDef def;
        def.base = ir(data.basePoint);
        m_blocks.insert(m_blockName, def);
    }

    void endBlock() override { m_blockName.clear(); }

    void addInsert(const DRW_Insert& data) override
    {
        // The block is placed so its own base point lands on the insert point,
        // then rotated and scaled about it. A column/row array repeats that
        // placement in the insert's rotated frame, which is where AutoCAD
        // measures the spacing.
        const QString block = text(data.name);
        const QPointF at = ir(data.basePoint);
        const double angle = data.angle * kRad2Deg;
        const double cosA = std::cos(data.angle);
        const double sinA = std::sin(data.angle);
        const int cols = std::max(1, data.colcount);
        const int rows = std::max(1, data.rowcount);

        for (int c = 0; c < cols; ++c) {
            for (int r = 0; r < rows; ++r) {
                const double dx = c * data.colspace;
                const double dy = r * data.rowspace;
                // The array offset is itself rotated, and then Y-negated like
                // every other coordinate here.
                const QPointF offset(dx * cosA - dy * sinA,
                                     -(dx * sinA + dy * cosA));
                DxfInsertRef ref;
                ref.blockName = block;
                ref.at = at + offset;
                ref.angleDeg = angle;
                ref.scaleX = data.xscale;
                ref.scaleY = data.yscale;
                ref.layer = text(data.layer);
                ref.color = data.color;
                if (m_blockName.isEmpty())
                    m_inserts.push_back(ref);
                else
                    m_blocks[m_blockName].inserts.push_back(ref);
            }
        }
    }

    void addLine(const DRW_Line& data) override
    {
        QPainterPath p(ir(data.basePoint));
        p.lineTo(ir(data.secPoint));
        emitPath(p, data, QStringLiteral("Line"));
    }

    void addCircle(const DRW_Circle& data) override
    {
        QPainterPath p;
        p.addEllipse(ir(data.basePoint), data.radious, data.radious);
        emitPath(p, data, QStringLiteral("Circle"));
    }

    void addArc(const DRW_Arc& data) override
    {
        const double start = data.staangle * kRad2Deg;
        double sweep = (data.endangle - data.staangle) * kRad2Deg;
        // DXF stores both ends absolutely and always sweeps counter-clockwise,
        // so an arc crossing 0 degrees arrives with end < start.
        while (sweep <= 0.0) sweep += 360.0;
        const QPointF c = ir(data.basePoint);
        const QRectF box(c.x() - data.radious, c.y() - data.radious,
                         2.0 * data.radious, 2.0 * data.radious);
        QPainterPath p;
        p.arcMoveTo(box, start);
        p.arcTo(box, start, sweep);
        emitPath(p, data, QStringLiteral("Arc"));
    }

    void addEllipse(const DRW_Ellipse& data) override
    {
        // secPoint is the vector from the centre to the major-axis endpoint,
        // and staparam/endparam are the PARAMETRIC angle of that frame — which
        // is exactly the angle QPainterPath::arcTo() takes on a non-square
        // rect, so the arc is built axis-aligned and then mapped.
        const double major = std::hypot(data.secPoint.x, data.secPoint.y);
        if (major <= 0.0) { skip(QStringLiteral("ELLIPSE with a zero major axis")); return; }
        const double minor = major * data.ratio;
        if (minor <= 0.0) { skip(QStringLiteral("ELLIPSE with a zero minor axis")); return; }
        const QRectF box(-major, -minor, 2.0 * major, 2.0 * minor);

        QPainterPath local;
        double sweep = (data.endparam - data.staparam) * kRad2Deg;
        while (sweep < 0.0) sweep += 360.0;
        if (sweep >= 359.9999) {
            local.addEllipse(box);
        } else {
            const double start = data.staparam * kRad2Deg;
            local.arcMoveTo(box, start);
            local.arcTo(box, start, sweep);
        }

        // Maps the axis-aligned arc onto the ellipse's own frame, Y-negated.
        const double mx = data.secPoint.x / major;
        const double my = data.secPoint.y / major;
        const QTransform frame(mx, -my, my, mx, data.basePoint.x, -data.basePoint.y);
        emitPath(frame.map(local), data, QStringLiteral("Ellipse"));
    }

    void addLWPolyline(const DRW_LWPolyline& data) override
    {
        std::vector<QPointF> points;
        std::vector<double> bulges;
        points.reserve(data.vertlist.size());
        bulges.reserve(data.vertlist.size());
        for (const auto& v : data.vertlist) {
            if (!v) continue;
            points.push_back(ir(v->x, v->y));
            bulges.push_back(v->bulge);
        }
        QPainterPath p = polylinePath(points, bulges, (data.flags & 1) != 0);
        if (p.isEmpty()) { skip(QStringLiteral("LWPOLYLINE with fewer than 2 vertices")); return; }
        emitPath(p, data, QStringLiteral("Polyline"));
    }

    void addPolyline(const DRW_Polyline& data) override
    {
        // Bits 8/16/64 mark a 3D mesh or polyface, which is a surface rather
        // than a contour; there is nothing for a cutter to follow in it.
        if (data.flags & (8 | 16 | 64)) {
            skip(QStringLiteral("POLYLINE mesh (3D surface, not a contour)"));
            return;
        }
        std::vector<QPointF> points;
        std::vector<double> bulges;
        points.reserve(data.vertlist.size());
        bulges.reserve(data.vertlist.size());
        for (const auto& v : data.vertlist) {
            if (!v) continue;
            points.push_back(ir(v->basePoint));
            bulges.push_back(v->bulge);
        }
        QPainterPath p = polylinePath(points, bulges, (data.flags & 1) != 0);
        if (p.isEmpty()) { skip(QStringLiteral("POLYLINE with fewer than 2 vertices")); return; }
        emitPath(p, data, QStringLiteral("Polyline"));
    }

    void addSpline(const DRW_Spline* data) override
    {
        if (!data) return;
        std::vector<QPointF> ctrl;
        ctrl.reserve(data->controllist.size());
        for (const auto& c : data->controllist) {
            if (c) ctrl.push_back(ir(*c));
        }
        // A spline given only by fit points carries no basis to evaluate; the
        // fit polygon is the one thing the file does assert about it.
        if (ctrl.size() < 2) {
            std::vector<QPointF> fit;
            for (const auto& f : data->fitlist) {
                if (f) fit.push_back(ir(*f));
            }
            if (fit.size() < 2) { skip(QStringLiteral("SPLINE with no control points")); return; }
            QPainterPath p(fit.front());
            for (size_t i = 1; i < fit.size(); ++i)
                p.lineTo(fit[i]);
            approximate(QStringLiteral("SPLINE defined by fit points only, imported "
                                       "as the polyline through them"));
            emitPath(p, *data, QStringLiteral("Spline"));
            return;
        }

        const bool rational = std::any_of(
            data->weightlist.begin(), data->weightlist.end(),
            [](double w) { return std::abs(w - 1.0) > 1e-9; });

        QPainterPath p;
        if (!rational && data->degree >= 1 && data->degree <= 3
            && spanBezier(ctrl, data->knotslist, data->degree, p)) {
            emitPath(p, *data, QStringLiteral("Spline"));
            return;
        }

        // Everything else — rational, degree above cubic, or a knot vector
        // this does not recognise — is sampled. A cubic Bézier cannot
        // represent a rational or quartic curve exactly, so the honest import
        // is a dense polyline plus a diagnostic, not a silent re-fit.
        p = sampledPath(ctrl, data->weightlist, data->knotslist, data->degree);
        if (p.isEmpty()) { skip(QStringLiteral("SPLINE with an unusable knot vector")); return; }
        approximate(data->degree > 3
            ? QStringLiteral("SPLINE of degree %1 subdivided into line segments")
                  .arg(data->degree)
            : QStringLiteral("rational SPLINE subdivided into line segments"));
        emitPath(p, *data, QStringLiteral("Spline"));
    }

    // ── DRW_Interface: the parts a cutter cannot follow ─────────────────
    // Skipped with a count, never approximated: a laser that engraves a
    // dimension line or a stroked-font substitute for TEXT has cut something
    // the drawing did not ask for.
    void addText(const DRW_Text&) override { skipType(QStringLiteral("TEXT")); }
    void addMText(const DRW_MText&) override { skipType(QStringLiteral("MTEXT")); }
    void addPoint(const DRW_Point&) override { skipType(QStringLiteral("POINT")); }
    void addRay(const DRW_Ray&) override { skipType(QStringLiteral("RAY")); }
    void addXline(const DRW_Xline&) override { skipType(QStringLiteral("XLINE")); }
    void addTrace(const DRW_Trace&) override { skipType(QStringLiteral("TRACE")); }
    void addSolid(const DRW_Solid&) override { skipType(QStringLiteral("SOLID")); }
    void add3dFace(const DRW_3Dface&) override { skipType(QStringLiteral("3DFACE")); }
    void addHatch(const DRW_Hatch*) override { skipType(QStringLiteral("HATCH")); }
    void addLeader(const DRW_Leader*) override { skipType(QStringLiteral("LEADER")); }
    void addImage(const DRW_Image*) override { skipType(QStringLiteral("IMAGE")); }
    void addDimAlign(const DRW_DimAligned*) override { skipDim(); }
    void addDimLinear(const DRW_DimLinear*) override { skipDim(); }
    void addDimRadial(const DRW_DimRadial*) override { skipDim(); }
    void addDimDiametric(const DRW_DimDiametric*) override { skipDim(); }
    void addDimAngular(const DRW_DimAngular*) override { skipDim(); }
    void addDimAngular3P(const DRW_DimAngular3p*) override { skipDim(); }
    void addDimOrdinate(const DRW_DimOrdinate*) override { skipDim(); }

    // ── DRW_Interface: no bearing on geometry ───────────────────────────
    void addLType(const DRW_LType&) override {}
    void addDimStyle(const DRW_Dimstyle&) override {}
    void addVport(const DRW_Vport&) override {}
    void addTextStyle(const DRW_Textstyle&) override {}
    void addAppId(const DRW_AppId&) override {}
    void setBlock(const int) override {}
    void addKnot(const DRW_Entity&) override {}
    void addViewport(const DRW_Viewport&) override {}
    void linkImage(const DRW_ImageDef*) override {}
    void addComment(const char*) override {}
    void addPlotSettings(const DRW_PlotSettings*) override {}

    // ── DRW_Interface: write side, never used ───────────────────────────
    void writeHeader(DRW_Header&) override {}
    void writeBlocks() override {}
    void writeBlockRecords() override {}
    void writeEntities() override {}
    void writeLTypes() override {}
    void writeLayers() override {}
    void writeTextstyles() override {}
    void writeVports() override {}
    void writeDimstyles() override {}
    void writeObjects() override {}
    void writeAppId() override {}

    // Expands every INSERT and turns the collected primitives into IR
    // elements. Called once, after the parse.
    void finish(double mmPerUnit)
    {
        for (const DxfInsertRef& ref : m_inserts)
            expand(ref, QTransform(), 0);

        stitchContours(mmPerUnit);

        const double hairline = mmPerUnit > 0.0 ? kHairlineMm / mmPerUnit : kHairlineMm;
        for (const Primitive& prim : m_model) {
            ImportedVectorElement element;
            element.path = pathops::fromPainterPath(prim.path, pathops::Tolerance{0.0, 0.0});
            if (element.path.commands.empty()) continue;
            pathops::refreshClosedFlag(element.path);
            element.path.localBounds = prim.path.boundingRect();

            const DxfLayerInfo layer = layerInfo(prim.layer);
            element.style.fillEnabled = false;
            element.style.strokeEnabled = true;
            element.style.strokeColor =
                aciColor(prim.color == 256 || prim.color == 0 ? layer.color : prim.color);
            element.style.strokeWidth = hairline;
            element.name = prim.name;
            element.groupTrail = trailFor(prim.layer, prim.group);
            element.visible = layer.visible;
            document.elements.push_back(std::move(element));
        }
    }

private:
    // ── Emission ────────────────────────────────────────────────────────
    struct Primitive : DxfPrimitive { int group = 0; };

    static QString text(const std::string& s)
    {
        return QString::fromUtf8(s.c_str(), static_cast<int>(s.size()));
    }

    DxfLayerInfo layerInfo(const QString& name) const
    {
        const auto it = m_layers.constFind(name);
        return it == m_layers.constEnd() ? DxfLayerInfo() : it.value();
    }

    void emitPath(const QPainterPath& path, const DRW_Entity& entity, const QString& name)
    {
        if (path.elementCount() == 0) return;
        DxfPrimitive prim;
        prim.path = path;
        prim.layer = text(entity.layer);
        prim.color = entity.color;
        prim.name = name;
        if (m_blockName.isEmpty())
            pushModel(prim, 0);
        else
            m_blocks[m_blockName].primitives.push_back(prim);
    }

    void pushModel(const DxfPrimitive& prim, int group)
    {
        Primitive out;
        out.path = prim.path;
        out.layer = prim.layer;
        out.color = prim.color;
        out.name = prim.name;
        out.group = group;
        m_model.push_back(out);
    }

    // ── Stitching ───────────────────────────────────────────────────────
    // Rewrites m_model so each entry is a whole contour rather than one
    // entity. See the note above DxfPrimitive for why this is correctness
    // rather than tuning.

    // Which primitives are ALLOWED to join. Layer, colour and block instance
    // are the three things that make two entities two objects rather than two
    // pieces of one, and joining across any of them would merge geometry the
    // drawing deliberately kept apart — a cut contour into a score contour,
    // say, which is exactly the mistake that burns a part wrong.
    static QString stitchKey(const Primitive& prim)
    {
        return prim.layer + QLatin1Char('\n') + QString::number(prim.color)
             + QLatin1Char('\n') + QString::number(prim.group);
    }

    void stitchContours(double mmPerUnit)
    {
        if (m_model.size() < 2) return;

        // "The same point" is not a new number: pathops::Tolerance::mergeMm is
        // the pipeline's existing answer, and fromPainterPath() below already
        // uses it to decide that a subpath closes. Expressed in the drawing's
        // own units, because that is still the space these paths are in.
        const double tol = pathops::Tolerance{}.mergeMm
                         / (mmPerUnit > 0.0 ? mmPerUnit : 1.0);
        if (!(tol > 0.0)) return;

        const int n = static_cast<int>(m_model.size());
        std::vector<QPointF> head(n);
        std::vector<QPointF> tail(n);
        std::vector<bool> openEnded(n, false);
        std::vector<bool> used(n, false);
        std::vector<QString> keys(n);

        struct LooseEnd { int prim; bool atTail; };
        QHash<EndCell, std::vector<LooseEnd>> grid;

        for (int i = 0; i < n; ++i) {
            if (!openEndpoints(m_model[i].path, head[i], tail[i], tol))
                continue;
            openEnded[i] = true;
            keys[i] = stitchKey(m_model[i]);
            grid[cellOf(head[i], tol)].push_back({i, false});
            grid[cellOf(tail[i], tol)].push_back({i, true});
        }

        // The unused primitive whose head or tail sits on `at`. Nine cells
        // because a point near a cell boundary has its neighbour in the next
        // one; LOWEST index wins so a node where three or more ends meet (a
        // T-junction, which a contour-based format cannot express but a DXF
        // can) resolves the same way on every import. Either choice keeps the
        // geometry intact — only its distribution into objects differs.
        auto findNeighbour = [&](const QPointF& at, const QString& key) -> int {
            const EndCell centre = cellOf(at, tol);
            int best = -1;
            for (qint64 dx = -1; dx <= 1; ++dx) {
                for (qint64 dy = -1; dy <= 1; ++dy) {
                    const auto it = grid.constFind(EndCell(centre.first + dx,
                                                           centre.second + dy));
                    if (it == grid.constEnd()) continue;
                    for (const LooseEnd& end : it.value()) {
                        if (used[end.prim]) continue;
                        if (best >= 0 && end.prim >= best) continue;
                        if (keys[end.prim] != key) continue;
                        const QPointF& p = end.atTail ? tail[end.prim] : head[end.prim];
                        if (!nearlyAt(p, at, tol)) continue;
                        best = end.prim;
                    }
                }
            }
            return best;
        };

        std::vector<Primitive> out;
        out.reserve(m_model.size());
        int absorbed = 0;   // entities that became part of a larger contour
        int closedUp = 0;   // chains that came back to their own start

        // One pass in read order, each chain emitted at the position of its
        // FIRST entity: the IR is in paint order and a stitch must not reshuffle
        // the stack. A chain does pull in entities from later positions — that
        // is inherent to joining, and they are the same object now.
        for (int i = 0; i < n; ++i) {
            if (used[i]) continue;
            used[i] = true;
            if (!openEnded[i]) {
                out.push_back(m_model[i]);
                continue;
            }

            QPainterPath chain = m_model[i].path;
            QPointF chainHead = head[i];
            QPointF chainTail = tail[i];
            int members = 1;
            bool closed = false;

            // Extends from chainTail until nothing more attaches there, or
            // until the chain comes back to its own start. The closure test
            // leads the loop so a ring stops the moment it is a ring, instead
            // of walking off down a spur at a T-junction.
            auto growFromTail = [&] {
                while (true) {
                    if (nearlyAt(chainTail, chainHead, tol)) {
                        chain.closeSubpath();
                        closed = true;
                        return;
                    }
                    const int next = findNeighbour(chainTail, keys[i]);
                    if (next < 0) return;
                    used[next] = true;
                    ++absorbed;
                    ++members;
                    const bool meetsAtTail = nearlyAt(tail[next], chainTail, tol);
                    appendAsContinuation(
                        chain, meetsAtTail ? m_model[next].path.toReversed()
                                           : m_model[next].path);
                    chainTail = meetsAtTail ? head[next] : tail[next];
                }
            };

            // Both directions out of the seed entity, with one walk: grow the
            // tail, then reverse so the former head becomes the tail and grow
            // again. The contour may end up wound opposite to its first
            // entity, which nothing downstream reads — role derivation is a
            // containment test, the fill rule here is even-odd, and Clipper2
            // orients its own input.
            growFromTail();
            if (!closed) {
                chain = chain.toReversed();
                std::swap(chainHead, chainTail);
                growFromTail();
            }
            if (closed) ++closedUp;

            Primitive merged = m_model[i];
            merged.path = chain;
            // The entity kind ("Spline", "Arc") stops being the truth once
            // several of them are one contour.
            if (members > 1)
                merged.name = QStringLiteral("Contour");
            out.push_back(std::move(merged));
        }

        if (absorbed > 0) {
            qInfo().nospace()
                << "DXF import: stitched " << n << " entities into "
                << out.size() << " contours (" << absorbed
                << " joined end to end, " << closedUp << " closed into loops)";
        }
        m_model = std::move(out);
    }

    // One INSERT, expanded. The block's own entities keep their layer unless
    // they are on layer "0", which DXF defines as "inherit the insert's layer"
    // — the rule that makes a block reusable across layers at all.
    void expand(const DxfInsertRef& ref, const QTransform& parent, int depth)
    {
        if (depth >= kMaxInsertDepth) {
            skip(QStringLiteral("INSERT nested deeper than %1 levels").arg(kMaxInsertDepth));
            return;
        }
        const auto it = m_blocks.constFind(ref.blockName);
        if (it == m_blocks.constEnd()) {
            skip(QStringLiteral("INSERT of undefined block \"%1\"").arg(ref.blockName));
            return;
        }
        // Qt applies these last-call-first, so a point travels: base-point
        // shift, scale, rotation, then placement. Rotation reverses sign in
        // Y-negated space (see ir()); the scales do not.
        QTransform local;
        local.translate(ref.at.x(), ref.at.y());
        local.rotate(-ref.angleDeg);
        local.scale(ref.scaleX, ref.scaleY);
        local.translate(-it->base.x(), -it->base.y());
        const QTransform xf = local * parent;
        const int group = ++m_groupSerial;
        m_groupLabels.insert(group, ref.blockName);

        for (const DxfPrimitive& prim : it->primitives) {
            DxfPrimitive placed;
            placed.path = xf.map(prim.path);
            placed.layer = (prim.layer.isEmpty() || prim.layer == QLatin1String("0"))
                               ? ref.layer : prim.layer;
            placed.color = prim.color == 0 ? ref.color : prim.color;
            placed.name = prim.name;
            pushModel(placed, group);
        }
        for (const DxfInsertRef& nested : it->inserts) {
            DxfInsertRef resolved = nested;
            if (resolved.layer.isEmpty() || resolved.layer == QLatin1String("0"))
                resolved.layer = ref.layer;
            if (resolved.color == 0)
                resolved.color = ref.color;
            expand(resolved, xf, depth + 1);
        }
    }

    // A DXF layer is an organizational container, exactly what
    // GroupRole::Layer is; a block instance is a unit, so it nests inside as
    // an ordinary group.
    std::vector<ImportedVectorGroupRef> trailFor(const QString& layer, int group)
    {
        std::vector<ImportedVectorGroupRef> trail;
        ImportedVectorGroupRef layerRef;
        layerRef.serial = layerSerial(layer);
        layerRef.label = layer.isEmpty() ? QStringLiteral("0") : layer;
        layerRef.visible = layerInfo(layer).visible;
        layerRef.isLayer = true;
        trail.push_back(layerRef);
        if (group != 0) {
            ImportedVectorGroupRef blockRef;
            blockRef.serial = group;
            blockRef.label = m_groupLabels.value(group);
            trail.push_back(blockRef);
        }
        return trail;
    }

    int layerSerial(const QString& layer)
    {
        const auto it = m_layerSerials.constFind(layer);
        if (it != m_layerSerials.constEnd())
            return it.value();
        const int serial = ++m_groupSerial;
        m_layerSerials.insert(layer, serial);
        return serial;
    }

    // ── Diagnostics ─────────────────────────────────────────────────────
    // One line per REASON, not per entity: a drawing with 400 dimensions or
    // 372 single-vertex polylines (both real, both seen in the sample files)
    // would otherwise bury every other diagnostic under its own repetition.
    // The counts stay exact.
    void note(const QString& message)
    {
        ImportedVectorDiagnostics& d = document.diagnostics;
        if (d.warnings.size() >= kMaxWarnings || d.warnings.contains(message)) return;
        d.warnings << message;
    }

    void skip(const QString& what)
    {
        ++document.diagnostics.elementsSkipped;
        note(QObject::tr("Skipped %1.").arg(what));
    }

    void skipType(const QString& type)
    {
        ++document.diagnostics.elementsSkipped;
        note(QObject::tr("%1 entities were skipped: they carry no contour to cut.")
                 .arg(type));
    }

    void skipDim()
    {
        ++document.diagnostics.elementsSkipped;
        note(QObject::tr("Dimension entities were skipped: they are annotation, "
                         "not geometry to cut."));
    }

    void approximate(const QString& message)
    {
        ++document.diagnostics.geometryApproximated;
        note(message);
    }

    // ── Geometry helpers ────────────────────────────────────────────────
    // A polyline vertex's bulge is tan(theta/4) of the arc that replaces the
    // chord to the NEXT vertex, signed counter-clockwise. This is where a DXF
    // actually keeps its rounded corners, so dropping it would import a
    // filleted part as a faceted one.
    QPainterPath polylinePath(const std::vector<QPointF>& pts,
                              const std::vector<double>& bulges,
                              bool closed) const
    {
        if (pts.size() < 2) return QPainterPath();
        QPainterPath p(pts.front());
        const size_t segments = closed ? pts.size() : pts.size() - 1;
        for (size_t i = 0; i < segments; ++i) {
            const QPointF& from = pts[i];
            const QPointF& to = pts[(i + 1) % pts.size()];
            const double bulge = i < bulges.size() ? bulges[i] : 0.0;
            if (std::abs(bulge) < 1e-12) {
                p.lineTo(to);
                continue;
            }
            appendBulgeArc(p, from, to, bulge);
        }
        if (closed) p.closeSubpath();
        return p;
    }

    void appendBulgeArc(QPainterPath& p, const QPointF& from, const QPointF& to,
                        double bulge) const
    {
        const double theta = 4.0 * std::atan(bulge);
        const QPointF chord = to - from;
        const double length = std::hypot(chord.x(), chord.y());
        const double half = std::sin(theta / 2.0);
        if (length <= 0.0 || std::abs(half) < 1e-12) { p.lineTo(to); return; }

        const double radius = std::abs((length / 2.0) / half);
        const QPointF unit = chord / length;
        // The chord normal rotated +90 degrees in the DXF frame. Y-negation
        // turns the textbook (-u.y, u.x) into (u.y, -u.x), and getting this
        // sign wrong puts the arc's centre on the far side of the chord — a
        // fillet that bulges outward instead of in.
        const QPointF normal(unit.y(), -unit.x());
        const QPointF mid = (from + to) / 2.0;
        const QPointF centre = mid + normal * ((length / 2.0) / std::tan(theta / 2.0));

        const QRectF box(centre.x() - radius, centre.y() - radius,
                         2.0 * radius, 2.0 * radius);
        const double start = std::atan2(from.y() - centre.y(),
                                        from.x() - centre.x()) * kRad2Deg;
        p.arcTo(box, start, theta * kRad2Deg);
    }

    bool spanBezier(const std::vector<QPointF>& ctrl, const std::vector<double>& knots,
                    int degree, QPainterPath& out) const
    {
        std::vector<std::vector<QPointF>> segments;
        if (!decomposeToBezier(ctrl, knots, degree, segments) || segments.empty())
            return false;
        out = QPainterPath(segments.front().front());
        for (const auto& seg : segments) {
            if (static_cast<int>(seg.size()) != degree + 1) return false;
            switch (degree) {
            case 1: out.lineTo(seg[1]); break;
            case 2: out.quadTo(seg[1], seg[2]); break;
            case 3: out.cubicTo(seg[1], seg[2], seg[3]); break;
            default: return false;
            }
        }
        return true;
    }

    QPainterPath sampledPath(const std::vector<QPointF>& ctrl,
                             const std::vector<double>& weights,
                             const std::vector<double>& knots, int degree) const
    {
        const int n = static_cast<int>(ctrl.size()) - 1;
        if (degree < 1 || n < degree) return QPainterPath();
        if (static_cast<int>(knots.size()) != n + degree + 2) return QPainterPath();
        if (!weights.empty() && weights.size() != ctrl.size()) return QPainterPath();

        const double t0 = knots[degree];
        const double t1 = knots[n + 1];
        if (!(t1 > t0)) return QPainterPath();
        const int steps = std::max(2, (n - degree + 1) * kSplineSamplesPerSpan);

        QPainterPath p(deBoor(ctrl, weights, knots, degree, t0));
        for (int i = 1; i <= steps; ++i) {
            const double t = t0 + (t1 - t0) * double(i) / double(steps);
            p.lineTo(deBoor(ctrl, weights, knots, degree, std::min(t, t1)));
        }
        return p;
    }

    QString m_blockName;
    QHash<QString, DxfBlockDef> m_blocks;
    QHash<QString, DxfLayerInfo> m_layers;
    QHash<QString, int> m_layerSerials;
    QHash<int, QString> m_groupLabels;
    std::vector<DxfInsertRef> m_inserts;
    std::vector<Primitive> m_model;
    int m_groupSerial = 0;
};

} // namespace

QString DxfVectorImportAdapter::adapterName() const
{
    return QObject::tr("DXF drawings");
}

QStringList DxfVectorImportAdapter::supportedExtensions() const
{
    return { QStringLiteral("dxf") };
}

bool DxfVectorImportAdapter::canImport(const QString& filePath) const
{
    if (QFileInfo(filePath).suffix().compare(QLatin1String("dxf"),
                                             Qt::CaseInsensitive) != 0)
        return false;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(2048);
    // Binary DXF announces itself; ASCII DXF opens with group 0/SECTION, but
    // may lead with 999 comments, so the sniff looks for the keyword rather
    // than anchoring at offset zero.
    return head.startsWith("AutoCAD Binary DXF")
        || head.contains("SECTION");
}

ImportedVectorDocument DxfVectorImportAdapter::importFile(const QString& filePath)
{
    DxfBuilder builder;

    // libdxfrw opens the file itself through std::ifstream, which takes a
    // narrow path — so the local 8-bit encoding, not UTF-8.
    const QByteArray nativePath = QFile::encodeName(filePath);
    dxfRW reader(nativePath.constData());
    // ext = true: libdxfrw applies each entity's extrusion vector, which is
    // what turns an entity drawn on a rotated construction plane back into the
    // 2D geometry it describes.
    if (!reader.read(&builder, /*ext=*/true)) {
        ImportedVectorDocument failed;
        failed.errorMessage = QObject::tr("\"%1\" could not be read as a DXF drawing.")
                                  .arg(QFileInfo(filePath).fileName());
        return failed;
    }

    ImportedVectorDocument& doc = builder.document;
    double unitMm = builder.unitMm;
    if (unitMm <= 0.0) {
        // Never guess inches in silence. A drawing whose units are unstated is
        // read as millimetres — the metric default of every CAD tool that
        // omits $INSUNITS — and the user is told, because the alternative
        // reading is a part 25.4x the size it should be.
        unitMm = 1.0;
        doc.diagnostics.warnings
            << QObject::tr("This DXF does not state its units ($INSUNITS); it was "
                           "read as millimetres. Check the size of the imported "
                           "geometry if the drawing was authored in inches.");
    }

    builder.finish(unitMm);
    if (doc.elements.empty()) {
        doc.errorMessage = QObject::tr("This DXF contains no geometry that can be cut "
                                       "(no lines, arcs, polylines or splines).");
        return doc;
    }

    // The IR's viewBox is the geometry's own extent, and physicalSizeMm is
    // that extent in millimetres — which is what makes the importer anchor the
    // part at its true size instead of fitting it to the document. A drawing
    // that is a single horizontal line has a zero-height extent, and an empty
    // box reads as "no geometry at all", so a degenerate axis is padded. The
    // scale survives the padding because it is the RATIO of the two that the
    // importer uses, and both grow together.
    QRectF bounds;
    for (const ImportedVectorElement& element : doc.elements) {
        const QRectF r = element.path.localBounds;
        bounds = bounds.isNull() ? r : bounds.united(r);
    }
    if (bounds.width() <= 0.0)
        bounds.adjust(-0.5, 0.0, 0.5, 0.0);
    if (bounds.height() <= 0.0)
        bounds.adjust(0.0, -0.5, 0.0, 0.5);

    doc.viewBox = bounds;
    doc.hasViewBox = true;
    doc.physicalSizeMm = QSizeF(bounds.width() * unitMm, bounds.height() * unitMm);
    doc.hasPhysicalSize = true;
    doc.success = true;
    return doc;
}
