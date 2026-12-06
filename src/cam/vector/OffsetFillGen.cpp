#include "OffsetFillGen.hpp"

#include "geometry/Offset.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace cam {

namespace {

geometry::Path closedSubpaths(const geometry::Path& source)
{
    geometry::Path result;
    const auto& commands = source.commands();
    for (const geometry::Path::SubpathRange& range : source.subpaths()) {
        if (!range.closed)
            continue;
        for (std::size_t i = range.begin; i < range.end; ++i) {
            const geometry::PathElement& command = commands[i];
            switch (command.type) {
                case geometry::PathElementType::MoveTo:
                    result.moveTo(command.point);
                    break;
                case geometry::PathElementType::LineTo:
                    result.lineTo(command.point);
                    break;
                case geometry::PathElementType::QuadTo:
                    result.quadTo(command.control1, command.point);
                    break;
                case geometry::PathElementType::CubicTo:
                    result.cubicTo(command.control1, command.control2, command.point);
                    break;
                case geometry::PathElementType::ClosePath:
                    result.close();
                    break;
            }
        }
    }
    return result;
}

bool sameBounds(const geometry::RectUm& a, const geometry::RectUm& b)
{
    return a.left == b.left && a.top == b.top
        && a.right == b.right && a.bottom == b.bottom;
}

} // namespace

std::vector<geometry::Path> generateOffsetFill(const geometry::Path& path,
                                               units::Micron pitchUm)
{
    std::vector<geometry::Path> contours;
    if (pitchUm <= 0)
        return contours;

    geometry::Path current = closedSubpaths(path);
    if (current.isEmpty())
        return contours;

    const geometry::RectUm initialBounds = current.bounds();
    if (initialBounds.isEmpty())
        return contours;

    // Each inward step removes `pitchUm` from both opposing sides. The bound
    // keeps malformed geometry from looping forever; normal shapes stop sooner
    // when Clipper2 reports that the next contour has collapsed.
    const units::Micron largestExtent = std::max(initialBounds.width(), initialBounds.height());
    const std::size_t maxSteps = static_cast<std::size_t>(largestExtent / (2 * pitchUm)) + 2;

    for (std::size_t step = 0; step < maxSteps && !current.isEmpty(); ++step) {
        contours.push_back(current);
        geometry::Path next = geometry::offsetPath(
            current, pitchUm, geometry::OffsetDirection::Inward);
        if (next.isEmpty() || sameBounds(next.bounds(), current.bounds()))
            break;
        current = std::move(next);
    }
    return contours;
}

} // namespace cam
