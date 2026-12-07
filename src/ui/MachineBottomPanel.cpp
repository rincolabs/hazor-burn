#include "MachineBottomPanel.hpp"

#include "geometry/Units.hpp"
#include "machine/calibration/CalibrationHelpers.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppCheckBox.hpp"
#include "ui/AppComboBox.hpp"
#include "ui/ScrubbableValueInput.h"

#include <QAction>
#include <QButtonGroup>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIconEngine>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QLocale>
#include <QScrollArea>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>

namespace {

constexpr int kHeaderHeight = 42;
constexpr int kHeaderButtonHeight = 33;
constexpr int kInformationColumnWidth = 420;
constexpr int kSelectorHeight = 32;
constexpr int kConnectButtonWidth = 112;
constexpr int kReadoutHeight = 34;
constexpr int kJogButtonSize = 40;
constexpr int kJogButtonSpacing = 4;
constexpr int kJogZButtonHeight = 62;
constexpr int kFieldHeight = 26;
// The height at which the body does NOT need to scroll, i.e. what the taller
// of the two columns actually comes to. Deliberately not a round number and
// deliberately a named constant: it moved by one field row (kFieldHeight plus
// the 8 px the placement group spaces its rows by) when Job placement grew the
// Work offset row, and a panel that opens already scrolling hides the very
// control it was given -- which is exactly what happened to the Zero button
// the day it was added. Any new row here has to move this with it.
constexpr int kPreferredHeight = 386;
constexpr int kActionButtonHeight = 30;
// One dot of the nine-dot Job Origin picker, and the gap between dots.
constexpr int kOriginDotSize = 16;
constexpr int kOriginDotSpacing = 3;
// A focus check, not a cut: one percent for a third of a second, bounded by
// the controller's own dwell so the beam cannot be left on.
constexpr double kTestFirePowerPercent = 1.0;
constexpr int kTestFireDurationMs = 300;
// Held jog: slower than a key repeat on purpose -- each tick is a real move
// the machine has to execute, and a burst of them queues motion the operator
// has already stopped asking for.
constexpr int kContinuousJogDelayMs = 350;
constexpr int kContinuousJogIntervalMs = 140;
constexpr double kDefaultJogSpeedMmPerMin = 3000.0;
// The step distances the segmented control offers, in millimetres.
constexpr std::array<double, 4> kJogSteps{0.1, 1.0, 10.0, 50.0};
constexpr int kDefaultJogStepIndex = 2;

enum class Glyph {
    ArrowUp, ArrowDown, ArrowLeft, ArrowRight,
    DiagUpLeft, DiagUpRight, DiagDownLeft, DiagDownRight,
    Target, Home, Unlock, SetOrigin, GoToOrigin, GoToPosition, TestFire, Stop,
    Gear, Link, Collapse, Machine
};

// Every glyph is drawn in the same 14x14 box and scaled into `rect`, so one
// icon can be used at 12 px on a jog button and 16 px in the header without
// a second set of coordinates.
void paintGlyph(QPainter& painter, Glyph glyph, const QRectF& rect, const QColor& color)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate(rect.topLeft());
    painter.scale(rect.width() / 14.0, rect.height() / 14.0);
    painter.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    switch (glyph) {
        case Glyph::ArrowUp:
            painter.drawPolyline(QPolygonF{QPointF(3, 8.5), QPointF(7, 4.5), QPointF(11, 8.5)});
            break;
        case Glyph::ArrowDown:
            painter.drawPolyline(QPolygonF{QPointF(3, 5.5), QPointF(7, 9.5), QPointF(11, 5.5)});
            break;
        case Glyph::ArrowLeft:
            painter.drawPolyline(QPolygonF{QPointF(8.5, 3), QPointF(4.5, 7), QPointF(8.5, 11)});
            break;
        case Glyph::ArrowRight:
            painter.drawPolyline(QPolygonF{QPointF(5.5, 3), QPointF(9.5, 7), QPointF(5.5, 11)});
            break;
        case Glyph::DiagUpLeft:
            painter.drawPolyline(QPolygonF{QPointF(10.5, 3.5), QPointF(3.5, 3.5), QPointF(3.5, 10.5)});
            painter.drawLine(QPointF(3.5, 3.5), QPointF(10.5, 10.5));
            break;
        case Glyph::DiagUpRight:
            painter.drawPolyline(QPolygonF{QPointF(3.5, 3.5), QPointF(10.5, 3.5), QPointF(10.5, 10.5)});
            painter.drawLine(QPointF(10.5, 3.5), QPointF(3.5, 10.5));
            break;
        case Glyph::DiagDownLeft:
            painter.drawPolyline(QPolygonF{QPointF(3.5, 3.5), QPointF(3.5, 10.5), QPointF(10.5, 10.5)});
            painter.drawLine(QPointF(3.5, 10.5), QPointF(10.5, 3.5));
            break;
        case Glyph::DiagDownRight:
            painter.drawPolyline(QPolygonF{QPointF(10.5, 3.5), QPointF(10.5, 10.5), QPointF(3.5, 10.5)});
            painter.drawLine(QPointF(10.5, 10.5), QPointF(3.5, 3.5));
            break;
        case Glyph::Target:
            painter.drawEllipse(QPointF(7, 7), 3.5, 3.5);
            painter.drawLine(QPointF(7, 1.2), QPointF(7, 3));
            painter.drawLine(QPointF(7, 11), QPointF(7, 12.8));
            painter.drawLine(QPointF(1.2, 7), QPointF(3, 7));
            painter.drawLine(QPointF(11, 7), QPointF(12.8, 7));
            break;
        case Glyph::Home:
            painter.drawPolyline(QPolygonF{QPointF(2, 7), QPointF(7, 2.5), QPointF(12, 7)});
            painter.drawPolyline(QPolygonF{QPointF(3.5, 6), QPointF(3.5, 11.5),
                                           QPointF(10.5, 11.5), QPointF(10.5, 6)});
            break;
        case Glyph::Unlock: {
            painter.drawRoundedRect(QRectF(2.5, 6.5, 9, 6), 1, 1);
            QPainterPath shackle;
            shackle.moveTo(4.5, 6.5);
            shackle.lineTo(4.5, 4.4);
            shackle.arcTo(QRectF(4.5, 1.4, 5, 5.5), 180, -150);
            painter.drawPath(shackle);
            break;
        }
        case Glyph::SetOrigin:
            painter.drawPolyline(QPolygonF{QPointF(2.2, 2), QPointF(2.2, 11.8), QPointF(12, 11.8)});
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(2.2, 11.8), 1.4, 1.4);
            break;
        case Glyph::GoToOrigin:
            painter.drawEllipse(QPointF(7, 7), 3.4, 3.4);
            painter.drawLine(QPointF(7, 1.4), QPointF(7, 3.2));
            painter.drawLine(QPointF(7, 10.8), QPointF(7, 12.6));
            painter.drawLine(QPointF(1.4, 7), QPointF(3.2, 7));
            painter.drawLine(QPointF(10.8, 7), QPointF(12.6, 7));
            break;
        case Glyph::GoToPosition:
            // The crosshair above with the canvas tool's own arrow pointing
            // into it (icons/tool-goto-position.svg, scaled into this box):
            // the button and the tool send the head to a chosen point by the
            // same path, so they are drawn as one thing.
            painter.drawEllipse(QPointF(7.9, 7.9), 3.2, 3.2);
            painter.drawLine(QPointF(7.9, 2.9), QPointF(7.9, 4.3));
            painter.drawLine(QPointF(7.9, 11.4), QPointF(7.9, 12.8));
            painter.drawLine(QPointF(2.9, 7.9), QPointF(4.3, 7.9));
            painter.drawLine(QPointF(11.4, 7.9), QPointF(12.8, 7.9));
            painter.drawLine(QPointF(1.4, 1.4), QPointF(4.4, 4.4));
            painter.drawPolyline(QPolygonF{QPointF(4.4, 2.7), QPointF(4.4, 4.4),
                                           QPointF(2.7, 4.4)});
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(7.9, 7.9), 0.9, 0.9);
            break;
        case Glyph::TestFire:
            painter.drawLine(QPointF(7, 1.8), QPointF(7, 5.6));
            painter.drawPolyline(QPolygonF{QPointF(4.5, 7.6), QPointF(7, 12.2), QPointF(9.5, 7.6)});
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(7, 7), 1.1, 1.1);
            break;
        case Glyph::Stop:
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawRoundedRect(QRectF(3, 3, 8, 8), 1, 1);
            break;
        case Glyph::Gear:
            painter.drawEllipse(QPointF(7, 7), 2, 2);
            painter.drawLine(QPointF(7, 1), QPointF(7, 3));
            painter.drawLine(QPointF(7, 11), QPointF(7, 13));
            painter.drawLine(QPointF(1, 7), QPointF(3, 7));
            painter.drawLine(QPointF(11, 7), QPointF(13, 7));
            painter.drawLine(QPointF(2.8, 2.8), QPointF(4.2, 4.2));
            painter.drawLine(QPointF(9.8, 9.8), QPointF(11.2, 11.2));
            painter.drawLine(QPointF(2.8, 11.2), QPointF(4.2, 9.8));
            painter.drawLine(QPointF(9.8, 4.2), QPointF(11.2, 2.8));
            break;
        case Glyph::Link:
            // Two interlocking capsules on the 45° diagonal -- the chain
            // link of the design's Connect button.
            painter.save();
            painter.translate(7, 7);
            painter.rotate(-45);
            painter.drawRoundedRect(QRectF(-5.4, -2.2, 5.8, 4.4), 2.2, 2.2);
            painter.drawRoundedRect(QRectF(-0.4, -2.2, 5.8, 4.4), 2.2, 2.2);
            painter.restore();
            break;
        case Glyph::Collapse:
            painter.drawPolyline(QPolygonF{QPointF(3, 5), QPointF(7, 9), QPointF(11, 5)});
            break;
        case Glyph::Machine:
            // The same gantry the footer tab draws, so the tab and the panel
            // it opens are recognisably one thing.
            painter.drawLine(QPointF(1.3, 3.1), QPointF(12.7, 3.1));
            painter.drawLine(QPointF(3.1, 3.1), QPointF(3.1, 11.8));
            painter.drawLine(QPointF(10.9, 3.1), QPointF(10.9, 11.8));
            painter.drawRoundedRect(QRectF(5.25, 2.2, 3.5, 3.5), 0.5, 0.5);
            painter.drawLine(QPointF(7, 5.7), QPointF(7, 8.3));
            break;
    }
    painter.restore();
}

