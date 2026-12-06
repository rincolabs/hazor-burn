#include "VirtualMachineWindow.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/viewport/MachineViewport.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>
#include <cmath>

namespace {

QString stateName(ConnectionState state, JobLifecycleState job, const MachineStatus& status)
{
    if (state == ConnectionState::Disconnected)
        return VirtualMachineWindow::tr("Disconnected");
    if (state != ConnectionState::Ready)
        return VirtualMachineWindow::tr("Connecting…");
    if (!status.minor.isEmpty())
        return status.minor;

    switch (job) {
    case JobLifecycleState::Running: return VirtualMachineWindow::tr("Running");
    case JobLifecycleState::Paused:  return VirtualMachineWindow::tr("Paused");
    default: break;
    }

    switch (status.major) {
    case MachineStatus::Major::Idle:  return VirtualMachineWindow::tr("Idle");
    case MachineStatus::Major::Hold:  return VirtualMachineWindow::tr("Hold");
    case MachineStatus::Major::Busy:  return VirtualMachineWindow::tr("Busy");
    case MachineStatus::Major::Alarm: return VirtualMachineWindow::tr("Alarm");
    default: break;
    }

    return VirtualMachineWindow::tr("Connected");
}

} // namespace

VirtualMachineWindow::VirtualMachineWindow(MachineController* controller, QWidget* parent)
    : QDialog(parent)
    , m_controller(controller)
    , m_lastLifecycleState(controller ? controller->lifecycleState() : JobLifecycleState::Idle)
{
    setWindowTitle(tr("Virtual Machine"));
    setModal(false);
    resize(880, 660);

    m_viewport = new MachineViewport(this);
    m_viewport->setMachine(m_controller->profile());

    m_stateLabel = new QLabel(this);
    m_positionLabel = new QLabel(this);
    m_speedLabel = new QLabel(this);
    m_powerLabel = new QLabel(this);

    m_progress = new QProgressBar(this);
    m_progress->setTextVisible(true);
    m_progress->setRange(0, 100);

    auto* readout = new QHBoxLayout;
    readout->addWidget(m_stateLabel);
    readout->addStretch(1);
    readout->addWidget(m_positionLabel);
    readout->addWidget(m_speedLabel);
    readout->addWidget(m_powerLabel);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_viewport, 1);
    layout->addLayout(readout);
    layout->addWidget(m_progress);

    applyTheme();

    // The beam state is NOT taken from here: every motion sample carries what
    // the beam was doing at that instant, and a status word up to a second old
    // laid on top of them would cut the burn it is already in the middle of.
    connect(m_controller, &MachineController::statusChanged,
            this, [this](MachineStatus) { refreshState(); });
    connect(m_controller, &MachineController::connectionStateChanged, this, [this](ConnectionState) {
        // A fresh session starts from a bare bed: the burn on screen belonged
        // to the machine that was connected before it.
        m_viewport->clearTrail();
        m_hasPreviousSample = false;
        m_speedMmPerSec = 0.0;
        refreshState();
    });
    connect(m_controller, &MachineController::lifecycleStateChanged,
            this, &VirtualMachineWindow::onLifecycleState);
    connect(m_controller, &MachineController::progressChanged, this, [this](int done, int total) {
        m_progress->setRange(0, total > 0 ? total : 100);
        m_progress->setValue(done);
    });

    connect(m_controller, &MachineController::motion, this, &VirtualMachineWindow::onMotion);

    refreshState();
}

void VirtualMachineWindow::setMachine(const MachineProfile& profile)
{
    m_viewport->setMachine(profile);
}

void VirtualMachineWindow::setPlannedPath(const cam::Toolpath& toolpath)
{
    m_viewport->setPlannedPath(toolpath);
}

void VirtualMachineWindow::setMaterial(const QRectF& materialUm)
{
    m_viewport->setMaterial(materialUm);
}

// See LiveMonitorWindow::onLifecycleState: a finished run leaves the window
// clean rather than leaving its lines for the next one to be drawn over.
void VirtualMachineWindow::onLifecycleState(JobLifecycleState state)
{
    const bool resuming = m_lastLifecycleState == JobLifecycleState::Paused
                          && state == JobLifecycleState::Running;
    m_lastLifecycleState = state;

    switch (state) {
    case JobLifecycleState::Completed:
    case JobLifecycleState::Aborted:
    case JobLifecycleState::Faulted:
        m_viewport->clearJob();
        m_hasPreviousSample = false;
        m_speedMmPerSec = 0.0;
        m_progress->setValue(0);
        break;
    case JobLifecycleState::Running:
        // Resuming from a pause continues the same run; keep the burn drawn so far.
        if (!resuming) {
            m_viewport->clearJob();
            m_hasPreviousSample = false;
            m_speedMmPerSec = 0.0;
            m_viewport->setPlannedPath(m_controller->lastToolpath());
        }
        break;
    default:
        break;
    }

    refreshState();
}

void VirtualMachineWindow::onMotion(const std::vector<MotionSample>& samples)
{
    for (const MotionSample& sample : samples) {
        if (m_hasPreviousSample) {
            const double seconds = sample.seconds - m_previousSample.seconds;
            // A gap this big is not a slow move, it is two samples that do not
            // belong to the same stretch of time -- the feed fell back to
            // interpolated status reports and back, or the run was paused in
            // between. Dividing across it would print a speed nothing
            // travelled at.
            if (seconds > 0.0 && seconds < 1.0) {
                const double dx = static_cast<double>(sample.pos.x - m_previousSample.pos.x);
                const double dy = static_cast<double>(sample.pos.y - m_previousSample.pos.y);
                m_speedMmPerSec = std::sqrt(dx * dx + dy * dy)
                                  / static_cast<double>(units::kMicronPerMm) / seconds;
            }
        }

        m_viewport->setLaserOn(sample.laserOn);
        m_viewport->setHeadPosition(sample.pos);

        m_previousSample = sample;
        m_hasPreviousSample = true;
    }

    refreshState();
}

void VirtualMachineWindow::refreshState()
{
    const MachineStatus status = m_controller->lastStatus();
    m_stateLabel->setText(
        stateName(m_controller->connectionState(), m_controller->lifecycleState(), status));

    if (m_hasPreviousSample) {
        m_positionLabel->setText(tr("X %1  Y %2 mm")
                                     .arg(units::umToMm(m_previousSample.pos.x), 0, 'f', 2)
                                     .arg(units::umToMm(m_previousSample.pos.y), 0, 'f', 2));
        m_speedLabel->setText(tr("%1 mm/s").arg(m_speedMmPerSec, 0, 'f', 1));
    } else {
        m_positionLabel->setText(tr("X —  Y —"));
        m_speedLabel->setText(tr("— mm/s"));
    }

    m_powerLabel->setText(status.laserPower ? tr("S %1").arg(*status.laserPower, 0, 'f', 0)
                                            : tr("S —"));
}

void VirtualMachineWindow::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();

    setStyleSheet(QStringLiteral("VirtualMachineWindow { background: %1; }")
                      .arg(theme->colorSurface.name()));

    const QString readoutStyle = QStringLiteral("color: %1;").arg(theme->colorTextSecondary.name());
    for (QLabel* label : {m_stateLabel, m_positionLabel, m_speedLabel, m_powerLabel})
        label->setStyleSheet(readoutStyle);
}
