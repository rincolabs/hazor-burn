#include "TestGridDialog.hpp"

#include "operations/OperationLabels.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppCheckBox.hpp"
#include "ui/AppComboBox.hpp"
#include "ui/ScrubbableValueInput.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

// Persisted because every one of these is a property of the JOB, same
// reasoning as ArrayDialog's own settings keys.
constexpr auto kSettingsProcess = "Helpers/testGridProcess";
constexpr auto kSettingsMode = "Helpers/testGridMode";
constexpr auto kSettingsXParam = "Helpers/testGridXParam";
constexpr auto kSettingsXFrom = "Helpers/testGridXFrom";
constexpr auto kSettingsXTo = "Helpers/testGridXTo";
constexpr auto kSettingsXSteps = "Helpers/testGridXSteps";
constexpr auto kSettingsXScale = "Helpers/testGridXScale";
constexpr auto kSettingsYParam = "Helpers/testGridYParam";
constexpr auto kSettingsYFrom = "Helpers/testGridYFrom";
constexpr auto kSettingsYTo = "Helpers/testGridYTo";
constexpr auto kSettingsYSteps = "Helpers/testGridYSteps";
constexpr auto kSettingsYScale = "Helpers/testGridYScale";
constexpr auto kSettingsBaseSpeed = "Helpers/testGridBaseSpeed";
constexpr auto kSettingsBasePower = "Helpers/testGridBasePower";
constexpr auto kSettingsBasePasses = "Helpers/testGridBasePasses";
constexpr auto kSettingsBaseInterval = "Helpers/testGridBaseInterval";
constexpr auto kSettingsCellW = "Helpers/testGridCellWidthMm";
constexpr auto kSettingsCellH = "Helpers/testGridCellHeightMm";
constexpr auto kSettingsGap = "Helpers/testGridGapMm";
constexpr auto kSettingsOriginX = "Helpers/testGridOriginXMm";
constexpr auto kSettingsOriginY = "Helpers/testGridOriginYMm";
constexpr auto kSettingsLabels = "Helpers/testGridLabels";
constexpr auto kSettingsLabelHeight = "Helpers/testGridLabelHeightMm";
constexpr auto kSettingsAxisTitles = "Helpers/testGridAxisTitles";
constexpr auto kSettingsTitle = "Helpers/testGridTitle";
constexpr auto kSettingsLabelMode = "Helpers/testGridLabelMode";
constexpr auto kSettingsLabelSpeed = "Helpers/testGridLabelSpeed";
constexpr auto kSettingsLabelPower = "Helpers/testGridLabelPower";

const QSize kDefaultSize(500, 560);

constexpr testgrid::Axis kAxisOrder[4] = {
    testgrid::Axis::Speed, testgrid::Axis::Power,
    testgrid::Axis::Passes, testgrid::Axis::Interval,
};

struct AxisFieldSpec {
    double min;
    double max;
    int decimals;
    double step;
    double sensitivity;
    QString suffix;
};

double effectiveSpeedMax(std::optional<double> maxSpeedMmPerSec)
{
    return std::max(0.1, maxSpeedMmPerSec.value_or(10000.0));
}

// Range/decimals/step/suffix per axis, matching OperationCard's own fields
// (feat-test-generator.md §2) -- the same number has to read identically
// there, in the generated operation's name and on this dialog. Step matches
// the precision (not 1.0) because ScrubbableValueInput snaps every typed and
// programmatic value to `min + round((v - min) / step) * step`.
AxisFieldSpec axisFieldSpec(testgrid::Axis axis, std::optional<double> maxSpeedMmPerSec)
{
    switch (axis) {
    case testgrid::Axis::Speed:
        return {0.1, effectiveSpeedMax(maxSpeedMmPerSec), 1, 0.1, 1.0, QStringLiteral(" mm/s")};
    case testgrid::Axis::Power:
        return {0.0, 100.0, 2, 0.01, 10.0, QStringLiteral(" %")};
    case testgrid::Axis::Passes:
        return {1.0, static_cast<double>(kMaxPasses), 0, 1.0, 1.0, QStringLiteral(" ×")};
    case testgrid::Axis::Interval:
        return {0.001, 10.0, 3, 0.001, 1.0, QStringLiteral(" mm")};
    }
    return {0.0, 100.0, 2, 0.01, 10.0, QString()};
}

QString axisOptionLabel(testgrid::Axis axis)
{
    switch (axis) {
    case testgrid::Axis::Speed:    return TestGridDialog::tr("Speed");
    case testgrid::Axis::Power:    return TestGridDialog::tr("Power");
    case testgrid::Axis::Passes:   return TestGridDialog::tr("Passes");
    case testgrid::Axis::Interval: return TestGridDialog::tr("Interval");
    }
    return QString();
}

bool isValidAxisInt(int value)
{
    return value >= static_cast<int>(testgrid::Axis::Speed)
        && value <= static_cast<int>(testgrid::Axis::Interval);
}

