#include "SimulationBuilder.hpp"

#include "cam/planning/Placement.hpp"
#include "geometry/Units.hpp"
#include "machine/profile/MachineHardware.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "machine/simulator/OfflineSimulator.hpp"
#include "machine/simulator/SimProvisioning.hpp"

#include <QThread>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace sim {

namespace {

// How long teardown waits for a running calculation to notice it was
// cancelled. Every wait inside it checks the flag between firmware polls, so
// this is orders of magnitude more than it needs -- it exists so a wedged
// firmware cannot hold the application open.
constexpr int kJoinTimeoutMs = 5000;
// Edge slack matching JobSnapshot / JobValidator so coordinates sitting flush
// on the machine's origin or bed edge never false-trigger from rounding.
constexpr units::Micron kHeadPositionToleranceUm = 100; // 0.1 mm
constexpr units::Micron kWorkAreaEdgeToleranceUm = 50;  // 0.05 mm

machine::SimDiagnostic jobDiagnostic(const QString& title, const QString& explanation,
                                     const QString& remedy)
{
    machine::SimDiagnostic diagnostic;
    diagnostic.cause = machine::SimDiagnostic::Cause::JobParameters;
    diagnostic.title = title;
    diagnostic.explanation = explanation;
    diagnostic.remedy = remedy;

    return diagnostic;
}

bool workOffsetExceedsTravel(const MachineProfile& profile, geometry::PointUm workOffset,
                             const machine::SimParameters& simParams)
{
    const machine::MachineView view = makeMachineView(profile.hardware, profile.user);
    const geometry::RectUm usable = view.usableWorkArea();
    if (usable.isEmpty())
        return false;
    const std::array<geometry::PointUm, 4> corners = {
        view.toDevice({usable.left, usable.top}),
        view.toDevice({usable.right, usable.top}),
        view.toDevice({usable.right, usable.bottom}),
        view.toDevice({usable.left, usable.bottom}),
    };
    geometry::PointUm low = corners[0];
    geometry::PointUm high = corners[0];
    for (const geometry::PointUm& corner : corners) {
        low.x = std::min(low.x, corner.x);
        low.y = std::min(low.y, corner.y);
        high.x = std::max(high.x, corner.x);
        high.y = std::max(high.y, corner.y);
    }

    const auto axisOutside = [](units::Micron nearUm, units::Micron farUm,
                                units::Micron offsetUm, double travelMm) {
        if (travelMm <= 0.0 || farUm <= nearUm)
            return false;
        const double nearMm = units::umToMm(offsetUm + nearUm);
        const double farMm = units::umToMm(offsetUm + farUm);
        const double limit = travelMm + 0.001;
        const bool straddlesZero = nearMm < -0.001 && farMm > 0.001;
        return straddlesZero || std::abs(nearMm) > limit || std::abs(farMm) > limit;
    };

    return axisOutside(low.x, high.x, workOffset.x, simParams.travelXMm)
        || axisOutside(low.y, high.y, workOffset.y, simParams.travelYMm);
}

} // namespace

SimulationBuilder::SimulationBuilder(QObject* parent) : QObject(parent) {}

SimulationBuilder::~SimulationBuilder()
{
    // The worker holds the firmware; letting it run past this object's death
    // would leave the simulator claimed by nobody.
    cancel();

    if (m_thread) {
        m_thread->quit();
        if (!m_thread->wait(kJoinTimeoutMs))
            m_thread->terminate();
        delete m_context;
        delete m_thread;
    }
}

bool SimulationBuilder::isRunning() const
{
    return m_run != nullptr;
}

void SimulationBuilder::cancel()
{
    if (m_run) {
        m_run->cancel.store(true, std::memory_order_relaxed);
        // Dropped here rather than when the worker returns: from this moment
        // the caller has no preview pending, whatever the worker is still
        // unwinding.
        m_run.reset();
    }
}

