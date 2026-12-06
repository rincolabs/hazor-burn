#include "OperationFlowPanel.hpp"

#include "operations/OperationLabels.hpp"
#include "presets/MaterialStore.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/IconUtils.hpp"
#include "ui/OperationCard.hpp"
#include "ui/presets/PanelMaterial.hpp"

#include <QAction>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QIconEngine>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {

constexpr int kHeaderHeight = 42;
constexpr int kBorderedButtonHeight = 33;
constexpr int kMenuButtonWidth = 26;
constexpr int kCloseButtonHeight = 31;
constexpr int kDropIndicatorWidth = 3;
// How close to a viewport edge the cursor has to get before the strip
// scrolls under the drag, and how far each tick scrolls it.
constexpr int kAutoScrollMargin = 56;
constexpr int kAutoScrollStepPx = 14;
constexpr int kAutoScrollIntervalMs = 16;

enum class HeaderIconKind {
    Add,
    Delete,
    Chevron,
    Frame,
    Preview,
    Burn,
    Collapse
};

class HeaderIconEngine final : public QIconEngine {
public:
    HeaderIconEngine(HeaderIconKind kind, bool inverted = false, bool secondary = false)
        : m_kind(kind)
        , m_inverted(inverted)
        , m_secondary(secondary)
    {
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        const QColor color = mode == QIcon::Disabled
            ? theme->colorTextDisabled
            : (m_inverted ? theme->colorTextInverted
                          : (m_secondary ? theme->colorTextSecondary : theme->colorTextPrimary));

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->translate(rect.topLeft());
        painter->scale(rect.width() / 14.0, rect.height() / 14.0);
        painter->setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);

        if (m_kind == HeaderIconKind::Add) {
            painter->drawLine(QPointF(7, 1.75), QPointF(7, 12.25));
            painter->drawLine(QPointF(1.75, 7), QPointF(12.25, 7));
        } else if (m_kind == HeaderIconKind::Delete) {
            painter->drawLine(QPointF(2.5, 4), QPointF(11.5, 4));
            painter->drawLine(QPointF(5, 2.2), QPointF(9, 2.2));
            painter->drawRoundedRect(QRectF(4, 4.5, 6, 7.5), 0.8, 0.8);
            painter->drawLine(QPointF(6, 6.5), QPointF(6, 10));
            painter->drawLine(QPointF(8, 6.5), QPointF(8, 10));
        } else if (m_kind == HeaderIconKind::Chevron) {
            painter->drawPolyline(QPolygonF{QPointF(3, 5), QPointF(7, 9), QPointF(11, 5)});
        } else if (m_kind == HeaderIconKind::Frame) {
            painter->drawPolyline(QPolygonF{QPointF(1.5, 4.5), QPointF(1.5, 1.5), QPointF(4.5, 1.5)});
            painter->drawPolyline(QPolygonF{QPointF(9.5, 1.5), QPointF(12.5, 1.5), QPointF(12.5, 4.5)});
            painter->drawPolyline(QPolygonF{QPointF(12.5, 9.5), QPointF(12.5, 12.5), QPointF(9.5, 12.5)});
            painter->drawPolyline(QPolygonF{QPointF(4.5, 12.5), QPointF(1.5, 12.5), QPointF(1.5, 9.5)});
        } else if (m_kind == HeaderIconKind::Preview) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(color);
            painter->drawPolygon(QPolygonF{QPointF(3, 1.8), QPointF(11.2, 7), QPointF(3, 12.2)});
        } else if (m_kind == HeaderIconKind::Burn) {
            painter->drawLine(QPointF(7, 1), QPointF(7, 4));
            painter->drawLine(QPointF(7, 10), QPointF(7, 13));
            painter->drawLine(QPointF(1, 7), QPointF(4, 7));
            painter->drawLine(QPointF(10, 7), QPointF(13, 7));
            painter->drawLine(QPointF(2.8, 2.8), QPointF(4.8, 4.8));
            painter->drawLine(QPointF(9.2, 9.2), QPointF(11.2, 11.2));
            painter->drawLine(QPointF(2.8, 11.2), QPointF(4.8, 9.2));
            painter->drawLine(QPointF(9.2, 4.8), QPointF(11.2, 2.8));
        } else {
            painter->drawPolyline(QPolygonF{QPointF(3, 5), QPointF(7, 9), QPointF(11, 5)});
        }
        painter->restore();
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
        return new HeaderIconEngine(m_kind, m_inverted, m_secondary);
    }

private:
    HeaderIconKind m_kind;
    bool m_inverted;
    bool m_secondary;
};

QIcon headerIcon(HeaderIconKind kind, bool inverted = false, bool secondary = false)
{
    return QIcon(new HeaderIconEngine(kind, inverted, secondary));
}

