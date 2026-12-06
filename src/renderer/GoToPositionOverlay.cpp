#include "GoToPositionOverlay.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QFontMetricsF>
#include <QPainter>

#include <algorithm>

namespace {

constexpr qreal kRingRadius = 7.0;
// Where the ticks start and end, measured from the centre: they sit OUTSIDE
// the ring so the gap between them and it is what makes the mark read as a
// crosshair rather than a bullseye.
constexpr qreal kTickInner = 9.5;
constexpr qreal kTickOuter = 15.0;
constexpr qreal kSentDotRadius = 2.2;
constexpr qreal kReadoutOffset = 16.0;
constexpr qreal kReadoutPadding = 6.0;

// Every overlay in this canvas pairs its stroke with a dark halo underneath:
// the document behind it can be any colour, and a single-colour hairline
// disappears over half of them.
QPen haloPen(qreal width)
{
    QPen pen(QColor(0, 0, 0, 190), width);
    pen.setCosmetic(true);
    return pen;
}

} // namespace

GoToPositionOverlay::GoToPositionOverlay(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);
    hide();
}

void GoToPositionOverlay::setData(const GoToPositionDrawData& data)
{
    m_data = data;
    if (!m_data.hasAim && !m_data.hasSent) {
        clear();
        return;
    }
    show();
    raise();
    update();
}

void GoToPositionOverlay::clear()
{
    m_data = GoToPositionDrawData{};
    hide();
    update();
}

void GoToPositionOverlay::paintEvent(QPaintEvent*)
{
    if (!m_data.hasAim && !m_data.hasSent)
        return;

    const Theme* theme = ThemeManager::instance()->current();
    const QColor live = theme ? theme->colorAccent : QColor(80, 145, 255);
    const QColor refused = theme ? theme->colorWarning : QColor(235, 170, 60);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    // The sent marker first, so an aim reticle parked on top of it stays
    // readable rather than being half-covered by its own history.
    if (m_data.hasSent)
        drawReticle(painter, m_data.sent, live, /*sent*/true);
    if (m_data.hasAim)
        drawReticle(painter, m_data.aim, m_data.blocked ? refused : live, /*sent*/false);
    drawReadout(painter);
}

void GoToPositionOverlay::drawReticle(QPainter& painter, QPointF at,
                                      const QColor& colour, bool sent) const
{
    const QPointF ticks[4][2] = {
        {{at.x() - kTickOuter, at.y()}, {at.x() - kTickInner, at.y()}},
        {{at.x() + kTickInner, at.y()}, {at.x() + kTickOuter, at.y()}},
        {{at.x(), at.y() - kTickOuter}, {at.x(), at.y() - kTickInner}},
        {{at.x(), at.y() + kTickInner}, {at.x(), at.y() + kTickOuter}},
    };

    QPen stroke(colour, 1.8);
    stroke.setCosmetic(true);

    painter.setBrush(Qt::NoBrush);
    painter.setPen(haloPen(4.0));
    painter.drawEllipse(at, kRingRadius, kRingRadius);
    painter.setPen(stroke);
    painter.drawEllipse(at, kRingRadius, kRingRadius);

    if (!sent)
        return;

    painter.setPen(haloPen(4.0));
    for (const auto& tick : ticks)
        painter.drawLine(tick[0], tick[1]);
    painter.setPen(stroke);
    for (const auto& tick : ticks)
        painter.drawLine(tick[0], tick[1]);

    painter.setPen(haloPen(2.0));
    painter.setBrush(colour);
    painter.drawEllipse(at, kSentDotRadius, kSentDotRadius);
    painter.setBrush(Qt::NoBrush);
}

void GoToPositionOverlay::drawReadout(QPainter& painter) const
{
    if (!m_data.hasAim || m_data.infoLines.isEmpty())
        return;

    const Theme* theme = ThemeManager::instance()->current();
    const QColor surface = theme ? theme->colorSurface : QColor(30, 30, 30);
    const QColor border = theme ? theme->colorBorder : QColor(70, 70, 70);
    const QColor primary = theme ? theme->colorTextPrimary : QColor(235, 235, 235);
    const QColor secondary = m_data.blocked
        ? (theme ? theme->colorWarning : QColor(235, 170, 60))
        : (theme ? theme->colorTextSecondary : QColor(170, 170, 170));

    QFont font = painter.font();
    font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1.0));
    painter.setFont(font);
    const QFontMetricsF metrics(font);

    qreal widest = 0.0;
    for (const QString& line : m_data.infoLines)
        widest = std::max(widest, metrics.horizontalAdvance(line));
    const qreal lineHeight = metrics.height();

    QRectF box(m_data.aim + QPointF(kReadoutOffset, kReadoutOffset),
               QSizeF(widest + kReadoutPadding * 2.0,
                      lineHeight * m_data.infoLines.size() + kReadoutPadding * 2.0));

    // Fold the box back over the cursor at the viewport edge: the corners of
    // the bed are exactly where an operator aims this tool, and that is where
    // a read-out hanging off the bottom-right would be clipped away.
    if (box.right() > width())
        box.moveLeft(m_data.aim.x() - kReadoutOffset - box.width());
    if (box.bottom() > height())
        box.moveTop(m_data.aim.y() - kReadoutOffset - box.height());
    box.moveLeft(std::max<qreal>(0.0, box.left()));
    box.moveTop(std::max<qreal>(0.0, box.top()));

    QColor fill = surface;
    fill.setAlpha(232);
    painter.setPen(QPen(border, 1.0));
    painter.setBrush(fill);
    painter.drawRoundedRect(box, 4.0, 4.0);

    qreal y = box.top() + kReadoutPadding;
    for (int i = 0; i < m_data.infoLines.size(); ++i) {
        // First line is the target itself; anything after it is why the move
        // will not happen, or the caveat it happens under.
        painter.setPen(i == 0 ? primary : secondary);
        QFont lineFont = font;
        lineFont.setBold(i == 0);
        painter.setFont(lineFont);
        painter.drawText(QRectF(box.left() + kReadoutPadding, y,
                                box.width() - kReadoutPadding * 2.0, lineHeight),
                         Qt::AlignLeft | Qt::AlignVCenter, m_data.infoLines.at(i));
        y += lineHeight;
    }
    painter.setFont(font);
}
