#pragma once

#include "cam/planning/OverlapRemove.hpp"

#include <QSettings>

#include <cmath>

// The cut planner's user settings, as QSettings entries. Shared by the
// Settings dialog's Optimization page and MainWindow's push into
// MachineController, so the two cannot disagree about a key or a default --
// the same contract McpSettings keeps for the embedded server.
//
// APPLICATION preferences, not document ones: they describe how this machine
// shop wants jobs planned, so they outlive the file that happens to be open
// and a .hburn carried to another seat does not silently change what that seat
// burns. cam_lib reads none of this -- it takes a plain
// cam::OverlapRemovalSettings and knows nothing about where it came from.
namespace OptimizationSettings {

inline constexpr char kRemoveOverlapsKey[] = "optimization/removeOverlappingLines";
inline constexpr char kOverlapToleranceKey[] = "optimization/overlapToleranceMm";
inline constexpr char kMinOverlapKey[] = "optimization/minOverlapMm";
inline constexpr char kMinFragmentKey[] = "optimization/minFragmentMm";

// Ranges the spin boxes and the loader below both honour, so a hand-edited
// configuration file cannot feed the planner a tolerance that would weld
// every parallel line in the job into one.
inline constexpr double kMinToleranceMm = 0.001;
inline constexpr double kMaxToleranceMm = 1.0;
inline constexpr double kMinOverlapMinMm = 0.0;
inline constexpr double kMaxOverlapMinMm = 50.0;
inline constexpr double kMinFragmentMinMm = 0.0;
inline constexpr double kMaxFragmentMinMm = 10.0;

inline double readClampedDouble(const QSettings& settings, const char* key,
                                double lo, double hi, double fallback)
{
    bool ok = false;
    const double value = settings.value(key, fallback).toDouble(&ok);
    if (!ok || !std::isfinite(value)) return fallback;
    return value < lo ? lo : (value > hi ? hi : value);
}

inline cam::OverlapRemovalSettings overlapRemoval()
{
    const cam::OverlapRemovalSettings defaults;
    QSettings settings;
    cam::OverlapRemovalSettings out;
    out.enabled = settings.value(kRemoveOverlapsKey, defaults.enabled).toBool();
    out.toleranceMm = readClampedDouble(settings, kOverlapToleranceKey,
                                        kMinToleranceMm, kMaxToleranceMm, defaults.toleranceMm);
    out.minOverlapMm = readClampedDouble(settings, kMinOverlapKey,
                                         kMinOverlapMinMm, kMaxOverlapMinMm, defaults.minOverlapMm);
    out.minFragmentMm = readClampedDouble(settings, kMinFragmentKey,
                                          kMinFragmentMinMm, kMaxFragmentMinMm,
                                          defaults.minFragmentMm);
    return out;
}

} // namespace OptimizationSettings
