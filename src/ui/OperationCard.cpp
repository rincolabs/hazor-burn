#include "OperationCard.hpp"

#include "operations/OperationLabels.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppComboBox.hpp"
#include "ui/ScrubbableValueInput.h"
#include "ui/ToggleSwitch.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QDrag>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {

class SettingsSlidersButton final : public QAbstractButton {
public:
    explicit SettingsSlidersButton(QWidget* parent = nullptr)
        : QAbstractButton(parent)
    {
        setFixedSize(20, 20);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_Hover, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const Theme* theme = ThemeManager::instance()->current();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        if (underMouse()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(theme->colorOperationBadgeSurface);
            painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1),
                                    theme->radiusMD, theme->radiusMD);
        }

        QPen pen(theme->colorTextSecondary, 1.3,
                 Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);

        painter.drawLine(QPointF(4.0, 7.0), QPointF(9.0, 7.0));
        painter.drawLine(QPointF(12.0, 7.0), QPointF(16.0, 7.0));
        painter.drawEllipse(QPointF(10.5, 7.0), 1.5, 1.5);

        painter.drawLine(QPointF(4.0, 13.0), QPointF(6.5, 13.0));
        painter.drawLine(QPointF(9.5, 13.0), QPointF(16.0, 13.0));
        painter.drawEllipse(QPointF(8.0, 13.0), 1.5, 1.5);
    }
};

class AirAssistIcon final : public QWidget {
public:
    explicit AirAssistIcon(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(13, 13);
        setAttribute(Qt::WA_TranslucentBackground, true);
        connect(ThemeManager::instance(), &ThemeManager::themeChanged,
                this, [this]() { update(); });
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(ThemeManager::instance()->current()->colorTextSecondary,
                            1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);

        QPainterPath upper;
        upper.moveTo(1.5, 4.5);
        upper.lineTo(8.7, 4.5);
        upper.cubicTo(10.0, 4.5, 10.7, 3.8, 10.7, 2.8);
        upper.cubicTo(10.7, 1.8, 10.0, 1.2, 9.1, 1.2);
        upper.cubicTo(8.3, 1.2, 7.7, 1.7, 7.4, 2.3);
        painter.drawPath(upper);

        QPainterPath lower;
        lower.moveTo(1.5, 7.5);
        lower.lineTo(10.4, 7.5);
        lower.cubicTo(11.4, 7.5, 12.0, 8.2, 12.0, 9.1);
        lower.cubicTo(12.0, 10.0, 11.3, 10.7, 10.4, 10.7);
        lower.cubicTo(9.7, 10.7, 9.1, 10.3, 8.8, 9.8);
        painter.drawPath(lower);
        painter.drawLine(QPointF(1.5, 10.7), QPointF(5.4, 10.7));
    }
};

// Scan method and overscan are EXECUTION parameters, so they belong on the
// card -- and had no control at all until now, which made two persisted
// fields look like features while the user could never reach them.
bool usesScan(OperationMode mode)
{
    return mode == OperationMode::ImageRaster;
}

bool usesInterval(OperationMode mode)
{
    return mode == OperationMode::Fill
        || mode == OperationMode::FillOffset
        || mode == OperationMode::ImageRaster;
}

QWidget* makeField(const QString& label, QWidget* control, QWidget* parent)
{
    auto* field = new QWidget(parent);
    field->setObjectName(QStringLiteral("operationCardField"));
    auto* layout = new QVBoxLayout(field);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    auto* caption = new QLabel(label, field);
    caption->setObjectName(QStringLiteral("operationCardFieldLabel"));
    caption->setFixedHeight(12);
    layout->addWidget(caption);
    layout->addWidget(control);
    return field;
}

void configureCardInput(ScrubbableValueInput* input)
{
    input->setPopupEnabled(false);
    input->setCompact(true);
    input->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    input->setFixedHeight(24);
}

} // namespace

