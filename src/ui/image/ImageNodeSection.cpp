#include "ImageNodeSection.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppCheckBox.hpp"

#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

ImageNodeSection::ImageNodeSection(const QString& title, QWidget* contents, Kind kind,
                                   bool initiallyOpen, QWidget* parent)
    : QWidget(parent)
    , m_contents(contents)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("imageNodeSectionHeader"));
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(6, 4, 6, 4);
    headerLayout->setSpacing(2);

    const auto makeButton = [header](const QString& text, const QString& toolTip) {
        auto* button = new QToolButton(header);
        button->setObjectName(QStringLiteral("imageNodeSectionButton"));
        button->setText(text);
        button->setToolTip(toolTip);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        return button;
    };

    if (kind == Adjustment) {
        m_enable = new AppCheckBox(header);
        m_enable->setToolTip(tr("Include this adjustment"));
        m_enable->setChecked(true);
        headerLayout->addWidget(m_enable);
    }

    m_toggle = new QToolButton(header);
    m_toggle->setObjectName(QStringLiteral("imageNodeSectionTitle"));
    m_toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_toggle->setText(title);
    m_toggle->setCheckable(true);
    m_toggle->setChecked(initiallyOpen);
    m_toggle->setArrowType(initiallyOpen ? Qt::DownArrow : Qt::RightArrow);
    m_toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    headerLayout->addWidget(m_toggle, 1);

    auto* reset = makeButton(QString::fromUtf8("↺"), tr("Reset this node"));
    headerLayout->addWidget(reset);

    if (kind == Adjustment) {
        m_up = makeButton(QString::fromUtf8("▲"), tr("Move up in the stack"));
        m_down = makeButton(QString::fromUtf8("▼"), tr("Move down in the stack"));
        m_remove = makeButton(QString::fromUtf8("✕"), tr("Remove this adjustment"));
        headerLayout->addWidget(m_up);
        headerLayout->addWidget(m_down);
        headerLayout->addWidget(m_remove);
    }

    layout->addWidget(header);
    contents->setParent(this);
    contents->setObjectName(QStringLiteral("imageNodeSectionContents"));
    contents->setVisible(initiallyOpen);
    layout->addWidget(contents);

    connect(m_toggle, &QToolButton::toggled, this, [this](bool open) {
        m_contents->setVisible(open);
        m_toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    });
    connect(reset, &QToolButton::clicked, this, &ImageNodeSection::resetRequested);
    if (m_enable) {
        connect(m_enable, &QCheckBox::toggled,
                this, &ImageNodeSection::enabledChanged);
    }
    if (m_up) connect(m_up, &QToolButton::clicked, this, &ImageNodeSection::moveUpRequested);
    if (m_down) connect(m_down, &QToolButton::clicked, this, &ImageNodeSection::moveDownRequested);
    if (m_remove) connect(m_remove, &QToolButton::clicked, this, &ImageNodeSection::removeRequested);
}

void ImageNodeSection::setTitle(const QString& title)
{
    m_toggle->setText(title);
}

void ImageNodeSection::setNodeEnabled(bool enabled)
{
    if (!m_enable)
        return;
    const QSignalBlocker blocker(m_enable);
    m_enable->setChecked(enabled);
}

void ImageNodeSection::setOrderAvailability(bool canMoveUp, bool canMoveDown)
{
    if (m_up) m_up->setEnabled(canMoveUp);
    if (m_down) m_down->setEnabled(canMoveDown);
}

void ImageNodeSection::setOpen(bool open)
{
    m_toggle->setChecked(open);
}
