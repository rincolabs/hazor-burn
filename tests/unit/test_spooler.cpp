#define BOOST_TEST_MODULE spooler
#include <boost/test/included/unit_test.hpp>

#include "machine/execution/Spooler.hpp"

#include <QCoreApplication>

// Pins §G.5's `spooler_lifecycle`: pause/resume/stop, and the one contract
// the whole class now rests on -- ONE run at a time, submitted straight to
// the session, with a refusal reported back rather than parked (Spooler.hpp).
// The event-driven equivalent of MeerK40t's resumable job.step() contract
// (§B.11) is that pause/resume/stop forward to the session's own realtime
// commands, not that anything here polls.

struct QtAppFixture {
    QtAppFixture() {
        static int argc = 1;
        static char* argv[] = {const_cast<char*>("test")};
        static QCoreApplication app(argc, argv);
    }
};
BOOST_GLOBAL_FIXTURE(QtAppFixture);

namespace {

// A minimal IDeviceSession test double -- no QObject of its own needed
// (it adds no new signals/slots beyond what IDeviceSession already
// declares, so no extra moc processing is required for this class).
class FakeDeviceSession : public IDeviceSession {
public:
    using IDeviceSession::IDeviceSession;

    ControllerCapabilities capabilities() const override { return {}; }
    void connectDevice() override {}
    void disconnectDevice() override {}
    ConnectionState connectionState() const override { return ConnectionState::Ready; }
    FirmwareInfo firmware() const override { return {}; }

    bool submit(std::shared_ptr<CompiledJob> job) override
    {
        if (!acceptSubmits) return false;
        activeJob = std::move(job);
        ++submitCount;
        if (finishSynchronously) completeActiveJob(JobOutcome::Completed);
        return true;
    }
    void pause() override { ++pauseCount; }
    void resume() override { ++resumeCount; }
    void stop() override { ++stopCount; activeJob.reset(); }
    void frame(const std::array<geometry::PointUm, 4>&,
               std::optional<geometry::PointUm> = std::nullopt,
               std::optional<double> = std::nullopt) override {}
    void jog(units::Micron, units::Micron, units::Micron, std::optional<double>) override {}
    void home() override {}

    void completeActiveJob(JobOutcome outcome)
    {
        activeJob.reset();
        emit jobFinished(outcome);
    }

    bool acceptSubmits = true;
    bool finishSynchronously = false;
    int submitCount = 0, pauseCount = 0, resumeCount = 0, stopCount = 0;
    std::shared_ptr<CompiledJob> activeJob;
};

} // namespace

// Rec 14 (audit finding M8). This case used to assert the opposite: that a
// job enqueued during a run was PARKED and then started automatically when
// the first one finished. For a laser that is the wrong default -- the
// second submission is overwhelmingly a re-submit of the same artwork, and
// parking it meant the same geometry burned a second time over material that
// had already been cut, minutes later, with nothing on screen having said
// so. Queueing a genuinely different job is a feature worth having, but it
// needs a visible queue (and a way to cancel an entry) first.
BOOST_AUTO_TEST_CASE(a_second_job_is_refused_while_one_is_running)
{
    FakeDeviceSession session;
    Spooler spooler(&session);

    auto jobA = std::make_shared<CompiledJob>();
    auto jobB = std::make_shared<CompiledJob>();

    BOOST_TEST(spooler.enqueue(jobA, 0));
    BOOST_TEST(session.submitCount == 1);
    BOOST_TEST(session.activeJob == jobA);

    BOOST_TEST(!spooler.enqueue(jobB, 0)); // refused outright, not parked
    BOOST_TEST(session.submitCount == 1);
    BOOST_TEST(spooler.hasActiveJob());

    // Finishing A starts nothing, because nothing was queued behind it.
    session.completeActiveJob(JobOutcome::Completed);
    BOOST_TEST(session.submitCount == 1);
    BOOST_TEST(spooler.isEmpty());

    // ...and the machine is free again straight away.
    BOOST_TEST(spooler.enqueue(jobB, 0));
    BOOST_TEST(session.activeJob == jobB);
}

