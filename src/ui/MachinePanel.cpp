#include "MachinePanel.hpp"
#include "geometry/Units.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/IconUtils.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QVariant>

namespace {

QString connectionStateLabel(ConnectionState state)
{
    switch (state) {
        case ConnectionState::Disconnected: return MachinePanel::tr("Disconnected");
        case ConnectionState::Connecting:   return MachinePanel::tr("Connecting…");
        case ConnectionState::Connected:    return MachinePanel::tr("Connected");
        case ConnectionState::Validating:   return MachinePanel::tr("Validating…");
        case ConnectionState::Ready:        return MachinePanel::tr("Ready");
    }
    return QString();
}

QString statusMajorLabel(MachineStatus::Major major)
{
    switch (major) {
        case MachineStatus::Major::Idle:         return MachinePanel::tr("Idle");
        case MachineStatus::Major::Hold:         return MachinePanel::tr("Hold");
        case MachineStatus::Major::Busy:         return MachinePanel::tr("Busy");
        case MachineStatus::Major::Alarm:        return MachinePanel::tr("Alarm");
        case MachineStatus::Major::Disconnected: return MachinePanel::tr("Disconnected");
    }
    return QString();
}

} // namespace

MachinePanel::MachinePanel(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("machinePanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setupUi();
}

void MachinePanel::setupUi()
{
    auto* t = ThemeManager::instance()->current();
    auto* mainLay = new QVBoxLayout(this);
    mainLay->setContentsMargins(t->spaceMD, t->spaceMD, t->spaceMD, t->spaceMD);
    mainLay->setSpacing(t->spaceSM);

    auto* titleLabel = new QLabel(tr("<b>Machine</b>"), this);
    mainLay->addWidget(titleLabel);

    auto* selectRow = new QHBoxLayout();
    m_machineCombo = new QComboBox(this);
    selectRow->addWidget(m_machineCombo, 1);
    m_manageBtn = new QPushButton(tr("Manage Machines…"), this);
    m_manageBtn->setIcon(makeIcon(QStringLiteral(":/icons/machine-manage.svg")));
    m_manageBtn->setIconSize(QSize(18, 18));
    selectRow->addWidget(m_manageBtn);
    mainLay->addLayout(selectRow);

    auto* connectRow = new QHBoxLayout();
    m_connectBtn = new QPushButton(tr("Connect"), this);
    m_disconnectBtn = new QPushButton(tr("Disconnect"), this);
    m_connectBtn->setIcon(makeIcon(QStringLiteral(":/icons/machine-connect.svg")));
    m_connectBtn->setIconSize(QSize(18, 18));
    m_disconnectBtn->setIcon(makeIcon(QStringLiteral(":/icons/machine-disconnect.svg")));
    m_disconnectBtn->setIconSize(QSize(18, 18));
    connectRow->addWidget(m_connectBtn);
    connectRow->addWidget(m_disconnectBtn);
    mainLay->addLayout(connectRow);

    auto* form = new QFormLayout();
    m_statusLabel = new QLabel(connectionStateLabel(ConnectionState::Disconnected), this);
    form->addRow(tr("Status:"), m_statusLabel);
    m_firmwareLabel = new QLabel(tr("—"), this);
    form->addRow(tr("Firmware:"), m_firmwareLabel);
    m_positionLabel = new QLabel(tr("—"), this);
    // Says which frame these two numbers are in: the session maps the
    // controller's own axes back through the machine's origin setting before
    // emitting them, so they are canvas coordinates and will NOT match a
    // GRBL console's X/Y on a machine with a mirrored or swapped axis.
    m_positionLabel->setToolTip(tr(
        "Head position in canvas coordinates (origin at the top-left of the "
        "work area, Y downward) — not the controller's raw axis readout."));
    form->addRow(tr("Position:"), m_positionLabel);
    mainLay->addLayout(form);

    auto* jogGrid = new QGridLayout();
    auto* jogUp = new QPushButton(makeIcon(QStringLiteral(":/icons/machine-jog-up.svg")), QString(), this);
    auto* jogDown = new QPushButton(makeIcon(QStringLiteral(":/icons/machine-jog-down.svg")), QString(), this);
    auto* jogLeft = new QPushButton(makeIcon(QStringLiteral(":/icons/machine-jog-left.svg")), QString(), this);
    auto* jogRight = new QPushButton(makeIcon(QStringLiteral(":/icons/machine-jog-right.svg")), QString(), this);
    m_jogButtons = {jogUp, jogDown, jogLeft, jogRight};
    for (QPushButton* jogButton : m_jogButtons)
        jogButton->setIconSize(QSize(20, 20));
    jogUp->setToolTip(tr("Jog up"));
    jogUp->setAccessibleName(tr("Jog up"));
    jogDown->setToolTip(tr("Jog down"));
    jogDown->setAccessibleName(tr("Jog down"));
    jogLeft->setToolTip(tr("Jog left"));
    jogLeft->setAccessibleName(tr("Jog left"));
    jogRight->setToolTip(tr("Jog right"));
    jogRight->setAccessibleName(tr("Jog right"));
    jogGrid->addWidget(jogUp, 0, 1);
    jogGrid->addWidget(jogLeft, 1, 0);
    jogGrid->addWidget(jogRight, 1, 2);
    jogGrid->addWidget(jogDown, 2, 1);
    mainLay->addLayout(jogGrid);

    // A fixed 1mm step -- no profile field models a configurable jog
    // increment yet (same honesty gap GrblSession::jog() itself flags for
    // jog speed).
    constexpr units::Micron kJogStepUm = 1000;
    connect(jogUp, &QPushButton::clicked, this, [this]() { emit jogRequested(0, -kJogStepUm); });
    connect(jogDown, &QPushButton::clicked, this, [this]() { emit jogRequested(0, kJogStepUm); });
    connect(jogLeft, &QPushButton::clicked, this, [this]() { emit jogRequested(-kJogStepUm, 0); });
    connect(jogRight, &QPushButton::clicked, this, [this]() { emit jogRequested(kJogStepUm, 0); });

    auto* actionRow = new QHBoxLayout();
    m_homeBtn = new QPushButton(tr("Home"), this);
    m_frameBtn = new QPushButton(tr("Frame"), this);
    m_homeBtn->setIcon(makeIcon(QStringLiteral(":/icons/machine-home.svg")));
    m_homeBtn->setIconSize(QSize(18, 18));
    m_frameBtn->setIcon(makeIcon(QStringLiteral(":/icons/machine-frame.svg")));
    m_frameBtn->setIconSize(QSize(18, 18));
    actionRow->addWidget(m_homeBtn);
    actionRow->addWidget(m_frameBtn);
    // The companion to JobValidator's alarm gate (GRBL `$X`): a machine
    // with homing disabled that tripped a soft limit has no other way out
    // of refusing every job.
    m_unlockBtn = new QPushButton(tr("Unlock"), this);
    m_unlockBtn->setToolTip(tr("Clear the controller's alarm lock"));
    actionRow->addWidget(m_unlockBtn);
    mainLay->addLayout(actionRow);

    auto* presetRow = new QHBoxLayout();
    m_presetsBtn = new QPushButton(tr("Presets…"), this);
    m_presetsBtn->setToolTip(tr("Materials, operations, flows and positions for this machine"));
    connect(m_presetsBtn, &QPushButton::clicked, this, [this]() { emit presetsRequested(); });
    presetRow->addWidget(m_presetsBtn);
    m_goToPositionBtn = new QPushButton(tr("Go to Position…"), this);
    m_goToPositionBtn->setToolTip(tr("Rapid to a saved position on this machine"));
    connect(m_goToPositionBtn, &QPushButton::clicked, this, [this]() { emit goToPositionRequested(); });
    presetRow->addWidget(m_goToPositionBtn);
    mainLay->addLayout(presetRow);
    mainLay->addStretch();

    connect(ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() { applyTheme(); });
    applyTheme();

    connect(m_machineCombo, &QComboBox::activated, this, [this](int index) {
        if (m_updatingCombo || index < 0) return;
        emit machineSelected(static_cast<MachineId>(m_machineCombo->itemData(index).toULongLong()));
    });
    connect(m_manageBtn, &QPushButton::clicked, this, [this]() { emit manageMachinesRequested(); });
    connect(m_connectBtn, &QPushButton::clicked, this, [this]() { emit connectRequested(); });
    connect(m_disconnectBtn, &QPushButton::clicked, this, [this]() { emit disconnectRequested(); });
    connect(m_homeBtn, &QPushButton::clicked, this, [this]() { emit homeRequested(); });
    connect(m_frameBtn, &QPushButton::clicked, this, [this]() { emit frameRequested(); });
    connect(m_unlockBtn, &QPushButton::clicked, this, [this]() { emit unlockRequested(); });

    updateButtons();
}

void MachinePanel::applyTheme()
{
    auto* th = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral("MachinePanel { background: %1; color: %2; }")
        .arg(th->colorSurface.name(), th->colorTextPrimary.name()));
}

