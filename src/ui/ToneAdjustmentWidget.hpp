#pragma once

#include <QString>
#include <QVariantMap>
#include <QWidget>

#include <vector>

class QLabel;
class QVBoxLayout;
class AdjustmentPanelBar;
class ImageAdjustSlider;
class ImageController;

// ── Tone adjustment editor (Exposure / Brightness / Contrast / Levels) ──────
// One editor for the four adjustments whose whole model is a short list of
// scalars (adjustspec::params): the controls are built from that table rather
// than hand-written per type, so a new scalar adjustment needs a table entry
// and nothing here.
//
// Same controller contract as CurvesEditorWidget and the other adjustment
// panels: live, undo-less updates while dragging and one
// AdjustmentParamsCommand per committed gesture.
class ToneAdjustmentWidget : public QWidget {
    Q_OBJECT
public:
    explicit ToneAdjustmentWidget(QWidget* parent = nullptr);

    void setController(ImageController* ctrl);

    // Binds the editor to the adjustment at `flatIndex`, rebuilding its rows
    // for that adjustment's type. Pass -1 to detach.
    void showNode(int flatIndex);
    int currentFlatIndex() const { return m_flatIndex; }

    // True when this editor can edit `adjustmentType` at all -- the dispatch
    // in MainWindow asks before routing a node here.
    static bool handles(const QString& adjustmentType);

private:
    void rebuildRows(const QString& adjustmentType);
    void reloadFromNode();
    void applyLive();
    void commit(const QString& label);
    void onReset();

    ImageController* m_ctrl = nullptr;
    int m_flatIndex = -1;
    QString m_type;
    QVariantMap m_params;      // authoritative working copy
    QVariantMap m_gestureBefore;
    bool m_loading = false;

    QLabel* m_titleLabel = nullptr;
    QVBoxLayout* m_rowsLayout = nullptr;
    std::vector<std::pair<QString, ImageAdjustSlider*>> m_rows;
    AdjustmentPanelBar* m_bar = nullptr;
};
