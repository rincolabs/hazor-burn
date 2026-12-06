#include "SnapEngine.hpp"

#include "transform/SnapTargets.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <QByteArray>
#include <QDebug>
#include <QLineF>
#include <QPair>

namespace {

bool snapDebugEnabled()
{
    static const bool enabled = [] {
        const QByteArray value = qgetenv("IMAGE_EDITOR_SNAP_DEBUG").trimmed().toLower();
        return !value.isEmpty() && value != "0" && value != "false" && value != "off";
    }();
    return enabled;
}

// How many nearby objects may contribute POINT references per query. Bbox
// references cost one rect each and are uncapped; these need real geometry.
constexpr int kMaxPointItems = 8;
constexpr int kMaxIntersectionItems = 4;
// Per-object segment budget for curve projection and intersections. Past this
// an object still offers its box, nodes and edges — just not its curves.
constexpr size_t kMaxCurveSegments = 2000;

int rank(SnapReference reference)
{
    return static_cast<int>(reference);
}

struct AxisCandidate {
    qreal source = 0.0;
    qreal target = 0.0;
    QString label;
    SnapReference reference = SnapReference::Grid;
    qreal screenDistance = std::numeric_limits<qreal>::max();
    bool valid = false;
};

struct PointCandidate {
    QPointF source;
    QPointF target;
    QString label;
    SnapReference reference = SnapReference::PathPoint;
    qreal screenDistance = std::numeric_limits<qreal>::max();
    bool valid = false;
};

// Total ordering: kind, then screen distance, then target. The last term keeps
// two equidistant candidates from resolving by visit order.
bool better(const AxisCandidate& candidate, const AxisCandidate& best)
{
    if (!best.valid)
        return true;
    if (rank(candidate.reference) != rank(best.reference))
        return rank(candidate.reference) < rank(best.reference);
    if (std::abs(candidate.screenDistance - best.screenDistance) > 1e-9)
        return candidate.screenDistance < best.screenDistance;
    return candidate.target < best.target;
}

bool better(const PointCandidate& candidate, const PointCandidate& best)
{
    if (!best.valid)
        return true;
    if (rank(candidate.reference) != rank(best.reference))
        return rank(candidate.reference) < rank(best.reference);
    if (std::abs(candidate.screenDistance - best.screenDistance) > 1e-9)
        return candidate.screenDistance < best.screenDistance;
    if (candidate.target.x() != best.target.x())
        return candidate.target.x() < best.target.x();
    return candidate.target.y() < best.target.y();
}

qreal nearestGridLine(qreal value, qreal origin, qreal spacing)
{
    if (spacing <= 1e-6)
        return value;
    return origin + std::round((value - origin) / spacing) * spacing;
}

QString referenceName(SnapReference reference)
{
    switch (reference) {
    case SnapReference::Intersection: return QStringLiteral("Intersection");
    case SnapReference::Node:         return QStringLiteral("Node");
    case SnapReference::Corner:       return QStringLiteral("Corner");
    case SnapReference::Guide:        return QStringLiteral("Guide");
    case SnapReference::ObjectEdge:   return QStringLiteral("Object Edge");
    case SnapReference::ObjectCenter: return QStringLiteral("Object Center");
    case SnapReference::CanvasBounds: return QStringLiteral("Canvas");
    case SnapReference::CanvasCenter: return QStringLiteral("Canvas Center");
    case SnapReference::PathPoint:    return QStringLiteral("Path");
    case SnapReference::Grid:         return QStringLiteral("Grid");
    }
    return {};
}

// The one resolver: every reference is offered here and the winner decided
// once. Nothing outside this class may adjust a position.
class Resolver {
public:
    Resolver(const SnapContext& context, const SnapSources& sources)
        : m_ctx(context)
        , m_sources(sources)
        , m_tolerance(std::clamp(context.snapSettings.toleranceScreenPx,
                                 SnapSettings::kMinToleranceScreenPx,
                                 SnapSettings::kMaxToleranceScreenPx))
        , m_pxPerDocX(std::max<qreal>(1e-4, context.screenPixelsPerDocumentX))
        , m_pxPerDocY(std::max<qreal>(1e-4, context.screenPixelsPerDocumentY))
        , m_tolDocX(m_tolerance / m_pxPerDocX)
        , m_tolDocY(m_tolerance / m_pxPerDocY)
    {}

