#pragma once

#include "machine/profile/ControllerSettingsSnapshot.hpp"

#include <QHash>
#include <optional>

// Parsed GRBL `$n=v` settings (CAM-ARCHITECTURE.md §D.2) -- enough fields
// to REFINE ControllerCapabilities at connect time (detection, not
// assumption): $30/$31 (spindle speed range), $32 (laser mode), $20/$21
// (soft/hard limits), $22 (homing enable), $23 (homing direction mask),
// $100/$101 (X/Y steps/mm -- machine-discovery's laser evidence, not used
// for any motion math here), $110/$111 (max feed rate), $120/$121
// (acceleration), $130/$131 (max travel). Not a full port of GRBL's
// ~35-entry settings table (MeerK40t's hardware_settings(), §B.12) --
// phase 1 only needs the ones that change what the UI may offer or that
// the Add Machine wizard reads (§5).
struct GrblSettings {
    QHash<int, double> raw; // every $n=v reply, keyed by n, for display/debugging
    // The same replies' ORIGINAL text, keyed by n. Most `$n` are numbers, so
    // `raw` above is all phase 1's own accessors need; a handful (grblHAL's
    // WiFi SSID/password settings, e.g.) are text, where `raw` only has the
    // 0.0 `toDouble()` left behind -- the Firmware tab's text-typed rows
    // (GrblSettingsCatalog.hpp's GrblSettingType::String) read this instead.
    QHash<int, QString> rawText;

    // $10, grbl's status-report mask. Bit 1 asks for the `Bf:` field --
    // planner blocks free, serial bytes free -- which is the only honest
    // measure of what the controller has CUT as opposed to answered, and
    // the only way to see its planner run dry (GrblSession::noteStarvation()).
    // Not on by default on grbl 1.1 ($10=1 is position only), hence
    // GrblSession asking for it once the table has been read.
    std::optional<double> statusReportMask() const { return value(10); } // $10
    std::optional<double> maxSpindleSpeed() const { return value(30); } // $30
    std::optional<double> minSpindleSpeed() const { return value(31); } // $31
    std::optional<bool> laserModeEnabled() const { return boolValue(32); } // $32
    std::optional<double> stepsPerMmX() const { return value(100); } // $100
    std::optional<double> stepsPerMmY() const { return value(101); } // $101
    std::optional<bool> softLimitsEnabled() const { return boolValue(20); } // $20
    std::optional<bool> hardLimitsEnabled() const { return boolValue(21); } // $21
    std::optional<bool> homingEnabled() const { return boolValue(22); } // $22
    std::optional<double> homingDirectionMask() const { return value(23); } // $23
    std::optional<double> maxXFeedRate() const { return value(110); } // $110, mm/min
    std::optional<double> maxYFeedRate() const { return value(111); } // $111, mm/min
    std::optional<double> xAcceleration() const { return value(120); } // $120, mm/sec^2
    std::optional<double> yAcceleration() const { return value(121); } // $121, mm/sec^2
    std::optional<double> maxXTravel() const { return value(130); } // $130, mm
    std::optional<double> maxYTravel() const { return value(131); } // $131, mm

    void set(int n, double v) { raw.insert(n, v); }
    void setText(int n, const QString& v) { rawText.insert(n, v); }

    // Builds the wizard/profile-facing snapshot (feat-discovery-machine.md
    // §3) from a live handshake's readings -- every field present here is
    // Detected, never Suggested/Manual (those provenances are the wizard
    // UI's job, not the parser's). bedWidthProvenance/bedHeightProvenance
    // are left Unknown: this function only knows controller settings, not
    // whether the user has confirmed a work-area size yet.
    ControllerSettingsSnapshot toControllerSnapshot() const
    {
        ControllerSettingsSnapshot snapshot;
        const auto assign = [](auto& tracked, std::optional<double> v) {
            if (v) { tracked.value = *v; tracked.provenance = SettingProvenance::Detected; }
        };
        assign(snapshot.maxSpindleSpeed, maxSpindleSpeed());
        assign(snapshot.minSpindleSpeed, minSpindleSpeed());
        assign(snapshot.maxTravelXMm, maxXTravel());
        assign(snapshot.maxTravelYMm, maxYTravel());
        assign(snapshot.maxFeedXMmPerMin, maxXFeedRate());
        assign(snapshot.maxFeedYMmPerMin, maxYFeedRate());
        assign(snapshot.homingDirectionMask, homingDirectionMask());
        if (const auto laser = laserModeEnabled()) {
            snapshot.laserMode.value = *laser;
            snapshot.laserMode.provenance = SettingProvenance::Detected;
        }
        return snapshot;
    }

private:
    std::optional<double> value(int n) const
    {
        auto it = raw.constFind(n);
        return it == raw.constEnd() ? std::nullopt : std::make_optional(it.value());
    }
    std::optional<bool> boolValue(int n) const
    {
        const auto v = value(n);
        return v ? std::make_optional(*v != 0.0) : std::nullopt;
    }
};
