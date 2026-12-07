#pragma once

#include "DeviceLink.hpp"
#include "MotionSample.hpp"
#include "cam/JobSnapshot.hpp"
#include "cam/Toolpath.hpp"
#include "machine/controller/IControllerBackend.hpp"
#include "machine/jobs/JobPlacement.hpp"
#include "machine/jobs/JobValidator.hpp"

#include <QElapsedTimer>
#include <QMetaObject>
#include <QObject>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class Document;

// The job lifecycle (CAM-ARCHITECTURE.md §C.10). The UI observes this and
// drives it only through the four verbs on MachineController below
// (plan, submit, pause/resume, stop) -- it never sets this directly.
enum class JobLifecycleState {
    Idle, Planning, PlanFailed, Planned, Validated, Invalid,
    Compiling, Compiled, CompileFailed, Queued, Running, Paused,
    Completed, Aborted, Faulted
};

// The UI-facing facade (CAM-ARCHITECTURE.md §C.9/§C.10). The UI holds only
// this and talks to it through signals/slots.
//
// THE TRANSPORT AND THE SESSION DO NOT LIVE HERE. They live on a thread of
// their own (machine::DeviceLink, started in the constructor and joined in
// the destructor), and this class is the only thing that talks to them: a
// queued invocation out for every verb, a queued signal in for every fact.
// That is the structural guarantee the arrangement exists for -- the rate a
// job streams at stops being a function of what the graphics toolkit is
// doing. A canvas repaint, a dialog opening, a layer thumbnail and the live
// preview used to compete with pumpJobStream() and the 1 Hz status poll for
// the same thread; the day the console lost that race the controller's
// planner ran dry and the head dwelt 0.1 mm at a time with the beam on.
//
// Two consequences worth stating, because they shape the API above:
//
//   NOTHING IS READ ACROSS THE BOUNDARY. Every "what is the machine doing"
//   getter here answers from DeviceSnapshot, mirrored from the link's own
//   publications. A blocking-queued read would put the UI thread back in
//   the machine's way -- and, at shutdown, the machine in the UI's.
//
//   A VERB'S bool MEANS "IT WENT OUT", not "the machine accepted it". What
//   the facade can refuse on its own it still refuses synchronously (see
//   canCommandMachine()); the interlock's verdict arrives afterwards, as
//   safetyEvent(), which is where it always came from.
//
// NEITHER IS PLANNING. Generating, sequencing, validating and compiling a
// job are proportional to THE JOB -- a dithered photograph is millions of
// G-code lines -- so they run on a second thread of this object's own
// (hazor-cam-worker, started on the first plan and joined in the
// destructor), and the four verbs that need them became asynchronous:
//
//   the UI THREAD does stage 1 and nothing else (cam::resolveJobSnapshot,
//   which reads the Document and therefore cannot move), captures the
//   MachineProfile / JobPlacement / ValidationContext / OverlapRemovalSettings
//   the worker will need, and posts the request. That is the same split
//   prepareOffline() already hands the Preview.
//
//   the WORKER runs machine::planJob(), JobValidator::validate() and, for a
//   submit, IJobCompiler::compile(), every one of them polling the abort
//   flag of the generation it was started for.
//
//   A SECOND REQUEST SUPERSEDES THE FIRST. Every new plan/frame/submit, and
//   every invalidatePlan()/setProfile()/cancelPendingPlan(), bumps the
//   generation and sets that flag, so a result nobody is waiting for is
//   dropped on arrival rather than overwriting the state that replaced it.
//
// What that costs the caller is that a verb no longer answers for its own
// outcome: plan(), frame() and submit() mean "the request was accepted for
// preparation", and the lifecycle (Planning -> Compiling -> ...) is where
// the answer arrives. It cannot starve a RUNNING machine either way -- by
// the time a job streams, compilation is over.
class MachineController : public QObject {
    Q_OBJECT

public:
    explicit MachineController(QObject* parent = nullptr);
    ~MachineController() override;

