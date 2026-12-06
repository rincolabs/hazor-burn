#define BOOST_TEST_MODULE test_grid
#include <boost/test/included/unit_test.hpp>

#include "transform/TestGrid.hpp"

#include <cmath>
#include <limits>
#include <ostream>

namespace testgrid {
inline std::ostream& operator<<(std::ostream& os, Fit fit)
{
    switch (fit) {
    case Fit::Ok:        return os << "Ok";
    case Fit::Overflows: return os << "Overflows";
    case Fit::Empty:     return os << "Empty";
    case Fit::TooMany:   return os << "TooMany";
    }
    return os << static_cast<int>(fit);
}

inline std::ostream& operator<<(std::ostream& os, Role role)
{
    switch (role) {
    case Role::AxisValue: return os << "AxisValue";
    case Role::AxisTitle: return os << "AxisTitle";
    case Role::Title:     return os << "Title";
    }
    return os << static_cast<int>(role);
}
} // namespace testgrid

using namespace testgrid;

namespace {

// A typical small-format laser bed, big enough that the default block
// (originMm {10,10}, 5x5 cells) fits without being the thing under test.
constexpr QSizeF kSheetMm(300.0, 200.0);

Params defaultParams()
{
    Params params;
    params.x = AxisSpec{Axis::Speed, 60.0, 300.0, 5, Scale::Linear};
    params.y = AxisSpec{Axis::Power, 100.0, 20.0, 5, Scale::Linear};
    return params;
}

QRectF labelBoxMm(const Label& label)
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

    // -90 deg about anchorMm (used by Y axis title).
    const double rad = label.rotationDeg * (3.14159265358979323846 / 180.0);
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

bool strictlyOverlaps(const QRectF& a, const QRectF& b)
{
    const QRectF inter = a.intersected(b);
    return inter.width() > 1e-6 && inter.height() > 1e-6;
}

bool containsWithEps(const QRectF& outer, const QRectF& inner)
{
    constexpr double kEps = 1e-6;
    return inner.left() >= outer.left() - kEps
        && inner.top() >= outer.top() - kEps
        && inner.right() <= outer.right() + kEps
        && inner.bottom() <= outer.bottom() + kEps;
}

} // namespace

// ── axisValueAt ─────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(axis_value_hits_both_ends_linear)
{
    AxisSpec axis{Axis::Speed, 10.0, 110.0, 5, Scale::Linear};
    BOOST_TEST(axisValueAt(axis, 0) == 10.0);
    BOOST_TEST(axisValueAt(axis, 4) == 110.0);
    BOOST_TEST(axisValueAt(axis, 2) == 60.0); // midpoint of a linear run
}

BOOST_AUTO_TEST_CASE(axis_value_hits_both_ends_decreasing)
{
    AxisSpec axis{Axis::Power, 100.0, 20.0, 5, Scale::Linear};
    BOOST_TEST(axisValueAt(axis, 0) == 100.0);
    BOOST_TEST(axisValueAt(axis, 4) == 20.0);
}

BOOST_AUTO_TEST_CASE(axis_value_single_step_is_from)
{
    AxisSpec axis{Axis::Speed, 42.0, 999.0, 1, Scale::Linear};
    BOOST_TEST(axisValueAt(axis, 0) == 42.0);
    // Out-of-range indices are clamped, not undefined, for a stray caller.
    BOOST_TEST(axisValueAt(axis, 5) == 42.0);
}

BOOST_AUTO_TEST_CASE(axis_value_geometric_hits_both_ends)
{
    AxisSpec axis{Axis::Speed, 3.0, 3000.0, 4, Scale::Geometric};
    BOOST_TEST(axisValueAt(axis, 0) == 3.0, boost::test_tools::tolerance(1e-9));
    BOOST_TEST(axisValueAt(axis, 3) == 3000.0, boost::test_tools::tolerance(1e-6));
    // Strictly increasing and ratio-even between consecutive steps.
    const double v0 = axisValueAt(axis, 0);
    const double v1 = axisValueAt(axis, 1);
    const double v2 = axisValueAt(axis, 2);
    BOOST_TEST(v1 > v0);
    BOOST_TEST(v2 > v1);
    BOOST_TEST(v1 / v0 == v2 / v1, boost::test_tools::tolerance(1e-6));
}