void MachinePanel::setProfiles(const std::vector<MachineProfile>& profiles, MachineId selected)
{
    m_updatingCombo = true;
    m_machineCombo->clear();
    for (const MachineProfile& profile : profiles)
        m_machineCombo->addItem(profile.name, QVariant::fromValue<qulonglong>(profile.id));
    for (int i = 0; i < m_machineCombo->count(); ++i) {
        if (static_cast<MachineId>(m_machineCombo->itemData(i).toULongLong()) == selected) {
            m_machineCombo->setCurrentIndex(i);
            break;
        }
    }
    m_updatingCombo = false;
}

void MachinePanel::setConnectionState(ConnectionState state)
{
    m_connectionState = state;
    m_statusLabel->setText(connectionStateLabel(state));
    updateButtons();
}

void MachinePanel::setLifecycleState(JobLifecycleState state)
{
    m_lifecycleState = state;
    updateButtons();
}

void MachinePanel::setFirmwareInfo(const FirmwareInfo& info)
{
    m_firmwareLabel->setText(info.name.isEmpty()
        ? tr("—")
        : tr("%1 %2%3").arg(info.name, info.version, info.validated ? QString() : tr(" (unvalidated)")));
}

void MachinePanel::setCapabilities(const ControllerCapabilities& capabilities)
{
    m_capabilities = capabilities;
    updateButtons();
}

