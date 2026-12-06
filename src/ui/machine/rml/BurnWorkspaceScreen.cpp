#include "ui/machine/rml/BurnWorkspaceScreen.hpp"

#include "ui/rmlui/RmlUiTheme.hpp"

#include "cam/planning/Placement.hpp"
#include "core/Document.hpp"
#include "geometry/Units.hpp"
#include "machine/jobs/JobValidator.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Variant.h>

#include <algorithm>
#include <array>

using burnui::IssueRow;
using burnui::JogKey;
using burnui::JogStep;
using burnui::StatusModel;
using burnui::String;
using burnui::UtilityAction;

namespace {

// Same four steps, same default (10 mm), as MachineBottomPanel's jog pad --
// one set of numbers an operator has to learn, not two.
constexpr std::array<double, 4> kJogSteps{0.1, 1.0, 10.0, 50.0};
constexpr int kDefaultJogStepIndex = 2;

// The 3x3 pad's rows (top to bottom), left to right: NW, Y+, NE / X-, Origin,
// X+ / SW, Y-, SE. Screen directions: up is -Y, same convention
// MachineBottomPanel's pad documents and drives.
constexpr std::array<int, 9> kJogDx{-1, 0, 1, -1, 0, 1, -1, 0, 1};
constexpr std::array<int, 9> kJogDy{-1, -1, -1, 0, 0, 0, 1, 1, 1};
constexpr int kOriginKeyIndex = 4;

String text(const QString& value) { return value.toUtf8().constData(); }

QString clockFormat(double seconds)
{
    if (!(seconds > 0.0)) return QStringLiteral("00:00:00");
    const qint64 total = static_cast<qint64>(seconds + 0.5);
    const qint64 hours = total / 3600;
    const qint64 minutes = (total % 3600) / 60;
    const qint64 secs = total % 60;
    return QStringLiteral("%1:%2:%3")
        .arg(hours, 2, 10, QLatin1Char('0'))
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(secs, 2, 10, QLatin1Char('0'));
}

QString connectionLabel(ConnectionState state)
{
    switch (state) {
        case ConnectionState::Disconnected: return BurnWorkspaceScreen::tr("Disconnected");
        case ConnectionState::Connecting:   return BurnWorkspaceScreen::tr("Connecting\xE2\x80\xA6");
        case ConnectionState::Connected:    return BurnWorkspaceScreen::tr("Connected");
        case ConnectionState::Validating:   return BurnWorkspaceScreen::tr("Validating\xE2\x80\xA6");
        case ConnectionState::Ready:        return BurnWorkspaceScreen::tr("Connected");
    }
    return QString();
}

QString connectionBadgeCls(ConnectionState state)
{
    switch (state) {
        case ConnectionState::Disconnected: return QStringLiteral("hz-badge");
        case ConnectionState::Ready:        return QStringLiteral("hz-badge ok");
        default:                            return QStringLiteral("hz-badge info");
    }
}

QString startFromLabel(StartFrom startFrom)
{
    switch (startFrom) {
        case StartFrom::AbsoluteCoords:  return BurnWorkspaceScreen::tr("Absolute coordinates");
        case StartFrom::UserOrigin:      return BurnWorkspaceScreen::tr("User origin");
        case StartFrom::CurrentPosition: return BurnWorkspaceScreen::tr("Current position");
    }
    return QString();
}

QString jobOriginLabel(cam::JobOrigin origin)
{
    switch (origin) {
        case cam::JobOrigin::TopLeft:      return BurnWorkspaceScreen::tr("Top left");
        case cam::JobOrigin::TopCenter:    return BurnWorkspaceScreen::tr("Top centre");
        case cam::JobOrigin::TopRight:     return BurnWorkspaceScreen::tr("Top right");
        case cam::JobOrigin::CenterLeft:   return BurnWorkspaceScreen::tr("Centre left");
        case cam::JobOrigin::Center:       return BurnWorkspaceScreen::tr("Centre");
        case cam::JobOrigin::CenterRight:  return BurnWorkspaceScreen::tr("Centre right");
        case cam::JobOrigin::BottomLeft:   return BurnWorkspaceScreen::tr("Bottom left");
        case cam::JobOrigin::BottomCenter: return BurnWorkspaceScreen::tr("Bottom centre");
        case cam::JobOrigin::BottomRight:  return BurnWorkspaceScreen::tr("Bottom right");
    }
    return QString();
}

} // namespace