BOOST_AUTO_TEST_CASE(axis_value_geometric_decreasing)
{
    AxisSpec axis{Axis::Speed, 3000.0, 3.0, 4, Scale::Geometric};
    BOOST_TEST(axisValueAt(axis, 0) == 3000.0, boost::test_tools::tolerance(1e-6));
    BOOST_TEST(axisValueAt(axis, 3) == 3.0, boost::test_tools::tolerance(1e-6));
}

BOOST_AUTO_TEST_CASE(axis_value_geometric_falls_back_to_linear_below_zero)
{
    AxisSpec axis{Axis::Speed, 0.0, 100.0, 5, Scale::Geometric};
    const double v = axisValueAt(axis, 2);
    BOOST_TEST(std::isfinite(v));
    BOOST_TEST(v == 50.0); // the Linear midpoint, not NaN/inf from pow(x/0, t)

    AxisSpec negative{Axis::Speed, -10.0, 100.0, 5, Scale::Geometric};
    BOOST_TEST(std::isfinite(axisValueAt(negative, 2)));
}

// ── applyAxisValue ──────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(apply_axis_value_speed_writes_only_speed)
{
    OperationParams params;
    applyAxisValue(params, Axis::Speed, 123.4);
    BOOST_TEST(params.speedMmPerSec == 123.4);
    BOOST_TEST(params.power01 == 0.0);
    BOOST_TEST(params.passes == 1);
    BOOST_TEST(params.dpi == 254.0); // OperationParams' own default, untouched
}

BOOST_AUTO_TEST_CASE(apply_axis_value_power_clamps_0_1)
{
    OperationParams params;
    applyAxisValue(params, Axis::Power, 50.0);
    BOOST_TEST(params.power01 == 0.5);
    applyAxisValue(params, Axis::Power, 150.0);
    BOOST_TEST(params.power01 == 1.0);
    applyAxisValue(params, Axis::Power, -10.0);
    BOOST_TEST(params.power01 == 0.0);
}

BOOST_AUTO_TEST_CASE(apply_axis_value_passes_rounds_and_clamps)
{
    OperationParams params;
    applyAxisValue(params, Axis::Passes, 3.7);
    BOOST_TEST(params.passes == 4);
    applyAxisValue(params, Axis::Passes, 0.2);
    BOOST_TEST(params.passes == 1);
    applyAxisValue(params, Axis::Passes, 1.0e9);
    BOOST_TEST(params.passes == kMaxPasses);
}

BOOST_AUTO_TEST_CASE(apply_axis_value_interval_is_dpi_from_mm)
{
    OperationParams params;
    applyAxisValue(params, Axis::Interval, 0.1);
    BOOST_TEST(params.dpi == 254.0, boost::test_tools::tolerance(1e-9));

    // A non-positive mm value cannot reach this through the UI's 0.001..10
    // range; defensively it must not divide by zero or clobber the field.
    params.dpi = 999.0;
    applyAxisValue(params, Axis::Interval, 0.0);
    BOOST_TEST(params.dpi == 999.0);
}

// ── geometry ─────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(grid_cell_count_and_pitch)
{
    Params params = defaultParams();
    params.cellMm = QSizeF(10.0, 8.0);
    params.gapMm = 2.0;
    const Plan plan = buildPlan(params, kSheetMm);

    BOOST_TEST(plan.fit == Fit::Ok);
    BOOST_TEST(plan.requested == 25);
    BOOST_TEST(plan.cells.size() == 25u);

    // Column pitch and row pitch are each cell + gap, and no two cells
    // overlap -- adjacent cells touch at most, never cross.
    for (const Cell& cell : plan.cells) {
        if (cell.col > 0) {
            const Cell& left = plan.cells[cell.row * params.x.steps + (cell.col - 1)];
            BOOST_TEST(cell.rectMm.left() - left.rectMm.right() == params.gapMm,
                      boost::test_tools::tolerance(1e-9));
        }
        if (cell.row > 0) {
            const Cell& above = plan.cells[(cell.row - 1) * params.x.steps + cell.col];
            BOOST_TEST(cell.rectMm.top() - above.rectMm.bottom() == params.gapMm,
                      boost::test_tools::tolerance(1e-9));
        }
    }
}

