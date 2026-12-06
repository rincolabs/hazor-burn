#pragma once

#include <optional>
#include <ostream>

// Where a configuration value came from (feat-discovery-machine.md §3).
// Suggested is deliberately distinct from Detected/Manual: a value the app
// pre-filled from a loosely-related reading (e.g. $130 "max travel" used to
// suggest a bed width) is not a confirmed fact until the user -- or a real
// handshake -- says so, and must never be treated as verified.
enum class SettingProvenance { Unknown, Detected, Manual, Suggested };

// Needed for BOOST_TEST's failure-message formatting (mirrors ConnectionState
// in IDeviceSession.hpp).
inline std::ostream& operator<<(std::ostream& os, SettingProvenance provenance)
{
    switch (provenance) {
        case SettingProvenance::Unknown: return os << "Unknown";
        case SettingProvenance::Detected: return os << "Detected";
        case SettingProvenance::Manual: return os << "Manual";
        case SettingProvenance::Suggested: return os << "Suggested";
    }
    return os << "SettingProvenance(?)";
}

template <typename T>
struct TrackedValue {
    std::optional<T> value;
    SettingProvenance provenance = SettingProvenance::Unknown;

    // Safe to feed into G-code generation: either read live off the
    // controller, or explicitly typed/confirmed by the user. A Suggested
    // value (not yet confirmed) or an Unknown one is not.
    bool isUsableForGcode() const
    {
        return value.has_value()
            && (provenance == SettingProvenance::Detected || provenance == SettingProvenance::Manual);
    }

    bool isHardwareConfirmed() const
    {
        return value.has_value() && provenance == SettingProvenance::Detected;
    }
};

// Per-parameter provenance for the subset of GRBL `$n` settings the wizard
// and job validation actually reason about (feat-discovery-machine.md §3,
// §5) -- $30/$31/$32 (power/laser mode) and $130/$131 (max travel, read-only
// informational value distinct from the confirmed work-area dimensions,
// which live in MachineHardware::bed with their own provenance below).
// Persisted on MachineProfile so an offline profile still knows which of its
// numbers are real.
struct ControllerSettingsSnapshot {
    TrackedValue<double> maxSpindleSpeed; // $30
    TrackedValue<double> minSpindleSpeed; // $31
    TrackedValue<bool> laserMode;         // $32
    TrackedValue<double> maxTravelXMm;    // $130 -- informational, NOT the bed width
    TrackedValue<double> maxTravelYMm;    // $131 -- informational, NOT the bed height
    // $110/$111, mm/MIN as the controller states them. Read as a speed
    // CEILING by JobValidator, and only when MachineHardware::maxSpeedMmPerSec
    // carries nothing: no widget writes that field, so on every
    // wizard-created profile it is 0 and the speed check would otherwise be
    // skipped altogether. Kept in the controller's own unit here; the
    // mm/s conversion belongs to whoever compares it against an
    // OperationParams speed.
    TrackedValue<double> maxFeedXMmPerMin; // $110
    TrackedValue<double> maxFeedYMmPerMin; // $111
    // $23, the homing-direction invert mask (bit 0 = X, bit 1 = Y; a set bit
    // means that axis homes toward its NEGATIVE end). Read at handshake time
    // and checked by JobValidator against the frame the compiled job
    // commands -- but only in the one case the mask settles by itself: an axis
    // homing to the far end leaves the bed at negative machine coordinates,
    // and with work zero ON machine zero there is then nothing to absorb the
    // sign. A controller in negative space with a work offset placing zero at
    // a bed corner is ordinary grbl commissioning, not a fault.
    TrackedValue<double> homingDirectionMask; // $23

    // MachineHardware::bed holds the one copy of the actual work-area
    // dimensions (never duplicated here) -- these two track only whether
    // that value is still an unconfirmed Suggested prefill (from
    // maxTravelXMm/YMm) or has been explicitly confirmed/edited by the user
    // (Manual). The controller never tells Hazor the cutting area, so
    // Detected is not a reachable state for these two.
    SettingProvenance bedWidthProvenance = SettingProvenance::Unknown;
    SettingProvenance bedHeightProvenance = SettingProvenance::Unknown;
};