// Rebuilds an axis combo with ONLY the options legal right now (omitting the
// axis already chosen on the other side, and omitting Interval in Line mode)
// instead of showing greyed-out items the user cannot pick.
void populateAxisCombo(AppComboBox* combo, testgrid::Axis selected,
                       testgrid::Axis excluded, bool allowInterval)
{
    const QSignalBlocker blocker(combo);
    combo->clear();
    for (testgrid::Axis a : kAxisOrder) {
        if (a == excluded) continue;
        if (!allowInterval && a == testgrid::Axis::Interval) continue;
        combo->addItem(axisOptionLabel(a), static_cast<int>(a));
    }
    const int row = combo->findData(static_cast<int>(selected));
    combo->setCurrentIndex(std::max(0, row));
}

} // namespace

TestGridDialog::TestGridDialog(const OperationParams& baseSeed, const OperationParams& labelSeed,
                               std::optional<double> maxSpeedMmPerSec, QWidget* parent)
    : QDialog(parent)
    , m_maxSpeedMmPerSec(maxSpeedMmPerSec)
{
    setWindowTitle(tr("Material Test"));
    setModal(false);

    auto* root = new QVBoxLayout(this);

    // 1. Test: process + mode of every cell.
    auto* testGroup = new QGroupBox(tr("Test"), this);
    auto* testForm = new QFormLayout(testGroup);
    m_cellProcess = new AppComboBox(this);
    for (OperationProcess process : allOperationProcesses())
        m_cellProcess->addItem(operations::processLabel(process), static_cast<int>(process));
    m_cellMode = new AppComboBox(this);
    testForm->addRow(tr("Process:"), m_cellProcess);
    testForm->addRow(tr("Mode:"), m_cellMode);

    // 2. Eixo X / Eixo Y.
    auto buildAxisGroup = [this](const QString& title, AppComboBox*& paramCombo,
                                 ScrubbableValueInput*& from, ScrubbableValueInput*& to,
                                 ScrubbableValueInput*& steps, AppComboBox*& scaleCombo) {
        auto* group = new QGroupBox(title, this);
        auto* form = new QFormLayout(group);
        paramCombo = new AppComboBox(this);
        form->addRow(tr("Parameter:"), paramCombo);
        from = new ScrubbableValueInput(tr("From"), -1.0e6, 1.0e6, 0.0, QString(), 1.0, this);
        to = new ScrubbableValueInput(tr("To"), -1.0e6, 1.0e6, 0.0, QString(), 1.0, this);
        steps = new ScrubbableValueInput(tr("Steps"), 1.0, testgrid::kMaxTestCells, 5.0,
                                         QString(), 1.0, this);
        steps->setDecimals(0);
        form->addRow(from);
        form->addRow(to);
        form->addRow(steps);
        scaleCombo = new AppComboBox(this);
        scaleCombo->addItem(tr("Linear"), static_cast<int>(testgrid::Scale::Linear));
        scaleCombo->addItem(tr("Geometric"), static_cast<int>(testgrid::Scale::Geometric));
        form->addRow(tr("Scale:"), scaleCombo);
        return group;
    };
    auto* xGroup = buildAxisGroup(tr("X Axis (columns)"), m_xParam, m_xFrom, m_xTo, m_xSteps, m_xScale);
    auto* yGroup = buildAxisGroup(tr("Y Axis (rows)"), m_yParam, m_yFrom, m_yTo, m_ySteps, m_yScale);

    // 3. Parâmetros base -- whichever two of the four are on neither axis.
    const double speedMax = effectiveSpeedMax(maxSpeedMmPerSec);
    auto* baseGroup = new QGroupBox(tr("Base Parameters"), this);
    m_baseForm = new QFormLayout(baseGroup);
    m_baseSpeed = new ScrubbableValueInput(tr("Speed"), 0.1, speedMax,
                                           100.0, tr(" mm/s"), 0.1, this);
    m_baseSpeed->setDecimals(1);
    m_basePower = new ScrubbableValueInput(tr("Power"), 0.0, 100.0, 50.0, tr(" %"), 0.01, this);
    m_basePower->setDecimals(2);
    m_basePower->setSensitivity(10.0);
    m_basePasses = new ScrubbableValueInput(tr("Passes"), 1.0, kMaxPasses, 1.0, tr(" ×"), 1.0, this);
    m_basePasses->setDecimals(0);
    m_baseInterval = new ScrubbableValueInput(tr("Interval"), 0.001, 10.0, 0.1, tr(" mm"), 0.001, this);
    m_baseInterval->setDecimals(3);
    m_baseForm->addRow(m_baseSpeed);
    m_baseForm->addRow(m_basePower);
    m_baseForm->addRow(m_basePasses);
    m_baseForm->addRow(m_baseInterval);

    // 4. Grade.
    auto* gridGroup = new QGroupBox(tr("Grid"), this);
    auto* gridForm = new QFormLayout(gridGroup);
    m_cellWidth = new ScrubbableValueInput(tr("Cell Width"), 1.0, 1000.0, 10.0, tr(" mm"), 0.1, this);
    m_cellWidth->setDecimals(2);
    m_cellWidth->setSensitivity(5.0);
    m_cellHeight = new ScrubbableValueInput(tr("Cell Height"), 1.0, 1000.0, 10.0, tr(" mm"), 0.1, this);
    m_cellHeight->setDecimals(2);
    m_cellHeight->setSensitivity(5.0);
    m_gap = new ScrubbableValueInput(tr("Spacing"), 0.0, 500.0, 2.0, tr(" mm"), 0.1, this);
    m_gap->setDecimals(2);
    m_gap->setSensitivity(5.0);
    m_originX = new ScrubbableValueInput(tr("Origin X"), 0.0, 100000.0, 10.0, tr(" mm"), 0.1, this);
    m_originX->setDecimals(2);
    m_originX->setSensitivity(5.0);
    m_originY = new ScrubbableValueInput(tr("Origin Y"), 0.0, 100000.0, 10.0, tr(" mm"), 0.1, this);
    m_originY->setDecimals(2);
    m_originY->setSensitivity(5.0);
    gridForm->addRow(m_cellWidth);
    gridForm->addRow(m_cellHeight);
    gridForm->addRow(m_gap);
    gridForm->addRow(m_originX);
    gridForm->addRow(m_originY);

    // 5. Rótulos.
    auto* labelsGroup = new QGroupBox(tr("Labels"), this);
    m_labelsForm = new QFormLayout(labelsGroup);
    m_labelsEnabled = new AppCheckBox(tr("Burn labels next to the cells"), this);
    m_labelsForm->addRow(QString(), m_labelsEnabled);
    m_labelHeight = new ScrubbableValueInput(tr("Label Height"), 1.0, 50.0, 3.0, tr(" mm"), 0.1, this);
    m_labelHeight->setDecimals(1);
    m_labelsForm->addRow(m_labelHeight);
    m_axisTitles = new AppCheckBox(tr("Show axis titles"), this);
    m_labelsForm->addRow(QString(), m_axisTitles);
    m_title = new QLineEdit(this);
    m_title->setPlaceholderText(tr("(no title)"));
    m_labelsForm->addRow(tr("Title:"), m_title);
    m_labelMode = new AppComboBox(this);
    m_labelMode->addItem(operations::modeLabel(OperationMode::Fill),
                         static_cast<int>(OperationMode::Fill));
    m_labelMode->addItem(operations::modeLabel(OperationMode::Line),
                         static_cast<int>(OperationMode::Line));
    m_labelsForm->addRow(tr("Label Mode:"), m_labelMode);
    m_labelSpeed = new ScrubbableValueInput(tr("Label Speed"), 0.1, speedMax,
                                            100.0, tr(" mm/s"), 0.1, this);
    m_labelSpeed->setDecimals(1);
    m_labelPower = new ScrubbableValueInput(tr("Label Power"), 0.0, 100.0, 50.0, tr(" %"), 0.01, this);
    m_labelPower->setDecimals(2);
    m_labelPower->setSensitivity(10.0);
    m_labelsForm->addRow(m_labelSpeed);
    m_labelsForm->addRow(m_labelPower);

    // 6. Readout.
    m_readout = new QLabel(this);
    m_readout->setObjectName(QStringLiteral("infoLabel"));
    m_readout->setWordWrap(true);
    m_hint = new QLabel(this);
    m_hint->setObjectName(QStringLiteral("infoLabel"));
    m_hint->setWordWrap(true);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    m_applyButton = buttons->button(QDialogButtonBox::Apply);
    m_applyButton->setDefault(true);

    // Six group boxes plus the readout comfortably exceed a laptop screen's
    // height; without a scroll area the window manager caps the window
    // short of its sizeHint and Qt is left compressing rows into less space
    // than they need, which renders as overlapping widgets rather than a
    // taller window. The button box stays outside the scroll area so Apply
    // and Cancel are always reachable without scrolling to the bottom.
    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setObjectName(QStringLiteral("testGridScroll"));
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->viewport()->setObjectName(QStringLiteral("testGridScrollViewport"));
    m_scrollArea->viewport()->setAttribute(Qt::WA_StyledBackground, true);

    auto* scrollContent = new QWidget(m_scrollArea);
    scrollContent->setObjectName(QStringLiteral("testGridScrollContent"));
    scrollContent->setAttribute(Qt::WA_StyledBackground, true);
    auto* contentLayout = new QVBoxLayout(scrollContent);
    contentLayout->addWidget(testGroup);
    contentLayout->addWidget(xGroup);
    contentLayout->addWidget(yGroup);
    contentLayout->addWidget(baseGroup);
    contentLayout->addWidget(gridGroup);
    contentLayout->addWidget(labelsGroup);
    contentLayout->addWidget(m_readout);
    contentLayout->addWidget(m_hint);
    contentLayout->addStretch();
    m_scrollArea->setWidget(scrollContent);

    root->addWidget(m_scrollArea, 1);
    root->addWidget(buttons);

    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &TestGridDialog::applyTheme);
    applyTheme();

    m_coalesce = new QTimer(this);
    m_coalesce->setSingleShot(true);
    // A scrub emits a value per mouse-move, and each one costs a plan plus a
    // canvas overlay rebuild.
    m_coalesce->setInterval(60);
    connect(m_coalesce, &QTimer::timeout, this, &TestGridDialog::paramsChanged);

    // Settled BEFORE any signal is connected below, same trick ArrayDialog
    // uses: nothing here can trigger its own live-update handlers yet.
    loadSettings(baseSeed, labelSeed, maxSpeedMmPerSec);
    refreshAxisFields(true);
    refreshAxisFields(false);
    refreshBaseParamsVisibility();
    refreshLabelFieldsVisibility();

    connect(m_cellProcess, &QComboBox::currentIndexChanged, this, [this]() {
        rebuildCellModeOptions();
        onAnyChanged();
    });
    connect(m_cellMode, &QComboBox::currentIndexChanged, this, [this]() {
        syncAxisConstraints();
        onAnyChanged();
    });
    connect(m_xParam, &QComboBox::currentIndexChanged, this, [this]() {
        if (m_xParam->currentIndex() >= 0)
            m_xAxis = static_cast<testgrid::Axis>(m_xParam->currentData().toInt());
        syncAxisConstraints();
        onAnyChanged();
    });
    connect(m_yParam, &QComboBox::currentIndexChanged, this, [this]() {
        if (m_yParam->currentIndex() >= 0)
            m_yAxis = static_cast<testgrid::Axis>(m_yParam->currentData().toInt());
        syncAxisConstraints();
        onAnyChanged();
    });
    connect(m_xScale, &QComboBox::currentIndexChanged, this, [this]() {
        refreshAxisFields(true);
        onAnyChanged();
    });
    connect(m_yScale, &QComboBox::currentIndexChanged, this, [this]() {
        refreshAxisFields(false);
        onAnyChanged();
    });
    const std::initializer_list<ScrubbableValueInput*> valueInputs = {
        m_xFrom, m_xTo, m_xSteps, m_yFrom, m_yTo, m_ySteps,
        m_baseSpeed, m_basePower, m_basePasses, m_baseInterval,
        m_cellWidth, m_cellHeight, m_gap, m_originX, m_originY,
        m_labelHeight, m_labelSpeed, m_labelPower,
    };
    for (ScrubbableValueInput* field : valueInputs)
        connect(field, &ScrubbableValueInput::valueChanged, this, &TestGridDialog::onAnyChanged);
    connect(m_labelsEnabled, &QCheckBox::toggled, this, [this]() {
        refreshLabelFieldsVisibility();
        onAnyChanged();
    });
    connect(m_axisTitles, &QCheckBox::toggled, this, &TestGridDialog::onAnyChanged);
    connect(m_title, &QLineEdit::textChanged, this, &TestGridDialog::onAnyChanged);
    connect(m_labelMode, &QComboBox::currentIndexChanged, this, &TestGridDialog::onAnyChanged);

    // Apply delegates to the host rather than accepting directly, so a
    // blocked generation leaves the dialog open for adjustment.
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked,
            this, &TestGridDialog::applyRequested);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(this, &QDialog::finished, m_coalesce, &QTimer::stop);
    connect(this, &QDialog::accepted, this, &TestGridDialog::saveSettings);

    setMinimumSize(420, 360);
}

