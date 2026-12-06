#include "MeasureOverlay.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QFontMetricsF>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {

// Radius of the angle arc, screen px. Fixed rather than a fraction of the
// probe: the arc exists to be READ, and on a 2 mm measurement a proportional
// one would be invisible.
constexpr qreal kAngleArcRadius = 34.0;
constexpr qreal kCrossingRadius = 3.6;
constexpr qreal kKnotRadius = 5.5;
constexpr qreal kLabelPadding = 3.0;
constexpr qreal kInfoBoxOffset = 14.0;

// Every overlay in this canvas pairs its stroke with a dark halo underneath:
// the document behind it can be any colour, and a single-colour hairline
// disappears over half of them.
QPen haloPen(qreal width)
{
    QPen pen(QColor(0, 0, 0, 190), width);
    pen.setCosmetic(true);
    return pen;
}

QColor probeColor(const Theme* theme)
{
    return theme ? theme->colorAccent : QColor(80, 145, 255);
}

QColor crossingColor(const Theme* theme)
{
    // The crossings are the tool's actual findings, so they read in the
    // warning colour rather than the probe's: they must not be mistaken for
    // part of the line the user dragged.
    return theme ? theme->colorWarning : QColor(235, 170, 60);
}

} // namespace

MeasureOverlay::MeasureOverlay(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);
    hide();
}

void MeasureOverlay::setData(const MeasureDrawData& data)
{
    m_data = data;
    if (!m_data.hasProbe && m_data.infoLines.isEmpty()) {
        clear();
        return;
    }
    show();
    raise();
    update();
}

void MeasureOverlay::clear()
{
    m_data = MeasureDrawData{};
    hide();
    update();
}

void MeasureOverlay::paintEvent(QPaintEvent*)
{
    if (!m_data.hasProbe && m_data.infoLines.isEmpty())
        return;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    if (m_data.hasProbe) {
        drawDeltas(painter);
        drawAngle(painter);
        drawProbe(painter);
        drawCrossings(painter);
        drawLabels(painter);
    }
    drawInfoBox(painter);
}

void MeasureOverlay::drawProbe(QPainter& painter) const
{
    const Theme* theme = ThemeManager::instance()->current();

    painter.setPen(haloPen(4.0));
    painter.drawLine(m_data.start, m_data.end);
    QPen line(probeColor(theme), 1.8);
    line.setCosmetic(true);
    painter.setPen(line);
    painter.drawLine(m_data.start, m_data.end);

    if (!m_data.showKnots)
        return;

    const QColor fill = theme ? theme->colorSurface : QColor(30, 30, 30);
    for (const QPointF& end : {m_data.start, m_data.end}) {
        painter.setPen(QPen(QColor(0, 0, 0, 210), 2.0));
        painter.setBrush(fill);
        painter.drawEllipse(end, kKnotRadius, kKnotRadius);
        painter.setPen(QPen(probeColor(theme), 1.6));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(end, kKnotRadius, kKnotRadius);
    }
}

void MeasureOverlay::drawCrossings(QPainter& painter) const
{
    if (m_data.crossings.empty())
        return;

    const Theme* theme = ThemeManager::instance()->current();
    const QColor colour = crossingColor(theme);

    for (const QPointF& point : m_data.crossings) {
        // A diamond, not a dot: it stays distinguishable from the round
        // endpoint knots at any zoom, which matters because the two sit on
        // the same line and mean different things.
        QPainterPath diamond;
        diamond.moveTo(point.x(), point.y() - kCrossingRadius);
        diamond.lineTo(point.x() + kCrossingRadius, point.y());
        diamond.lineTo(point.x(), point.y() + kCrossingRadius);
        diamond.lineTo(point.x() - kCrossingRadius, point.y());
        diamond.closeSubpath();

        painter.setPen(QPen(QColor(0, 0, 0, 200), 2.2));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(diamond);
        painter.setPen(Qt::NoPen);
        painter.setBrush(colour);
        painter.drawPath(diamond);
    }
}

void MeasureOverlay::drawDeltas(QPainter& painter) const
{
    if (!m_data.hasDeltas)
        return;

    const Theme* theme = ThemeManager::instance()->current();
    QColor colour = theme ? theme->colorTextSecondary : QColor(170, 170, 170);
    colour.setAlpha(190);

    QPen pen(colour, 1.0, Qt::DashLine);
    pen.setCosmetic(true);
    painter.setPen(haloPen(3.0));
    painter.drawLine(m_data.start, m_data.deltaCorner);
    painter.drawLine(m_data.deltaCorner, m_data.end);
    painter.setPen(pen);
    painter.drawLine(m_data.start, m_data.deltaCorner);
    painter.drawLine(m_data.deltaCorner, m_data.end);
}

