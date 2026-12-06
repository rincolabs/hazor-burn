#pragma once

#include <QColor>
#include <QSettings>
#include <QString>

enum class GuideOrientation {
    Vertical,
    Horizontal
};

enum class RulerUnit {
    Pixels,
    Percent,
    Inches,
    Centimeters,
    Millimeters
};

struct Guide {
    GuideOrientation orientation = GuideOrientation::Vertical;
    qreal position = 0.0;
    int id = 0;
};

struct RulerSettings {
    bool showRulers = true;
    RulerUnit unit = RulerUnit::Millimeters;
    qreal majorTickSpacing = 100.0;
    int minorTickDivisions = 5;
    int rulerSize = 24;
    bool showMouseIndicator = true;
};

struct GuideSettings {
    bool showGuides = true;
    bool lockGuides = false;
    bool snapToGuides = true;
    QColor guideColor = QColor(76, 141, 255);
    qreal guideOpacity = 0.75;
};

// The toggles SnapEngine reads. `toleranceScreenPx` is a SCREEN distance on
// purpose: a document-space tolerance would make snapping irresistible when
// zoomed in and unreachable when zoomed out.
struct SnapSettings {
    bool enabled = true;
    bool snapToCanvasBounds = true;
    bool snapToCanvasCenter = true;
    bool snapToGuides = true;
    // Grid and object snapping are independent modes and may both be on; the
    // engine resolves the competition between them by reference type.
    bool snapToGrid = true;
    bool snapToObjects = true;
    // Which references other objects contribute, once snapToObjects is on.
    bool snapToCenters = true;
    bool snapToCorners = true;
    bool snapToEdges = true;
    bool snapToNodes = true;
    bool snapToPaths = true;
    bool snapToIntersections = true;
    qreal toleranceScreenPx = 8.0;
    bool showIndicators = true;

    static constexpr qreal kMinToleranceScreenPx = 2.0;
    static constexpr qreal kMaxToleranceScreenPx = 20.0;
};

struct RulerGuideSettings {
    RulerSettings rulers;
    GuideSettings guides;
    SnapSettings snap;

    static RulerGuideSettings load();
    static void save(const RulerGuideSettings& settings);
};

QString rulerUnitToSettingsValue(RulerUnit unit);
RulerUnit rulerUnitFromSettingsValue(const QString& value);