    void setProfile(MachineProfile profile);
    const MachineProfile& profile() const { return m_profile; }
    // The speed ceiling JobValidator actually enforces (checkSpeedAndPower in
    // JobValidator.cpp): the profile's own MachineHardware::maxSpeedMmPerSec
    // when set, falling back to the live/saved $110/$111-derived figure for a
    // wizard-created profile that has never had one typed in. nullopt when
    // neither is known yet (offline, never connected) -- callers that clamp a
    // UI field to this must fall back to their own ceiling rather than treat
    // nullopt as "no limit".
    std::optional<double> effectiveMaxSpeedMmPerSec() const
    {
        return m_profile.hardware.maxSpeedMmPerSec > 0.0
            ? std::make_optional(m_profile.hardware.maxSpeedMmPerSec)
            : resolveMaxSpeedMmPerSec();
    }
    // Refreshes the active profile's offline firmware `$n` snapshot without
    // tearing down an active connection (used after Edit Machine's Firmware
    // tab reads or writes EEPROM). No-op for the virtual machine.
    void updateFirmwareSnapshot(const QHash<int, double>& firmwareValues,
                                const QHash<int, double>& firmwareBackup,
                                const QHash<int, QString>& firmwareTextValues = {},
                                const QHash<int, QString>& firmwareTextBackup = {});
    // Marks the active profile's calibration flag verified in memory without
    // tearing down an active connection.
    void markCalibrationVerified();

    void connectToMachine();
    void disconnectFromMachine();
    ConnectionState connectionState() const { return m_device.connection; }
    FirmwareInfo firmwareInfo() const { return m_device.firmware; }
    const ControllerCapabilities& capabilities() const { return m_capabilities; }
    // Everything the device has told us about itself, as last published by
    // the link. Exposed because a view that shows several of these at once
    // (the Firmware tab) should read one consistent value rather than four
    // accessors that could straddle an update.
    const machine::DeviceSnapshot& device() const { return m_device; }

    // Session facts the UI can report directly; JobValidator consumes a
    // snapshot of these via ValidationContext (§C.9).
    void setHomed(bool homed) { m_homed = homed; }
    bool homed() const { return m_homed; }

    JobLifecycleState lifecycleState() const { return m_state; }
    const ValidationResult& lastValidation() const { return m_validation; }
    const cam::Toolpath& lastToolpath() const { return *m_toolpath; }
    // The controller's last reported status, for a view that has to redraw on
    // some other signal and still show the state the machine is in.
    const MachineStatus& lastStatus() const { return m_lastStatus; }

    // Everything a Preview needs that only the UI thread can produce, leaving
    // this controller's own plan, validation and lifecycle untouched: a
    // Preview is not a planned run, and asking for one must not arm or disarm
    // Submit. Uses the selected machine's profile and backend, and connects to
    // nothing.
    //
    // Stage 1 (resolve) and nothing else: generating, sequencing and compiling
    // are proportional to the job -- a dithered photograph is millions of
    // G-code lines -- and belong on the Preview's worker, which is what gets
    // the rest of this struct.
    struct OfflineRequest {
        cam::JobSnapshot snapshot;
        MachineProfile profile;
        // A compiler of this machine's family, for the worker's exclusive use.
        // Its own instance rather than this controller's: compilation is pure
        // (§C.8), and a Burn must be able to compile at the same time.
        std::shared_ptr<IJobCompiler> compiler;
        // Where the job goes, resolved HERE from the same session facts a
        // Burn would use at this instant, so the preview is a picture of the
        // run the Submit button would start.
        machine::JobPlacement placement;
        // Session facts captured alongside `placement` so offline simulation
        // can validate the physical machine's carriage position and active
        // work offset without reaching back into MachineController from its
        // worker thread.
        bool machineConnected = false;
        std::optional<geometry::PointUm> workOffset;
        // Resolved here too, so a Preview is planned with the same cut-planner
        // settings a Burn would use rather than re-reading the preferences on
        // the Preview's own thread.
        cam::OverlapRemovalSettings overlapRemoval;
        QString errorMessage;

        bool ok() const { return compiler != nullptr && errorMessage.isEmpty(); }
    };
    OfflineRequest prepareOffline(const Document& document);