BurnWorkspaceScreen::BurnWorkspaceScreen(MachineController* controller, Document* document,
                                         double jogSpeedMmPerMin, QObject* parent)
    : RmlUiScreen(parent)
    , m_controller(controller)
    , m_document(document)
    , m_jogStepIndex(kDefaultJogStepIndex)
    , m_jogSpeedMmPerMin(jogSpeedMmPerMin)
{
    connect(m_controller, &MachineController::lifecycleStateChanged,
            this, &BurnWorkspaceScreen::onLifecycleStateChanged);
    connect(m_controller, &MachineController::positionChanged,
            this, &BurnWorkspaceScreen::onPositionChanged);
    connect(m_controller, &MachineController::connectionStateChanged,
            this, &BurnWorkspaceScreen::onConnectionStateChanged);
    connect(m_controller, &MachineController::statusChanged,
            this, &BurnWorkspaceScreen::onStatusChanged);
    connect(m_controller, &MachineController::progressChanged,
            this, &BurnWorkspaceScreen::onProgressChanged);
    connect(m_controller, &MachineController::deviceError,
            this, &BurnWorkspaceScreen::onDeviceError);
    // Framing is asynchronous now (the job it traces is planned on the
    // controller's worker), so "Framed: yes" has to wait for the move to
    // actually go out rather than for frame() to accept the request.
    connect(m_controller, &MachineController::frameDispatched, this, [this]() {
        m_framed = true;
        refresh();
    });

    m_tickTimer.setInterval(500);
    connect(&m_tickTimer, &QTimer::timeout, this, &BurnWorkspaceScreen::tick);

    if (const auto pos = m_controller->lastPosition()) {
        m_position = *pos;
        m_hasPosition = true;
    }

    // A read-only plan: populates validation, the estimate and the toolpath
    // MachineViewport (BurnWorkspaceDialog) and Frame need, without sending
    // anything to the controller. submit() re-plans from the live document
    // anyway, so this is never stale proof, only a preview of it. It lands
    // asynchronously, which is why rebuild() below still has to cope with
    // there being no plan yet -- the status card says Planning until it
    // arrives. Skipped while a job from an earlier Burn is in flight (plan()
    // refuses those states itself; this also keeps the screen from showing a
    // Planning card over a run it is not about to replace).
    if (m_document && !jobInFlight()) m_controller->plan(*m_document);

    rebuild();
}

BurnWorkspaceScreen::~BurnWorkspaceScreen() = default;

QString BurnWorkspaceScreen::documentPath() const
{
    return QStringLiteral(":/rmlui/burn/workspace.rml");
}

QString BurnWorkspaceScreen::modelName() const
{
    return QStringLiteral("burn_workspace");
}

QString BurnWorkspaceScreen::windowTitle() const
{
    return tr("Burn");
}

QSize BurnWorkspaceScreen::preferredSize() const
{
    return QSize(1160, 660);
}

