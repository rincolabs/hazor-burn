#include "ArrayDialog.hpp"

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

#include <cmath>

namespace {

// Persisted because every one of these is a property of the JOB rather than of
// the gesture: an operator filling sheets of the same keychain all afternoon
// types the quantity and the spacing once, and one cutting flange after flange
// should not have to pick Radial again each time.
constexpr auto kSettingsKind = "Helpers/arrayKind";
constexpr auto kSettingsCount = "Helpers/arrayCount";
constexpr auto kSettingsGap = "Helpers/arrayGapMm";
constexpr auto kSettingsRadius = "Helpers/arrayRadiusMm";
constexpr auto kSettingsSweep = "Helpers/arraySweepDeg";
constexpr auto kSettingsRotate = "Helpers/arrayRotateParts";

// The window the operator asked for: wider than it is tall, with room for the
// readout and the hint to read in a couple of lines instead of four.
const QSize kDefaultSize(525, 347);

} // namespace

ArrayDialog::ArrayDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Array"));
    // Not modal: the host shows this with Qt::Tool so it is a window the user
    // can drag off the sheet. See the class comment.
    setModal(false);

    auto* root = new QVBoxLayout(this);
    m_form = new QFormLayout;

    m_kind = new AppComboBox(this);
    m_kind->addItem(tr("Grid"), static_cast<int>(objarray::Kind::Grid));
    m_kind->addItem(tr("Radial"), static_cast<int>(objarray::Kind::Radial));
    m_kind->setCurrentIndex(0);

    // The QUANTITY, not rows and columns or an angle between parts: the
    // operator knows the order calls for twenty keychains and does not
    // normally care whether that comes out as 7x3 or 5x4. What the quantity
    // turns into is derived and reported back below.
    m_count = new ScrubbableValueInput(tr("Quantity"), 1.0, 2000.0, 8.0,
                                       QString(), 1.0, this);
    m_count->setDecimals(0);

    m_gap = new ScrubbableValueInput(tr("Spacing"), -500.0, 500.0, 5.0,
                                     tr(" mm"), 0.5, this);
    m_gap->setDecimals(2);
    m_gap->setToolTip(
        tr("Free material between neighbouring parts, not a centre-to-centre "
           "pitch. Zero butts the parts edge to edge, which lets the cut "
           "planner's \"Remove overlapping lines\" burn the shared edge once "
           "instead of twice."));

    m_radius = new ScrubbableValueInput(tr("Radius"), 0.0, 2000.0, 40.0,
                                        tr(" mm"), 0.5, this);
    m_radius->setDecimals(2);
    m_radius->setToolTip(
        tr("From the centre of the ring to the centre of the part — the way a "
           "bolt circle is specified, so a 100 mm circle of holes is a radius "
           "of 50. The centre lands directly below the part, which puts the "
           "original at the top of the ring. Zero spins every copy about the "
           "part's own centre instead."));

    m_sweep = new ScrubbableValueInput(tr("Sweep"), -360.0, 360.0, 360.0,
                                       tr("°"), 1.0, this);
    m_sweep->setDecimals(1);
    m_sweep->setToolTip(
        tr("The whole arc the parts spread over, not the angle between two of "
           "them, so changing the quantity refills the same arc instead of "
           "growing past it. A full 360° shares the circle out evenly with "
           "nothing stacked on the original; anything less puts a part on both "
           "ends of the arc. Negative sweeps anti-clockwise."));

    m_rotateParts = new AppCheckBox(tr("Turn parts to follow the ring"), this);
    m_rotateParts->setToolTip(
        tr("On for a rosette, where every petal points away from the centre. "
           "Off to keep each copy at the original's orientation, which is what "
           "a ring of identical tags needs so their text stays readable."));

    m_form->addRow(tr("Type:"), m_kind);
    m_form->addRow(m_count);
    m_form->addRow(m_gap);
    m_form->addRow(m_radius);
    m_form->addRow(m_sweep);
    m_form->addRow(QString(), m_rotateParts);

    // What the plan actually came out as: the shape it resolved to, the size on
    // the sheet, and whether everything asked for fits. The quantity field says
    // what was requested; this says what will happen.
    m_readout = new QLabel(this);
    m_readout->setObjectName(QStringLiteral("infoLabel"));
    m_readout->setWordWrap(true);

    m_hint = new QLabel(this);
    m_hint->setObjectName(QStringLiteral("infoLabel"));
    m_hint->setWordWrap(true);

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Apply)->setDefault(true);

    root->addLayout(m_form);
    root->addWidget(m_readout);
    root->addWidget(m_hint);
    root->addStretch();
    root->addWidget(buttons);

    m_coalesce = new QTimer(this);
    m_coalesce->setSingleShot(true);
    // A scrub emits a value per mouse-move, and each one costs a plan plus a
    // canvas overlay rebuild.
    m_coalesce->setInterval(60);
    connect(m_coalesce, &QTimer::timeout, this, &ArrayDialog::paramsChanged);

    loadSettings();
    refreshKindVisibility();

    connect(m_count, &ScrubbableValueInput::valueChanged,
            this, &ArrayDialog::onAnyChanged);
    connect(m_gap, &ScrubbableValueInput::valueChanged,
            this, &ArrayDialog::onAnyChanged);
    connect(m_radius, &ScrubbableValueInput::valueChanged,
            this, &ArrayDialog::onAnyChanged);
    connect(m_sweep, &ScrubbableValueInput::valueChanged,
            this, &ArrayDialog::onAnyChanged);
    connect(m_rotateParts, &QCheckBox::toggled,
            this, &ArrayDialog::onAnyChanged);
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this]() {
        refreshKindVisibility();
        m_coalesce->stop();
        emit paramsChanged();
    });

    // Apply delegates to the host rather than accepting directly so a blocked
    // array (no room on the sheet, count of 1, or cleared selection) leaves
    // the dialog open to adjust.
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked,
            this, &ArrayDialog::applyRequested);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(this, &QDialog::finished, m_coalesce, &QTimer::stop);
    connect(this, &QDialog::accepted, this, &ArrayDialog::saveSettings);

    // Only the floor lives here; the opening size is applied in showEvent().
    setMinimumSize(420, 280);
}

