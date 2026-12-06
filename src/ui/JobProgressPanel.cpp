#include "JobProgressPanel.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/IconUtils.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

namespace {

QString lifecycleLabel(JobLifecycleState state)
{
    switch (state) {
        case JobLifecycleState::Idle:          return JobProgressPanel::tr("Idle");
        case JobLifecycleState::Planning:      return JobProgressPanel::tr("Planning…");
        case JobLifecycleState::PlanFailed:    return JobProgressPanel::tr("Plan failed");
        case JobLifecycleState::Planned:       return JobProgressPanel::tr("Planned");
        case JobLifecycleState::Validated:     return JobProgressPanel::tr("Validated");
        case JobLifecycleState::Invalid:       return JobProgressPanel::tr("Invalid");
        case JobLifecycleState::Compiling:     return JobProgressPanel::tr("Compiling…");
        case JobLifecycleState::Compiled:      return JobProgressPanel::tr("Compiled");
        case JobLifecycleState::CompileFailed: return JobProgressPanel::tr("Compile failed");
        case JobLifecycleState::Queued:        return JobProgressPanel::tr("Queued");
        case JobLifecycleState::Running:       return JobProgressPanel::tr("Running");
        case JobLifecycleState::Paused:        return JobProgressPanel::tr("Paused");
        case JobLifecycleState::Completed:     return JobProgressPanel::tr("Completed");
        case JobLifecycleState::Aborted:       return JobProgressPanel::tr("Aborted");
        case JobLifecycleState::Faulted:       return JobProgressPanel::tr("Faulted");
    }
    return QString();
}

// "4 min 12 s", "38 s", "1 h 06 min" -- the resolution a user needs to
// decide whether to stand there and watch, not a stopwatch reading.
QString formatDuration(double seconds)
{
    if (!(seconds > 0.0)) return JobProgressPanel::tr("—");
    const int total = static_cast<int>(seconds + 0.5);
    const int hours = total / 3600;
    const int minutes = (total % 3600) / 60;
    const int secs = total % 60;
    if (hours > 0) return JobProgressPanel::tr("%1 h %2 min").arg(hours).arg(minutes, 2, 10, QLatin1Char('0'));
    if (minutes > 0) return JobProgressPanel::tr("%1 min %2 s").arg(minutes).arg(secs, 2, 10, QLatin1Char('0'));
    return JobProgressPanel::tr("%1 s").arg(secs);
}

} // namespace

JobProgressPanel::JobProgressPanel(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("jobProgressPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setupUi();
}

void JobProgressPanel::setupUi()
{
    auto* t = ThemeManager::instance()->current();
    auto* mainLay = new QVBoxLayout(this);
    mainLay->setContentsMargins(t->spaceMD, t->spaceMD, t->spaceMD, t->spaceMD);
    mainLay->setSpacing(t->spaceSM);

    auto* titleLabel = new QLabel(tr("<b>Job</b>"), this);
    mainLay->addWidget(titleLabel);

    m_stateLabel = new QLabel(lifecycleLabel(JobLifecycleState::Idle), this);
    mainLay->addWidget(m_stateLabel);

    m_estimateLabel = new QLabel(tr("No plan yet"), this);
    m_estimateLabel->setWordWrap(true);
    mainLay->addWidget(m_estimateLabel);

    auto* planRow = new QHBoxLayout();
    m_planBtn = new QPushButton(tr("Plan"), this);
    m_submitBtn = new QPushButton(tr("Submit"), this);
    m_submitBtn->setIcon(makeIcon(QStringLiteral(":/icons/job-start.svg")));
    m_submitBtn->setIconSize(QSize(18, 18));
    planRow->addWidget(m_planBtn);
    planRow->addWidget(m_submitBtn);
    mainLay->addLayout(planRow);

    m_issuesList = new QListWidget(this);
    m_issuesList->setMaximumHeight(100);
    mainLay->addWidget(m_issuesList);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 1);
    m_progressBar->setValue(0);
    mainLay->addWidget(m_progressBar);

    auto* runRow = new QHBoxLayout();
    m_pauseBtn = new QPushButton(tr("Pause"), this);
    m_resumeBtn = new QPushButton(tr("Resume"), this);
    m_stopBtn = new QPushButton(tr("Stop"), this);
    m_pauseBtn->setIcon(makeIcon(QStringLiteral(":/icons/job-pause.svg")));
    m_pauseBtn->setIconSize(QSize(18, 18));
    m_resumeBtn->setIcon(makeIcon(QStringLiteral(":/icons/job-resume.svg")));
    m_resumeBtn->setIconSize(QSize(18, 18));
    m_stopBtn->setIcon(makeIcon(QStringLiteral(":/icons/job-stop.svg")));
    m_stopBtn->setIconSize(QSize(18, 18));
    runRow->addWidget(m_pauseBtn);
    runRow->addWidget(m_resumeBtn);
    runRow->addWidget(m_stopBtn);
    mainLay->addLayout(runRow);
    mainLay->addStretch();

    connect(ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() { applyTheme(); });
    applyTheme();

    connect(m_planBtn, &QPushButton::clicked, this, [this]() { emit planRequested(); });
    connect(m_submitBtn, &QPushButton::clicked, this, [this]() { emit submitRequested(); });
    connect(m_pauseBtn, &QPushButton::clicked, this, [this]() { emit pauseRequested(); });
    connect(m_resumeBtn, &QPushButton::clicked, this, [this]() { emit resumeRequested(); });
    connect(m_stopBtn, &QPushButton::clicked, this, [this]() { emit stopRequested(); });

    updateButtons();
}

