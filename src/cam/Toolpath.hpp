#pragma once

#include "geometry/PointUm.hpp"
#include "geometry/RectUm.hpp"
#include "operations/Operation.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <variant>
#include <vector>

// The machine-independent intermediate representation (CAM-ARCHITECTURE.md
// §C.7) — CutCode (§B.2) with types instead of dicts and std::variant
// instead of duck typing. Produced by cam stages 1–4 (resolve, normalize,
// generate, sequence); consumed by a per-family IJobCompiler (stage 5,
// phase 1's GrblCompiler). Caching key is (camGeneration, machineId): a
// Toolpath built for one machine is not unconditionally valid for another,
// because flatten tolerance is a backend property (§C.6).
namespace cam {

using Point = geometry::PointUm;

// Index into Toolpath::settings — segments share OperationParams by
// reference, not by value (mirrors CutCode's shared-settings model, §B.2),
// so a compiler can emit power/speed only when the index actually changes
// (GRBL's modal dirty-flag logic, §B.12).
struct SettingsIndex { std::uint32_t value = 0; };

struct LineSeg { Point a, b; };
struct ArcSeg { Point a, b, mid; };    // 3-point circular arc (§B.8) — unused until a shape source has arcs (§A.3.2)
struct QuadSeg { Point a, c, b; };     // unused until a backend gains native quadratic support (none does yet, §C.6)
struct CubicSeg { Point a, c1, c2, b; }; // unused for the same reason
struct TravelSeg { Point a, b; };      // explicit, not inferred from a gap (§B.2) — correct time estimation, a drawable travel overlay

// NOT expanded into (x,y,on) triples here (§C.6): a 300x300mm bed at
// 508dpi is ~290MB expanded. The stream is pulled lazily during
// compile/execute instead. Unused before phase 2 (raster/dither).
struct DitheredRaster;
struct RasterSeg {
    std::shared_ptr<const DitheredRaster> source;
    Point origin;
    units::Micron stepX = 0, stepY = 0;
    // Encodes BOTH axis and directionality (§F phase 2) -- a bare
    // `bidirectional` bool would need a second field for the axis anyway,
    // and OperationParams::ScanMethod already carries both. Crosshatch/
    // Diagonal/Spiral are named there for phase 5 but never produced here.
    ScanMethod method = ScanMethod::HorizontalBidirectional;
    units::Micron overscan = 0;
    // The source carries INTERMEDIATE intensities, i.e. a compiler modulates
    // S per sample (Grayscale/Newsprint). False for every binary mode, which
    // is why nothing downstream of a dithered raster had to change. Stated by
    // the stage that knows the mode rather than re-derived by scanning the
    // buffer, so JobValidator can answer in O(1).
    bool modulated = false;
    // Laser-spot overlap compensation (MachineHardware::source.spotDiameterUm,
    // §B.5's RasterPlotter.overlap) -- nothing threads a MachineProfile
    // through ToolpathBuilder yet (buildToolpath() takes only a
    // JobSnapshot), so this stays 0 (no compensation) until that wiring
    // exists. Documented gap, not an oversight.
    units::Micron spotDiameter = 0;
};

struct DwellSeg { Point at; double milliseconds = 0.0; };

struct ControlOp {
    enum Kind { Home, PhysicalHome, Goto, Wait, SetOutput, WaitInput, Beep };
    Kind kind = Home;
    Point at;
    // Kind-dependent scalar. For Wait it is MILLISECONDS — the same unit as
    // DwellSeg::milliseconds, stated here because the two used to reach the
    // same "G4 P" line with only one of them converting, i.e. one of the two
    // was wrong by a factor of 1000.
    double value = 0.0;
    int mask = 0;
};

using Segment = std::variant<LineSeg, ArcSeg, QuadSeg, CubicSeg,
                             TravelSeg, RasterSeg, DwellSeg, ControlOp>;

struct SegmentRecord {
    Segment geom;
    SettingsIndex settings;
    bool reversed = false;        // O(1) reversal for travel optimization (§B.2) — phase 2
    std::uint16_t passIndex = 0;
    std::uint32_t groupIndex = 0; // into Toolpath::groups
};

// A closed contour / a hatch cluster — the inner-first DAG's node (§B.3,
// phase 2). contains/inside stay empty until inner-first lands; every
// group is its own entry regardless.
struct ToolpathGroup {
    bool closed = false;
    std::uint16_t passes = 1;
    std::uint16_t burnsDone = 0;
    std::vector<std::uint32_t> contains;
    std::vector<std::uint32_t> inside;
    bool keepTogether = false; // MeerK40t's .skip (§B.3) — phase 2 (hatch)
    // This group's segments must execute in the order the generator emitted
    // them, front to back. TravelOptimize is otherwise free to enter a block
    // from whichever end is nearer and walk it backwards (§B.2's O(1)
    // reversal), which is pure gain for a plain contour and WRONG for two
    // things the generator may have decided deliberately:
    //
    //   - a forced OperationParams::cutDirection, which a reversal undoes;
    //   - asymmetric start/end pauses, whose dwells would swap ends.
    //
    // One flag rather than two, because the question a sequencer asks is the
    // same in both cases: may I turn this block around?
    bool fixedOrder = false;
    OperationId sourceOperation = kInvalidOperationId;
};

struct JobEstimate {
    double travelDistanceUm = 0.0;
    double cutDistanceUm = 0.0;
    double estimatedSeconds = 0.0;
};

// What the shared-edge pass (planning/OverlapRemove.hpp) actually did. Here
// rather than returned, for the same reason JobEstimate is: the pass runs
// deep inside machine::planJob() and the only thing that comes back out is a
// Toolpath, so a caller that wants to TELL the user ("12 mm of shared edge
// will be burned once") has no other channel. Zero on a Toolpath the pass
// never ran on, which is indistinguishable from "it ran and found nothing"
// -- and has to be, because both mean the job burns every line once.
struct OverlapRemovalReport {
    std::uint32_t segmentsRemoved = 0; // dropped whole: every millimetre was already burned
    std::uint32_t segmentsTrimmed = 0; // kept, shorter: only part of it was
    double removedLengthUm = 0.0;      // cutting length that is no longer burned twice
};

struct Toolpath {
    std::vector<SegmentRecord> segments;
    std::vector<ToolpathGroup> groups;
    std::vector<OperationParams> settings; // shared by index, §B.2
    geometry::RectUm bounds;               // whole-job bounds — Ruida needs this before it can emit a header (§B.13); phase 3
    std::array<Point, 4> outline{};        // framing (§B.1)
    JobEstimate estimate;
    OverlapRemovalReport overlapRemoval;
    // Stage-1 diagnostic carried through the IR, not geometry: the
    // ObjectIds an operation referenced that produced nothing at all (an
    // empty group, an operation type that does not match the object kind, a
    // deleted object still referenced). Inert for every IJobCompiler;
    // JobValidator turns it into the warning that used to be silence —
    // without a channel like this, "half the artwork is missing" is
    // indistinguishable from "the user assigned less than I thought".
    std::vector<ObjectId> unresolvedObjects;

    // Operations whose MODE this stage cannot generate at all (today:
    // OperationMode::Dots). Distinct from unresolvedObjects, which is about
    // objects that carried no usable geometry — here the geometry is fine
    // and the requested treatment of it does not exist. A dedicated channel
    // because the alternative, falling through to the contour branch, cut
    // the outline of something the user asked to be dotted and said nothing;
    // JobValidator turns this into an Error, so the job stops instead of
    // burning the wrong thing.
    std::vector<OperationId> unsupportedOperations;

    // Text objects cut with a SUBSTITUTED font: the family the document asks
    // for is not installed on this machine, so the glyph outlines in
    // `segments` are not the ones the file was authored with. A third
    // diagnostic channel rather than a reuse of unresolvedObjects, because
    // the geometry here is neither missing nor unsupported -- it is simply
    // not the geometry the user drew, which only they can judge.
    std::vector<ObjectId> substitutedFontObjects;

    // Objects assigned to enabled operations that sat outside the canvas/work
    // area and were excluded at stage 1 so no CAM geometry was generated for
    // them. Carried through so Preview, Burn and JobValidator can alert the
    // user without re-walking the Document.
    std::vector<ObjectId> outOfWorkAreaObjects;
};

} // namespace cam