OperationCard::OperationCard(QWidget* parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("operationCard"));
    setAttribute(Qt::WA_StyledBackground, true);
    // One row taller than before: Scan and Overscan are execution parameters
    // and had no control anywhere. The row is hidden for the types that do not
    // scan, so every card in the strip still measures the same.
    setFixedSize(172, 321);
    setupUi();

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &OperationCard::applyTheme);
    applyTheme();
}

void OperationCard::setupUi()
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 9, 10, 10);
    layout->setSpacing(7);

    auto* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(6);

    m_swatch = new QFrame(this);
    m_swatch->setObjectName(QStringLiteral("operationCardSwatch"));
    m_swatch->setFixedSize(10, 10);
    m_swatch->setCursor(Qt::OpenHandCursor);
    header->addWidget(m_swatch);

    m_nameButton = new QToolButton(this);
    m_nameButton->setObjectName(QStringLiteral("operationCardName"));
    m_nameButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_nameButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_nameButton->setFixedHeight(20);
    m_nameButton->setCursor(Qt::OpenHandCursor);
    header->addWidget(m_nameButton, 1);

    m_settingsButton = new SettingsSlidersButton(this);
    m_settingsButton->setToolTip(tr("Operation settings…"));
    header->addWidget(m_settingsButton);

    m_enabledToggle = new ToggleSwitch(this);
    m_enabledToggle->setToolTip(tr("Enable operation output"));
    header->addWidget(m_enabledToggle);
    layout->addLayout(header);

    auto* metadata = new QHBoxLayout();
    metadata->setContentsMargins(0, 0, 0, 0);
    metadata->setSpacing(6);
    m_typeLabel = new QLabel(this);
    m_typeLabel->setObjectName(QStringLiteral("operationCardType"));
    m_typeLabel->setFixedHeight(16);
    metadata->addWidget(m_typeLabel);
    m_objectsLabel = new QLabel(this);
    m_objectsLabel->setObjectName(QStringLiteral("operationCardObjects"));
    metadata->addWidget(m_objectsLabel, 1);
    layout->addLayout(metadata);

    m_modeCombo = new AppComboBox(this);
    m_modeCombo->setFixedHeight(24);
    layout->addWidget(makeField(tr("Mode"), m_modeCombo, this));

    m_minPowerInput = new ScrubbableValueInput(
        QString(), 0.0, 100.0, 0.0, QStringLiteral(" %"), 0.1, this);
    m_minPowerInput->setDecimals(2);
    m_maxPowerInput = new ScrubbableValueInput(
        QString(), 0.0, 100.0, 0.0, QStringLiteral(" %"), 0.1, this);
    m_maxPowerInput->setDecimals(2);

    auto* powerFields = new QGridLayout();
    powerFields->setContentsMargins(0, 0, 0, 0);
    powerFields->setHorizontalSpacing(8);
    powerFields->setVerticalSpacing(0);
    m_minPowerField = makeField(tr("Min power"), m_minPowerInput, this);
    powerFields->addWidget(m_minPowerField, 0, 0);
    powerFields->addWidget(makeField(tr("Max power"), m_maxPowerInput, this), 0, 1);
    powerFields->setColumnStretch(0, 1);
    powerFields->setColumnStretch(1, 1);
    layout->addLayout(powerFields);

    m_speedInput = new ScrubbableValueInput(
        QString(), 0.0, 10000.0, 0.0, QStringLiteral(" mm/s"), 0.1, this);
    m_speedInput->setDecimals(1);
    layout->addWidget(makeField(tr("Speed"), m_speedInput, this));

    m_passesInput = new ScrubbableValueInput(
        QString(), 1.0, kMaxPasses, 1.0, QStringLiteral(" ×"), 1.0, this);
    m_passesInput->setDecimals(0);
    m_intervalInput = new ScrubbableValueInput(
        QString(), 0.001, 10.0, 0.1, QStringLiteral(" mm"), 0.001, this);
    m_intervalInput->setDecimals(3);

    auto* processFields = new QGridLayout();
    processFields->setContentsMargins(0, 0, 0, 0);
    processFields->setHorizontalSpacing(8);
    processFields->setVerticalSpacing(0);
    processFields->addWidget(makeField(tr("Passes"), m_passesInput, this), 0, 0);
    m_intervalField = makeField(tr("Interval"), m_intervalInput, this);
    processFields->addWidget(m_intervalField, 0, 1);
    processFields->setColumnStretch(0, 1);
    processFields->setColumnStretch(1, 1);
    layout->addLayout(processFields);

    m_scanCombo = new AppComboBox(this);
    m_scanCombo->setFixedHeight(24);
    m_scanCombo->addItem(tr("Horizontal ↔"), static_cast<int>(ScanMethod::HorizontalBidirectional));
    m_scanCombo->addItem(tr("Horizontal →"), static_cast<int>(ScanMethod::HorizontalUnidirectional));
    m_scanCombo->addItem(tr("Vertical ↕"), static_cast<int>(ScanMethod::VerticalBidirectional));
    m_scanCombo->addItem(tr("Vertical ↓"), static_cast<int>(ScanMethod::VerticalUnidirectional));
    m_scanCombo->setToolTip(tr("Scan direction, and whether the head burns on both sweeps"));
    m_scanField = makeField(tr("Scan"), m_scanCombo, this);

    m_overscanInput = new ScrubbableValueInput(
        QString(), 0.0, 50.0, 0.0, QStringLiteral(" mm"), 0.1, this);
    m_overscanInput->setDecimals(2);
    m_overscanField = makeField(tr("Overscan"), m_overscanInput, this);

    auto* rasterFields = new QGridLayout();
    rasterFields->setContentsMargins(0, 0, 0, 0);
    rasterFields->setHorizontalSpacing(8);
    rasterFields->setVerticalSpacing(0);
    rasterFields->addWidget(m_scanField, 0, 0);
    rasterFields->addWidget(m_overscanField, 0, 1);
    rasterFields->setColumnStretch(0, 1);
    rasterFields->setColumnStretch(1, 1);
    layout->addLayout(rasterFields);

    // Keeps a card whose Scan row is hidden from spreading its fields over the
    // gap instead of leaving it under them.
    layout->addStretch();

    auto* footer = new QWidget(this);
    footer->setObjectName(QStringLiteral("operationCardFooter"));
    footer->setFixedHeight(20);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(0, 2, 0, 0);
    footerLayout->setSpacing(5);
    m_airAssistIcon = new AirAssistIcon(footer);
    footerLayout->addWidget(m_airAssistIcon);
    m_airAssistLabel = new QLabel(tr("Air assist"), footer);
    m_airAssistLabel->setObjectName(QStringLiteral("operationCardAirAssist"));
    footerLayout->addWidget(m_airAssistLabel, 1);
    m_airAssistToggle = new ToggleSwitch(footer);
    m_airAssistToggle->setToolTip(tr("Air assist for this operation"));
    footerLayout->addWidget(m_airAssistToggle);
    layout->addWidget(footer);

    configureCardInput(m_maxPowerInput);
    configureCardInput(m_minPowerInput);
    configureCardInput(m_speedInput);
    configureCardInput(m_passesInput);
    configureCardInput(m_intervalInput);
    configureCardInput(m_overscanInput);

    connect(m_nameButton, &QToolButton::clicked, this, [this]() {
        emit selected(m_operation.id);
    });
    connect(m_settingsButton, &QAbstractButton::clicked, this, [this]() {
        emit selected(m_operation.id);
        emit settingsRequested(m_operation.id);
    });
    connect(m_enabledToggle, &QAbstractButton::toggled, this, [this](bool enabled) {
        if (!m_updating)
            emit enabledToggled(m_operation.id, enabled);
    });
    connect(m_airAssistToggle, &QAbstractButton::toggled, this, [this](bool) {
        emitEditedParams();
    });

    const auto connectInput = [this](ScrubbableValueInput* input) {
        connect(input, &ScrubbableValueInput::editingFinished,
                this, [this](double) { emitEditedParams(); });
    };
    connectInput(m_maxPowerInput);
    connectInput(m_minPowerInput);
    connectInput(m_speedInput);
    connectInput(m_passesInput);
    connectInput(m_intervalInput);
    connectInput(m_overscanInput);
    connect(m_scanCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        emitEditedParams();
    });
    // The Mode field is not an OperationParams edit -- it changes what the
    // operation IS -- so it reports on its own signal and gets its own undo
    // step rather than riding along with power and speed.
    connect(m_modeCombo, &QComboBox::activated, this, [this](int index) {
        if (m_updating || m_operation.id == kInvalidOperationId)
            return;
        const auto mode = static_cast<OperationMode>(m_modeCombo->itemData(index).toInt());
        if (mode != m_operation.mode)
            emit modeChanged(m_operation.id, mode);
    });

    const auto addContextTarget = [this](QWidget* target) {
        target->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(target, &QWidget::customContextMenuRequested,
                this, [this, target](const QPoint& position) {
            showContextMenu(target->mapToGlobal(position));
        });
    };
    addContextTarget(this);
    const QList<QWidget*> children = findChildren<QWidget*>();
    for (QWidget* child : children)
        addContextTarget(child);

    // The title row is the drag handle. Both widgets in it consume their own
    // mouse events (a QToolButton that selects the card, a styled swatch), so
    // the gesture is watched from outside rather than by overriding theirs --
    // a plain click still selects, only a click that MOVES becomes a drag.
    m_swatch->installEventFilter(this);
    m_nameButton->installEventFilter(this);
}

