#pragma once

#include "core/ShapeTypes.hpp"

#include <QPainterPath>
#include <QRectF>
#include <QSizeF>
#include <QTransform>

#include <vector>

// Compound-path and boolean-area operations on the editor's VectorPath model
// (Combine / Break Apart / Union / Difference / Intersection / Exclusion /
// Division / Cut Path). Pure geometry: no Document, no LayerTreeNode, no undo
// — callers in ImageController own all of that and hand these functions the
// operand geometry already paired with the transform that places it.
//
// ── Why there are two classes of operation here ─────────────────────────────
// The compound operations (combine, breakApart, and the transform helpers)
// are EXACT. They only ever concatenate, split or affinely map commands, and a
// Bézier is affine-invariant, so cubics and quads survive bit-for-bit.
//
// The boolean-area operations are NOT exact, and cannot be: Qt's path clipper
// (QPainterPath::united and friends) resolves areas on polygons, so any curve
// crossing a boolean becomes a polyline. That is a real precision budget for a
// laser cutter, so this module refuses to leave it implicit:
//
//   * Flattening happens HERE, under De Casteljau subdivision bounded by
//     Tolerance::flattenMm — document millimetres, never screen pixels, and
//     never dependent on zoom.
//   * Operands are mapped into document-millimetre space before clipping, so
//     that budget is the one the clipper actually sees. Clipping in canvas NDC
//     instead would hand Qt its built-in 0.5-unit flattening threshold on
//     coordinates that only span -1..1 — a quarter of the document per
//     segment, which is why this module never clips in NDC.
//   * Because every curve is already a polyline by the time Qt sees it, Qt's
//     own threshold never applies and the only approximation in the result is
//     the one flattenMm names.
//   * offsetShapes() is the one operation here that is NOT backed by Qt's
//     clipper, because Qt has no path offset at all. It runs on Clipper2 (the
//     same library geometry/Offset.hpp uses for kerf) inside the same
//     millimetre work space and under the same flattenMm budget, which is
//     also what bounds the polyline a ROUND join comes back as.
//   * Results are then REFITTED back up (shape/CurveFit.hpp,
//     Tolerance::fitMm): collinear runs merge into single straight segments,
//     so a union of two rectangles comes back with clean edges, and
//     everything that was curved comes back as cubics. That second half is
//     not a nicety — merging collinear points cannot recover a curve, since
//     no three vertices of a flattened arc are collinear, so without it a
//     circle through any operation here returns as a fence of hundreds of
//     corner nodes: heavy to draw, heavy to hit-test, and with no handle
//     left to drag. The refit is the one step that is lossy on PURPOSE, and
//     curvefit's own header is where its three guards (corners, straight
//     sides, no invented curvature) are set out.
//   * The refit is where the vertices an area engine CHOSE can move. A
//     boolean's crossing points are preserved as corners whenever the two
//     edges actually meet at an angle, which is the normal case; two curves
//     grazing each other within the corner threshold can see their crossing
//     slide by up to fitMm. Nothing here ever moves further than the
//     tolerances above allow, and both are set an order of magnitude inside
//     a laser's kerf.
//
// The result of a boolean is therefore a real, editable, closed VectorPath in
// the document's vector model — never a raster mask or a render-time effect.
namespace pathops {

// Precision budget for anything that has to leave Bézier space. Both are
// document millimetres: the whole point is that the numbers mean something in
// the material being cut, independent of zoom or render resolution.
struct Tolerance {
    // Max deviation of a flattened polyline from the curve it replaces.
    // 5 µm is well inside the kerf and positioning accuracy of a hobby/
    // prosumer laser, so a boolean never becomes the limiting error.
    double flattenMm = 0.005;
    // Points closer than this are the same point, and a vertex whose
    // perpendicular offset from its neighbours' chord is under this is
    // collinear. An order of magnitude under flattenMm so simplification can
    // never undo more than the flattening already allowed.
    double mergeMm = 0.0005;
    // Max deviation of a refitted Bézier from the polyline it replaces —
    // every operation here that leaves Bézier space comes back through it.
    // Spent ON TOP of flattenMm: 10 µm from the polyline's vertices, and
    // with curvefit's chord slack at most 20 µm from the curve the user
    // actually drew. Still an order of magnitude inside the kerf of any
    // laser this drives, and the price of handing back four handles instead
    // of a hundred and thirty corner nodes. Zero switches refitting off and
    // returns the polyline the engine emitted.
    double fitMm = 0.010;
};

// The document frame boolean work happens in. Canvas NDC spans -1..1 over the
// whole document in BOTH axes, so the two directions carry different
// millimetres per unit on a non-square document; this owns that conversion in
// one place.
class ClipSpace {
public:
    // `documentSizePx` + `resolutionDpi` are Document::size / resolutionDpi.
    ClipSpace(QSize documentSizePx, double resolutionDpi);