class OperationFlowHeaderIcon final : public QWidget {
public:
    explicit OperationFlowHeaderIcon(QWidget* parent)
        : QWidget(parent)
    {
        setFixedSize(16, 16);
        setAccessibleName(tr("Operation Flow"));
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

protected:
    void paintEvent(QPaintEvent*) override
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
};

} // namespace

OperationFlowPanel::OperationFlowPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("operationFlowPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setMinimumHeight(220);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setupUi();

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &OperationFlowPanel::applyTheme);
    connect(&MaterialStore::instance(), &MaterialStore::changed,
            this, &OperationFlowPanel::updateMaterialSelector);
    applyTheme();
}

QSize OperationFlowPanel::sizeHint() const
{
    return QSize(800, 398);
}

void OperationFlowPanel::setupUi()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("operationFlowHeader"));
    header->setFixedHeight(kHeaderHeight);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(12, 0, 8, 0);
    headerLayout->setSpacing(10);

    auto* routeIcon = new OperationFlowHeaderIcon(header);
    routeIcon->setToolTip(tr("Operation Flow"));
    headerLayout->addWidget(routeIcon);

    auto* titleLabel = new QLabel(tr("Operation Flow"), header);
    titleLabel->setObjectName(QStringLiteral("operationFlowTitle"));
    titleLabel->setFixedHeight(kBorderedButtonHeight);
    headerLayout->addWidget(titleLabel);

    m_summaryLabel = new QLabel(header);
    m_summaryLabel->setObjectName(QStringLiteral("operationFlowSummary"));
    m_summaryLabel->setFixedHeight(kBorderedButtonHeight);
    headerLayout->addWidget(m_summaryLabel);
    headerLayout->addStretch();

    auto* materialGroup = new QWidget(header);
    materialGroup->setObjectName(QStringLiteral("operationFlowMaterialGroup"));
    auto* materialGroupLayout = new QHBoxLayout(materialGroup);
    materialGroupLayout->setContentsMargins(0, 0, 0, 0);
    materialGroupLayout->setSpacing(0);

    auto* materialReadout = new QWidget(materialGroup);
    materialReadout->setObjectName(QStringLiteral("operationFlowMaterialReadout"));
    materialReadout->setAttribute(Qt::WA_StyledBackground, true);
    materialReadout->setFixedHeight(kBorderedButtonHeight);
    materialReadout->setToolTip(tr("Selected project material"));
    auto* materialReadoutLayout = new QHBoxLayout(materialReadout);
    materialReadoutLayout->setContentsMargins(10, 0, 10, 0);
    materialReadoutLayout->setSpacing(6);

    m_materialSwatch = new QWidget(materialReadout);
    m_materialSwatch->setObjectName(QStringLiteral("operationFlowMaterialSwatch"));
    m_materialSwatch->setFixedSize(12, 12);
    m_materialSwatch->setAttribute(Qt::WA_StyledBackground, true);
    materialReadoutLayout->addWidget(m_materialSwatch);

    m_materialNameLabel = new QLabel(tr("No material"), materialReadout);
    m_materialNameLabel->setObjectName(QStringLiteral("operationFlowMaterialName"));
    materialReadoutLayout->addWidget(m_materialNameLabel);

    m_materialSelectButton = new QToolButton(materialGroup);
    m_materialSelectButton->setObjectName(QStringLiteral("operationFlowMaterialSelectButton"));
    m_materialSelectButton->setText(tr("Select"));
    m_materialSelectButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_materialSelectButton->setFixedHeight(kBorderedButtonHeight);
    m_materialSelectButton->setCursor(Qt::PointingHandCursor);
    m_materialSelectButton->setToolTip(tr("Select project material"));
    connect(m_materialSelectButton, &QToolButton::clicked,
            this, &OperationFlowPanel::selectMaterialRequested);

    materialGroupLayout->addWidget(materialReadout);
    materialGroupLayout->addWidget(m_materialSelectButton);
    headerLayout->addWidget(materialGroup);

    auto* materialSeparator = new QWidget(header);
    materialSeparator->setObjectName(QStringLiteral("operationFlowHeaderSeparator"));
    materialSeparator->setFixedSize(1, 18);
    headerLayout->addWidget(materialSeparator);

    auto* addGroup = new QWidget(header);
    addGroup->setObjectName(QStringLiteral("operationFlowAddGroup"));
    auto* addGroupLayout = new QHBoxLayout(addGroup);
    addGroupLayout->setContentsMargins(0, 0, 0, 0);
    addGroupLayout->setSpacing(0);

    auto* headerAddButton = new QToolButton(addGroup);
    headerAddButton->setObjectName(QStringLiteral("operationFlowAddButton"));
    headerAddButton->setText(tr("Add"));
    headerAddButton->setIcon(headerIcon(HeaderIconKind::Add));
    headerAddButton->setIconSize(QSize(12, 12));
    headerAddButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    headerAddButton->setFixedHeight(kBorderedButtonHeight);
    headerAddButton->setToolTip(tr("Add operation"));

    auto* headerAddMenuButton = new QToolButton(addGroup);
    headerAddMenuButton->setObjectName(QStringLiteral("operationFlowAddMenuButton"));
    headerAddMenuButton->setIcon(headerIcon(HeaderIconKind::Chevron, false, true));
    headerAddMenuButton->setIconSize(QSize(10, 10));
    headerAddMenuButton->setFixedSize(kMenuButtonWidth, kBorderedButtonHeight);
    headerAddMenuButton->setPopupMode(QToolButton::InstantPopup);
    headerAddMenuButton->setMenu(buildOperationMenu(headerAddMenuButton));
    headerAddMenuButton->setToolTip(tr("Add operation by type"));
    headerAddMenuButton->setAccessibleName(tr("Add operation by type"));
    connect(headerAddButton, &QToolButton::clicked,
            headerAddMenuButton, &QToolButton::showMenu);
    addGroupLayout->addWidget(headerAddButton);
    addGroupLayout->addWidget(headerAddMenuButton);
    headerLayout->addWidget(addGroup);

    m_deleteButton = new QToolButton(header);
    m_deleteButton->setObjectName(QStringLiteral("operationFlowHeaderButton"));
    m_deleteButton->setText(tr("Delete"));
    m_deleteButton->setIcon(headerIcon(HeaderIconKind::Delete));
    m_deleteButton->setIconSize(QSize(13, 13));
    m_deleteButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_deleteButton->setFixedHeight(kBorderedButtonHeight);
    m_deleteButton->setToolTip(tr("Delete selected operation"));
    m_deleteButton->setEnabled(false);
    connect(m_deleteButton, &QToolButton::clicked, this, [this]() {
        if (m_selectedId != kInvalidOperationId)
            emit deleteOperationRequested(m_selectedId);
    });
    headerLayout->addWidget(m_deleteButton);

    auto* saveFlowButton = new QToolButton(header);
    saveFlowButton->setObjectName(QStringLiteral("operationFlowHeaderButton"));
    saveFlowButton->setText(tr("Save as Flow Preset\xE2\x80\xA6"));
    saveFlowButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    saveFlowButton->setFixedHeight(kBorderedButtonHeight);
    saveFlowButton->setToolTip(tr("Save the current chain, in its current order, as a reusable preset"));
    connect(saveFlowButton, &QToolButton::clicked, this, &OperationFlowPanel::saveFlowAsPresetRequested);
    headerLayout->addWidget(saveFlowButton);

    m_frameButton = new QToolButton(header);
    m_frameButton->setObjectName(QStringLiteral("operationFlowHeaderButton"));
    m_frameButton->setText(tr("Frame"));
    m_frameButton->setIcon(headerIcon(HeaderIconKind::Frame));
    m_frameButton->setIconSize(QSize(13, 13));
    m_frameButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_frameButton->setFixedHeight(kBorderedButtonHeight);
    connect(m_frameButton, &QToolButton::clicked,
            this, &OperationFlowPanel::frameRequested);
    headerLayout->addWidget(m_frameButton);

    auto* previewButton = new QToolButton(header);
    previewButton->setObjectName(QStringLiteral("operationFlowHeaderButton"));
    previewButton->setText(tr("Preview"));
    previewButton->setIcon(headerIcon(HeaderIconKind::Preview));
    previewButton->setIconSize(QSize(12, 12));
    previewButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    previewButton->setFixedHeight(kBorderedButtonHeight);
    connect(previewButton, &QToolButton::clicked,
            this, &OperationFlowPanel::previewRequested);
    headerLayout->addWidget(previewButton);

    auto* separator = new QWidget(header);
    separator->setObjectName(QStringLiteral("operationFlowHeaderSeparator"));
    separator->setFixedSize(1, 18);
    headerLayout->addWidget(separator);

    m_burnButton = new QToolButton(header);
    m_burnButton->setObjectName(QStringLiteral("operationFlowBurnButton"));
    m_burnButton->setText(tr("Burn"));
    m_burnButton->setIcon(headerIcon(HeaderIconKind::Burn, true));
    m_burnButton->setIconSize(QSize(13, 13));
    m_burnButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_burnButton->setFixedHeight(kBorderedButtonHeight);
    connect(m_burnButton, &QToolButton::clicked,
            this, &OperationFlowPanel::burnRequested);
    headerLayout->addWidget(m_burnButton);

    auto* closeButton = new QToolButton(header);
    closeButton->setObjectName(QStringLiteral("operationFlowCloseButton"));
    closeButton->setIcon(headerIcon(HeaderIconKind::Collapse, false, true));
    closeButton->setIconSize(QSize(12, 12));
    closeButton->setFixedSize(26, kCloseButtonHeight);
    closeButton->setToolTip(tr("Close panel"));
    closeButton->setAccessibleName(tr("Close panel"));
    connect(closeButton, &QToolButton::clicked,
            this, &OperationFlowPanel::closeRequested);
    headerLayout->addWidget(closeButton);
    root->addWidget(header);

    m_scroll = new QScrollArea(this);
    QScrollArea* scroll = m_scroll;
    scroll->setObjectName(QStringLiteral("operationFlowScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setAlignment(Qt::AlignLeft | Qt::AlignTop);

    m_stripContent = new QWidget(scroll);
    m_stripContent->setObjectName(QStringLiteral("operationFlowStrip"));
    m_stripContent->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding);
    m_stripLayout = new QHBoxLayout(m_stripContent);
    m_stripLayout->setContentsMargins(12, 12, 12, 12);
    m_stripLayout->setSpacing(8);
    m_stripLayout->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_stripLayout->setSizeConstraint(QLayout::SetMinimumSize);

    m_addButton = new QToolButton(m_stripContent);
    m_addButton->setObjectName(QStringLiteral("addOperationCard"));
    m_addButton->setToolTip(tr("Add operation"));
    m_addButton->setPopupMode(QToolButton::InstantPopup);
    m_addButton->setFixedSize(112, 321);
    m_addButton->setCursor(Qt::PointingHandCursor);

    // QToolButton's native icon-under-text layout pins the icon near the top
    // of the button and only centers the text in what's left below it -- fine
    // for a toolbar button, wrong for a card-sized placeholder. Laid out
    // ourselves instead, as a block centered in the card; the children are
    // click-through so the button underneath still opens the menu.
    auto* addIcon = new QLabel(m_addButton);
    addIcon->setPixmap(makeIcon(QStringLiteral(":/icons/ui-add.png")).pixmap(QSize(38, 38)));
    addIcon->setAlignment(Qt::AlignCenter);
    addIcon->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    auto* addLabel = new QLabel(tr("Add operation"), m_addButton);
    addLabel->setAlignment(Qt::AlignCenter);
    addLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    auto* addContent = new QVBoxLayout(m_addButton);
    addContent->setContentsMargins(8, 8, 8, 8);
    addContent->setSpacing(12);
    addContent->addStretch(1);
    addContent->addWidget(addIcon, 0, Qt::AlignHCenter);
    addContent->addWidget(addLabel, 0, Qt::AlignHCenter);
    addContent->addStretch(1);

    m_addButton->setMenu(buildOperationMenu(m_addButton));
    m_stripLayout->addWidget(m_addButton);

    // Where the dragged card would land. Outside the layout on purpose: it
    // is positioned in the gap between two cards and must not push them.
    m_dropIndicator = new QWidget(m_stripContent);
    m_dropIndicator->setObjectName(QStringLiteral("operationFlowDropIndicator"));
    m_dropIndicator->setAttribute(Qt::WA_StyledBackground, true);
    m_dropIndicator->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_dropIndicator->hide();

    // The ONE drop target of the strip. The cards accept no drops
    // themselves, so Qt walks up to this widget wherever the cursor is --
    // which is also what keeps a card's sliders, fields and toggles out of
    // the gesture entirely.
    m_stripContent->setAcceptDrops(true);
    m_stripContent->installEventFilter(this);

    m_autoScrollTimer = new QTimer(this);
    m_autoScrollTimer->setInterval(kAutoScrollIntervalMs);
    connect(m_autoScrollTimer, &QTimer::timeout, this, [this]() {
        QScrollBar* bar = m_scroll->horizontalScrollBar();
        const int before = bar->value();
        bar->setValue(before + m_autoScrollStep);
        if (bar->value() == before)
            return; // already at the end; nothing moved under the cursor
        updateDropFeedback(m_stripContent->mapFromGlobal(QCursor::pos()));
    });

    scroll->setWidget(m_stripContent);
    root->addWidget(scroll, 1);
}