    // The four user verbs (§C.10) -- plan also validates; submit also
    // re-plans, compiles and queues.
    //
    // Stage 1 runs HERE, on the caller's thread; everything after it runs on
    // the planning worker (see the class comment), so by the time these
    // return the lifecycle says Planning and nothing else is true yet.
    void plan(const Document& document);
    // Takes the live Document rather than trusting the last plan(): this
    // controller never observed the document, so the only way a stale
    // snapshot cannot reach the machine is to rebuild it here. See the
    // .cpp.
    void submit(const Document& document);
    // Same as submit(const Document&) when the caller has ALREADY run stage 1
    // (cam::resolveJobSnapshot) on the live Document -- e.g. MainWindow's
    // pre-flight out-of-work-area prompt -- so stage 1 does not run twice on
    // the UI thread.
    void submit(cam::JobSnapshot snapshot);
    // THE SAME RUN, PLANNED BY SOMEBODY ELSE. The Burn workspace calculates
    // the job it is about to draw -- generate, place, sequence, compile and
    // simulate, on the Preview's own worker -- in the one moment the
    // placement is both final and not yet in flight. Handing that toolpath
    // over is what stops this controller building (and compiling) the same
    // job a SECOND time: `toolpath` is validated and compiled as it stands,
    // with no resolveJobSnapshot() and no planJob() of its own.
    //
    // `placement` and `placementDelta` are what it was placed with, so a
    // reference that moved while it was being calculated (a status report in
    // Current Position mode) re-places it exactly as replacePlan() would,
    // rather than burning the job where the head USED to be.
    void submitPrepared(std::shared_ptr<const cam::Toolpath> toolpath,
                        const machine::JobPlacement& placement,
                        geometry::PointUm placementDelta);
    void pauseJob();
    void resumeJob();
    void stopJob();

    // Drops a plan that can no longer be trusted -- the document changed,
    // or a different one became active. The UI calls this; nothing in
    // machine_lib can observe a Document on its own.
    void invalidatePlan();
    // The operator changed their mind while the worker was still planning or
    // compiling: the calculation is told to stop, its result will be dropped,
    // and a job that was on its way to the machine never gets there. A no-op
    // when nothing is being prepared.
    void cancelPendingPlan();

    // Traces the job that would run NOW, so it takes the live Document and
    // re-plans from it rather than trusting the last plan() -- the same
    // reasoning submit() is built on. Framing an operator's stale snapshot
    // walks the gantry around a rectangle the artwork has since left, and
    // requiring a plan the UI had to make first is what kept the button
    // greyed out for the workflow it exists to serve.
    // Returns true if the request was ACCEPTED FOR PREPARATION -- the job is
    // planned and validated on the worker, and the framing move goes out (or
    // is refused with a deviceError) when that comes back, announced by
    // frameDispatched(). Same semantics every other asynchronous verb here
    // has: a bool means "it went out", never "the machine did it".
    // `feedMmPerMin` is the speed to trace the outline at -- the Machine
    // panel's Jog speed, same field moveTo() takes -- or nullopt for the
    // controller's own rapid.
    bool frame(const Document& document, std::optional<double> feedMmPerMin = std::nullopt);
    // dz and feedMmPerMin default to "whatever the family does on its own",
    // so a caller with no Z axis and no speed field reads exactly as before.
    void jog(units::Micron dx, units::Micron dy, units::Micron dz = 0,
             std::optional<double> feedMmPerMin = std::nullopt);
    void home();

    // THE USER ORIGIN (feat-audid-origin.md §3): the head's last reported
    // position, captured by the operator and kept HERE -- application
    // state, as commonly done in industry-standard software for GCode devices -- never written to the
    // controller. It is what a User Origin job is placed from. Setting it
    // changes nothing on the machine, so Absolute Coords jobs, the canvas
    // marker and the controller's own G54 are untouched by it.
    //
    // false when the controller has not reported a position yet: an origin
    // captured from nothing would be a claim.
    bool setWorkOrigin();
    void clearWorkOrigin();
    std::optional<geometry::PointUm> userOrigin() const { return m_userOrigin; }
    // The origin was captured in a frame the controller has since lost (a
    // disconnect, a reset) and nothing has re-established it -- a completed
    // homing cycle does, and so does setting the origin again.
    bool userOriginStale() const { return m_userOriginStale; }
    // Rapids to the user origin, or to the machine's origin corner when
    // none is set.
    void moveToWorkOrigin();
    // Rapids, beam off, to an arbitrary point in the application's WORK
    // frame -- the Preset Manager's "Go to position" for a saved
    // MachinePosition. A thin pass-through to the session, same shape as
    // moveToWorkOrigin() above. `feedMmPerMin` is the speed the operator
    // chose, or nullopt for the machine's rapid; false when the session
    // refused it or there is none -- see IDeviceSession::moveTo().
    bool moveTo(geometry::PointUm workUm,
                std::optional<double> feedMmPerMin = std::nullopt);
    // The head's last reported position in work space, if any.
    std::optional<geometry::PointUm> lastPosition() const { return m_lastPosition; }