// The window opens at a SIZE OF ITS OWN rather than at whatever sizeHint() adds
// up to, because three things push it smaller and narrower than it wants to be:
// the value inputs are Fixed/Fixed, so the window collapses onto them; the
// readout and the hint are word-wrapped, so a narrow window buys its width back
// in extra lines; and the visible rows change with the array type, which would
// resize it under the pointer every time the type is switched.
//
// Applied on the first show, NOT in the constructor, which is the part that is
// easy to get wrong: the host turns this into a Qt::Tool window after
// constructing it, and QWidget::setWindowFlags() goes through setParent() —
// which throws away the geometry the constructor had just set. By showEvent()
// the flags are settled and the size sticks. The guard keeps a later re-show
// from undoing a resize the user has made since.
void ArrayDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_sized)
        return;
    m_sized = true;
    resize(kDefaultSize);
}

objarray::Kind ArrayDialog::kind() const
{
    return static_cast<objarray::Kind>(m_kind->currentData().toInt());
}

objarray::Params ArrayDialog::params() const
{
    objarray::Params params;
    params.kind = kind();
    params.count = static_cast<int>(std::lround(m_count->value()));
    params.grid.gapMm = m_gap->value();
    params.radial.radiusMm = m_radius->value();
    params.radial.sweepDeg = m_sweep->value();
    params.radial.rotateParts = m_rotateParts->isChecked();
    return params;
}

