#pragma once

#include <QPointF>
#include <QString>
#include <QStringList>
#include <QWidget>

// Everything the Go To Position tool draws, already projected to SCREEN
// pixels. Same division of labour as MeasureOverlay: the canvas owns the
// work-space point, this widget owns the picture of it, so a zoom or a pan
// re-projects without the tool re-deciding anything.
struct GoToPositionDrawData {
    // Where the head would be sent if the user clicked now.
    bool hasAim = false;
    QPointF aim;
    // The click will NOT move the head (no machine, not connected, a job owns
    // the channel, the point is off the usable bed). Drawn in the warning
    // colour and labelled with the reason, because the difference between
    // "this moves the gantry" and "this does nothing" has to be legible
    // BEFORE the click rather than explained after it.
    bool blocked = false;
    // The last point the head was actually sent to, kept until the tool is
    // left. This canvas does not draw the head itself, so it is the only
    // confirmation the operator gets that the click landed where they aimed.
    bool hasSent = false;
    QPointF sent;
    // The aimed coordinates in work-space mm, then the reason the move is
    // refused or the caution it is honoured in spite of.
    QStringList infoLines;
};

class GoToPositionOverlay : public QWidget {
public:
    explicit GoToPositionOverlay(QWidget* parent = nullptr);

    void setData(const GoToPositionDrawData& data);
    void clear();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    // A ring the exact target pixel stays visible through. The aim gets the
    // ring alone, because the cross cursor is already drawn through it and a
    // second set of arms would only thicken the clutter the operator is
    // trying to aim past; `sent` adds the ticks and the centre dot, which is
    // what makes the point the head WENT to findable with no cursor on it.
    void drawReticle(QPainter& painter, QPointF at, const QColor& colour, bool sent) const;
    void drawReadout(QPainter& painter) const;

    GoToPositionDrawData m_data;
};