    // THE CONTROLLER'S OWN WORK OFFSET (GRBL's G54 + G92), as last reported.
    // Distinct from userOrigin() above in every way that matters: this one
    // lives IN THE MACHINE, survives a power cycle, and shifts every
    // coordinate the controller is commanded in. nullopt until a report has
    // carried it.
    //
    // Worth showing rather than hiding, which is the lesson that put it here:
    // the whole origin chain -- the canvas marker, MachineView::toDevice(),
    // the compiled G-code, the safety envelope -- assumes the commanded frame
    // has its zero at the profile's origin corner. When it does not, jobs run
    // offset from where they are drawn and jogs are refused for leaving a bed
    // that is not where the app thinks it is. Until this was on screen the
    // only way to find that out was to type `$#`.
    std::optional<geometry::PointUm> controllerWorkOffset() const { return m_device.workOffset; }
    // Puts the controller's work zero back on its machine zero: `G10 L2 P1`
    // clears the stored G54, `G92.1` drops any temporary offset on top of it.
    // The same pair the virtual machine is provisioned with, for the same
    // reason (SimProvisioning.cpp) -- this is the physical machine's version
    // of it, and the one-click repair for a board an earlier build of this
    // application wrote an origin into.
    //
    // NOT done automatically on connect: writing to a machine behind the
    // operator's back is exactly what caused the damage this undoes.
    bool clearControllerWorkOffset();

    // Start From / Job Origin for this machine (UserMachineConfig). A plan
    // already on screen is re-placed rather than dropped, so Frame keeps
    // tracing where the job will actually run.
    void setPlacement(StartFrom startFrom, cam::JobOrigin jobOrigin);

    // Shared-edge removal (cam/planning/OverlapRemove.hpp) for every plan
    // this controller makes. An application setting rather than a machine
    // one, pushed in from the Settings dialog and kept HERE for the same
    // reason the user origin is: this controller is what hands a complete
    // plan request to the Burn and to the Preview, so both get the same
    // answer instead of reading the preferences twice.
    //
    // Changing it drops the plan on screen rather than re-placing it --
    // unlike Start From, this changes which geometry burns, which only a
    // rebuild from the Document can produce.
    void setOverlapRemoval(const cam::OverlapRemovalSettings& settings);
    const cam::OverlapRemovalSettings& overlapRemoval() const { return m_overlapRemoval; }
    // The placement a job planned NOW would get: the mode's reference point
    // resolved from the user origin / the reported position, with the
    // fallbacks a missing one forces. Public because the canvas overlay and
    // the preview ask the same question.
    machine::JobPlacement resolvePlacement() const;
    // A bounded pulse of the beam for focusing. false when the controller
    // refused it or does not know what the power asked for means.
    bool testFire(double powerPercent, int durationMs);
    // Releases the controller's alarm lock (GRBL `$X`). The companion to
    // JobValidator's alarm gate: without it a machine with homing disabled
    // that tripped a soft limit would refuse every job with no way back.
    void clearAlarm();
    bool sendConsoleCommand(const QString& command);

    // THE DEVICE CONSOLE'S MODEL, for a view to read on its own clock. The
    // controller owns it so it spans reconnects, and hands it to every
    // session it opens. Writable because the APPLICATION's own notices
    // ("Disconnected", a safety refusal, a device error) belong in the same
    // log as the protocol traffic, in the right order with it.
    const DeviceConsoleLog& consoleLog() const { return m_consoleLog; }
    DeviceConsoleLog& consoleLog() { return m_consoleLog; }