// See ArrayDialog::showEvent() for why this is not in the constructor: the
// host turns this into a Qt::Tool window after construction, which throws
// away the geometry a constructor-time resize()/move() would have set.
void TestGridDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_sized)
        return;
    m_sized = true;

    QWidget* hostWindow = parentWidget() ? parentWidget()->window() : nullptr;
    QScreen* scr = hostWindow ? hostWindow->screen() : screen();
    const QRect avail = scr ? scr->availableGeometry() : QRect();

    QSize target = kDefaultSize;
    if (!avail.isEmpty()) {
        target.setWidth(std::min(target.width(), std::max(minimumWidth(), avail.width() - 60)));
        target.setHeight(std::min(target.height(), std::max(minimumHeight(), avail.height() - 80)));
    }
    resize(target);

    const QRect anchor = hostWindow ? hostWindow->frameGeometry() : avail;
    if (!anchor.isEmpty()) {
        QPoint pos = anchor.center() - QPoint(target.width() / 2, target.height() / 2);
        if (!avail.isEmpty()) {
            pos.setX(std::clamp(pos.x(), avail.left(),
                                std::max(avail.left(), avail.right() - target.width())));
            pos.setY(std::clamp(pos.y(), avail.top(),
                                std::max(avail.top(), avail.bottom() - target.height())));
        }
        move(pos);
    }
}

