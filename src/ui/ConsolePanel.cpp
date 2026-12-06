#include "ConsolePanel.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QAbstractListModel>
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QDateTime>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIconEngine>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QVBoxLayout>

#include <QShowEvent>

#include <algorithm>
#include <array>
#include <climits>
#include <deque>

namespace {

constexpr int kHeaderHeight = 42;
constexpr int kHeaderButtonHeight = 33;
constexpr int kCommandBarHeight = 42;
// The view's cap. The LOG's capacity is DeviceConsoleLog's own, and the two
// are independent on purpose: the ring decides what is kept, this decides
// how many rows the view is asked to hold.
constexpr int kMaxLogEntries = 5000;
// 10 Hz. Faster buys nothing a person can read; slower starts to feel like
// the console is lagging rather than batching.
constexpr int kPullIntervalMs = 100;
// One line, exactly as the QTextEdit's block format used to set it. Fixed,
// which is what lets QListView::setUniformItemSizes() skip asking per row.
constexpr int kRowHeight = 19;
// The three columns, in the positions the document's tab stops put them:
// the timestamp at the left margin, the marker at 68 and the text at 90
// (or the marker at 0 and the text at 22 with timestamps off).
constexpr int kRowPaddingLeft = 12;
constexpr int kTimestampWidth = 68;
constexpr int kMarkerWidth = 22;

enum class ConsoleIconKind { Console, Clock, AutoScroll, Trash, Collapse, History };

class ConsoleIconEngine final : public QIconEngine {
public:
    explicit ConsoleIconEngine(ConsoleIconKind kind) : m_kind(kind) {}

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        const QColor color = mode == QIcon::Disabled
            ? theme->colorTextDisabled : theme->colorTextPrimary;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->translate(rect.topLeft());
        painter->scale(rect.width() / 14.0, rect.height() / 14.0);
        painter->setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);

        if (m_kind == ConsoleIconKind::Console) {
            painter->drawRoundedRect(QRectF(0.75, 1.75, 12.5, 10.5), 1.5, 1.5);
            painter->drawPolyline(QPolygonF{QPointF(3.5, 5), QPointF(5.5, 7), QPointF(3.5, 9)});
            painter->drawLine(QPointF(7, 9), QPointF(10.5, 9));
        } else if (m_kind == ConsoleIconKind::Clock) {
            painter->drawEllipse(QRectF(1.5, 1.5, 11, 11));
            painter->drawPolyline(QPolygonF{QPointF(7, 4), QPointF(7, 7), QPointF(9, 8.5)});
        } else if (m_kind == ConsoleIconKind::AutoScroll) {
            painter->drawLine(QPointF(7, 1.5), QPointF(7, 10.5));
            painter->drawPolyline(QPolygonF{QPointF(3.5, 7), QPointF(7, 10.5), QPointF(10.5, 7)});
            painter->drawLine(QPointF(2.5, 12.5), QPointF(11.5, 12.5));
        } else if (m_kind == ConsoleIconKind::Trash) {
            painter->drawLine(QPointF(2, 4), QPointF(12, 4));
            painter->drawLine(QPointF(5.5, 2.5), QPointF(8.5, 2.5));
            painter->drawPolygon(QPolygonF{QPointF(3.5, 4), QPointF(4.3, 12), QPointF(9.7, 12), QPointF(10.5, 4)});
        } else if (m_kind == ConsoleIconKind::Collapse) {
            painter->drawPolyline(QPolygonF{QPointF(3, 5), QPointF(7, 9), QPointF(11, 5)});
        } else {
            painter->drawArc(QRectF(2, 2, 10, 10), 35 * 16, 290 * 16);
            painter->drawPolyline(QPolygonF{QPointF(2, 1.5), QPointF(2, 4), QPointF(4.5, 4)});
            painter->drawPolyline(QPolygonF{QPointF(7, 4.5), QPointF(7, 7), QPointF(8.8, 8.2)});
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

    QIconEngine* clone() const override { return new ConsoleIconEngine(m_kind); }

private:
    ConsoleIconKind m_kind;
};

QIcon consoleIcon(ConsoleIconKind kind)
{
    return QIcon(new ConsoleIconEngine(kind));
}

class ConsoleHeaderIcon final : public QWidget {
public:
    explicit ConsoleHeaderIcon(QWidget* parent) : QWidget(parent)
    {
        setFixedSize(16, 16);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        ConsoleIconEngine(ConsoleIconKind::Console).paint(
            &painter, rect(), QIcon::Normal, QIcon::Off);
    }
};

class ConsolePromptIcon final : public QWidget {
public:
    explicit ConsolePromptIcon(QWidget* parent) : QWidget(parent)
    {
        setFixedSize(12, 12);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(theme->colorOperationAccent, 1.6,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF{QPointF(3, 2.5), QPointF(6.5, 6), QPointF(3, 9.5)});
    }
};

QColor messageColor(const Theme* theme, DeviceConsoleMessageKind kind)
{
    switch (kind) {
        case DeviceConsoleMessageKind::Sent: return theme->colorAccentHover;
        case DeviceConsoleMessageKind::Response: return theme->colorTextPrimary;
        case DeviceConsoleMessageKind::Info: return theme->colorTextSecondary;
        case DeviceConsoleMessageKind::Error: return theme->colorDangerHover;
    }
    return theme->colorTextPrimary;
}

QString messageMark(DeviceConsoleMessageKind kind)
{
    switch (kind) {
        case DeviceConsoleMessageKind::Sent: return QString::fromUtf8("›");
        case DeviceConsoleMessageKind::Response: return QString::fromUtf8("‹");
        case DeviceConsoleMessageKind::Info: return QString::fromUtf8("•");
        case DeviceConsoleMessageKind::Error: return QStringLiteral("!");
    }
    return QString();
}

} // namespace