class MachineIconEngine final : public QIconEngine {
public:
    MachineIconEngine(Glyph glyph, bool secondary = false, bool danger = false)
        : m_glyph(glyph)
        , m_secondary(secondary)
        , m_danger(danger)
    {
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QColor color = m_secondary ? theme->colorTextSecondary : theme->colorTextPrimary;
        if (m_danger) color = theme->colorDanger.lighter(125);
        if (mode == QIcon::Disabled) color = theme->colorTextDisabled;
        paintGlyph(*painter, m_glyph, rect, color);
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap result(size);
        result.fill(Qt::transparent);
        QPainter painter(&result);
        paint(&painter, QRect(QPoint(), size), mode, state);
        return result;
    }

    QIconEngine* clone() const override
    {
        return new MachineIconEngine(m_glyph, m_secondary, m_danger);
    }

private:
    Glyph m_glyph;
    bool m_secondary;
    bool m_danger;
};

QIcon machineIcon(Glyph glyph, bool secondary = false, bool danger = false)
{
    return QIcon(new MachineIconEngine(glyph, secondary, danger));
}

class GlyphWidget final : public QWidget {
public:
    GlyphWidget(Glyph glyph, int size, QWidget* parent)
        : QWidget(parent)
        , m_glyph(glyph)
    {
        setFixedSize(size, size);
        setAttribute(Qt::WA_TranslucentBackground, true);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        paintGlyph(painter, m_glyph, QRectF(rect()),
                   ThemeManager::instance()->current()->colorTextSecondary);
    }

private:
    Glyph m_glyph;
};

QString transportLabel(const MachineProfile& profile)
{
    switch (profile.transport.kind) {
        case TransportKind::Serial:
            return profile.transport.serialPort.isEmpty()
                ? MachineBottomPanel::tr("Serial") : profile.transport.serialPort;
        case TransportKind::Tcp:
        case TransportKind::Udp:
            return profile.transport.host.isEmpty()
                ? MachineBottomPanel::tr("Network")
                : QStringLiteral("%1:%2").arg(profile.transport.host)
                      .arg(profile.transport.port);
        case TransportKind::Usb: return MachineBottomPanel::tr("USB");
        case TransportKind::Virtual: return MachineBottomPanel::tr("Virtual machine");
    }
    return QString();
}

QString laserLabel(const MachineProfile& profile)
{
    QString type;
    switch (profile.hardware.source.type) {
        case LaserSource::Type::Diode: type = MachineBottomPanel::tr("Diode"); break;
        case LaserSource::Type::CO2:   type = MachineBottomPanel::tr("CO₂"); break;
        case LaserSource::Type::Fiber: type = MachineBottomPanel::tr("Fiber"); break;
    }
    if (profile.hardware.source.watts <= 0.0) return type;
    return MachineBottomPanel::tr("%1 · %2 W").arg(type)
        .arg(profile.hardware.source.watts, 0, 'g', 3);
}

QLabel* makeSectionCaption(const QString& text, QWidget* parent)
{
    auto* caption = new QLabel(text.toUpper(), parent);
    caption->setObjectName(QStringLiteral("machinePanelSection"));
    QFont font = caption->font();
    font.setLetterSpacing(QFont::PercentageSpacing, 106);
    caption->setFont(font);
    return caption;
}

// Label above value, the same vertical pair the operation cards use.
QWidget* makeInfoField(const QString& label, QLabel*& value, QWidget* parent)
{
    auto* field = new QWidget(parent);
    auto* layout = new QVBoxLayout(field);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    auto* caption = new QLabel(label, field);
    caption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    value = new QLabel(QStringLiteral("—"), field);
    value->setObjectName(QStringLiteral("machinePanelFieldValue"));
    value->setMinimumWidth(0);
    value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(caption);
    layout->addWidget(value);
    return field;
}

// The nine dots, in the enum's own order (left to right, top to bottom), with
// the names used in industry-standard software so the selector reads familiar.
QString jobOriginLabel(cam::JobOrigin origin)
{
    switch (origin) {
        case cam::JobOrigin::TopLeft:      return MachineBottomPanel::tr("Top left");
        case cam::JobOrigin::TopCenter:    return MachineBottomPanel::tr("Top centre");
        case cam::JobOrigin::TopRight:     return MachineBottomPanel::tr("Top right");
        case cam::JobOrigin::CenterLeft:   return MachineBottomPanel::tr("Centre left");
        case cam::JobOrigin::Center:       return MachineBottomPanel::tr("Centre");
        case cam::JobOrigin::CenterRight:  return MachineBottomPanel::tr("Centre right");
        case cam::JobOrigin::BottomLeft:   return MachineBottomPanel::tr("Bottom left");
        case cam::JobOrigin::BottomCenter: return MachineBottomPanel::tr("Bottom centre");
        case cam::JobOrigin::BottomRight:  return MachineBottomPanel::tr("Bottom right");
    }
    return QString();
}

QString statusMajorLabel(MachineStatus::Major major)
{
    switch (major) {
        case MachineStatus::Major::Idle:         return MachineBottomPanel::tr("Idle");
        case MachineStatus::Major::Hold:         return MachineBottomPanel::tr("Hold");
        case MachineStatus::Major::Busy:         return MachineBottomPanel::tr("Busy");
        case MachineStatus::Major::Alarm:        return MachineBottomPanel::tr("Alarm");
        case MachineStatus::Major::Disconnected: return MachineBottomPanel::tr("Disconnected");
    }
    return QString();
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────
// The three widgets the design asks for that no existing one covers: a
// pill, a machine picker that shows its connection in the same glance, and
// a jog key whose arrow and axis label read as one symbol.
// ─────────────────────────────────────────────────────────────────────────

class MachineStatusPill final : public QWidget {
public:
    explicit MachineStatusPill(QWidget* parent)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        setFixedHeight(20);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
            updateGeometry();
            update();
        });
    }

    void setState(const QString& text, const QColor& accent, bool muted)
    {
        m_text = text;
        m_accent = accent;
        m_muted = muted;
        updateGeometry();
        update();
    }

    QSize sizeHint() const override
    {
        return QSize(26 + QFontMetrics(pillFont()).horizontalAdvance(m_text) + 8, 20);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QColor background = m_muted
            ? theme->colorOperationCardSurface : m_accent.darker(220);
        const QColor foreground = m_muted
            ? theme->colorTextSecondary : m_accent.lighter(135);

        painter.setPen(Qt::NoPen);
        painter.setBrush(background);
        painter.drawRoundedRect(QRectF(rect()), height() / 2.0, height() / 2.0);
        painter.setBrush(m_accent);
        painter.drawEllipse(QRectF(8, (height() - 6) / 2.0, 6, 6));

        painter.setFont(pillFont());
        painter.setPen(foreground);
        painter.drawText(QRect(20, 0, width() - 26, height()),
                         Qt::AlignVCenter | Qt::AlignLeft, m_text);
    }

private:
    QFont pillFont() const
    {
        const Theme* theme = ThemeManager::instance()->current();
        QFont result(theme->fontFamily);
        result.setPixelSize(theme->fontSizeSM);
        result.setWeight(QFont::Medium);
        return result;
    }

    QString m_text;
    QColor m_accent;
    bool m_muted = true;
};