testgrid::Axis TestGridDialog::xAxisParam() const
{
    return m_xAxis;
}

testgrid::Axis TestGridDialog::yAxisParam() const
{
    return m_yAxis;
}

OperationProcess TestGridDialog::cellProcess() const
{
    return static_cast<OperationProcess>(m_cellProcess->currentData().toInt());
}

OperationMode TestGridDialog::cellMode() const
{
    return static_cast<OperationMode>(m_cellMode->currentData().toInt());
}

OperationMode TestGridDialog::labelMode() const
{
    return static_cast<OperationMode>(m_labelMode->currentData().toInt());
}

testgrid::Params TestGridDialog::params() const
{
    testgrid::Params p;
    p.x.param = xAxisParam();
    p.x.from = m_xFrom->value();
    p.x.to = m_xTo->value();
    p.x.steps = static_cast<int>(std::lround(m_xSteps->value()));
    p.x.scale = static_cast<testgrid::Scale>(m_xScale->currentData().toInt());
    p.y.param = yAxisParam();
    p.y.from = m_yFrom->value();
    p.y.to = m_yTo->value();
    p.y.steps = static_cast<int>(std::lround(m_ySteps->value()));
    p.y.scale = static_cast<testgrid::Scale>(m_yScale->currentData().toInt());
    p.cellMm = QSizeF(m_cellWidth->value(), m_cellHeight->value());
    p.gapMm = m_gap->value();
    p.originMm = QPointF(m_originX->value(), m_originY->value());
    p.labels = m_labelsEnabled->isChecked();
    p.labelHeightMm = m_labelHeight->value();
    p.axisTitles = m_axisTitles->isChecked();
    p.title = m_title->text();
    return p;
}

