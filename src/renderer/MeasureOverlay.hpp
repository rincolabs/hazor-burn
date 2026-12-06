#pragma once

#include <QPointF>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <vector>

// Everything the Measure tool draws, already projected to SCREEN pixels.
//
// Screen and not document coordinates because the two change on different
// clocks: this overlay is re-projected every frame so the probe tracks zoom
// and pan, while the MEASUREMENT behind it (which walks the document's
// geometry looking for crossings) changes only when an endpoint actually
// moves. Handing the overlay finished screen geometry is what keeps a pan
// from re-solving intersections — see CanvasView::updateMeasureOverlay.
struct MeasureDrawData {
    bool hasProbe = false;
    QPointF start;
    QPointF end;
    // The drag is over, so the ends are now grab handles rather than a
    // rubber band. Drawn as rings only then, because a handle under the
    // cursor mid-drag is noise.
    bool showKnots = false;

    std::vector<QPointF> crossings;

    struct Label {
        QString text;
        QPointF anchor;
        // Screen degrees. Span labels ride ALONG the probe, so a diagonal
        // measurement reads as one line of text instead of a staircase of
        // horizontal tags fighting the line they annotate.
        double angleDeg = 0.0;
        // The total length / length-between reading, as against a per-gap
        // one. Drawn heavier because it is the number the user came for.
        bool emphasis = false;
    };
    std::vector<Label> labels;

    // The right-angle triangle under the probe, for reading off dX and dY.
    bool hasDeltas = false;
    QPointF deltaCorner;

    bool hasAngle = false;
    double angleDeg = 0.0;

    // The hover read-out: what sits under the cursor when nothing is being
    // dragged. Empty while a probe is being drawn.
    QStringList infoLines;
    QPointF infoAnchor;
};

class MeasureOverlay : public QWidget {
public:
    explicit MeasureOverlay(QWidget* parent = nullptr);

    void setData(const MeasureDrawData& data);
    void clear();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void drawProbe(QPainter& painter) const;
    void drawCrossings(QPainter& painter) const;
    void drawDeltas(QPainter& painter) const;
    void drawAngle(QPainter& painter) const;
    void drawLabels(QPainter& painter) const;
    void drawInfoBox(QPainter& painter) const;

    MeasureDrawData m_data;
};