class MachineSelectorButton final : public QAbstractButton {
public:
    explicit MachineSelectorButton(QWidget* parent)
        : QAbstractButton(parent)
    {
        setAttribute(Qt::WA_Hover, true);
        setCursor(Qt::PointingHandCursor);
        setFixedHeight(kSelectorHeight);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

    void setMachine(const QString& name, const QString& detail, const QColor& dot)
    {
        m_name = name;
        m_detail = detail;
        m_dot = dot;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        painter.setPen(QPen(underMouse() && isEnabled()
                                ? theme->colorOperationAccent : theme->colorBorderLight, 1));
        painter.setBrush(isEnabled() ? theme->colorBackgroundTertiary : theme->colorSurface);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                                theme->radiusMD + 1, theme->radiusMD + 1);

        painter.setPen(Qt::NoPen);
        painter.setBrush(m_dot);
        painter.drawEllipse(QRectF(10, (height() - 7) / 2.0, 7, 7));

        QFont nameFont(theme->fontFamily);
        nameFont.setPixelSize(theme->fontSizeMD);
        nameFont.setWeight(QFont::DemiBold);
        QFont detailFont(theme->fontFamily);
        detailFont.setPixelSize(theme->fontSizeMD);

        const int chevron = 10;
        const int left = 25;
        const int right = width() - 10 - chevron - 8;
        const QFontMetrics nameMetrics(nameFont);
        const int nameWidth = std::min(nameMetrics.horizontalAdvance(m_name),
                                       std::max(0, right - left));
        painter.setFont(nameFont);
        painter.setPen(isEnabled() ? theme->colorTextPrimary : theme->colorTextDisabled);
        painter.drawText(QRect(left, 0, nameWidth, height()),
                         Qt::AlignVCenter | Qt::AlignLeft,
                         nameMetrics.elidedText(m_name, Qt::ElideRight, nameWidth));

        const int detailLeft = left + nameWidth + 8;
        if (!m_detail.isEmpty() && right - detailLeft > 12) {
            const QFontMetrics detailMetrics(detailFont);
            painter.setFont(detailFont);
            painter.setPen(theme->colorTextSecondary);
            painter.drawText(QRect(detailLeft, 0, right - detailLeft, height()),
                             Qt::AlignVCenter | Qt::AlignLeft,
                             detailMetrics.elidedText(m_detail, Qt::ElideRight,
                                                      right - detailLeft));
        }

        paintGlyph(painter, Glyph::Collapse,
                   QRectF(width() - 10 - chevron, (height() - chevron) / 2.0, chevron, chevron),
                   theme->colorTextSecondary);
    }

    QSize sizeHint() const override { return QSize(220, kSelectorHeight); }

private:
    QString m_name;
    QString m_detail;
    QColor m_dot;
};

// One axis of the position readout. Self-painted rather than a styled
// QWidget with three QLabels: the label row left the gaps between them
// showing the panel behind instead of the field, which is exactly the
// seam a readout must not have.
class MachineReadout final : public QWidget {
public:
    enum class Axis { X, Y, Z };

    MachineReadout(Axis axis, QWidget* parent)
        : QWidget(parent)
        , m_axis(axis)
    {
        setFixedHeight(kReadoutHeight);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

    void setValue(const QString& text)
    {
        if (m_value == text) return;
        m_value = text;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(theme->colorBorderLight, 1));
        painter.setBrush(theme->colorBackgroundTertiary);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                                theme->radiusLG, theme->radiusLG);

        QFont axisFont(theme->fontFamily);
        axisFont.setPixelSize(theme->fontSizeSM);
        axisFont.setWeight(QFont::Bold);
        QFont unitFont(theme->fontFamily);
        unitFont.setPixelSize(theme->fontSizeSM);
        QFont valueFont(theme->fontFamily);
        valueFont.setPixelSize(theme->fontSizeLG + 1);
        valueFont.setWeight(QFont::DemiBold);

        const QString unit = QStringLiteral("mm");
        const int unitWidth = QFontMetrics(unitFont).horizontalAdvance(unit);
        const int axisWidth = QFontMetrics(axisFont).horizontalAdvance(QStringLiteral("W"));

        painter.setFont(axisFont);
        painter.setPen(axisColor(theme));
        painter.drawText(QRect(10, 0, axisWidth, height()),
                         Qt::AlignLeft | Qt::AlignVCenter, axisLetter());

        painter.setFont(unitFont);
        painter.setPen(theme->colorTextSecondary);
        painter.drawText(QRect(width() - 10 - unitWidth, 0, unitWidth, height()),
                         Qt::AlignRight | Qt::AlignVCenter, unit);

        const int valueLeft = 10 + axisWidth + 8;
        const int valueRight = width() - 10 - unitWidth - 6;
        if (valueRight <= valueLeft) return;
        painter.setFont(valueFont);
        painter.setPen(theme->colorTextPrimary);
        painter.drawText(QRect(valueLeft, 0, valueRight - valueLeft, height()),
                         Qt::AlignRight | Qt::AlignVCenter, m_value);
    }

private:
    QString axisLetter() const
    {
        switch (m_axis) {
            case Axis::X: return QStringLiteral("X");
            case Axis::Y: return QStringLiteral("Y");
            case Axis::Z: return QStringLiteral("Z");
        }
        return QString();
    }

    QColor axisColor(const Theme* theme) const
    {
        switch (m_axis) {
            case Axis::X: return theme->colorDanger.lighter(125);
            case Axis::Y: return theme->colorSuccess;
            case Axis::Z: return theme->colorAccentHover;
        }
        return theme->colorTextPrimary;
    }

    Axis m_axis;
    QString m_value = QStringLiteral("—");
};

class JogPadButton final : public QToolButton {
public:
    JogPadButton(Glyph glyph, const QString& label, bool labelAboveGlyph, bool raised,
                 QWidget* parent)
        : QToolButton(parent)
        , m_glyph(glyph)
        , m_label(label)
        , m_labelAboveGlyph(labelAboveGlyph)
        , m_raised(raised)
    {
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::PointingHandCursor);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

    void setContinuous(bool continuous)
    {
        setAutoRepeat(continuous);
        setAutoRepeatDelay(kContinuousJogDelayMs);
        setAutoRepeatInterval(kContinuousJogIntervalMs);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        QColor background = m_raised ? theme->colorSurfacePressed
                                     : theme->colorOperationCardSurface;
        if (!isEnabled())
            background = theme->colorSurface;
        else if (isDown())
            background = theme->colorSurfacePressed.lighter(112);
        else if (underMouse())
            background = m_raised ? theme->colorSurfacePressed.lighter(106)
                                  : theme->colorSurfaceHover;

        painter.setPen(QPen(isEnabled() ? theme->colorBorderLight : theme->colorBorder, 1));
        painter.setBrush(background);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                                theme->radiusMD + 1, theme->radiusMD + 1);

        if (m_label.isEmpty()) {
            const int size = 16;
            paintGlyph(painter, m_glyph,
                       QRectF((width() - size) / 2.0, (height() - size) / 2.0, size, size),
                       isEnabled() ? theme->colorTextPrimary : theme->colorTextDisabled);
            return;
        }

        QFont labelFont(theme->fontFamily);
        labelFont.setPixelSize(theme->fontSizeXS);
        labelFont.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(labelFont);
        const int glyphSize = 12;
        const int textHeight = metrics.height();
        const int blockHeight = glyphSize + 1 + textHeight;
        const qreal top = (height() - blockHeight) / 2.0;
        const QRectF glyphRect((width() - glyphSize) / 2.0,
                               m_labelAboveGlyph ? top + textHeight + 1 : top,
                               glyphSize, glyphSize);
        const QRectF textRect(0, m_labelAboveGlyph ? top : top + glyphSize + 1,
                              width(), textHeight);

        const QColor foreground = isEnabled() ? theme->colorTextPrimary
                                              : theme->colorTextDisabled;
        paintGlyph(painter, m_glyph, glyphRect, foreground);
        painter.setFont(labelFont);
        painter.setPen(foreground);
        painter.drawText(textRect, Qt::AlignHCenter | Qt::AlignVCenter, m_label);
    }

private:
    Glyph m_glyph;
    QString m_label;
    bool m_labelAboveGlyph;
    bool m_raised;
};

// A checkbox whose checked state reads as the laser accent, like the design's
// -- AppCheckBox paints its indicator from neutral tokens only.
class AccentCheckBox final : public AppCheckBox {
public:
    explicit AccentCheckBox(const QString& text, QWidget* parent)
        : AppCheckBox(text, parent)
    {
        metrics.indicatorSize = 14;
        metrics.labelSpacing = 8;
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        colors.boxFill = isChecked() ? theme->colorOperationAccent
                                     : theme->colorBackgroundTertiary;
        colors.boxFillHover = isChecked() ? theme->colorOperationAccentHover
                                          : theme->colorSurfaceHover;
        colors.boxFillPressed = isChecked() ? theme->colorOperationAccentPressed
                                            : theme->colorSurfacePressed;
        colors.borderColor = isChecked() ? theme->colorOperationAccent
                                         : theme->colorBorderLight;
        colors.borderHoverColor = colors.borderColor;
        colors.checkColor = theme->colorTextInverted;
        colors.textColor = theme->colorTextPrimary;
        AppCheckBox::paintEvent(event);
    }
};

MachineBottomPanel::MachineBottomPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("MachineBottomPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setMinimumHeight(220);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setupUi();

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &MachineBottomPanel::applyTheme);
    applyTheme();
    updateInformation();
    updateReadout();
    updateButtons();
}

QSize MachineBottomPanel::sizeHint() const
{
    return QSize(800, kPreferredHeight);
}

