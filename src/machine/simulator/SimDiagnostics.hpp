#pragma once

#include <QByteArray>
#include <QString>

namespace machine {

// WHAT THE SIMULATED FIRMWARE SAID, TRANSLATED.
//
// The Preview is calculated by streaming a job through the embedded grblHAL,
// so it can fail the way a controller fails: an `error:n` to a line it refuses
// to parse, an `ALARM:n` that latches the machine. Those codes are the
// firmware's own vocabulary and mean nothing to someone who asked for a
// picture of their job -- and they are NOT the same event as the identical
// code arriving from a physical machine, because here nothing moved and
// nothing is at risk. One translation lives here so the Preview never puts a
// raw firmware line in front of the user.
//
// GRBL-specific by nature: the embedded firmware IS grblHAL, and these are its
// numbers (grbl/errors.h, grbl/alarms.h).
struct SimDiagnostic {
    // What the user has to change, which is the only distinction that decides
    // what the dialog can offer them.
    enum class Cause {
        None,
        // The job itself: a parameter, a dimension, an operation setting. The
        // user fixes this and the preview works.
        JobParameters,
        // The simulated controller's state (a latched alarm, a lock). Nothing
        // about the job is wrong; the app recovers from it by itself where it
        // can, and says so where it cannot.
        MachineState,
        // The simulation did not get far enough to judge the job: the firmware
        // did not boot, stopped answering, or the calculation was refused.
        Simulation
    };

    Cause cause = Cause::None;
    QString title;       // one line, imperative where there is something to do
    QString explanation; // what happened, in the user's terms
    QString remedy;      // what to change; empty when there is nothing to do
    QString raw;         // the firmware's own line, for the details pane only

    bool isEmpty() const { return cause == Cause::None && title.isEmpty(); }
};

// `line` is a complete firmware response: "error:22", "ALARM:2", or a status
// report's state word. Anything unrecognised still comes back as a usable
// diagnostic -- generic text plus the raw line -- rather than nothing.
SimDiagnostic diagnoseGrblError(int code, const QByteArray& line);
SimDiagnostic diagnoseGrblAlarm(int code, const QByteArray& line);

// The firmware answers `error:9` to every G-code line while an alarm is
// latched. That is a state the app clears itself (`$X`) rather than a question
// for the user, which is what this asks about a code.
bool isAlarmLockError(int code);

} // namespace machine