    // THE HEAD'S MOTION, pushed in from a source only the application can
    // reach. machine_lib sits below transport_lib and sim_lib and cannot ask
    // the embedded firmware for its stepper trace itself, so the composition
    // root hands it over (MainWindow wires SimulatorEngine::motion here).
    //
    // Any machine may have one. Nothing about this is specific to the virtual
    // one -- a future backend that reports motion out of band (a board with a
    // telemetry channel, a second serial link) feeds it the same way, and no
    // view has to learn a new name for it.
    void noteMotion(const std::vector<MotionSample>& samples);

    // The safety layer's policy for this machine (docs/SAFETY-LAYER.md §5).
    // Kept here as well as on the session, because the session is created
    // lazily on connect and a policy chosen before that must still reach it.
    void setSafetyPolicy(const machine::safety::SafetyPolicy& policy);
    const machine::safety::SafetyPolicy& safetyPolicy() const { return m_safetyPolicy; }

signals:
    // Emitted on every (re)validation, even when the lifecycle state itself
    // did not move: a plan re-judged against a new fact (a work offset, a
    // completed homing cycle, a moved head) can keep its verdict and still
    // change its issues, and the panel listing them has to hear about it.
    void lifecycleStateChanged(JobLifecycleState state);
    // The framing move for a job planned on the worker actually went out to
    // the controller. Separate from frame()'s bool, which now only says the
    // request was accepted for preparation: a view that marks a job "framed"
    // has to hear the second thing, not the first.
    void frameDispatched();
    void userOriginChanged();
    // The controller's own work offset appeared or moved.
    void workOffsetChanged();
    void connectionStateChanged(ConnectionState state);
    // Negotiated controller capabilities moved (e.g. $$ handshake reported
    // $22=0/1 for homing, or the active machine profile changed).
    void capabilitiesChanged(ControllerCapabilities capabilities);
    void statusChanged(MachineStatus status);
    void positionChanged(geometry::PointUm position);
    // WHERE THE HEAD HAS BEEN since the last frame, at the best resolution
    // this machine can give -- the one feed every live view draws from
    // (BurnWorkspaceDialog, LiveMonitorWindow, VirtualMachineWindow).
    //
    // Two sources, resolved HERE so that no view has to know which machine it
    // is watching:
    //
    //   noteMotion()      a feed of the machine's own making, as fine as it
    //                     cares to report. The embedded firmware's stepper
    //                     trace is one: a sample every 0.1 mm or 5 ms.
    //   status reports    the fallback every controller affords, interpolated
    //                     between reports at frame rate. A running job is
    //                     polled roughly once a SECOND, so this is a straight
    //                     chord across a second of real motion -- honest about
    //                     where the head was last seen, and all a machine that
    //                     only answers `?` can offer.
    //
    // The first is preferred for as long as it is producing, and the fallback
    // then stays out of its way entirely: mixing them would stitch a position
    // report a second stale into the middle of a trace the head has already
    // moved past, and draw a burn that doubles back on itself.
    void motion(const std::vector<MotionSample>& samples);
    void zPositionChanged(units::Micron deviceZ);
    void progressChanged(int done, int total);
    void deviceError(MachineError error);
    // Straight through from IDeviceSession::protocolLine -- read that
    // signal's comment before connecting anything to this one. Views read
    // consoleLog() instead.
    void protocolLine(DeviceConsoleMessageKind kind, QString text);
    // Straight through from the session (IDeviceSession::safetyEvent).
    void safetyEvent(machine::safety::SafetyEvent event);

private:
    // EVERY VERB CROSSES TO THE DEVICE THREAD THE SAME WAY: a queued call,
    // nothing returned, nothing waited for. `fn` runs on the link thread
    // with the link as its argument, so a verb reads as one line and the
    // Qt::QueuedConnection appears exactly once, here.
    template <typename Fn>
    void onLink(Fn&& fn)
    {
        QMetaObject::invokeMethod(
            m_link,
            [link = m_link, fn = std::forward<Fn>(fn)]() mutable { fn(*link); },
            Qt::QueuedConnection);
    }