// ─────────────────────────────────────────────────────────────────────────
// Card reorder drag. The strip's left-to-right order IS the execution
// order (Document::operations), so a drop is relayed as
// moveOperationRequested -> ImageController::reorderOperation -> a Command,
// exactly like the move earlier/later actions. This panel never reorders
// m_operations itself; the next refresh() is what moves the cards.
// ─────────────────────────────────────────────────────────────────────────
bool OperationFlowPanel::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != m_stripContent)
        return QWidget::eventFilter(watched, event);

    switch (event->type()) {
        case QEvent::DragEnter: {
            auto* drag = static_cast<QDragEnterEvent*>(event);
            const OperationId id = OperationCard::draggedOperationId(drag->mimeData());
            if (cardIndexOf(id) < 0)
                return false; // not one of our cards -- let it be refused
            m_draggedId = id;
            drag->setDropAction(Qt::MoveAction);
            drag->accept();
            updateDropFeedback(drag->position().toPoint());
            return true;
        }
        case QEvent::DragMove: {
            auto* drag = static_cast<QDragMoveEvent*>(event);
            if (m_draggedId == kInvalidOperationId)
                return false;
            drag->setDropAction(Qt::MoveAction);
            drag->accept();
            const QPoint position = drag->position().toPoint();
            updateDropFeedback(position);
            updateAutoScroll(position);
            return true;
        }
        case QEvent::DragLeave:
            hideDropIndicator();
            return true;
        case QEvent::Drop: {
            auto* drop = static_cast<QDropEvent*>(event);
            const OperationId id = m_draggedId;
            const int from = cardIndexOf(id);
            const int gap = dropGapAt(drop->position().toPoint().x());
            hideDropIndicator();
            if (from < 0)
                return false;
            drop->setDropAction(Qt::MoveAction);
            drop->accept();
            // A gap to the RIGHT of the dragged card closes behind it, so
            // the landing index is one less than the gap it was dropped in.
            const int to = gap > from ? gap - 1 : gap;
            if (to == from)
                return true;
            // Deferred past the drag: this is delivered from inside
            // QDrag::exec()'s own event loop, and the reorder it asks for
            // ends up deleting or re-laying-out the card that is still on
            // that stack. Same reason the delete/move actions defer.
            QTimer::singleShot(0, this, [this, from, to]() {
                emit moveOperationRequested(from, to);
            });
            return true;
        }
        default:
            break;
    }
    return QWidget::eventFilter(watched, event);
}