QString OperationCard::dragMimeType()
{
    return QStringLiteral("application/x-hazor-operation-id");
}

OperationId OperationCard::draggedOperationId(const QMimeData* mime)
{
    if (!mime || !mime->hasFormat(dragMimeType()))
        return kInvalidOperationId;
    bool ok = false;
    const auto id = mime->data(dragMimeType()).toULongLong(&ok);
    return ok ? static_cast<OperationId>(id) : kInvalidOperationId;
}

void OperationCard::armDrag(const QPoint& cardPosition)
{
    m_pressPosition = cardPosition;
    m_dragArmed = true;
}

bool OperationCard::dragThresholdPassed(const QPoint& cardPosition) const
{
    return m_dragArmed
        && (cardPosition - m_pressPosition).manhattanLength()
               >= QApplication::startDragDistance();
}

// Qt's own drag-and-drop rather than a hand-rolled mouse grab: it owns the
// nested event loop, the pixmap under the cursor and the cancel-on-Escape,
// and OperationFlowPanel::eventFilter is the one drop target.
void OperationCard::beginReorderDrag()
{
    m_dragArmed = false;
    if (m_operation.id == kInvalidOperationId)
        return;

    auto* mime = new QMimeData();
    mime->setData(dragMimeType(),
                  QByteArray::number(static_cast<qulonglong>(m_operation.id)));

    auto* drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->setPixmap(grab());
    drag->setHotSpot(m_pressPosition);

    // The drop reorders Document::operations, and the panel rebuilds its
    // strip from it -- which can delete THIS card while exec() is still on
    // the stack. The panel defers the reorder past the drag for that reason;
    // the guard is the second half of the same precaution.
    const QPointer<OperationCard> alive(this);
    drag->exec(Qt::MoveAction);
    if (!alive)
        return;
    // The press that started the drag never got its release, so the button
    // would stay sunken.
    m_nameButton->setDown(false);
}

