#pragma once

#include "machine/controller/IDeviceSession.hpp"

#include <QObject>
#include <optional>

// Threaded job queue, in spirit (CAM-ARCHITECTURE.md §C.9/§B.11). Adapts
// MeerK40t's resumable job.step() contract to this codebase's event-driven
// model instead of porting it literally: here, "every cycle re-checks
// pause/stop" is achieved because pause()/resume()/stop() forward directly
// to the session's own realtime commands (GRBL's '!'/'~'/0x18, §B.12),
// which take effect immediately regardless of where job streaming
// currently is -- not by a polled step() loop.
//
// ONE RUN, NO QUEUE BEHIND IT. Priority pre-emption (MeerK40t's
// holdWork(priority), needed by things like galvo's live-light job, §D.4)
// used to be modelled here as a std::deque for forward compatibility, and
// the modelling cost more than it was worth: a job the SESSION refused was
// parked in that deque, and the next resume()/jobFinished() started it by
// itself -- so a submission the operator was told nothing about could fire
// the laser minutes later. A queue is a feature worth having, but it needs
// to be VISIBLE (with a way to cancel an entry) before it is safe to offer,
// and until then the honest shape is the one below: one job in flight, a
// refusal reported straight back to the caller, nothing retained.
struct SpoolerJob {
    std::shared_ptr<CompiledJob> job;
    // What a visible queue would order by. Carried on the run in flight so
    // the submission is recorded whole; it orders nothing today, because
    // there is nothing behind it to order against.
    int priority = 0;
};

class Spooler : public QObject {
    Q_OBJECT

public:
    explicit Spooler(IDeviceSession* session, QObject* parent = nullptr);

    // Submits `job` to the session NOW. False means it is not running and
    // was not kept: nothing to submit, no session, a run already in flight,
    // or the session itself refused it (not Ready, wrong delivery). The
    // caller is the one that has to say so -- see DeviceLink::submit().
    bool enqueue(std::shared_ptr<CompiledJob> job, int priority = 0);
    void pause();
    void resume();
    void stop(); // aborts whatever is running

    bool isEmpty() const { return !m_active.has_value(); }
    bool isPaused() const { return m_paused; }
    bool hasActiveJob() const { return m_active.has_value(); }

signals:
    void queueChanged();

private:
    void onJobFinished(JobOutcome outcome);

    IDeviceSession* m_session;
    std::optional<SpoolerJob> m_active;
    bool m_paused = false;
};
