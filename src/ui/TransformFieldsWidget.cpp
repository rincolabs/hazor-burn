#include "TransformFieldsWidget.hpp"

#include "IconUtils.hpp"
#include "ScrubbableValueInput.h"
#include "ToolBarSeparator.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QDoubleSpinBox>
#include <QAbstractSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSize>
#include <QSizePolicy>
#include <QSignalBlocker>

static QLabel* makeTransformLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    auto* t = ThemeManager::instance()->current();
    label->setStyleSheet(QStringLiteral("QLabel { color: %1; }")
                             .arg(t->colorTextSecondary.name()));
    return label;
}

static QPushButton* makeLinkButton(QWidget* parent)
{
    auto* button = new QPushButton(parent);
    button->setIcon(makeIcon(QStringLiteral(":/icons/constrain-proportions.svg")));
    button->setIconSize(QSize(20, 20));
    button->setFixedSize(28, 24);
    button->setCheckable(true);
    button->setChecked(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setToolTip(QObject::tr("Link width and height (constrain proportions)"));
    return button;
}

TransformFieldsWidget::TransformFieldsWidget(TransformFieldsMode mode, QWidget* parent)
    : QWidget(parent)
    , m_mode(mode)
{
    auto* t = ThemeManager::instance()->current();

    m_wInput = makeInput(0.01, 100000.0, 2, tr(" mm"), this);
    m_hInput = makeInput(0.01, 100000.0, 2, tr(" mm"), this);
    m_xInput = makeInput(-100000.0, 100000.0, 2, tr(" mm"), this);
    m_yInput = makeInput(-100000.0, 100000.0, 2, tr(" mm"), this);
    m_rotInput = new ScrubbableValueInput(QString(), -360.0, 360.0, 0.0,
                                          QString::fromUtf8("°"), 1.0, this);
    m_rotInput->setDecimals(2);
    m_linkButton = makeLinkButton(this);
    if (m_mode == TransformFieldsMode::PropertiesPanel)
        m_linkButton->setIconSize(QSize(18, 18));

    if (m_mode == TransformFieldsMode::OptionsBar) {
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(5);

        row->addWidget(makeTransformLabel(tr("X:"), this));
        row->addWidget(m_xInput);
        row->addWidget(makeTransformLabel(tr("Y:"), this));
        row->addWidget(m_yInput);
        row->addWidget(new ToolBarSeparator(this));
        row->addWidget(makeTransformLabel(tr("W:"), this));
        row->addWidget(m_wInput);
        row->addWidget(m_linkButton);
        row->addWidget(makeTransformLabel(tr("H:"), this));
        row->addWidget(m_hInput);
        row->addSpacing(t->spaceSM);
        row->addWidget(makeTransformLabel(QString::fromUtf8("∠"), this));
        row->addWidget(m_rotInput);

        for (auto* input : { m_xInput, m_yInput, m_wInput, m_hInput })
            input->setFixedWidth(92);
        m_rotInput->setFixedWidth(92);

        // Match visual left-to-right order (X → Y → W → H → Rot) rather than
        // member construction order.
        setTabOrder(m_xInput, m_yInput);
        setTabOrder(m_yInput, m_wInput);
        setTabOrder(m_wInput, m_hInput);
        setTabOrder(m_hInput, m_rotInput);
    } else {
        auto* grid = new QGridLayout(this);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(t->spaceSM);
        grid->setVerticalSpacing(t->spaceSM);
        grid->addWidget(m_linkButton, 0, 0, 2, 1);
        grid->addWidget(makeTransformLabel(tr("W:"), this), 0, 1);
        grid->addWidget(m_wInput, 0, 2, Qt::AlignLeft);
        grid->addWidget(makeTransformLabel(tr("X:"), this), 0, 3);
        grid->addWidget(m_xInput, 0, 4, Qt::AlignLeft);
        grid->addWidget(makeTransformLabel(tr("H:"), this), 1, 1);
        grid->addWidget(m_hInput, 1, 2, Qt::AlignLeft);
        grid->addWidget(makeTransformLabel(tr("Y:"), this), 1, 3);
        grid->addWidget(m_yInput, 1, 4, Qt::AlignLeft);
        grid->addWidget(makeTransformLabel(QString::fromUtf8("∠"), this), 2, 1);
        grid->addWidget(m_rotInput, 2, 2, Qt::AlignLeft);
        m_rotationActions = new QHBoxLayout();
        m_rotationActions->setContentsMargins(0, 0, 0, 0);
        m_rotationActions->setSpacing(t->spaceSM);
        grid->addLayout(m_rotationActions, 2, 3, 1, 2, Qt::AlignLeft);
        for (auto* input : { m_wInput, m_hInput, m_xInput, m_yInput }) {
            input->setMaximumWidth(100);
            input->setMinimumWidth(52);
        }
        m_rotInput->setMaximumWidth(100);
        m_rotInput->setMinimumWidth(52);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    auto bindSpinBox = [this](int field, QDoubleSpinBox* input) {
        connect(input, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, [this, field](double) { m_dirty[field] = true; });
        connect(input, &QDoubleSpinBox::editingFinished, this, [this, field, input]() {
            emitCommitted(field, input);
        });
    };
    bindSpinBox(FieldWidth, m_wInput);
    bindSpinBox(FieldHeight, m_hInput);
    bindSpinBox(FieldX, m_xInput);
    bindSpinBox(FieldY, m_yInput);
    connect(m_rotInput, &ScrubbableValueInput::editingFinished, this, [this](double value) {
        if (!m_rotInput || !m_rotInput->isEnabled())
            return;
        emit fieldEdited(FieldRotation, value);
    });
}

bool TransformFieldsWidget::proportionsLocked() const
{
    return m_linkButton && m_linkButton->isChecked();
}

void TransformFieldsWidget::setTransformValues(double widthMm, double heightMm,
                                               double posX, double posY,
                                               double rotationDeg)
{
    // A field the user has ACTUALLY started typing/stepping in is NOT refreshed:
    // overwriting uncommitted text would silently discard half-typed input.
    //
    // A field that merely has focus WITHOUT user edits MUST still refresh — for
    // example when Tab moves focus from W to H before W's editingFinished runs:
    // under locked proportions H just received focus (hasFocus() == true) and
    // has not been typed into yet, so it needs the newly scaled height (and
    // selectAll() so immediate typing still replaces it). Skipping H there left
    // H holding the old height and reverted W as soon as focus left H.
    auto assign = [this](QDoubleSpinBox* input, double value, int fieldId) {
        if (!input)
            return;
        auto* edit = input->findChild<QLineEdit*>();
        const bool hasTypedEdits = edit && edit->isModified();
        if (input->hasFocus() && (hasTypedEdits || m_dirty[fieldId]))
            return;
        {
            QSignalBlocker blocker(input);
            input->setValue(value);
        }
        m_dirty[fieldId] = false;
        if (input->hasFocus())
            input->selectAll();
    };

    assign(m_wInput, widthMm, FieldWidth);
    assign(m_hInput, heightMm, FieldHeight);
    assign(m_xInput, posX, FieldX);
    assign(m_yInput, posY, FieldY);
    if (m_rotInput && !m_rotInput->isEditingText()) {
        QSignalBlocker blocker(m_rotInput);
        m_rotInput->setValue(rotationDeg);
    }
}

void TransformFieldsWidget::setFieldsEnabled(bool enabled)
{
    m_wInput->setEnabled(enabled);
    m_hInput->setEnabled(enabled);
    m_xInput->setEnabled(enabled);
    m_yInput->setEnabled(enabled);
    m_rotInput->setEnabled(enabled);
    m_linkButton->setEnabled(enabled);
}

void TransformFieldsWidget::setRotationActions(QWidget* first, QWidget* second)
{
    if (!m_rotationActions)
        return;
    if (first)
        m_rotationActions->addWidget(first);
    if (second)
        m_rotationActions->addWidget(second);
}

QDoubleSpinBox* TransformFieldsWidget::makeInput(double min, double max,
                                                 int decimals,
                                                 const QString& suffix,
                                                 QWidget* parent)
{
    auto* input = new QDoubleSpinBox(parent);
    input->setRange(min, max);
    input->setDecimals(decimals);
    input->setSingleStep(1.0);
    input->setSuffix(suffix);
    input->setButtonSymbols(QAbstractSpinBox::NoButtons);
    input->setKeyboardTracking(false);
    input->setAlignment(Qt::AlignRight);
    input->setFixedHeight(24);
    return input;
}

void TransformFieldsWidget::emitCommitted(int field, QDoubleSpinBox* input)
{
    if (!input || !input->isEnabled() || field < 0 || field >= static_cast<int>(m_dirty.size()))
        return;
    if (!m_dirty[field])
        return;
    m_dirty[field] = false;
    emit fieldEdited(field, input->value());
}
