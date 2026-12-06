#pragma once

#include "trace/ImageTracer.hpp"
#include "trace/TraceParams.hpp"

#include <QDialog>
#include <QFutureWatcher>
#include <QImage>
#include <QPainterPath>
#include <QPixmap>
#include <QRectF>
#include <QSize>
#include <QString>

#include <atomic>
#include <memory>
#include <vector>

class AppCheckBox;
class ImageAdjustSlider;
class ImagePreviewView;
class LayerTreeNode;
class TitleBar;
class ZoomComboBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;
class QToolButton;
class QWidget;

// ── Trace Image ─────────────────────────────────────────────────────────────
// Where a bitmap becomes outlines something can cut: the tracer's controls on
// one side, the result drawn live over the picture it came from on the other.
//
// The window is the Prepare Image one (ImageEditDialog), reused rather than
// reinvented -- same frameless title bar, same pasteboard viewport with pan,
// the same zoom stops, the same debounced preview behind a generation counter
// and a QFutureWatcher. What a trace needs on top of that is the vector
// OVERLAY: The outlines are drawn on
// top of the image while the sliders move, so a threshold is aimed instead of
// guessed.
//
// The dialog touches neither the document nor the node: it reads the object's
// effected pixels once, and on Accept hands back shapes() in that image's own
// pixel space for ImageController::importTracedPaths to place.
class ImageTraceDialog : public QDialog {
    Q_OBJECT
public:
    explicit ImageTraceDialog(const LayerTreeNode& node, QWidget* parent = nullptr);
    ~ImageTraceDialog() override;

    // Meaningful after Accepted, and never empty then -- the Trace button is
    // disabled until there is geometry to hand over.
    const std::vector<trace::TracedShape>& shapes() const { return m_accepted; }
    // The rectangle of the image object's pixel space `shapes` are measured
    // in: the EFFECTED rect, which is what was traced.
    QRectF sourceRectPx() const { return m_sourceRect; }

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    struct TraceResult {
        quint64 generation = 0;
        trace::TraceOutcome outcome;
    };

    void buildTitleBar();
    void buildUi();
    QWidget* buildPreviewToolbar(QWidget* parent);
    QWidget* buildPreviewStatusBar(QWidget* parent);
    QWidget* buildTracePanel(QWidget* parent);
    void applyTheme();

    // ── Controls ──
    void syncControls();
    void updateModeVisibility();
    void readControls();
    void restoreDefaults();

    // ── Preview ──
    void requestTrace();
    void startTrace();
    void traceFinished();
    void applyResult(const TraceResult& result);
    void updateDisplayedImage();
    void refreshStatus();
    // Commits what is on screen: forces a pending trace to finish first, so
    // the geometry placed is the geometry the last slider move produced.
    void commit();

    // ── Zoom ──
    QSize frameSize() const;
    double effectiveZoom() const;
    void setZoom(double zoom);
    void setFitToWindow();
    void zoomStep(int direction);
    void updateZoomControls();

    // The image as the canvas shows it (adjustments and effects baked), read
    // once on the UI thread: computeEffectedImage() writes the node's mutable
    // bake caches, so the worker must never be handed the live node.
    QImage m_source;
    QRectF m_sourceRect;

    trace::TraceParams m_params;
    std::vector<trace::TracedShape> m_shapes;   // what is on screen
    std::vector<trace::TracedShape> m_accepted; // what Accept hands back
    // The overlay, in source pixel coordinates, built once per result: the
    // paths are redrawn on every pan and zoom step and converting them each
    // time is what would make a 20,000-node trace unpannable.
    QPainterPath m_overlay;
    QImage m_bitmap;
    int m_nodeCount = 0;
    int m_contourCount = 0;
    QString m_traceError;

    bool m_showOriginal = false;
    bool m_splitView = false;
    bool m_fitToWindow = true;
    double m_zoom = 1.0;
    bool m_syncing = false;
    quint64 m_traceGeneration = 0;
    quint64 m_shownGeneration = 0;
    // Shared with worker lambdas so superseded traces (and any trace still in
    // flight when the dialog closes) bail out between stages instead of
    // piling up on QThreadPool.
    std::shared_ptr<std::atomic<quint64>> m_latestGeneration =
        std::make_shared<std::atomic<quint64>>(0);

    QFutureWatcher<TraceResult>* m_traceWatcher = nullptr;
    QTimer* m_traceDebounce = nullptr;

    TitleBar* m_titleBar = nullptr;
    ImagePreviewView* m_preview = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_noticeLabel = nullptr;
    QProgressBar* m_traceProgress = nullptr;
    ZoomComboBox* m_zoomBox = nullptr;
    QToolButton* m_fitButton = nullptr;
    QToolButton* m_hundredButton = nullptr;
    QToolButton* m_originalButton = nullptr;
    QToolButton* m_splitButton = nullptr;
    QPushButton* m_traceButton = nullptr;

    QComboBox* m_modeCombo = nullptr;
    ImageAdjustSlider* m_thresholdRow = nullptr;
    ImageAdjustSlider* m_edgeRow = nullptr;
    ImageAdjustSlider* m_smoothingRow = nullptr;
    AppCheckBox* m_invertCheck = nullptr;
    ImageAdjustSlider* m_speckleRow = nullptr;
    ImageAdjustSlider* m_cornerRow = nullptr;
    ImageAdjustSlider* m_optimizeRow = nullptr;
};
