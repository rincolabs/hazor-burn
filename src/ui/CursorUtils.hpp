#pragma once

#include "transform/HandleGlyphs.hpp"

#include <QCursor>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>

#include <cmath>

namespace cursorutils {

inline QCursor moveCursor()
{
    static const QCursor cursor = [] {
        const QPixmap pixmap(QStringLiteral(":/icons/cursor-move.png"));
        return pixmap.isNull() ? QCursor(Qt::ArrowCursor)
                               : QCursor(pixmap, 0, 0);
    }();
    return cursor;
}

// The selection-frame glyphs doubling as mouse cursors: whatever is under the
// pointer is also what the pointer becomes. Painted from handleglyphs rather
// than shipped as artwork, so the cursor cannot drift from the handle it
// belongs to.
inline QCursor glyphCursor(handleglyphs::Kind kind, double angleRad)
{
    constexpr int kBox = 32;
    const double size = 26.0;

    QPixmap pixmap(kBox, kBox);
    pixmap.fill(Qt::transparent);
    {
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.translate(kBox / 2.0, kBox / 2.0);

        const handleglyphs::Glyph glyph = handleglyphs::build(kind, size, angleRad);
        QPainterPath fill;
        fill.setFillRule(Qt::WindingFill);
        for (std::size_t i = 0; i + 2 < glyph.fill.size(); i += 3) {
            QPolygonF triangle;
            triangle << glyph.fill[i] << glyph.fill[i + 1] << glyph.fill[i + 2];
            fill.addPolygon(triangle);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::white);
        painter.drawPath(fill);
        painter.setPen(QPen(QColor(0, 0, 0, 220), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolygon(glyph.outline);
    }
    return QCursor(pixmap, kBox / 2, kBox / 2);
}

inline QCursor rotateCursor()
{
    static const QCursor cursor =
        glyphCursor(handleglyphs::Kind::Rotate, 0.75 * M_PI);
    return cursor;
}

inline QCursor shearCursor(bool horizontal)
{
    static const QCursor horizontalCursor =
        glyphCursor(handleglyphs::Kind::Shear, 0.0);
    static const QCursor verticalCursor =
        glyphCursor(handleglyphs::Kind::Shear, M_PI_2);
    return horizontal ? horizontalCursor : verticalCursor;
}

} // namespace cursorutils
