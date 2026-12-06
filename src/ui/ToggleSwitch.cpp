#include "ToggleSwitch.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QPainter>

ToggleSwitch::ToggleSwitch(QWidget* parent)
    : QAbstractButton(parent)
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setFixedSize(sizeHint());

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, qOverload<>(&ToggleSwitch::update));
}

QSize ToggleSwitch::sizeHint() const
{
    return QSize(26, 14);
}

void ToggleSwitch::paintEvent(QPaintEvent*)
{
    const Theme* theme = ThemeManager::instance()->current();

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QColor track = theme->colorBorderLight;
    if (isChecked()) {
        track = isDown() ? theme->colorOperationAccentPressed
                         : (underMouse() ? theme->colorOperationAccentHover
                                         : theme->colorOperationAccent);
    }
    if (!isEnabled())
        track.setAlpha(110);
    painter.setPen(Qt::NoPen);
    painter.setBrush(track);
    painter.drawRoundedRect(rect(), 7.0, 7.0);

    QColor knob = theme->colorTextBright;
    if (!isEnabled())
        knob.setAlpha(150);
    painter.setBrush(knob);
    painter.drawEllipse(QRectF(isChecked() ? 14.0 : 2.0, 2.0, 10.0, 10.0));

    if (hasFocus()) {
        QPen focusPen(theme->colorBorderFocus, 1.0);
        painter.setPen(focusPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 7.0, 7.0);
    }
}
