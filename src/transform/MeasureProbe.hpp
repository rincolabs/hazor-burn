#pragma once

#include <QPointF>
#include <QRectF>
#include <QString>

#include <vector>

namespace snaptargets { class SnapTargetIndex; }

// What the Measure tool asks of the document, with nothing about how the
// answer is drawn.
//
// The model is Inkscape's measure tool rather than a CAD dimension tool, and
// the difference is the whole design: a dimension is an OBJECT anchored to
// geometry that updates with it, while this is a QUERY whose answer lives
// only as long as the probe does. Nothing here touches the Document, no edit
// goes through ImageController, and no undo entry exists — which is why the
// tool can run over a locked layer, a hidden-then-shown one, or a selection
// the user must not disturb.
//
// What makes it worth more than a ruler: the probe reports where it CROSSES
// geometry and how far apart those crossings are. That is what answers "is
// this hole 6 mm", "how much stock is left past the last part" and "is this
// slot wider than the kerf" without drawing a throwaway rectangle to compare
// against.
//
// Coordinates in and out are DOCUMENT PIXELS (Y down) — the space
// snaptargets::SnapTargetIndex resolves in, with every layer and group
// transform already folded in, and the space CanvasView can project to the
// screen. Lengths in the results are already converted to the display unit,
// because a number the overlay cannot label is of no use to it.
namespace measure {

enum class Unit { Millimeter, Centimeter, Inch, Pixel };

struct Options {
    Unit unit = Unit::Millimeter;
    int precision = 2;
    // Label every gap between consecutive crossings, not only the span from
    // the first crossing to the last. Inkscape splits this across two
    // preferences ("show measures between items", "ignore first and last");
    // the question underneath is just whether the INTERIOR of the probe is
    // interesting or only its extent.
    bool showBetween = true;
    // Count the probe's own two endpoints as crossings. Off by default: the
    // tool exists to measure distances between GEOMETRY, and a hand-placed
    // endpoint is not geometry — including it turns every reading into a
    // statement about where the user happened to let go of the mouse.
    bool includeEndpoints = false;
    bool showDeltas = false;
    bool showAngle = true;
    // Gaps shorter than this (in the display unit) carry no label. Two
    // crossings a hair apart are normal and meaningful — the two sides of a
    // thin wall, a vertex the probe grazes — but their labels would stack
    // into an unreadable smear over one spot, and the one that matters is
    // the gap either side of them.
    double minSpanLength = 0.1;
};

struct Crossing {
    QPointF point;      // document px
    double t = 0.0;     // along the probe, 0 at start, 1 at end
};

// One gap between consecutive crossings: the thing this tool exists to
// report.
struct Span {
    QPointF a;              // document px
    QPointF b;
    double length = 0.0;    // display unit
    bool labelled = true;   // false when below Options::minSpanLength
};

struct Result {
    bool valid = false;
    QPointF start;              // document px
    QPointF end;
    double length = 0.0;        // display unit, start -> end
    double dx = 0.0;            // display unit, signed, as the user sees it
    double dy = 0.0;
    // Degrees counter-clockwise from the +X axis AS DRAWN. Document Y grows
    // downward, so this negates dy: a probe dragged up and to the right must
    // read as a positive angle, not a negative one.
    double angleDeg = 0.0;
    std::vector<Crossing> crossings;
    std::vector<Span> spans;
    // First crossing to last. The reading that answers "how wide is this
    // part" when the probe deliberately starts and ends off the geometry,
    // which is the only way to be sure both edges were caught.
    double between = 0.0;
    bool hasBetween = false;
};

// What sits under the cursor while nothing is being dragged. Inkscape shows
// this as a hover box, and it is the half of the tool that answers "what are
// this object's dimensions" without measuring anything at all.
struct HoverInfo {
    bool valid = false;
    QString name;
    QRectF boundsDoc;           // document px — what the overlay anchors to
    double width = 0.0;         // display unit
    double height = 0.0;
    double x = 0.0;
    double y = 0.0;
    double pathLength = 0.0;
    bool hasPathLength = false; // false for a raster layer: no path to walk
};

double fromDocumentPx(double px, Unit unit, double resolutionDpi);
QString unitSuffix(Unit unit);
QString format(double value, const Options& options);
QString formatAngle(double degrees, const Options& options);

// Measures `startDoc` -> `endDoc` against everything `index` holds.
//
// A null index means there is no geometry to cross — an empty document, or a
// document whose size is not established yet. The probe still reports its own
// length, deltas and angle, because measuring the blank bed before anything
// is placed on it is a real thing to want and silently returning nothing
// would look like the tool was broken.
Result probe(const snaptargets::SnapTargetIndex* index,
             QPointF startDoc, QPointF endDoc,
             double resolutionDpi, const Options& options);

// Null index, or a point over nothing, both give back an invalid HoverInfo.
HoverInfo hover(const snaptargets::SnapTargetIndex* index,
                QPointF pointDoc, double resolutionDpi,
                const Options& options);

} // namespace measure
