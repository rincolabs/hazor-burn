#include "Path.hpp"

namespace geometry {

void Path::moveTo(PointUm p) { m_commands.push_back({PathElementType::MoveTo, p, {}, {}}); }
void Path::lineTo(PointUm p) { m_commands.push_back({PathElementType::LineTo, p, {}, {}}); }

void Path::quadTo(PointUm control, PointUm end)
{
    m_commands.push_back({PathElementType::QuadTo, end, control, {}});
}

void Path::cubicTo(PointUm control1, PointUm control2, PointUm end)
{
    m_commands.push_back({PathElementType::CubicTo, end, control1, control2});
}

void Path::close() { m_commands.push_back({PathElementType::ClosePath, {}, {}, {}}); }

std::vector<Path::SubpathRange> Path::subpaths() const
{
    std::vector<SubpathRange> result;
    std::size_t start = 0;
    bool closed = false;
    for (std::size_t i = 0; i < m_commands.size(); ++i) {
        if (m_commands[i].type == PathElementType::MoveTo && i != start) {
            result.push_back({start, i, closed});
            start = i;
            closed = false;
        }
        if (m_commands[i].type == PathElementType::ClosePath)
            closed = true;
    }
    if (start < m_commands.size())
        result.push_back({start, m_commands.size(), closed});
    return result;
}

RectUm Path::bounds() const
{
    RectUm r;
    auto accumulate = [&r](PointUm p) { r = r.united(RectUm{p.x, p.y, p.x, p.y}); };
    for (const auto& cmd : m_commands) {
        switch (cmd.type) {
            case PathElementType::MoveTo:
            case PathElementType::LineTo:
                accumulate(cmd.point);
                break;
            case PathElementType::QuadTo:
                accumulate(cmd.control1);
                accumulate(cmd.point);
                break;
            case PathElementType::CubicTo:
                accumulate(cmd.control1);
                accumulate(cmd.control2);
                accumulate(cmd.point);
                break;
            case PathElementType::ClosePath:
                break;
        }
    }
    return r;
}

} // namespace geometry