void MachineBottomPanel::setupUi()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(buildHeader());

    // The controls are a fixed-size instrument panel, not a fluid layout: at
    // the splitter's minimum height they have to scroll rather than squeeze
    // the jog pad into something the operator can miss.
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("machinePanelScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto* body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("machinePanelBody"));
    auto* bodyLayout = new QHBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);
    bodyLayout->addWidget(buildInformationColumn(body), 0);
    bodyLayout->addWidget(buildControlsColumn(body), 1);
    scroll->setWidget(body);
    root->addWidget(scroll, 1);
}

QWidget* MachineBottomPanel::buildHeader()
{
    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("machinePanelHeader"));
    header->setFixedHeight(kHeaderHeight);
    auto* layout = new QHBoxLayout(header);
    layout->setContentsMargins(12, 0, 8, 0);
    layout->setSpacing(10);

    auto* icon = new GlyphWidget(Glyph::Machine, 16, header);
    icon->setToolTip(tr("Machine"));
    layout->addWidget(icon);

    auto* title = new QLabel(tr("Machine"), header);
    title->setObjectName(QStringLiteral("machinePanelTitle"));
    title->setFixedHeight(kHeaderButtonHeight);
    layout->addWidget(title);

    m_statusPill = new MachineStatusPill(header);
    layout->addWidget(m_statusPill);
    layout->addStretch();

    m_calibrateButton = new QToolButton(header);
    m_calibrateButton->setObjectName(QStringLiteral("machinePanelHeaderButton"));
    m_calibrateButton->setText(tr("Calibrate"));
    m_calibrateButton->setIcon(machineIcon(Glyph::Target));
    m_calibrateButton->setIconSize(QSize(13, 13));
    m_calibrateButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_calibrateButton->setFixedHeight(kHeaderButtonHeight);
    m_calibrateButton->setToolTip(tr("Verify axis directions, homing, and laser settings"));
    connect(m_calibrateButton, &QToolButton::clicked,
            this, &MachineBottomPanel::calibrateMachineRequested);
    layout->addWidget(m_calibrateButton);

    auto* manageButton = new QToolButton(header);
    manageButton->setObjectName(QStringLiteral("machinePanelHeaderButton"));
    manageButton->setText(tr("Machine Manager"));
    manageButton->setIcon(machineIcon(Glyph::Gear));
    manageButton->setIconSize(QSize(13, 13));
    manageButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    manageButton->setFixedHeight(kHeaderButtonHeight);
    manageButton->setToolTip(tr("Machines, work areas and origins"));
    connect(manageButton, &QToolButton::clicked,
            this, &MachineBottomPanel::manageMachinesRequested);
    layout->addWidget(manageButton);

    auto* closeButton = new QToolButton(header);
    closeButton->setObjectName(QStringLiteral("machinePanelCloseButton"));
    closeButton->setIcon(machineIcon(Glyph::Collapse, true));
    closeButton->setIconSize(QSize(12, 12));
    closeButton->setFixedSize(26, kHeaderButtonHeight - 2);
    closeButton->setToolTip(tr("Close panel"));
    closeButton->setAccessibleName(tr("Close panel"));
    connect(closeButton, &QToolButton::clicked,
            this, &MachineBottomPanel::closeRequested);
    layout->addWidget(closeButton);
    return header;
}

QWidget* MachineBottomPanel::buildInformationColumn(QWidget* parent)
{
    auto* column = new QWidget(parent);
    column->setObjectName(QStringLiteral("machinePanelInfoColumn"));
    column->setAttribute(Qt::WA_StyledBackground, true);
    column->setFixedWidth(kInformationColumnWidth);
    auto* layout = new QVBoxLayout(column);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(12);
    layout->addWidget(makeSectionCaption(tr("Machine information"), column));

    auto* selectorRow = new QHBoxLayout();
    selectorRow->setContentsMargins(0, 0, 0, 0);
    selectorRow->setSpacing(6);
    m_selector = new MachineSelectorButton(column);
    m_selector->setAccessibleName(tr("Selected machine"));
    m_selector->setToolTip(tr("Pick one of the registered machines"));
    m_machineMenu = new QMenu(this);
    connect(m_selector, &QAbstractButton::clicked,
            this, &MachineBottomPanel::showMachineMenu);
    selectorRow->addWidget(m_selector, 1);

    m_connectButton = new QToolButton(column);
    m_connectButton->setObjectName(QStringLiteral("machinePanelConnectButton"));
    m_connectButton->setIcon(machineIcon(Glyph::Link));
    m_connectButton->setIconSize(QSize(13, 13));
    m_connectButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_connectButton->setFixedSize(kConnectButtonWidth, kSelectorHeight);
    connect(m_connectButton, &QToolButton::clicked, this, [this]() {
        if (m_connectionState == ConnectionState::Disconnected)
            emit connectRequested();
        else
            emit disconnectRequested();
    });
    selectorRow->addWidget(m_connectButton);
    layout->addLayout(selectorRow);

    auto* info = new QGridLayout();
    info->setContentsMargins(0, 0, 0, 0);
    info->setHorizontalSpacing(16);
    info->setVerticalSpacing(10);
    info->addWidget(makeInfoField(tr("Controller"), m_controllerValue, column), 0, 0);
    info->addWidget(makeInfoField(tr("Port"), m_portValue, column), 0, 1);
    info->addWidget(makeInfoField(tr("Baud rate"), m_baudValue, column), 0, 2);
    info->addWidget(makeInfoField(tr("Work area"), m_workAreaValue, column), 1, 0);
    info->addWidget(makeInfoField(tr("Laser"), m_laserValue, column), 1, 1);
    info->addWidget(makeInfoField(tr("State"), m_stateValue, column), 1, 2);
    for (int c = 0; c < 3; ++c) info->setColumnStretch(c, 1);
    layout->addLayout(info);

    auto* readout = new QHBoxLayout();
    readout->setContentsMargins(0, 0, 0, 0);
    readout->setSpacing(6);
    m_xValue = new MachineReadout(MachineReadout::Axis::X, column);
    m_yValue = new MachineReadout(MachineReadout::Axis::Y, column);
    m_zValue = new MachineReadout(MachineReadout::Axis::Z, column);
    for (MachineReadout* axis : {m_xValue, m_yValue, m_zValue})
        readout->addWidget(axis);
    layout->addLayout(readout);
    // The position is reported in the canvas's own frame (top-left origin,
    // Y downward), which is not the controller's raw axis readout -- the same
    // caveat MachinePanel carries.
    const QString readoutHint = tr(
        "Head position in canvas coordinates (origin at the top-left of the "
        "work area, Y downward) — not the controller's raw axis readout. Z is "
        "the controller's own axis, reported as it comes.");
    for (MachineReadout* axis : {m_xValue, m_yValue, m_zValue})
        axis->setToolTip(readoutHint);
    layout->addWidget(buildPlacement(column));
    layout->addStretch();
    return column;
}