// ONE ROW AS THE VIEW NEEDS IT, and still as UTF-8.
//
// Deliberately not decoded on the way in. Taking it from the log is then a
// refcount bump rather than a transcode, which is what keeps a filter
// change and showing the panel O(the rows on screen) instead of O(the 5000
// kept) -- the whole claim this rewrite rests on. The twenty rows actually
// drawn are decoded in the delegate, where the elide and the clock reading
// already happen.
struct ConsoleRow {
    qint64 timestampMs = 0;
    DeviceConsoleMessageKind kind = DeviceConsoleMessageKind::Info;
    QByteArray text;
};

// THE REASON THE CONSOLE IS NO LONGER A QTextDocument.
//
// A QTextEdit lays out every block it holds, and this one held up to 5000
// rich blocks with word wrap on. That made three ordinary interactions
// O(everything kept) instead of O(what is visible): showing the panel,
// switching the All/Sent/Responses/Errors filter, and toggling Timestamps
// each re-laid out the whole document for the twenty lines a person can
// see. A QListView with uniform item sizes asks the delegate only for the
// rows on screen, so all three became O(~20).
//
// Holds only the FILTERED rows. The alternative -- a complete history plus
// an index vector mapping filtered positions into it -- means every
// eviction shifts that vector; filtering on insert instead makes a filter
// change the one operation that costs a rebuild, and a rebuild is already
// what a filter change IS.
class ConsoleLogModel final : public QAbstractListModel {
public:
    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
        // The full line as the tooltip because the rows do not wrap: a long
        // notice is elided on screen and readable on hover.
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole)
            return QString::fromUtf8(m_rows[static_cast<size_t>(index.row())].text);
        return {};
    }

    const ConsoleRow& rowAt(int row) const { return m_rows[static_cast<size_t>(row)]; }

    void reset(std::vector<ConsoleRow>&& rows)
    {
        beginResetModel();
        m_rows.assign(std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        while (m_rows.size() > static_cast<size_t>(kMaxLogEntries)) m_rows.pop_front();
        endResetModel();
    }

    void append(std::vector<ConsoleRow>&& rows)
    {
        if (rows.empty()) return;
        const int first = rowCount();
        beginInsertRows(QModelIndex(), first, first + static_cast<int>(rows.size()) - 1);
        for (ConsoleRow& row : rows) m_rows.push_back(std::move(row));
        endInsertRows();
        trim();
    }

    void clear()
    {
        if (m_rows.empty()) return;
        beginResetModel();
        m_rows.clear();
        endResetModel();
    }

private:
    // Dropped from the FRONT, as a proper removal rather than a reset, so
    // the view keeps its scroll position and its selection instead of
    // jumping to the top every time the cap is reached.
    void trim()
    {
        const int excess = rowCount() - kMaxLogEntries;
        if (excess <= 0) return;
        beginRemoveRows(QModelIndex(), 0, excess - 1);
        m_rows.erase(m_rows.begin(), m_rows.begin() + excess);
        endRemoveRows();
    }

    std::deque<ConsoleRow> m_rows;
};