void OperationCard::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
        armDrag(event->position().toPoint());
    QFrame::mousePressEvent(event);
}

void OperationCard::mouseMoveEvent(QMouseEvent* event)
{
    if ((event->buttons() & Qt::LeftButton)
        && dragThresholdPassed(event->position().toPoint())) {
        beginReorderDrag();
        return;
    }
    QFrame::mouseMoveEvent(event);
}

void OperationCard::mouseReleaseEvent(QMouseEvent* event)
{
    m_dragArmed = false;
    QFrame::mouseReleaseEvent(event);
}

bool OperationCard::eventFilter(QObject* watched, QEvent* event)
{
    auto* handle = qobject_cast<QWidget*>(watched);
    const bool isHandle = handle && (handle == m_swatch || handle == m_nameButton);
    if (isHandle) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton)
                armDrag(handle->mapTo(this, mouse->position().toPoint()));
        } else if (event->type() == QEvent::MouseMove) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if ((mouse->buttons() & Qt::LeftButton)
                && dragThresholdPassed(handle->mapTo(this, mouse->position().toPoint()))) {
                beginReorderDrag();
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            m_dragArmed = false;
        }
    }
    return QFrame::eventFilter(watched, event);
}

void OperationCard::setOperation(const Operation& operation)
{
    m_updating = true;
    m_operation = operation;

    const QString processName = operations::processLabel(operation.process);
    const QString name = operation.name.isEmpty() ? processName : operation.name;
    m_nameButton->setText(name);
    m_nameButton->setToolTip(name);
    // The badge names the PROCESS, which is the thing the user picked; the
    // mode is one field below it and the swatch colour already carries it.
    m_typeLabel->setText(processName.toUpper());
    m_objectsLabel->setText(tr("%n object(s)", nullptr,
                               static_cast<int>(operation.objects.size())));

    const QColor swatch = operation.color.isValid()
        ? operation.color : ThemeManager::instance()->current()->colorAccent;
    m_swatch->setStyleSheet(QStringLiteral(
        "QFrame#operationCardSwatch { background: %1; border: none; border-radius: 2px; }")
        .arg(swatch.name()));

    {
        const QSignalBlocker blocker(m_enabledToggle);
        m_enabledToggle->setChecked(operation.enabled);
    }
    {
        const QSignalBlocker blocker(m_modeCombo);
        m_modeCombo->clear();
        const std::vector<OperationMode>& allModes =
            selectableOperationModes(operation.process);
        std::vector<OperationMode> modes;
        modes.reserve(allModes.size());
        const bool lockRasterCompatibility = !operation.objects.empty();
        const bool isRasterMode = (operation.mode == OperationMode::ImageRaster);
        for (OperationMode mode : allModes) {
            if (lockRasterCompatibility
                && (mode == OperationMode::ImageRaster) != isRasterMode) {
                continue;
            }
            modes.push_back(mode);
        }
        for (OperationMode mode : modes)
            m_modeCombo->addItem(operations::modeLabel(mode), static_cast<int>(mode));
        // A saved file can carry a mode no picker offers (legacy Dots), and
        // it must still be visible on the card rather than silently reading
        // as the first entry of a list it is not in.
        if (m_modeCombo->findData(static_cast<int>(operation.mode)) < 0) {
            m_modeCombo->addItem(operations::modeLabel(operation.mode),
                                 static_cast<int>(operation.mode));
        }
        m_modeCombo->setCurrentIndex(
            m_modeCombo->findData(static_cast<int>(operation.mode)));
        // Cut and Score are vector passes with one strategy each, and an
        // Image Raster operation with assigned image layers cannot switch to a
        // vector mode, so in either case the field reads rather than offers.
        m_modeCombo->setEnabled(modes.size() > 1);
        if (modes.size() > 1) {
            m_modeCombo->setToolTip(tr("How this engraving is executed"));
        } else if (lockRasterCompatibility && isRasterMode) {
            m_modeCombo->setToolTip(
                tr("Image Raster operations with assigned image layers cannot switch to a vector mode"));
        } else {
            m_modeCombo->setToolTip(tr("%1 is a vector pass and always runs as a line")
                .arg(operations::processLabel(operation.process)));
        }
    }
    {
        const QSignalBlocker blocker(m_airAssistToggle);
        m_airAssistToggle->setChecked(operation.params.airAssist);
    }

    m_maxPowerInput->setValue(operation.params.power01 * 100.0);
    // Both of these used to be read out of params.extended, where the card
    // and the preset editor wrote them and nothing ever read them back. They
    // are typed fields now and the compiler honours both: air assist as
    // M8/M9, min power as the low end of a modulated raster's power ramp.
    //
    // No fallback to power01 either. Min power is a FLOOR, and 0 -- no floor,
    // the default -- is the honest reading of a field nobody has set; showing
    // the max there implied a flat full-power ramp that was never applied.
    m_minPowerInput->setValue(operation.params.minPower01 * 100.0);
    m_speedInput->setValue(operation.params.speedMmPerSec);
    m_passesInput->setValue(operation.params.passes);

    {
        const QSignalBlocker blocker(m_scanCombo);
        const int scanIndex = m_scanCombo->findData(static_cast<int>(operation.params.scan));
        // Crosshatch/Diagonal/Spiral are persisted but have no traversal yet
        // (RasterScan's phase-5 boundary), so a file carrying one shows the
        // default rather than an entry that cannot run.
        m_scanCombo->setCurrentIndex(scanIndex >= 0 ? scanIndex : 0);
    }
    m_overscanInput->setValue(operation.params.overscanMm);
    const bool scanEnabled = usesScan(operation.mode);
    m_scanField->setVisible(scanEnabled);
    m_overscanField->setVisible(scanEnabled);
    // Min power only modulates Grayscale/Halftone raster samples on GRBL
    // (vector operations on GRBL use a single target power).
    m_minPowerField->setEnabled(scanEnabled);
    m_minPowerField->setToolTip(scanEnabled
        ? tr("Minimum power floor for Grayscale and Halftone rasters")
        : tr("Min power applies to Image Raster mode"));

    const bool intervalEnabled = usesInterval(operation.mode);
    const double intervalMm = intervalEnabled && operation.params.dpi > 0.0
        ? 25.4 / operation.params.dpi : 0.1;
    m_intervalInput->setValue(intervalMm);
    m_intervalField->setEnabled(intervalEnabled);
    m_intervalField->setToolTip(intervalEnabled
        ? tr("Line interval (scan spacing)")
        : tr("Interval applies to the Fill, Fill Offset and Image Raster modes"));

    m_updating = false;
    applyTheme();
}