    void setBoxSources(const QRectF& bounds)
    {
        m_bounds = bounds;
        if (m_sources.left)    m_xSources.push_back({bounds.left(),       QStringLiteral("Left")});
        if (m_sources.centerX) m_xSources.push_back({bounds.center().x(), QStringLiteral("Center X")});
        if (m_sources.right)   m_xSources.push_back({bounds.right(),      QStringLiteral("Right")});
        if (m_sources.top)     m_ySources.push_back({bounds.top(),        QStringLiteral("Top")});
        if (m_sources.centerY) m_ySources.push_back({bounds.center().y(), QStringLiteral("Center Y")});
        if (m_sources.bottom)  m_ySources.push_back({bounds.bottom(),     QStringLiteral("Bottom")});
        for (const auto& x : m_xSources) {
            for (const auto& y : m_ySources)
                m_pointSources.push_back(QPointF(x.first, y.first));
        }
        // Only CORNERS reach the continuous references: an edge midpoint
        // landing on a curve is not something a user aims for.
        if (m_sources.left && m_sources.top)     m_cornerSources.push_back(bounds.topLeft());
        if (m_sources.right && m_sources.top)    m_cornerSources.push_back(bounds.topRight());
        if (m_sources.left && m_sources.bottom)  m_cornerSources.push_back(bounds.bottomLeft());
        if (m_sources.right && m_sources.bottom) m_cornerSources.push_back(bounds.bottomRight());
    }

    void setPointSource(const QPointF& point)
    {
        m_bounds = QRectF(point, QSizeF(0.0, 0.0));
        m_xSources.push_back({point.x(), QStringLiteral("Point X")});
        m_ySources.push_back({point.y(), QStringLiteral("Point Y")});
        m_pointSources.push_back(point);
        m_cornerSources.push_back(point);
    }

    void run()
    {
        addCanvasAndGuides();
        addGrid();
        addObjects();
    }

    SnapResult result() const
    {
        SnapResult out;
        const int noAxis = std::numeric_limits<int>::max();
        const int axisRank = std::min(m_bestX.valid ? rank(m_bestX.reference) : noAxis,
                                      m_bestY.valid ? rank(m_bestY.reference) : noAxis);
        if (m_bestPoint.valid && rank(m_bestPoint.reference) < axisRank) {
            out.snappedX = true;
            out.snappedY = true;
            out.snapOffset = m_bestPoint.target - m_bestPoint.source;
            SnapIndicator indicator;
            indicator.reference = m_bestPoint.reference;
            indicator.label = m_bestPoint.label;
            indicator.hasPoint = true;
            indicator.point = m_bestPoint.target;
            indicator.axis = SnapAxis::X;
            indicator.position = m_bestPoint.target.x();
            out.indicators.push_back(indicator);
            indicator.axis = SnapAxis::Y;
            indicator.position = m_bestPoint.target.y();
            out.indicators.push_back(indicator);
            out.adjustedDelta = out.snapOffset;
            return out;
        }

        if (m_bestX.valid) {
            out.snappedX = true;
            out.snapOffset.setX(m_bestX.target - m_bestX.source);
            out.indicators.push_back({SnapAxis::X, m_bestX.target, m_bestX.label,
                                      m_bestX.reference, false, {}});
        }
        if (m_bestY.valid) {
            out.snappedY = true;
            out.snapOffset.setY(m_bestY.target - m_bestY.source);
            out.indicators.push_back({SnapAxis::Y, m_bestY.target, m_bestY.label,
                                      m_bestY.reference, false, {}});
        }
        out.adjustedDelta = out.snapOffset;
        return out;
    }

private:
    void considerX(qreal target, SnapReference reference, const QString& label)
    {
        for (const auto& source : m_xSources) {
            const qreal distance = std::abs(target - source.first) * m_pxPerDocX;
            if (distance > m_tolerance)
                continue;
            AxisCandidate candidate{source.first, target, label, reference, distance, true};
            if (better(candidate, m_bestX))
                m_bestX = candidate;
        }
    }