    // What this object can refuse WITHOUT asking the device: the handshake
    // has finished and no job is holding the channel. The same two reasons
    // every family refuses a manual command for
    // (GrblSession::canSendManualCommand()), and both are mirrored here --
    // which is what keeps the bool these verbs return meaningful after the
    // call itself became asynchronous. The session re-checks regardless, so
    // the few milliseconds in which the two can disagree (a Stop already
    // reflected here, not yet delivered there) cost a dropped command, never
    // an unexpected one.
    bool canCommandMachine() const;

    // One publication from the link, mirrored and acted on. The only place
    // connection/work-offset transitions and re-validation are triggered
    // from -- see the .cpp.
    void onDeviceSnapshot(const machine::DeviceSnapshot& snapshot);
    // The connection came up or went away: what a reconnect may no longer
    // claim about this machine.
    void noteConnectionChange(ConnectionState state);
    // The same, for a transition this object asked for and has not yet been
    // told about -- see the .cpp.
    void noteRequestedConnection(ConnectionState state);
    // The controller was soft-reset (`0x18`) or rebooted mid-session: homing
    // and last reported position are lost, and any user origin becomes stale.
    void noteControllerReset();

    // ---- THE PLANNING WORKER (see the class comment)
    //
    // Which verb asked for the calculation, because what happens when it
    // comes back is the only thing that separates them: a plan stops at the
    // verdict, a frame traces the outline, a submit compiles and streams,
    // and a revalidation re-judges a plan already on screen without
    // touching the lifecycle on the way there.
    enum class PlanIntent { PlanOnly, Frame, Submit, Revalidate };

    // ONE CALCULATION, shared with the worker that is running it: the
    // generation it belongs to, and the flag that tells it to give up. Held
    // by shared_ptr so a superseded run can unwind in its own time without
    // this object (or the next run's flag) waiting for it -- the same shape
    // sim::SimulationBuilder::Run has, for the same reason.
    struct PlanRun {
        quint64 generation = 0;
        PlanIntent intent = PlanIntent::PlanOnly;
        std::atomic<bool> cancel{false};
    };

    // Everything the worker needs, captured on the UI thread while it still
    // can be. Plain data, copied: nothing here is read back out of this
    // object once the request has been posted.
    struct PlanRequest {
        PlanIntent intent = PlanIntent::PlanOnly;
        cam::JobSnapshot snapshot;
        MachineProfile profile;
        ControllerCapabilities capabilities;
        machine::JobPlacement placement;
        cam::OverlapRemovalSettings overlapRemoval;
        ValidationContext context;
        // Submit only. A compiler for the worker's exclusive use, like the
        // one prepareOffline() hands the Preview: compilation is pure (§C.8)
        // and must not be running on this thread's instance.
        std::shared_ptr<IJobCompiler> compiler;
        // Frame only -- the speed the outline is traced at.
        std::optional<double> frameFeedMmPerMin;
        // An already-built plan to work from, which is what makes the worker
        // skip planJob() entirely: submitPrepared()'s hand-over, and a
        // revalidation of the plan on screen (shared rather than copied --
        // see m_toolpath).
        std::shared_ptr<const cam::Toolpath> prepared;
        geometry::PointUm preparedDelta;
    };

    struct PlanOutcome {
        std::shared_ptr<const cam::Toolpath> toolpath;
        geometry::PointUm placementDelta;
        ValidationResult validation;
        // Submit only: the compiled job, or the reason there is none.
        std::shared_ptr<CompiledJob> job;
        QString compileError;
    };

    // UI thread: the profile, placement, capabilities and validation context
    // one request is judged against, in ONE place so the four verbs cannot
    // disagree about what a plan is made from.
    PlanRequest capturePlanInputs(PlanIntent intent);
    ValidationContext buildValidationContext();
    // UI thread: supersedes whatever was running and posts this request.
    void startPlan(PlanRequest request);
    // UI thread: a result nobody is waiting for is a calculation nobody
    // should still be doing -- bumps the generation AND sets the abort flag.
    void cancelActivePlan();
    // A job is being prepared for the MACHINE right now, as opposed to a plan
    // or a frame: the one calculation no other verb may supersede, because
    // dropping it leaves the laser silent with nothing to say why.
    bool submitPending() const;
    // UI thread: the plan, the validation and the placement go, whatever
    // produced them. Shared by invalidatePlan() and cancelPendingPlan().
    void dropPlan();
    // WORKER THREAD. Posts everything back as a queued lambda, guarded by
    // the generation, so a late result is dropped rather than racing.
    void executePlan(PlanRequest request, std::shared_ptr<PlanRun> run);
    // UI thread, for the generation that is still current.
    void applyPlan(const PlanRequest& request, PlanOutcome outcome);
    void dispatchFrame(const PlanRequest& request);
    void dispatchSubmit(const PlanRequest& request, PlanOutcome& outcome);
    // The compiler a submit's worker gets. See the .cpp.
    std::shared_ptr<IJobCompiler> compilerForWorker();