void BurnWorkspaceScreen::bindModel(Rml::DataModelConstructor& constructor)
{
    if (auto handle = constructor.RegisterStruct<JogKey>()) {
        handle.RegisterMember("label", &JogKey::label);
        handle.RegisterMember("off", &JogKey::off);
        handle.RegisterMember("primary", &JogKey::primary);
    }
    constructor.RegisterArray<Rml::Vector<JogKey>>();

    if (auto handle = constructor.RegisterStruct<JogStep>()) {
        handle.RegisterMember("label", &JogStep::label);
        handle.RegisterMember("on", &JogStep::on);
    }
    constructor.RegisterArray<Rml::Vector<JogStep>>();

    if (auto handle = constructor.RegisterStruct<UtilityAction>()) {
        handle.RegisterMember("label", &UtilityAction::label);
        handle.RegisterMember("hint", &UtilityAction::hint);
        handle.RegisterMember("off", &UtilityAction::off);
    }
    constructor.RegisterArray<Rml::Vector<UtilityAction>>();

    if (auto handle = constructor.RegisterStruct<IssueRow>()) {
        handle.RegisterMember("text", &IssueRow::text);
        handle.RegisterMember("color", &IssueRow::color);
    }
    constructor.RegisterArray<Rml::Vector<IssueRow>>();

    if (auto handle = constructor.RegisterStruct<StatusModel>()) {
        handle.RegisterMember("title", &StatusModel::title);
        handle.RegisterMember("sub", &StatusModel::sub);
        handle.RegisterMember("badge", &StatusModel::badge);
        handle.RegisterMember("badge_cls", &StatusModel::badgeCls);
        handle.RegisterMember("dot", &StatusModel::dot);
        handle.RegisterMember("bar", &StatusModel::bar);
    }

    constructor.Bind("project_line", &m_projectLine);
    constructor.Bind("machine_line", &m_machineLine);
    constructor.Bind("conn_label", &m_connLabel);
    constructor.Bind("conn_cls", &m_connCls);
    constructor.Bind("status", &m_status);
    constructor.Bind("progress_text", &m_progressText);
    constructor.Bind("progress_width", &m_progressWidth);
    constructor.Bind("elapsed", &m_elapsed);
    constructor.Bind("remaining", &m_remaining);
    constructor.Bind("estimate", &m_estimate);
    constructor.Bind("confirming", &m_confirmingVar);
    constructor.Bind("preparing", &m_preparingVar);
    constructor.Bind("preparing_title", &m_preparingTitle);
    constructor.Bind("preparing_sub", &m_preparingSub);
    constructor.Bind("framed_text", &m_framedText);
    constructor.Bind("framed_color", &m_framedColor);
    constructor.Bind("job_origin_text", &m_jobOriginText);
    constructor.Bind("start_label", &m_startLabel);
    constructor.Bind("start_disabled", &m_startDisabled);
    constructor.Bind("pause_disabled", &m_pauseDisabled);
    constructor.Bind("stop_disabled", &m_stopDisabled);
    constructor.Bind("controls_hint", &m_controlsHint);
    constructor.Bind("jog_pos", &m_jogPos);
    constructor.Bind("jog_hint", &m_jogHint);
    constructor.Bind("jog_keys", &m_jogKeys);
    constructor.Bind("jog_steps", &m_jogSteps);
    constructor.Bind("utilities", &m_utilities);
    constructor.Bind("has_issues", &m_hasIssues);
    constructor.Bind("issues", &m_issues);

    constructor.BindEventCallback("start_or_resume", &BurnWorkspaceScreen::evStartOrResume, this);
    constructor.BindEventCallback("cancel_start", &BurnWorkspaceScreen::evCancelStart, this);
    constructor.BindEventCallback("cancel_preparation",
                                  &BurnWorkspaceScreen::evCancelPreparation, this);
    constructor.BindEventCallback("confirm_start", &BurnWorkspaceScreen::evConfirmStart, this);
    constructor.BindEventCallback("pause", &BurnWorkspaceScreen::evPause, this);
    constructor.BindEventCallback("stop", &BurnWorkspaceScreen::evStop, this);
    constructor.BindEventCallback("jog_key", &BurnWorkspaceScreen::evJogKey, this);
    constructor.BindEventCallback("pick_jog_step", &BurnWorkspaceScreen::evPickJogStep, this);
    constructor.BindEventCallback("run_utility", &BurnWorkspaceScreen::evRunUtility, this);
}

void BurnWorkspaceScreen::documentLoaded(Rml::ElementDocument*)
{
    refresh();
}

// ---------------------------------------------------------------- elapsed time

double BurnWorkspaceScreen::elapsedSeconds() const
{
    double seconds = m_elapsedAccumulated;
    if (m_timing) seconds += m_segmentTimer.elapsed() / 1000.0;
    return seconds;
}

void BurnWorkspaceScreen::freezeElapsed()
{
    if (m_timing) {
        m_elapsedAccumulated += m_segmentTimer.elapsed() / 1000.0;
        m_timing = false;
    }
    m_tickTimer.stop();
}

void BurnWorkspaceScreen::startFreshRun()
{
    m_elapsedAccumulated = 0.0;
    m_segmentTimer.start();
    m_timing = true;
    m_tickTimer.start();
}

void BurnWorkspaceScreen::resumeElapsed()
{
    m_segmentTimer.start();
    m_timing = true;
    m_tickTimer.start();
}

void BurnWorkspaceScreen::tick()
{
    refresh();
}

// -------------------------------------------------------------------- model

bool BurnWorkspaceScreen::jobInFlight() const
{
    const JobLifecycleState state = m_controller->lifecycleState();
    return state == JobLifecycleState::Running || state == JobLifecycleState::Paused
        || state == JobLifecycleState::Queued || state == JobLifecycleState::Planning
        || state == JobLifecycleState::Compiling;
}