void JobProgressPanel::applyTheme()
{
    auto* th = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral("JobProgressPanel { background: %1; color: %2; }")
        .arg(th->colorSurface.name(), th->colorTextPrimary.name()));
    if (m_estimateLabel)
        m_estimateLabel->setStyleSheet(QStringLiteral("color: %1;").arg(th->colorTextSecondary.name()));
}

void JobProgressPanel::setLifecycleState(JobLifecycleState state)
{
    m_state = state;
    m_stateLabel->setText(lifecycleLabel(state));
    updateButtons();
}

void JobProgressPanel::setValidation(const ValidationResult& result)
{
    m_issuesList->clear();
    for (const ValidationIssue& issue : result.issues) {
        const QString prefix = issue.severity == ValidationSeverity::Error
            ? QStringLiteral("[error] ") : QStringLiteral("[warning] ");
        m_issuesList->addItem(prefix + issue.message);
    }
}

void JobProgressPanel::setEstimate(const cam::JobEstimate& estimate, bool hasPlan)
{
    if (!hasPlan) {
        m_estimateLabel->setText(tr("No plan yet"));
        return;
    }
    // The estimate ignores acceleration (Estimate.cpp says so itself), so it
    // is labelled as an estimate and shown with the distances it is derived
    // from -- a figure whose basis is visible is one an operator can learn
    // to correct for.
    m_estimateLabel->setText(tr("Estimate: %1 — %2 m cut, %3 m travel")
        .arg(formatDuration(estimate.estimatedSeconds))
        .arg(estimate.cutDistanceUm / 1.0e6, 0, 'f', 2)
        .arg(estimate.travelDistanceUm / 1.0e6, 0, 'f', 2));
}

void JobProgressPanel::setProgress(int done, int total)
{
    if (total <= 0) {
        m_progressBar->setRange(0, 0); // unknown total -- the "busy" marquee, §C.6
        return;
    }
    m_progressBar->setRange(0, total);
    m_progressBar->setValue(done);
}

void JobProgressPanel::updateButtons()
{
    // Planning, Compiling and Queued are states the controller is BUSY in, not
    // only Running and Paused: planning and compiling run on its worker now
    // and a second click would supersede the calculation the operator is
    // already waiting on -- which, for Submit, means the job they asked to run
    // is silently dropped in favour of a fresh one.
    const bool busy = m_state == JobLifecycleState::Planning
        || m_state == JobLifecycleState::Compiling
        || m_state == JobLifecycleState::Queued
        || m_state == JobLifecycleState::Running
        || m_state == JobLifecycleState::Paused;
    m_planBtn->setEnabled(!busy);
    // Not gated on Validated: submit() re-plans and re-validates from the
    // live document anyway, so requiring a Plan click first only hid the verb.
    m_submitBtn->setEnabled(!busy);
    m_pauseBtn->setEnabled(m_state == JobLifecycleState::Running);
    m_resumeBtn->setEnabled(m_state == JobLifecycleState::Paused);
    m_stopBtn->setEnabled(m_state == JobLifecycleState::Running || m_state == JobLifecycleState::Paused);
}