// Draws one row: timestamp, marker, text, in the Theme's colours. Replaces
// the three QTextCharFormats and the block format the document needed per
// entry -- a format object per line was the per-entry cost that mattered at
// 200 lines a second, and now there are no per-line objects at all.
//
// NOT word-wrapped, by design (fixed row height is what uniform item sizes
// need): a line longer than the panel is elided, with the whole of it on
// the tooltip.
class ConsoleEntryDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void setTimestampsVisible(bool visible) { m_timestamps = visible; }
    bool timestampsVisible() const { return m_timestamps; }

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override
    {
        // Width 0: QListView stretches a non-wrapping row to the viewport.
        return QSize(0, kRowHeight);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        // The only model this delegate is ever set on, and both live in
        // this file -- a role-based read would build three QVariants per
        // visible row per paint for the same answer.
        const auto* model = static_cast<const ConsoleLogModel*>(index.model());
        if (!model || index.row() < 0 || index.row() >= model->rowCount()) return;
        const ConsoleRow& row = model->rowAt(index.row());
        const Theme* theme = ThemeManager::instance()->current();

        painter->save();
        if (option.state & QStyle::State_Selected)
            painter->fillRect(option.rect, theme->colorTextSelection);

        const QColor color = messageColor(theme, row.kind);
        int x = option.rect.left() + kRowPaddingLeft;
        const int right = option.rect.right() - kRowPaddingLeft;

        if (m_timestamps) {
            painter->setFont(option.font);
            painter->setPen(theme->colorTextDisabled.lighter(125));
            painter->drawText(QRect(x, option.rect.top(), kTimestampWidth, option.rect.height()),
                              Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                              formatTime(row.timestampMs));
            x += kTimestampWidth;
        }

        QFont markerFont = option.font;
        markerFont.setWeight(QFont::DemiBold);
        painter->setFont(markerFont);
        painter->setPen(color);
        painter->drawText(QRect(x, option.rect.top(), kMarkerWidth, option.rect.height()),
                          Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                          messageMark(row.kind));
        x += kMarkerWidth;

        painter->setFont(option.font);
        const int width = right - x;
        if (width > 0) {
            const QFontMetrics metrics(option.font);
            painter->drawText(QRect(x, option.rect.top(), width, option.rect.height()),
                              Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                              metrics.elidedText(QString::fromUtf8(row.text),
                                                 Qt::ElideRight, width));
        }
        painter->restore();
    }

    // Consecutive lines almost always share a second, and resolving the
    // local time zone is the expensive half of this (it is why the log
    // stores epoch milliseconds in the first place -- see
    // DeviceConsoleLog::Event). So the last one is kept.
    QString formatTime(qint64 timestampMs) const
    {
        const qint64 second = timestampMs / 1000;
        if (second != m_cachedSecond) {
            m_cachedSecond = second;
            m_cachedTime = QDateTime::fromMSecsSinceEpoch(timestampMs)
                               .time().toString(QStringLiteral("HH:mm:ss"));
        }
        return m_cachedTime;
    }

private:
    bool m_timestamps = true;
    mutable qint64 m_cachedSecond = -1;
    mutable QString m_cachedTime;
};

ConsolePanel::ConsolePanel(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("ConsoleBottomPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setMinimumHeight(220);
    setupUi();
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &ConsolePanel::applyTheme);
    applyTheme();

    // The view's own clock, running whether or not the panel is on screen:
    // the error badge in the bottom bar is driven from here, and a tick
    // with nothing new costs one comparison.
    m_pullTimer.setInterval(kPullIntervalMs);
    connect(&m_pullTimer, &QTimer::timeout, this, &ConsolePanel::pullFromLog);
    m_pullTimer.start();
}

QSize ConsolePanel::sizeHint() const
{
    return QSize(800, 352);
}