void OperationCard::setSelected(bool selected)
{
    if (m_selected == selected)
        return;
    m_selected = selected;
    setProperty("selected", selected);
    applyTheme();
}

void OperationCard::setOrderActionAvailability(bool canMoveEarlier, bool canMoveLater)
{
    m_canMoveEarlier = canMoveEarlier;
    m_canMoveLater = canMoveLater;
}

void OperationCard::showContextMenu(const QPoint& globalPosition)
{
    if (m_operation.id == kInvalidOperationId)
        return;

    emit selected(m_operation.id);

    QMenu menu(this);
    QAction* settingsAction = menu.addAction(tr("Settings…"));
    QAction* assignAction = menu.addAction(tr("Assign Selected Objects"));
    // Only for the operation types that read pixels: everything else has no
    // image to prepare.
    QAction* prepareAction = nullptr;
    if (m_operation.mode == OperationMode::ImageRaster) {
        prepareAction = menu.addAction(tr("Prepare Image for Engraving…"));
        prepareAction->setEnabled(!m_operation.objects.empty());
    }
    menu.addSeparator();
    QAction* toggleAction = menu.addAction(
        m_operation.enabled ? tr("Disable Operation") : tr("Enable Operation"));
    QAction* moveEarlierAction = menu.addAction(tr("Move Earlier"));
    QAction* moveLaterAction = menu.addAction(tr("Move Later"));
    moveEarlierAction->setEnabled(m_canMoveEarlier);
    moveLaterAction->setEnabled(m_canMoveLater);
    menu.addSeparator();
    QAction* deleteAction = menu.addAction(tr("Delete Operation"));

    QAction* chosen = menu.exec(globalPosition);
    if (chosen == settingsAction) {
        emit settingsRequested(m_operation.id);
    } else if (chosen == assignAction) {
        emit assignSelectedObjectsRequested(m_operation.id);
    } else if (prepareAction && chosen == prepareAction) {
        emit prepareImageRequested(m_operation.id);
    } else if (chosen == toggleAction) {
        emit enabledToggled(m_operation.id, !m_operation.enabled);
    } else if (chosen == moveEarlierAction) {
        emit moveEarlierRequested(m_operation.id);
    } else if (chosen == moveLaterAction) {
        emit moveLaterRequested(m_operation.id);
    } else if (chosen == deleteAction) {
        emit deleteRequested(m_operation.id);
    }
}

