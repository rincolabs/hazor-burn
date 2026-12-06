#include "OffsetShapesDialog.hpp"

#include "ui/AppCheckBox.hpp"
#include "ui/AppComboBox.hpp"
#include "ui/ScrubbableValueInput.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

namespace {

// Persisted so the next part starts from the distance the last one used — the
// value is a property of the MATERIAL (how much body a 3 mm plywood keychain
// needs around a name), not of the gesture, so it does not want to be retyped.
constexpr auto kSettingsDistance = "Path/offsetDistanceMm";
constexpr auto kSettingsSide = "Path/offsetSide";
constexpr auto kSettingsJoin = "Path/offsetJoin";
constexpr auto kSettingsMiterLimit = "Path/offsetMiterLimit";
constexpr auto kSettingsOutlineOpen = "Path/offsetOutlineOpenPaths";

} // namespace

OffsetShapesDialog::OffsetShapesDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Offset Shapes"));
    // Not modal: the host shows this with Qt::Tool so it is a window the user
    // can drag off the artwork. See the class comment.
    setModal(false);

    auto* root = new QVBoxLayout(this);
    auto* form = new QFormLayout;

    // The same scrubbable field the Opacity controls use: drag the label to
    // sweep the value, click it to type one, and the drop arrow opens a
    // slider. For a distance that is being judged against the shape on screen,
    // sweeping it is the gesture that matters.
    m_distance = new ScrubbableValueInput(tr("Distance"), 0.01, 200.0, 2.0,
                                          tr(" mm"), 0.1, this);
    m_distance->setDecimals(2);

    m_side = new AppComboBox(this);
    m_side->addItem(tr("Outward"), static_cast<int>(pathops::OffsetSide::Outward));
    m_side->addItem(tr("Inward"), static_cast<int>(pathops::OffsetSide::Inward));
    m_side->addItem(tr("Both"), static_cast<int>(pathops::OffsetSide::Both));

    m_join = new AppComboBox(this);
    m_join->addItem(tr("Round"), static_cast<int>(pathops::OffsetJoin::Round));
    m_join->addItem(tr("Sharp"), static_cast<int>(pathops::OffsetJoin::Miter));
    m_join->addItem(tr("Bevel"), static_cast<int>(pathops::OffsetJoin::Bevel));

    m_miterLimit = new ScrubbableValueInput(tr("Sharp limit"), 1.0, 20.0, 2.0,
                                            QString(), 0.1, this);
    m_miterLimit->setDecimals(1);

    m_outlineOpen = new AppCheckBox(tr("Outline open paths"), this);
    m_outlineOpen->setChecked(true);
    m_outlineOpen->setToolTip(
        tr("An open path has no inside to grow, so it is outlined instead: the "
           "stroke becomes a closed ribbon twice the offset distance wide. This "
           "is what turns a signature or a single drawn line into a cuttable "
           "part."));

    m_deleteOriginals = new AppCheckBox(tr("Delete original"), this);
    m_deleteOriginals->setToolTip(
        tr("Replace the selected shapes with the offset instead of keeping "
           "them. Any operation that was cutting them follows the offset."));

    // The scrubbable fields carry their own label, so they span the form's two
    // columns instead of being given one.
    form->addRow(m_distance);
    form->addRow(tr("Direction:"), m_side);
    form->addRow(tr("Corners:"), m_join);
    form->addRow(m_miterLimit);
    form->addRow(QString(), m_outlineOpen);
    form->addRow(QString(), m_deleteOriginals);

    auto* hint = new QLabel(
        tr("Offsets that overlap merge into one contour, so the letters of a "
           "name come out as a single body. Assign that outline to a Cut and "
           "the artwork inside it to an Engrave."),
        this);
    hint->setObjectName(QStringLiteral("infoLabel"));
    hint->setWordWrap(true);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Apply)->setDefault(true);

    root->addLayout(form);
    root->addWidget(hint);
    root->addStretch();
    root->addWidget(buttons);

    m_coalesce = new QTimer(this);
    m_coalesce->setSingleShot(true);
    // A scrub emits a value per mouse-move, and each one would otherwise cost a
    // full Clipper2 pass over the selection.
    m_coalesce->setInterval(60);
    connect(m_coalesce, &QTimer::timeout, this, &OffsetShapesDialog::paramsChanged);

    connect(m_distance, &ScrubbableValueInput::valueChanged,
            this, &OffsetShapesDialog::onAnyChanged);
    connect(m_miterLimit, &ScrubbableValueInput::valueChanged,
            this, &OffsetShapesDialog::onAnyChanged);
    connect(m_side, &QComboBox::currentIndexChanged,
            this, &OffsetShapesDialog::onAnyChanged);
    connect(m_join, &QComboBox::currentIndexChanged, this, [this]() {
        refreshMiterVisibility();
        onAnyChanged();
    });
    connect(m_outlineOpen, &QCheckBox::toggled,
            this, &OffsetShapesDialog::onAnyChanged);
    // Not a preview input: it changes what happens to the OPERANDS, and the
    // preview only ever draws the result. Apply delegates to the host rather
    // than accepting directly so a failed offset (e.g. inward distance wider
    // than the shape) leaves the dialog open to adjust.
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked,
            this, &OffsetShapesDialog::applyRequested);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(this, &QDialog::accepted, this, &OffsetShapesDialog::saveSettings);

    loadSettings();
    refreshMiterVisibility();
}