    void setState(JobLifecycleState state);
    void computeValidation();
    void revalidate();
    // Re-judges a plan already on screen, and only then: homing, a work
    // offset, a settings read and a document edit all land here, and
    // JobValidator walks every segment.
    void revalidateIfJudged();
    // The head moved (a status report said so): remembered for Current
    // Position placement, and a plan placed from the previous position is
    // moved along with it. See the .cpp.
    void noteHeadPosition(geometry::PointUm position);
    // The fallback feed's bookkeeping: two reported positions to interpolate
    // between, and how far apart they actually arrived.
    void noteMotionReport(geometry::PointUm position);
    // One frame of the fallback feed. Does nothing while noteMotion() is
    // supplying the real thing.
    void emitMotionFrame();
    // Re-places the plan on screen for the placement a job would get NOW
    // (a changed mode, a new user origin, a moved head) and re-judges it.
    void replacePlan();
    // The translation half of replacePlan(), without its lifecycle guard or
    // its re-judging: moves the plan this controller holds from the
    // reference it was placed at to `placement`. Split out because
    // submitPrepared() has to do exactly this to a plan it is about to BURN,
    // where the states replacePlan() refuses are the only ones it can be in.
    void placePlanAt(const machine::JobPlacement& placement);
    // Re-reads ControllerCapabilities from the live session's publication
    // when there is one, so the refinements it makes from the controller's
    // own settings ($20/$22) actually reach validation. See the .cpp.
    void refreshCapabilities();
    // Watches the controller's status word for a completed homing cycle.
    // See the .cpp.
    void noteHomingProgress(const MachineStatus& status);
    // A homing cycle finished: the one thing that can legitimately set
    // m_homed, reached either from the status word above or from the
    // session's own acknowledgement. See the .cpp.
    void completeHoming();
    // Live-session-first, profile-fallback read of one tracked controller
    // setting ($130/$131/$23 today).
    std::optional<double> resolveTracked(
        TrackedValue<double> ControllerSettingsSnapshot::* field) const;
    // Prefers a live GrblSession reading over the profile's last-verified
    // snapshot; nullopt when neither has one (feat-discovery-machine.md
    // §5/§11 -- never falls back to a guessed default here).
    std::optional<double> resolveMaxSpindleSpeedS() const;
    std::optional<bool> resolveLaserModeEnabled() const;
    // $110/$111 reduced to one mm/s ceiling -- JobValidator's fallback
    // speed limit when the profile carries no maxSpeedMmPerSec of its own.
    std::optional<double> resolveMaxSpeedMmPerSec() const;

    MachineProfile m_profile;
    const IControllerBackend* m_backend = nullptr;
    // Shared rather than owned outright: the planning worker holds it for as
    // long as a compile takes, and setProfile() may drop this controller's
    // reference to it in the middle of that.
    std::shared_ptr<IJobCompiler> m_compiler;
    // THE DEVICE THREAD and the one object that lives on it. Created once,
    // for this controller's whole life, rather than per connection: the
    // session's thread affinity has to be stable, and a thread started and
    // joined on every machine change is a lifetime problem with no upside.
    QThread m_linkThread;
    machine::DeviceLink* m_link = nullptr;
    // WHICH SESSION THIS OBJECT IS LISTENING TO. Bumped by setProfile() and
    // by connectToMachine(), handed to DeviceLink::open()/close(), and
    // checked by every slot the link is connected to -- the same shape
    // m_planGeneration gives the planning worker, and for the same reason: a
    // fact that crosses a thread boundary arrives LATE, and late is only
    // harmless while it is still about the session that produced it. Without
    // it, picking a different machine mid-run left the new profile holding
    // the old board's status, position and job outcome.
    quint64 m_sessionEpoch = 0;
    // What the device last told us about itself. The ONLY source for every
    // connection/firmware/settings/work-offset answer this class gives.
    machine::DeviceSnapshot m_device;
    // Outlives every session this controller opens -- see connectToMachine().
    // Written from the device thread and read from this one; it takes its own
    // lock (DeviceConsoleLog's header).
    DeviceConsoleLog m_consoleLog;
    machine::safety::SafetyPolicy m_safetyPolicy;

