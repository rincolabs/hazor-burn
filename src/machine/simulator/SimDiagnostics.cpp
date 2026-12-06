#include "SimDiagnostics.hpp"

#include <QCoreApplication>

namespace machine {

namespace {

QString text(const char* source)
{
    return QCoreApplication::translate("SimDiagnostics", source);
}

SimDiagnostic make(SimDiagnostic::Cause cause, const QString& title,
                   const QString& explanation, const QString& remedy,
                   const QByteArray& line)
{
    SimDiagnostic diagnostic;
    diagnostic.cause = cause;
    diagnostic.title = title;
    diagnostic.explanation = explanation;
    diagnostic.remedy = remedy;
    diagnostic.raw = QString::fromLatin1(line).trimmed();

    return diagnostic;
}

} // namespace

bool isAlarmLockError(int code)
{
    return code == 9;
}

SimDiagnostic diagnoseGrblError(int code, const QByteArray& line)
{
    using Cause = SimDiagnostic::Cause;

    switch (code) {
    case 2:
    case 23:
    case 25:
    case 28:
    case 33:
        // A coordinate or a word the controller could not read. Every number
        // in the stream is generated, so this is a job whose figures fall
        // outside what the G-code format can carry -- an enormous dimension,
        // or a speed/power that resolved to something that is not a number.
        return make(Cause::JobParameters,
                    text("This job contains a value the controller cannot accept"),
                    text("The controller rejected one of the job's own coordinates or "
                         "parameters while the preview was being calculated."),
                    text("Check the operation's speed, power and line interval, and that the "
                         "artwork sits within the machine's work area."),
                    line);
    case 22:
        return make(Cause::JobParameters,
                    text("An operation has no cutting speed"),
                    text("The controller refused every cutting move because the job never set a "
                         "feed rate: at least one operation is still at a speed of zero."),
                    text("Open the Operation Flow card for each operation and give it a speed "
                         "above zero."),
                    line);
    case 20:
    case 21:
    case 24:
    case 26:
    case 31:
    case 36:
        return make(Cause::Simulation,
                    text("The controller does not support part of this job"),
                    text("The preview's firmware refused a command the job needs, so the run "
                         "could not be followed through to the end."),
                    text("If the job uses an operation type you have just added, report this "
                         "preview — the job itself is not at fault."),
                    line);
    case 9:
        return make(Cause::MachineState,
                    text("The simulated controller was locked"),
                    text("The firmware the preview runs on had an alarm latched, which makes it "
                         "refuse every movement command."),
                    QString(),
                    line);
    case 15:
        return make(Cause::JobParameters,
                    text("The job reaches outside the machine's travel"),
                    text("A movement in this job goes beyond the travel the selected machine "
                         "declares, so the controller refused it."),
                    text("Move or resize the artwork so the whole job fits inside the work area, "
                         "or correct the machine's bed size."),
                    line);
    case 17:
        return make(Cause::MachineState,
                    text("Laser mode could not be enabled"),
                    text("The preview's firmware refused to run in laser mode, so the beam would "
                         "not have been modulated the way the job expects."),
                    QString(),
                    line);
    default:
        break;
    }

    return make(Cause::Simulation,
                text("The preview could not be calculated"),
                text("The controller rejected one of the job's lines while the preview was being "
                     "calculated, so the rest of the run could not be followed."),
                text("Check the operations' speed, power and line interval; if they look right, "
                     "the job may use something this controller cannot express."),
                line);
}

SimDiagnostic diagnoseGrblAlarm(int code, const QByteArray& line)
{
    using Cause = SimDiagnostic::Cause;

    switch (code) {
    case 1:
    case 2:
        // Soft/hard limit. In a simulated run nothing crashed -- what it means
        // is that the job asks the head to go somewhere the machine cannot.
        return make(Cause::JobParameters,
                    text("The job does not fit the machine's work area"),
                    text("The preview stopped because the job sends the head past the travel "
                         "limits of the selected machine."),
                    text("Move or resize the artwork so the whole job is inside the work area, "
                         "or check that the machine's bed size and origin corner are right."),
                    line);
    case 3:
        return make(Cause::Simulation,
                    text("The simulated run was interrupted"),
                    text("The firmware was reset while it was still moving, so the preview has no "
                         "reliable picture of the rest of the job."),
                    QString(),
                    line);
    case 6:
    case 7:
    case 8:
    case 9:
    case 11:
        return make(Cause::MachineState,
                    text("The simulated controller wanted to home first"),
                    text("The firmware the preview runs on asked for a homing cycle it could not "
                         "complete. This is about the simulated controller, not about the job."),
                    QString(),
                    line);
    case 10:
        return make(Cause::MachineState,
                    text("The simulated controller reported an emergency stop"),
                    text("The firmware the preview runs on came up with its emergency stop "
                         "asserted, so it refuses to move."),
                    QString(),
                    line);
    default:
        break;
    }

    return make(Cause::MachineState,
                text("The simulated controller alarmed"),
                text("The firmware the preview runs on raised an alarm and stopped, so the rest "
                     "of the job was not followed."),
                QString(),
                line);
}

} // namespace machine