// The two fields whose axis is in use right now are overwritten per cell by
// testgrid::applyAxisValue() regardless of what is stored here, so every
// field is read unconditionally rather than branching on which two are
// currently visible.
OperationParams TestGridDialog::baseParams() const
{
    OperationParams p;
    p.speedMmPerSec = m_baseSpeed->value();
    p.power01 = std::clamp(m_basePower->value() / 100.0, 0.0, 1.0);
    p.passes = std::clamp(static_cast<int>(std::lround(m_basePasses->value())), 1, kMaxPasses);
    if (m_baseInterval->value() > 0.0)
        p.dpi = 25.4 / m_baseInterval->value();
    return p;
}

OperationParams TestGridDialog::labelParams() const
{
    OperationParams p;
    p.speedMmPerSec = m_labelSpeed->value();
    p.power01 = std::clamp(m_labelPower->value() / 100.0, 0.0, 1.0);
    return p;
}

QString TestGridDialog::speedCeilingHint() const
{
    if (m_maxSpeedMmPerSec)
        return tr("Machine speed limit: %1 mm/s.").arg(*m_maxSpeedMmPerSec, 0, 'f', 1);
    return tr("Machine speed limit has not been read yet — speeds are capped at 10000 mm/s.");
}

void TestGridDialog::setPlan(const testgrid::Plan& plan)
{
    if (m_applyButton)
        m_applyButton->setEnabled(!plan.isEmpty());

    if (plan.isEmpty()) {
        m_readout->setText(
            plan.fit == testgrid::Fit::TooMany
                ? tr("%1 cells asked for — the limit is %2.")
                      .arg(plan.requested).arg(testgrid::kMaxTestCells)
                : tr("Set at least one step on each axis."));
        m_hint->setText(speedCeilingHint());
        return;
    }

    const testgrid::Params p = params();
    const int cellCount = static_cast<int>(plan.cells.size());
    const int opCount = cellCount + (plan.labels.empty() ? 0 : 1);
    QString text = tr("%1 × %2 = %3 cells, %4 operations, %5 × %6 mm block")
                       .arg(p.x.steps).arg(p.y.steps).arg(cellCount).arg(opCount)
                       .arg(plan.boundsMm.width(), 0, 'f', 1)
                       .arg(plan.boundsMm.height(), 0, 'f', 1);
    if (plan.fit == testgrid::Fit::Overflows) {
        text += QLatin1Char('\n');
        text += tr("The block reaches past the edge of the sheet.");
    }
    m_readout->setText(text);

    QStringList hints;
    hints << speedCeilingHint();
    // Each card in the Operation Flow is one cell; above a few dozen it is
    // worth saying so before Apply rather than after.
    if (cellCount > 36)
        hints << tr("%1 cells is a lot of operations for the Operation Flow panel.").arg(cellCount);
    for (const testgrid::AxisSpec* axis : {&p.x, &p.y}) {
        if (axis->param == testgrid::Axis::Passes) {
            const long fromPasses = std::clamp(std::lround(axis->from), 1L, static_cast<long>(kMaxPasses));
            const long toPasses = std::clamp(std::lround(axis->to), 1L, static_cast<long>(kMaxPasses));
            if (axis->steps > std::abs(toPasses - fromPasses) + 1) {
                hints << tr("Passes has more steps than whole numbers between %1 and %2 "
                           "— some columns/rows will repeat.")
                             .arg(fromPasses).arg(toPasses);
            }
        }
    }
    m_hint->setText(hints.join(QLatin1Char(' ')));
}

