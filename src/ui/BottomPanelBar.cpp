#include "BottomPanelBar.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QAbstractButton>
#include <QEnterEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QPainter>
#include <QPaintEvent>

#include <algorithm>

namespace {

enum class TabIcon {
    OperationFlow,
    Machine,
    Console
};

enum class TabAccessory {
    None,
    Count,
    Connection,
    ErrorCount
};

} // namespace

class BottomPanelTabButton final : public QAbstractButton {
public:
    BottomPanelTabButton(BottomPanelType panel, const QString& text, TabIcon icon,
                         TabAccessory accessory, QWidget* parent)
        : QAbstractButton(parent)
        , m_panel(panel)
        , m_icon(icon)
        , m_accessory(accessory)
    {
        setText(text);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setFixedHeight(50);
        setAccessibleName(text);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    BottomPanelType panel() const { return m_panel; }

    void setCount(int count)
    {
        count = std::max(0, count);
        if (m_count == count)
            return;
        m_count = count;
        updateGeometry();
        update();
    }

    void setConnected(bool connected)
    {
        if (m_connected == connected)
            return;
        m_connected = connected;
        update();
    }

    QSize sizeHint() const override
    {
        const QFontMetrics metrics(font());
        int width = 36 + 16 + 8 + metrics.horizontalAdvance(text());
        if (m_accessory == TabAccessory::Count
            || (m_accessory == TabAccessory::ErrorCount && m_count > 0)) {
            const int badgeWidth = std::max(18, metrics.horizontalAdvance(QString::number(m_count)) + 10);
            width += 8 + badgeWidth;
        } else if (m_accessory == TabAccessory::Connection) {
            width += 8 + 7;
        }
        return QSize(width, 50);
    }

protected:
    void enterEvent(QEnterEvent* event) override
    {
        QAbstractButton::enterEvent(event);
        update();
    }

    void leaveEvent(QEvent* event) override
    {
        QAbstractButton::leaveEvent(event);
        update();
    }

    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        QColor background = Qt::transparent;
        if (isChecked())
            background = theme->colorOperationCardSurface;
        else if (underMouse() || isDown())
            background = theme->colorSurfacePressed;
        painter.fillRect(rect(), background);

        if (isChecked())
            painter.fillRect(QRect(0, 0, width(), 2), theme->colorOperationAccent);

        painter.setPen(QPen(theme->colorBorder, theme->borderThinWidth));
        painter.drawLine(width() - 1, 0, width() - 1, height() - 1);

        QFont tabFont(theme->fontFamily);
        tabFont.setPixelSize(theme->fontSizeMD);
        tabFont.setWeight(QFont::Medium);
        painter.setFont(tabFont);

        const QColor foreground = isEnabled()
            ? (isChecked() ? theme->colorTextBright : theme->colorTextSecondary)
            : theme->colorTextDisabled;

        int x = 18;
        const QRectF iconRect(x, (height() - 16) / 2.0, 16, 16);
        drawIcon(painter, iconRect, foreground);
        x += 24;

        const QFontMetrics metrics(tabFont);
        const int textWidth = metrics.horizontalAdvance(text());
        painter.setPen(foreground);
        painter.drawText(QRect(x, 0, textWidth, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
        x += textWidth;

        if (m_accessory == TabAccessory::Count
            || (m_accessory == TabAccessory::ErrorCount && m_count > 0)) {
            x += 8;
            const QString countText = QString::number(m_count);
            const int badgeWidth = std::max(18, metrics.horizontalAdvance(countText) + 10);
            const QRectF badgeRect(x, (height() - 18) / 2.0, badgeWidth, 18);
            painter.setPen(Qt::NoPen);
            painter.setBrush(m_accessory == TabAccessory::ErrorCount
                                 ? theme->colorDanger.darker(200)
                                 : theme->colorOperationBadgeSurface);
            painter.drawRoundedRect(badgeRect, 9, 9);

            QFont badgeFont(tabFont);
            badgeFont.setPixelSize(theme->fontSizeXS);
            badgeFont.setWeight(QFont::DemiBold);
            painter.setFont(badgeFont);
            painter.setPen(m_accessory == TabAccessory::ErrorCount
                               ? theme->colorDangerHover : theme->colorTextPrimary);
            painter.drawText(badgeRect, Qt::AlignCenter, countText);
        } else if (m_accessory == TabAccessory::Connection) {
            x += 8;
            painter.setPen(Qt::NoPen);
            painter.setBrush(m_connected ? theme->colorSuccess : theme->colorTextDisabled);
            painter.drawEllipse(QRectF(x, (height() - 7) / 2.0, 7, 7));
        }

        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(theme->colorBorderFocus, theme->borderThinWidth));
            painter.drawRect(rect().adjusted(1, 2, -2, -2));
        }
    }

private:
    void drawIcon(QPainter& painter, const QRectF& rect, const QColor& color)
    {
        painter.save();
        painter.translate(rect.topLeft());
        QPen pen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);

