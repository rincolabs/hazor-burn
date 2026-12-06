#include "trace/ImageTracer.hpp"

#include <QObject>
#include <QPainter>

#include <opencv2/imgproc.hpp>

#include <potracelib.h>
#include <bitmap.h>

#include <algorithm>
#include <cmath>
#include <memory>

namespace trace {
namespace {

// Canny's 3x3 Sobel L1 gradient (|dx| + |dy|) peaks at 4 * 255 = 1020 for a
// full black-to-white step edge. Scaling the 0..1 slider against that full
// range means 1.0 suppresses everything below a near-full-contrast edge
// instead of capping out at ~25% contrast (255 / 4).
constexpr double kCannyMaxGradient = 4.0 * 255.0;
// Canny's LOW threshold cap as a fraction of full gradient, clamped below
// high * 0.5 so dragging the slider below 10% never inverts low/high inside
// cv::Canny (which silently swaps them and pins the high threshold).
constexpr double kCannyLowThreshold = 0.1;

// potrace's own ceiling for alphamax (potracelib.pdf): above 4/3 the corner
// test accepts everything and the result stops changing.
constexpr double kAlphaMaxCeiling = 1.334;

struct ParamDeleter { void operator()(potrace_param_t* p) const { potrace_param_free(p); } };
struct StateDeleter { void operator()(potrace_state_t* s) const { potrace_state_free(s); } };
struct BitmapDeleter { void operator()(potrace_bitmap_t* b) const { bm_free(b); } };

using ParamPtr = std::unique_ptr<potrace_param_t, ParamDeleter>;
using StatePtr = std::unique_ptr<potrace_state_t, StateDeleter>;
using BitmapPtr = std::unique_ptr<potrace_bitmap_t, BitmapDeleter>;

// Alpha composited over WHITE before luminance is read -- the same reasoning
// as cam/JobSnapshot's own flattening: Qt turns a transparent pixel into
// Grayscale8 0, which is black, and black is ink. Without this the
// transparent background of every logo PNG traces as one giant outline around
// the whole image.
QImage flattenOntoWhite(const QImage& image)
{
    if (image.isNull() || !image.hasAlphaChannel())
        return image;
    QImage flattened(image.size(), QImage::Format_RGB32);
    flattened.fill(Qt::white);
    QPainter painter(&flattened);
    painter.drawImage(0, 0, image);
    painter.end();
    return flattened;
}

// A Grayscale8 QImage wrapped as a cv::Mat with no copy. The QImage must
// outlive the Mat.
cv::Mat wrapGray(const QImage& gray)
{
    return cv::Mat(gray.height(), gray.width(), CV_8UC1,
                   const_cast<uchar*>(gray.constBits()),
                   static_cast<std::size_t>(gray.bytesPerLine()));
}

// potrace's bitmap, built from the ink mask. `mask` is non-zero where the
// pixel is ink.
BitmapPtr toPotraceBitmap(const cv::Mat& mask)
{
    BitmapPtr bm(bm_new(mask.cols, mask.rows));
    if (!bm)
        return bm;
    bm_clear(bm.get(), 0);

    // ── Why no Y flip ──────────────────────────────────────────────────
    // potrace puts its coordinate origin at the bitmap's LOWER-left corner
    // (potracelib.pdf §"Coordinate independence"), and its output is in the
    // same coordinate system as its input. Writing image row y into bitmap
    // row y therefore hands potrace a vertically mirrored picture AND reads
    // the result back mirrored, and the two cancel: what comes out is in the
    // image's own Y-down pixel space. Inkscape's glue does exactly this, and
    // its result transform carries no flip either.
    //
    // The one thing the double mirror does change is handedness -- every
    // contour comes back wound the opposite way. Nothing downstream cares:
    // non-zero filling is invariant under a global flip (an outline and its
    // holes both reverse, so they still cancel), and the turnpolicy below is
    // symmetric for the same reason.
    for (int y = 0; y < mask.rows; ++y) {
        const uchar* row = mask.ptr<uchar>(y);
        for (int x = 0; x < mask.cols; ++x) {
            if (row[x])
                BM_USET(bm.get(), x, y);
        }
    }
    return bm;
}

// One potrace closed curve appended to `out` as one subpath.
int appendCurve(const potrace_curve_t& curve, VectorPath& out)
{
    if (curve.n <= 0)
        return 0;

    const auto point = [](const potrace_dpoint_t& p) { return QPointF(p.x, p.y); };
    const auto push = [&out](PathCommandType type, const QPointF& p1,
                             const QPointF& p2 = {}, const QPointF& p3 = {}) {
        PathCommand cmd;
        cmd.type = type;
        cmd.p1 = p1;
        cmd.p2 = p2;
        cmd.p3 = p3;
        out.commands.push_back(cmd);
    };

    // A potrace curve is closed and has no distinguished start point, so the
    // first segment's start is the LAST segment's end point.
    push(PathCommandType::MoveTo, point(curve.c[curve.n - 1][2]));

    for (int i = 0; i < curve.n; ++i) {
        const potrace_dpoint_t* segment = curve.c[i];
        switch (curve.tag[i]) {
        case POTRACE_CORNER:
            // c[i][0] is unused for a corner; the corner vertex is c[i][1].
            push(PathCommandType::LineTo, point(segment[1]));
            push(PathCommandType::LineTo, point(segment[2]));
            break;
        case POTRACE_CURVETO:
            push(PathCommandType::CubicTo, point(segment[0]), point(segment[1]),
                 point(segment[2]));
            break;
        default:
            break;
        }
    }
    push(PathCommandType::ClosePath, QPointF());
    return 1;
}

int countAnchors(const VectorPath& path)
{
    // Each closed subpath starts with MoveTo(lastEndpoint) and ends back at
    // that same point, so counting MoveTo would double-count one anchor per
    // contour.
    int anchors = 0;
    for (const PathCommand& cmd : path.commands) {
        if (cmd.type != PathCommandType::MoveTo
            && cmd.type != PathCommandType::ClosePath)
            ++anchors;
    }
    return anchors;
}

// ── One object per PART ─────────────────────────────────────────────────────
// potrace hands back a tree whose levels alternate sign: positive outer
// contours (`+`) hold negative holes (`-`) in `childlist`, and each hole's own
// `childlist` holds independent positive islands (`+`) nested inside it — e.g.
// letters inside a coaster border, concentric rings, or inner parts when
// Invert is enabled. Keeping each `+` paired ONLY with its immediate `-` holes
// and recursing on each hole's `childlist` emits every part as its own object
// instead of collapsing bordered graphics into a single blob.
void collectParts(const potrace_path_t* positiveList, TraceOutcome& outcome)
{
    for (const potrace_path_t* part = positiveList; part; part = part->sibling) {
        TracedShape shape;
        shape.path.fillRule = Qt::WindingFill;
        shape.path.closed = true;
        shape.contourCount = appendCurve(part->curve, shape.path);
        for (const potrace_path_t* hole = part->childlist; hole; hole = hole->sibling)
            shape.contourCount += appendCurve(hole->curve, shape.path);
        if (!shape.path.commands.empty()) {
            outcome.contourCount += shape.contourCount;
            outcome.nodeCount += countAnchors(shape.path);
            outcome.shapes.push_back(std::move(shape));
        }
        for (const potrace_path_t* hole = part->childlist; hole; hole = hole->sibling) {
            if (hole->childlist)
                collectParts(hole->childlist, outcome);
        }
    }
}

// The ink mask: non-zero where the pixel is something to trace. CV_8UC1 so it
// can go straight into the potrace bitmap and straight back out as the
// preview underlay.
cv::Mat inkMask(const QImage& source, const TraceParams& params)
{
    const QImage gray = flattenOntoWhite(source).convertToFormat(QImage::Format_Grayscale8);
    if (gray.isNull())
        return cv::Mat();

    cv::Mat input = wrapGray(gray);
    cv::Mat smoothed;
    if (params.smoothing > 0.0) {
        cv::GaussianBlur(input, smoothed, cv::Size(0, 0), params.smoothing);
        input = smoothed;
    }

    cv::Mat mask;
    switch (params.mode) {
    case TraceMode::EdgeDetect: {
        // Inkscape's own Canny is a hand-rolled Sobel + non-maximum
        // suppression; OpenCV is already this project's image-processing
        // dependency and does the same thing faster. With a 3x3 Sobel kernel
        // and L1 magnitude (|dx|+|dy|), a full 0..255 step edge reaches
        // kCannyMaxGradient (1020), so the 0..1 slider maps linearly across
        // the full contrast range. `low` stays strictly below `high` so
        // dragging below 10% never causes cv::Canny to swap the pair.
        const double high = std::max(
            1.0, std::clamp(params.edgeThreshold, 0.0, 1.0) * kCannyMaxGradient);
        const double low = std::min(kCannyLowThreshold * kCannyMaxGradient, high * 0.5);
        cv::Canny(input, mask, low, high, 3, /*L2gradient=*/false);
        break;
    }
    case TraceMode::BrightnessCutoff:
    default:
        // Ink is everything darker than the cutoff. 256 rather than 255 so
        // that threshold = 1.0 really does take the whole image, which is
        // also how Inkscape scales it.
        cv::threshold(input, mask,
                      std::clamp(params.threshold, 0.0, 1.0) * 256.0 - 1.0,
                      255, cv::THRESH_BINARY_INV);
        break;
    }

    if (params.invert)
        cv::bitwise_not(mask, mask);
    return mask;
}

QImage maskToImage(const cv::Mat& mask)
{
    if (mask.empty())
        return QImage();
    // Ink black on white: this is the picture of what potrace was given, and
    // a threshold is judged by looking at it.
    QImage image(mask.cols, mask.rows, QImage::Format_Grayscale8);
    for (int y = 0; y < mask.rows; ++y) {
        const uchar* in = mask.ptr<uchar>(y);
        uchar* out = image.scanLine(y);
        for (int x = 0; x < mask.cols; ++x)
            out[x] = in[x] ? 0 : 255;
    }
    return image;
}

} // namespace

TraceOutcome traceImage(const QImage& source, const TraceParams& params,
                        const std::function<bool()>& cancelled)
{
    const auto isCancelled = [&cancelled] { return cancelled && cancelled(); };

    TraceOutcome outcome;
    if (source.isNull() || source.width() < 3 || source.height() < 3) {
        outcome.errorMessage = QObject::tr("The image is too small to trace.");
        return outcome;
    }

    const cv::Mat mask = inkMask(source, params);
    if (mask.empty()) {
        outcome.errorMessage = QObject::tr("This image could not be read as pixels.");
        return outcome;
    }
    outcome.bitmap = maskToImage(mask);

    if (isCancelled())
        return outcome;

    BitmapPtr bitmap = toPotraceBitmap(mask);
    if (!bitmap) {
        outcome.errorMessage = QObject::tr("Not enough memory to trace an image this size.");
        return outcome;
    }

    ParamPtr param(potrace_param_default());
    if (!param) {
        outcome.errorMessage = QObject::tr("Not enough memory to trace an image this size.");
        return outcome;
    }
    param->turdsize = std::max(0, params.speckles);
    param->alphamax = std::clamp(params.smoothCorners, 0.0, kAlphaMaxCeiling);
    // Tolerance 0 means "do not join segments into longer curves" -- which is
    // opticurve off, not a zero-tolerance optimizer pass that would run over
    // every segment and change nothing.
    param->opticurve = params.optimize > 0.0 ? 1 : 0;
    param->opttolerance = std::max(0.0, params.optimize);
    // turnpolicy stays upstream's MINORITY: the one that keeps a diagonal
    // one-pixel staircase connected instead of cutting it into squares.

    if (isCancelled())
        return outcome;

    StatePtr state(potrace_trace(param.get(), bitmap.get()));
    bitmap.reset();
    if (!state || state->status != POTRACE_STATUS_OK) {
        outcome.errorMessage = QObject::tr("Tracing this image failed.");
        return outcome;
    }
    if (isCancelled())
        return outcome;

    collectParts(state->plist, outcome);

    outcome.success = true;
    return outcome;
}

} // namespace trace