int OperationFlowPanel::cardIndexOf(OperationId id) const
{
    if (id == kInvalidOperationId)
        return -1;
    for (std::size_t i = 0; i < m_cards.size(); ++i) {
        if (m_cards[i]->operationId() == id)
            return static_cast<int>(i);
    }
    return -1;
}

int OperationFlowPanel::dropGapAt(int stripX) const
{
    for (std::size_t i = 0; i < m_cards.size(); ++i) {
        const OperationCard* card = m_cards[i];
        if (stripX < card->x() + card->width() / 2)
            return static_cast<int>(i);
    }
    return static_cast<int>(m_cards.size());
}

void OperationFlowPanel::updateDropFeedback(const QPoint& stripPosition)
{
    const int from = cardIndexOf(m_draggedId);
    if (from < 0 || m_cards.empty()) {
        m_dropIndicator->hide();
        return;
    }

    const int gap = dropGapAt(stripPosition.x());
    // Both gaps adjacent to the dragged card would leave the sequence
    // exactly as it is; showing a line there would promise a change the
    // drop does not make.
    if (gap == from || gap == from + 1) {
        m_dropIndicator->hide();
        return;
    }

    const int spacing = m_stripLayout->spacing();
    const OperationCard* reference = gap < static_cast<int>(m_cards.size())
        ? m_cards[static_cast<std::size_t>(gap)] : m_cards.back();
    const int edge = gap < static_cast<int>(m_cards.size())
        ? reference->x() : reference->x() + reference->width();
    const int x = edge + (gap < static_cast<int>(m_cards.size()) ? -spacing : spacing) / 2
        - kDropIndicatorWidth / 2;
    m_dropIndicator->setGeometry(x, reference->y(), kDropIndicatorWidth, reference->height());
    m_dropIndicator->show();
    m_dropIndicator->raise();
}

