#pragma once

#include "core/ShapeTypes.hpp"
#include "trace/TraceParams.hpp"

#include <QImage>
#include <QString>

#include <functional>
#include <vector>

// ── Trace Image: a bitmap becomes cuttable geometry ─────────────────────────
// potrace (3rdparty-src/potrace, GPL-2+) behind the two preprocessors
// Inkscape puts in front of it. Headless and thread-safe: a QImage in,
// VectorPaths out, no Document, no Layer, no widget -- the dialog runs this on
// a worker thread for every slider move.
//
// COORDINATES: the paths come back in the SOURCE IMAGE's own pixel space,
// Y-down, with pixel corners on integers (potrace's own convention, and the
// reason nothing here flips Y -- see the comment in traceImage()). Placing
// them in the document is the caller's job: ImageController::importTracedPaths
// maps this space onto the image object's placement.
namespace trace {

// One traced PART: an outer contour plus the holes inside it, as one compound
// path. This is potrace's own tree structure kept rather than flattened -- it
// is what makes a traced word come out as one object per letter (each with its
// counters) instead of a single blob the user then has to take apart.
struct TracedShape {
    VectorPath path;
    // How many contours `path` holds -- 1 for a solid part, more when it has
    // holes. Reported so the caller does not have to walk the path to decide
    // whether it is a compound.
    int contourCount = 1;
};

struct TraceOutcome {
    bool success = false;
    QString errorMessage;
    std::vector<TracedShape> shapes;
    // What potrace actually saw: ink black, background white, Grayscale8, the
    // size of the source. The preview underlay is this image, so what the user
    // judges the threshold by is the real input and not a lookalike.
    QImage bitmap;
    int nodeCount = 0;      // anchor points over every shape — the cost of the result
    int contourCount = 0;
};

// `cancelled`, when set, is polled between stages; a cancelled trace returns
// success = false with an empty error message. potrace itself is not
// interruptible from here (its progress callback cannot refuse to continue
// without throwing a C++ exception through C code), so the grain of
// cancellation is one trace.
TraceOutcome traceImage(const QImage& source, const TraceParams& params,
                        const std::function<bool()>& cancelled = {});

} // namespace trace