void TestGridDialog::rebuildCellModeOptions()
{
    const OperationProcess process = cellProcess();

    const QSignalBlocker blocker(m_cellMode);
    m_cellMode->clear();
    // Every mode this process offers EXCEPT ImageRaster, which would need a
    // raster image per cell (feat-test-generator.md §8, invariant 13).
    for (OperationMode mode : selectableOperationModes(process)) {
        if (mode == OperationMode::ImageRaster)
            continue;
        m_cellMode->addItem(operations::modeLabel(mode), static_cast<int>(mode));
    }
    // Always land on the new process's default mode (Fill for Engrave, Line
    // for Cut/Score) so switching Cut -> Engrave does not leave Mode stuck on
    // Line and keep Interval disabled. loadSettings() restores any persisted
    // mode right after calling this.
    const int fallback = m_cellMode->findData(static_cast<int>(defaultOperationMode(process)));
    m_cellMode->setCurrentIndex(std::max(0, fallback));
    m_cellMode->setEnabled(m_cellMode->count() > 1);

    syncAxisConstraints();
}

void TestGridDialog::syncAxisConstraints()
{
    const bool allowInterval = cellMode() != OperationMode::Line;

    // Cut/Score (and Engrave/Line) cannot use Interval -- bump an axis that
    // is on it to something that still means something in Line mode.
    if (!allowInterval) {
        if (m_xAxis == testgrid::Axis::Interval)
            m_xAxis = testgrid::Axis::Speed;
        if (m_yAxis == testgrid::Axis::Interval)
            m_yAxis = testgrid::Axis::Power;
    }

    // The same parameter cannot be on both axes -- bump Y to the next one
    // that is free and still legal under the current mode.
    if (m_xAxis == m_yAxis) {
        for (testgrid::Axis candidate : kAxisOrder) {
            if (candidate == m_xAxis) continue;
            if (!allowInterval && candidate == testgrid::Axis::Interval) continue;
            m_yAxis = candidate;
            break;
        }
    }

    populateAxisCombo(m_xParam, m_xAxis, m_yAxis, allowInterval);
    populateAxisCombo(m_yParam, m_yAxis, m_xAxis, allowInterval);

    refreshAxisFields(true);
    refreshAxisFields(false);
    refreshBaseParamsVisibility();
}

void TestGridDialog::refreshAxisFields(bool isX)
{
    AppComboBox* scaleCombo = isX ? m_xScale : m_yScale;
    ScrubbableValueInput* from = isX ? m_xFrom : m_yFrom;
    ScrubbableValueInput* to = isX ? m_xTo : m_yTo;

    const testgrid::Axis axis = isX ? m_xAxis : m_yAxis;
    const AxisFieldSpec spec = axisFieldSpec(axis, m_maxSpeedMmPerSec);
    const bool geometric =
        static_cast<testgrid::Scale>(scaleCombo->currentData().toInt()) == testgrid::Scale::Geometric;
    // Scale::Geometric requires from > 0 && to > 0; keeping the field's own
    // floor above zero is simpler than letting axisValueAt()'s Linear
    // fallback silently answer a different question than the one asked.
    const double lo = (geometric && spec.min <= 0.0) ? 0.01 : spec.min;

    for (ScrubbableValueInput* field : {from, to}) {
        const QSignalBlocker blocker(field);
        const double prev = field->value();
        field->setDecimals(spec.decimals);
        field->setSuffix(spec.suffix);
        field->setStep(spec.step);
        field->setSensitivity(spec.sensitivity);
        field->setRange(lo, spec.max);
        field->setValue(std::clamp(prev, lo, spec.max));
    }
}

void TestGridDialog::refreshBaseParamsVisibility()
{
    const testgrid::Axis x = xAxisParam();
    const testgrid::Axis y = yAxisParam();
    const bool intervalUsable = cellMode() != OperationMode::Line;
    auto used = [&](testgrid::Axis a) { return a == x || a == y; };
    m_baseForm->setRowVisible(m_baseSpeed, !used(testgrid::Axis::Speed));
    m_baseForm->setRowVisible(m_basePower, !used(testgrid::Axis::Power));
    m_baseForm->setRowVisible(m_basePasses, !used(testgrid::Axis::Passes));
    m_baseForm->setRowVisible(m_baseInterval, !used(testgrid::Axis::Interval) && intervalUsable);
}