// Start From, the nine-dot Job Origin and the user origin readout
// (feat-audid-origin.md §1-3). Under the position readout on purpose: the
// user origin IS a position this readout once showed, captured.
QWidget* MachineBottomPanel::buildPlacement(QWidget* parent)
{
    auto* group = new QWidget(parent);
    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(makeSectionCaption(tr("Job placement"), group));

    auto* row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(16);

    auto* startBlock = new QVBoxLayout();
    startBlock->setContentsMargins(0, 0, 0, 0);
    startBlock->setSpacing(4);
    auto* startCaption = new QLabel(tr("Start from"), group);
    startCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    startBlock->addWidget(startCaption);
    m_startFromBox = new AppComboBox(group);
    m_startFromBox->addItem(tr("Absolute coords"), static_cast<int>(StartFrom::AbsoluteCoords));
    m_startFromBox->addItem(tr("User origin"), static_cast<int>(StartFrom::UserOrigin));
    m_startFromBox->addItem(tr("Current position"), static_cast<int>(StartFrom::CurrentPosition));
    m_startFromBox->setFixedHeight(kFieldHeight);
    m_startFromBox->setFocusPolicy(Qt::NoFocus);
    m_startFromBox->setToolTip(tr(
        "Absolute coords: the job is cut where it is drawn on the bed.\n"
        "User origin: the job origin point lands on the user origin set below.\n"
        "Current position: the job origin point lands wherever the head is when "
        "the job starts."));
    connect(m_startFromBox, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0) return;
        const auto startFrom = static_cast<StartFrom>(m_startFromBox->itemData(index).toInt());
        if (startFrom == m_startFrom) return;
        m_startFrom = startFrom;
        updatePlacement();
        emit startFromChanged(startFrom);
    });
    startBlock->addWidget(m_startFromBox);
    row->addLayout(startBlock, 1);

    auto* originBlock = new QVBoxLayout();
    originBlock->setContentsMargins(0, 0, 0, 0);
    originBlock->setSpacing(4);
    auto* originCaption = new QLabel(tr("Job origin"), group);
    originCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    originBlock->addWidget(originCaption);
    auto* dots = new QWidget(group);
    auto* dotGrid = new QGridLayout(dots);
    dotGrid->setContentsMargins(0, 0, 0, 0);
    dotGrid->setSpacing(kOriginDotSpacing);
    m_jobOriginGroup = new QButtonGroup(this);
    m_jobOriginGroup->setExclusive(true);
    for (int id = static_cast<int>(cam::JobOrigin::TopLeft);
         id <= static_cast<int>(cam::JobOrigin::BottomRight); ++id) {
        auto* dot = new QToolButton(dots);
        dot->setObjectName(QStringLiteral("machinePanelOriginDot"));
        dot->setCheckable(true);
        dot->setFixedSize(kOriginDotSize, kOriginDotSize);
        dot->setFocusPolicy(Qt::NoFocus);
        dot->setCursor(Qt::PointingHandCursor);
        const QString name = jobOriginLabel(static_cast<cam::JobOrigin>(id));
        dot->setToolTip(tr("Job origin: %1 of the job's bounding box").arg(name.toLower()));
        dot->setAccessibleName(name);
        m_jobOriginGroup->addButton(dot, id);
        dotGrid->addWidget(dot, id / 3, id % 3);
    }
    connect(m_jobOriginGroup, &QButtonGroup::idClicked, this, [this](int id) {
        const auto origin = static_cast<cam::JobOrigin>(id);
        if (origin == m_jobOrigin) return;
        m_jobOrigin = origin;
        emit jobOriginChanged(origin);
    });
    originBlock->addWidget(dots, 0, Qt::AlignLeft);
    row->addLayout(originBlock, 0);
    layout->addLayout(row);

    auto* userRow = new QHBoxLayout();
    userRow->setContentsMargins(0, 0, 0, 0);
    userRow->setSpacing(8);
    auto* userCaption = new QLabel(tr("User origin"), group);
    userCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    userRow->addWidget(userCaption);
    m_userOriginValue = new QLabel(group);
    m_userOriginValue->setObjectName(QStringLiteral("machinePanelFieldValue"));
    m_userOriginValue->setToolTip(tr(
        "The point a User Origin job is placed from, in canvas coordinates. Set origin "
        "captures the head's reported position; nothing is written to the controller."));
    userRow->addWidget(m_userOriginValue, 1);
    m_clearOriginButton = new QToolButton(group);
    m_clearOriginButton->setObjectName(QStringLiteral("machinePanelActionButton"));
    m_clearOriginButton->setText(tr("Clear"));
    m_clearOriginButton->setFixedHeight(kFieldHeight);
    m_clearOriginButton->setToolTip(tr("Forget the user origin"));
    connect(m_clearOriginButton, &QToolButton::clicked,
            this, &MachineBottomPanel::clearOriginRequested);
    userRow->addWidget(m_clearOriginButton);
    layout->addLayout(userRow);

    // The CONTROLLER's own offset, which is a different animal from the user
    // origin above it: that one is this application's note to itself, this one
    // is written into the machine and survives a power cycle. Shown side by
    // side precisely so the two cannot be confused again -- an earlier build
    // of this application conflated them and wrote its "set origin" into the
    // board, where it then silently shifted every job.
    auto* offsetRow = new QHBoxLayout();
    offsetRow->setContentsMargins(0, 0, 0, 0);
    offsetRow->setSpacing(8);
    auto* offsetCaption = new QLabel(tr("Work offset"), group);
    offsetCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    offsetRow->addWidget(offsetCaption);
    m_workOffsetValue = new QLabel(group);
    m_workOffsetValue->setObjectName(QStringLiteral("machinePanelFieldValue"));
    m_workOffsetValue->setToolTip(tr(
        "The controller's own work zero (G54 + G92), as it last reported it. Every job, the "
        "canvas origin marker and the safety envelope assume this is zero -- that work zero "
        "and the machine's origin corner are the same point."));
    offsetRow->addWidget(m_workOffsetValue, 1);
    m_zeroWorkOffsetButton = new QToolButton(group);
    m_zeroWorkOffsetButton->setObjectName(QStringLiteral("machinePanelActionButton"));
    m_zeroWorkOffsetButton->setText(tr("Zero"));
    m_zeroWorkOffsetButton->setFixedHeight(kFieldHeight);
    m_zeroWorkOffsetButton->setToolTip(tr(
        "Put the controller's work zero back on its machine zero (G10 L2 P1, G92.1). This "
        "writes to the machine and survives a power cycle."));
    connect(m_zeroWorkOffsetButton, &QToolButton::clicked,
            this, &MachineBottomPanel::clearWorkOffsetRequested);
    offsetRow->addWidget(m_zeroWorkOffsetButton);
    layout->addLayout(offsetRow);

    updatePlacement();
    return group;
}

void MachineBottomPanel::setPlacement(StartFrom startFrom, cam::JobOrigin jobOrigin)
{
    m_startFrom = startFrom;
    m_jobOrigin = jobOrigin;
    updatePlacement();
}

void MachineBottomPanel::setUserOrigin(std::optional<geometry::PointUm> origin, bool stale)
{
    m_userOrigin = origin;
    m_userOriginStale = stale;
    updatePlacement();
}

void MachineBottomPanel::setWorkOffset(std::optional<geometry::PointUm> offset)
{
    m_workOffset = offset;
    updatePlacement();
}

void MachineBottomPanel::updatePlacement()
{
    if (!m_startFromBox || !m_jobOriginGroup || !m_userOriginValue) return;

    {
        const QSignalBlocker blocker(m_startFromBox);
        m_startFromBox->setCurrentIndex(m_startFromBox->findData(static_cast<int>(m_startFrom)));
    }
    // Greyed out, not hidden, in Absolute Coords -- the same visual cue common in
    // popular laser software that the selector has no say in that mode.
    const bool anchored = m_startFrom != StartFrom::AbsoluteCoords;
    for (QAbstractButton* dot : m_jobOriginGroup->buttons()) {
        dot->setChecked(m_jobOriginGroup->id(dot) == static_cast<int>(m_jobOrigin));
        dot->setEnabled(anchored);
    }

    if (m_userOrigin) {
        QString text = tr("X %1 · Y %2 mm")
            .arg(QLocale().toString(units::umToMm(m_userOrigin->x), 'f', 2))
            .arg(QLocale().toString(units::umToMm(m_userOrigin->y), 'f', 2));
        if (m_userOriginStale) text += tr(" · set before the last reconnect");
        m_userOriginValue->setText(text);
    } else {
        m_userOriginValue->setText(tr("Not set"));
    }
    m_clearOriginButton->setEnabled(m_userOrigin.has_value());

    if (m_workOffsetValue) {
        // "Aligned" rather than "0.00, 0.00": what matters to the operator is
        // not the number but whether the machine agrees with the app about
        // where zero is.
        const bool aligned = m_workOffset && m_workOffset->x == 0 && m_workOffset->y == 0;
        if (!m_workOffset) {
            m_workOffsetValue->setText(tr("Not reported yet"));
        } else if (aligned) {
            m_workOffsetValue->setText(tr("Aligned with machine zero"));
        } else if (m_workOffset->x < 0 || m_workOffset->y < 0) {
            // Many GRBL controllers home to negative machine space and rely on
            // a negative G54 offset (e.g. G10 L2 P1 X-W Y-H) to place work
            // zero at a bed corner -- do not alarm the operator into wiping a
            // legitimate workspace offset.
            m_workOffsetValue->setText(tr("X %1 · Y %2 mm · active G54/G92 offset")
                .arg(QLocale().toString(units::umToMm(m_workOffset->x), 'f', 2))
                .arg(QLocale().toString(units::umToMm(m_workOffset->y), 'f', 2)));
        } else {
            m_workOffsetValue->setText(tr("X %1 · Y %2 mm · jobs run offset by this")
                .arg(QLocale().toString(units::umToMm(m_workOffset->x), 'f', 2))
                .arg(QLocale().toString(units::umToMm(m_workOffset->y), 'f', 2)));
        }
        // Live whenever the machine can take a command, NOT only once an
        // offset has been reported. GRBL sends WCO every so often rather than
        // in every report, so for the first seconds of a connection the offset
        // is unknown -- and that is exactly when an operator whose jogs are
        // being refused comes looking for this button. The only state that
        // disables it is knowing there is nothing to do.
        m_zeroWorkOffsetButton->setEnabled(
            m_connectionState == ConnectionState::Ready && !aligned);
    }
}

QWidget* MachineBottomPanel::buildControlsColumn(QWidget* parent)
{
    auto* column = new QWidget(parent);
    column->setObjectName(QStringLiteral("machinePanelControlsColumn"));
    column->setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(column);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(10);
    layout->addWidget(makeSectionCaption(tr("Machine controls"), column));

    auto* columns = new QHBoxLayout();
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(20);

    // Two columns, not the three the mock drew: the step distance and jog
    // speed belong to the jog keys, so they sit under them and leave the
    // width to the actions.
    auto* jogColumn = new QVBoxLayout();
    jogColumn->setContentsMargins(0, 0, 0, 0);
    jogColumn->setSpacing(10);
    jogColumn->addWidget(buildJogPad(column));
    jogColumn->addWidget(buildJogSettings(column));
    jogColumn->addStretch();
    columns->addLayout(jogColumn, 0);
    columns->addWidget(buildActions(column), 1);
    layout->addLayout(columns);
    layout->addStretch();
    return column;
}

