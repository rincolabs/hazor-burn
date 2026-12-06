#pragma once

#include <QVariantMap>

// Per-operation job parameters (CAM-ARCHITECTURE.md §C.2). Belongs to the
// project (persisted with the Operation), never to the machine — a
// MachineProfile change must not silently corrupt or discard these
// (feat-cam-arch.md §5).

// GRBL M3 (constant power, used for cuts — gantry acceleration doesn't
// matter) vs M4 (dynamic/speed-compensated power, used for raster/engrave).
// §B.12: MeerK40t can only reach this per-operation via raw command
// injection; here it is a typed parameter a capability gates.
enum class PowerMode { Default, Constant, Dynamic };

// Mirrors MeerK40t's hitherdither-derived kernel list (§B.6). Only
// FloydSteinberg is actually implemented before phase 2; the rest are
// named now so a project file written against this enum does not need a
// migration once they land.
enum class DitherMethod {
    FloydSteinberg, Atkinson, JarvisJudiceNinke, Stucki, Burkes,
    Sierra3, Sierra2, Sierra2_4a, Bayer, BayerBlue
};

// Mirrors RasterPlotter's traversal methods (§B.5). Only the Horizontal/
// Vertical variants are planned before phase 5 (§F); Crosshatch/Diagonal/
// Spiral are named for the same forward-compatibility reason as DitherMethod.
enum class ScanMethod {
    HorizontalBidirectional, HorizontalUnidirectional,
    VerticalBidirectional, VerticalUnidirectional,
    Crosshatch, Diagonal, Spiral
};

// Which way kerf compensation moves a closed contour.
//
// `Auto` reads the contour's own geometry::ContourRole -- an outer contour
// grows, a hole shrinks -- which is the only answer that makes a finished
// part come out the drawn size. The two explicit values exist because that
// answer depends on a role being RIGHT, and a role is derived once from
// containment and then carried on the node: a compound path assembled by
// hand, or a hole that was split off before the role existed, can carry the
// wrong one. Forcing the direction is the manual override for that, not a
// second policy -- so `Auto` stays the default and nothing changes for a
// file that never sets this.
enum class KerfDirection { Auto, Outward, Inward };

// Which way a closed contour is traversed.
//
// `Auto` cuts it as drawn, which is what every job did before this existed.
// The two explicit values matter for the physics rather than the geometry:
// which side of the cut the flame and the extraction airflow lean toward
// depends on the direction of travel, so on a material that chars (leather,
// light plywood) the same contour can come out clean one way and smoked the
// other.
enum class CutDirection { Auto, Clockwise, CounterClockwise };

// The largest pass count a job may carry. `passes` is narrowed to the
// Toolpath IR's uint16 group field, and 65536 wrapped to 0 there -- a loop
// that never ran, i.e. the operation's geometry silently dropped out of the
// job. The ceiling is the Operations panel's own spin-box maximum, kept
// here so every writer (the panel, ProjectFileService reading a .hburn,
// ToolpathBuilder) clamps to the same number instead of one of them
// trusting the others.
inline constexpr int kMaxPasses = 999;

struct OperationParams {
    double speedMmPerSec = 0.0;
    // Normalized 0..1; each backend maps it to its own scale (GRBL's S
    // against $30, Ruida's per-channel percentage, galvo's frequency-coupled
    // ratio — §C.2) so changing the selected machine never corrupts this.
    double power01 = 0.0;
    // The OTHER end of the same scale: the power a MODULATED raster sample
    // of intensity 1 burns at, with `power01` the power at intensity 255 and
    // everything between interpolated (as done in industry-standard laser software
    // with Min/Max Power pairs on image layers).
    //
    // It lives here, next to power01, and is applied by the BACKEND at
    // compile time -- not baked into the dithered buffer by cam/raster. The
    // floor is a fact about the laser, the same kind of fact power01 is;
    // dither, threshold, gamma, invert and the pre-filters are facts about
    // the image and stay on the object (core/RasterProcessData.hpp). It used
    // to sit on that side as `minIntensity01`, which meant the two halves of
    // one power range were owned by two different things.
    //
    // 0 (no floor) is the default, so a binary raster -- every sample at 255
    // -- compiles to the identical S it always did.
    double minPower01 = 0.0;
    int passes = 1;
    PowerMode powerMode = PowerMode::Default;
    // Air (M8/M9 on GRBL) for this operation's segments. Per-operation and
    // not per-machine because it is a MATERIAL decision: air clears smoke and
    // suppresses flame on a cut, and on some engraves it is exactly what
    // washes out the contrast the operator wanted.
    bool airAssist = false;