    void considerY(qreal target, SnapReference reference, const QString& label)
    {
        for (const auto& source : m_ySources) {
            const qreal distance = std::abs(target - source.first) * m_pxPerDocY;
            if (distance > m_tolerance)
                continue;
            AxisCandidate candidate{source.first, target, label, reference, distance, true};
            if (better(candidate, m_bestY))
                m_bestY = candidate;
        }
    }

    void considerPoint(const QPointF& target, SnapReference reference,
                       const std::vector<QPointF>& sources)
    {
        for (const QPointF& source : sources) {
            const qreal dx = (target.x() - source.x()) * m_pxPerDocX;
            const qreal dy = (target.y() - source.y()) * m_pxPerDocY;
            const qreal distance = std::hypot(dx, dy);
            if (distance > m_tolerance)
                continue;
            PointCandidate candidate{source, target, referenceName(reference),
                                     reference, distance, true};
            if (better(candidate, m_bestPoint))
                m_bestPoint = candidate;
        }
    }

    void addCanvasAndGuides()
    {
        const qreal docW = m_ctx.documentSize.width();
        const qreal docH = m_ctx.documentSize.height();

        if (m_ctx.snapSettings.snapToCanvasBounds) {
            considerX(0.0, SnapReference::CanvasBounds, QStringLiteral("Canvas Left"));
            considerX(docW, SnapReference::CanvasBounds, QStringLiteral("Canvas Right"));
            considerY(0.0, SnapReference::CanvasBounds, QStringLiteral("Canvas Top"));
            considerY(docH, SnapReference::CanvasBounds, QStringLiteral("Canvas Bottom"));
        }
        if (m_ctx.snapSettings.snapToCanvasCenter) {
            considerX(docW * 0.5, SnapReference::CanvasCenter, QStringLiteral("Center X"));
            considerY(docH * 0.5, SnapReference::CanvasCenter, QStringLiteral("Center Y"));
        }
        if (m_ctx.snapSettings.snapToGuides
            && m_ctx.guideSettings.snapToGuides
            && m_ctx.guideSettings.showGuides) {
            for (const Guide& guide : m_ctx.guides) {
                const QString label = QStringLiteral("Guide %1 px").arg(guide.position, 0, 'f', 0);
                if (guide.orientation == GuideOrientation::Vertical)
                    considerX(guide.position, SnapReference::Guide, label);
                else
                    considerY(guide.position, SnapReference::Guide, label);
            }
        }
    }

    void addGrid()
    {
        if (!m_ctx.snapSettings.snapToGrid)
            return;
        // Grid VISIBILITY is not consulted: the spec makes the two
        // independent, so a hidden grid still snaps.
        const QSizeF spacing = m_ctx.gridSettings.spacingPx(m_ctx.resolutionDpi);
        const QPointF origin = m_ctx.gridSettings.originPx(m_ctx.resolutionDpi);
        for (const auto& source : m_xSources) {
            considerX(nearestGridLine(source.first, origin.x(), spacing.width()),
                      SnapReference::Grid, QStringLiteral("Grid X"));
        }
        for (const auto& source : m_ySources) {
            considerY(nearestGridLine(source.first, origin.y(), spacing.height()),
                      SnapReference::Grid, QStringLiteral("Grid Y"));
        }
    }

