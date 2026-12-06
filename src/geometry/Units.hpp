#pragma once

#include <cstdint>
#include <cmath>

// The single conversion authority for every length unit the laser stack
// touches (CAM-ARCHITECTURE.md §C.4, §A.3.3). Before this header, the same
// px<->mm formula was duplicated five times across MainWindow.cpp; CAM adds a
// third space (work-space micron) that must agree with the UI's mm display
// exactly, so one module now owns all of it.
namespace units {

// Work-space length unit (CAM-ARCHITECTURE.md §C.4): integer micrometres.
// Chosen over floating-point millimetres for the same reasons MeerK40t picked
// an integer native unit (ports/CAM-ARCHITECTURE.md §B.9): CAM sorts, compares
// and hashes coordinates constantly (travel optimization, containment, chain
// extraction), where float equality and sort stability are not guaranteed.
// int64 (not int32) because intermediate offset/intersection products can
// exceed a 2.1 m int32 range even though no machine in scope is that big.
using Micron = std::int64_t;

inline constexpr double kMmPerInch = 25.4;  // mirrors Document::kMmPerInch
inline constexpr Micron kMicronPerMm = 1000;

// mm <-> work-space micron.
inline Micron mmToUm(double mm)
{
    return static_cast<Micron>(std::llround(mm * static_cast<double>(kMicronPerMm)));
}

inline double umToMm(Micron um)
{
    return static_cast<double>(um) / static_cast<double>(kMicronPerMm);
}

// Document pixels (at a given resolutionDpi) <-> work-space micron. Both
// px axes share one dpi, so a point run through this pair is isotropic even
// though the canvas NDC space it started from was not (§A.3.2) — this is the
// function pair where that anisotropy actually goes away.
inline Micron pxToUm(double px, double dpi)
{
    return static_cast<Micron>(
        std::llround(px / dpi * kMmPerInch * static_cast<double>(kMicronPerMm)));
}

inline double umToPx(Micron um, double dpi)
{
    return umToMm(um) / kMmPerInch * dpi;
}

// Document pixels <-> millimetres, at a given resolutionDpi. This is the UI
// display boundary (§A.3.3: Transform panel, canvas size fields, etc.) —
// deliberately NOT routed through pxToUm/umToPx so migrating MainWindow.cpp's
// duplicated helpers here changes no displayed value, only where the formula
// lives.
inline double pxToMm(double px, double dpi)
{
    return px / dpi * kMmPerInch;
}

inline double mmToPx(double mm, double dpi)
{
    return mm / kMmPerInch * dpi;
}

} // namespace units
