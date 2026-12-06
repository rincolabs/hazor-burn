#pragma once

#include <optional>

struct MachineProfile;
struct ControllerSettingsSnapshot;

namespace machine::safety {

struct AxisRange {
    double min = 0.0;
    double max = 0.0;
};

// THE LIMITS A COMMAND IS JUDGED AGAINST (docs/SAFETY-LAYER.md §4): plain
// data, in the controller's COMMANDED frame (device axes, millimetres,
// zero at the controller's work origin -- the frame the compiled G-code,
// a jog and a framing loop are all written in).
//
// Every field is optional and an absent one disables the checks that need
// it, rather than standing in for a guess: a controller that never said
// what its maximum power is gets no power check, not a check against 1000
// (the same "never guess a device number" rule JobValidator follows).
struct SafetyEnvelope {
    // The physical bed per device axis -- NOT the margin-inset usable area.
    // The margin is a job-placement preference JobValidator enforces; the
    // head may legitimately be driven into it (Go to origin lands on the
    // home corner, which is inside it). Clamped to the controller's own
    // reported travel ($130/$131) where that is smaller.
    std::optional<AxisRange> x;
    std::optional<AxisRange> y;
    // No MachineProfile field describes a third axis yet; left unset by
    // makeSafetyEnvelope(), so Z moves are allowed until something does.
    std::optional<AxisRange> z;
    std::optional<double> maxFeedMmPerMin;
    // The controller's power scale ($30): the largest level a command may
    // name. Above it the controller clamps silently, which means the
    // application's idea of "25%" and the machine's have already diverged.
    std::optional<double> maxPower;
    // Whether the controller itself switches the beam off for a rapid
    // ($32). Unknown is treated as "no" -- the conservative reading.
    std::optional<bool> laserModeEnabled;
};

// THE KNOBS (docs/SAFETY-LAYER.md §5). Defaults are the strict ones: a
// professional product lets an expert loosen an interlock, never ships it
// loose. Nothing in the UI writes these yet; IDeviceSession::setSafetyPolicy()
// is where a future preferences page plugs in.
struct SafetyPolicy {
    // Enforce blocks; WarnOnly reports every finding but sends anyway (for
    // commissioning a machine whose profile is still being trusted); Off
    // disables judging entirely while still tracking state.
    enum class Mode { Enforce, WarnOnly, Off };
    Mode mode = Mode::Enforce;
    // The longest the beam may be held on in place by a single bounded
    // pulse (a test fire). Longer dwells with the beam armed are refused.
    int maxBeamDwellMs = 5000;
    // Let a command switch the beam on with no motion and no bounded dwell
    // (as in the continuous Fire feature common in popular laser software). Off: the beam only ever comes
    // on with a move or a pulse.
    bool allowBeamWithoutMotion = false;
    // `$n=v` and the like. On by default: the Firmware tab writes them.
    bool allowConfigurationWrites = true;
    // Moves whose destination is not on the wire (GRBL's G28/G30).
    bool allowUnverifiableMotion = false;
    // Commands the interpreter has no meaning for. On by default: a
    // grblHAL board answers dozens of `$` queries plain grbl never had,
    // none of which can move the gantry.
    bool allowUnrecognized = true;
    // Slack on every bounds comparison. 1 um, the same as JobValidator's: a
    // target formatted to four decimals must not fail its own bed edge.
    double positionToleranceMm = 0.001;
};

// Builds the envelope for a machine from its profile and the settings the
// session has read off the controller, preferring a live reading over the
// profile's last-verified one exactly as MachineController does for
// validation -- so the guard and the validator judge against one set of
// numbers.
SafetyEnvelope makeSafetyEnvelope(const MachineProfile& profile,
                                  const ControllerSettingsSnapshot& live);

} // namespace machine::safety