void OperationFlowPanel::hideDropIndicator()
{
    m_draggedId = kInvalidOperationId;
    m_autoScrollStep = 0;
    m_autoScrollTimer->stop();
    m_dropIndicator->hide();
}

void OperationFlowPanel::updateAutoScroll(const QPoint& stripPosition)
{
    const QPoint viewportPosition = m_stripContent->mapTo(m_scroll->viewport(), stripPosition);
    const int width = m_scroll->viewport()->width();
    if (viewportPosition.x() < kAutoScrollMargin)
        m_autoScrollStep = -kAutoScrollStepPx;
    else if (viewportPosition.x() > width - kAutoScrollMargin)
        m_autoScrollStep = kAutoScrollStepPx;
    else
        m_autoScrollStep = 0;

    if (m_autoScrollStep == 0)
        m_autoScrollTimer->stop();
    else if (!m_autoScrollTimer->isActive())
        m_autoScrollTimer->start();
}

// One entry per PROCESS, with Engrave's four strategies as a submenu rather
// than as four sibling entries: the three processes are what the user is
// choosing between, and the mode stays switchable on the card afterwards --
// the submenu only saves the second step when they already know which
// engraving they want.
QMenu* OperationFlowPanel::buildOperationMenu(QWidget* parent)
{
    auto* menu = new QMenu(parent);
    for (OperationProcess process : allOperationProcesses()) {
        const std::vector<OperationMode>& modes = selectableOperationModes(process);
        if (modes.size() == 1) {
            QAction* action = menu->addAction(operations::processLabel(process));
            const OperationMode mode = modes.front();
            connect(action, &QAction::triggered, this, [this, process, mode]() {
                emit createOperationRequested(process, mode);
            });
            continue;
        }
        QMenu* submenu = menu->addMenu(operations::processLabel(process));
        for (OperationMode mode : modes) {
            QAction* action = submenu->addAction(operations::modeLabel(mode));
            connect(action, &QAction::triggered, this, [this, process, mode]() {
                emit createOperationRequested(process, mode);
            });
        }
    }
    menu->addSeparator();
    QAction* presetAction = menu->addAction(tr("From Preset\xE2\x80\xA6"));
    connect(presetAction, &QAction::triggered, this, &OperationFlowPanel::createOperationFromPresetRequested);
    QAction* flowAction = menu->addAction(tr("From Flow Preset\xE2\x80\xA6"));
    connect(flowAction, &QAction::triggered, this, &OperationFlowPanel::applyFlowPresetRequested);
    return menu;
}