pathops::OffsetParams OffsetShapesDialog::params() const
{
    pathops::OffsetParams params;
    params.distanceMm = m_distance->value();
    params.side = static_cast<pathops::OffsetSide>(m_side->currentData().toInt());
    params.join = static_cast<pathops::OffsetJoin>(m_join->currentData().toInt());
    params.miterLimit = m_miterLimit->value();
    params.outlineOpenPaths = m_outlineOpen->isChecked();
    return params;
}

bool OffsetShapesDialog::deleteOriginals() const
{
    return m_deleteOriginals->isChecked();
}

void OffsetShapesDialog::onAnyChanged()
{
    m_coalesce->start();
}

void OffsetShapesDialog::refreshMiterVisibility()
{
    const bool sharp = static_cast<pathops::OffsetJoin>(m_join->currentData().toInt())
        == pathops::OffsetJoin::Miter;
    m_miterLimit->setVisible(sharp);
}

void OffsetShapesDialog::loadSettings()
{
    const QSettings settings;
    m_distance->setValue(settings.value(QLatin1String(kSettingsDistance), 2.0).toDouble());
    m_miterLimit->setValue(
        settings.value(QLatin1String(kSettingsMiterLimit), 2.0).toDouble());
    m_outlineOpen->setChecked(
        settings.value(QLatin1String(kSettingsOutlineOpen), true).toBool());

    const int side = settings.value(QLatin1String(kSettingsSide),
                                    static_cast<int>(pathops::OffsetSide::Outward)).toInt();
    const int sideRow = m_side->findData(side);
    if (sideRow >= 0) m_side->setCurrentIndex(sideRow);

    const int join = settings.value(QLatin1String(kSettingsJoin),
                                    static_cast<int>(pathops::OffsetJoin::Round)).toInt();
    const int joinRow = m_join->findData(join);
    if (joinRow >= 0) m_join->setCurrentIndex(joinRow);
}

void OffsetShapesDialog::saveSettings() const
{
    // Deliberately not `deleteOriginals`: that one is destructive, so it starts
    // from off every time rather than being quietly remembered from a part the
    // user no longer has in front of them.
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsDistance), m_distance->value());
    settings.setValue(QLatin1String(kSettingsSide), m_side->currentData().toInt());
    settings.setValue(QLatin1String(kSettingsJoin), m_join->currentData().toInt());
    settings.setValue(QLatin1String(kSettingsMiterLimit), m_miterLimit->value());
    settings.setValue(QLatin1String(kSettingsOutlineOpen), m_outlineOpen->isChecked());
}
