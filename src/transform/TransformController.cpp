#include "TransformController.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ShapeTypes.hpp"
#include "transform/ObjectBounds.hpp"
#include "ui/CursorUtils.hpp"

#include <QTransform>
#include <QPolygonF>
#include <QVector4D>
#include <QMatrix4x4>
#include <algorithm>
#include <cmath>
#include <functional>

// The frame is split X-first (an RQ factorisation): the X axis keeps the
// rotation, the Y axis carries whatever tilt is left over as `shear`. That
// makes `hw` the frame's base and `hh` its PERPENDICULAR height, so a sheared
// box still reports the width and height a part would be cut at, and
// decompose(compose(...)) round-trips any 2x2 — the four stored numbers are
// exactly the four degrees of freedom of an affine basis.
void TransformController::decompose(const QTransform& t, float& hw, float& hh,
                                     QPointF& center, float& rotation,
                                     float* shear)
{
    hw = std::sqrt(t.m11() * t.m11() + t.m12() * t.m12());
    rotation = std::atan2(t.m12(), t.m11());
    const double c = std::cos(rotation);
    const double s = std::sin(rotation);

    // The Y axis measured in the X axis' frame: yy is the perpendicular
    // height, yx the sideways lean. A negative determinant (a flip) comes out
    // as a negative yy on its own, which is the same canonical form the
    // unsheared decomposition used — without it a flipped layer silently
    // unflips on the next round trip.
    const double yx =  t.m21() * c + t.m22() * s;
    const double yy = -t.m21() * s + t.m22() * c;

    hh = static_cast<float>(yy);
    if (shear)
        *shear = (std::abs(yy) > 1e-12) ? static_cast<float>(yx / yy) : 0.0f;
    center = QPointF(t.m31(), t.m32());
}

QTransform TransformController::compose(float hw, float hh,
                                          const QPointF& center, float rotation,
                                          float shear)
{
    float c = std::cos(rotation);
    float s = std::sin(rotation);
    const float yx = shear * hh;
    QTransform t;
    t.setMatrix(c * hw,            s * hw,            0.0,
                yx * c - hh * s,   yx * s + hh * c,   0.0,
                center.x(), center.y(), 1.0);
    return t;
}

static QPointF visualMetric(const QPointF& canvasHalfExtents,
                            const QSize& viewportSize)
{
    return QPointF(
        std::max(1e-6, canvasHalfExtents.x() * std::max(1, viewportSize.width())),
        std::max(1e-6, canvasHalfExtents.y() * std::max(1, viewportSize.height())));
}

void TransformController::decomposeVisual(const QTransform& t,
                                           const QPointF& canvasHalfExtents,
                                           const QSize& viewportSize,
                                           float& hw, float& hh,
                                           QPointF& center, float& rotation,
                                           float* shear)
{
    const QPointF metric = visualMetric(canvasHalfExtents, viewportSize);
    const double mx = metric.x();
    const double my = metric.y();

    QTransform visual;
    visual.setMatrix(mx * t.m11(), my * t.m12(), 0.0,
                     mx * t.m21(), my * t.m22(), 0.0,
                     mx * t.m31(), my * t.m32(), 1.0);
    decompose(visual, hw, hh, center, rotation, shear);
}

QTransform TransformController::composeVisual(float hw, float hh,
                                               const QPointF& center,
                                               float rotation,
                                               const QPointF& canvasHalfExtents,
                                               const QSize& viewportSize,
                                               float shear)
{
    const QPointF metric = visualMetric(canvasHalfExtents, viewportSize);
    const double mx = metric.x();
    const double my = metric.y();
    QTransform visual = compose(hw, hh, center, rotation, shear);

    QTransform t;
    t.setMatrix(visual.m11() / mx, visual.m12() / my, 0.0,
                visual.m21() / mx, visual.m22() / my, 0.0,
                visual.m31() / mx, visual.m32() / my, 1.0);
    return t;
}

