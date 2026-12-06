#pragma once

#include <QPointF>
#include <QSizeF>
#include <vector>

// Where a replicated object's copies GO — the arithmetic half of the Array
// helper, with no Document, no Qt Widgets and no history in it.
//
// The helper's whole job splits in two, and only this half differs between
// array TYPES: a grid is a list of translations, a radial array is a list of
// rotations about a pivot. Everything else the helper does — cloning the
// geometry, minting fresh object ids, inscribing the copies in whatever
// operations the source already belongs to, one undo step, the live preview —
// is identical for every type and is written once, in
// ImageController::arraySelectedObjects. That is the seam: a new array type is
// a new generator in this file plus a parameter panel, and nothing else.
//
// Everything here is millimetres, because that is the unit the user types and
// the unit the material is measured in. The conversion to canvas NDC happens
// exactly once, at the controller boundary, and is anisotropic (the two axes
// have different NDC-per-mm on a non-square document) — which is precisely why
// it does not happen here.
namespace objarray {

enum class Kind {
    Grid,
    Radial
};

struct GridParams {
    // FREE SPACE between neighbouring bounding boxes, not a centre-to-centre
    // pitch. Zero is meaningful and supported — parts butted edge to edge to
    // save material, which the cut planner's "Remove overlapping lines" pass
    // then burns as one shared cut instead of two. Negative is allowed too
    // (deliberately overlapping artwork) and only the fit arithmetic has to
    // stay sane about it.
    double gapMm = 5.0;
};

struct RadialParams {
    // CENTRE TO CENTRE: from the ring's centre to the part's own centre, which
    // is the number a bolt circle or a rosette is actually specified by. Not
    // free material like GridParams::gapMm — a ring has no "neighbouring edge"
    // to measure from that stays put as the count changes, and tying the radius
    // to the part's height would make "100 mm bolt circle" an arithmetic
    // exercise. Zero is legal and useful: every copy then spins about the
    // part's own centre, which is a pinwheel.
    double radiusMm = 40.0;

    // The TOTAL arc the parts are spread over, not the angle between two of
    // them, so the shape of the result does not change when the quantity does.
    // Negative sweeps anti-clockwise, which is the only direction control
    // needed. See stepOf() for why a full turn divides differently.
    double sweepDeg = 360.0;

    // Whether each copy turns to follow the ring (a rosette, petals pointing
    // outward) or stays at the source's orientation (a circle of identical
    // tags, where upright text has to stay readable).
    bool rotateParts = true;
};

struct Params {
    Kind kind = Kind::Grid;

    // The TOTAL number of parts wanted, the source included — "I need 20
    // keychains" is 20, not 20 more. Shared by every array type because every
    // array type is first of all a quantity; what differs is only where they
    // go. For a grid the shape is derived rather than asked for (the operator
    // knows the order calls for twenty and does not normally care whether that
    // is 7x3 or 5x4); for a ring the count IS the shape.
    int count = 2;

    GridParams grid;
    RadialParams radial;
};

enum class Fit {
    Ok,           // every requested copy fits in the budget
    Clamped,      // the budget ran out first; `placed` says how many fit
    NoRoom,       // not even the source's own box fits — nothing to do
    // Every requested part was placed, but the result reaches past the edge of
    // the sheet. Only a radial plan reports this, and the asymmetry with
    // Clamped is deliberate: for a grid the count is a quantity, so handing
    // back fewer parts is a useful answer, while for a ring the count IS the
    // shape and a rosette missing three of its twelve petals is not a smaller
    // rosette — it is wrong. So the ring is always generated whole and the
    // overflow is reported for the operator to judge.
    Overflows
};

// Where ONE part goes, relative to the source.
//
// A pure translation is reference-point independent, so for a grid `offsetMm`
// alone says everything and `rotationDeg` stays zero. A rotation is not, hence
// the contract: a rotation about the ring's pivot is decomposed here into a
// rotation about the part's OWN centre plus the displacement of that centre,
// which is exact (R_pivot = T(R_pivot(C) − C) ∘ R_C) and leaves the consumer
// one formula that covers both array types.
struct Placement {
    // Displacement of the cell's CENTRE, in millimetres, Y measured DOWNWARD
    // (the UI's convention, not NDC's).
    QPointF offsetMm;

    // Rotation about the cell's own centre, degrees, positive CLOCKWISE as
    // seen on the sheet.
    double rotationDeg = 0.0;
};

struct Plan {
    Kind kind = Kind::Grid;

    // One placement per part. parts[0] is always the identity: the source does
    // not move, so the array grows out of where the user already put the part
    // rather than repositioning it. Copies to create are therefore parts[1..].
    std::vector<Placement> parts;

    // Grid only; a ring has neither. Left at zero for a radial plan rather
    // than filled with a meaningless 1x1.
    int columns = 0;
    int rows = 0;

    // Radial only: the angle between neighbours, and where the ring's centre
    // sits relative to the cell's centre (millimetres, Y downward). The pivot
    // is carried out of the generator because the preview draws it — the radius
    // is otherwise a number with nothing on screen to check it against.
    double stepDeg = 0.0;
    QPointF pivotMm;

    int requested = 0;
    int placed = 0;
    QSizeF totalMm;      // bounding box of the whole array
    Fit fit = Fit::Ok;

    // Nothing to create. A count of 1 is not an error — it is an array of one,
    // which is the document as it already stands.
    bool isEmpty() const { return parts.size() <= 1; }
    int copies() const {
        return parts.size() > 1 ? static_cast<int>(parts.size()) - 1 : 0;
    }
};

// `cellMm` is the bounding box of the ENTIRE selection (artwork plus its cut
// outline plus whatever else is selected, as one unit), so the relative layout
// inside a part is preserved by construction.
//
// `sheetMm` is the whole material and `cellTopLeftMm` is where the selection
// sits on it. Both are needed rather than one pre-computed budget because the
// two generators measure room differently: a grid only ever grows right and
// down, so it cares about the distance to the FAR edges, while a ring grows in
// every direction at once and has to be checked against all four.
Plan buildPlan(const Params& params, QSizeF cellMm, QSizeF sheetMm,
               QPointF cellTopLeftMm);

} // namespace objarray
