#pragma once

#include "core/ShapeTypes.hpp"

#include <QPainterPath>

// The one conversion from the document's VectorPath to Qt's QPainterPath.
namespace vectorpath {

inline void appendTo(QPainterPath& out, const VectorPath& path)
{
    for (const PathCommand& command : path.commands) {
        switch (command.type) {
        case PathCommandType::MoveTo:    out.moveTo(command.p1); break;
        case PathCommandType::LineTo:    out.lineTo(command.p1); break;
        case PathCommandType::QuadTo:    out.quadTo(command.p1, command.p2); break;
        case PathCommandType::CubicTo:   out.cubicTo(command.p1, command.p2, command.p3); break;
        case PathCommandType::ClosePath: out.closeSubpath(); break;
        }
    }
}

inline QPainterPath toPainterPath(const VectorPath& path)
{
    QPainterPath out;
    out.setFillRule(path.fillRule);
    appendTo(out, path);
    return out;
}

} // namespace vectorpath