QWidget* MachineBottomPanel::buildJogPad(QWidget* parent)
{
    auto* group = new QWidget(parent);
    auto* layout = new QHBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(20);

    auto* xyGroup = new QWidget(group);
    auto* xyLayout = new QVBoxLayout(xyGroup);
    xyLayout->setContentsMargins(0, 0, 0, 0);
    xyLayout->setSpacing(6);
    auto* xyCaption = new QLabel(tr("Jog X / Y"), xyGroup);
    xyCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    xyLayout->addWidget(xyCaption);

    auto* pad = new QGridLayout();
    pad->setContentsMargins(0, 0, 0, 0);
    pad->setSpacing(kJogButtonSpacing);
    const QSize keySize(kJogButtonSize, kJogButtonSize);

    const auto addJogKey = [this](QGridLayout* grid, QWidget* keyParent, int row, int column,
                                  Glyph glyph, const QString& label, bool labelAboveGlyph,
                                  const QString& hint, QSize size,
                                  int xSteps, int ySteps, int zSteps) {
        auto* button = new JogPadButton(glyph, label, labelAboveGlyph, false, keyParent);
        button->setFixedSize(size);
        button->setToolTip(hint);
        button->setAccessibleName(hint);
        connect(button, &QToolButton::clicked, this, [this, xSteps, ySteps, zSteps]() {
            requestJog(xSteps, ySteps, zSteps);
        });
        m_jogButtons.push_back(button);
        m_manualButtons.push_back(button);
        grid->addWidget(button, row, column);
    };

    // Screen directions: up is -Y, as everywhere else over this canvas.
    addJogKey(pad, xyGroup, 0, 0, Glyph::DiagUpLeft, QString(), false,
              tr("Jog X− Y+"), keySize, -1, -1, 0);
    addJogKey(pad, xyGroup, 0, 1, Glyph::ArrowUp, QStringLiteral("Y+"), false,
              tr("Jog Y+"), keySize, 0, -1, 0);
    addJogKey(pad, xyGroup, 0, 2, Glyph::DiagUpRight, QString(), false,
              tr("Jog X+ Y+"), keySize, 1, -1, 0);
    addJogKey(pad, xyGroup, 1, 0, Glyph::ArrowLeft, QStringLiteral("X−"), false,
              tr("Jog X−"), keySize, -1, 0, 0);

    // The centre key goes to a fixed point rather than nudging, so it is not
    // one of the stepped keys and never repeats while held.
    auto* originKey = new JogPadButton(Glyph::Target, QString(), false, true, xyGroup);
    originKey->setFixedSize(keySize);
    originKey->setToolTip(tr("Go to work origin"));
    originKey->setAccessibleName(tr("Go to work origin"));
    connect(originKey, &QToolButton::clicked,
            this, &MachineBottomPanel::goToOriginRequested);
    m_manualButtons.push_back(originKey);
    pad->addWidget(originKey, 1, 1);

    addJogKey(pad, xyGroup, 1, 2, Glyph::ArrowRight, QStringLiteral("X+"), false,
              tr("Jog X+"), keySize, 1, 0, 0);
    addJogKey(pad, xyGroup, 2, 0, Glyph::DiagDownLeft, QString(), false,
              tr("Jog X− Y−"), keySize, -1, 1, 0);
    addJogKey(pad, xyGroup, 2, 1, Glyph::ArrowDown, QStringLiteral("Y−"), true,
              tr("Jog Y−"), keySize, 0, 1, 0);
    addJogKey(pad, xyGroup, 2, 2, Glyph::DiagDownRight, QString(), false,
              tr("Jog X+ Y−"), keySize, 1, 1, 0);
    xyLayout->addLayout(pad);
    layout->addWidget(xyGroup);

    auto* zGroup = new QWidget(group);
    auto* zLayout = new QVBoxLayout(zGroup);
    zLayout->setContentsMargins(0, 0, 0, 0);
    zLayout->setSpacing(6);
    auto* zCaption = new QLabel(tr("Z"), zGroup);
    zCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    zLayout->addWidget(zCaption);

    auto* zKeys = new QGridLayout();
    zKeys->setContentsMargins(0, 0, 0, 0);
    zKeys->setSpacing(kJogButtonSpacing);
    const QSize zKeySize(kJogButtonSize, kJogZButtonHeight);
    addJogKey(zKeys, zGroup, 0, 0, Glyph::ArrowUp, QStringLiteral("Z+"), false,
              tr("Jog Z+"), zKeySize, 0, 0, 1);
    addJogKey(zKeys, zGroup, 1, 0, Glyph::ArrowDown, QStringLiteral("Z−"), true,
              tr("Jog Z−"), zKeySize, 0, 0, -1);
    zLayout->addLayout(zKeys);
    zLayout->addStretch();
    layout->addWidget(zGroup);
    layout->addStretch();
    return group;
}

QWidget* MachineBottomPanel::buildJogSettings(QWidget* parent)
{
    auto* group = new QWidget(parent);
    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* stepBlock = new QVBoxLayout();
    stepBlock->setContentsMargins(0, 0, 0, 0);
    stepBlock->setSpacing(6);
    auto* stepCaption = new QLabel(tr("Step distance (mm)"), group);
    stepCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    stepBlock->addWidget(stepCaption);

    auto* segmented = new QWidget(group);
    segmented->setObjectName(QStringLiteral("machinePanelSegmented"));
    segmented->setFixedHeight(kFieldHeight);
    auto* segmentedLayout = new QHBoxLayout(segmented);
    segmentedLayout->setContentsMargins(2, 2, 2, 2);
    segmentedLayout->setSpacing(2);
    m_stepGroup = new QButtonGroup(this);
    m_stepGroup->setExclusive(true);
    for (std::size_t i = 0; i < kJogSteps.size(); ++i) {
        auto* button = new QToolButton(segmented);
        button->setObjectName(QStringLiteral("machinePanelSegment"));
        button->setText(QLocale().toString(kJogSteps[i], 'g', 4));
        button->setCheckable(true);
        button->setChecked(static_cast<int>(i) == kDefaultJogStepIndex);
        button->setFocusPolicy(Qt::NoFocus);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        m_stepGroup->addButton(button, static_cast<int>(i));
        segmentedLayout->addWidget(button);
    }
    stepBlock->addWidget(segmented);
    layout->addLayout(stepBlock);

    auto* speedBlock = new QVBoxLayout();
    speedBlock->setContentsMargins(0, 0, 0, 0);
    speedBlock->setSpacing(6);
    auto* speedCaption = new QLabel(tr("Jog Speed / Frame Speed"), group);
    speedCaption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    speedBlock->addWidget(speedCaption);
    m_jogSpeedInput = new ScrubbableValueInput(
        QString(), 1.0, 60000.0, kDefaultJogSpeedMmPerMin,
        QStringLiteral(" mm/min"), 50.0, group);
    m_jogSpeedInput->setDecimals(0);
    m_jogSpeedInput->setPopupEnabled(false);
    m_jogSpeedInput->setCompact(true);
    m_jogSpeedInput->setFixedHeight(kFieldHeight);
    m_jogSpeedInput->setToolTip(
        tr("Feed rate every jog is sent at, the speed the canvas's "
           "Go To Position tool travels at, and the speed Frame traces "
           "the job outline at"));
    speedBlock->addWidget(m_jogSpeedInput);
    layout->addLayout(speedBlock);

    m_continuousJog = new AccentCheckBox(tr("Continuous jog (hold)"), group);
    m_continuousJog->setToolTip(tr(
        "Keep stepping while the key is held, instead of one step per click"));
    connect(m_continuousJog, &QAbstractButton::toggled, this, [this](bool continuous) {
        for (JogPadButton* button : m_jogButtons)
            button->setContinuous(continuous);
    });
    layout->addWidget(m_continuousJog);
    return group;
}