QPolygonF TransformController::cornersFromTransform(const QTransform& t)
{
    QPolygonF poly;
    poly << t.map(QPointF(-1, -1))
         << t.map(QPointF( 1, -1))
         << t.map(QPointF( 1,  1))
         << t.map(QPointF(-1,  1));
    return poly;
}

QPolygonF TransformController::cornersFromTransformAndBounds(
    const QTransform& t,
    const QRectF& localPixelBounds,
    const QSizeF& baseSize)
{
    if (localPixelBounds.isEmpty()
        || baseSize.width() <= 0.0
        || baseSize.height() <= 0.0) {
        return cornersFromTransform(t);
    }

    const qreal left = (localPixelBounds.left() / baseSize.width()) * 2.0 - 1.0;
    const qreal right = ((localPixelBounds.left() + localPixelBounds.width())
                         / baseSize.width()) * 2.0 - 1.0;
    const qreal top = 1.0 - (localPixelBounds.top() / baseSize.height()) * 2.0;
    const qreal bottom = 1.0 - ((localPixelBounds.top() + localPixelBounds.height())
                                / baseSize.height()) * 2.0;

    QPolygonF localCorners;
    localCorners << QPointF(left, bottom)
                 << QPointF(right, bottom)
                 << QPointF(right, top)
                 << QPointF(left, top);

    QPolygonF corners;
    for (const QPointF& corner : localCorners)
        corners << t.map(corner);
    return corners;
}

QPolygonF TransformController::cornersFromNode(const LayerTreeNode* node,
                                                const QSize& documentSize)
{
    if (!node)
        return {};
    return cornersFromTransform(visualFrameForNode(node, documentSize));
}

QPolygonF TransformController::paddedScreenCorners(
    const QPolygonF& cornersScreenNdc,
    const QSize& viewportSize,
    float paddingPx)
{
    if (cornersScreenNdc.size() < 4
        || viewportSize.width() <= 0 || viewportSize.height() <= 0
        || paddingPx <= 0.0f)
        return cornersScreenNdc;

    auto toPixel = [&](const QPointF& point) {
        return QPointF((point.x() + 1.0) * viewportSize.width() * 0.5,
                       (1.0 - point.y()) * viewportSize.height() * 0.5);
    };
    auto toNdc = [&](const QPointF& point) {
        return QPointF(point.x() * 2.0 / viewportSize.width() - 1.0,
                       1.0 - point.y() * 2.0 / viewportSize.height());
    };

    QPointF pixels[4];
    for (int i = 0; i < 4; ++i)
        pixels[i] = toPixel(cornersScreenNdc[i]);

    QPointF xAxis = ((pixels[1] - pixels[0]) + (pixels[2] - pixels[3])) * 0.5;
    QPointF yAxis = ((pixels[3] - pixels[0]) + (pixels[2] - pixels[1])) * 0.5;
    double xLength = std::hypot(xAxis.x(), xAxis.y());
    double yLength = std::hypot(yAxis.x(), yAxis.y());

    if (xLength > 1e-6)
        xAxis /= xLength;
    if (yLength > 1e-6)
        yAxis /= yLength;
    if (xLength <= 1e-6 && yLength > 1e-6)
        xAxis = QPointF(-yAxis.y(), yAxis.x());
    if (yLength <= 1e-6 && xLength > 1e-6)
        yAxis = QPointF(xAxis.y(), -xAxis.x());
    if (xLength <= 1e-6 && yLength <= 1e-6) {
        xAxis = QPointF(1.0, 0.0);
        yAxis = QPointF(0.0, -1.0);
    }

    constexpr int xSign[4] = {-1, 1, 1, -1};
    constexpr int ySign[4] = {-1, -1, 1, 1};
    QPolygonF padded;
    for (int i = 0; i < 4; ++i) {
        const QPointF point = pixels[i]
            + xAxis * (xSign[i] * paddingPx)
            + yAxis * (ySign[i] * paddingPx);
        padded << toNdc(point);
    }
    return padded;
}

