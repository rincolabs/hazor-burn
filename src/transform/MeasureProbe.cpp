#include "MeasureProbe.hpp"

#include "core/LayerTreeNode.hpp"
#include "geometry/Units.hpp"
#include "transform/SnapTargets.hpp"

#include <QLineF>

#include <algorithm>
#include <cmath>

namespace measure {

namespace {

// Arc length of one indexed segment. A straight segment is exact; a cubic is
// summed over a fixed chord fan rather than the adaptive subdivision
// SnapTargetIndex flattens with, because this number is only ever DISPLAYED
// — nothing is cut from it, and 16 chords hold a curve of the sizes a laser
// bed can hold to far under the 0.01 mm the readout shows.
constexpr int kCurveLengthSamples = 16;

double segmentLength(const snaptargets::Segment& s)
{
    if (s.line)
        return QLineF(s.p0, s.p1).length();

    auto at = [&s](double t) {
        const double u = 1.0 - t;
        const double a = u * u * u;
        const double b = 3.0 * u * u * t;
        const double c = 3.0 * u * t * t;
        const double d = t * t * t;
        return QPointF(a * s.p0.x() + b * s.c1.x() + c * s.c2.x() + d * s.p1.x(),
                       a * s.p0.y() + b * s.c1.y() + c * s.c2.y() + d * s.p1.y());
    };

    double total = 0.0;
    QPointF previous = s.p0;
    for (int i = 1; i <= kCurveLengthSamples; ++i) {
        const QPointF current = at(static_cast<double>(i) / kCurveLengthSamples);
        total += QLineF(previous, current).length();
        previous = current;
    }
    return total;
}

} // namespace

double fromDocumentPx(double px, Unit unit, double resolutionDpi)
{
    // Routed through units:: rather than re-deriving 25.4/dpi here — the one
    // px/mm authority, and the reason a measured 10 mm and a Transform panel
    // 10 mm are the same 10 mm (CAM-ARCHITECTURE.md §C.4).
    const double mm = units::pxToMm(px, resolutionDpi);
    switch (unit) {
    case Unit::Millimeter: return mm;
    case Unit::Centimeter: return mm / 10.0;
    case Unit::Inch:       return mm / units::kMmPerInch;
    case Unit::Pixel:      return px;
    }
    return mm;
}

QString unitSuffix(Unit unit)
{
    switch (unit) {
    case Unit::Millimeter: return QStringLiteral("mm");
    case Unit::Centimeter: return QStringLiteral("cm");
    case Unit::Inch:       return QStringLiteral("in");
    case Unit::Pixel:      return QStringLiteral("px");
    }
    return QStringLiteral("mm");
}

QString format(double value, const Options& options)
{
    return QStringLiteral("%1 %2")
        .arg(value, 0, 'f', std::clamp(options.precision, 0, 6))
        .arg(unitSuffix(options.unit));
}

QString formatAngle(double degrees, const Options& options)
{
    return QStringLiteral("%1°").arg(degrees, 0, 'f', std::clamp(options.precision, 0, 6));
}

Result probe(const snaptargets::SnapTargetIndex* index,
             QPointF startDoc, QPointF endDoc,
             double resolutionDpi, const Options& options)
{
    Result result;
    result.start = startDoc;
    result.end = endDoc;

    const double dxPx = endDoc.x() - startDoc.x();
    const double dyPx = endDoc.y() - startDoc.y();
    const double lengthPx = std::hypot(dxPx, dyPx);
    if (lengthPx < 1e-9)
        return result;

    result.valid = true;
    result.length = fromDocumentPx(lengthPx, options.unit, resolutionDpi);
    result.dx = fromDocumentPx(dxPx, options.unit, resolutionDpi);
    result.dy = fromDocumentPx(-dyPx, options.unit, resolutionDpi);
    result.angleDeg = std::atan2(-dyPx, dxPx) * 180.0 / M_PI;

    if (index) {
        for (const snaptargets::Crossing& crossing : index->crossings(startDoc, endDoc))
            result.crossings.push_back({crossing.point, crossing.t});
    }

    // The endpoints join the crossing list rather than being handled apart
    // from it, so "distance from where I started to the first edge" is the
    // same kind of answer as any other gap and needs no second code path.
    if (options.includeEndpoints) {
        if (result.crossings.empty() || result.crossings.front().t > 0.0)
            result.crossings.insert(result.crossings.begin(), {startDoc, 0.0});
        if (result.crossings.back().t < 1.0)
            result.crossings.push_back({endDoc, 1.0});
    }

    if (result.crossings.size() >= 2) {
        const QPointF first = result.crossings.front().point;
        const QPointF last = result.crossings.back().point;
        result.between = fromDocumentPx(QLineF(first, last).length(),
                                        options.unit, resolutionDpi);
        result.hasBetween = true;
    }

    if (options.showBetween) {
        for (size_t i = 1; i < result.crossings.size(); ++i) {
            Span span;
            span.a = result.crossings[i - 1].point;
            span.b = result.crossings[i].point;
            span.length = fromDocumentPx(QLineF(span.a, span.b).length(),
                                         options.unit, resolutionDpi);
            span.labelled = span.length >= options.minSpanLength;
            result.spans.push_back(span);
        }
    }

    return result;
}

HoverInfo hover(const snaptargets::SnapTargetIndex* index,
                QPointF pointDoc, double resolutionDpi,
                const Options& options)
{
    HoverInfo info;
    if (!index)
        return info;

    // query() rejects a null region, and a point IS a null QRectF, so the
    // cell lookup gets a hair of area. Containment below is still tested
    // against the bare point.
    QRectF region(pointDoc, pointDoc);
    region.adjust(-0.5, -0.5, 0.5, 0.5);

    std::vector<int> candidates;
    index->query(region, candidates);
    if (candidates.empty())
        return info;

    // SMALLEST box wins, which is how a part inside a sheet, or a hole inside
    // a part, reports itself rather than the thing it sits in. This is a box
    // test and not a real hit test on purpose: the answer is the object's
    // DIMENSIONS, so hovering anywhere over its extent is the gesture that
    // asks for them — requiring the cursor to land on a hairline stroke would
    // make the most useful half of the tool fiddly to reach.
    int best = -1;
    double bestArea = 0.0;
    for (int candidate : candidates) {
        const QRectF& bounds = index->items()[static_cast<size_t>(candidate)].bounds;
        if (!bounds.contains(pointDoc))
            continue;
        const double area = bounds.width() * bounds.height();
        if (best < 0 || area < bestArea) {
            best = candidate;
            bestArea = area;
        }
    }
    if (best < 0)
        return info;

    const snaptargets::Item& item = index->items()[static_cast<size_t>(best)];
    info.valid = true;
    info.name = item.node ? item.node->name : QString();
    info.boundsDoc = item.bounds;
    info.width = fromDocumentPx(item.bounds.width(), options.unit, resolutionDpi);
    info.height = fromDocumentPx(item.bounds.height(), options.unit, resolutionDpi);
    info.x = fromDocumentPx(item.bounds.left(), options.unit, resolutionDpi);
    info.y = fromDocumentPx(item.bounds.top(), options.unit, resolutionDpi);

    if (item.hasGeometry) {
        double totalPx = 0.0;
        for (const snaptargets::Segment& segment : index->segments(best))
            totalPx += segmentLength(segment);
        // A shape layer with no segments is a degenerate path (a single
        // MoveTo); reporting "0 mm" of outline would read as a measurement
        // rather than as an absence.
        if (totalPx > 0.0) {
            info.pathLength = fromDocumentPx(totalPx, options.unit, resolutionDpi);
            info.hasPathLength = true;
        }
    }

    return info;
}

} // namespace measure