void OperationFlowPanel::setActionAvailability(bool frameEnabled, bool burnEnabled)
{
    if (m_frameButton)
        m_frameButton->setEnabled(frameEnabled);
    if (m_burnButton)
        m_burnButton->setEnabled(burnEnabled);
}

void OperationFlowPanel::setSelectedMaterial(std::uint64_t materialId)
{
    if (m_materialId == materialId)
        return;
    m_materialId = materialId;
    updateMaterialSelector();
}

void OperationFlowPanel::updateMaterialSelector()
{
    if (!m_materialNameLabel || !m_materialSwatch)
        return;
    const Theme* theme = ThemeManager::instance()->current();
    const Material* material = MaterialStore::instance().byId(m_materialId);
    if (material) {
        const presetui::MaterialVisual visual = presetui::materialVisualFor(*material);
        m_materialNameLabel->setText(presetui::formatMaterialLabel(*material));
        m_materialNameLabel->setStyleSheet(
            QStringLiteral("color: %1;").arg(theme->colorTextPrimary.name()));
        m_materialSwatch->setStyleSheet(QStringLiteral(
            "background: %1; border: 1px solid %2; border-radius: 3px;")
            .arg(visual.swatchColor.name(), theme->colorBorder.name()));
    } else {
        m_materialNameLabel->setText(tr("No material"));
        m_materialNameLabel->setStyleSheet(
            QStringLiteral("color: %1;").arg(theme->colorTextSecondary.name()));
        m_materialSwatch->setStyleSheet(QStringLiteral(
            "background: %1; border: 1px solid %2; border-radius: 3px;")
            .arg(theme->colorSurfaceDark.name(), theme->colorBorderLight.name()));
    }
}

void OperationFlowPanel::refresh(const std::vector<Operation>& operations,
                                 std::uint64_t camGeneration)
{
    if (camGeneration == m_camGeneration)
        return;

    bool sequenceChanged = operations.size() != m_operations.size();
    if (!sequenceChanged) {
        for (std::size_t i = 0; i < operations.size(); ++i) {
            if (operations[i].id != m_operations[i].id) {
                sequenceChanged = true;
                break;
            }
        }
    }
    // A pure reorder -- the same operations in a new sequence -- is the
    // common case now that the cards are draggable, and it needs no new
    // card: the existing widgets are re-laid-out in place.
    bool sameOperations = sequenceChanged && operations.size() == m_operations.size();
    if (sameOperations) {
        std::vector<OperationId> before;
        std::vector<OperationId> after;
        before.reserve(m_operations.size());
        after.reserve(operations.size());
        for (const Operation& operation : m_operations) before.push_back(operation.id);
        for (const Operation& operation : operations) after.push_back(operation.id);
        std::sort(before.begin(), before.end());
        std::sort(after.begin(), after.end());
        sameOperations = before == after;
    }

    m_operations = operations;
    m_camGeneration = camGeneration;
    if (sameOperations)
        reorderCards();
    else if (sequenceChanged)
        rebuildCards();
    else {
        for (std::size_t i = 0; i < m_cards.size(); ++i) {
            m_cards[i]->setOperation(m_operations[i]);
        }
    }

    if (m_selectedId != kInvalidOperationId) {
        const bool selectedStillExists = std::any_of(
            m_operations.begin(), m_operations.end(),
            [this](const Operation& operation) { return operation.id == m_selectedId; });
        if (!selectedStillExists)
            m_selectedId = kInvalidOperationId;
    }
    if (m_selectedId == kInvalidOperationId && !m_operations.empty())
        m_selectedId = m_operations.front().id;

    const int enabledCount = static_cast<int>(std::count_if(
        m_operations.begin(), m_operations.end(),
        [](const Operation& operation) { return operation.enabled; }));
    m_summaryLabel->setText(tr("%1 operations · %2 enabled")
        .arg(m_operations.size()).arg(enabledCount));
    updateSelection();
}