QTransform TransformController::visualFrameForNode(const LayerTreeNode* node,
                                                   const QSize& documentSize)
{
    if (!node)
        return {};
    if (!node->layer)
        return node->accumulatedTransform();

    // One box, one placement: objbounds answers both halves (the node's own
    // geometry extent, and the matrix that puts it in canvas NDC), and this
    // function's only job is to turn them into the ORIENTED frame the handles
    // need. There used to be two overloads here — one anchored on the geometry
    // AABB and one on the pixel-exact raster base — and the difference between
    // them was the sub-pixel W/H/X/Y drift the numeric readback had to dodge.
    // ShapeLayerUpdater::rasterTransformForShape and shapegeom::naturalBase are
    // now the same computation, so the drift is gone and one frame serves both
    // the canvas box and the Properties fields.
    return objbounds::ndcFrame(node, documentSize, objbounds::kUiBBox);
}

QPointF TransformController::screenToCanvasNdc(
    const QPointF& screenPos,
    float zoom, const QPointF& panOffset,
    const QPointF& canvasHalfExtents,
    const QSize& viewportSize)
{
    float ndcX = 2.0f * static_cast<float>(screenPos.x()) / viewportSize.width() - 1.0f;
    float ndcY = 1.0f - 2.0f * static_cast<float>(screenPos.y()) / viewportSize.height();

    float invZoom = 1.0f / zoom;
    float docNdcX = (ndcX - panOffset.x()) * invZoom;
    float docNdcY = (ndcY - panOffset.y()) * invZoom;

    float canvasNdcX = docNdcX / canvasHalfExtents.x();
    float canvasNdcY = docNdcY / canvasHalfExtents.y();

    return {canvasNdcX, canvasNdcY};
}

QPointF TransformController::canvasNdcToScreen(
    const QPointF& canvasNdc,
    float zoom, const QPointF& panOffset,
    const QPointF& canvasHalfExtents,
    const QSize& viewportSize)
{
    float docNdcX = canvasNdc.x() * canvasHalfExtents.x();
    float docNdcY = canvasNdc.y() * canvasHalfExtents.y();

    float ndcX = docNdcX * zoom + panOffset.x();
    float ndcY = docNdcY * zoom + panOffset.y();

    float screenX = (ndcX + 1.0f) * 0.5f * viewportSize.width();
    float screenY = (1.0f - ndcY) * 0.5f * viewportSize.height();

    return {screenX, screenY};
}

HandlePosition TransformController::handleAt(
    const QPointF& screenPos,
    const QPolygonF& cornersScreen,
    const QSize& viewportSize,
    float handlePixelSize)
{
    if (cornersScreen.size() < 4) return HandlePosition::None;

    const QPolygonF controlCorners = paddedScreenCorners(
        cornersScreen, viewportSize);

    float hwNdc = handlePixelSize / viewportSize.width() * 2.0f;
    float hhNdc = handlePixelSize / viewportSize.height() * 2.0f;
    float maxDist = std::max(hwNdc, hhNdc);

    // 8 handle positions in screen NDC:
    // indices 0-3: corners TL, TR, BR, BL
    // indices 4-7: edge midpoints Top, Right, Bottom, Left
    QPointF handles[8];
    handles[0] = controlCorners[0]; // TL
    handles[1] = controlCorners[1]; // TR
    handles[2] = controlCorners[2]; // BR
    handles[3] = controlCorners[3]; // BL
    handles[4] = (controlCorners[0] + controlCorners[1]) * 0.5; // Top
    handles[5] = (controlCorners[1] + controlCorners[2]) * 0.5; // Right
    handles[6] = (controlCorners[2] + controlCorners[3]) * 0.5; // Bottom
    handles[7] = (controlCorners[3] + controlCorners[0]) * 0.5; // Left

    // Convert screenPos to screen NDC
    float ndcX = 2.0f * static_cast<float>(screenPos.x()) / viewportSize.width() - 1.0f;
    float ndcY = 1.0f - 2.0f * static_cast<float>(screenPos.y()) / viewportSize.height();
    QPointF mouseNdc(ndcX, ndcY);

    // Corner handles
    static constexpr int cornerToHandle[] = {
        static_cast<int>(HandlePosition::TopLeft),
        static_cast<int>(HandlePosition::TopRight),
        static_cast<int>(HandlePosition::BottomRight),
        static_cast<int>(HandlePosition::BottomLeft)
    };

    // Edge handles
    static constexpr int edgeToHandle[] = {
        static_cast<int>(HandlePosition::Top),
        static_cast<int>(HandlePosition::Right),
        static_cast<int>(HandlePosition::Bottom),
        static_cast<int>(HandlePosition::Left)
    };

    // Check corners first (higher priority)
    for (int i = 0; i < 4; ++i) {
        QPointF d = mouseNdc - handles[i];
        if (std::abs(d.x()) <= hwNdc && std::abs(d.y()) <= hhNdc)
            return static_cast<HandlePosition>(cornerToHandle[i]);
    }

    // Then edges
    for (int i = 0; i < 4; ++i) {
        QPointF d = mouseNdc - handles[4 + i];
        if (std::abs(d.x()) <= hwNdc && std::abs(d.y()) <= hhNdc)
            return static_cast<HandlePosition>(edgeToHandle[i]);
    }

    // Check if inside body
    if (controlCorners.containsPoint(mouseNdc, Qt::OddEvenFill))
        return HandlePosition::Center;

    return HandlePosition::None;
}

