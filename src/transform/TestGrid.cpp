#include "TestGrid.hpp"

#include <algorithm>
#include <cmath>

namespace testgrid {

namespace {

// Millimetres of slack on the sheet comparison, for the same reason
// objarray::kSheetEpsMm exists: an exactly-flush block is not an overflow.
constexpr double kSheetEpsMm = 1e-6;

// Gaps in the header/gutter stack, as a multiple of labelHeightMm, measured
// outward from the previous element's edge (cells -> ticks -> axis title ->
// overall title). Fixed numbers rather than derived from font metrics is the
// whole point -- the layout has to come out identical headless and on every
// host.
constexpr double kTickGapRatio = 0.6;        // cells -> value ticks
constexpr double kAxisTitleGapRatio = 1.3;   // ticks -> axis title
constexpr double kHeaderTitleGapRatio = 1.6; // top row -> overall title

// Average glyph advance width for a tick string (digits, '.', '-'), relative
// to the CAP height it is drawn at -- not QFontMetrics, which would make the
// gutter a different width on every host and in a headless test. Erring
// slightly wide is the safe direction: it reserves a touch more gutter than
// a real font needs rather than risking a clipped number.
constexpr double kGlyphAdvanceRatio = 0.6;

double estimatedWidthMm(const QString& text, double heightMm)
{
    return static_cast<double>(text.size()) * heightMm * kGlyphAdvanceRatio;
}

// Passes is the one axis whose displayed value and whose job parameter must
// be the SAME integer -- showing "3.7 ×" next to a cell that actually ran 4
// passes would be a label that lies. Rounding here, once, is what
// applyAxisValue and the two label formatters all read back.
int roundedPasses(double value)
{
    return std::clamp(static_cast<int>(std::lround(value)), 1, kMaxPasses);
}

// Trims superfluous trailing zeros (and a bare trailing '.') from a
// fixed-decimal formatting, so a tick reads "120" / "0.1" rather than
// "120.0" / "0.100" while axisValueLabel() keeps the full precision.
QString trimTrailingZeros(QString text)
{
    if (!text.contains(QLatin1Char('.')))
        return text;
    int end = text.size();
    while (end > 0 && text[end - 1] == QLatin1Char('0'))
        --end;
    if (end > 0 && text[end - 1] == QLatin1Char('.'))
        --end;
    text.truncate(end);
    return text;
}

struct Header {
    double leftGutterMm = 0.0;
    double topHeaderMm = 0.0;
    double yTicksWidthMm = 0.0;
    double xTitleBottomOffsetMm = 0.0; // distance above cellsOriginMm.y()
    double titleBottomOffsetMm = 0.0;  // distance above cellsOriginMm.y()
};

// Estimated axis-aligned bounding box of a label in mm, using its anchor,
// alignment, height, estimated advance width, and rotation (only 0 or ±90
// degrees occur here; falls back to general rotated-corner bounds otherwise).
QRectF estimatedLabelRectMm(const Label& label)
{
    const double w = label.estimatedWidthMm;
    const double h = label.heightMm;

    double left = label.anchorMm.x();
    if (label.align.testFlag(Qt::AlignHCenter))    left -= w * 0.5;
    else if (label.align.testFlag(Qt::AlignRight)) left -= w;

    double top = label.anchorMm.y();
    if (label.align.testFlag(Qt::AlignVCenter))     top -= h * 0.5;
    else if (label.align.testFlag(Qt::AlignBottom)) top -= h;

    if (label.rotationDeg == 0.0)
        return QRectF(left, top, w, h);

    constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
    const double rad = label.rotationDeg * kDegToRad;
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    const QPointF corners[4] = {
        {left, top}, {left + w, top}, {left + w, top + h}, {left, top + h},
    };
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    for (int i = 0; i < 4; ++i) {
        const double dx = corners[i].x() - label.anchorMm.x();
        const double dy = corners[i].y() - label.anchorMm.y();
        const double rx = label.anchorMm.x() + dx * c - dy * s;
        const double ry = label.anchorMm.y() + dx * s + dy * c;
        if (i == 0) {
            minX = maxX = rx;
            minY = maxY = ry;
        } else {
            minX = std::min(minX, rx);
            maxX = std::max(maxX, rx);
            minY = std::min(minY, ry);
            maxY = std::max(maxY, ry);
        }
    }
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
}

// What the header/gutter reservation needs, and nothing more: `labels ==
// false` (or non-positive label height) means no text at all, so both come
// back zero and buildPlan's grid sits flush at originMm, same as the Array
// helper with nothing decorating it.
Header measureHeader(const Params& params, const QString& titleText,
                     const std::vector<double>& yValues)
{
    Header header;
    if (!params.labels || !(params.labelHeightMm > 0.0))
        return header;

    const double h = params.labelHeightMm;
    for (double value : yValues) {
        header.yTicksWidthMm = std::max(
            header.yTicksWidthMm,
            estimatedWidthMm(axisTickLabel(params.y.param, value), h));
    }

    header.leftGutterMm = kTickGapRatio * h + header.yTicksWidthMm;
    header.topHeaderMm = kTickGapRatio * h + h;
    if (params.axisTitles) {
        header.leftGutterMm += kAxisTitleGapRatio * h + h;
        header.xTitleBottomOffsetMm = header.topHeaderMm + kAxisTitleGapRatio * h;
        header.topHeaderMm = header.xTitleBottomOffsetMm + h;
    }
    if (!titleText.isEmpty()) {
        header.titleBottomOffsetMm = header.topHeaderMm + kHeaderTitleGapRatio * h;
        header.topHeaderMm = header.titleBottomOffsetMm + h;
    }
    return header;
}

} // namespace

double axisValueAt(const AxisSpec& axis, int index)
{
    const int steps = std::max(1, axis.steps);
    if (steps <= 1)
        return axis.from;
    const int clampedIndex = std::clamp(index, 0, steps - 1);
    const double t = static_cast<double>(clampedIndex) / static_cast<double>(steps - 1);

    if (axis.scale == Scale::Geometric && axis.from > 0.0 && axis.to > 0.0)
        return axis.from * std::pow(axis.to / axis.from, t);
    return axis.from + (axis.to - axis.from) * t; // Linear, and Geometric's fallback
}

void applyAxisValue(OperationParams& out, Axis axis, double value)
{
    switch (axis) {
    case Axis::Speed:
        out.speedMmPerSec = value;
        break;
    case Axis::Power:
        out.power01 = std::clamp(value / 100.0, 0.0, 1.0);
        break;
    case Axis::Passes:
        out.passes = roundedPasses(value);
        break;
    case Axis::Interval:
        // mm -> dpi (feat-test-generator.md §2); left untouched rather than
        // dividing by zero for a degenerate value that cannot reach here
        // through the UI's own 0.001..10 range.
        if (value > 0.0)
            out.dpi = 25.4 / value;
        break;
    }
}

QString axisValueLabel(Axis axis, double value)
{
    switch (axis) {
    case Axis::Speed:    return QString::number(value, 'f', 1) + QStringLiteral(" mm/s");
    case Axis::Power:    return QString::number(value, 'f', 2) + QStringLiteral(" %");
    case Axis::Passes:   return QString::number(roundedPasses(value)) + QStringLiteral(" ×");
    case Axis::Interval: return QString::number(value, 'f', 3) + QStringLiteral(" mm");
    }
    return QString::number(value);
}

QString axisTickLabel(Axis axis, double value)
{
    switch (axis) {
    case Axis::Speed:    return trimTrailingZeros(QString::number(value, 'f', 1));
    case Axis::Power:    return trimTrailingZeros(QString::number(value, 'f', 2));
    case Axis::Passes:   return QString::number(roundedPasses(value));
    case Axis::Interval: return trimTrailingZeros(QString::number(value, 'f', 3));
    }
    return QString::number(value);
}

QString axisTitle(Axis axis)
{
    switch (axis) {
    case Axis::Speed:    return QStringLiteral("Speed (mm/s)");
    case Axis::Power:    return QStringLiteral("Power (%)");
    case Axis::Passes:   return QStringLiteral("Passes");
    case Axis::Interval: return QStringLiteral("Interval (mm)");
    }
    return QString();
}

Plan buildPlan(const Params& params, QSizeF sheetMm)
{
    Plan plan;
    const int cols = params.x.steps;
    const int rows = params.y.steps;
    plan.requested = (cols > 0 && rows > 0) ? cols * rows : 0;

    if (cols <= 0 || rows <= 0
        || !(params.cellMm.width() > 0.0) || !(params.cellMm.height() > 0.0)) {
        plan.fit = Fit::Empty;
        return plan;
    }
    if (static_cast<long long>(cols) * static_cast<long long>(rows) > kMaxTestCells) {
        plan.fit = Fit::TooMany;
        return plan;
    }

    std::vector<double> xValues(cols);
    for (int col = 0; col < cols; ++col)
        xValues[col] = axisValueAt(params.x, col);
    std::vector<double> yValues(rows);
    for (int row = 0; row < rows; ++row)
        yValues[row] = axisValueAt(params.y, row);

    const QString titleText = params.title.trimmed();
    const bool emitLabels = params.labels && params.labelHeightMm > 0.0;
    const Header header = measureHeader(params, titleText, yValues);
    const QPointF cellsOriginMm = params.originMm
        + QPointF(header.leftGutterMm, header.topHeaderMm);

    const double cellW = params.cellMm.width();
    const double cellH = params.cellMm.height();
    const double gapMm = std::max(0.0, params.gapMm);
    const double pitchX = cellW + gapMm;
    const double pitchY = cellH + gapMm;
    const double gridWidthMm = cols * cellW + (cols - 1) * gapMm;
    const double gridHeightMm = rows * cellH + (rows - 1) * gapMm;

    plan.cells.reserve(static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows));
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            Cell cell;
            cell.col = col;
            cell.row = row;
            cell.rectMm = QRectF(cellsOriginMm.x() + col * pitchX,
                                 cellsOriginMm.y() + row * pitchY,
                                 cellW, cellH);
            cell.xValue = xValues[col];
            cell.yValue = yValues[row];
            plan.cells.push_back(cell);
        }
    }

    if (emitLabels) {
        const double h = params.labelHeightMm;

        for (int col = 0; col < cols; ++col) {
            Label label;
            label.anchorMm = QPointF(cellsOriginMm.x() + col * pitchX + cellW * 0.5,
                                     cellsOriginMm.y() - kTickGapRatio * h);
            label.heightMm = h;
            label.align = Qt::AlignHCenter | Qt::AlignBottom;
            label.role = Role::AxisValue;
            label.text = axisTickLabel(params.x.param, xValues[col]);
            label.estimatedWidthMm = estimatedWidthMm(label.text, h);
            plan.labels.push_back(label);
        }
        for (int row = 0; row < rows; ++row) {
            Label label;
            label.anchorMm = QPointF(cellsOriginMm.x() - kTickGapRatio * h,
                                     cellsOriginMm.y() + row * pitchY + cellH * 0.5);
            label.heightMm = h;
            label.align = Qt::AlignRight | Qt::AlignVCenter;
            label.role = Role::AxisValue;
            label.text = axisTickLabel(params.y.param, yValues[row]);
            label.estimatedWidthMm = estimatedWidthMm(label.text, h);
            plan.labels.push_back(label);
        }
        if (params.axisTitles) {
            Label xTitle;
            xTitle.anchorMm = QPointF(cellsOriginMm.x() + gridWidthMm * 0.5,
                                      cellsOriginMm.y() - header.xTitleBottomOffsetMm);
            xTitle.heightMm = h;
            xTitle.align = Qt::AlignHCenter | Qt::AlignBottom;
            xTitle.role = Role::AxisTitle;
            xTitle.text = axisTitle(params.x.param);
            xTitle.estimatedWidthMm = estimatedWidthMm(xTitle.text, h);
            plan.labels.push_back(xTitle);

            Label yTitle;
            // Centred on its own anchor, not Left/Right: a box anchored at
            // its own geometric centre does not move when it then rotates
            // about that same point, which is what keeps a -90 degree title
            // from having to be re-derived per rotation.
            yTitle.anchorMm = QPointF(
                cellsOriginMm.x() - kTickGapRatio * h - header.yTicksWidthMm
                    - kAxisTitleGapRatio * h - h * 0.5,
                cellsOriginMm.y() + gridHeightMm * 0.5);
            yTitle.heightMm = h;
            yTitle.rotationDeg = -90.0;
            yTitle.align = Qt::AlignHCenter | Qt::AlignVCenter;
            yTitle.role = Role::AxisTitle;
            yTitle.text = axisTitle(params.y.param);
            yTitle.estimatedWidthMm = estimatedWidthMm(yTitle.text, h);
            plan.labels.push_back(yTitle);
        }
        if (!titleText.isEmpty()) {
            Label title;
            title.anchorMm = QPointF(
                params.originMm.x() + (header.leftGutterMm + gridWidthMm) * 0.5,
                cellsOriginMm.y() - header.titleBottomOffsetMm);
            title.heightMm = h;
            title.align = Qt::AlignHCenter | Qt::AlignBottom;
            title.role = Role::Title;
            title.text = titleText;
            title.estimatedWidthMm = estimatedWidthMm(title.text, h);
            plan.labels.push_back(title);
        }
    }

    // Union the grid and every label's estimated box: a long title or a
    // single-row/single-column strip can overhang the cell grid, so shift the
    // whole block if anything reached past originMm and expand boundsMm to
    // cover the true outer extent (keeping boundsMm.topLeft() == originMm).
    QRectF bounds(params.originMm,
                  QSizeF(header.leftGutterMm + gridWidthMm,
                         header.topHeaderMm + gridHeightMm));
    for (const Label& label : plan.labels)
        bounds = bounds.united(estimatedLabelRectMm(label));

    const double shiftX = std::max(0.0, params.originMm.x() - bounds.left());
    const double shiftY = std::max(0.0, params.originMm.y() - bounds.top());
    if (shiftX > 0.0 || shiftY > 0.0) {
        const QPointF delta(shiftX, shiftY);
        for (Cell& cell : plan.cells)
            cell.rectMm.translate(delta);
        for (Label& label : plan.labels)
            label.anchorMm += delta;
        bounds.translate(delta);
    }
    plan.boundsMm = bounds;

    const bool fitsSheet = sheetMm.width() > 0.0 && sheetMm.height() > 0.0
        && plan.boundsMm.left() >= -kSheetEpsMm
        && plan.boundsMm.top() >= -kSheetEpsMm
        && plan.boundsMm.right() <= sheetMm.width() + kSheetEpsMm
        && plan.boundsMm.bottom() <= sheetMm.height() + kSheetEpsMm;
    plan.fit = fitsSheet ? Fit::Ok : Fit::Overflows;
    return plan;
}

} // namespace testgrid
