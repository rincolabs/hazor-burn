#pragma once

#include "controller/ImageController.hpp"
#include "core/RasterProcessData.hpp"

#include <QDialog>
#include <QFutureWatcher>
#include <QImage>
#include <QPixmap>
#include <QSize>
#include <QString>

#include <memory>
#include <vector>

class AppCheckBox;
class HistogramCacheManager;
class HistogramWidget;
class ImageAdjustSlider;
class ImageNodeSection;
class ImagePreviewView;
class LayerTreeNode;
class TitleBar;
class ZoomComboBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QTimer;
class QToolButton;
class QVBoxLayout;
class QWidget;

// ── Prepare Image for Engraving ─────────────────────────────────────────────
// Where an imported image becomes something a laser can burn: a stack of
// non-destructive Adjustment Layers, then one Raster Processing node that
// turns tone into burn intensity.
//
// Ported from Hazor Studio's Hazor Develop window (the UI layer only -- no
// RAW, no rtengine). What it keeps from there: the frameless title bar, the
// pasteboard viewport with pan and the Original/Processed split, the zoom
// stops, the debounced preview with a generation counter and a
// QFutureWatcher, the histogram and the collapsible node column.
//
// The dialog never touches the document. It edits a WORKING COPY and reports
// it through adjustments()/rasterProcess() on Accepted; the caller turns that
// into one ImageController::applyImagePreparation() -- so Cancel really does
// leave the image exactly as it was.
//
// Its preview is the job, not a lookalike: the worker runs
// cam::resolveRasterObject() + cam::convertRaster() on a COW snapshot of the
// node, which is the same pair ToolpathBuilder generates from (D2).
class ImageEditDialog : public QDialog {
    Q_OBJECT
public:
    // `node` is the image object being prepared; it is only read, and only on
    // the UI thread. `dpi` is the raster DPI of the operation that will burn
    // it, so the preview is pixel-for-pixel what the machine scans.
    ImageEditDialog(const LayerTreeNode& node, QSize docPx, double docDpi,
                    double dpi, QWidget* parent = nullptr);
    ~ImageEditDialog() override;

    const std::vector<ImagePrepAdjustment>& adjustments() const { return m_result; }
    const RasterProcessData& rasterProcess() const { return m_raster; }

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    // One entry of the working adjustment stack, in the same order the layer
    // panel lists the node's children (first = topmost = applied last).
    struct StackEntry {
        AdjustmentData data;
        bool visible = true;
        int sourceIndex = -1;       // into the node's original children, -1 = new
        bool open = true;
    };

    struct PreviewResult {
        quint64 generation = 0;
        QImage processed;           // what burns, as ink on white
        QImage original;            // the source tone at the same raster grid
        int rasterWidth = 0;
        int rasterHeight = 0;
        double widthMm = 0.0;
        double heightMm = 0.0;
    };

    void buildTitleBar();
    void buildUi();
    QWidget* buildPreviewToolbar(QWidget* parent);
    QWidget* buildPreviewStatusBar(QWidget* parent);
    QWidget* buildRasterProcessPanel();
    void applyTheme();

    // ── Node stack ──
    void rebuildStack();
    QWidget* buildAdjustmentEditor(int index);
    void addAdjustment(const QString& type);
    void moveAdjustment(int index, int delta);
    void removeAdjustment(int index);
    void resetAdjustment(int index);
    void syncRasterControls();

    // ── Preview ──
    void requestPreview();
    void startPreview();
    void previewFinished();
    void updateDisplayedImage();
    void refreshStatus();

    // ── Zoom ──
    QSize frameSize() const;
    double effectiveZoom() const;
    void setZoom(double zoom);
    void setFitToWindow();
    void zoomStep(int direction);
    void updateZoomControls();

    // A COW snapshot of the node carrying the working stack as its clipped
    // adjustment children — what the worker resolves. Built on the UI thread;
    // owned by the job from then on.
    std::shared_ptr<LayerTreeNode> buildWorkingNode() const;

    const LayerTreeNode& m_node;
    QSize m_docPx;
    double m_docDpi = 96.0;
    double m_dpi = 254.0;

    std::vector<StackEntry> m_stack;
    std::vector<ImagePrepAdjustment> m_result;
    RasterProcessData m_raster;

    QImage m_processed;
    QImage m_original;
    int m_rasterWidth = 0;
    int m_rasterHeight = 0;
    double m_widthMm = 0.0;
    double m_heightMm = 0.0;

    bool m_showOriginal = false;
    bool m_splitView = false;
    bool m_fitToWindow = true;
    double m_zoom = 1.0;
    bool m_syncing = false;
    quint64 m_previewGeneration = 0;
    quint64 m_shownGeneration = 0;
    QString m_previewError;
    QPixmap m_splitTile;

    QFutureWatcher<PreviewResult>* m_previewWatcher = nullptr;
    QTimer* m_previewDebounce = nullptr;
    HistogramCacheManager* m_histogramCache = nullptr;
    quint64 m_histogramGeneration = 0;

    TitleBar* m_titleBar = nullptr;
    ImagePreviewView* m_preview = nullptr;
    HistogramWidget* m_histogram = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_noticeLabel = nullptr;
    QProgressBar* m_previewProgress = nullptr;
    ZoomComboBox* m_zoomBox = nullptr;
    QToolButton* m_fitButton = nullptr;
    QToolButton* m_hundredButton = nullptr;
    QToolButton* m_originalButton = nullptr;
    QToolButton* m_splitButton = nullptr;
    QScrollArea* m_stackScroll = nullptr;
    QWidget* m_stackHost = nullptr;
    QVBoxLayout* m_stackLayout = nullptr;
    ImageNodeSection* m_rasterSection = nullptr;

    // Raster Processing controls, kept so the mode combo can show only the
    // rows that mode actually uses.
    QComboBox* m_modeCombo = nullptr;
    QComboBox* m_algorithmCombo = nullptr;
    QWidget* m_algorithmRow = nullptr;
    ImageAdjustSlider* m_thresholdRow = nullptr;
    ImageAdjustSlider* m_gammaRow = nullptr;
    ImageAdjustSlider* m_cellRow = nullptr;
    ImageAdjustSlider* m_angleRow = nullptr;
    QWidget* m_shapeRow = nullptr;
    QComboBox* m_shapeCombo = nullptr;
    ImageAdjustSlider* m_sharpenRow = nullptr;
    ImageAdjustSlider* m_denoiseRow = nullptr;
    AppCheckBox* m_invertCheck = nullptr;
};