QTransform TransformController::updateResize(
    const TransformState& state,
    const QPointF& currentMouseScreen,
    float zoom, const QPointF& panOffset,
    const QPointF& canvasHalfExtents,
    const QSize& viewportSize,
    Qt::KeyboardModifiers modifiers)
{
    float hx = 0, hy = 0;
    switch (state.activeHandle) {
    case HandlePosition::TopLeft:      hx = -1; hy = -1; break;
    case HandlePosition::Top:          hx =  0; hy = -1; break;
    case HandlePosition::TopRight:     hx =  1; hy = -1; break;
    case HandlePosition::Right:        hx =  1; hy =  0; break;
    case HandlePosition::BottomRight:  hx =  1; hy =  1; break;
    case HandlePosition::Bottom:       hx =  0; hy =  1; break;
    case HandlePosition::BottomLeft:   hx = -1; hy =  1; break;
    case HandlePosition::Left:         hx = -1; hy =  0; break;
    default: return state.startTransform;
    }

    QPointF mouseCanvas = screenToCanvasNdc(currentMouseScreen, zoom, panOffset,
                                             canvasHalfExtents, viewportSize);
    const QPointF metric = visualMetric(canvasHalfExtents, viewportSize);
    QPointF mouseVisual(mouseCanvas.x() * metric.x(),
                        mouseCanvas.y() * metric.y());
    float a = state.rotation;
    float c = std::cos(a);
    float s = std::sin(a);
    bool altCenter = modifiers & Qt::AltModifier;

    QPointF refPoint = altCenter ? state.center : state.anchorCanvas;
    QPointF handleDelta = mouseVisual - refPoint;

    // Rotate delta into layer local space
    float localDx = handleDelta.x() * c + handleDelta.y() * s;
    float localDy = -handleDelta.x() * s + handleDelta.y() * c;
    const float paddingVisual = 2.0f * kFramePaddingPx / std::max(zoom, 0.01f);
    if (hx != 0.0f)
        localDx -= paddingVisual * hx;
    if (hy != 0.0f)
        localDy -= paddingVisual * hy;

    float newHw = state.startHw;
    float newHh = state.startHh;

    // On a sheared frame the two unrotated axes are no longer independent: a
    // point's x is `u·hw + v·shear·hh`. Subtracting the Y axis' lean leaves a
    // delta that measures the X axis alone, so the rest of this function is
    // the same arithmetic it always was.
    const float shearLean = state.shear * localDy;
    localDx -= shearLean;

    auto clampNonZero = [](float v) -> float {
        if (std::abs(v) < 0.001f)
            return (v >= 0.0f) ? 0.001f : -0.001f;
        return v;
    };

    const float divisor = altCenter ? 1.0f : 2.0f;
    if (hx != 0)
        newHw = clampNonZero(localDx / (divisor * hx));
    if (hy != 0)
        newHh = clampNonZero(localDy / (divisor * hy));

    // Default: maintain aspect ratio. Shift = free transform.
    //
    // Project the cursor onto the fixed anchor→corner diagonal and scale both
    // dimensions by that single factor, rather than picking whichever of
    // width/height changed more and deriving the other from it. The old
    // max-delta selection flipped the driving axis mid-drag; each flip snapped
    // the layer between two sizes (newHw/startHw vs newHh/startHh applied to
    // both axes) and the snap grew with drag distance — the "jumps from small
    // to big on large drags" bug. A projection is continuous, so the scale
    // tracks the cursor smoothly. On the diagonal it reduces to the
    // unconstrained scale; off it, it picks the nearest aspect-locked size.
    if (!(modifiers & Qt::ShiftModifier)) {
        const float refVx = divisor * hx * state.startHw;
        const float refVy = divisor * hy * state.startHh;
        const float denom = refVx * refVx + refVy * refVy;
        if (denom > 1e-12f) {
            const float k = (localDx * refVx + localDy * refVy) / denom;
            newHw = clampNonZero(state.startHw * k);
            newHh = clampNonZero(state.startHh * k);
        }
    }

    if (modifiers & Qt::ControlModifier) {
        float step = 0.05f;
        newHw = std::round(newHw / step) * step;
        newHh = std::round(newHh / step) * step;
    }

    // Prevent zero-crossing singularity (but allow negative = flip)
    newHw = clampNonZero(newHw);
    newHh = clampNonZero(newHh);

    QPointF newCenter;
    if (altCenter) {
        newCenter = state.center;
    } else {
        const float cornerX = newHw * hx + state.shear * newHh * hy;
        const float cornerY = newHh * hy;
        newCenter = refPoint + QPointF(c * cornerX - s * cornerY,
                                        s * cornerX + c * cornerY);
    }

    return composeVisual(newHw, newHh, newCenter, a,
                         canvasHalfExtents, viewportSize, state.shear);
}

