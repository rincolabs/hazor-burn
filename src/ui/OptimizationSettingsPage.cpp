#include "OptimizationSettingsPage.hpp"
#include "AppCheckBox.hpp"
#include "AppSettingsMetrics.hpp"
#include "OptimizationSettings.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QSettings>
#include <QVBoxLayout>

OptimizationSettingsPage::OptimizationSettingsPage(QWidget* parent)
    : QWidget(parent)
{
    auto* th = ThemeManager::instance()->current();

    auto* mainLay = new QVBoxLayout(this);
    mainLay->setContentsMargins(24, 16, 24, 16);
    mainLay->setSpacing(th->spaceMD);

    auto* description = new QLabel(
        tr("These settings apply to the cut planner — the stage that turns the "
           "operations in a document into the moves a machine runs. They change "
           "how the job is executed, never the document: nothing is added, moved "
           "or deleted on the canvas, and turning a setting off puts the original "
           "behaviour straight back.\n\n"
           "Inner-first ordering and travel minimization are always on, because "
           "neither changes which lines are burned."),
        this);
    description->setWordWrap(true);
    mainLay->addWidget(description);

    // ── Remove overlapping lines ──
    auto* overlapGroup = new QGroupBox(tr("Shared Edges"), this);
    auto* overlapLay = new QVBoxLayout(overlapGroup);
    overlapLay->setSpacing(th->spaceSM);
    overlapLay->setContentsMargins(th->spaceLG, th->spaceMD, th->spaceLG, th->spaceMD);

    auto* overlapNote = new QLabel(
        tr("When two parts are butted together to save material, the edge they "
           "share is burned twice — once for each part. That scorches the cut and "
           "pays for it twice in job time. With this on, each shared line is cut "
           "once."),
        overlapGroup);
    overlapNote->setWordWrap(true);
    overlapLay->addWidget(overlapNote);

    m_removeOverlapsCheck = new AppCheckBox(tr("Remove overlapping lines"), overlapGroup);
    overlapLay->addWidget(m_removeOverlapsCheck);

    auto* form = new QFormLayout();
    form->setSpacing(th->spaceSM);
    form->setContentsMargins(0, th->spaceSM, 0, 0);

    m_toleranceSpin = new QDoubleSpinBox(overlapGroup);
    m_toleranceSpin->setRange(OptimizationSettings::kMinToleranceMm,
                              OptimizationSettings::kMaxToleranceMm);
    m_toleranceSpin->setDecimals(3);
    m_toleranceSpin->setSingleStep(0.01);
    m_toleranceSpin->setSuffix(tr(" mm"));
    m_toleranceSpin->setFixedWidth(AppSettingsMetrics::kNumericFieldWidth);
    m_toleranceSpin->setToolTip(
        tr("How far apart two lines may be and still count as the same line. A "
           "shared edge usually comes out of CAD exactly coincident, so keep this "
           "small — a large value can merge lines that were meant to stay apart."));
    form->addRow(tr("Same-line tolerance:"), m_toleranceSpin);

    m_minOverlapSpin = new QDoubleSpinBox(overlapGroup);
    m_minOverlapSpin->setRange(OptimizationSettings::kMinOverlapMinMm,
                               OptimizationSettings::kMaxOverlapMinMm);
    m_minOverlapSpin->setDecimals(2);
    m_minOverlapSpin->setSingleStep(0.1);
    m_minOverlapSpin->setSuffix(tr(" mm"));
    m_minOverlapSpin->setFixedWidth(AppSettingsMetrics::kNumericFieldWidth);
    m_minOverlapSpin->setToolTip(
        tr("Overlaps shorter than this are left alone. Cutting a hair's width out "
           "of a contour splits it in two and adds a travel move longer than the "
           "cut it saved."));
    form->addRow(tr("Ignore overlaps under:"), m_minOverlapSpin);

    m_minFragmentSpin = new QDoubleSpinBox(overlapGroup);
    m_minFragmentSpin->setRange(OptimizationSettings::kMinFragmentMinMm,
                                OptimizationSettings::kMaxFragmentMinMm);
    m_minFragmentSpin->setDecimals(2);
    m_minFragmentSpin->setSingleStep(0.05);
    m_minFragmentSpin->setSuffix(tr(" mm"));
    m_minFragmentSpin->setFixedWidth(AppSettingsMetrics::kNumericFieldWidth);
    m_minFragmentSpin->setToolTip(
        tr("What is left of a trimmed line is dropped if it is shorter than this. "
           "A stub this small costs a travel move at each end and burns nothing "
           "visible."));
    form->addRow(tr("Drop leftovers under:"), m_minFragmentSpin);

    overlapLay->addLayout(form);

    m_scopeNote = new QLabel(
        tr("Applies within one operation and one pass only. Two cuts stacked on "
           "the same line in different operations — score the fold, then cut the "
           "outline — are left as the two passes they were set up to be, and a "
           "multi-pass operation still runs every pass it asks for."),
        overlapGroup);
    m_scopeNote->setWordWrap(true);
    overlapLay->addWidget(m_scopeNote);

    mainLay->addWidget(overlapGroup);
    mainLay->addStretch();

    connect(m_removeOverlapsCheck, &QCheckBox::toggled,
            this, &OptimizationSettingsPage::updateEnabledState);

    loadSettings();
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &OptimizationSettingsPage::applyTheme);
    applyTheme();
}

void OptimizationSettingsPage::applyTheme()
{
    auto* th = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral("OptimizationSettingsPage { background: %1; }")
                      .arg(th->colorSurface.name()));
    const QString secondary =
        QStringLiteral("color: %1;").arg(th->colorTextSecondary.name());
    if (m_scopeNote)
        m_scopeNote->setStyleSheet(secondary);
}

void OptimizationSettingsPage::updateEnabledState()
{
    const bool on = m_removeOverlapsCheck->isChecked();
    m_toleranceSpin->setEnabled(on);
    m_minOverlapSpin->setEnabled(on);
    m_minFragmentSpin->setEnabled(on);
}

void OptimizationSettingsPage::loadSettings()
{
    const cam::OverlapRemovalSettings current = OptimizationSettings::overlapRemoval();
    m_removeOverlapsCheck->setChecked(current.enabled);
    m_toleranceSpin->setValue(current.toleranceMm);
    m_minOverlapSpin->setValue(current.minOverlapMm);
    m_minFragmentSpin->setValue(current.minFragmentMm);
    updateEnabledState();
}

void OptimizationSettingsPage::saveSettings()
{
    QSettings settings;
    settings.setValue(OptimizationSettings::kRemoveOverlapsKey,
                      m_removeOverlapsCheck->isChecked());
    settings.setValue(OptimizationSettings::kOverlapToleranceKey, m_toleranceSpin->value());
    settings.setValue(OptimizationSettings::kMinOverlapKey, m_minOverlapSpin->value());
    settings.setValue(OptimizationSettings::kMinFragmentKey, m_minFragmentSpin->value());
}