void ConsolePanel::setupUi()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("consoleHeader"));
    header->setFixedHeight(kHeaderHeight);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(12, 0, 8, 0);
    headerLayout->setSpacing(10);

    headerLayout->addWidget(new ConsoleHeaderIcon(header));
    auto* title = new QLabel(tr("Console"), header);
    title->setObjectName(QStringLiteral("consoleTitle"));
    title->setFixedHeight(kHeaderButtonHeight);
    headerLayout->addWidget(title);
    m_summaryLabel = new QLabel(tr("No machine selected"), header);
    m_summaryLabel->setObjectName(QStringLiteral("consoleSummary"));
    m_summaryLabel->setFixedHeight(kHeaderButtonHeight);
    headerLayout->addWidget(m_summaryLabel);
    headerLayout->addStretch();

    auto* filters = new QWidget(header);
    filters->setObjectName(QStringLiteral("consoleFilters"));
    filters->setFixedHeight(kHeaderButtonHeight);
    auto* filterLayout = new QHBoxLayout(filters);
    filterLayout->setContentsMargins(2, 2, 2, 2);
    filterLayout->setSpacing(2);
    m_filterGroup = new QButtonGroup(this);
    m_filterGroup->setExclusive(true);
    const std::array<std::pair<Filter, QString>, 4> filterItems{{
        {Filter::All, tr("All")},
        {Filter::Sent, tr("Sent")},
        {Filter::Responses, tr("Responses")},
        {Filter::Errors, tr("Errors")},
    }};
    for (const auto& [filter, label] : filterItems) {
        auto* button = new QToolButton(filters);
        button->setObjectName(QStringLiteral("consoleFilterButton"));
        button->setText(label);
        button->setCheckable(true);
        button->setChecked(filter == Filter::All);
        button->setFixedHeight(kHeaderButtonHeight - 4);
        m_filterGroup->addButton(button, static_cast<int>(filter));
        filterLayout->addWidget(button);
    }
    connect(m_filterGroup, &QButtonGroup::idClicked, this,
            [this](int id) { setFilter(static_cast<Filter>(id)); });
    headerLayout->addWidget(filters);

    auto* separator = new QWidget(header);
    separator->setObjectName(QStringLiteral("consoleHeaderSeparator"));
    separator->setFixedSize(1, 18);
    headerLayout->addWidget(separator);

    const auto makeHeaderButton = [header](const QString& text, ConsoleIconKind icon) {
        auto* button = new QToolButton(header);
        button->setObjectName(QStringLiteral("consoleHeaderButton"));
        button->setText(text);
        button->setIcon(consoleIcon(icon));
        button->setIconSize(QSize(13, 13));
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setFixedHeight(kHeaderButtonHeight);
        return button;
    };

    m_timestampsButton = makeHeaderButton(tr("Timestamps"), ConsoleIconKind::Clock);
    m_timestampsButton->setCheckable(true);
    m_timestampsButton->setChecked(true);
    // A REPAINT, not a rebuild. The rows are unchanged -- only the column
    // the delegate draws first is -- and with the document this was a full
    // re-layout of every retained block.
    connect(m_timestampsButton, &QToolButton::toggled, this, [this](bool enabled) {
        m_logDelegate->setTimestampsVisible(enabled);
        m_logView->viewport()->update();
    });
    headerLayout->addWidget(m_timestampsButton);

    m_autoScrollButton = makeHeaderButton(tr("Auto-scroll"), ConsoleIconKind::AutoScroll);
    m_autoScrollButton->setCheckable(true);
    m_autoScrollButton->setChecked(true);
    connect(m_autoScrollButton, &QToolButton::toggled, this, [this](bool enabled) {
        if (enabled) m_logView->scrollToBottom();
    });
    headerLayout->addWidget(m_autoScrollButton);

    auto* clearButton = makeHeaderButton(tr("Clear"), ConsoleIconKind::Trash);
    connect(clearButton, &QToolButton::clicked, this, &ConsolePanel::clearLog);
    headerLayout->addWidget(clearButton);

    auto* closeButton = new QToolButton(header);
    closeButton->setObjectName(QStringLiteral("consoleCloseButton"));
    closeButton->setIcon(consoleIcon(ConsoleIconKind::Collapse));
    closeButton->setIconSize(QSize(12, 12));
    closeButton->setFixedSize(26, kHeaderButtonHeight - 2);
    closeButton->setToolTip(tr("Close panel"));
    closeButton->setAccessibleName(tr("Close panel"));
    connect(closeButton, &QToolButton::clicked, this, &ConsolePanel::closeRequested);
    headerLayout->addWidget(closeButton);
    root->addWidget(header);

    m_logStack = new QStackedWidget(this);
    m_logStack->setObjectName(QStringLiteral("consoleLogStack"));
    m_logModel = new ConsoleLogModel(this);
    m_logDelegate = new ConsoleEntryDelegate(this);
    m_logDelegate->setTimestampsVisible(true);
    m_logView = new QListView(m_logStack);
    m_logView->setObjectName(QStringLiteral("consoleLog"));
    m_logView->setModel(m_logModel);
    m_logView->setItemDelegate(m_logDelegate);
    m_logView->setFrameShape(QFrame::NoFrame);
    // THE WHOLE POINT: with every row the same height the view never asks
    // the delegate about a row that is not on screen, so 5000 entries cost
    // the same to show as 20.
    m_logView->setUniformItemSizes(true);
    m_logView->setWordWrap(false);
    m_logView->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_logView->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_logView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_logView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_logView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_logView->setContextMenuPolicy(Qt::CustomContextMenu);
    m_logView->installEventFilter(this);
    connect(m_logView, &QWidget::customContextMenuRequested,
            this, &ConsolePanel::showLogContextMenu);
    m_emptyLabel = new QLabel(tr("Console cleared · new messages will appear here"), m_logStack);
    m_emptyLabel->setObjectName(QStringLiteral("consoleEmpty"));
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    m_logStack->addWidget(m_logView);
    m_logStack->addWidget(m_emptyLabel);
    root->addWidget(m_logStack, 1);

    auto* commandBar = new QWidget(this);
    commandBar->setObjectName(QStringLiteral("consoleCommandBar"));
    commandBar->setFixedHeight(kCommandBarHeight);
    auto* commandLayout = new QHBoxLayout(commandBar);
    commandLayout->setContentsMargins(12, 0, 8, 0);
    commandLayout->setSpacing(8);
    commandLayout->addWidget(new ConsolePromptIcon(commandBar));

    m_commandEdit = new QLineEdit(commandBar);
    m_commandEdit->setObjectName(QStringLiteral("consoleCommandEdit"));
    m_commandEdit->setPlaceholderText(tr("Type a G-code or $ command  ·  ↑ ↓ history"));
    m_commandEdit->setFixedHeight(28);
    m_commandEdit->installEventFilter(this);
    connect(m_commandEdit, &QLineEdit::returnPressed,
            this, &ConsolePanel::sendCurrentCommand);
    connect(m_commandEdit, &QLineEdit::textEdited, this, [this]() {
        m_historyIndex = -1;
    });
    commandLayout->addWidget(m_commandEdit, 1);

    m_historyMenu = new QMenu(this);
    m_historyButton = new QToolButton(commandBar);
    m_historyButton->setObjectName(QStringLiteral("consoleHistoryButton"));
    m_historyButton->setIcon(consoleIcon(ConsoleIconKind::History));
    m_historyButton->setIconSize(QSize(13, 13));
    m_historyButton->setFixedSize(28, 28);
    m_historyButton->setPopupMode(QToolButton::InstantPopup);
    m_historyButton->setMenu(m_historyMenu);
    m_historyButton->setToolTip(tr("Command history"));
    m_historyButton->setAccessibleName(tr("Command history"));
    connect(m_historyMenu, &QMenu::aboutToShow, this, &ConsolePanel::rebuildHistoryMenu);
    commandLayout->addWidget(m_historyButton);

    m_sendButton = new QPushButton(commandBar);
    m_sendButton->setObjectName(QStringLiteral("consoleSendButton"));
    m_sendButton->setFixedHeight(28);
    auto* sendLayout = new QHBoxLayout(m_sendButton);
    sendLayout->setContentsMargins(12, 0, 12, 0);
    sendLayout->setSpacing(6);
    auto* sendLabel = new QLabel(tr("Send"), m_sendButton);
    sendLabel->setObjectName(QStringLiteral("consoleSendLabel"));
    auto* enterLabel = new QLabel(tr("Enter"), m_sendButton);
    enterLabel->setObjectName(QStringLiteral("consoleSendHint"));
    sendLayout->addWidget(sendLabel);
    sendLayout->addWidget(enterLabel);
    connect(m_sendButton, &QPushButton::clicked, this, &ConsolePanel::sendCurrentCommand);
    commandLayout->addWidget(m_sendButton);
    root->addWidget(commandBar);

    setCommandEnabled(false);
    updateLogPage();
}