void BurnWorkspaceScreen::rebuild()
{
    const MachineProfile& profile = m_controller->profile();
    const JobLifecycleState state = m_controller->lifecycleState();
    const MachineStatus status = m_controller->lastStatus();
    const ConnectionState connection = m_controller->connectionState();
    const bool alarmed = status.major == MachineStatus::Major::Alarm;
    const bool noJob = state == JobLifecycleState::PlanFailed;
    const bool inFlight = jobInFlight();
    const bool isPaused = state == JobLifecycleState::Paused;
    const bool isPlanning = state == JobLifecycleState::Planning;
    const bool isCompiling = state == JobLifecycleState::Compiling;
    const bool isPreparing = isPlanning || isCompiling || state == JobLifecycleState::Queued;
    const bool ready = connection == ConnectionState::Ready;
    const bool manualOk = ready && !inFlight;

    m_projectLine = text(m_document
        ? tr("%1 \xC2\xB7 %2 operation(s)")
              .arg(m_document->name.isEmpty() ? tr("Untitled") : m_document->name)
              .arg(m_document->operations.size())
        : tr("No document"));
    const FirmwareInfo firmware = m_controller->firmwareInfo();
    m_machineLine = text(firmware.name.isEmpty()
        ? profile.name
        : tr("%1 \xC2\xB7 %2").arg(profile.name, firmware.version.isEmpty() ? firmware.name
                                                                             : firmware.name + QLatin1Char(' ') + firmware.version));
    m_connLabel = text(connectionLabel(connection));
    m_connCls = text(connectionBadgeCls(connection));

    // ---------- status card ----------
    const rmlui::Theme& theme = rmlui::theme();
    StatusModel st;
    st.bar = text(rmlui::hex(theme.accent));
    if (alarmed) {
        st.title = text(tr("Alarm"));
        st.sub = status.minor.isEmpty() ? text(tr("Hard alarm. Clear it from Job utilities before burning."))
                                        : text(status.minor);
        st.badge = text(tr("Alarm"));
        st.badgeCls = "hz-badge err";
        st.dot = text(rmlui::hex(theme.err));
    } else if (noJob) {
        st.title = text(tr("Nothing to burn"));
        st.sub = text(tr("Assign objects to an operation in Design, then come back here."));
        st.badge = text(tr("Empty"));
        st.badgeCls = "hz-badge";
        st.dot = text(rmlui::hex(theme.textDisabled));
    } else if (state == JobLifecycleState::Invalid) {
        const auto& issues = m_controller->lastValidation().issues;
        st.title = text(tr("Needs attention"));
        st.sub = issues.empty() ? text(tr("The plan did not validate.")) : text(issues.front().message);
        st.badge = text(tr("Invalid"));
        st.badgeCls = "hz-badge err";
        st.dot = text(rmlui::hex(theme.err));
    } else if (state == JobLifecycleState::Running) {
        st.title = text(tr("Burning"));
        st.sub = text(tr("The laser is running. Keep the lid closed."));
        st.badge = text(tr("Running"));
        st.badgeCls = "hz-badge info";
        st.dot = text(rmlui::hex(theme.accent));
    } else if (isPaused) {
        st.title = text(tr("Paused"));
        st.sub = text(tr("Feed hold. Laser is off. Resume to continue from here."));
        st.badge = text(tr("Paused"));
        st.badgeCls = "hz-badge warn";
        st.dot = text(rmlui::hex(theme.warn));
        st.bar = text(rmlui::hex(theme.warn));
    } else if (state == JobLifecycleState::Completed) {
        st.title = text(tr("Completed"));
        st.sub = text(tr("The job finished. You can remove the material."));
        st.badge = text(tr("Completed"));
        st.badgeCls = "hz-badge ok";
        st.dot = text(rmlui::hex(theme.ok));
        st.bar = text(rmlui::hex(theme.ok));
    } else if (state == JobLifecycleState::Aborted) {
        st.title = text(tr("Stopped"));
        st.sub = text(tr("The job was interrupted. Starting again begins from the start."));
        st.badge = text(tr("Stopped"));
        st.badgeCls = "hz-badge";
        st.dot = text(rmlui::hex(theme.textDim));
        st.bar = text(rmlui::hex(theme.textDisabled));
    } else if (state == JobLifecycleState::Faulted || state == JobLifecycleState::CompileFailed) {
        st.title = text(tr("Error"));
        st.sub = text(m_lastError.isEmpty() ? tr("The job could not run.") : m_lastError);
        st.badge = text(tr("Error"));
        st.badgeCls = "hz-badge err";
        st.dot = text(rmlui::hex(theme.err));
    } else if (isPreparing) {
        // Three different waits, said apart: generating a job, turning it into
        // commands and handing it to the controller take very different
        // amounts of time, and "Preparing" for all three left the operator
        // unable to tell a long calculation from a stalled send.
        st.title = text(isPlanning ? tr("Planning") : isCompiling ? tr("Compiling")
                                                                  : tr("Preparing"));
        st.sub = text(isPlanning
            ? tr("Calculating the job\xE2\x80\x99s toolpath\xE2\x80\xA6")
            : isCompiling ? tr("Turning the job into commands for this machine\xE2\x80\xA6")
                          : tr("Sending the job to the controller\xE2\x80\xA6"));
        st.badge = text(tr("Preparing"));
        st.badgeCls = "hz-badge info";
        st.dot = text(rmlui::hex(theme.info));
    } else if (state == JobLifecycleState::Idle) {
        st.title = text(tr("Not planned"));
        st.sub = text(tr("Preparation was cancelled. Frame or start the job to calculate it again."));
        st.badge = text(tr("Idle"));
        st.badgeCls = "hz-badge";
        st.dot = text(rmlui::hex(theme.textDim));
    } else {
        st.title = text(tr("Ready to burn"));
        st.sub = text(tr("Frame it to check placement, then start."));
        st.badge = text(tr("Ready"));
        st.badgeCls = "hz-badge ok";
        st.dot = text(rmlui::hex(theme.ok));
    }
    m_status = st;

    // ---------- progress ----------
    const int pct = m_progressTotal > 0
        ? std::clamp(int(100.0 * m_progressDone / m_progressTotal + 0.5), 0, 100)
        : (state == JobLifecycleState::Completed ? 100 : 0);
    m_progressText = m_everSubmitted ? text(QStringLiteral("%1%").arg(pct)) : text(tr("\xE2\x80\x94"));
    m_progressWidth = text(QStringLiteral("%1%").arg(m_everSubmitted ? pct : 0));

    const double estimateSeconds = m_controller->lastToolpath().estimate.estimatedSeconds;
    m_estimate = text(estimateSeconds > 0.0 ? clockFormat(estimateSeconds) : tr("\xE2\x80\x94"));
    m_elapsed = text(m_everSubmitted ? clockFormat(elapsedSeconds()) : tr("\xE2\x80\x94"));
    m_remaining = text((m_everSubmitted && estimateSeconds > 0.0)
        ? clockFormat(std::max(0.0, estimateSeconds - elapsedSeconds()))
        : tr("\xE2\x80\x94"));

    // ---------- confirm / preparing panels ----------
    m_confirmingVar = m_confirming;
    // Queued is deliberately not offered a Cancel: by then the job is on its
    // way to the device thread and stopping it is Stop's job, not this one's.
    m_preparingVar = isPlanning || isCompiling;
    m_preparingTitle = text(isCompiling ? tr("Compiling the job\xE2\x80\xA6")
                                        : tr("Planning the job\xE2\x80\xA6"));
    m_preparingSub = text(isCompiling
        ? tr("The laser has not fired. Cancel stops the preparation.")
        : tr("Generating and checking the toolpath. The laser has not fired."));
    m_framedText = text(m_framed ? tr("Yes") : tr("Not yet (recommended)"));
    m_framedColor = text(rmlui::hex(m_framed ? theme.ok : theme.warn));
    m_jobOriginText = profile.user.startFrom == StartFrom::AbsoluteCoords
        ? text(startFromLabel(profile.user.startFrom))
        : text(tr("%1 \xC2\xB7 %2")
              .arg(startFromLabel(profile.user.startFrom), jobOriginLabel(profile.user.jobOrigin)));

    // ---------- job controls ----------
    m_startLabel = text(isPaused ? tr("Resume")
        : ((state == JobLifecycleState::Completed || state == JobLifecycleState::Aborted)
               ? tr("Start again") : tr("Start Job")));
    m_startDisabled = isPaused ? false : (inFlight || alarmed || noJob || m_confirming);
    m_pauseDisabled = state != JobLifecycleState::Running;
    m_stopDisabled = !(state == JobLifecycleState::Running || isPaused);

    QString hint;
    if (!m_lastError.isEmpty()) hint = m_lastError;
    else if (noJob) hint = !m_controller->lastToolpath().outOfWorkAreaObjects.empty()
        ? tr("All assigned objects are outside the work area. Only objects inside the work area are calculated.")
        : tr("Assign objects to an operation before burning.");
    else if (alarmed) hint = tr("Unlock the controller to continue.");
    else if (state == JobLifecycleState::Running) hint = tr("Pause holds the motion and turns the laser off. Stop ends the job.");
    else if (isPlanning) hint = tr("Calculating the job\xE2\x80\xA6 you can cancel while it runs.");
    else if (isCompiling) hint = tr("Preparing the job for the machine\xE2\x80\xA6 you can cancel while it runs.");
    else if (isPreparing) hint = tr("Sending the job to the controller\xE2\x80\xA6");
    else if (isPaused) hint = tr("Resume continues from the current point.");
    else hint = tr("Start asks for confirmation before the laser fires.");
    m_controlsHint = text(hint);

    // ---------- jog ----------
    m_jogKeys.clear();
    static const std::array<String, 9> kLabels{
        "\xE2\x86\x96", "Y+", "\xE2\x86\x97",
        "X\xE2\x88\x92", "Origin", "X+",
        "\xE2\x86\x99", "Y\xE2\x88\x92", "\xE2\x86\x98"};
    for (int i = 0; i < 9; ++i) {
        JogKey key;
        key.label = kLabels[std::size_t(i)];
        key.off = !manualOk;
        key.primary = i == kOriginKeyIndex;
        m_jogKeys.push_back(key);
    }

    m_jogSteps.clear();
    for (std::size_t i = 0; i < kJogSteps.size(); ++i) {
        JogStep step;
        step.label = text(QString::number(kJogSteps[i], 'g', 4));
        step.on = int(i) == m_jogStepIndex;
        m_jogSteps.push_back(step);
    }

    m_jogPos = (alarmed || !m_hasPosition)
        ? text(tr("X \xE2\x80\x94 \xC2\xB7 Y \xE2\x80\x94"))
        : text(tr("X %1 \xC2\xB7 Y %2")
                   .arg(units::umToMm(m_position.x), 0, 'f', 1)
                   .arg(units::umToMm(m_position.y), 0, 'f', 1));

    QString jogHintText;
    if (alarmed) jogHintText = tr("Unlock the controller to jog.");
    else if (inFlight) jogHintText = tr("Jog is disabled while a job runs.");
    else if (!ready) jogHintText = tr("Connect to the machine to jog.");
    else jogHintText = tr("Steps in mm. The centre key returns to the work origin.");
    m_jogHint = text(jogHintText);

    // ---------- utilities ----------
    m_utilities.clear();
    m_utilityCodes.clear();
    {
        UtilityAction frame;
        frame.label = text(tr("Frame"));
        frame.hint = text(tr("Trace bounds, laser off"));
        // No lifecycle gate: frame() plans the job it traces from the live
        // document on each press, and is what refuses one that does not
        // validate. See MachineController::frame().
        frame.off = !manualOk;
        m_utilities.push_back(frame);
        m_utilityCodes.push_back(0);
    }
    {
        UtilityAction unlock;
        unlock.label = text(tr("Unlock"));
        unlock.hint = text(tr("$X \xC2\xB7 clears the alarm"));
        unlock.off = !manualOk || !alarmed;
        m_utilities.push_back(unlock);
        m_utilityCodes.push_back(1);
    }

    // ---------- validation ----------
    m_issues.clear();
    for (const ValidationIssue& issue : m_controller->lastValidation().issues) {
        IssueRow row;
        row.text = text(issue.message);
        row.color = text(rmlui::hex(issue.severity == ValidationSeverity::Error ? theme.err : theme.warn));
        m_issues.push_back(row);
    }
    m_hasIssues = !m_issues.empty();
}

