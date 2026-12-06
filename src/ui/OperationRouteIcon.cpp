#include "OperationRouteIcon.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QPainter>
#include <QPen>
#include <QPolygonF>

OperationRouteIcon::OperationRouteIcon(QWidget* parent)
    : QWidget(parent)
{
    setFixedSize(16, 16);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAccessibleName(tr("Operations"));

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, [this]() { update(); });
}

void OperationRouteIcon::paintEvent(QPaintEvent*)
{
    const Theme* theme = ThemeManager::instance()->current();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(theme->colorTextSecondary, 1.4,
                        Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    QPolygonF upper;
    upper << QPointF(8, 2) << QPointF(14, 5) << QPointF(8, 8) << QPointF(2, 5);
    painter.drawPolygon(upper);
    painter.drawPolyline(QPolygonF{QPointF(2, 8), QPointF(8, 11), QPointF(14, 8)});
    painter.drawPolyline(QPolygonF{QPointF(2, 11), QPointF(8, 14), QPointF(14, 11)});
}