void TestGridDialog::refreshLabelFieldsVisibility()
{
    const bool on = m_labelsEnabled->isChecked();
    const std::initializer_list<QWidget*> rows = {
        m_labelHeight, m_axisTitles, m_title, m_labelMode, m_labelSpeed, m_labelPower,
    };
    for (QWidget* w : rows)
        m_labelsForm->setRowVisible(w, on);
}

void TestGridDialog::applyTheme()
{
    if (!m_scrollArea)
        return;
    const Theme* theme = ThemeManager::instance()->current();
    // QScrollArea's viewport and inner content widget both paint with Fusion's
    // light QPalette::Base unless styled explicitly.
    // Scoped to the scroll area's own named containers so child controls keep
    // inheriting the global theme.
    m_scrollArea->setStyleSheet(QStringLiteral(
        "QScrollArea#testGridScroll,"
        " QWidget#testGridScrollViewport,"
        " QWidget#testGridScrollContent {"
        "  background: %1;"
        "  border: none;"
        "}")
        .arg(theme->colorSurface.name()));
}

void TestGridDialog::onAnyChanged()
{
    m_coalesce->start();
}

void TestGridDialog::loadSettings(const OperationParams& baseSeed, const OperationParams& labelSeed,
                                  std::optional<double> maxSpeedMmPerSec)
{
    const QSettings settings;

    const int storedProcess = settings.value(QLatin1String(kSettingsProcess),
                                              static_cast<int>(OperationProcess::Engrave)).toInt();
    int row = m_cellProcess->findData(storedProcess);
    m_cellProcess->setCurrentIndex(row >= 0 ? row : m_cellProcess->findData(
        static_cast<int>(OperationProcess::Engrave)));
    rebuildCellModeOptions();

    const int storedMode = settings.value(QLatin1String(kSettingsMode),
                                          static_cast<int>(OperationMode::Fill)).toInt();
    row = m_cellMode->findData(storedMode);
    if (row >= 0) m_cellMode->setCurrentIndex(row);

    const int storedX = settings.value(QLatin1String(kSettingsXParam),
                                       static_cast<int>(testgrid::Axis::Speed)).toInt();
    m_xAxis = isValidAxisInt(storedX) ? static_cast<testgrid::Axis>(storedX)
                                      : testgrid::Axis::Speed;
    const int storedY = settings.value(QLatin1String(kSettingsYParam),
                                       static_cast<int>(testgrid::Axis::Power)).toInt();
    m_yAxis = isValidAxisInt(storedY) ? static_cast<testgrid::Axis>(storedY)
                                      : testgrid::Axis::Power;
    row = m_xScale->findData(settings.value(QLatin1String(kSettingsXScale),
                                            static_cast<int>(testgrid::Scale::Linear)).toInt());
    m_xScale->setCurrentIndex(row >= 0 ? row : 0);
    row = m_yScale->findData(settings.value(QLatin1String(kSettingsYScale),
                                            static_cast<int>(testgrid::Scale::Linear)).toInt());
    m_yScale->setCurrentIndex(row >= 0 ? row : 0);

    // Populates both axis combos with only their legal options, settles any
    // stored X/Y collision, and sets up From/To ranges before the values
    // themselves are loaded below.
    syncAxisConstraints();

    // X = Speed 0.5x..2x the base speed, clamped to the known machine cap --
    // the one default that is not a plain constant (feat-test-generator.md §9).
    const double defaultBaseSpeed = baseSeed.speedMmPerSec > 0.0 ? baseSeed.speedMmPerSec : 100.0;
    double defaultXFrom = 0.5 * defaultBaseSpeed;
    double defaultXTo = 2.0 * defaultBaseSpeed;
    if (maxSpeedMmPerSec) {
        defaultXFrom = std::min(defaultXFrom, *maxSpeedMmPerSec);
        defaultXTo = std::min(defaultXTo, *maxSpeedMmPerSec);
    }

    m_xFrom->setValue(settings.value(QLatin1String(kSettingsXFrom), defaultXFrom).toDouble());
    m_xTo->setValue(settings.value(QLatin1String(kSettingsXTo), defaultXTo).toDouble());
    m_xSteps->setValue(settings.value(QLatin1String(kSettingsXSteps), 5.0).toDouble());
    m_yFrom->setValue(settings.value(QLatin1String(kSettingsYFrom), 100.0).toDouble());
    m_yTo->setValue(settings.value(QLatin1String(kSettingsYTo), 20.0).toDouble());
    m_ySteps->setValue(settings.value(QLatin1String(kSettingsYSteps), 5.0).toDouble());

    m_baseSpeed->setValue(settings.value(QLatin1String(kSettingsBaseSpeed), defaultBaseSpeed).toDouble());
    m_basePower->setValue(settings.value(QLatin1String(kSettingsBasePower),
                                         baseSeed.power01 * 100.0).toDouble());
    m_basePasses->setValue(settings.value(QLatin1String(kSettingsBasePasses),
                                          static_cast<double>(std::max(1, baseSeed.passes))).toDouble());
    const double defaultBaseInterval = baseSeed.dpi > 0.0 ? 25.4 / baseSeed.dpi : 0.1;
    m_baseInterval->setValue(settings.value(QLatin1String(kSettingsBaseInterval),
                                            defaultBaseInterval).toDouble());

    m_cellWidth->setValue(settings.value(QLatin1String(kSettingsCellW), 10.0).toDouble());
    m_cellHeight->setValue(settings.value(QLatin1String(kSettingsCellH), 10.0).toDouble());
    m_gap->setValue(settings.value(QLatin1String(kSettingsGap), 2.0).toDouble());
    m_originX->setValue(settings.value(QLatin1String(kSettingsOriginX), 10.0).toDouble());
    m_originY->setValue(settings.value(QLatin1String(kSettingsOriginY), 10.0).toDouble());

    m_labelsEnabled->setChecked(settings.value(QLatin1String(kSettingsLabels), true).toBool());
    m_labelHeight->setValue(settings.value(QLatin1String(kSettingsLabelHeight), 3.0).toDouble());
    m_axisTitles->setChecked(settings.value(QLatin1String(kSettingsAxisTitles), true).toBool());
    m_title->setText(settings.value(QLatin1String(kSettingsTitle), QString()).toString());

    row = m_labelMode->findData(settings.value(QLatin1String(kSettingsLabelMode),
                                               static_cast<int>(OperationMode::Fill)).toInt());
    m_labelMode->setCurrentIndex(row >= 0 ? row : 0);
    const double defaultLabelSpeed = labelSeed.speedMmPerSec > 0.0 ? labelSeed.speedMmPerSec : 100.0;
    m_labelSpeed->setValue(settings.value(QLatin1String(kSettingsLabelSpeed), defaultLabelSpeed).toDouble());
    m_labelPower->setValue(settings.value(QLatin1String(kSettingsLabelPower),
                                          labelSeed.power01 * 100.0).toDouble());
}