void OperationCard::emitEditedParams()
{
    if (m_updating || m_operation.id == kInvalidOperationId)
        return;

    OperationParams params = m_operation.params;
    params.power01 = m_maxPowerInput->value() / 100.0;
    if (usesScan(m_operation.mode)) {
        const double clampedMinPct = std::min(m_minPowerInput->value(), m_maxPowerInput->value());
        if (clampedMinPct != m_minPowerInput->value()) {
            m_updating = true;
            m_minPowerInput->setValue(clampedMinPct);
            m_updating = false;
        }
        params.minPower01 = clampedMinPct / 100.0;
    }
    params.speedMmPerSec = m_speedInput->value();
    params.passes = static_cast<int>(m_passesInput->value());
    if (usesInterval(m_operation.mode) && m_intervalInput->value() > 0.0)
        params.dpi = 25.4 / m_intervalInput->value();
    if (usesScan(m_operation.mode)) {
        params.scan = static_cast<ScanMethod>(m_scanCombo->currentData().toInt());
        params.overscanMm = m_overscanInput->value();
    }
    params.airAssist = m_airAssistToggle->isChecked();

    m_operation.params = params;
    emit paramsChanged(m_operation.id, params);
}

void OperationCard::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    const QColor contentBackground = m_selected
        ? theme->colorOperationCardSelectedSurface
        : theme->colorOperationCardSurface;

    setStyleSheet(QStringLiteral(
        "QFrame#operationCard {"
        "  background: %1; border: 1px solid %2; border-radius: %3px;"
        "}"
        "QFrame#operationCard[selected=\"true\"] {"
        "  background: %4; border: 2px solid %5;"
        "}"
        "QToolButton#operationCardName {"
        "  background: %16; border: none; padding: 0; color: %6;"
        "  font-size: %7px; font-weight: 600; text-align: left;"
        "}"
        "QToolButton#operationCardName:hover { color: %8; }"
        "QLabel#operationCardType {"
        "  background: %9; color: %6; border-radius: 3px;"
        "  padding: 0 6px; font-size: %11px; font-weight: 600;"
        "}"
        "QLabel#operationCardObjects, QLabel#operationCardFieldLabel {"
        "  background: %16; border: none; padding: 0;"
        "  color: %12; font-size: %11px;"
        "}"
        "QWidget#operationCardFooter {"
        "  background: %16; border: none; border-top: 1px solid %2;"
        "}"
        "QLabel#operationCardAirAssist {"
        "  background: %16; border: none; padding: 0;"
        "  color: %13; font-size: %14px;"
        "}"
        "AppComboBox { min-height: 24px; max-height: 24px; padding: 0 6px 0 8px;"
        "  background: %15; border: 1px solid %2; border-radius: %10px;"
        "  color: %6; font-size: %7px; }"
        "AppComboBox:hover { border-color: %5; }"
        "AppComboBox::drop-down { border: none; width: 18px; }"
        "QWidget#operationCardField { background: %16; border: none; }"
    )
        .arg(theme->colorOperationCardSurface.name())
        .arg(theme->colorBorderLight.name())
        .arg(theme->radiusLG)
        .arg(theme->colorOperationCardSelectedSurface.name())
        .arg(theme->colorOperationAccent.name())
        .arg(theme->colorTextPrimary.name())
        .arg(theme->fontSizeMD)
        .arg(theme->colorTextBright.name())
        .arg(theme->colorOperationBadgeSurface.name())
        .arg(theme->radiusMD)
        .arg(theme->fontSizeXS)
        .arg(theme->colorTextSecondary.name())
        .arg(theme->colorTextSecondary.name())
        .arg(theme->fontSizeSM)
        .arg(theme->colorBackgroundTertiary.name())
        .arg(contentBackground.name()));
}
