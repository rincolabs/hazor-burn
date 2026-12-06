#pragma once

#include <QString>
#include <optional>

// THE PROTOCOL-NEUTRAL ACCOUNT OF WHAT ONE OUTGOING COMMAND WOULD MAKE THE
// MACHINE DO (docs/SAFETY-LAYER.md §2).
//
// The safety layer judges INTENT, never bytes: CommandGuard (the rules) is
// written once, in terms of these structs, and each controller family
// contributes an ICommandInterpreter that turns its own wire format into
// them -- G-code words for GRBL today, a binary opcode stream for Ruida
// tomorrow. Nothing in this file names a G-code, an M-code or a `$`
// command, and that is the whole point: a rule such as "no rapid with the
// beam on" must not have to be rewritten when the second protocol arrives.
namespace machine::safety {

// A coordinate in the frame the controller is COMMANDED in: device axes,
// millimetres, zero wherever the controller's active work frame puts it
// (GRBL's G54). Per-axis optional, because a command names only the axes
// it moves and the others stay where they physically are -- which is not
// "zero", and is not necessarily known either.
struct AxisTarget {
    std::optional<double> x;
    std::optional<double> y;
    std::optional<double> z;
};

struct MotionIntent {
    // Rapid and Jog are the two the beam must be off for; Linear and Arc
    // are the cuts; Probe is a slow linear move that stops on contact.
    enum class Kind { Rapid, Linear, Arc, Jog, Probe };
    Kind kind = Kind::Linear;

    // Resolved to ABSOLUTE commanded coordinates by the interpreter -- from
    // the guard's tracked position when the command itself was relative,
    // or from the controller's reported offset when it was expressed in
    // machine coordinates. Axes the command did not name stay unset.
    AxisTarget target;
    // The command was relative, so `target` was derived from the position
    // the interpreter was handed. The guard uses this to re-check the move
    // against the controller's own last report when the two disagree.
    bool relative = false;
    // The target depended on a position or offset the interpreter did not
    // have (a relative move from nowhere, an arc with no start point, a
    // machine-coordinate move with no known offset): there is nothing to
    // check, which is itself a finding.
    bool targetUnresolved = false;
    // The farthest the path strays from the straight line between its
    // ends: an arc's bounding box, in the same frame as `target`. Empty for
    // a straight move, whose extremes are its endpoints.
    struct Extent {
        double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    };
    std::optional<Extent> extent;
    // The move continues to a position STORED IN THE CONTROLLER (GRBL's
    // G28/G30) after `target`: nothing sent on the wire says where that is.
    bool continuesToStoredPosition = false;
};

// The state the beam (spindle / laser output) is in AFTER the command runs,
// whether or not the command changed it. What matters for a rapid is not
// "did this line switch the laser on" but "will the laser be on while the
// head crosses the material".
struct BeamState {
    bool enabled = false; // the output is commanded on (GRBL's M3/M4, as opposed to M5)
    double level = 0.0;   // the commanded power, in the controller's own unit (GRBL's S)
    bool armed() const { return enabled && level > 0.0; }
};

struct CommandIntent {
    enum class Kind {
        Empty,              // a comment, a blank line, a program marker
        Motion,             // the head moves (see `motion`)
        BeamControl,        // the beam is switched or re-levelled, with no motion
        Dwell,              // the head waits in place (with the beam in `beamAfter`)
        Home,               // a homing cycle: the controller re-finds its reference
        ClearAlarm,         // releases the controller's alarm latch
        Query,              // reads state or settings; changes nothing physical
        ConfigurationWrite, // changes the controller's own settings
        WorkFrameChange,    // moves the zero every later coordinate is measured from
        ModalOnly,          // changes how LATER commands are read (units, distance mode, ...)
        ProgramControl,     // program pause/end markers
        Realtime,           // the out-of-band channel: hold, resume, reset, overrides
        Unrecognized,       // syntactically fine, meaning unknown to the interpreter
        Malformed,          // could not be parsed; must not go out as-is
    };
    Kind kind = Kind::Empty;

    std::optional<MotionIntent> motion;
    // Set for every command whose family tracks a modal beam state (GRBL:
    // every G-code line), so a rule can ask what the beam will be doing
    // during THIS command even when the command never mentions it.
    std::optional<BeamState> beamAfter;
    // This command itself switched or re-levelled the beam.
    bool beamChanged = false;
    // A feed rate named on this command, in mm/min, whatever unit the wire
    // used. Checked wherever it appears: a bare feed word with no motion
    // still sets the rate every later move runs at.
    std::optional<double> feedMmPerMin;
    // The feed word cannot be read as a speed (GRBL's inverse-time mode).
    bool feedUnverifiable = false;
    std::optional<double> dwellMs;

    // After this command the head's position is no longer knowable from
    // what was sent: a homing cycle, a jog cancel, a move to a position
    // kept in the controller.
    bool invalidatesPosition = false;
    // Home only: the command homes a subset of axes (e.g. GRBL `$HX`/`$HY`),
    // not the whole machine frame, so its completion does not establish that
    // all axes are homed.
    bool partialHome = false;
    // The controller restarts: every modal state and the position are gone.
    bool resetsController = false;
    // Length words are in inches after this command.
    bool changesUnits = false;
    // Words the interpreter could not assign a meaning to, for the audit
    // trail. Empty when every word was understood.
    QString unrecognizedWords;
    // Malformed only: what could not be parsed.
    QString error;
};

} // namespace machine::safety