// 02-p0-execution-contracts.md §1. The defect: pump() put a job the SESSION
// had refused back on the queue and enqueue() returned true anyway. Both
// halves hurt. The true meant MachineController had already set Running with
// nothing left to take it out of that state again, so the Job panel stayed on
// "Running" with Pause/Stop armed against a machine that was never given the
// job; the re-queue meant the refused job sat there until the next resume()
// or jobFinished() started it, unannounced, over material already cut.
BOOST_AUTO_TEST_CASE(a_job_the_session_refuses_is_reported_refused_and_not_kept)
{
    FakeDeviceSession session;
    session.acceptSubmits = false; // not Ready, wrong delivery -- the session says no
    Spooler spooler(&session);

    auto refused = std::make_shared<CompiledJob>();
    BOOST_TEST(!spooler.enqueue(refused, 0)); // the caller is TOLD
    BOOST_TEST(spooler.isEmpty());            // and nothing was retained
    BOOST_TEST(!spooler.hasActiveJob());

    // The two things that used to start it by themselves.
    session.acceptSubmits = true;
    spooler.resume();
    BOOST_TEST(session.submitCount == 0);
    BOOST_TEST(session.activeJob == nullptr);

    session.completeActiveJob(JobOutcome::Completed);
    BOOST_TEST(session.submitCount == 0);
    BOOST_TEST(spooler.isEmpty());

    // A later submission of its own still works: the refusal cost the job,
    // not the spooler.
    BOOST_TEST(spooler.enqueue(refused, 0));
    BOOST_TEST(session.activeJob == refused);
}

// Priority is carried on the run in flight and orders nothing, because there
// is nothing behind it to order against (Spooler.hpp). Stated as a test so
// the signature's second argument cannot be mistaken for a queue that exists.
BOOST_AUTO_TEST_CASE(priority_does_not_make_a_second_job_pre_empt_the_first)
{
    FakeDeviceSession session;
    Spooler spooler(&session);

    auto low = std::make_shared<CompiledJob>();
    auto high = std::make_shared<CompiledJob>();

    BOOST_TEST(spooler.enqueue(low, 0));
    BOOST_TEST(!spooler.enqueue(high, 10)); // no pre-emption, no parking
    BOOST_TEST(session.submitCount == 1);
    BOOST_TEST(session.activeJob == low);

    session.completeActiveJob(JobOutcome::Completed);
    BOOST_TEST(session.submitCount == 1); // and nothing of `high` survived
    BOOST_TEST(spooler.isEmpty());
}

BOOST_AUTO_TEST_CASE(pause_and_resume_forward_to_the_session)
{
    FakeDeviceSession session;
    Spooler spooler(&session);

    spooler.pause();
    BOOST_TEST(session.pauseCount == 1);
    BOOST_TEST(spooler.isPaused());

    spooler.resume();
    BOOST_TEST(session.resumeCount == 1);
    BOOST_TEST(!spooler.isPaused());
}

BOOST_AUTO_TEST_CASE(stop_aborts_the_active_job)
{
    FakeDeviceSession session;
    Spooler spooler(&session);

    BOOST_TEST(spooler.enqueue(std::make_shared<CompiledJob>(), 0)); // becomes active
    BOOST_TEST(!spooler.enqueue(std::make_shared<CompiledJob>(), 0)); // refused outright
    BOOST_TEST(session.submitCount == 1);
    BOOST_TEST(!spooler.isEmpty());

    spooler.stop();
    BOOST_TEST(session.stopCount == 1);
    BOOST_TEST(spooler.isEmpty());

    // A late jobFinished arriving after stop() must not start anything new.
    session.completeActiveJob(JobOutcome::Aborted);
    BOOST_TEST(spooler.isEmpty());
    BOOST_TEST(session.submitCount == 1);
}

// If a session completes or faults a job synchronously from inside submit(),
// Spooler::enqueue() must not overwrite m_active AFTER onJobFinished() has
// already cleared it, which would permanently wedge all later submissions.
BOOST_AUTO_TEST_CASE(a_job_finishing_synchronously_in_submit_leaves_spooler_free)
{
    FakeDeviceSession session;
    session.finishSynchronously = true;
    Spooler spooler(&session);

    BOOST_TEST(spooler.enqueue(std::make_shared<CompiledJob>(), 0));
    BOOST_TEST(spooler.isEmpty());
    BOOST_TEST(!spooler.hasActiveJob());

    session.finishSynchronously = false;
    auto second = std::make_shared<CompiledJob>();
    BOOST_TEST(spooler.enqueue(second, 0));
    BOOST_TEST(session.activeJob == second);
    BOOST_TEST(spooler.hasActiveJob());
}