QTransform TransformController::updateRotate(
    const TransformState& state,
    const QPointF& currentMouseScreen,
    float zoom, const QPointF& panOffset,
    const QPointF& canvasHalfExtents,
    const QSize& viewportSize,
    Qt::KeyboardModifiers modifiers)
{
    QPointF mouseCanvas = screenToCanvasNdc(currentMouseScreen, zoom, panOffset,
                                             canvasHalfExtents, viewportSize);
    QPointF startCanvas = screenToCanvasNdc(state.startMouseScreen, zoom, panOffset,
                                             canvasHalfExtents, viewportSize);

    const QPointF metric = visualMetric(canvasHalfExtents, viewportSize);
    QPointF centerScaled = state.center;
    QPointF mouseScaled(mouseCanvas.x() * metric.x(),
                        mouseCanvas.y() * metric.y());
    QPointF startScaled(startCanvas.x() * metric.x(),
                        startCanvas.y() * metric.y());

    QPointF d = mouseScaled - centerScaled;
    QPointF startD = startScaled - centerScaled;
    float angle = std::atan2(d.y(), d.x());
    float startAngle = std::atan2(startD.y(), startD.x());

    float deltaAngle = angle - startAngle;

    if (modifiers & Qt::ShiftModifier) {
        float snapDeg = 15.0f;
        float snapRad = snapDeg * M_PI / 180.0f;
        deltaAngle = std::round(deltaAngle / snapRad) * snapRad;
    }

    return composeVisual(state.startHw, state.startHh,
                         state.center, state.rotation + deltaAngle,
                         canvasHalfExtents, viewportSize, state.shear);
}

