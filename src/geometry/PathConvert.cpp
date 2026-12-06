#include "PathConvert.hpp"

namespace geometry {

namespace {

PointUm mapToWork(const QTransform& localToNdc, QPointF local,
                  QSize documentSizePx, double resolutionDpi)
{
    return ndcToWork(localToNdc.map(local), documentSizePx, resolutionDpi);
}

} // namespace

PointUm ndcToWork(QPointF ndc, QSize documentSizePx, double resolutionDpi)
{
    const double px = (ndc.x() + 1.0) * 0.5 * documentSizePx.width();
    const double py = (1.0 - ndc.y()) * 0.5 * documentSizePx.height();
    return PointUm{units::pxToUm(px, resolutionDpi), units::pxToUm(py, resolutionDpi)};
}

Path convertVectorPath(const VectorPath& path, const QTransform& localToNdc,
                       QSize documentSizePx, double resolutionDpi)
{
    Path result;
    auto toWork = [&](QPointF local) {
        return mapToWork(localToNdc, local, documentSizePx, resolutionDpi);
    };

    for (const auto& cmd : path.commands) {
        switch (cmd.type) {
            case PathCommandType::MoveTo:
                result.moveTo(toWork(cmd.p1));
                break;
            case PathCommandType::LineTo:
                result.lineTo(toWork(cmd.p1));
                break;
            case PathCommandType::QuadTo:
                result.quadTo(toWork(cmd.p1), toWork(cmd.p2));
                break;
            case PathCommandType::CubicTo:
                result.cubicTo(toWork(cmd.p1), toWork(cmd.p2), toWork(cmd.p3));
                break;
            case PathCommandType::ClosePath:
                result.close();
                break;
        }
    }
    return result;
}

} // namespace geometry