void TestGridDialog::saveSettings() const
{
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsProcess), static_cast<int>(cellProcess()));
    settings.setValue(QLatin1String(kSettingsMode), static_cast<int>(cellMode()));
    settings.setValue(QLatin1String(kSettingsXParam), static_cast<int>(xAxisParam()));
    settings.setValue(QLatin1String(kSettingsXFrom), m_xFrom->value());
    settings.setValue(QLatin1String(kSettingsXTo), m_xTo->value());
    settings.setValue(QLatin1String(kSettingsXSteps), m_xSteps->value());
    settings.setValue(QLatin1String(kSettingsXScale), m_xScale->currentData().toInt());
    settings.setValue(QLatin1String(kSettingsYParam), static_cast<int>(yAxisParam()));
    settings.setValue(QLatin1String(kSettingsYFrom), m_yFrom->value());
    settings.setValue(QLatin1String(kSettingsYTo), m_yTo->value());
    settings.setValue(QLatin1String(kSettingsYSteps), m_ySteps->value());
    settings.setValue(QLatin1String(kSettingsYScale), m_yScale->currentData().toInt());
    settings.setValue(QLatin1String(kSettingsBaseSpeed), m_baseSpeed->value());
    settings.setValue(QLatin1String(kSettingsBasePower), m_basePower->value());
    settings.setValue(QLatin1String(kSettingsBasePasses), m_basePasses->value());
    settings.setValue(QLatin1String(kSettingsBaseInterval), m_baseInterval->value());
    settings.setValue(QLatin1String(kSettingsCellW), m_cellWidth->value());
    settings.setValue(QLatin1String(kSettingsCellH), m_cellHeight->value());
    settings.setValue(QLatin1String(kSettingsGap), m_gap->value());
    settings.setValue(QLatin1String(kSettingsOriginX), m_originX->value());
    settings.setValue(QLatin1String(kSettingsOriginY), m_originY->value());
    settings.setValue(QLatin1String(kSettingsLabels), m_labelsEnabled->isChecked());
    settings.setValue(QLatin1String(kSettingsLabelHeight), m_labelHeight->value());
    settings.setValue(QLatin1String(kSettingsAxisTitles), m_axisTitles->isChecked());
    settings.setValue(QLatin1String(kSettingsTitle), m_title->text());
    settings.setValue(QLatin1String(kSettingsLabelMode), static_cast<int>(labelMode()));
    settings.setValue(QLatin1String(kSettingsLabelSpeed), m_labelSpeed->value());
    settings.setValue(QLatin1String(kSettingsLabelPower), m_labelPower->value());
}