QWidget* MachineBottomPanel::buildActions(QWidget* parent)
{
    auto* group = new QWidget(parent);
    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    auto* caption = new QLabel(tr("Actions"), group);
    caption->setObjectName(QStringLiteral("machinePanelFieldLabel"));
    layout->addWidget(caption);

    auto* grid = new QGridLayout();
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(6);
    grid->setVerticalSpacing(6);

    const auto makeActionButton = [group, grid](int row, int column, const QString& text,
                                                Glyph glyph, const QString& hint,
                                                bool danger, int columnSpan = 1) {
        auto* button = new QToolButton(group);
        button->setObjectName(danger ? QStringLiteral("machinePanelStopButton")
                                     : QStringLiteral("machinePanelActionButton"));
        button->setText(text);
        button->setIcon(machineIcon(glyph, false, danger));
        button->setIconSize(QSize(14, 14));
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setFixedHeight(kActionButtonHeight);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setToolTip(hint);
        grid->addWidget(button, row, column, 1, columnSpan);
        return button;
    };

    m_homeButton = makeActionButton(0, 0, tr("Home"), Glyph::Home,
                           tr("Run the controller's homing cycle"), false);
    connect(m_homeButton, &QToolButton::clicked, this, &MachineBottomPanel::homeRequested);

    auto* unlock = makeActionButton(0, 1, tr("Unlock"), Glyph::Unlock,
                             tr("Clear the controller's alarm lock"), false);
    connect(unlock, &QToolButton::clicked, this, &MachineBottomPanel::unlockRequested);
    m_manualButtons.push_back(unlock);

    auto* setOrigin = makeActionButton(1, 0, tr("Set origin"), Glyph::SetOrigin,
                                tr("Make the current head position the work origin"), false);
    connect(setOrigin, &QToolButton::clicked, this, &MachineBottomPanel::setOriginRequested);
    m_manualButtons.push_back(setOrigin);

    auto* goToOrigin = makeActionButton(1, 1, tr("Go to origin"), Glyph::GoToOrigin,
                                 tr("Rapid back to the work origin"), false);
    connect(goToOrigin, &QToolButton::clicked, this, &MachineBottomPanel::goToOriginRequested);
    m_manualButtons.push_back(goToOrigin);

    // Next to "Go to origin" because it is the same verb with the target
    // chosen rather than remembered: the saved positions of the selected
    // machine, picked from the Preset Manager in selection mode.
    auto* goToPosition = makeActionButton(2, 0, tr("Go to position"), Glyph::GoToPosition,
                                  tr("Pick a saved position and send the head there"), false);
    connect(goToPosition, &QToolButton::clicked, this, &MachineBottomPanel::goToPositionRequested);
    m_manualButtons.push_back(goToPosition);

    auto* testFire = makeActionButton(2, 1,
        tr("Test fire %1%").arg(QLocale().toString(kTestFirePowerPercent, 'g', 2)),
        Glyph::TestFire,
        tr("Fire the beam in place at %1% for %2 ms, to check focus and alignment")
            .arg(QLocale().toString(kTestFirePowerPercent, 'g', 2))
            .arg(kTestFireDurationMs), false);
    connect(testFire, &QToolButton::clicked, this, [this]() {
        emit testFireRequested(kTestFirePowerPercent, kTestFireDurationMs);
    });
    m_manualButtons.push_back(testFire);

    // The seventh action left Stop alone on its row; given the choice between
    // a hole in the grid next to it and a full-width danger button, the one
    // action that aborts a run is the one worth the extra width.
    m_stopButton = makeActionButton(3, 0, tr("Stop / Reset"), Glyph::Stop,
                             tr("Soft-reset the controller and drop the job it was given"),
                             true, 2);
    connect(m_stopButton, &QToolButton::clicked, this, &MachineBottomPanel::stopRequested);

    for (int c = 0; c < 2; ++c) grid->setColumnStretch(c, 1);
    layout->addLayout(grid);
    layout->addStretch();
    return group;
}

void MachineBottomPanel::showMachineMenu()
{
    m_machineMenu->clear();
    if (m_profiles.empty()) {
        QAction* empty = m_machineMenu->addAction(tr("No machines registered"));
        empty->setEnabled(false);
    }
    for (const MachineProfile& profile : m_profiles) {
        QAction* action = m_machineMenu->addAction(profile.name);
        action->setCheckable(true);
        action->setChecked(profile.id == m_profile.id);
        const MachineId id = profile.id;
        connect(action, &QAction::triggered, this, [this, id]() {
            if (id != m_profile.id) emit machineSelected(id);
        });
    }
    m_machineMenu->addSeparator();
    QAction* manage = m_machineMenu->addAction(tr("Machine Manager…"));
    connect(manage, &QAction::triggered,
            this, &MachineBottomPanel::manageMachinesRequested);
    m_machineMenu->exec(m_selector->mapToGlobal(QPoint(0, m_selector->height())));
}

units::Micron MachineBottomPanel::jogStepUm() const
{
    const int index = m_stepGroup ? m_stepGroup->checkedId() : kDefaultJogStepIndex;
    const std::size_t clamped = index < 0 || index >= static_cast<int>(kJogSteps.size())
        ? static_cast<std::size_t>(kDefaultJogStepIndex) : static_cast<std::size_t>(index);
    return units::mmToUm(kJogSteps[clamped]);
}

double MachineBottomPanel::jogSpeedMmPerMin() const
{
    return m_jogSpeedInput ? m_jogSpeedInput->value() : kDefaultJogSpeedMmPerMin;
}

void MachineBottomPanel::requestJog(int xSteps, int ySteps, int zSteps)
{
    if (xSteps == 0 && ySteps == 0 && zSteps == 0) return;
    const units::Micron step = jogStepUm();
    emit jogRequested(xSteps * step, ySteps * step, zSteps * step, jogSpeedMmPerMin());
}

void MachineBottomPanel::setProfiles(const std::vector<MachineProfile>& profiles,
                                     MachineId selected)
{
    m_profiles = profiles;
    const auto it = std::find_if(m_profiles.begin(), m_profiles.end(),
        [selected](const MachineProfile& profile) { return profile.id == selected; });
    m_profile = it != m_profiles.end() ? *it : MachineProfile{};
    updateInformation();
}

void MachineBottomPanel::setConnectionState(ConnectionState state)
{
    m_connectionState = state;
    // The Zero button's availability follows the connection, so the row that
    // owns it has to be refreshed here as well.
    updatePlacement();
    if (state == ConnectionState::Disconnected) {
        // Nothing is reporting any more, and the last numbers are not where
        // the head is now.
        m_position.reset();
        m_zPosition.reset();
        m_status = MachineStatus{};
        updateReadout();
    }
    updateInformation();
    updateButtons();
}

void MachineBottomPanel::setLifecycleState(JobLifecycleState state)
{
    m_lifecycleState = state;
    updateStatusPill();
    updateButtons();
}

void MachineBottomPanel::setFirmwareInfo(const FirmwareInfo& info)
{
    m_firmware = info;
    updateInformation();
}

void MachineBottomPanel::setCapabilities(const ControllerCapabilities& capabilities)
{
    m_capabilities = capabilities;
    updateButtons();
}

void MachineBottomPanel::setMachineStatus(const MachineStatus& status)
{
    m_status = status;
    updateInformation();
    updateButtons();
}

void MachineBottomPanel::setPosition(geometry::PointUm position)
{
    m_position = position;
    updateReadout();
}

void MachineBottomPanel::setZPosition(units::Micron deviceZ)
{
    m_zPosition = deviceZ;
    updateReadout();
}

void MachineBottomPanel::updateReadout()
{
    const auto format = [](std::optional<units::Micron> value) {
        return value ? QLocale().toString(units::umToMm(*value), 'f', 2)
                     : QStringLiteral("—");
    };
    m_xValue->setValue(format(m_position ? std::optional(m_position->x) : std::nullopt));
    m_yValue->setValue(format(m_position ? std::optional(m_position->y) : std::nullopt));
    m_zValue->setValue(format(m_zPosition));
}

void MachineBottomPanel::updateInformation()
{
    const bool hasMachine = m_profile.id != kInvalidMachineId;
    if (m_calibrateButton) {
        const bool needsCal = machine::calibration::requiresCalibration(m_profile);
        m_calibrateButton->setText(needsCal ? tr("Calibrate (Required)") : tr("Calibrate"));
        m_calibrateButton->setToolTip(needsCal
            ? tr("Run Machine Calibration before burning or test-firing this machine")
            : tr("Verify axis directions, homing, and laser settings"));
    }
    const QString dash = QStringLiteral("—");

    QString controller = QStringLiteral("%1 %2").arg(m_firmware.name, m_firmware.version).trimmed();
    if (controller.isEmpty() && hasMachine) {
        controller = m_profile.backendModel.isEmpty()
            ? m_profile.backendId.toUpper() : m_profile.backendModel;
    }
    m_controllerValue->setText(controller.isEmpty() ? dash : controller);
    m_portValue->setText(hasMachine ? transportLabel(m_profile) : dash);
    m_baudValue->setText(hasMachine && m_profile.transport.kind == TransportKind::Serial
        ? QString::number(m_profile.transport.baudRate) : dash);
    m_workAreaValue->setText(hasMachine
        ? tr("%1 × %2 mm")
            .arg(QLocale().toString(units::umToMm(m_profile.hardware.bed.widthUm), 'g', 5))
            .arg(QLocale().toString(units::umToMm(m_profile.hardware.bed.heightUm), 'g', 5))
        : dash);
    m_laserValue->setText(hasMachine ? laserLabel(m_profile) : dash);
    m_stateValue->setText(m_connectionState == ConnectionState::Disconnected
        ? dash : statusMajorLabel(m_status.major));

    QColor dot = ThemeManager::instance()->current()->colorTextDisabled;
    if (m_connectionState != ConnectionState::Disconnected) dot = stateColor();
    m_selector->setMachine(
        hasMachine ? m_profile.name : tr("No machine selected"),
        hasMachine && !m_profile.hardware.model.isEmpty()
            ? QStringLiteral("· %1").arg(m_profile.hardware.model) : QString(),
        dot);
    m_selector->setEnabled(!m_profiles.empty());

    const bool disconnected = m_connectionState == ConnectionState::Disconnected;
    m_connectButton->setText(disconnected ? tr("Connect") : tr("Disconnect"));
    m_connectButton->setProperty("primary", disconnected);
    m_connectButton->setIcon(machineIcon(Glyph::Link));
    m_connectButton->setEnabled(hasMachine);
    m_connectButton->style()->unpolish(m_connectButton);
    m_connectButton->style()->polish(m_connectButton);
    updateStatusPill();
}