void OperationFlowPanel::rebuildCards()
{
    for (OperationCard* card : m_cards) {
        m_stripLayout->removeWidget(card);
        delete card;
    }
    m_cards.clear();
    m_stripLayout->removeWidget(m_addButton);

    for (std::size_t i = 0; i < m_operations.size(); ++i) {
        auto* card = new OperationCard(m_stripContent);
        card->setOperation(m_operations[i]);
        connect(card, &OperationCard::selected, this, [this](OperationId id) {
            m_selectedId = id;
            updateSelection();
        });
        connect(card, &OperationCard::assignSelectedObjectsRequested,
                this, &OperationFlowPanel::assignSelectedObjectsRequested);
        connect(card, &OperationCard::moveEarlierRequested, this,
                [this](OperationId id) {
            QTimer::singleShot(0, this, [this, id]() {
                const auto it = std::find_if(m_operations.begin(), m_operations.end(),
                    [id](const Operation& operation) { return operation.id == id; });
                if (it == m_operations.end())
                    return;
                const int index = static_cast<int>(std::distance(m_operations.begin(), it));
                if (index > 0)
                    emit moveOperationRequested(index, index - 1);
            });
        });
        connect(card, &OperationCard::moveLaterRequested, this,
                [this](OperationId id) {
            QTimer::singleShot(0, this, [this, id]() {
                const auto it = std::find_if(m_operations.begin(), m_operations.end(),
                    [id](const Operation& operation) { return operation.id == id; });
                if (it == m_operations.end())
                    return;
                const int index = static_cast<int>(std::distance(m_operations.begin(), it));
                if (index + 1 < static_cast<int>(m_operations.size()))
                    emit moveOperationRequested(index, index + 1);
            });
        });
        connect(card, &OperationCard::deleteRequested, this,
                [this](OperationId id) {
            QTimer::singleShot(0, this, [this, id]() {
                emit deleteOperationRequested(id);
            });
        });
        connect(card, &OperationCard::enabledToggled,
                this, &OperationFlowPanel::enabledToggled);
        connect(card, &OperationCard::paramsChanged,
                this, &OperationFlowPanel::paramsChanged);
        connect(card, &OperationCard::modeChanged,
                this, &OperationFlowPanel::modeChanged);
        connect(card, &OperationCard::prepareImageRequested,
                this, &OperationFlowPanel::prepareImageRequested);
        connect(card, &OperationCard::settingsRequested,
                this, &OperationFlowPanel::settingsRequested);
        card->setOrderActionAvailability(i > 0, i + 1 < m_operations.size());
        m_cards.push_back(card);
        m_stripLayout->addWidget(card);
    }
    m_stripLayout->addWidget(m_addButton);
}

void OperationFlowPanel::reorderCards()
{
    std::vector<OperationCard*> ordered;
    ordered.reserve(m_operations.size());
    for (const Operation& operation : m_operations) {
        const int index = cardIndexOf(operation.id);
        if (index < 0) { // cannot happen: refresh() checked the id sets match
            rebuildCards();
            return;
        }
        ordered.push_back(m_cards[static_cast<std::size_t>(index)]);
    }

    for (OperationCard* card : m_cards)
        m_stripLayout->removeWidget(card);
    m_stripLayout->removeWidget(m_addButton);

    m_cards = std::move(ordered);
    for (std::size_t i = 0; i < m_cards.size(); ++i) {
        m_cards[i]->setOperation(m_operations[i]);
        m_cards[i]->setOrderActionAvailability(i > 0, i + 1 < m_operations.size());
        m_stripLayout->addWidget(m_cards[i]);
    }
    m_stripLayout->addWidget(m_addButton);
}

void OperationFlowPanel::updateSelection()
{
    for (OperationCard* card : m_cards)
        card->setSelected(card->operationId() == m_selectedId);
    if (m_deleteButton)
        m_deleteButton->setEnabled(m_selectedId != kInvalidOperationId);
}