void SimulationBuilder::request(Request request)
{
    // Supersedes whatever was running. The old calculation is told to stop and
    // its result will be ignored; it is NOT waited for -- the whole point of
    // this class is that the UI thread never blocks on the firmware. The
    // worker's queue is what keeps the two from overlapping: a second job only
    // starts once the first has returned.
    cancel();

    if (request.snapshot.operations.empty() || !request.compiler) {
        emit failed(jobDiagnostic(tr("There is nothing to preview"),
                                  tr("This document has no operation with objects assigned to "
                                     "it, so there is no job to calculate."),
                                  tr("Create an operation in the Operation Flow and assign the "
                                     "objects it should burn.")),
                    request.generation);
        return;
    }

    if (!m_thread) {
        m_thread = new QThread;
        m_thread->setObjectName(QStringLiteral("preview-sim"));
        m_context = new QObject;
        m_context->moveToThread(m_thread);
        m_thread->start();
        // Below the UI: the firmware's own two threads run flat out while a
        // preview is calculated, and the window the user is looking at must
        // still get its frames.
        m_thread->setPriority(QThread::LowPriority);
    }

    auto run = std::make_shared<Run>();
    m_run = run;
    m_generation = request.generation;

    QMetaObject::invokeMethod(
        m_context,
        [this, req = std::move(request), run]() mutable { execute(std::move(req), run); },
        Qt::QueuedConnection);
}