void BurnWorkspaceScreen::refresh()
{
    rebuild();
    refreshModel();
}

// --------------------------------------------------------------- controller events

void BurnWorkspaceScreen::onLifecycleStateChanged(JobLifecycleState state)
{
    if (state == JobLifecycleState::Running) {
        m_everSubmitted = true;
        if (m_freshRun) {
            startFreshRun();
            m_freshRun = false;
        } else if (!m_timing) {
            resumeElapsed();
        }
    } else {
        freezeElapsed();
    }

    // A fresh plan/run makes the previous Frame claim stale.
    if (state == JobLifecycleState::Running || state == JobLifecycleState::Completed
        || state == JobLifecycleState::Aborted) {
        m_framed = false;
    }

    refresh();
}

void BurnWorkspaceScreen::onPositionChanged(geometry::PointUm position)
{
    m_position = position;
    m_hasPosition = true;
    refresh();
}

void BurnWorkspaceScreen::onConnectionStateChanged(ConnectionState)
{
    refresh();
}

void BurnWorkspaceScreen::onStatusChanged(const MachineStatus&)
{
    refresh();
}

void BurnWorkspaceScreen::onProgressChanged(int done, int total)
{
    m_progressDone = done;
    m_progressTotal = total;
    refresh();
}

void BurnWorkspaceScreen::onDeviceError(const MachineError& error)
{
    m_lastError = error.message;
    refresh();
}