void MeasureOverlay::drawAngle(QPainter& painter) const
{
    if (!m_data.hasAngle)
        return;
    // A probe shorter than the arc would be swallowed by its own annotation.
    if (QLineF(m_data.start, m_data.end).length() < kAngleArcRadius * 1.2)
        return;

    const Theme* theme = ThemeManager::instance()->current();
    QColor colour = theme ? theme->colorTextSecondary : QColor(170, 170, 170);
    colour.setAlpha(200);

    const QRectF box(m_data.start.x() - kAngleArcRadius,
                     m_data.start.y() - kAngleArcRadius,
                     kAngleArcRadius * 2.0, kAngleArcRadius * 2.0);

    QPen pen(colour, 1.2);
    pen.setCosmetic(true);
    painter.setPen(haloPen(3.0));
    painter.setBrush(Qt::NoBrush);
    // Qt measures arc spans counter-clockwise in 1/16th degrees, which is the
    // same sense MeasureProbe reports the angle in — both are "as drawn",
    // with Y already flipped out of the document's downward axis.
    painter.drawArc(box, 0, static_cast<int>(std::lround(m_data.angleDeg * 16.0)));
    painter.setPen(pen);
    painter.drawArc(box, 0, static_cast<int>(std::lround(m_data.angleDeg * 16.0)));

    // The baseline the angle is measured FROM, or the arc reads as a stray
    // curl of geometry.
    QPen baseline(colour, 1.0, Qt::DotLine);
    baseline.setCosmetic(true);
    painter.setPen(baseline);
    painter.drawLine(m_data.start,
                     m_data.start + QPointF(kAngleArcRadius, 0.0));
}

void MeasureOverlay::drawLabels(QPainter& painter) const
{
    if (m_data.labels.empty())
        return;

    const Theme* theme = ThemeManager::instance()->current();
    const QColor surface = theme ? theme->colorSurface : QColor(30, 30, 30);
    const QColor border = theme ? theme->colorBorder : QColor(70, 70, 70);
    const QColor text = theme ? theme->colorTextPrimary : QColor(235, 235, 235);
    const QColor accent = probeColor(theme);

    QFont font = painter.font();
    font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1.0));
    painter.setFont(font);

    for (const MeasureDrawData::Label& label : m_data.labels) {
        if (label.text.isEmpty())
            continue;

        // Rotating with the probe keeps the text parallel to what it
        // measures, but upside-down text is unreadable, so anything past the
        // vertical is flipped back the long way round.
        double angle = label.angleDeg;
        while (angle <= -180.0) angle += 360.0;
        while (angle > 180.0) angle -= 360.0;
        if (angle > 90.0 || angle < -90.0)
            angle += 180.0;

        // Sized with the font it will actually be DRAWN in: an emphasis label
        // is bold, and measuring it with the regular metrics left the text
        // pushing out of its own backing pill.
        QFont drawFont = font;
        drawFont.setBold(label.emphasis);
        const QFontMetricsF drawMetrics(drawFont);
        const QRectF bounds = drawMetrics.boundingRect(label.text);
        const QRectF pill(-bounds.width() * 0.5 - kLabelPadding * 2.0,
                          -bounds.height() * 0.5 - kLabelPadding,
                          bounds.width() + kLabelPadding * 4.0,
                          bounds.height() + kLabelPadding * 2.0);

        painter.save();
        painter.translate(label.anchor);
        // Qt rotates clockwise for a positive angle; the measured angle is
        // counter-clockwise, hence the negation.
        painter.rotate(-angle);

        QColor fill = surface;
        fill.setAlpha(225);
        painter.setPen(QPen(label.emphasis ? accent : border, 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(pill, 3.0, 3.0);

        painter.setFont(drawFont);
        painter.setPen(text);
        painter.drawText(pill, Qt::AlignCenter, label.text);
        painter.setFont(font);
        painter.restore();
    }
}

void MeasureOverlay::drawInfoBox(QPainter& painter) const
{
    if (m_data.infoLines.isEmpty())
        return;

    const Theme* theme = ThemeManager::instance()->current();
    const QColor surface = theme ? theme->colorSurface : QColor(30, 30, 30);
    const QColor border = theme ? theme->colorBorder : QColor(70, 70, 70);
    const QColor text = theme ? theme->colorTextPrimary : QColor(235, 235, 235);
    const QColor secondary = theme ? theme->colorTextSecondary : QColor(170, 170, 170);

    QFont font = painter.font();
    font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1.0));
    painter.setFont(font);
    const QFontMetricsF metrics(font);

    qreal widest = 0.0;
    for (const QString& line : m_data.infoLines)
        widest = std::max(widest, metrics.horizontalAdvance(line));
    const qreal lineHeight = metrics.height();
    const qreal padding = 6.0;

    QRectF box(m_data.infoAnchor + QPointF(kInfoBoxOffset, kInfoBoxOffset),
               QSizeF(widest + padding * 2.0,
                      lineHeight * m_data.infoLines.size() + padding * 2.0));

    // Flip the box back over the cursor rather than let it run off screen —
    // a read-out clipped by the viewport edge is exactly when the user is
    // measuring something at the edge of the sheet.
    if (box.right() > width())
        box.moveLeft(m_data.infoAnchor.x() - kInfoBoxOffset - box.width());
    if (box.bottom() > height())
        box.moveTop(m_data.infoAnchor.y() - kInfoBoxOffset - box.height());
    box.moveLeft(std::max<qreal>(0.0, box.left()));
    box.moveTop(std::max<qreal>(0.0, box.top()));

    QColor fill = surface;
    fill.setAlpha(232);
    painter.setPen(QPen(border, 1.0));
    painter.setBrush(fill);
    painter.drawRoundedRect(box, 4.0, 4.0);

    qreal y = box.top() + padding;
    for (int i = 0; i < m_data.infoLines.size(); ++i) {
        // First line is the object's name; the rest are its measurements.
        painter.setPen(i == 0 ? text : secondary);
        QFont lineFont = font;
        lineFont.setBold(i == 0);
        painter.setFont(lineFont);
        painter.drawText(QRectF(box.left() + padding, y, box.width() - padding * 2.0,
                                lineHeight),
                         Qt::AlignLeft | Qt::AlignVCenter, m_data.infoLines.at(i));
        y += lineHeight;
    }
    painter.setFont(font);
}
