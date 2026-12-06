#include "OperationColorCheckBox.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kItemWidth = 72;
constexpr int kIndicatorSize = 18;
constexpr int kTopPadding = 6;
constexpr int kIndicatorLabelGap = 6;
constexpr int kBottomPadding = 6;
constexpr int kLabelHorizontalPadding = 2;

qreal linearChannel(qreal value)
{
    value /= 255.0;
    return value <= 0.04045
        ? value / 12.92
        : std::pow((value + 0.055) / 1.055, 2.4);
}

} // namespace

OperationColorCheckBox::OperationColorCheckBox(QWidget* parent)
    : QAbstractButton(parent)
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover, true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setMaximumWidth(kItemWidth);

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, [this]() {
        updateGeometry();
        update();
    });
}

void OperationColorCheckBox::setOperationColor(const QColor& color)
{
    if (m_operationColor == color)
        return;
    m_operationColor = color;
    update();
}

void OperationColorCheckBox::setOperationOutputEnabled(bool enabled)
{
    if (m_operationOutputEnabled == enabled)
        return;
    m_operationOutputEnabled = enabled;
    update();
}

void OperationColorCheckBox::setPartiallyChecked(bool partial)
{
    if (m_partiallyChecked == partial)
        return;
    m_partiallyChecked = partial;
    update();
}

QSize OperationColorCheckBox::sizeHint() const
{
    const QFontMetrics metrics(labelFont());
    const int textWidth = kItemWidth - (kLabelHorizontalPadding * 2);
    const QRect measured = metrics.boundingRect(
        QRect(0, 0, textWidth, 1000),
        Qt::AlignHCenter | Qt::AlignTop | Qt::TextWrapAnywhere,
        text());
    const int labelHeight = text().isEmpty() ? 0 : std::max(metrics.height(), measured.height());
    return QSize(kItemWidth,
                 kTopPadding + kIndicatorSize + kIndicatorLabelGap
                     + labelHeight + kBottomPadding);
}

QSize OperationColorCheckBox::minimumSizeHint() const
{
    return QSize(48, sizeHint().height());
}

void OperationColorCheckBox::paintEvent(QPaintEvent*)
{
    const Theme* theme = ThemeManager::instance()->current();
    const QColor operationColor = resolvedOperationColor();

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (!m_operationOutputEnabled)
        painter.setOpacity(0.55);

    if (underMouse() || isDown()) {
        QColor hover = isDown() ? theme->colorSurfacePressed
                                : theme->colorOperationCardSurface;
        painter.setPen(Qt::NoPen);
        painter.setBrush(hover);
        painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1),
                                theme->radiusMD, theme->radiusMD);
    }

    const QRect indicator((width() - kIndicatorSize) / 2,
                          kTopPadding, kIndicatorSize, kIndicatorSize);

    if (hasFocus()) {
        painter.setPen(QPen(theme->colorBorderFocus, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(indicator).adjusted(-2.0, -2.0, 2.0, 2.0),
                                theme->radiusMD + 1, theme->radiusMD + 1);
    }

    const bool filled = isChecked() || m_partiallyChecked;
    painter.setPen(QPen(operationColor, 2.0));
    if (filled)
        painter.setBrush(operationColor);
    else
        painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(QRectF(indicator).adjusted(1.0, 1.0, -1.0, -1.0),
                            theme->radiusMD, theme->radiusMD);

    if (isChecked()) {
        painter.setPen(QPen(checkMarkColor(operationColor), 1.8,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        QPainterPath mark;
        mark.moveTo(indicator.left() + 4.0, indicator.top() + 9.2);
        mark.lineTo(indicator.left() + 7.2, indicator.top() + 12.2);
        mark.lineTo(indicator.left() + 14.0, indicator.top() + 5.2);
        painter.drawPath(mark);
    } else if (m_partiallyChecked) {
        painter.setPen(QPen(checkMarkColor(operationColor), 1.8,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const qreal cy = indicator.top() + indicator.height() * 0.5;
        painter.drawLine(QPointF(indicator.left() + 4.5, cy),
                         QPointF(indicator.right() - 3.5, cy));
    }

    QFont font = labelFont();
    font.setWeight(filled ? QFont::DemiBold : QFont::Normal);
    painter.setFont(font);
    painter.setPen(filled ? theme->colorTextPrimary
                          : theme->colorTextSecondary);
    painter.drawText(labelRect(),
                     Qt::AlignHCenter | Qt::AlignTop | Qt::TextWrapAnywhere,
                     text());
}

QColor OperationColorCheckBox::resolvedOperationColor() const
{
    if (m_operationColor.isValid())
        return m_operationColor;
    return ThemeManager::instance()->current()->colorAccent;
}

QColor OperationColorCheckBox::checkMarkColor(const QColor& operationColor) const
{
    const qreal luminance =
        0.2126 * linearChannel(operationColor.red())
        + 0.7152 * linearChannel(operationColor.green())
        + 0.0722 * linearChannel(operationColor.blue());
    const Theme* theme = ThemeManager::instance()->current();
    return luminance > 0.48 ? theme->colorTextInverted
                            : theme->colorTextBright;
}

QFont OperationColorCheckBox::labelFont() const
{
    QFont result = font();
    const Theme* theme = ThemeManager::instance()->current();
    result.setFamily(theme->fontFamily);
    result.setPixelSize(theme->fontSizeXS);
    return result;
}

QRect OperationColorCheckBox::labelRect() const
{
    const int top = kTopPadding + kIndicatorSize + kIndicatorLabelGap;
    return rect().adjusted(kLabelHorizontalPadding, top,
                           -kLabelHorizontalPadding, -kBottomPadding);
}
