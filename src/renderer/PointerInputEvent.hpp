#pragma once

#include <QPointF>
#include <Qt>

// Unified pointer-input layer.
//
// Mouse, tablet pen, tablet eraser and (future) touch all enter through their
// own native Qt handlers (mousePressEvent / tabletEvent / ...), but every one of
// them is normalised into a single PointerInputEvent before it reaches any
// tool, so the cursor and the tool read from the *same* normalised position:
// the pen does not rely on the synthetic QMouseEvent the OS may emit.
//
// The pen SENSOR fields below (pressure, tilt, rotation) have no consumer since
// the brush engine was removed; they are kept because they cost nothing, are
// what the tablet handlers already produce, and are the reason this layer
// exists rather than reading QMouseEvent directly.
//
// See tmp/feature-tablet-input.md for the full design.

enum class PointerSource {
    Mouse,
    TabletPen,
    TabletEraser,
    Touch,
    Unknown
};

enum class PointerPhase {
    Enter,    // proximity in / cursor entered the canvas
    Leave,    // proximity out / cursor left the canvas
    Hover,    // moving without a button / pen hovering above the tablet
    Press,    // button down / pen touched the tablet
    Move,     // moving with a button / pen dragging on the tablet
    Release,  // button up / pen lifted
    Cancel    // gesture aborted
};

struct PointerInputEvent {
    PointerSource source = PointerSource::Unknown;
    PointerPhase phase = PointerPhase::Hover;

    // Coordinates. widgetPos/globalPos come straight from the Qt event; canvasPos
    // (document pixels) and imagePos (active-layer local pixels) are filled in by
    // CanvasView using its single coordinate-conversion path so zoom/pan/HiDPI are
    // handled in exactly one place. Never mix globalPos with widget-local logic
    // without going back through that conversion.
    QPointF widgetPos;     // widget-local pixels (Qt logical, pre-DPR)
    QPointF globalPos;     // screen-global pixels
    QPointF canvasPos;     // document pixels (filled by CanvasView)
    QPointF imagePos;      // active-layer local pixels (filled by CanvasView)

    Qt::MouseButtons buttons = Qt::NoButton;
    Qt::MouseButton button = Qt::NoButton;
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;

    // Pen sensors. Defaults are safe for a plain mouse / unsupported hardware so a
    // missing sensor never breaks a stroke.
    double pressure = 1.0;
    double tangentialPressure = 0.0;
    double xTilt = 0.0;
    double yTilt = 0.0;
    double rotation = 0.0;

    qint64 timestamp = 0;

    bool isPrimary = true;
    bool isHovering = false;   // pen above tablet / mouse moving with no button
    bool isDrawing = false;    // pen touching / left button held
    bool isEraser = false;     // tablet eraser tip

    bool isTablet() const {
        return source == PointerSource::TabletPen
            || source == PointerSource::TabletEraser;
    }
};