QTransform TransformController::updateShear(
    const TransformState& state,
    const QPointF& currentMouseScreen,
    float zoom, const QPointF& panOffset,
    const QPointF& canvasHalfExtents,
    const QSize& viewportSize,
    Qt::KeyboardModifiers modifiers)
{
    // Which local axis the grabbed edge is constant along. Top/Bottom sit on
    // local y = ∓1 and slide in x (a horizontal shear); Left/Right sit on
    // local x = ∓1 and slide in y.
    bool horizontal = true;
    float h = 0.0f;
    switch (state.activeHandle) {
    case HandlePosition::Top:    horizontal = true;  h = -1.0f; break;
    case HandlePosition::Bottom: horizontal = true;  h =  1.0f; break;
    case HandlePosition::Left:   horizontal = false; h = -1.0f; break;
    case HandlePosition::Right:  horizontal = false; h =  1.0f; break;
    default: return state.startTransform;
    }

    const QTransform startFrame = composeVisual(
        state.startHw, state.startHh, state.center, state.rotation,
        canvasHalfExtents, viewportSize, state.shear);

    // Everything below is in the frame's own unit-quad space, where a shear is
    // one number and the padding is a plain offset — the rotation, the flip and
    // any shear already on the frame are carried by startFrame itself.
    const QPointF mouseCanvas = screenToCanvasNdc(currentMouseScreen, zoom, panOffset,
                                                   canvasHalfExtents, viewportSize);

    // The handle is drawn on the PADDED frame, so that — not the object's own
    // edge — is the lever the drag acts on.
    const float extent = horizontal ? state.startHh : state.startHw;
    const float paddingVisual = 2.0f * kFramePaddingPx / std::max(zoom, 0.01f);
    const float grabbed = h * (1.0f + paddingVisual / std::max(1e-6f, std::abs(extent)));
    // The line held fixed: the object's opposite edge by default, its centre
    // with Alt.
    const float pivot = (modifiers & Qt::AltModifier) ? 0.0f : -h;

    const double lever = grabbed - pivot;
    if (std::abs(lever) < 1e-9)
        return state.startTransform;

    // A shear slides the grabbed handle along ONE direction — the frame's own
    // X axis for a horizontal shear, its Y axis for a vertical one — so how far
    // to slide is the pointer PROJECTED onto that axis, measured from where the
    // handle starts. Reading the pointer's own local coordinate instead would
    // measure it on the pointer's row rather than the handle's, and on a frame
    // that already leans those two rows are a shear apart: the handle would
    // trail the pointer by the lean across the padding.
    const QPointF origin = startFrame.map(QPointF(0.0, 0.0));
    const QPointF axis = horizontal ? startFrame.map(QPointF(1.0, 0.0)) - origin
                                    : startFrame.map(QPointF(0.0, 1.0)) - origin;
    const double axisLengthSq = axis.x() * axis.x() + axis.y() * axis.y();
    if (axisLengthSq < 1e-18)
        return state.startTransform;

    const QPointF handleStart = horizontal ? startFrame.map(QPointF(0.0, grabbed))
                                           : startFrame.map(QPointF(grabbed, 0.0));
    const QPointF reach = mouseCanvas - handleStart;
    const double slide = (reach.x() * axis.x() + reach.y() * axis.y()) / axisLengthSq;

    double k = slide / lever;

    // Snapping and the safety clamp are both stated as the ANGLE the user sees,
    // which is the local shear scaled by the frame's aspect — k alone means
    // nothing on a frame that is not square.
    const double aspect = horizontal
        ? std::abs(state.startHw) / std::max(1e-9f, std::abs(state.startHh))
        : std::abs(state.startHh) / std::max(1e-9f, std::abs(state.startHw));
    double angle = std::atan(k * aspect);
    if (modifiers & Qt::ShiftModifier) {
        const double step = 15.0 * M_PI / 180.0;
        angle = std::round(angle / step) * step;
    }
    const double limit = 85.0 * M_PI / 180.0;
    angle = std::clamp(angle, -limit, limit);
    k = std::tan(angle) / std::max(1e-9, aspect);

    // x += k·(y − pivot) for a horizontal shear, y += k·(x − pivot) for a
    // vertical one — in local space, then conjugated out by the start frame.
    const QTransform localShear = horizontal
        ? QTransform(1.0, 0.0, k, 1.0, -k * pivot, 0.0)
        : QTransform(1.0, k, 0.0, 1.0, 0.0, -k * pivot);
    return localShear * startFrame;
}