// Runs on the worker thread. Every report back goes through a queued lambda
// rather than a signal so no argument type has to be registered with the meta
// object system, and so a result that lands after cancel() is dropped by the
// generation check rather than racing it.
void SimulationBuilder::execute(Request request, std::shared_ptr<Run> run)
{
    const quint64 generation = request.generation;
    const auto cancelled = [&run]() { return run->cancel.load(std::memory_order_relaxed); };
    const auto post = [this, generation](auto&& body) {
        QMetaObject::invokeMethod(
            this,
            [this, generation, body = std::forward<decltype(body)>(body)]() {
                // A result for a request that has since been superseded or
                // cancelled is not shown: m_generation is the only authority.
                if (generation == m_generation && m_run)
                    body();
            },
            Qt::QueuedConnection);
    };
    const auto report = [&](Stage stage, int done, int total) {
        post([this, stage, done, total, generation]() {
            emit progress(stage, done, total, generation);
        });
    };
    const auto fail = [&](machine::SimDiagnostic diagnostic) {
        post([this, diagnostic = std::move(diagnostic), generation]() {
            m_run.reset();
            emit failed(diagnostic, generation);
        });
    };

    const bool isVirtual = machine::isVirtualMachine(request.profile.id);
    const machine::SimParameters simParams = machine::resolveSimParameters(request.profile);
    const machine::MachineView view = makeMachineView(request.profile.hardware, request.profile.user);

    // --- carriage position validation (non-virtual machines only) ------------
    //
    // For a physical machine, verify that the carriage position is known when
    // required (connected + Current Position) and sits inside the machine's
    // configured workspace/origin envelope before running the simulation.
    // Checking in device space (`view.toDevice`) handles every origin corner,
    // invertX/Y, swapXY and margin consistently -- e.g. a homed head at
    // device (0, 0) stays valid even when margins inset the usable work area.
    if (!isVirtual) {
        if (request.machineConnected
            && request.placement.startFrom == StartFrom::CurrentPosition
            && !request.placement.headPositionKnown) {
            fail(jobDiagnostic(
                tr("Waiting for the machine's head position"),
                tr("Start From is set to Current Position, but \"%1\" has not reported where "
                   "its head is yet.").arg(request.profile.name),
                tr("Wait for a status report from the controller and open Preview again.")));
            return;
        }

        if (request.placement.headPositionKnown) {
            const geometry::PointUm devHead = view.toDevice(request.placement.headStart);
            const units::Micron maxXUm = units::mmToUm(simParams.travelXMm);
            const units::Micron maxYUm = units::mmToUm(simParams.travelYMm);
            const bool outOfTravel =
                devHead.x < -kHeadPositionToleranceUm
                || devHead.y < -kHeadPositionToleranceUm
                || (maxXUm > 0 && devHead.x > maxXUm + kHeadPositionToleranceUm)
                || (maxYUm > 0 && devHead.y > maxYUm + kHeadPositionToleranceUm);
            if (outOfTravel) {
                fail(jobDiagnostic(
                    tr("Machine head is outside the work area"),
                    tr("\"%1\" reports its head at X %2, Y %3 mm (machine axes X %4, Y %5 mm), "
                       "which is outside the configured %6 × %7 mm workspace.")
                        .arg(request.profile.name)
                        .arg(units::umToMm(request.placement.headStart.x), 0, 'f', 1)
                        .arg(units::umToMm(request.placement.headStart.y), 0, 'f', 1)
                        .arg(units::umToMm(devHead.x), 0, 'f', 1)
                        .arg(units::umToMm(devHead.y), 0, 'f', 1)
                        .arg(simParams.travelXMm, 0, 'f', 0)
                        .arg(simParams.travelYMm, 0, 'f', 0),
                    tr("Home the machine, jog the head inside the work area, or verify the "
                       "configured origin corner, axis orientation and controller work offset "
                       "(G54/G92).")));
                return;
            }
        }
    }

    // --- stage 3/4: generate, place and sequence -----------------------------

    report(Stage::Generating, 0, 0);

    // THE function a Burn runs (MachineController::plan), with the placement
    // the controller resolved: the G-code simulated is the G-code that would
    // be sent, in the same order and at the same place on the bed. A preview
    // of some other ordering or placement would be a preview of a different
    // job.
    geometry::PointUm placementDelta;
    auto toolpath = std::make_shared<cam::Toolpath>(
        machine::planJob(request.snapshot, request.profile, request.placement,
                         request.overlapRemoval, &run->cancel, &placementDelta));
    if (cancelled())
        return;

    if (toolpath->segments.empty()) {
        if (!toolpath->outOfWorkAreaObjects.empty()) {
            const std::size_t count = toolpath->outOfWorkAreaObjects.size();
            fail(jobDiagnostic(
                tr("Objects outside the work area"),
                count == 1
                    ? tr("1 object with assigned operations is outside the work area and will not "
                         "be calculated.")
                    : tr("%1 objects with assigned operations are outside the work area and will "
                         "not be calculated.")
                          .arg(count),
                tr("Only objects inside the work area are calculated. Move them inside the work "
                   "area and try again.")));
        } else {
            fail(jobDiagnostic(tr("There is nothing to preview"),
                               tr("The operations in this document produced no movement: their "
                                  "objects carry no geometry this job can burn."),
                               tr("Check that each operation has objects assigned and that those "
                                  "objects are visible.")));
        }
        return;
    }

    // --- placed-job workspace validation (all machines, including virtual) ---
    //
    // Document filtering only checks objects before placement; once Start From
    // / Job Origin shifts the toolpath relative to the carriage or user origin
    // (or raster overscan extends past an image edge), a design that fit the
    // canvas can still overhang the selected machine's usable work area.
    if (!toolpath->bounds.isEmpty()) {
        const geometry::RectUm usable = view.usableWorkArea();
        const geometry::RectUm bounds = cam::motionBounds(*toolpath);
        const bool outsideUsable = usable.isEmpty()
            || bounds.left < usable.left - kWorkAreaEdgeToleranceUm
            || bounds.top < usable.top - kWorkAreaEdgeToleranceUm
            || bounds.right > usable.right + kWorkAreaEdgeToleranceUm
            || bounds.bottom > usable.bottom + kWorkAreaEdgeToleranceUm;
        if (outsideUsable) {
            const QString placementContext =
                request.placement.startFrom == StartFrom::CurrentPosition
                    ? tr("as placed from the head's current position (X %1, Y %2 mm)")
                          .arg(units::umToMm(request.placement.reference.x), 0, 'f', 1)
                          .arg(units::umToMm(request.placement.reference.y), 0, 'f', 1)
                : request.placement.startFrom == StartFrom::UserOrigin
                    ? tr("as placed from the user origin (X %1, Y %2 mm)")
                          .arg(units::umToMm(request.placement.reference.x), 0, 'f', 1)
                          .arg(units::umToMm(request.placement.reference.y), 0, 'f', 1)
                    : tr("at its absolute workspace coordinates");
            fail(jobDiagnostic(
                tr("The job falls outside \"%1\"'s work area").arg(request.profile.name),
                tr("The placed job (X %1–%2, Y %3–%4 mm, %5) exceeds the machine's usable work "
                   "area (%6 × %7 mm).")
                    .arg(units::umToMm(bounds.left), 0, 'f', 1)
                    .arg(units::umToMm(bounds.right), 0, 'f', 1)
                    .arg(units::umToMm(bounds.top), 0, 'f', 1)
                    .arg(units::umToMm(bounds.bottom), 0, 'f', 1)
                    .arg(placementContext)
                    .arg(units::umToMm(request.profile.hardware.bed.widthUm), 0, 'f', 0)
                    .arg(units::umToMm(request.profile.hardware.bed.heightUm), 0, 'f', 0),
                tr("Move the machine head, change Start From / Job Origin, or reposition the "
                   "artwork so the whole job fits inside the work area.")));
            return;
        }
    }

    // --- stage 5: compile ----------------------------------------------------

    report(Stage::Compiling, 0, 0);

    // Cancellable like the stage before it, and now nearly instant: the
    // G-code is generated as the firmware drains it (§C.6), so what happens
    // here is a validation pass over the segments. The toolpath goes over by
    // shared_ptr because the stream keeps reading it for the length of the
    // run.
    const CompileResult compiled =
        request.compiler->compile(toolpath, request.profile, &run->cancel);
    if (cancelled())
        return;

    if (!compiled.ok() || !compiled.job || !compiled.job->stream) {
        machine::SimDiagnostic diagnostic;
        diagnostic.cause = machine::SimDiagnostic::Cause::JobParameters;
        diagnostic.title = tr("This job cannot be sent to the selected machine");
        diagnostic.explanation = tr("The job could not be turned into commands this controller "
                                    "understands, so there is nothing to simulate.");
        diagnostic.remedy = tr("Check the operations' scan pattern and type against what the "
                               "machine supports.");
        diagnostic.raw = compiled.errorMessage;
        fail(std::move(diagnostic));
        return;
    }

    // --- the firmware --------------------------------------------------------

    const int streamTotal = compiled.job->stream->totalHint();
    const int initialTotal = streamTotal > 0
        ? streamTotal
        : (compiled.job->stream->progressFraction() >= 0.0 ? 1000 : streamTotal);
    report(Stage::Simulating, 0, initialTotal);

    OfflineSimulator::Request simRequest;
    simRequest.profile = request.profile;
    simRequest.gcode = compiled.job->stream.get();
    simRequest.estimate = compiled.job->estimate;
    simRequest.headStartUm = request.placement.headStart;

    // Throttled to about a hundred updates over the whole stream: the stream
    // reports every line, and a queued event per G-code line would cost more
    // than the simulation it is reporting on.
    int lastReported = -1;
    const OfflineSimulator::Result result = OfflineSimulator::run(
        simRequest, run->cancel, [&](int done, int total) {
            const int step = total > 0 ? std::max(total / 100, 1) : 5000;
            if (done - lastReported < step)
                return;
            lastReported = done;
            report(Stage::Simulating, done, total);
        });

    if (result.cancelled || cancelled())
        return;

    if (!result.ok()) {
        fail(result.diagnostic);
        return;
    }

    auto timeline = std::make_shared<const SimulationTimeline>(
        SimulationTimeline::fromTrace(result.samples));

    // A placement that rested on a fallback is worth saying next to the
    // picture it produced: the run would land somewhere else once the
    // missing fact exists.
    QStringList notes = result.recovered;
    if (request.placement.referenceAssumed) {
        notes.append(request.placement.startFrom == StartFrom::UserOrigin
            ? tr("No user origin is set, so the job is previewed at the machine's origin "
                 "corner.")
            : tr("The machine has not reported where the head is, so the job is previewed "
                 "from an assumed position."));
    }
    if (!request.snapshot.outOfWorkAreaObjects.empty()) {
        const std::size_t count = request.snapshot.outOfWorkAreaObjects.size();
        notes.append(count == 1
            ? tr("1 object outside the work area was not calculated.")
            : tr("%1 objects outside the work area were not calculated.").arg(count));
    }
    // Said out loud because the preview is where it can still be judged: the
    // trajectory on screen is missing cuts the document asks for, and the
    // operator is the only one who can tell a shared edge from two passes
    // that were meant to be there.
    const cam::OverlapRemovalReport& overlaps = toolpath->overlapRemoval;
    if (overlaps.segmentsRemoved > 0 || overlaps.segmentsTrimmed > 0) {
        const double removedMm =
            overlaps.removedLengthUm / static_cast<double>(units::kMicronPerMm);
        const int decimals = removedMm < 0.1 ? 2 : 1;
        notes.append(tr("Overlapping lines removed: %1 mm of shared edge is cut once "
                        "instead of twice.")
                         .arg(removedMm, 0, 'f', decimals));
    }
    if (!isVirtual) {
        if (request.workOffset && workOffsetExceedsTravel(request.profile, *request.workOffset, simParams)) {
            notes.append(tr("Active controller work offset (G54/G92) shifts the bed outside "
                            "configured travel — verify the machine's zero before burning."));
        }
        if (request.profile.controllerSettings.laserMode.isUsableForGcode()
            && !*request.profile.controllerSettings.laserMode.value) {
            notes.append(tr("Laser Mode ($32) is disabled on this machine; simulated in laser mode."));
        }
        if (!simParams.usesMachineMotionParams) {
            notes.append(tr("Using default speed/acceleration — connect or read firmware settings "
                            "for machine-specific timing."));
        }
    }

    post([this, toolpath, timeline, notes = std::move(notes), placementDelta, generation]() {
        m_run.reset();
        emit finished(toolpath, timeline, notes, placementDelta, generation);
    });
}

} // namespace sim