void ConsolePanel::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral(
        "QWidget#ConsoleBottomPanel { background: %1; border: none; }"
        "QWidget#consoleHeader, QWidget#consoleCommandBar { background: %1; border: none; }"
        "QWidget#consoleHeader { border-bottom: 1px solid %2; }"
        "QWidget#consoleCommandBar { border-top: 1px solid %2; }"
        "QLabel#consoleTitle { color: %3; font-family: '%4'; font-size: %5px; font-weight: 600; }"
        "QLabel#consoleSummary, QLabel#consoleEmpty { color: %6; font-family: '%4'; font-size: %7px; }"
        "QWidget#consoleFilters { background: %8; border: 1px solid %9; border-radius: %10px; }"
        "QToolButton#consoleFilterButton { background: transparent; border: none; border-radius: %11px; color: %12; padding: 0 10px; font-family: '%4'; font-size: 11px; font-weight: 500; }"
        "QToolButton#consoleFilterButton:hover { background: %13; }"
        "QToolButton#consoleFilterButton:checked { background: %9; color: %3; }"
        "QWidget#consoleHeaderSeparator { background: %9; }"
        "QToolButton#consoleHeaderButton, QToolButton#consoleHistoryButton, QPushButton#consoleSendButton { background: %14; border: 1px solid %9; border-radius: %10px; color: %15; padding: 0 10px; font-family: '%4'; font-size: %16px; font-weight: 500; }"
        "QToolButton#consoleHeaderButton:hover, QToolButton#consoleHistoryButton:hover, QPushButton#consoleSendButton:hover { background: %13; }"
        "QToolButton#consoleHeaderButton:pressed, QToolButton#consoleHistoryButton:pressed, QPushButton#consoleSendButton:pressed { background: %17; }"
        "QToolButton#consoleHeaderButton:checked { background: %9; color: %3; }"
        "QToolButton#consoleHeaderButton:disabled, QToolButton#consoleHistoryButton:disabled, QPushButton#consoleSendButton:disabled { color: %18; background: %8; border-color: %2; }"
        "QLabel#consoleSendLabel { color: %15; font-family: '%4'; font-size: %16px; font-weight: 500; }"
        "QLabel#consoleSendHint { color: %6; font-family: '%4'; font-size: 10px; }"
        "QPushButton#consoleSendButton:disabled QLabel { color: %18; }"
        "QToolButton#consoleHistoryButton { padding: 0; }"
        "QToolButton#consoleCloseButton { background: transparent; border: none; border-radius: %10px; padding: 0; }"
        "QToolButton#consoleCloseButton:hover { background: %13; }"
        "QStackedWidget#consoleLogStack, QListView#consoleLog, QLabel#consoleEmpty { background: %19; border: none; }"
        // No font or colour here: the delegate paints every row itself, and
        // the font it uses is the view's own (set in applyTheme below), so a
        // second declaration of either is a second place to keep in step.
        "QListView#consoleLog { padding: 6px 0; }"
        "QLineEdit#consoleCommandEdit { background: %8; border: 1px solid %9; border-radius: %10px; color: %15; padding: 0 10px; font-family: '%4'; font-size: %16px; }"
        "QLineEdit#consoleCommandEdit:focus { border-color: %20; }"
        "QLineEdit#consoleCommandEdit:disabled { color: %18; border-color: %2; }"
    ).arg(theme->colorSurface.name(), theme->colorBorder.name(),
          theme->colorTextBright.name(), theme->fontFamily,
          QString::number(theme->fontSizeLG), theme->colorTextSecondary.name(),
          QString::number(theme->fontSizeSM), theme->colorBackgroundTertiary.name(),
          theme->colorBorderLight.name(), QString::number(theme->radiusLG),
          QString::number(theme->radiusMD), theme->colorTextPrimary.name(),
          theme->colorSurfaceHover.name(), theme->colorOperationCardSurface.name(),
          theme->colorTextPrimary.name(), QString::number(theme->fontSizeMD),
          theme->colorSurfacePressed.name(), theme->colorTextDisabled.name(),
          theme->colorSurfaceDark.name(), theme->colorBorderFocus.name()));

    // The delegate reads the Theme live in paint(), so a theme change is a
    // repaint rather than a redraw from the log -- and the rows the model
    // holds are theme-independent text. Only the font has to be pushed,
    // because it is what the view hands the delegate in the style option.
    QFont logFont(theme->fontFamily);
    logFont.setPixelSize(theme->fontSizeMD);
    m_logView->setFont(logFont);
    m_logView->viewport()->update();
}