    void addObjects()
    {
        const SnapSettings& s = m_ctx.snapSettings;
        if (!s.snapToObjects || !m_ctx.objects || m_ctx.objects->isEmpty())
            return;
        const snaptargets::SnapTargetIndex& index = *m_ctx.objects;
        const QRectF extent = index.extent();

        // 1-D references are queried as BANDS — an edge alignment is
        // legitimately long-distance — and an axis with no source is skipped.
        if ((s.snapToEdges || s.snapToCenters) && !m_xSources.empty()) {
            m_scratch.clear();
            index.query(QRectF(m_bounds.left() - m_tolDocX, extent.top(),
                               m_bounds.width() + 2.0 * m_tolDocX,
                               std::max<qreal>(1.0, extent.height())), m_scratch);
            for (int idx : m_scratch) {
                const QRectF& b = index.items()[idx].bounds;
                if (s.snapToEdges) {
                    considerX(b.left(), SnapReference::ObjectEdge, QStringLiteral("Object Left"));
                    considerX(b.right(), SnapReference::ObjectEdge, QStringLiteral("Object Right"));
                }
                if (s.snapToCenters)
                    considerX(b.center().x(), SnapReference::ObjectCenter, QStringLiteral("Object Center X"));
            }
        }

        if ((s.snapToEdges || s.snapToCenters) && !m_ySources.empty()) {
            m_scratch.clear();
            index.query(QRectF(extent.left(), m_bounds.top() - m_tolDocY,
                               std::max<qreal>(1.0, extent.width()),
                               m_bounds.height() + 2.0 * m_tolDocY), m_scratch);
            for (int idx : m_scratch) {
                const QRectF& b = index.items()[idx].bounds;
                if (s.snapToEdges) {
                    considerY(b.top(), SnapReference::ObjectEdge, QStringLiteral("Object Top"));
                    considerY(b.bottom(), SnapReference::ObjectEdge, QStringLiteral("Object Bottom"));
                }
                if (s.snapToCenters)
                    considerY(b.center().y(), SnapReference::ObjectCenter, QStringLiteral("Object Center Y"));
            }
        }

        if (!s.snapToCorners && !s.snapToNodes && !s.snapToPaths && !s.snapToIntersections)
            return;

        const QRectF window = m_bounds.adjusted(-m_tolDocX, -m_tolDocY, m_tolDocX, m_tolDocY);
        m_scratch.clear();
        index.query(window, m_scratch);
        if (m_scratch.empty())
            return;

        // Nearest-first, then capped: the references below flatten real
        // geometry, so how many objects do so per mouse move must be bounded.
        const QPointF focus = m_bounds.center();
        std::sort(m_scratch.begin(), m_scratch.end(), [&](int a, int b) {
            const QRectF& ra = index.items()[a].bounds;
            const QRectF& rb = index.items()[b].bounds;
            const qreal da = QLineF(focus, ra.center()).length();
            const qreal db = QLineF(focus, rb.center()).length();
            if (std::abs(da - db) > 1e-9)
                return da < db;
            return a < b;
        });
        if (m_scratch.size() > static_cast<size_t>(kMaxPointItems))
            m_scratch.resize(kMaxPointItems);

        for (int idx : m_scratch) {
            const snaptargets::Item& item = index.items()[idx];
            if (s.snapToCorners) {
                considerPoint(item.bounds.topLeft(), SnapReference::Corner, m_pointSources);
                considerPoint(item.bounds.topRight(), SnapReference::Corner, m_pointSources);
                considerPoint(item.bounds.bottomLeft(), SnapReference::Corner, m_pointSources);
                considerPoint(item.bounds.bottomRight(), SnapReference::Corner, m_pointSources);
            }
            if (!item.hasGeometry)
                continue;
            if (s.snapToNodes) {
                for (const QPointF& anchor : index.anchors(idx)) {
                    if (window.contains(anchor))
                        considerPoint(anchor, SnapReference::Node, m_pointSources);
                }
            }
            if (s.snapToPaths && index.segments(idx).size() <= kMaxCurveSegments) {
                for (const QPointF& corner : m_cornerSources) {
                    const snaptargets::Projection projection =
                        index.project(idx, corner, std::max(m_tolDocX, m_tolDocY));
                    if (projection.valid)
                        considerPoint(projection.point, SnapReference::PathPoint, {corner});
                }
            }
        }

        if (!s.snapToIntersections || m_cornerSources.empty())
            return;
        const int intersectionItems = std::min<int>(static_cast<int>(m_scratch.size()),
                                                    kMaxIntersectionItems);
        for (int i = 0; i < intersectionItems; ++i) {
            if (!index.items()[m_scratch[i]].hasGeometry
                || index.segments(m_scratch[i]).size() > kMaxCurveSegments)
                continue;
            for (int j = i + 1; j < intersectionItems; ++j) {
                if (!index.items()[m_scratch[j]].hasGeometry
                    || index.segments(m_scratch[j]).size() > kMaxCurveSegments)
                    continue;
                for (const QPointF& hit : index.intersections(m_scratch[i], m_scratch[j])) {
                    if (window.contains(hit))
                        considerPoint(hit, SnapReference::Intersection, m_cornerSources);
                }
            }
        }
    }

