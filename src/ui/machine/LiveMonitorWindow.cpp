#include "LiveMonitorWindow.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/viewport/MachineViewport.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>

namespace {

QString stateName(ConnectionState state, const MachineStatus& status)
{
    if (state == ConnectionState::Disconnected)
        return LiveMonitorWindow::tr("Disconnected");
    if (state != ConnectionState::Ready)
        return LiveMonitorWindow::tr("Connecting…");
    if (!status.minor.isEmpty())
        return status.minor;

    switch (status.major) {
    case MachineStatus::Major::Idle:  return LiveMonitorWindow::tr("Idle");
    case MachineStatus::Major::Hold:  return LiveMonitorWindow::tr("Hold");
    case MachineStatus::Major::Busy:  return LiveMonitorWindow::tr("Running");
    case MachineStatus::Major::Alarm: return LiveMonitorWindow::tr("Alarm");
    default: break;
    }

    return LiveMonitorWindow::tr("Connected");
}

} // namespace

LiveMonitorWindow::LiveMonitorWindow(MachineController* controller, QWidget* parent)
    : QDialog(parent)
    , m_controller(controller)
    , m_lastLifecycleState(controller ? controller->lifecycleState() : JobLifecycleState::Idle)
{
    setWindowTitle(tr("Live Monitor — %1").arg(controller->profile().name));
    setModal(false);
    resize(880, 660);

    m_viewport = new MachineViewport(this);
    m_viewport->setMachine(m_controller->profile());

    m_stateLabel = new QLabel(this);
    m_positionLabel = new QLabel(this);
    m_powerLabel = new QLabel(this);
    m_sourceLabel = new QLabel(tr("Position as reported by the controller"), this);

    m_progress = new QProgressBar(this);
    m_progress->setTextVisible(true);
    m_progress->setRange(0, 100);

    auto* readout = new QHBoxLayout;
    readout->addWidget(m_stateLabel);
    readout->addStretch(1);
    readout->addWidget(m_positionLabel);
    readout->addWidget(m_powerLabel);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_viewport, 1);
    layout->addWidget(m_sourceLabel);
    layout->addLayout(readout);
    layout->addWidget(m_progress);

    applyTheme();

    connect(m_controller, &MachineController::motion, this, &LiveMonitorWindow::onMotion);
    // The beam state is NOT taken from here: every motion sample carries what
    // the beam was doing at that instant.
    connect(m_controller, &MachineController::statusChanged,
            this, [this](MachineStatus) { refreshState(); });
    connect(m_controller, &MachineController::connectionStateChanged, this, [this](ConnectionState) {
        m_viewport->clearTrail();
        m_hasSample = false;
        refreshState();
    });
    connect(m_controller, &MachineController::progressChanged, this, [this](int done, int total) {
        m_progress->setRange(0, total > 0 ? total : 100);
        m_progress->setValue(done);
    });
    connect(m_controller, &MachineController::lifecycleStateChanged,
            this, &LiveMonitorWindow::onLifecycleState);

    refreshState();
}

void LiveMonitorWindow::setMachine(const MachineProfile& profile)
{
    setWindowTitle(tr("Live Monitor — %1").arg(profile.name));
    m_viewport->setMachine(profile);
}

void LiveMonitorWindow::setPlannedPath(const cam::Toolpath& toolpath)
{
    m_viewport->setPlannedPath(toolpath);
}

void LiveMonitorWindow::setMaterial(const QRectF& materialUm)
{
    m_viewport->setMaterial(materialUm);
}

// A run that is over has nothing left to show, and the next one must not start
// on top of it: the lines on screen belong to a job that has finished, and
// leaving them there made every job after the first look like it inherited the
// last one's burn. The planned path goes with them -- it described that job.
void LiveMonitorWindow::onLifecycleState(JobLifecycleState state)
{
    const bool resuming = m_lastLifecycleState == JobLifecycleState::Paused
                          && state == JobLifecycleState::Running;
    m_lastLifecycleState = state;

    switch (state) {
    case JobLifecycleState::Completed:
    case JobLifecycleState::Aborted:
    case JobLifecycleState::Faulted:
        m_viewport->clearJob();
        m_hasSample = false;
        m_progress->setValue(0);
        break;
    case JobLifecycleState::Running:
        // Resuming from a feed hold continues the same run -- clearing the
        // viewport here would erase everything burned before the pause.
        if (!resuming) {
            // Belt and braces: whatever is on screen predates this run.
            m_viewport->clearJob();
            m_hasSample = false;
            m_viewport->setPlannedPath(m_controller->lastToolpath());
        }
        break;
    default:
        break;
    }

    refreshState();
}

// Sample for sample, with nothing invented in between -- what the feed is made
// of, and how finely, is the controller's business.
void LiveMonitorWindow::onMotion(const std::vector<MotionSample>& samples)
{
    for (const MotionSample& sample : samples) {
        m_viewport->setLaserOn(sample.laserOn);
        m_viewport->setHeadPosition(sample.pos);
    }

    m_lastSample = samples.back();
    m_hasSample = true;

    refreshState();
}

void LiveMonitorWindow::refreshState()
{
    const MachineStatus status = m_controller->lastStatus();

    m_stateLabel->setText(stateName(m_controller->connectionState(), status));
    m_positionLabel->setText(m_hasSample ? tr("X %1  Y %2 mm")
                                               .arg(units::umToMm(m_lastSample.pos.x), 0, 'f', 2)
                                               .arg(units::umToMm(m_lastSample.pos.y), 0, 'f', 2)
                                         : tr("X —  Y —"));
    m_powerLabel->setText(status.laserPower ? tr("S %1").arg(*status.laserPower, 0, 'f', 0)
                                            : tr("S —"));
}

void LiveMonitorWindow::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();

    setStyleSheet(QStringLiteral("LiveMonitorWindow { background: %1; }")
                      .arg(theme->colorSurface.name()));

    const QString secondary = QStringLiteral("color: %1;").arg(theme->colorTextSecondary.name());
    for (QLabel* label : {m_stateLabel, m_positionLabel, m_powerLabel})
        label->setStyleSheet(secondary);
    m_sourceLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme->colorTextDisabled.name()));
}