void OperationFlowPanel::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral(
        "QWidget#operationFlowPanel, QWidget#operationFlowStrip,"
        " QScrollArea#operationFlowScroll, QScrollArea#operationFlowScroll > QWidget > QWidget {"
        "  background: %1; border: none;"
        "}"
        "QWidget#operationFlowHeader {"
        "  background: %14; border-bottom: 1px solid %2;"
        "}"
        "QLabel#operationFlowTitle { color: %3; font-size: %4px; font-weight: 600; }"
        "QLabel#operationFlowSummary { color: %5; font-size: %6px; }"
        "QToolButton#operationFlowHeaderButton, QToolButton#operationFlowAddButton,"
        " QToolButton#operationFlowAddMenuButton, QToolButton#operationFlowMaterialSelectButton {"
        "  height: 26px; background: %15; border: 1px solid %7;"
        "  border-radius: 5px; color: %3; font-size: %10px; font-weight: 500;"
        "  padding: 0 10px;"
        "}"
        "QToolButton#operationFlowHeaderButton:hover, QToolButton#operationFlowAddButton:hover,"
        " QToolButton#operationFlowAddMenuButton:hover, QToolButton#operationFlowMaterialSelectButton:hover { background: %16; }"
        "QToolButton#operationFlowHeaderButton:pressed, QToolButton#operationFlowAddButton:pressed,"
        " QToolButton#operationFlowAddMenuButton:pressed, QToolButton#operationFlowMaterialSelectButton:pressed { background: %11; }"
        "QToolButton#operationFlowHeaderButton:disabled, QToolButton#operationFlowAddButton:disabled,"
        " QToolButton#operationFlowAddMenuButton:disabled, QToolButton#operationFlowMaterialSelectButton:disabled { color: %17; }"
        "QWidget#operationFlowMaterialReadout {"
        "  background: %20; border: 1px solid %7; border-right: none;"
        "  border-top-left-radius: 5px; border-bottom-left-radius: 5px;"
        "}"
        "QLabel#operationFlowMaterialName {"
        "  background: transparent; border: none; font-size: %10px; font-weight: 500;"
        "}"
        "QToolButton#operationFlowMaterialSelectButton {"
        "  border-top-left-radius: 0; border-bottom-left-radius: 0;"
        "}"
        "QToolButton#operationFlowAddButton {"
        "  border-top-right-radius: 0; border-bottom-right-radius: 0; border-right: none;"
        "}"
        "QToolButton#operationFlowAddMenuButton {"
        "  min-width: 24px; max-width: 24px; padding: 0;"
        "  border-top-left-radius: 0; border-bottom-left-radius: 0;"
        "}"
        "QToolButton#operationFlowAddMenuButton::menu-indicator { image: none; width: 0; }"
        "QWidget#operationFlowHeaderSeparator { background: %7; }"
        "QToolButton#operationFlowBurnButton {"
        "  height: 26px; background: %12; border: 1px solid %12;"
        "  border-radius: 5px; color: %18; font-size: %10px; font-weight: 600;"
        "  padding: 0 14px;"
        "}"
        "QToolButton#operationFlowBurnButton:hover { background: %19; border-color: %19; }"
        "QToolButton#operationFlowBurnButton:pressed { background: %13; border-color: %13; }"
        "QToolButton#operationFlowBurnButton:disabled {"
        "  background: %15; border-color: %7; color: %17;"
        "}"
        "QToolButton#operationFlowCloseButton {"
        "  background: transparent; border: none; border-radius: 5px; padding: 0;"
        "}"
        "QToolButton#operationFlowCloseButton:hover { background: %16; }"
        "QToolButton#operationFlowCloseButton:pressed { background: %11; }"
        "QToolButton#addOperationCard {"
        "  background: transparent; border: 1px dashed %7; border-radius: %8px;"
        "  color: %9; font-size: %10px; padding: 0;"
        "}"
        "QToolButton#addOperationCard:hover {"
        "  background: %11; border-color: %19; color: %3;"
        "}"
        "QToolButton#addOperationCard:pressed { border-color: %13; }"
        "QToolButton#addOperationCard::menu-indicator { image: none; }"
        "QWidget#operationFlowDropIndicator { background: %12; border-radius: 1px; }"
    )
        .arg(theme->colorPanelBackground.name())
        .arg(theme->colorBorder.name())
        .arg(theme->colorTextPrimary.name())
        .arg(theme->fontSizeLG)
        .arg(theme->colorTextSecondary.name())
        .arg(theme->fontSizeSM)
        .arg(theme->colorBorderLight.name())
        .arg(theme->radiusLG)
        .arg(theme->colorTextSecondary.name())
        .arg(theme->fontSizeMD)
        .arg(theme->colorSurfaceHover.name())
        .arg(theme->colorOperationAccent.name())
        .arg(theme->colorOperationAccentPressed.name())
        .arg(theme->colorSurface.name())
        .arg(theme->colorOperationCardSurface.name())
        .arg(theme->colorSurfacePressed.name())
        .arg(theme->colorTextDisabled.name())
        .arg(theme->colorTextInverted.name())
        .arg(theme->colorOperationAccentHover.name())
        .arg(theme->colorSurfaceDark.name()));
    updateMaterialSelector();
}