    const SnapContext& m_ctx;
    SnapSources m_sources;
    qreal m_tolerance;
    qreal m_pxPerDocX;
    qreal m_pxPerDocY;
    qreal m_tolDocX;
    qreal m_tolDocY;

    QRectF m_bounds;
    std::vector<QPair<qreal, QString>> m_xSources;
    std::vector<QPair<qreal, QString>> m_ySources;
    std::vector<QPointF> m_pointSources;
    std::vector<QPointF> m_cornerSources;
    std::vector<int> m_scratch;

    AxisCandidate m_bestX;
    AxisCandidate m_bestY;
    PointCandidate m_bestPoint;
};

bool contextUsable(const SnapContext& context)
{
    return context.snapSettings.enabled && !context.documentSize.isEmpty();
}

} // namespace

SnapResult SnapEngine::snapMove(const QRectF& movingBounds,
                                const QPointF& proposedDelta,
                                const SnapContext& context)
{
    const QRectF moved = movingBounds.translated(proposedDelta);
    SnapResult result = snapBounds(moved, context);
    result.adjustedDelta = proposedDelta + result.snapOffset;
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[SnapEngine][move]"
            << "startBounds" << movingBounds
            << "proposedDelta" << proposedDelta
            << "movedBounds" << moved
            << "snapOffset" << result.snapOffset
            << "adjustedDelta" << result.adjustedDelta
            << "snappedX" << result.snappedX
            << "snappedY" << result.snappedY
            << "indicatorCount" << result.indicators.size();
    }
    return result;
}

SnapResult SnapEngine::snapBounds(const QRectF& movedBounds,
                                  const SnapContext& context,
                                  const SnapSources& sources)
{
    if (!contextUsable(context))
        return {};

    Resolver resolver(context, sources);
    resolver.setBoxSources(movedBounds.normalized());
    resolver.run();
    const SnapResult result = resolver.result();
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[SnapEngine][bounds]"
            << "bounds" << movedBounds.normalized()
            << "snappedX" << result.snappedX
            << "snappedY" << result.snappedY
            << "snapOffset" << result.snapOffset
            << "reference" << (result.indicators.isEmpty()
                                   ? QString()
                                   : referenceName(result.indicators.front().reference));
    }
    return result;
}

SnapResult SnapEngine::snapPoint(const QPointF& documentPoint, const SnapContext& context)
{
    if (!contextUsable(context))
        return {};

    Resolver resolver(context, SnapSources{});
    resolver.setPointSource(documentPoint);
    resolver.run();
    const SnapResult result = resolver.result();
    if (snapDebugEnabled()) {
        qInfo().noquote()
            << "[SnapEngine][point]"
            << "point" << documentPoint
            << "snapOffset" << result.snapOffset
            << "reference" << (result.indicators.isEmpty()
                                   ? QString()
                                   : referenceName(result.indicators.front().reference));
    }
    return result;
}

