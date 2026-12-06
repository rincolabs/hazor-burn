#pragma once

#include "core/ShapeTypes.hpp"

#include <QPainterPath>
#include <QPointF>

#include <vector>

// Polyline -> Bézier refitting: the inverse of flattening, and the step that
// gives a geometry engine's output back to the user as something editable.
//
// ── Why this exists ─────────────────────────────────────────────────────────
// Every area engine in this codebase (Qt's path clipper, Clipper2's offset)
// resolves POLYGONS. A curve handed to one of them is flattened first, so what
// comes back is a polyline — correct to within the flattening budget, and
// useless as an object to edit: offsetting a 10 mm circle at a 5 µm flatten
// tolerance returns a ring of ~130 vertices where the input had four cubics.
// The artwork is then heavy to draw, heavy to hit-test, and impossible to
// reshape by dragging a handle, because there are no handles left — only a
// fence of corner nodes.
//
// This module puts the curves back: Schneider's least-squares cubic fit
// (Graphics Gems, 1990) with Newton-Raphson reparameterisation, recursive
// halving of whatever will not fit, and the segmentation pass below in front
// of it. The result is a path of the same SHAPE within `toleranceMm`, with
// the node count real geometry needs -- a 130-vertex offset circle comes
// back as the four cubics it always was.
//
// ── What the fit must not do ────────────────────────────────────────────────
// Fitting is a lossy, opinionated step, and three failure modes decide the
// design:
//
//   * It must not round a CORNER. A mitred offset join, a concave vertex and
//     a bevel are real features; a least-squares fit run straight through one
//     smooths it away. Corners are therefore detected first and the contour
//     is split at them, so a corner is an endpoint of two independent fits and
//     survives exactly.
//   * It must not bend a STRAIGHT edge. The flat side of a cut part has to
//     come back as one LineTo, not as a cubic that bows 10 µm. Edges that are
//     long compared with their neighbours are the flat sides of a flattened
//     contour (an arc is sampled densely, a straight run is not), so they are
//     emitted verbatim and bound the fits either side of them.
//   * It must not invent CURVATURE where the source is polygonal. Schneider's
//     error is measured at the input vertices only, so a 20-sided polygon
//     fits a circle through its corners perfectly and bulges a quarter of a
//     millimetre between them. Every fit here is therefore also measured at
//     the EDGE MIDPOINTS (see `chordSlackMm`), which is what tells a flattened
//     arc apart from a deliberate polygon.
//
// Headless and allocation-light: QPointF and the editor's VectorPath, no
// Document, no Clipper2, no Qt Widgets.
namespace curvefit {

// The precision budget, in the INPUT's own units. Callers in this project
// work in document millimetres (pathops::ClipSpace's mm space), which is what
// the names say.
struct FitParams {
    // Max distance between the fitted curve and the polyline's own VERTICES.
    // Spent ON TOP of whatever the flattening that produced the polyline
    // already cost, so a caller budgets both: 10 µm here over pathops' 5 µm
    // flatten puts the result within 20 µm of the curve the user drew, worst
    // case and counting `chordSlackMm` below -- an order of magnitude inside
    // the kerf of any laser this application drives.
    double toleranceMm = 0.01;
    // Extra slack allowed at an edge MIDPOINT, where the polyline is by
    // construction up to one flattening sagitta INSIDE the curve it came
    // from -- so a fit that is perfect against the real curve still misses
    // the chord there, and holding it to `toleranceMm` would reject it.
    // Set this to the flatten tolerance the polyline was produced at. The
    // polygon case the midpoint test exists to catch misses by whole
    // millimetres, so the slack costs it nothing.
    double chordSlackMm = 0.005;
    // A vertex whose tangent turns by more than this is a corner, whatever
    // its neighbourhood looks like. 40 degrees clears a bevel join (half of a
    // 90 degree turn) and sits well above the step of any arc Clipper2 emits
    // under a micron-scale arc tolerance.
    double cornerAngleDeg = 40.0;
    // ...and a vertex that turns by more than `cornerRelativeFloorDeg` AND by
    // more than `cornerRelative` times its neighbours' turn is a corner too.
    // This is what keeps a SHALLOW mitre (a 25 degree join between two long
    // edges) from being read as part of the finely-stepped arc next to it.
    double cornerRelative = 3.0;
    double cornerRelativeFloorDeg = 15.0;
    // An edge at least this many times longer than both its neighbours AND
    // the contour's median edge is a straight side rather than a chord of a
    // sampled curve, and is emitted as a LineTo. A false positive here costs
    // one node and NO accuracy (the edge is already part of the input),
    // which is why the test can be this blunt.
    double straightRatio = 3.0;
    // Points closer together than this are one point, and a vertex within
    // this of its neighbours' chord carries no information. Removing both
    // first is what makes the turn angles above measurable at all.
    double mergeMm = 0.0005;
};

// Appends ONE contour, refitted, to `out`: a MoveTo, a run of LineTo/CubicTo
// commands, and a ClosePath when `closed`. `out.nodeTypes` is kept in step,
// marked Smooth exactly where the fit enforced tangent continuity and Corner
// everywhere else, so the result is as editable as hand-drawn geometry.
//
// `points` is taken as-is apart from the cleanup `FitParams::mergeMm`
// describes; a closed contour may repeat its first point at the end or not.
// Fewer than two distinct points appends nothing.
void appendFittedContour(VectorPath& out, const std::vector<QPointF>& points,
                         bool closed, const FitParams& params);

// Every subpath of a POLYLINE-ONLY path, refitted into one VectorPath.
// A subpath whose last point returns to its first is closed — the same
// convention QPainterPath::toSubpathPolygons() and pathops read.
//
// Curves in the input are not handled and must not be passed: this is the
// return trip from a flattened engine result, not a general simplifier.
VectorPath fitPolylinePath(const QPainterPath& polyline, const FitParams& params);

} // namespace curvefit