// ------------------------------------------------------------------- callbacks

void BurnWorkspaceScreen::evStartOrResume(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (m_controller->lifecycleState() == JobLifecycleState::Paused) {
        m_lastError.clear();
        m_controller->resumeJob();
        return;
    }
    m_confirming = true;
    refresh();
}

void BurnWorkspaceScreen::evCancelStart(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_confirming = false;
    refresh();
}

void BurnWorkspaceScreen::evConfirmStart(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    if (!m_document) return;
    // The confirmation panel goes away now, not when the job starts: the
    // operator has answered, and preparing the run can take a moment.
    m_confirming = false;
    m_lastError.clear();
    refresh();

    emit startConfirmed();
}

void BurnWorkspaceScreen::beginRun()
{
    if (!m_document) return;
    m_freshRun = true;
    // submit() plans, validates and compiles on the controller's worker: by
    // the time it returns the lifecycle says Planning and nothing has gone out
    // yet. Running (or a failure) arrives later, as lifecycleStateChanged.
    m_controller->submit(*m_document);
    refresh();
}

void BurnWorkspaceScreen::beginPreparedRun(std::shared_ptr<const cam::Toolpath> toolpath,
                                           const machine::JobPlacement& placement,
                                           geometry::PointUm placementDelta)
{
    m_freshRun = true;
    m_controller->submitPrepared(std::move(toolpath), placement, placementDelta);
    refresh();
}