ResizeSnapResult SnapEngine::snapResize(const ResizeSnapRequest& request,
                                        const SnapContext& context)
{
    ResizeSnapResult out;
    if (!contextUsable(context))
        return out;

    const QRectF bounds = request.bounds.normalized();
    if (bounds.isEmpty())
        return out;

    SnapSources sources;
    sources.left = false;
    sources.right = false;
    sources.top = false;
    sources.bottom = false;
    sources.centerX = false;
    sources.centerY = false;

    const qreal dxHandle = request.handleDoc.x() - request.anchorDoc.x();
    const qreal dyHandle = request.handleDoc.y() - request.anchorDoc.y();

    if (request.axisAligned) {
        // Only the edge(s) actually owned by the dragged handle may snap:
        // a side handle dragged proportionally moves the perpendicular edges
        // passively around the center anchor, and letting them snap hijacks
        // the handle with 2x aspect-amplified jumps. Checking handleDoc
        // against anchorDoc also stays exact across 90/180/270 deg rotations
        // and flips across the anchor.
        if (std::abs(dxHandle) > 1e-3) {
            sources.right = dxHandle > 0.0;
            sources.left  = dxHandle < 0.0;
        }
        if (std::abs(dyHandle) > 1e-3) {
            sources.bottom = dyHandle > 0.0;
            sources.top    = dyHandle < 0.0;
        }
    } else if (!request.startBounds.isEmpty()) {
        const qreal eps = 0.5;
        const QRectF s = request.startBounds.normalized();
        sources.left   = std::abs(bounds.left()   - s.left())   > eps
                         && std::abs(bounds.left()   - request.anchorDoc.x()) > 1e-3;
        sources.right  = std::abs(bounds.right()  - s.right())  > eps
                         && std::abs(bounds.right()  - request.anchorDoc.x()) > 1e-3;
        sources.top    = std::abs(bounds.top()    - s.top())    > eps
                         && std::abs(bounds.top()    - request.anchorDoc.y()) > 1e-3;
        sources.bottom = std::abs(bounds.bottom() - s.bottom()) > eps
                         && std::abs(bounds.bottom() - request.anchorDoc.y()) > 1e-3;
    } else {
        sources.left   = std::abs(bounds.left()   - request.anchorDoc.x()) > 1e-3;
        sources.right  = std::abs(bounds.right()  - request.anchorDoc.x()) > 1e-3;
        sources.top    = std::abs(bounds.top()    - request.anchorDoc.y()) > 1e-3;
        sources.bottom = std::abs(bounds.bottom() - request.anchorDoc.y()) > 1e-3;
    }

    if (!sources.left && !sources.right && !sources.top && !sources.bottom)
        return out;

    const SnapResult snap = snapBounds(bounds, context, sources);
    if (!snap.snapped())
        return out;

    struct AxisCandidateFactor {
        bool valid = false;
        qreal factor = 1.0;
        qreal rayScreenJump = std::numeric_limits<qreal>::max();
        SnapIndicator indicator;
    };

    auto factorFor = [&](SnapAxis axis, bool snappedAxis, qreal offset, qreal anchor) {
        AxisCandidateFactor cand;
        if (!snappedAxis)
            return cand;
        for (const SnapIndicator& indicator : snap.indicators) {
            if (indicator.axis != axis)
                continue;
            const qreal span = (indicator.position - offset) - anchor;
            if (std::abs(span) < 1e-3)
                return cand;
            const qreal factor = (span + offset) / span;
            if (!std::isfinite(factor) || factor <= 1e-3)
                return cand;
            cand.valid = true;
            cand.factor = factor;
            cand.indicator = indicator;
            return cand;
        }
        return cand;
    };

    AxisCandidateFactor xCand = factorFor(SnapAxis::X, snap.snappedX,
                                          snap.snapOffset.x(), request.anchorDoc.x());
    AxisCandidateFactor yCand = factorFor(SnapAxis::Y, snap.snappedY,
                                          snap.snapOffset.y(), request.anchorDoc.y());
    if (!xCand.valid && !yCand.valid)
        return out;

    const bool uniformScale = request.proportional || !request.axisAligned;
    if (!uniformScale) {
        out.snapped = true;
        out.scaleX = xCand.valid ? xCand.factor : 1.0;
        out.scaleY = yCand.valid ? yCand.factor : 1.0;
        const bool keepPoint = xCand.valid && yCand.valid;
        if (xCand.valid) {
            if (!keepPoint) xCand.indicator.hasPoint = false;
            out.indicators.push_back(xCand.indicator);
        }
        if (yCand.valid) {
            if (!keepPoint) yCand.indicator.hasPoint = false;
            out.indicators.push_back(yCand.indicator);
        }
        return out;
    }

    // Uniform scale moves every point along a single 1-D scale ray about the
    // anchor. Measure each candidate factor by the actual screen-pixel jump it
    // causes on the dragged lever (L-infinity norm = |f - 1| * maxLeverScreen).
    // Using one constant lever across both axes makes capture radii symmetric
    // in scale space, prevents a short axis from teleporting the long axis
    // past tolerance, and guarantees strict monotonicity across grid lines.
    const qreal pxPerDocX = std::max<qreal>(1e-4, context.screenPixelsPerDocumentX);
    const qreal pxPerDocY = std::max<qreal>(1e-4, context.screenPixelsPerDocumentY);
    const qreal tolerance = std::clamp(context.snapSettings.toleranceScreenPx,
                                       SnapSettings::kMinToleranceScreenPx,
                                       SnapSettings::kMaxToleranceScreenPx);

    qreal maxLeverScreen = 0.0;
    if (request.axisAligned) {
        maxLeverScreen = std::max(std::abs(dxHandle) * pxPerDocX,
                                  std::abs(dyHandle) * pxPerDocY);
    } else {
        const qreal maxDx = std::max(std::abs(bounds.left() - request.anchorDoc.x()),
                                     std::abs(bounds.right() - request.anchorDoc.x()));
        const qreal maxDy = std::max(std::abs(bounds.top() - request.anchorDoc.y()),
                                     std::abs(bounds.bottom() - request.anchorDoc.y()));
        maxLeverScreen = std::max(maxDx * pxPerDocX, maxDy * pxPerDocY);
    }
    if (maxLeverScreen < 1e-6)
        return out;

    auto validateUniform = [&](AxisCandidateFactor& cand) {
        if (!cand.valid)
            return;
        cand.rayScreenJump = std::abs(cand.factor - 1.0) * maxLeverScreen;
        if (cand.rayScreenJump > tolerance + 1e-6)
            cand.valid = false;
    };
    validateUniform(xCand);
    validateUniform(yCand);
    if (!xCand.valid && !yCand.valid)
        return out;

    bool useX = false;
    if (xCand.valid && yCand.valid) {
        const int rankX = rank(xCand.indicator.reference);
        const int rankY = rank(yCand.indicator.reference);
        if (rankX != rankY)
            useX = rankX < rankY;
        else
            useX = xCand.rayScreenJump <= yCand.rayScreenJump + 1e-9;
    } else {
        useX = xCand.valid;
    }

    const qreal chosen = useX ? xCand.factor : yCand.factor;
    out.snapped = true;
    out.scaleX = chosen;
    out.scaleY = chosen;

    const bool bothAligned = xCand.valid && yCand.valid
        && std::abs(xCand.factor - yCand.factor) * maxLeverScreen <= 0.5;
    if (bothAligned) {
        out.indicators.push_back(xCand.indicator);
        out.indicators.push_back(yCand.indicator);
    } else {
        SnapIndicator winner = useX ? xCand.indicator : yCand.indicator;
        winner.hasPoint = false;
        out.indicators.push_back(winner);
    }
    return out;
}