void MachinePanel::setMachineStatus(const MachineStatus& status)
{
    m_statusLabel->setText(tr("%1 — %2").arg(connectionStateLabel(m_connectionState), statusMajorLabel(status.major)));
}

void MachinePanel::setPosition(geometry::PointUm position)
{
    m_positionLabel->setText(tr("%1, %2 mm")
        .arg(units::umToMm(position.x), 0, 'f', 2)
        .arg(units::umToMm(position.y), 0, 'f', 2));
}

void MachinePanel::updateButtons()
{
    const bool ready = m_connectionState == ConnectionState::Ready;
    const bool disconnected = m_connectionState == ConnectionState::Disconnected;
    // Connection state alone used to decide these, and it stays Ready for
    // the whole duration of a run -- so Home and Frame were live mid-job
    // while the jog buttons, being locals, were never disabled at all. Each
    // of those writes a line straight to the transport, outside the
    // character-counting window, which overflows grbl's 128-byte RX buffer
    // and DROPS characters out of a queued G1. GrblSession refuses them now
    // regardless (that is the authoritative gate); this stops the UI
    // offering an action that would be silently discarded.
    // Planning and Compiling count as in flight too: the job is being
    // prepared on MachineController's worker, and a Frame (or a Home) pressed
    // in that window asks it to plan something else -- which would supersede
    // the run the operator is already waiting on.
    const bool jobInFlight = m_lifecycleState == JobLifecycleState::Running
        || m_lifecycleState == JobLifecycleState::Paused
        || m_lifecycleState == JobLifecycleState::Queued
        || m_lifecycleState == JobLifecycleState::Planning
        || m_lifecycleState == JobLifecycleState::Compiling;
    const bool manualOk = ready && !jobInFlight;

    m_connectBtn->setEnabled(disconnected);
    m_disconnectBtn->setEnabled(!disconnected);
    for (QPushButton* jogButton : m_jogButtons)
        jogButton->setEnabled(manualOk);
    const bool homingSupported = m_capabilities.homing;
    m_homeBtn->setEnabled(manualOk && homingSupported);
    m_homeBtn->setToolTip(homingSupported
        ? tr("Run the controller's homing cycle")
        : tr("Homing is not supported or is disabled on this machine"));
    m_unlockBtn->setEnabled(manualOk);
    // Frame walks the gantry around the job's bounding box at rapid speed,
    // so it needs a plan that passed validation -- but it makes that plan
    // itself now, from the live document on each click, so there is nothing
    // for the lifecycle to gate here. MachineController::frame() is still
    // what refuses an invalid one, bounds errors included.
    m_frameBtn->setEnabled(manualOk);
}