bool TransformController::handleIsCorner(HandlePosition handle)
{
    switch (handle) {
    case HandlePosition::TopLeft:
    case HandlePosition::TopRight:
    case HandlePosition::BottomRight:
    case HandlePosition::BottomLeft:
        return true;
    default:
        return false;
    }
}

// Index of the corner sharing an edge with `cornerIndex`, on the same
// horizontal edge (top edge couples TL↔TR, bottom edge couples BL↔BR).
static int horizontalNeighbor(int cornerIndex)
{
    switch (cornerIndex) {
    case 0: return 1; // TL ↔ TR
    case 1: return 0; // TR ↔ TL
    case 2: return 3; // BR ↔ BL
    default: return 2; // BL ↔ BR
    }
}

// Index of the corner sharing a vertical edge (left edge couples TL↔BL,
// right edge couples TR↔BR).
static int verticalNeighbor(int cornerIndex)
{
    switch (cornerIndex) {
    case 0: return 3; // TL ↔ BL
    case 3: return 0; // BL ↔ TL
    case 1: return 2; // TR ↔ BR
    default: return 1; // BR ↔ TR
    }
}

TransformQuad TransformController::distortDragCorner(
    const TransformQuad& startQuad,
    int cornerIndex,
    const QPointF& startCorner,
    const QPointF& currentMouse,
    bool constrainAxis)
{
    QPointF delta = currentMouse - startCorner;
    if (constrainAxis) {
        if (std::abs(delta.x()) >= std::abs(delta.y()))
            delta.setY(0.0);
        else
            delta.setX(0.0);
    }

    TransformQuad q = startQuad;
    q[cornerIndex] = startQuad[cornerIndex] + delta;
    return q;
}

TransformQuad TransformController::perspectiveDragCorner(
    const TransformQuad& startQuad,
    int cornerIndex,
    const QPointF& startCorner,
    const QPointF& currentMouse,
    bool forceAxis,
    bool axisIsHorizontal)
{
    QPointF delta = currentMouse - startCorner;

    const bool horizontal = forceAxis ? axisIsHorizontal
                                      : (std::abs(delta.x()) >= std::abs(delta.y()));

    TransformQuad q = startQuad;

    if (horizontal) {
        // Move this corner's x by deltaX; the same-edge horizontal neighbour
        // moves by the opposite amount (top/bottom narrows or widens). The
        // opposite edge stays fixed.
        const int neighbor = horizontalNeighbor(cornerIndex);
        q[cornerIndex].setX(startQuad[cornerIndex].x() + delta.x());
        q[neighbor].setX(startQuad[neighbor].x() - delta.x());
    } else {
        // Move this corner's y by deltaY; the same-edge vertical neighbour moves
        // by the opposite amount (left/right narrows or widens).
        const int neighbor = verticalNeighbor(cornerIndex);
        q[cornerIndex].setY(startQuad[cornerIndex].y() + delta.y());
        q[neighbor].setY(startQuad[neighbor].y() - delta.y());
    }

    return q;
}

QCursor TransformController::cursorForHandle(HandlePosition handle,
                                             HandleMode mode)
{
    if (mode == HandleMode::Rotate) {
        switch (handle) {
        case HandlePosition::TopLeft:
        case HandlePosition::TopRight:
        case HandlePosition::BottomRight:
        case HandlePosition::BottomLeft:
            return cursorutils::rotateCursor();
        case HandlePosition::Top:
        case HandlePosition::Bottom:
            return cursorutils::shearCursor(true);
        case HandlePosition::Left:
        case HandlePosition::Right:
            return cursorutils::shearCursor(false);
        case HandlePosition::Center:
            return cursorutils::moveCursor();
        default:
            return QCursor(Qt::ArrowCursor);
        }
    }

    switch (handle) {
    case HandlePosition::TopLeft:
    case HandlePosition::BottomRight:
        return QCursor(Qt::SizeFDiagCursor);
    case HandlePosition::TopRight:
    case HandlePosition::BottomLeft:
        return QCursor(Qt::SizeBDiagCursor);
    case HandlePosition::Top:
    case HandlePosition::Bottom:
        return QCursor(Qt::SizeVerCursor);
    case HandlePosition::Left:
    case HandlePosition::Right:
        return QCursor(Qt::SizeHorCursor);
    case HandlePosition::Center:
        return cursorutils::moveCursor();
    default:
        return QCursor(Qt::ArrowCursor);
    }
}