BOOST_AUTO_TEST_CASE(grid_bounds_top_left_is_origin_and_contains_everything)
{
    Params params = defaultParams();
    const Plan plan = buildPlan(params, kSheetMm);

    BOOST_TEST(plan.fit == Fit::Ok);
    BOOST_TEST(plan.boundsMm.topLeft().x() == params.originMm.x());
    BOOST_TEST(plan.boundsMm.topLeft().y() == params.originMm.y());
    BOOST_TEST(plan.boundsMm.left() >= 0.0);
    BOOST_TEST(plan.boundsMm.top() >= 0.0);

    for (const Cell& cell : plan.cells)
        BOOST_TEST(containsWithEps(plan.boundsMm, cell.rectMm));
    for (const Label& label : plan.labels) {
        BOOST_TEST(plan.boundsMm.contains(label.anchorMm));
        BOOST_TEST(containsWithEps(plan.boundsMm, labelBoxMm(label)));
    }

    // One tick per column and per row, plus the two axis titles (labels !=
    // empty but title IS, in defaultParams()).
    BOOST_TEST(plan.labels.size()
              == static_cast<std::size_t>(params.x.steps + params.y.steps + 2));
}

BOOST_AUTO_TEST_CASE(header_labels_stack_without_overlap_when_title_and_axis_titles_are_on)
{
    Params params = defaultParams();
    params.title = QStringLiteral("Material Test 1");
    const Plan plan = buildPlan(params, kSheetMm);

    BOOST_TEST(plan.fit == Fit::Ok);
    BOOST_TEST(plan.boundsMm.topLeft().x() == params.originMm.x());
    BOOST_TEST(plan.boundsMm.topLeft().y() == params.originMm.y());

    // Every label box stays inside boundsMm, no two labels overlap, and no
    // label overlaps any cell.
    for (std::size_t i = 0; i < plan.labels.size(); ++i) {
        const QRectF box = labelBoxMm(plan.labels[i]);
        BOOST_TEST(containsWithEps(plan.boundsMm, box));
        for (const Cell& cell : plan.cells)
            BOOST_TEST(!strictlyOverlaps(box, cell.rectMm));
        for (std::size_t j = i + 1; j < plan.labels.size(); ++j)
            BOOST_TEST(!strictlyOverlaps(box, labelBoxMm(plan.labels[j])));
    }

    // Strict vertical ordering: title above X axis title above X ticks above cells.
    QRectF titleBox, xTitleBox, xTickBox;
    for (const Label& label : plan.labels) {
        if (label.role == Role::Title)
            titleBox = labelBoxMm(label);
        else if (label.role == Role::AxisTitle && label.rotationDeg == 0.0)
            xTitleBox = labelBoxMm(label);
        else if (label.role == Role::AxisValue && label.align.testFlag(Qt::AlignBottom))
            xTickBox = labelBoxMm(label);
    }
    BOOST_TEST(titleBox.bottom() < xTitleBox.top());
    BOOST_TEST(xTitleBox.bottom() < xTickBox.top());
    BOOST_TEST(xTickBox.bottom() < plan.cells.front().rectMm.top());
}

BOOST_AUTO_TEST_CASE(strip_and_long_title_keep_top_left_at_origin_and_contain_every_label)
{
    Params params = defaultParams();
    params.x.steps = 1;
    params.y.steps = 1;
    params.title = QStringLiteral("Birch Plywood 3mm Diode 20W Long Header Title");
    const Plan plan = buildPlan(params, kSheetMm);

    BOOST_TEST(plan.fit == Fit::Ok);
    BOOST_TEST(plan.boundsMm.topLeft().x() == params.originMm.x(),
               boost::test_tools::tolerance(1e-9));
    BOOST_TEST(plan.boundsMm.topLeft().y() == params.originMm.y(),
               boost::test_tools::tolerance(1e-9));
    for (const Cell& cell : plan.cells)
        BOOST_TEST(containsWithEps(plan.boundsMm, cell.rectMm));
    for (const Label& label : plan.labels)
        BOOST_TEST(containsWithEps(plan.boundsMm, labelBoxMm(label)));
}

BOOST_AUTO_TEST_CASE(whitespace_only_title_emits_no_title_label)
{
    Params params = defaultParams();
    params.title = QStringLiteral("   \t  ");
    const Plan plan = buildPlan(params, kSheetMm);
    for (const Label& label : plan.labels)
        BOOST_TEST(label.role != Role::Title);
}

