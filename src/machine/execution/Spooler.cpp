#include "Spooler.hpp"


Spooler::Spooler(IDeviceSession* session, QObject* parent) : QObject(parent), m_session(session)
{
    if (m_session)
        connect(m_session, &IDeviceSession::jobFinished, this, &Spooler::onJobFinished);
}

// One run at a time, enforced HERE and not only by a greyed-out button: the
// queued hop from the facade means two Submits can be in flight before
// either is recorded (DeviceLink::submit()).
//
// A REFUSAL IS FINAL AND IS REPORTED. Both halves of that used to be wrong.
// The job went into a deque and this returned true whatever the session
// said, so a submission the session had already rejected left the facade
// stuck in Running with nothing coming to take it out of that state -- and
// left the job itself parked where the next resume() or jobFinished() would
// start it, unannounced, over material that had already been cut.
bool Spooler::enqueue(std::shared_ptr<CompiledJob> job, int priority)
{
    if (!job || !m_session) return false;
    if (m_active) return false;
    // Recorded as active BEFORE submit() so that:
    //  1) observers checking hasActiveJob() during the initial burst (such as
    //     DeviceLink::jobInFlight()) see the job in flight immediately; and
    //  2) if the session finishes or faults the job synchronously inside
    //     submit(), onJobFinished() clears m_active cleanly instead of being
    //     overwritten afterwards. If submit() refuses, we roll m_active back.
    m_paused = false;
    m_active = SpoolerJob{job, priority};
    if (!m_session->submit(std::move(job))) {
        m_active.reset();
        return false;
    }
    emit queueChanged();
    return true;
}

void Spooler::onJobFinished(JobOutcome outcome)
{
    (void)outcome; // phase 1 does not retry/re-queue on Faulted -- inventing
                    // that policy without a real failure case to design
                    // against would be guessing, not implementing.
    m_paused = false;
    m_active.reset();
    emit queueChanged();
}

void Spooler::pause()
{
    m_paused = true;
    if (m_session) m_session->pause();
}

void Spooler::resume()
{
    m_paused = false;
    if (m_session) m_session->resume();
}

void Spooler::stop()
{
    m_paused = false;
    if (m_session) m_session->stop();
    m_active.reset();
    emit queueChanged();
}