QColor MachineBottomPanel::stateColor() const
{
    const Theme* theme = ThemeManager::instance()->current();
    if (m_connectionState == ConnectionState::Disconnected)
        return theme->colorTextDisabled;
    if (m_status.major == MachineStatus::Major::Alarm)
        return theme->colorDanger;
    if (m_lifecycleState == JobLifecycleState::Running
        || m_lifecycleState == JobLifecycleState::Paused)
        return theme->colorOperationAccent;
    if (m_connectionState == ConnectionState::Ready)
        return theme->colorSuccess;
    return theme->colorWarning;
}

void MachineBottomPanel::updateStatusPill()
{
    QString label;
    switch (m_connectionState) {
        case ConnectionState::Disconnected: label = tr("Disconnected"); break;
        case ConnectionState::Connecting:   label = tr("Connecting…"); break;
        case ConnectionState::Connected:    label = tr("Connected"); break;
        case ConnectionState::Validating:   label = tr("Validating…"); break;
        case ConnectionState::Ready:
            label = m_lifecycleState == JobLifecycleState::Running
                    || m_lifecycleState == JobLifecycleState::Paused
                ? tr("Burning · %1").arg(statusMajorLabel(m_status.major))
                : tr("Connected · %1").arg(statusMajorLabel(m_status.major));
            break;
    }
    if (m_connectionState != ConnectionState::Disconnected
        && m_status.major == MachineStatus::Major::Alarm) {
        label = m_status.minor.isEmpty() ? tr("Alarm") : tr("Alarm · %1").arg(m_status.minor);
    }
    m_statusPill->setState(label, stateColor(),
                           m_connectionState == ConnectionState::Disconnected);
}

void MachineBottomPanel::updateButtons()
{
    // The session refuses manual commands while a job owns the channel --
    // the line would land outside the character-counting window and corrupt
    // the job's accounting. Disabling them here only stops the UI from
    // offering what would be dropped.
    // Planning and Compiling count as in flight too: the job is being
    // prepared on MachineController's worker, and a Frame (or a Home) pressed
    // in that window asks it to plan something else -- which would supersede
    // the run the operator is already waiting on.
    const bool jobInFlight = m_lifecycleState == JobLifecycleState::Running
        || m_lifecycleState == JobLifecycleState::Paused
        || m_lifecycleState == JobLifecycleState::Queued
        || m_lifecycleState == JobLifecycleState::Planning
        || m_lifecycleState == JobLifecycleState::Compiling;
    const bool manualOk = m_connectionState == ConnectionState::Ready && !jobInFlight;
    for (QAbstractButton* button : m_manualButtons)
        button->setEnabled(manualOk);
    if (m_homeButton) {
        const bool homingSupported = m_capabilities.homing;
        m_homeButton->setEnabled(manualOk && homingSupported);
        m_homeButton->setToolTip(homingSupported
            ? tr("Run the controller's homing cycle")
            : tr("Homing is not supported or is disabled on this machine"));
    }
    if (m_stopButton)
        m_stopButton->setEnabled(m_connectionState != ConnectionState::Disconnected);
    if (m_jogSpeedInput)
        m_jogSpeedInput->setEnabled(manualOk);
    if (m_continuousJog)
        m_continuousJog->setEnabled(manualOk);
    if (m_stepGroup) {
        for (QAbstractButton* button : m_stepGroup->buttons())
            button->setEnabled(manualOk);
    }
}

void MachineBottomPanel::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral(
        "QWidget#MachineBottomPanel, QWidget#machinePanelHeader,"
        " QWidget#machinePanelBody, QWidget#machinePanelInfoColumn,"
        " QWidget#machinePanelControlsColumn, QScrollArea#machinePanelScroll,"
        " QScrollArea#machinePanelScroll > QWidget > QWidget {"
        "  background: %1; border: none;"
        "}"
        "QWidget#machinePanelHeader { border-bottom: 1px solid %2; }"
        "QWidget#machinePanelInfoColumn { border-right: 1px solid %2; }"
        "QLabel#machinePanelTitle { color: %3; font-family: '%4'; font-size: %5px; font-weight: 600; }"
        "QLabel#machinePanelSection {"
        "  color: %6; font-family: '%4'; font-size: %7px; font-weight: 600;"
        "}"
        "QLabel#machinePanelFieldLabel { color: %6; font-family: '%4'; font-size: %7px; }"
        "QLabel#machinePanelFieldValue {"
        "  color: %8; font-family: '%4'; font-size: %9px; font-weight: 500;"
        "}"
        "QToolButton#machinePanelHeaderButton, QToolButton#machinePanelActionButton,"
        " QToolButton#machinePanelConnectButton {"
        "  background: %12; border: 1px solid %13; border-radius: %11px;"
        "  color: %8; font-family: '%4'; font-size: %9px; font-weight: 500;"
        "  padding: 0 10px; text-align: left;"
        "}"
        "QToolButton#machinePanelHeaderButton:hover, QToolButton#machinePanelActionButton:hover,"
        " QToolButton#machinePanelConnectButton:hover { background: %14; }"
        "QToolButton#machinePanelHeaderButton:pressed, QToolButton#machinePanelActionButton:pressed,"
        " QToolButton#machinePanelConnectButton:pressed { background: %15; }"
        "QToolButton#machinePanelHeaderButton:disabled, QToolButton#machinePanelActionButton:disabled,"
        " QToolButton#machinePanelConnectButton:disabled { color: %16; border-color: %2; }"
        "QToolButton#machinePanelConnectButton { padding: 0 8px; }"
        "QToolButton#machinePanelConnectButton[primary=\"true\"] {"
        "  background: %17; border-color: %17; color: %18; font-weight: 600;"
        "}"
        "QToolButton#machinePanelConnectButton[primary=\"true\"]:hover {"
        "  background: %19; border-color: %19;"
        "}"
        "QToolButton#machinePanelStopButton {"
        "  background: %20; border: 1px solid %21; border-radius: %11px;"
        "  color: %22; font-family: '%4'; font-size: %9px; font-weight: 600;"
        "  padding: 0 10px; text-align: left;"
        "}"
        "QToolButton#machinePanelStopButton:hover { background: %23; }"
        "QToolButton#machinePanelStopButton:disabled { color: %16; background: %12; border-color: %2; }"
        "QToolButton#machinePanelCloseButton {"
        "  background: transparent; border: none; border-radius: %11px; padding: 0;"
        "}"
        "QToolButton#machinePanelCloseButton:hover { background: %14; }"
        "QWidget#machinePanelSegmented {"
        "  background: %10; border: 1px solid %13; border-radius: %11px;"
        "}"
        "QToolButton#machinePanelSegment {"
        "  background: transparent; border: none; border-radius: %24px; padding: 0;"
        "  color: %6; font-family: '%4'; font-size: %7px; font-weight: 600;"
        "}"
        "QToolButton#machinePanelSegment:hover { background: %14; }"
        "QToolButton#machinePanelSegment:checked { background: %13; color: %3; }"
        "QToolButton#machinePanelSegment:disabled { color: %16; }"
        "QToolButton#machinePanelOriginDot {"
        "  background: %10; border: 1px solid %13; border-radius: 3px; padding: 0;"
        "}"
        "QToolButton#machinePanelOriginDot:hover { background: %14; }"
        "QToolButton#machinePanelOriginDot:checked { background: %17; border-color: %17; }"
        "QToolButton#machinePanelOriginDot:disabled { background: %1; border-color: %2; }"
        "QToolButton#machinePanelOriginDot:checked:disabled { background: %16; border-color: %16; }"
    )
        .arg(theme->colorSurface.name())                       // 1
        .arg(theme->colorBorder.name())                        // 2
        .arg(theme->colorTextBright.name())                    // 3
        .arg(theme->fontFamily)                                // 4
        .arg(theme->fontSizeLG)                                // 5
        .arg(theme->colorTextSecondary.name())                 // 6
        .arg(theme->fontSizeSM)                                // 7
        .arg(theme->colorTextPrimary.name())                   // 8
        .arg(theme->fontSizeMD)                                // 9
        .arg(theme->colorBackgroundTertiary.name())            // 10
        .arg(theme->radiusLG)                                  // 11
        .arg(theme->colorOperationCardSurface.name())          // 12
        .arg(theme->colorBorderLight.name())                   // 13
        .arg(theme->colorSurfaceHover.name())                  // 14
        .arg(theme->colorSurfacePressed.name())                // 15
        .arg(theme->colorTextDisabled.name())                  // 16
        .arg(theme->colorOperationAccent.name())               // 17
        .arg(theme->colorTextInverted.name())                  // 18
        .arg(theme->colorOperationAccentHover.name())          // 19
        .arg(theme->colorDanger.darker(220).name())            // 20
        .arg(theme->colorDanger.darker(160).name())            // 21
        .arg(theme->colorDanger.lighter(125).name())           // 22
        .arg(theme->colorDanger.darker(190).name())            // 23
        .arg(theme->radiusSM + 1));                            // 24
    updateInformation();
}