BOOST_AUTO_TEST_CASE(negative_gap_clamps_to_zero_and_zero_cell_is_empty)
{
    Params negGap = defaultParams();
    negGap.gapMm = -5.0;
    const Plan plan = buildPlan(negGap, kSheetMm);
    BOOST_TEST(plan.fit == Fit::Ok);
    BOOST_TEST(plan.cells[1].rectMm.left() - plan.cells[0].rectMm.right() == 0.0,
               boost::test_tools::tolerance(1e-9));

    Params zeroCell = defaultParams();
    zeroCell.cellMm = QSizeF(0.0, 10.0);
    const Plan empty = buildPlan(zeroCell, kSheetMm);
    BOOST_TEST(empty.fit == Fit::Empty);
    BOOST_TEST(empty.isEmpty());
}

BOOST_AUTO_TEST_CASE(grid_without_labels_has_no_gutter)
{
    Params params = defaultParams();
    params.labels = false;
    const Plan plan = buildPlan(params, kSheetMm);

    BOOST_TEST(plan.labels.empty());
    BOOST_TEST(plan.boundsMm.topLeft().x() == params.originMm.x());
    BOOST_TEST(plan.boundsMm.topLeft().y() == params.originMm.y());
    const double expectedW = params.x.steps * params.cellMm.width()
        + (params.x.steps - 1) * params.gapMm;
    BOOST_TEST(plan.boundsMm.width() == expectedW, boost::test_tools::tolerance(1e-9));
}

// ── Fit ──────────────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(fit_empty_when_no_steps)
{
    Params params = defaultParams();
    params.x.steps = 0;
    const Plan plan = buildPlan(params, kSheetMm);
    BOOST_TEST(plan.fit == Fit::Empty);
    BOOST_TEST(plan.isEmpty());
}

BOOST_AUTO_TEST_CASE(fit_too_many_above_ceiling)
{
    Params params = defaultParams();
    params.x.steps = 11;
    params.y.steps = 10; // 110 > kMaxTestCells
    const Plan plan = buildPlan(params, kSheetMm);
    BOOST_TEST(plan.fit == Fit::TooMany);
    BOOST_TEST(plan.cells.empty());
    BOOST_TEST(plan.requested == 110);
}

BOOST_AUTO_TEST_CASE(fit_overflows_reports_the_whole_plan)
{
    Params params = defaultParams();
    const Plan plan = buildPlan(params, QSizeF(50.0, 50.0)); // too small on purpose
    BOOST_TEST(plan.fit == Fit::Overflows);
    // Overflowing still builds every cell -- a smaller block is a different,
    // wrong test, not a helpful fallback.
    BOOST_TEST(plan.cells.size() == 25u);
}

// ── formatting ───────────────────────────────────────────────────────────

BOOST_AUTO_TEST_CASE(value_labels_match_operation_card_units_and_decimals)
{
    BOOST_TEST(axisValueLabel(Axis::Speed, 120.0).toStdString() == "120.0 mm/s");
    BOOST_TEST(axisValueLabel(Axis::Power, 40.0).toStdString() == "40.00 %");
    BOOST_TEST(axisValueLabel(Axis::Passes, 3.0).toStdString() == "3 ×");
    BOOST_TEST(axisValueLabel(Axis::Interval, 0.1).toStdString() == "0.100 mm");
}

BOOST_AUTO_TEST_CASE(tick_labels_are_compact)
{
    BOOST_TEST(axisTickLabel(Axis::Speed, 120.0).toStdString() == "120");
    BOOST_TEST(axisTickLabel(Axis::Power, 40.0).toStdString() == "40");
    BOOST_TEST(axisTickLabel(Axis::Passes, 3.0).toStdString() == "3");
    BOOST_TEST(axisTickLabel(Axis::Interval, 0.1).toStdString() == "0.1");
    // Not an integer: the compact form still drops only superfluous zeros.
    BOOST_TEST(axisTickLabel(Axis::Power, 37.5).toStdString() == "37.5");
}

BOOST_AUTO_TEST_CASE(axis_titles_carry_the_unit)
{
    BOOST_TEST(axisTitle(Axis::Speed).toStdString() == "Speed (mm/s)");
    BOOST_TEST(axisTitle(Axis::Power).toStdString() == "Power (%)");
    BOOST_TEST(axisTitle(Axis::Passes).toStdString() == "Passes");
    BOOST_TEST(axisTitle(Axis::Interval).toStdString() == "Interval (mm)");
}
