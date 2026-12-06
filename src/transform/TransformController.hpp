#pragma once

#include "TransformTypes.hpp"
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QPolygonF>
#include <QTransform>
#include <QCursor>
#include <Qt>

#include <vector>

class Layer;
class LayerTreeNode;
class QTransform;

class TransformController {
public:
    static constexpr float kFramePaddingPx = 20.0f;

    // `shear` is the tilt of the frame's Y axis away from perpendicular, as a
    // tangent (0 for every unsheared frame). Optional on the way out and
    // defaulted on the way in, so callers that cannot produce one keep their
    // old behaviour — but any caller that decomposes a frame, edits part of it
    // and composes it back MUST carry it, or the edit silently un-shears the
    // object.
    static void decompose(const QTransform& t, float& hw, float& hh,
                          QPointF& center, float& rotation,
                          float* shear = nullptr);
    static QTransform compose(float hw, float hh,
                              const QPointF& center, float rotation,
                              float shear = 0.0f);
    static void decomposeVisual(const QTransform& t,
                                const QPointF& canvasHalfExtents,
                                const QSize& viewportSize,
                                float& hw, float& hh,
                                QPointF& center, float& rotation,
                                float* shear = nullptr);
    static QTransform composeVisual(float hw, float hh,
                                    const QPointF& center, float rotation,
                                    const QPointF& canvasHalfExtents,
                                    const QSize& viewportSize,
                                    float shear = 0.0f);

    static QPolygonF cornersFromTransform(const QTransform& t);
    static QPolygonF cornersFromTransformAndBounds(const QTransform& t,
                                                   const QRectF& localPixelBounds,
                                                   const QSizeF& baseSize);
    static QPolygonF cornersFromNode(const LayerTreeNode* node,
                                     const QSize& documentSize);

    // Expands an oriented transform frame by a fixed screen-space distance.
    static QPolygonF paddedScreenCorners(const QPolygonF& cornersScreenNdc,
                                         const QSize& viewportSize,
                                         float paddingPx = kFramePaddingPx);

    // World-space frame whose unit quad (-1..1) maps exactly to the node's
    // rendered box: the path's extent for shape layers, the content-bounds
    // sub-rect for raster ones, the full accumulated frame otherwise.
    // Resize/rotate start frames must use this (not the raw
    // accumulatedTransform) so the gesture anchor sits on the visible box
    // corner — otherwise sparsely-painted layers (whose content is a fraction
    // of the full base) jump on the first drag frame.
    //
    // `documentSize` is not optional: a shape layer's placement is measured
    // against a natural base of rasterPx/docPx (shape/ShapeNodeGeometry.hpp),
    // so a frame derived without it can only approximate the committed one.
    // This used to be two overloads — the approximating one for the canvas box
    // and an exact one for the numeric readback — and the gap between them was
    // visible as W/H/X/Y twitching on commit. The box is objbounds' answer now
    // (transform/ObjectBounds.hpp); this function only orients it.
    static QTransform visualFrameForNode(const LayerTreeNode* node,
                                         const QSize& documentSize);

    // A Group's frame: the AABB of every visible leaf descendant, measured in
    // the group's OWN local space and mapped back out by its accumulated
    // transform. That makes the frame rotate and scale with the group while
    // always hugging the children, with no cache to go stale.
    //
    // visualFrameForNode() cannot answer this: a Group has no `layer`, so it
    // falls back to the raw accumulated transform — the whole canvas quad for
    // a group whose own transform is identity. Lives here rather than on
    // CanvasView because the Properties panel needs the same number the canvas
    // box shows, and two derivations of "how big is this group" would be two
    // chances to disagree.
    static QTransform groupFrameTransform(const LayerTreeNode* group,
                                          const QSize& documentSize,
                                          bool* ok = nullptr);

    // The frame covering a whole multi-selection, as one composite entity:
    // the AABB of each node's own visual frame, axis-aligned in world NDC.
    // `ok` is false when nothing in the list has usable bounds.
    static QTransform selectionFrameTransform(const std::vector<LayerTreeNode*>& nodes,
                                              const QSize& documentSize,
                                              bool* ok = nullptr);

    // handlePixelSize is the hit-test half-extent in screen pixels around each
    // handle (kept larger than the ~5px drawn radius so handles are easy to grab).
    static HandlePosition handleAt(const QPointF& screenPos,
                                    const QPolygonF& cornersScreen,
                                    const QSize& viewportSize,
                                    float handlePixelSize = 14.0f);

    static QPointF screenToCanvasNdc(const QPointF& screenPos,
                                      float zoom, const QPointF& panOffset,
                                      const QPointF& canvasHalfExtents,
                                      const QSize& viewportSize);

    static QPointF canvasNdcToScreen(const QPointF& canvasNdc,
                                      float zoom, const QPointF& panOffset,
                                      const QPointF& canvasHalfExtents,
                                      const QSize& viewportSize);

    static QTransform updateResize(const TransformState& state,
                                    const QPointF& currentMouseScreen,
                                    float zoom, const QPointF& panOffset,
                                    const QPointF& canvasHalfExtents,
                                    const QSize& viewportSize,
                                    Qt::KeyboardModifiers modifiers);

    static QTransform updateRotate(const TransformState& state,
                                    const QPointF& currentMouseScreen,
                                    float zoom, const QPointF& panOffset,
                                    const QPointF& canvasHalfExtents,
                                    const QSize& viewportSize,
                                    Qt::KeyboardModifiers modifiers);

    // Shear: a side handle slides its own edge along itself, leaving the
    // opposite edge of the object planted (Alt pivots about the frame centre
    // instead, the same way Alt does for a resize). Shift snaps the skew angle
    // to 15°, as it does for a rotation.
    static QTransform updateShear(const TransformState& state,
                                   const QPointF& currentMouseScreen,
                                   float zoom, const QPointF& panOffset,
                                   const QPointF& canvasHalfExtents,
                                   const QSize& viewportSize,
                                   Qt::KeyboardModifiers modifiers);

    static bool handleIsCorner(HandlePosition handle);

    static QCursor cursorForHandle(HandlePosition handle,
                                   HandleMode mode = HandleMode::Scale);

    // ── Distort / Perspective quad editing ──────────────────────
    // All quad points are in document-pixel space.

    // Distort: move a single corner freely, the other three stay put.
    // When constrainAxis is set, the moved corner is locked to the dominant
    // axis (horizontal/vertical) relative to its original position.
    static TransformQuad distortDragCorner(const TransformQuad& startQuad,
                                           int cornerIndex,
                                           const QPointF& startCorner,
                                           const QPointF& currentMouse,
                                           bool constrainAxis);

    // Perspective: dragging one corner moves the adjacent corner on the same
    // edge in mirrored fashion (coupled trapezoid). The opposite edge stays
    // fixed. The dominant drag axis decides horizontal vs vertical perspective.
    // forceAxis (Shift) keeps using axisIsHorizontal instead of recomputing it.
    static TransformQuad perspectiveDragCorner(const TransformQuad& startQuad,
                                               int cornerIndex,
                                               const QPointF& startCorner,
                                               const QPointF& currentMouse,
                                               bool forceAxis,
                                               bool axisIsHorizontal);
};
