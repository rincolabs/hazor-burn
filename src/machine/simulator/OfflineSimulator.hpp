#pragma once

#include "MotionTrace.hpp"
#include "SimDiagnostics.hpp"
#include "machine/controller/CompiledJob.hpp"
#include "machine/profile/MachineProfile.hpp"

#include "geometry/PointUm.hpp"

#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <optional>
#include <vector>

// THE PREVIEW'S CALCULATION.
//
// Runs a compiled job through the embedded grblHAL as fast as the host allows
// and reports the motion it produced. The firmware's own planner decides the
// timing, so acceleration, deceleration, junction speeds and lookahead are the
// machine's rather than an approximation of them -- and a job that would take
// half an hour on the bench is calculated in seconds, because only simulated
// time has to pass.
//
// Blocking by design, and therefore for a worker thread: it owns the firmware
// for the duration (SimulatorEngine::Owner::Offline) and refuses to start while
// a virtual machine holds it, rather than disturbing a running session.
//
// The HOST must not become the pacing element. Simulated time runs hundreds of
// times faster than wall time here, so every millisecond this thread spends not
// answering the firmware is seen by the firmware as a controller whose sender
// went quiet for a second -- it drains its planner and comes to a full stop. The
// waits below therefore spin while the run is live and only back off once the
// firmware has genuinely gone silent.
class OfflineSimulator {
public:
    struct Request {
        MachineProfile profile;
        IChunkSource* gcode = nullptr;
        // Sizes the motion trace, nothing else: the timeline is navigated on
        // screen, so sampling it finer than a viewport can draw would cost
        // memory and buy nothing. Left at zero, the default resolution applies.
        cam::JobEstimate estimate;
        // Where the head is when the job starts, in work space. The firmware
        // boots at its own machine zero; a real run starts from wherever the
        // head was left, and the first rapid of the timeline has to come from
        // there -- a Current Position job most of all, where that spot IS the
        // job's reference. The head is driven there before tracing begins, so
        // the positioning move is not part of the timeline. Absent, the run
        // starts where the firmware does.
        std::optional<geometry::PointUm> headStartUm;
    };

    // Lines handed to the firmware out of `total` (-1 when the stream cannot
    // say). Called from the worker thread, often -- it must not block.
    using ProgressFn = std::function<void(int done, int total)>;

    struct Result {
        std::vector<MotionSample> samples;
        double simulatedSeconds = 0.0;
        // Samples the drain could not keep up with. Each one costs resolution
        // only -- every sample carries absolute time and position -- but a
        // large count means the timeline is coarser than it claims.
        quint64 dropped = 0;
        // Why the run did not finish, in the user's terms rather than the
        // firmware's. Empty on success.
        machine::SimDiagnostic diagnostic;
        bool cancelled = false;
        // What the app put right by itself to get the preview calculated (an
        // alarm the simulated controller booted with, say). Worth saying, never
        // worth stopping for.
        QStringList recovered;

        bool ok() const { return diagnostic.isEmpty() && !cancelled; }
    };

    static Result run(const Request& request, const std::atomic<bool>& cancel,
                      const ProgressFn& progress = {});
};