    // vector
    double kerfMm = 0.0;
    KerfDirection kerfDirection = KerfDirection::Auto;
    CutDirection cutDirection = CutDirection::Auto;
    // Perforated / dashed cutting: `perforationCutMm` of burn, then
    // `perforationSkipMm` of nothing, repeated along the contour -- fold
    // lines in card, stitch holes in leather, thermal relief. Measured
    // along the path's own arc length, so a curve dashes evenly.
    //
    // Unrelated to the Score process's DASHES, which are a canvas style
    // (renderer/CamStyleResolver) and change nothing about what burns.
    bool perforationEnabled = false;
    double perforationCutMm = 0.0;
    double perforationSkipMm = 0.0;
    // How far a closed contour keeps cutting PAST its own start point, so
    // the end of the pass overlaps its beginning instead of leaving the
    // sliver of uncut material that backlash and the beam's own ramp-down
    // leave there.
    double overcutMm = 0.0;
    // Dwell before the first move of a contour and after its last.
    //
    // The laser is ALWAYS OFF (M5) during both: startPauseMs lets air assist
    // pressurize or the gantry settle before cutting begins, and endPauseMs
    // lets the gantry settle or smoke clear after a contour finishes. A lit
    // piercing dwell ("cut-through" firing) is stationary-beam firing,
    // which requires explicit opt-in and is not represented here.
    double startPauseMs = 0.0;
    double endPauseMs = 0.0;

    // raster
    double dpi = 254.0;
    DitherMethod dither = DitherMethod::FloydSteinberg;
    ScanMethod scan = ScanMethod::HorizontalBidirectional;
    double overscanMm = 0.0;
    // Fill's hatch angle, in degrees, 0 = horizontal. The Fill mode reads
    // THIS and not `scan`: a hatch is parallel lines at an arbitrary angle,
    // while ScanMethod can only say horizontal or vertical because its other
    // job is to carry the bidirectional bit a raster traversal needs. The
    // two used to share `scan`, which capped a hatch at two angles.
    double scanAngleDeg = 0.0;
    // A second hatch pass at scanAngleDeg + 90. What removes the banding a
    // single-direction fill leaves, at the cost of twice the burn time.
    bool crossHatch = false;

    // Backend-specific knobs, validated by the backend and round-tripped
    // verbatim — the typed fields above cover what every family shares;
    // this is MeerK40t's untyped settings dict (§B.2) kept for the part
    // where that was actually the right idea.
    QVariantMap extended;

    // Deliberately absent: `zStepMm` and `frequencyKHz` used to live here
    // alongside `direction`. Nothing generated, compiled or displayed any of
    // the three -- `zStepMm` was *validated* against caps.zAxis and then
    // never emitted, so a multi-pass job with a Z step ran every pass at the
    // same height while the UI implied otherwise. A parameter that is
    // persisted, round-tripped and silently ignored is worse than one that
    // does not exist: it reads as a feature. They come back together with
    // the stage that honours them (Z-stepped multi-pass needs a Z axis in
    // the compiler; PWM frequency needs a galvo/fiber backend), not before.
    //
    // `direction` is back, as `cutDirection` above, under exactly that rule:
    // cam/vector/ContourGen.cpp honours it, and cam/planning/TravelOptimize
    // knows not to undo it.
};
