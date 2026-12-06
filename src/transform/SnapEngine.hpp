#pragma once

#include "core/GridTypes.hpp"
#include "core/GuideTypes.hpp"

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QVector>

#include <vector>

namespace snaptargets { class SnapTargetIndex; }

enum class SnapAxis {
    X,
    Y
};

// Which kind of reference won a snap. DECLARATION ORDER IS THE PRIORITY: the
// more specific kind wins and distance only breaks ties inside one kind, which
// is what stops grid and object snapping fighting over a drag and what stops a
// cursor between two candidates oscillating between them.
enum class SnapReference {
    Intersection,   // crossing of two paths — a point
    Node,           // a real path anchor — a point
    Corner,         // a bounding-box corner — a point
    Guide,          // an axis
    ObjectEdge,     // an axis
    ObjectCenter,   // an axis
    CanvasBounds,   // an axis
    CanvasCenter,   // an axis
    PathPoint,      // nearest point on a curve — a point, continuous family
    Grid            // an axis
};

struct SnapIndicator {
    SnapAxis axis = SnapAxis::X;
    qreal position = 0.0;            // document coordinate of the snapped axis
    QString label;
    SnapReference reference = SnapReference::Guide;
    // Set only when the snap captured a POINT (corner/node/intersection/
    // curve) — where to draw the marker. An axis snap has only a line.
    bool hasPoint = false;
    QPointF point;
};

struct SnapContext {
    QSizeF documentSize;
    double resolutionDpi = 300.0;
    std::vector<Guide> guides;
    SnapSettings snapSettings;
    GuideSettings guideSettings;
    GridSettings gridSettings;
    // Candidate supply for Snap to Objects. Null disables object references
    // without touching the settings — a gesture that has no index yet.
    const snaptargets::SnapTargetIndex* objects = nullptr;
    qreal screenPixelsPerDocumentX = 1.0;
    qreal screenPixelsPerDocumentY = 1.0;
};

struct SnapResult {
    QPointF adjustedDelta;
    QPointF snapOffset;
    bool snappedX = false;
    bool snappedY = false;
    QVector<SnapIndicator> indicators;

    bool snapped() const { return snappedX || snappedY; }
};

// Which edges/centers of the moving bounds are allowed to snap. Move uses all
// of them; a resize must only snap the edges its active handle drags (otherwise
// the fixed anchor edge can win the snap and the dragged edge never reaches the
// target — "snap sometimes doesn't work" on scale).
struct SnapSources {
    bool left = true;
    bool centerX = true;
    bool right = true;
    bool top = true;
    bool centerY = true;
    bool bottom = true;
};

struct ResizeSnapRequest {
    QRectF bounds;               // current unsnapped document bounds
    QPointF anchorDoc;           // fixed anchor in document pixels
    QPointF handleDoc;           // current unsnapped dragged handle in document pixels
    QRectF startBounds;          // document bounds at resize start (fallback when !axisAligned)
    bool axisAligned = true;     // rotation is a multiple of 90 deg and shear is ~0
    bool proportional = true;    // uniform scale (false = Shift free scale)
};

struct ResizeSnapResult {
    bool snapped = false;
    qreal scaleX = 1.0;          // document-X scale factor about anchorDoc.x()
    qreal scaleY = 1.0;          // document-Y scale factor about anchorDoc.y()
    QVector<SnapIndicator> indicators;
};

class SnapEngine {
public:
    static SnapResult snapMove(const QRectF& movingBounds,
                               const QPointF& proposedDelta,
                               const SnapContext& context);
    static SnapResult snapBounds(const QRectF& movedBounds,
                                 const SnapContext& context,
                                 const SnapSources& sources = {});
    // One free point — shape creation, the pen tool, node editing. Same
    // supply and same priority rule as the box snaps: one resolver, not two.
    static SnapResult snapPoint(const QPointF& documentPoint,
                                const SnapContext& context);
    // Scale-about-anchor correction for an interactive resize. Determines the
    // dragged edge(s) from handleDoc vs anchorDoc (never passive side-handle
    // edges or a flipped anchor), and in uniform scale selects the nearest
    // target along the 1-D scale ray within toleranceScreenPx so scaling
    // stays monotonic and never flickers between competing axes.
    static ResizeSnapResult snapResize(const ResizeSnapRequest& request,
                                       const SnapContext& context);
};