void ConsolePanel::setMachineInfo(const MachineProfile& profile, const FirmwareInfo& firmware,
                                  ConnectionState state)
{
    m_summaryLabel->setText(connectionDescription(profile, firmware));

    if (m_seenConnectionState && state != m_lastConnectionState) {
        if (state == ConnectionState::Connecting || state == ConnectionState::Validating) {
            appendMessage(DeviceConsoleMessageKind::Info,
                          tr("Opening %1…").arg(connectionDescription(profile, {})));
        } else if (state == ConnectionState::Ready) {
            const QString controller = firmware.name.isEmpty()
                ? tr("controller")
                : QStringLiteral("%1 %2").arg(firmware.name, firmware.version).trimmed();
            appendMessage(DeviceConsoleMessageKind::Info,
                          tr("Connected · controller detected: %1").arg(controller));
        } else if (state == ConnectionState::Disconnected
                   && m_lastConnectionState != ConnectionState::Disconnected) {
            appendMessage(DeviceConsoleMessageKind::Info, tr("Disconnected"));
        }
    }
    m_seenConnectionState = true;
    m_lastConnectionState = state;
}

QString ConsolePanel::connectionDescription(const MachineProfile& profile,
                                            const FirmwareInfo& firmware) const
{
    if (profile.id == kInvalidMachineId)
        return tr("No machine selected");

    QString endpoint;
    switch (profile.transport.kind) {
        case TransportKind::Serial:
            endpoint = profile.transport.serialPort.isEmpty()
                ? tr("Serial")
                : QStringLiteral("%1 · %2 baud")
                    .arg(profile.transport.serialPort).arg(profile.transport.baudRate);
            break;
        case TransportKind::Tcp:
        case TransportKind::Udp:
            endpoint = QStringLiteral("%1:%2").arg(profile.transport.host).arg(profile.transport.port);
            break;
        case TransportKind::Usb: endpoint = tr("USB"); break;
        case TransportKind::Virtual: endpoint = tr("Virtual machine"); break;
    }

    const QString controller = QStringLiteral("%1 %2")
        .arg(firmware.name, firmware.version).trimmed();
    if (!controller.isEmpty())
        endpoint += QStringLiteral(" · ") + controller;
    if (endpoint.isEmpty())
        endpoint = profile.name.isEmpty() ? tr("No machine selected") : profile.name;
    return endpoint;
}

void ConsolePanel::setCommandEnabled(bool enabled)
{
    m_commandEdit->setEnabled(enabled);
    m_historyButton->setEnabled(enabled);
    m_sendButton->setEnabled(enabled);
}

