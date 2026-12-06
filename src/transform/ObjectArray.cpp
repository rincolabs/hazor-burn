#include "ObjectArray.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

namespace objarray {

namespace {

// Millimetres of slack on the sheet comparisons. An exactly-flush part is not
// an overflow, and the coordinates arriving here have been through an NDC round
// trip, so the last few bits are noise rather than material.
constexpr double kSheetEpsMm = 1e-6;

// How far apart two neighbouring cells sit, centre to centre, along one axis.
// This is where the "gap is free space, not pitch" decision actually lives:
// everything downstream reads a pitch.
double pitchOf(double cellMm, double gapMm)
{
    return cellMm + gapMm;
}

// How many cells of `pitch` fit in `budget` when the FIRST one is already
// placed: n cells span n*pitch - gap, so the condition n*pitch - gap <= budget
// gives n <= (budget + gap) / pitch.
//
// A non-positive pitch means the copies do not advance toward the far edge of
// the budget (zero stacks on the source; negative advances backward), so the
// budget along that direction never runs out and the request itself is the only
// limit. Clamping to `requested` here also keeps a near-zero positive pitch
// from overflowing `int` on the division or in `columns * rowsMax`.
int cellsThatFit(double budgetMm, double cellMm, double gapMm, int requested)
{
    const int cap = std::max(1, requested);
    const double pitch = pitchOf(cellMm, gapMm);
    if (pitch <= 0.0)
        return cap;

    const double raw = (budgetMm + gapMm) / pitch;
    if (raw >= static_cast<double>(cap))
        return cap;

    // Tiny epsilon so an exact fit (e.g. 5 × 10.2 − 0.2 = 50.8 mm) is not
    // floored short by one due to IEEE-754 representation error.
    const int n = static_cast<int>(std::floor(raw + 1e-9));
    // At least one: the source is already there. A part hanging off the edge of
    // the document would otherwise report room for zero cells and make the
    // whole plan NoRoom, when what the user asked for was copies of a part
    // that is merely badly placed — a judgement for them, not for the helper.
    return std::clamp(n, 1, cap);
}

Plan buildGrid(const GridParams& params, int count, QSizeF cellMm,
               QSizeF sheetMm, QPointF cellTopLeftMm)
{
    Plan plan;
    plan.kind = Kind::Grid;
    plan.requested = std::max(1, count);

    if (!std::isfinite(cellMm.width()) || !std::isfinite(cellMm.height())
        || cellMm.width() <= 0.0 || cellMm.height() <= 0.0) {
        plan.fit = Fit::NoRoom;
        return plan;
    }

    // The room available to the array: from the selection's top-left corner to
    // the far edge of the sheet. Measured from the part rather than from the
    // sheet's corner because the source stays put — the honest answer to "how
    // many fit" is "how many fit from here".
    const double budgetW = (std::isfinite(sheetMm.width()) && std::isfinite(cellTopLeftMm.x()))
        ? std::max(0.0, sheetMm.width() - cellTopLeftMm.x()) : 0.0;
    const double budgetH = (std::isfinite(sheetMm.height()) && std::isfinite(cellTopLeftMm.y()))
        ? std::max(0.0, sheetMm.height() - cellTopLeftMm.y()) : 0.0;
    const QSizeF budgetMm(budgetW, budgetH);

    const double gap = std::isfinite(params.gapMm) ? params.gapMm : 0.0;
    const int colsMax = cellsThatFit(budgetMm.width(), cellMm.width(), gap, plan.requested);
    const int rowsMax = cellsThatFit(budgetMm.height(), cellMm.height(), gap, plan.requested);

    // Fill the ROW first, up to what the material actually allows. A balanced
    // near-square block would waste the width the operator can see is free,
    // and "why did it stop at 5 across when 7 clearly fit" is the question
    // that would follow. The last row is allowed to come out partial, which is
    // what a real sheet layout looks like.
    plan.columns = std::clamp(plan.requested, 1, colsMax);
    const std::int64_t capacity =
        static_cast<std::int64_t>(plan.columns) * static_cast<std::int64_t>(rowsMax);
    plan.placed = static_cast<int>(
        std::min<std::int64_t>(plan.requested, capacity));
    plan.rows = (plan.placed + plan.columns - 1) / plan.columns;
    plan.fit = plan.placed < plan.requested ? Fit::Clamped : Fit::Ok;

    const double pitchX = pitchOf(cellMm.width(), gap);
    const double pitchY = pitchOf(cellMm.height(), gap);

    plan.parts.reserve(static_cast<std::size_t>(plan.placed));
    for (int i = 0; i < plan.placed; ++i) {
        const int column = i % plan.columns;
        const int row = i / plan.columns;
        Placement part;
        part.offsetMm = QPointF(column * pitchX, row * pitchY);
        plan.parts.push_back(part);
    }

    // The first row is always full, so the array's width is the full column
    // span even when the last row is not. Expressed via |pitch| so a negative
    // pitch (gap deeper than the cell) reports the true union span rather than
    // a negative dimension.
    plan.totalMm = QSizeF(cellMm.width() + (plan.columns - 1) * std::abs(pitchX),
                          cellMm.height() + (plan.rows - 1) * std::abs(pitchY));
    return plan;
}

// The angle between neighbouring parts.
//
// A FULL turn is the one case where the first and last slot coincide, so the
// arc is divided by the count and nothing is stacked on the source: 8 parts
// over 360° is every 45°, which is what anyone asking for a ring of eight
// means. A partial arc instead puts a part on BOTH ends — 8 parts over 180° is
// every 25.7°, from 0° to 180° inclusive — because the two ends of a fan are
// exactly the positions the operator aligned the sweep to.
double stepOf(double sweepDeg, int count)
{
    if (count <= 1)
        return 0.0;
    const bool wraps = std::abs(sweepDeg) >= 360.0 - 1e-9;
    return sweepDeg / (wraps ? count : count - 1);
}

Plan buildRadial(const RadialParams& params, int count, QSizeF cellMm,
                 QSizeF sheetMm, QPointF cellTopLeftMm)
{
    Plan plan;
    plan.kind = Kind::Radial;
    plan.requested = std::max(1, count);

    if (!std::isfinite(cellMm.width()) || !std::isfinite(cellMm.height())
        || cellMm.width() <= 0.0 || cellMm.height() <= 0.0) {
        plan.fit = Fit::NoRoom;
        return plan;
    }

    // Every requested part is placed, always — see Fit::Overflows for why a
    // ring is never thinned out to fit.
    plan.placed = plan.requested;

    const double radius = std::isfinite(params.radiusMm)
        ? std::max(0.0, params.radiusMm) : 0.0;
    // Directly BELOW the part (Y is downward here), which puts the source at
    // the top of the ring and grows the array down the sheet — the same
    // direction the grid grows, so one mental model covers both.
    plan.pivotMm = QPointF(0.0, radius);
    const double sweep = std::isfinite(params.sweepDeg)
        ? std::clamp(params.sweepDeg, -360.0, 360.0) : 0.0;
    plan.stepDeg = stepOf(sweep, plan.placed);

    const double halfW = cellMm.width() * 0.5;
    const double halfH = cellMm.height() * 0.5;
    double minX = std::numeric_limits<double>::max();
    double minY = std::numeric_limits<double>::max();
    double maxX = std::numeric_limits<double>::lowest();
    double maxY = std::numeric_limits<double>::lowest();

    plan.parts.reserve(static_cast<std::size_t>(plan.placed));
    for (int i = 0; i < plan.placed; ++i) {
        const double deg = i * plan.stepDeg;
        const double rad = deg * std::numbers::pi / 180.0;
        const double sinA = std::sin(rad);
        const double cosA = std::cos(rad);

        Placement part;
        // Rotating the centre about a pivot `radius` below it: the vector
        // (0, -radius) from pivot to centre turns into (radius·sin, -radius·cos)
        // in this Y-down frame, and the offset is the difference.
        part.offsetMm = QPointF(radius * sinA, radius * (1.0 - cosA));
        part.rotationDeg = params.rotateParts ? deg : 0.0;
        plan.parts.push_back(part);

        // A rotated w×h box stands in an axis-aligned one of
        // w|cos|+h|sin| by w|sin|+h|cos|; an unrotated copy keeps its own.
        const double extentX = params.rotateParts
            ? halfW * std::abs(cosA) + halfH * std::abs(sinA) : halfW;
        const double extentY = params.rotateParts
            ? halfW * std::abs(sinA) + halfH * std::abs(cosA) : halfH;
        minX = std::min(minX, part.offsetMm.x() - extentX);
        maxX = std::max(maxX, part.offsetMm.x() + extentX);
        minY = std::min(minY, part.offsetMm.y() - extentY);
        maxY = std::max(maxY, part.offsetMm.y() + extentY);
    }

    plan.totalMm = QSizeF(maxX - minX, maxY - minY);

    // Whether the ring reaches past the material, checked in all four
    // directions because it grows in all four. Skipped for an array of one:
    // nothing is being added, so a source the user has parked half off the
    // sheet is their business and not a warning this helper has earned.
    if (plan.placed > 1
        && std::isfinite(sheetMm.width()) && std::isfinite(sheetMm.height())
        && std::isfinite(cellTopLeftMm.x()) && std::isfinite(cellTopLeftMm.y())
        && sheetMm.width() > 0.0 && sheetMm.height() > 0.0) {
        const QPointF centreMm = cellTopLeftMm + QPointF(halfW, halfH);
        if (centreMm.x() + minX < -kSheetEpsMm
            || centreMm.y() + minY < -kSheetEpsMm
            || centreMm.x() + maxX > sheetMm.width() + kSheetEpsMm
            || centreMm.y() + maxY > sheetMm.height() + kSheetEpsMm) {
            plan.fit = Fit::Overflows;
        }
    }
    return plan;
}

} // namespace

Plan buildPlan(const Params& params, QSizeF cellMm, QSizeF sheetMm,
               QPointF cellTopLeftMm)
{
    if (params.kind == Kind::Radial)
        return buildRadial(params.radial, params.count, cellMm, sheetMm, cellTopLeftMm);
    return buildGrid(params.grid, params.count, cellMm, sheetMm, cellTopLeftMm);
}

} // namespace objarray
