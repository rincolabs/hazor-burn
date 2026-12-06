#pragma once

#include "SimulationTimeline.hpp"
#include "cam/JobSnapshot.hpp"
#include "cam/Toolpath.hpp"
#include "machine/controller/IJobCompiler.hpp"
#include "machine/jobs/JobPlacement.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "machine/simulator/SimDiagnostics.hpp"

#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <memory>
#include <optional>

class QThread;

namespace sim {

// THE PREVIEW'S WHOLE PIPELINE, OFF THE UI THREAD.
//
// Takes a resolved job snapshot (stage 1, which has to happen on the UI thread
// because it reads the Document) and does everything after it on a worker:
// generate the toolpath, sequence it, compile it for the target machine and run
// it through the embedded firmware. All four are proportional to the job -- a
// photograph dithered at 254 dpi is millions of G-code lines -- and all four
// used to run inside the click that opened the Preview.
//
// Nothing here ever blocks the caller's thread. A new request supersedes the one
// before it: the running calculation is told to stop and its result dropped,
// because a timeline for a job that has since changed is worse than no timeline
// at all. Every result carries the generation it was asked for, so the caller
// can recognise a late arrival and ignore it.
class SimulationBuilder : public QObject {
    Q_OBJECT

public:
    explicit SimulationBuilder(QObject* parent = nullptr);
    ~SimulationBuilder() override;

    // What the UI thread has to hand over, resolved while it still can.
    // `compiler` is pure (IJobCompiler, §C.8) and is used only by the worker,
    // so one instance per request is created by the caller and owned here.
    struct Request {
        cam::JobSnapshot snapshot;
        MachineProfile profile;
        std::shared_ptr<IJobCompiler> compiler;
        // Where the job goes and where the head starts, resolved by
        // MachineController from the same facts a Burn would use -- the
        // preview places the job exactly as the run would, and begins where
        // the head is rather than at the firmware's boot position.
        machine::JobPlacement placement;
        // Session facts captured by MachineController for physical-machine
        // carriage and work-offset validation (ignored for the virtual machine).
        bool machineConnected = false;
        std::optional<geometry::PointUm> workOffset;
        // The cut-planner setting the Burn would plan with, resolved on the
        // UI thread with everything else here: a preview of a job whose
        // shared edges were burned twice when the run burns them once is a
        // preview of a different job.
        cam::OverlapRemovalSettings overlapRemoval;
        // The caller's own stamp -- Document::camGeneration paired with the
        // machine the job targets -- which comes back untouched.
        quint64 generation = 0;
    };

    enum class Stage { Generating, Compiling, Simulating };

    void request(Request request);
    // Tells the worker to stop and makes this object deaf to it: the signals
    // below are never emitted for a cancelled request.
    void cancel();
    bool isRunning() const;

signals:
    void progress(sim::SimulationBuilder::Stage stage, int done, int total, quint64 generation);
    // The toolpath comes back with the timeline because the Preview draws
    // both, and because they must be the same build of the job: a planned path
    // generated separately on the UI thread would be a second answer to the
    // same question (and a second dithering of every image).
    //
    // `placementDelta` is the shift the placement step applied to it
    // (machine::planJob's appliedDelta). Carried out with the toolpath because
    // this build of the job may be SUBMITTED rather than only drawn
    // (MachineController::submitPrepared), and re-placing a plan without it
    // means the reference it was anchored at cannot be recovered.
    void finished(std::shared_ptr<const cam::Toolpath> toolpath,
                  std::shared_ptr<const sim::SimulationTimeline> timeline,
                  QStringList notes, geometry::PointUm placementDelta,
                  quint64 generation);
    void failed(machine::SimDiagnostic diagnostic, quint64 generation);

private:
    // One running calculation, owned by a shared_ptr the worker holds too, so
    // a superseded run can finish and unwind in its own time without this
    // object (or the next run's flag) having to wait for it.
    struct Run {
        std::atomic<bool> cancel{false};
    };

    // Runs on the worker thread.
    void execute(Request request, std::shared_ptr<Run> run);

    // One worker thread for the object's life, with the requests queued on it:
    // there is one firmware, so two calculations must not overlap, and letting
    // the queue serialise them is what keeps the UI thread out of the waiting.
    QThread* m_thread = nullptr;
    QObject* m_context = nullptr;

    std::shared_ptr<Run> m_run;
    quint64 m_generation = 0;
};

} // namespace sim

Q_DECLARE_METATYPE(sim::SimulationBuilder::Stage)