void BurnWorkspaceScreen::evCancelPreparation(Rml::DataModelHandle, Rml::Event&,
                                              const Rml::VariantList&)
{
    m_lastError.clear();
    m_controller->cancelPendingPlan();
    refresh();
}

void BurnWorkspaceScreen::evPause(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_controller->pauseJob();
}

void BurnWorkspaceScreen::evStop(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
{
    m_controller->stopJob();
}

void BurnWorkspaceScreen::evJogKey(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_jogKeys.size())) return;
    if (m_jogKeys[std::size_t(index)].off) return;

    if (m_controller->profile().user.startFrom == StartFrom::CurrentPosition)
        m_framed = false;
    if (index == kOriginKeyIndex) {
        m_controller->moveToWorkOrigin();
        refresh();
        return;
    }
    const units::Micron step = units::mmToUm(kJogSteps[std::size_t(m_jogStepIndex)]);
    m_controller->jog(kJogDx[std::size_t(index)] * step, kJogDy[std::size_t(index)] * step);
    refresh();
}

void BurnWorkspaceScreen::evPickJogStep(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(kJogSteps.size())) return;
    m_jogStepIndex = index;
    refresh();
}

void BurnWorkspaceScreen::evRunUtility(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
{
    if (arguments.size() != 1) return;
    const int index = arguments[0].Get<int>(-1);
    if (index < 0 || index >= int(m_utilityCodes.size())) return;
    if (m_utilities[std::size_t(index)].off) return;

    switch (m_utilityCodes[std::size_t(index)]) {
        case 0: // Frame
            if (!m_document) break;
            // Re-planned from the document inside frame(), so the outline
            // traced here is the run this workspace is about to start -- on
            // the controller's worker, so m_framed is set by
            // MachineController::frameDispatched() rather than by the bool
            // this returns (which only says the request was accepted).
            m_controller->frame(*m_document, m_jogSpeedMmPerMin);
            refresh();
            break;
        case 1: // Unlock
            m_controller->clearAlarm();
            break;
        default:
            break;
    }
}