void ArrayDialog::setPlan(const objarray::Plan& plan)
{
    if (plan.placed <= 0) {
        m_readout->setText(tr("Select a part to repeat."));
        return;
    }

    // %n carries the plural form, which matters at the quantity of one.
    QString text = tr("%n part(s)", nullptr, plan.placed);
    if (plan.kind == objarray::Kind::Radial) {
        if (plan.placed <= 1) {
            text += tr(" · %1 × %2 mm")
                        .arg(plan.totalMm.width(), 0, 'f', 1)
                        .arg(plan.totalMm.height(), 0, 'f', 1);
        } else {
            // The step angle rather than the sweep that was typed: the sweep is
            // already on screen in the field above, while the step is what the
            // full-turn rule resolved it to and is the number that tells the
            // operator whether the ring came out as intended. Magnitude only —
            // which way round it goes is plain on the canvas.
            text += tr(" · every %1° · %2 × %3 mm")
                        .arg(std::abs(plan.stepDeg), 0, 'f', 1)
                        .arg(plan.totalMm.width(), 0, 'f', 1)
                        .arg(plan.totalMm.height(), 0, 'f', 1);
        }
    } else {
        // "7 per row" rather than "7 x 3 rows": the last row is allowed to come
        // out partial, so the column count is the honest number and the height
        // below already says how far down the sheet it reaches.
        text += tr(" · %1 per row · %2 × %3 mm")
                    .arg(plan.columns)
                    .arg(plan.totalMm.width(), 0, 'f', 1)
                    .arg(plan.totalMm.height(), 0, 'f', 1);
    }

    if (plan.fit == objarray::Fit::Clamped) {
        text += QLatin1Char('\n');
        text += plan.placed <= 1
            ? tr("There is no room on the sheet for another copy.")
            : tr("Only %1 of the %2 asked for fit from here.")
                  .arg(plan.placed).arg(plan.requested);
    } else if (plan.fit == objarray::Fit::Overflows) {
        // Not an error and not clamped: every part IS placed, because dropping
        // some would leave a gap-toothed ring rather than a smaller one.
        text += QLatin1Char('\n');
        text += tr("The ring reaches past the edge of the sheet.");
    }
    m_readout->setText(text);
}

void ArrayDialog::refreshKindVisibility()
{
    const bool radial = kind() == objarray::Kind::Radial;
    m_form->setRowVisible(m_gap, !radial);
    m_form->setRowVisible(m_radius, radial);
    m_form->setRowVisible(m_sweep, radial);
    m_form->setRowVisible(m_rotateParts, radial);

    // The shared half of the hint — copies inherit the source's operations —
    // is the one thing that makes this a tool rather than a repeated Ctrl+J,
    // so it is said for both types; only the layout sentence swaps.
    const QString layout = radial
        ? tr("The original stays where it is and becomes the top of the ring, "
             "whose centre sits below it by the radius.")
        : tr("The original stays where it is and the copies grow right and "
             "down from it.");
    m_hint->setText(layout + QLatin1Char(' ')
        + tr("Each copy joins exactly the operations the original belongs to — "
             "if it is already set up to cut and engrave, so is every part on "
             "the sheet."));
}

void ArrayDialog::onAnyChanged()
{
    m_coalesce->start();
}

void ArrayDialog::loadSettings()
{
    const QSettings settings;
    const int storedKind = settings.value(QLatin1String(kSettingsKind),
                                          static_cast<int>(objarray::Kind::Grid)).toInt();
    // findData, not the raw value as an index: the stored int is a Kind, and
    // reading it back as a row would silently break the day a type is inserted
    // anywhere but the end.
    const int row = m_kind->findData(storedKind);
    m_kind->setCurrentIndex(row >= 0 ? row : 0);

    m_count->setValue(settings.value(QLatin1String(kSettingsCount), 8).toDouble());
    m_gap->setValue(settings.value(QLatin1String(kSettingsGap), 5.0).toDouble());
    m_radius->setValue(settings.value(QLatin1String(kSettingsRadius), 40.0).toDouble());
    m_sweep->setValue(settings.value(QLatin1String(kSettingsSweep), 360.0).toDouble());
    m_rotateParts->setChecked(
        settings.value(QLatin1String(kSettingsRotate), true).toBool());
}

void ArrayDialog::saveSettings() const
{
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsKind), m_kind->currentData().toInt());
    settings.setValue(QLatin1String(kSettingsCount), m_count->value());
    settings.setValue(QLatin1String(kSettingsGap), m_gap->value());
    settings.setValue(QLatin1String(kSettingsRadius), m_radius->value());
    settings.setValue(QLatin1String(kSettingsSweep), m_sweep->value());
    settings.setValue(QLatin1String(kSettingsRotate), m_rotateParts->isChecked());
}
