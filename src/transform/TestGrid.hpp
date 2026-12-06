#pragma once

#include "operations/OperationParams.hpp"

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <Qt>
#include <vector>

// The Test Generator's arithmetic: a grid of cells, each burning with a
// different (X, Y) parameter pair, plus the labels that let the operator read
// the winning recipe off the material instead of off the screen
// (feat-test-generator.md).
//
// Same split as the Array helper (transform/ObjectArray.hpp): millimetres, no
// Document, no Widgets, no history. The one extra wrinkle a material test has
// that an array does not is that every cell is a DIFFERENT recipe, so this
// module also owns the one mapping from an axis to an OperationParams field
// (applyAxisValue) and the formatting that has to read identically on the
// operation card, in the operation's name and on the label burned into the
// sheet (axisValueLabel / axisTickLabel).
namespace testgrid {

enum class Axis { Speed, Power, Passes, Interval };
// Geometric covers a speed sweep like 3 -> 3000 mm/s, where a linear step
// would waste most of the columns above 500. Falls back to Linear rather than
// dividing by zero or producing NaN when the bounds admit no ratio.
enum class Scale { Linear, Geometric };

struct AxisSpec {
    Axis param = Axis::Speed;
    double from = 0.0;
    double to = 0.0;
    int steps = 5;
    Scale scale = Scale::Linear;
};

struct Params {
    AxisSpec x; // columns, left to right
    AxisSpec y; // rows, top to bottom
    QSizeF cellMm{10.0, 10.0};
    double gapMm = 2.0;           // >= 0.0 -- cells are never allowed to overlap
    QPointF originMm{10.0, 10.0}; // top-left corner of the WHOLE block (boundsMm)
    bool labels = true;
    double labelHeightMm = 3.0;   // cap height, not font body size
    bool axisTitles = true;
    QString title;                // empty = no header line
};

struct Cell {
    int col = 0;
    int row = 0;
    QRectF rectMm;
    double xValue = 0.0;
    double yValue = 0.0;
};

enum class Role { AxisValue, AxisTitle, Title };

struct Label {
    QPointF anchorMm;
    double heightMm = 0.0;
    double rotationDeg = 0.0;
    Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter;
    Role role = Role::AxisValue;
    QString text;
    // Deterministic advance-width estimate (kGlyphAdvanceRatio in TestGrid.cpp),
    // not QFontMetrics: the layout has to come out identical headless, in a
    // unit test, and on whatever host font happens to be installed.
    double estimatedWidthMm = 0.0;
};

enum class Fit { Ok, Overflows, Empty, TooMany };

struct Plan {
    std::vector<Cell> cells;
    std::vector<Label> labels;
    QRectF boundsMm; // the whole block -- cells, labels and title; topLeft() == originMm
    int requested = 0;
    Fit fit = Fit::Ok;
    bool isEmpty() const { return cells.empty(); }
};

// Each card in the Operation Flow is one cell, so this is also the ceiling the
// UI warns and then blocks Apply on (feat-test-generator.md §8).
inline constexpr int kMaxTestCells = 100;

Plan buildPlan(const Params& params, QSizeF sheetMm);

// Linear or Geometric (falling back to Linear below), covering both ends
// exactly: index 0 is always `from`, index steps-1 is always `to`, and
// `steps == 1` is a fixed axis that returns `from` without ever dividing by
// zero.
double axisValueAt(const AxisSpec& axis, int index);

// The one place an axis becomes a job parameter. Writes exactly the one field
// the axis owns and nothing else.
void applyAxisValue(OperationParams& out, Axis axis, double value);

// "120.0 mm/s", "40.00 %", "3 ×", "0.100 mm" -- same unit and decimal count as
// the matching OperationCard field, because the same number has to read
// identically there, in the generated operation's name and in this label.
QString axisValueLabel(Axis axis, double value);

// "120", "40", "3", "0.1" -- the compact form burned on the sheet next to
// each column/row, with the unit left off (it is said once, in the axis
// title) and superfluous trailing zeros trimmed.
QString axisTickLabel(Axis axis, double value);

// "Speed (mm/s)", "Power (%)", "Passes", "Interval (mm)".
QString axisTitle(Axis axis);

} // namespace testgrid