        if (m_icon == TabIcon::OperationFlow) {
            QPolygonF upper;
            upper << QPointF(8, 2) << QPointF(14, 5) << QPointF(8, 8) << QPointF(2, 5);
            painter.drawPolygon(upper);
            painter.drawPolyline(QPolygonF{QPointF(2, 8), QPointF(8, 11), QPointF(14, 8)});
            painter.drawPolyline(QPolygonF{QPointF(2, 11), QPointF(8, 14), QPointF(14, 11)});
        } else if (m_icon == TabIcon::Machine) {
            painter.drawLine(QPointF(1.5, 3.5), QPointF(14.5, 3.5));
            painter.drawLine(QPointF(3.5, 3.5), QPointF(3.5, 13.5));
            painter.drawLine(QPointF(12.5, 3.5), QPointF(12.5, 13.5));
            painter.drawRoundedRect(QRectF(6, 2.5, 4, 4), 0.5, 0.5);
            painter.drawLine(QPointF(8, 6.5), QPointF(8, 9.5));
        } else {
            painter.drawRoundedRect(QRectF(1.5, 2.5, 13, 11), 1.5, 1.5);
            painter.drawPolyline(QPolygonF{QPointF(4.5, 6), QPointF(6.5, 8), QPointF(4.5, 10)});
            painter.drawLine(QPointF(8, 10), QPointF(11.5, 10));
        }
        painter.restore();
    }

    BottomPanelType m_panel;
    TabIcon m_icon;
    TabAccessory m_accessory;
    int m_count = 0;
    bool m_connected = false;
};

BottomPanelBar::BottomPanelBar(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("bottomPanelBar"));
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedHeight(50);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_operationFlowTab = new BottomPanelTabButton(
        BottomPanelType::OperationFlow, tr("Operation Flow"), TabIcon::OperationFlow,
        TabAccessory::Count, this);
    m_machineTab = new BottomPanelTabButton(
        BottomPanelType::Machine, tr("Machine"), TabIcon::Machine,
        TabAccessory::Connection, this);
    m_consoleTab = new BottomPanelTabButton(
        BottomPanelType::Console, tr("Console"), TabIcon::Console,
        TabAccessory::ErrorCount, this);

    layout->addWidget(m_operationFlowTab);
    layout->addWidget(m_machineTab);
    layout->addWidget(m_consoleTab);
    layout->addStretch();

    for (BottomPanelTabButton* tab : {m_operationFlowTab,
                                      m_machineTab, m_consoleTab}) {
        connect(tab, &QAbstractButton::clicked, this, [this, tab]() {
            emit panelRequested(tab->panel());
        });
    }

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &BottomPanelBar::applyTheme);
    applyTheme();
}

void BottomPanelBar::setActivePanel(BottomPanelType panel)
{
    m_activePanel = panel;
    m_operationFlowTab->setChecked(panel == BottomPanelType::OperationFlow);
    m_machineTab->setChecked(panel == BottomPanelType::Machine);
    m_consoleTab->setChecked(panel == BottomPanelType::Console);
}

void BottomPanelBar::setOperationCount(int count)
{
    m_operationFlowTab->setCount(count);
}

void BottomPanelBar::setMachineConnected(bool connected)
{
    m_machineTab->setConnected(connected);
}

void BottomPanelBar::setConsoleErrorCount(int count)
{
    m_consoleTab->setCount(count);
}

void BottomPanelBar::paintEvent(QPaintEvent*)
{
    const Theme* theme = ThemeManager::instance()->current();
    QPainter painter(this);
    painter.fillRect(rect(), theme->colorSurface);
    painter.fillRect(QRect(0, 0, width(), theme->borderThinWidth), theme->colorBorder);
}

void BottomPanelBar::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    QFont tabFont(theme->fontFamily);
    tabFont.setPixelSize(theme->fontSizeMD);
    tabFont.setWeight(QFont::Medium);
    setFont(tabFont);
    for (BottomPanelTabButton* tab : {m_operationFlowTab,
                                      m_machineTab, m_consoleTab}) {
        tab->setFont(tabFont);
        tab->updateGeometry();
        tab->update();
    }
    update();
}
