#pragma once

#include "cam/Toolpath.hpp"
#include "machine/capabilities/ControllerCapabilities.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <QString>
#include <optional>
#include <vector>

// Pre-flight validation (CAM-ARCHITECTURE.md §C.9), run on a Toolpath +
// MachineProfile + ControllerCapabilities before a job may be compiled.
// Errors block submission; warnings are informational only. Produced as
// plain data rather than exceptions/logging so the Validation panel (and a
// test) can render/assert the list without touching a live IDeviceSession.
enum class ValidationSeverity { Warning, Error };

struct ValidationIssue {
    ValidationSeverity severity = ValidationSeverity::Error;
    QString message;
};

struct ValidationResult {
    std::vector<ValidationIssue> issues;

    bool hasErrors() const;
    bool isValid() const { return !hasErrors(); } // warnings alone never block
};

// Session facts the caller (MachineController, §C.10) already tracks.
// JobValidator stays pure data-in/data-out (mirrors IJobCompiler's purity,
// §C.8) rather than reaching into a live IDeviceSession itself.
struct ValidationContext {
    bool connected = false;
    bool firmwareValidated = false;
    bool homed = false;
    // The controller is latched in a state that refuses motion (GRBL's
    // ALARM answers error:9 to every G-code line until `$X`/`$H`). Tracked
    // by MachineController from the session's status reports, so this stays
    // a plain fact rather than a live session query.
    bool machineAlarmed = false;

    // The $30/$32 value actually usable for this run (feat-discovery-machine.md
    // §5/§11) -- MachineController resolves this once, preferring a live
    // GrblSession reading over the profile's last-verified snapshot, so
    // JobValidator stays pure data-in/data-out instead of reaching into a
    // session itself. nullopt means "no usable value exists", which is
    // itself the failure checkSpeedAndPower reports.
    std::optional<double> detectedMaxSpindleSpeed;
    std::optional<bool> laserModeEnabled;

    // $110/$111 reduced to one mm/s ceiling by MachineController. The
    // FALLBACK speed limit, consulted only when
    // MachineHardware::maxSpeedMmPerSec is unset -- which is every profile
    // the Add Machine wizard produces, since no widget writes that field.
    // nullopt means the controller reported neither, and no limit is
    // invented.
    std::optional<double> detectedMaxSpeedMmPerSec;

    // $130/$131, the controller's own maximum travel per axis in mm. Read
    // at handshake time and, until now, never compared with anything: a
    // profile claiming a 400 mm bed validated clean against a controller
    // that refuses to move past 300 mm, and the job simply stopped at the
    // soft limit (or crashed the gantry on a machine with none).
    std::optional<double> detectedMaxTravelXMm;
    std::optional<double> detectedMaxTravelYMm;

    // The offset between the frame a compiled job commands and the
    // controller's own machine coordinates (GRBL's WCO), as the live session
    // reports it. The canvas origin marker, MachineView and the emitted
    // G-code all assume that frame's zero sits AT the profile's origin
    // corner; this is the only evidence the app gets about whether it does.
    // nullopt means unknown -- never assumed to be zero.
    std::optional<geometry::PointUm> detectedWorkOffset;

    // $23, GRBL's homing-direction invert mask (bit 0 = X, bit 1 = Y; a set
    // bit means that axis homes toward its NEGATIVE end). Read together with
    // detectedWorkOffset above, which is what decides whether the mask means
    // anything -- see checkOrientationAgainstController() for how narrow the
    // one judgement it supports is, and why.
    std::optional<double> detectedHomingDirectionMask;

    // Job placement facts (feat-audid-origin.md §1-3), judged against
    // profile.user.startFrom. The user origin is application state
    // (MachineController keeps it, the controller never hears of it) and the
    // head position is whatever the session last reported -- both plain
    // facts here so the validator stays data-in/data-out.
    bool userOriginSet = false;
    // The origin was captured before the controller disconnected or reset,
    // and nothing since has re-established the frame it was measured in.
    bool userOriginStale = false;
    bool headPositionKnown = false;
};

class JobValidator {
public:
    static ValidationResult validate(const cam::Toolpath& toolpath,
                                      const MachineProfile& profile,
                                      const ControllerCapabilities& caps,
                                      const ValidationContext& context);
};