void ConsolePanel::setConsoleLog(DeviceConsoleLog* log)
{
    if (m_log == log) return;
    m_log = log;
    // Start at the END of what is already there, not at the beginning:
    // attaching a view is not a reason to replay a log, and rebuildLog()
    // below draws the retained window anyway.
    m_cursor = m_log ? m_log->head() : 0;
    rebuildLog();
}

void ConsolePanel::appendMessage(DeviceConsoleMessageKind kind, const QString& text)
{
    if (text.isEmpty() || !m_log) return;
    m_log->push(kind, text);
    // Drawn by the next pull, with the device's own lines, in order. The
    // panel does not get a faster lane than the machine does.
}

// THE VIEW'S CLOCK. Everything the console costs happens here, at 10 Hz,
// on a batch -- never on the stack of the code that produced the line. See
// DeviceConsoleLog's header for what the other arrangement cost.
//
// AND NOTHING AT ALL WHILE THE PANEL IS CLOSED, which is most of the time.
// This used to call readFrom() first and check isVisible() afterwards, so a
// hidden console still copied every event the device produced -- a vector
// allocation and a batch of QStrings, ten times a second, to be dropped on
// the next line. pollSummary() is the whole question a closed panel has:
// one lock, two integers, no copies. The badge in the bottom bar is the
// only thing it still owes anyone.
void ConsolePanel::pullFromLog()
{
    if (!m_log) return;

    const DeviceConsoleLog::PollSummary summary = m_log->pollSummary();
    if (summary.errorCount != m_lastErrorCount) {
        m_lastErrorCount = summary.errorCount;
        emit errorCountChanged(m_lastErrorCount);
    }

    // The cursor is deliberately NOT advanced here: showEvent() rebuilds
    // from the log's retained window and resets it, so the stale value
    // cannot lose anything.
    if (!isVisible() || summary.head == m_cursor) return;

    quint64 lost = 0;
    appendBatch(m_log->readFrom(m_cursor, &lost), lost);
}

// One insertion for the whole batch, so the view relayouts and scrolls ONCE
// rather than per line.
void ConsolePanel::appendBatch(const std::vector<DeviceConsoleLog::Event>& events, quint64 lost)
{
    if (!m_logModel) return;
    if (events.empty() && lost == 0) return;

    std::vector<ConsoleRow> rows;
    rows.reserve(events.size() + 1);

    // A gap is reported, not hidden: the operator is looking at a log that
    // skips, and a console that pretends otherwise is worse than one that
    // admits it fell behind.
    if (lost > 0 && isVisibleForFilter(DeviceConsoleMessageKind::Info)) {
        rows.push_back(ConsoleRow{
            QDateTime::currentMSecsSinceEpoch(), DeviceConsoleMessageKind::Info,
            tr("… %n line(s) not shown (console fell behind)", nullptr,
               static_cast<int>(std::min<quint64>(lost, INT_MAX))).toUtf8()});
    }

    for (const DeviceConsoleLog::Event& event : events) {
        if (isVisibleForFilter(event.kind))
            rows.push_back(ConsoleRow{event.timestampMs, event.kind, event.text});
    }
    if (rows.empty()) return;

    m_logModel->append(std::move(rows));
    updateLogPage();
    if (m_autoScrollButton->isChecked()) m_logView->scrollToBottom();
}

void ConsolePanel::setFilter(Filter filter)
{
    if (m_filter == filter) return;
    m_filter = filter;
    rebuildLog();
}

bool ConsolePanel::isVisibleForFilter(DeviceConsoleMessageKind kind) const
{
    switch (m_filter) {
        case Filter::All: return true;
        case Filter::Sent: return kind == DeviceConsoleMessageKind::Sent;
        case Filter::Responses: return kind == DeviceConsoleMessageKind::Response;
        case Filter::Errors: return kind == DeviceConsoleMessageKind::Error;
    }
    return true;
}

// A FULL redraw, from the log. Only on things a user did (a filter change,
// the panel coming back on screen) -- never per line, which is what it used
// to be once the buffer filled, and no longer on a theme change either
// (applyTheme() repaints instead).
void ConsolePanel::rebuildLog()
{
    if (!m_logModel) return;
    if (!m_log) {
        m_logModel->clear();
        updateLogPage();
        return;
    }

    // Read the whole retained window AND its end cursor under one lock, so
    // lines pushed by the device thread right after the read are never skipped.
    quint64 cursor = 0;
    const std::vector<DeviceConsoleLog::Event> retained = m_log->readFrom(cursor, nullptr, 0);
    m_cursor = cursor;

    std::vector<ConsoleRow> rows;
    rows.reserve(retained.size());
    for (const DeviceConsoleLog::Event& event : retained) {
        if (isVisibleForFilter(event.kind))
            rows.push_back(ConsoleRow{event.timestampMs, event.kind, event.text});
    }
    m_logModel->reset(std::move(rows));
    updateLogPage();
    if (m_autoScrollButton->isChecked()) m_logView->scrollToBottom();
}

void ConsolePanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // pullFromLog() does not even read the log while the panel is hidden,
    // so the view is behind it by however long that was. Cheap now: the
    // model takes the retained window and the view lays out the twenty rows
    // it can show.
    rebuildLog();
}

void ConsolePanel::updateLogPage()
{
    const bool hasVisibleEntries = m_logModel->rowCount() > 0;
    m_logStack->setCurrentWidget(hasVisibleEntries ? static_cast<QWidget*>(m_logView)
                                                    : static_cast<QWidget*>(m_emptyLabel));
}

void ConsolePanel::clearLog()
{
    if (m_log)
        m_cursor = m_log->clear();
    m_logModel->clear();
    m_lastErrorCount = 0;
    emit errorCountChanged(0);
    updateLogPage();
}

// The lines the operator picked, in order, formatted the way they are drawn
// -- a console whose copy does not match what is on screen is one whose
// output cannot be pasted into a bug report.
void ConsolePanel::copySelection() const
{
    QModelIndexList selected = m_logView->selectionModel()->selectedIndexes();
    if (selected.isEmpty()) return;
    std::sort(selected.begin(), selected.end(),
              [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });

    const bool timestamps = m_logDelegate->timestampsVisible();
    QStringList lines;
    lines.reserve(selected.size());
    for (const QModelIndex& index : selected) {
        const ConsoleRow& row = m_logModel->rowAt(index.row());
        QString line;
        if (timestamps)
            line += m_logDelegate->formatTime(row.timestampMs) + QLatin1Char(' ');
        line += messageMark(row.kind) + QLatin1Char(' ') + QString::fromUtf8(row.text);
        lines.push_back(line);
    }
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void ConsolePanel::showLogContextMenu(const QPoint& position)
{
    QMenu menu(m_logView);
    QAction* copy = menu.addAction(tr("Copy"));
    copy->setShortcut(QKeySequence::Copy);
    copy->setEnabled(m_logView->selectionModel()->hasSelection());
    connect(copy, &QAction::triggered, this, &ConsolePanel::copySelection);
    QAction* selectAll = menu.addAction(tr("Select All"));
    selectAll->setEnabled(m_logModel->rowCount() > 0);
    connect(selectAll, &QAction::triggered, m_logView, &QListView::selectAll);
    menu.addSeparator();
    QAction* clear = menu.addAction(tr("Clear"));
    connect(clear, &QAction::triggered, this, &ConsolePanel::clearLog);
    // customContextMenuRequested is connected on m_logView itself, so
    // `position` is in m_logView coordinates (not viewport coordinates, which
    // are offset by the view's vertical padding).
    menu.exec(m_logView->mapToGlobal(position));
}

void ConsolePanel::sendCurrentCommand()
{
    const QString command = m_commandEdit->text().trimmed();
    if (command.isEmpty() || !m_commandEdit->isEnabled()) return;
    if (m_history.isEmpty() || m_history.back() != command) {
        m_history.push_back(command);
        if (m_history.size() > 100) m_history.removeFirst();
    }
    m_historyIndex = -1;
    m_commandEdit->clear();
    m_historyButton->setEnabled(true);
    emit commandRequested(command);
}

bool ConsolePanel::eventFilter(QObject* watched, QEvent* event)
{
    // QListView has no copy of its own (QTextEdit did), so the one thing
    // the old read-only document gave for free has to be wired up.
    if (watched == m_logView && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->matches(QKeySequence::Copy)) {
            copySelection();
            return true;
        }
    }
    if (watched == m_commandEdit && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Up && !m_history.isEmpty()) {
            const int next = m_historyIndex < 0
                ? m_history.size() - 1 : std::max(0, m_historyIndex - 1);
            showHistoryEntry(next);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Down && m_historyIndex >= 0) {
            const int next = m_historyIndex + 1;
            if (next >= m_history.size()) {
                m_historyIndex = -1;
                m_commandEdit->clear();
            } else {
                showHistoryEntry(next);
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ConsolePanel::showHistoryEntry(int index)
{
    if (index < 0 || index >= m_history.size()) return;
    m_historyIndex = index;
    m_commandEdit->setText(m_history[index]);
    m_commandEdit->setCursorPosition(m_commandEdit->text().size());
}

void ConsolePanel::rebuildHistoryMenu()
{
    m_historyMenu->clear();
    if (m_history.isEmpty()) {
        QAction* empty = m_historyMenu->addAction(tr("No command history"));
        empty->setEnabled(false);
        return;
    }
    for (int index = m_history.size() - 1; index >= 0; --index) {
        QAction* action = m_historyMenu->addAction(m_history[index]);
        connect(action, &QAction::triggered, this,
                [this, index]() { showHistoryEntry(index); });
    }
}