QTransform TransformController::groupFrameTransform(const LayerTreeNode* group,
                                                     const QSize& documentSize,
                                                     bool* ok)
{
    if (ok) *ok = false;
    if (!group) return {};

    const QTransform accum = group->accumulatedTransform();
    bool invertible = false;
    const QTransform accumInv = accum.inverted(&invertible);
    if (!invertible) return {};

    // AABB of every visible leaf descendant, expressed in the group's LOCAL
    // space (world corners mapped back through the group's accumulated
    // transform). This local box is invariant while only the group node's
    // transform changes, so mapping it back out by `accum` produces a frame
    // that rotates/scales with the group and always matches the children — no
    // cache, no staleness.
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    bool any = false;
    std::function<void(const LayerTreeNode*)> visit = [&](const LayerTreeNode* n) {
        if (!n || !n->visible) return;
        if (n->type == LayerTreeNode::Type::Layer && n->layer) {
            const QPolygonF wc = cornersFromNode(n, documentSize);
            for (const QPointF& cp : wc) {
                const QPointF lp = accumInv.map(cp);
                minX = std::min(minX, static_cast<float>(lp.x()));
                maxX = std::max(maxX, static_cast<float>(lp.x()));
                minY = std::min(minY, static_cast<float>(lp.y()));
                maxY = std::max(maxY, static_cast<float>(lp.y()));
                any = true;
            }
            return;
        }
        for (const auto& child : n->children)
            visit(child.get());
    };
    visit(group);
    if (!any) return {};

    const float lhw = (maxX - minX) * 0.5f;
    const float lhh = (maxY - minY) * 0.5f;
    const QPointF lc((minX + maxX) * 0.5, (minY + maxY) * 0.5);
    if (ok) *ok = true;
    // Local-frame (unit square -> local AABB) then out to world via accum.
    return compose(lhw, lhh, lc, 0.0f) * accum;
}

QTransform TransformController::selectionFrameTransform(
    const std::vector<LayerTreeNode*>& nodes, const QSize& documentSize, bool* ok)
{
    if (ok) *ok = false;

    // World-space AABB over the whole set. Axis-aligned and unrotated by
    // construction: a multi-selection has no single orientation to inherit,
    // so the composite entity's frame is the upright box around everything —
    // which is also what the canvas draws for a multi-selection.
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    bool any = false;
    for (const LayerTreeNode* node : nodes) {
        if (!node || !node->visible) continue;
        QPolygonF corners;
        if (node->type == LayerTreeNode::Type::Group) {
            bool groupOk = false;
            const QTransform frame = groupFrameTransform(node, documentSize, &groupOk);
            if (!groupOk) continue;
            corners = cornersFromTransform(frame);
        } else if (node->layer) {
            corners = cornersFromNode(node, documentSize);
        } else {
            continue;
        }
        for (const QPointF& cp : corners) {
            minX = std::min(minX, static_cast<float>(cp.x()));
            maxX = std::max(maxX, static_cast<float>(cp.x()));
            minY = std::min(minY, static_cast<float>(cp.y()));
            maxY = std::max(maxY, static_cast<float>(cp.y()));
            any = true;
        }
    }
    if (!any) return {};

    if (ok) *ok = true;
    return compose((maxX - minX) * 0.5f, (maxY - minY) * 0.5f,
                   QPointF((minX + maxX) * 0.5, (minY + maxY) * 0.5), 0.0f);
}
