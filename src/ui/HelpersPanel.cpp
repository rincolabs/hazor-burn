#include "HelpersPanel.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QAbstractButton>
#include <QEnterEvent>
#include <QFontMetrics>
#include <QGridLayout>
#include <QPainter>
#include <QPaintEvent>

#include <algorithm>
#include <vector>

namespace {

constexpr int kButtonWidth = 240;
constexpr int kButtonHeight = 76;
// One per row: this panel docks in the narrow right-hand column, beside
// Properties, not the wide bottom panel it used to live in.
constexpr int kColumns = 1;

} // namespace

// A helper is a card, not a toolbar button: it carries a name and the one line
// that says what it actually does to the document. Drawn rather than
// stylesheeted so the disabled state can dim both texts independently, and so
// the icon is a real vector at any DPI.
class HelperButton final : public QAbstractButton {
public:
    enum class Kind { Array, OffsetShapes, TestGrid };

    HelperButton(Kind kind, const QString& title, const QString& subtitle, QWidget* parent)
        : QAbstractButton(parent)
        , m_kind(kind)
        , m_subtitle(subtitle)
    {
        setText(title);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setFixedHeight(kButtonHeight);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAccessibleName(title);
        setToolTip(subtitle);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const bool on = isEnabled();
        QColor surface = theme->colorSurface;
        if (on && isDown())        surface = theme->colorSurfacePressed;
        else if (on && underMouse()) surface = theme->colorSurfaceHover;

        const QRectF card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(on ? theme->colorBorder : theme->colorBorderLight,
                            theme->borderThinWidth));
        painter.setBrush(surface);
        painter.drawRoundedRect(card, theme->radiusMD, theme->radiusMD);

        const QColor titleColor = on ? theme->colorTextPrimary : theme->colorTextDisabled;
        const QColor subColor = on ? theme->colorTextSecondary : theme->colorTextDisabled;

        const int pad = theme->spaceLG;
        const QRectF iconBox(card.left() + pad, card.top() + pad + 2, 20, 20);
        drawIcon(painter, iconBox, on ? theme->colorAccent : theme->colorTextDisabled);

        const double textLeft = iconBox.right() + theme->spaceMD;
        const double textWidth = card.right() - pad - textLeft;

        QFont titleFont = font();
        titleFont.setWeight(QFont::DemiBold);
        painter.setFont(titleFont);
        painter.setPen(titleColor);
        const QFontMetrics titleMetrics(titleFont);
        painter.drawText(QRectF(textLeft, card.top() + pad, textWidth,
                                titleMetrics.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, text());

        QFont subFont = font();
        subFont.setPointSizeF(std::max(7.0, font().pointSizeF() - 1.0));
        painter.setFont(subFont);
        painter.setPen(subColor);
        painter.drawText(QRectF(textLeft,
                                card.top() + pad + titleMetrics.height() + 1,
                                textWidth,
                                card.bottom() - pad
                                    - (card.top() + pad + titleMetrics.height())),
                         Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                         m_subtitle);

        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(theme->colorBorderFocus, theme->borderThinWidth));
            painter.drawRoundedRect(card.adjusted(1, 1, -1, -1),
                                    theme->radiusMD, theme->radiusMD);
        }
    }

    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }

private:
    void drawIcon(QPainter& painter, const QRectF& box, const QColor& color)
    {
        painter.save();
        painter.translate(box.topLeft());
        if (m_kind == Kind::Array) {
            // A 2x3 block of cells: the array as it reads on the sheet, with
            // the source cell filled so the picture says "this part, repeated".
            painter.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            const double w = 7.5;
            const double h = 5.5;
            const double gap = 2.0;
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 2; ++col) {
                    const QRectF cell(col * (w + gap), row * (h + gap), w, h);
                    painter.setBrush(row == 0 && col == 0 ? QBrush(color) : Qt::NoBrush);
                    painter.drawRect(cell);
                }
            }
        } else if (m_kind == Kind::OffsetShapes) {
            // The same picture as the path-offset toolbar icon: a dashed
            // outer contour grown around the solid shape it was offset from.
            painter.setPen(QPen(color, 1.2, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawRoundedRect(QRectF(0.5, 2.5, 19, 15), 3.5, 3.5);
            painter.setPen(QPen(color, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(QBrush(color, Qt::Dense4Pattern));
            painter.drawRoundedRect(QRectF(5, 6.5, 10, 7), 1.5, 1.5);
        } else {
            // A 2x3 block too, but every cell a different shade instead of
            // one filled source: the whole point of this matrix is that each
            // cell is a DIFFERENT recipe, which is exactly what tells it
            // apart from the Array icon above at a glance.
            painter.setPen(QPen(color, 1.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            const double w = 6.5;
            const double h = 5.0;
            const double gap = 1.5;
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 2; ++col) {
                    const QRectF cell(col * (w + gap), row * (h + gap), w, h);
                    QColor fill = color;
                    fill.setAlphaF(0.2f + 0.2f * (col + row));
                    painter.setBrush(fill);
                    painter.drawRect(cell);
                }
            }
        }
        painter.restore();
    }

    Kind m_kind;
    QString m_subtitle;
};

HelpersPanel::HelpersPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("HelpersPanel"));
    setAttribute(Qt::WA_StyledBackground, true);

    m_grid = new QGridLayout(this);

    m_arrayButton = new HelperButton(
        HelperButton::Kind::Array, tr("Array"),
        tr("Repeat the selection across the sheet, keeping its operations."),
        this);
    connect(m_arrayButton, &QAbstractButton::clicked,
            this, &HelpersPanel::arrayRequested);

    m_offsetButton = new HelperButton(
        HelperButton::Kind::OffsetShapes, tr("Offset Shapes"),
        tr("Add a contour at a fixed distance around the selected shapes."),
        this);
    connect(m_offsetButton, &QAbstractButton::clicked,
            this, &HelpersPanel::offsetShapesRequested);

    m_testGridButton = new HelperButton(
        HelperButton::Kind::TestGrid, tr("Material Test"),
        tr("Burn a matrix of cells, each a different speed/power/passes/interval pair."),
        this);
    connect(m_testGridButton, &QAbstractButton::clicked,
            this, &HelpersPanel::testGridRequested);

    // The grid is where the next ones land without the layout being rethought.
    const std::vector<HelperButton*> helpers{m_arrayButton, m_offsetButton, m_testGridButton};
    for (int i = 0; i < static_cast<int>(helpers.size()); ++i)
        m_grid->addWidget(helpers[i], i / kColumns, i % kColumns);

    m_rows = (static_cast<int>(helpers.size()) + kColumns - 1) / kColumns;
    m_grid->setRowStretch(m_rows, 1);
    // Stretch the button column itself (rather than a spare one beyond it) so
    // each card fills the panel's width, margins aside.
    for (int col = 0; col < kColumns; ++col)
        m_grid->setColumnStretch(col, 1);

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &HelpersPanel::applyTheme);
    applyTheme();
    setSelectionState(false, false, false);
}

QSize HelpersPanel::sizeHint() const
{
    return QSize(kColumns * (kButtonWidth + 12) + 24,
                 m_rows * (kButtonHeight + 12) + 36);
}

void HelpersPanel::setSelectionState(bool canArray, bool canOffset, bool canTestGrid)
{
    if (m_arrayButton) {
        m_arrayButton->setEnabled(canArray);
        m_arrayButton->setToolTip(
            canArray
                ? tr("Repeat the selection across the sheet, keeping its operations.")
                : tr("Select a part first — Array repeats what is selected."));
    }
    if (m_offsetButton) {
        m_offsetButton->setEnabled(canOffset);
        m_offsetButton->setToolTip(
            canOffset
                ? tr("Add a contour at a fixed distance around the selected shapes.")
                : tr("Select a vector shape first — Offset Shapes grows or shrinks its outline."));
    }
    if (m_testGridButton) {
        m_testGridButton->setEnabled(canTestGrid);
        m_testGridButton->setToolTip(
            canTestGrid
                ? tr("Burn a matrix of cells, each a different speed/power/passes/interval pair.")
                : tr("Open a document first — Material Test creates its own artwork."));
    }
}

void HelpersPanel::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    m_grid->setContentsMargins(theme->spaceXL, theme->spaceXL,
                               theme->spaceXL, theme->spaceXL);
    m_grid->setHorizontalSpacing(theme->spaceLG);
    m_grid->setVerticalSpacing(theme->spaceLG);
    update();
}