    // Canvas NDC -> document millimetres (Y flips: NDC is Y-up here, document
    // space is Y-down).
    const QTransform& ndcToMm() const { return m_ndcToMm; }
    const QTransform& mmToNdc() const { return m_mmToNdc; }
    QSizeF documentSizeMm() const { return m_sizeMm; }
    bool isValid() const { return m_valid; }

private:
    QTransform m_ndcToMm;
    QTransform m_mmToNdc;
    QSizeF m_sizeMm;
    bool m_valid = false;
};

// One operand of an operation: its geometry, plus the FULL transform placing
// that geometry in canvas NDC — `shapeData.transform.localToCanvas *
// node->accumulatedTransform()` in Qt's left-applied-first convention. Taking
// the composed transform rather than a node pointer is what lets operands from
// different groups (or different nesting depths) meet in one space, which §8
// of the spec requires and which is otherwise the classic source of
// boolean-between-groups bugs.
struct Operand {
    VectorPath path;
    QTransform localToNdc;
};

enum class BooleanOp {
    Union,          // areas merged, internal borders removed
    Difference,     // every other operand subtracted from the first
    Intersection,   // only the area common to all operands
    Exclusion       // XOR: in exactly one operand (odd winding)
};

// ── Subpath structure ───────────────────────────────────────────────────────
// VectorPath holds many subpaths in one flat command list (a MoveTo that is
// not the first command starts a new one), but carries a single `closed` flag
// for the whole path. The authoritative per-subpath answer is whether that
// subpath's run ends in a ClosePath command, which is what these report.
struct Subpath {
    int begin = 0;   // index of the MoveTo
    int end = 0;     // one past the last command of this subpath
    bool closed = false;
};
std::vector<Subpath> subpaths(const VectorPath& path);
// True when at least one subpath is closed — the question "should this path be
// filled, and does it bound an area" actually asks.
bool hasClosedSubpath(const VectorPath& path);
// True when every subpath is closed and there is at least one.
bool allSubpathsClosed(const VectorPath& path);
// Re-derives VectorPath::closed from the commands, so the aggregate flag can
// never contradict the geometry after an edit.
void refreshClosedFlag(VectorPath& path);

// ── Exact conversions ───────────────────────────────────────────────────────
// Affine map of every command's points. Exact for lines and for Bézier control
// points alike.
VectorPath transformed(const VectorPath& path, const QTransform& xf);
// VectorPath -> QPainterPath, curves intact.
QPainterPath toPainterPath(const VectorPath& path);
// QPainterPath -> VectorPath, curves intact; a subpath whose last point
// returns to its first becomes a ClosePath. `tol.mergeMm` removes
// zero-length noise and merges collinear runs (pass a zero tolerance to keep
// the input verbatim).
VectorPath fromPainterPath(const QPainterPath& painter, const Tolerance& tol);

// Maps `path` by `xf` and emits it as a POLYLINE-ONLY QPainterPath whose
// deviation from the true geometry is at most `tol` in the TARGET space's
// units (adaptive De Casteljau bisection). Mapping before flattening is what
// makes the tolerance mean the target space's units: a tolerance applied in
// local shape space would be scaled by whatever the transform does.
//
// Public because it is the precision contract of this whole module — the
// boolean ops run every operand through it, and it is the one place where
// curve fidelity is traded for polygons, so it has to be measurable on its
// own.
QPainterPath flattenToPainterPath(const VectorPath& path, const QTransform& xf,
                                  double tol);

// Drops zero-length segments and merges runs of collinear line segments.
// Curves are never touched.
VectorPath simplified(const VectorPath& path, double mergeTol);

// ── Compound-path operations (exact) ────────────────────────────────────────
// Concatenates the operands' subpaths into one path in canvas-NDC coordinates
// — explicitly NOT a union: overlapping areas stay as separate subpaths and
// `fillRule` decides what reads as a hole. Open subpaths stay open.
VectorPath combine(const std::vector<Operand>& operands, Qt::FillRule fillRule);

// Splits a compound path into one VectorPath per subpath, coordinates
// untouched so each piece stays exactly where it was.
std::vector<VectorPath> breakApart(const VectorPath& path);

// ── Boolean-area operations (flattened — see the file header) ───────────────
// All of these take operands in canvas NDC and return geometry in canvas NDC;
// the millimetre round-trip is internal. The first operand is the subject for
// the order-sensitive ops. Returns false (and leaves `out` alone) when the
// result would be empty or an operand carries no closed area.
//
// The result is refitted, so a union of two circles comes back as cubics
// with smooth nodes and a union of two rectangles as eight corners.
bool boolean(BooleanOp op,
             const std::vector<Operand>& operands,
             const ClipSpace& space,
             const Tolerance& tol,
             VectorPath& out);

// Division: `knife`'s outline cuts `subject`'s filled area into the
// independent regions it falls into — the pieces inside the knife and the
// pieces outside it, each a separate closed path.
std::vector<VectorPath> divide(const Operand& subject,
                               const std::vector<Operand>& knives,
                               const ClipSpace& space,
                               const Tolerance& tol);

// Cut Path: splits `subject`'s CONTOURS wherever `knives` cross them, keeping
// the result as paths (open where the cut opened them) rather than as filled
// regions. Division's counterpart for stroked/engraved geometry. A cut piece
// is refitted like any other result, and its two cut ENDS are exact: an open
// contour's endpoints are where a fit starts and stops, never something it
// runs through.
std::vector<VectorPath> cutPath(const Operand& subject,
                                const std::vector<Operand>& knives,
                                const ClipSpace& space,
                                const Tolerance& tol);

// ── Offset (Clipper2-backed — see the file header) ──────────────────────────
// A contour parallel to the selection's silhouette, at a fixed distance from
// it. This is the "grow the artwork into a cuttable body" operation — the
// outline of a keychain around a name, a border around a logo — and it is
// deliberately NOT geometry/Offset.hpp's kerf compensation:
//
//   * kerf hands Clipper2 each closed subpath as a GROUP OF ITS OWN, so
//     offsets that overlap never merge and an outline and its hole both move
//     the same way (which is why kerf needs ContourRole to say which is
//     which);
//   * this one resolves the WHOLE selection into a single oriented region
//     first, so overlapping offsets WELD into one contour (the letters of a
//     name becoming one body) and a hole automatically moves opposite to the
//     outline that encloses it.
//
// Both are correct for their own job; neither can do the other's.

enum class OffsetSide {
    Outward,   // grow the region
    Inward,    // shrink it
    Both       // one result set each way, e.g. a body plus an inner score line
};

// How two offset edges meet at a corner. Round is the default because it is
// what a cut part wants: a sharp external corner on a 3 mm plywood keychain
// is the first thing to chip.
enum class OffsetJoin {
    Round,     // arc of radius = distance, approximated to Tolerance::flattenMm
    Miter,     // extended to the true corner, up to miterLimit
    Bevel      // corner cut off with a single straight segment
};

struct OffsetParams {
    // Distance the edge travels, in document millimetres. Must be > 0; the
    // DIRECTION is `side`, never the sign of this.
    double distanceMm = 2.0;
    OffsetSide side = OffsetSide::Outward;
    OffsetJoin join = OffsetJoin::Round;
    // Cap on how far a Miter join may extend, as a multiple of distanceMm —
    // Clipper2's own default of 2 keeps an acute corner from shooting off to
    // infinity. Only read when `join` is Miter.
    double miterLimit = 2.0;
    // An OPEN subpath has no inside, so there is no region to grow. With this
    // set it is instead OUTLINED: the stroke becomes a closed ribbon of width
    // 2 * distanceMm with round ends, welded into the rest of the result —
    // which is what turns a signature or a single drawn stroke into a part.
    // With it clear an open subpath contributes nothing, the same answer kerf
    // gives.
    bool outlineOpenPaths = true;
};

struct OffsetResult {
    // Canvas NDC, ONE path per disjoint region (outer contour plus the holes
    // it encloses, even-odd) — two shapes far apart give two results, two
    // whose offsets touch give one. Refitted to lines and cubics (see the
    // file header), so the offset of a circle is a handful of smooth nodes
    // and the flat side of a part is a single LineTo.
    std::vector<VectorPath> outward;
    std::vector<VectorPath> inward;

    bool isEmpty() const { return outward.empty() && inward.empty(); }
};

// Operands in canvas NDC, results in canvas NDC; the millimetre round-trip is
// internal, exactly as in boolean(). Order does not matter here — unlike the
// booleans there is no subject.
//
// An empty result is a legitimate answer, not an error: an Inward offset wider
// than half the narrowest part of the shape consumes it entirely.
OffsetResult offsetShapes(const std::vector<Operand>& operands,
                          const ClipSpace& space,
                          const Tolerance& tol,
                          const OffsetParams& params);

// ── Primitive -> path ───────────────────────────────────────────────────────
// Freezes a parametric primitive (rectangle/ellipse/polygon/star/arrow/rounded
// rect/SVG preset) into a plain editable path: appearance, position and
// transform are untouched because the VectorPath already IS the primitive's
// geometry — all this drops is the metadata that makes the shape regenerate
// itself. Returns false when `data` is already a plain path.
bool convertToPath(ShapeData& data);
// Whether Convert to Path would do anything.
bool isConvertibleToPath(const ShapeData& data);

} // namespace pathops