    // THE PLANNING THREAD and the context object that lives on it, created
    // on the first plan rather than in the constructor: a controller that is
    // only ever connected to (Machine Manager, the Firmware tab) should not
    // be paying for a thread it never uses. Joined in the destructor.
    QThread m_planThread;
    QObject* m_planContext = nullptr;
    // THE GENERATION EVERY RESULT IS JUDGED AGAINST. Bumped by every new
    // request and by everything that drops a plan, which is what makes a
    // superseded calculation's result unusable rather than merely late.
    quint64 m_planGeneration = 0;
    std::shared_ptr<PlanRun> m_activePlan;

    ControllerCapabilities m_capabilities;
    JobLifecycleState m_state = JobLifecycleState::Idle;
    // THE PLAN ON SCREEN. Held by pointer to const rather than by value so
    // nothing proportional to the job is ever COPIED on this thread, and a
    // worker reading it never races with a later translation (placePlanAt()
    // allocates a moved copy only when the placement actually shifts). Never
    // null -- an empty Toolpath is what "no plan" looks like, so every reader
    // may dereference it.
    std::shared_ptr<const cam::Toolpath> m_toolpath = std::make_shared<const cam::Toolpath>();
    ValidationResult m_validation;
    bool m_homed = false;
    // A homing cycle was seen running and has not been resolved yet (the
    // status word went to "Home"); the next Idle completes it, an Alarm
    // cancels it.
    bool m_homingSeen = false;
    // The controller is latched in ALARM: it rejects every G-code line with
    // error:9 until `$X` or `$H` clears it. Tracked from the session's
    // status reports and alarm errors so JobValidator can gate on it
    // without reaching into a live IDeviceSession itself.
    bool m_alarmed = false;
    // The controller's last reported state. A job may only start from Idle:
    // streamed into a homing or running machine the lines are simply not
    // answered, and the ack watchdog reports a stall that never happened.
    MachineStatus m_lastStatus;

    // Placement state (feat-audid-origin.md). The position is the session's
    // last positionChanged(), in work space; it is dropped on disconnect
    // because the next board to answer may be anywhere. The user origin
    // survives a disconnect but is marked stale by it -- see
    // userOriginStale().
    std::optional<geometry::PointUm> m_lastPosition;

    // The motion feed (see the signal). m_tracedMotion latches on the first
    // pushed batch and is dropped with the connection, because whether a
    // machine has a feed of its own is a fact about the session, not about
    // which machine it is.
    //
    // m_motionTimer runs ON DEMAND: armed by noteMotionReport() when there
    // are two different positions to interpolate between, stopped by
    // emitMotionFrame() on the frame that reaches the second one, and by
    // anything that makes the interpolation meaningless (a trace taking
    // over, a disconnect, a profile swap). An idle connected machine then
    // costs no wake-ups at all -- see the constructor.
    QTimer m_motionTimer;
    QElapsedTimer m_motionClock;
    QElapsedTimer m_sinceReport;
    bool m_tracedMotion = false;
    bool m_hasMotionReport = false;
    bool m_lastEmittedLaserOn = false;
    geometry::PointUm m_motionFrom;
    geometry::PointUm m_motionTo;
    double m_reportIntervalMs = 1000.0;
    std::optional<geometry::PointUm> m_userOrigin;
    bool m_userOriginStale = false;
    // What m_toolpath was placed with, and by how much, so replacePlan() can
    // move it to a new reference without rebuilding it.
    machine::JobPlacement m_placement;
    geometry::PointUm m_placementDelta;
    cam::OverlapRemovalSettings m_overlapRemoval;
};
