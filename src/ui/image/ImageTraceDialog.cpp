#include "ImageTraceDialog.hpp"

#include "core/LayerTreeNode.hpp"
#include "shape/PathOps.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppCheckBox.hpp"
#include "ui/FramelessResizer.hpp"
#include "ui/IconUtils.hpp"
#include "ui/TitleBar.hpp"
#include "ui/ZoomComboBox.hpp"
#include "ui/image/ImageAdjustSlider.hpp"
#include "ui/image/ImagePreviewView.hpp"
#include "ui/image/PreviewTileResampler.hpp"

#include <QtConcurrent/QtConcurrent>

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

// Longer than Prepare Image's 90 ms: a trace is a decomposition plus a curve
// fit over every pixel, not a per-pixel table lookup, so the debounce is what
// keeps a slider drag from queueing one full trace per mouse move.
constexpr int kTraceDebounceMs = 180;
constexpr double kMinZoom = 0.05;
constexpr double kMaxZoom = 8.0;
constexpr double kZoomStops[] = {0.0625, 0.125, 0.25, 1.0 / 3.0, 0.5, 2.0 / 3.0,
                                 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0};
constexpr int kFitMargin = 12;

// Past this the result is still correct but the document it would create is
// not something anyone edits: every object becomes a node in the Layers panel
// and a sprite on the canvas. A notice, not a refusal -- a photo traced for
// its silhouette can legitimately land here, and the fix (raise Ignore less
// than, raise Smoothing) is one slider away.
constexpr int kHeavyNodeCount = 20000;

// A frame split down the middle: the Image/Bitmap divider. Same icon the
// Prepare Image toolbar draws for the same gesture.
QIcon splitViewIcon()
{
    const auto* theme = ThemeManager::instance()->current();
    QPixmap pixmap(18, 18);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(theme->colorTextPrimary, 1.2));
    painter.setBrush(theme->colorSurfaceDark);
    painter.drawRoundedRect(QRectF(1.5, 3.5, 15, 11), 2, 2);
    painter.setBrush(theme->colorTextPrimary);
    painter.setPen(Qt::NoPen);
    painter.drawRect(QRectF(9, 4.1, 7, 9.8));
    return QIcon(pixmap);
}

QWidget* labelledRow(const QString& label, QWidget* control, QWidget* parent)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(8, 2, 8, 2);
    layout->setSpacing(6);
    layout->addWidget(new QLabel(label, row));
    layout->addWidget(control, 1);
    return row;
}

// Alpha over white, so the picture on screen is the picture the tracer reads
// (trace/ImageTracer.cpp flattens the same way before thresholding).
QImage displayCopy(const QImage& source)
{
    if (source.isNull())
        return source;
    QImage out(source.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.drawImage(0, 0, source);
    painter.end();
    return out;
}

} // namespace

ImageTraceDialog::ImageTraceDialog(const LayerTreeNode& node, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Trace Image"));
    resize(1200, 660);
    setMinimumSize(900, 580);
    const QRect anchor = parent ? parent->frameGeometry()
        : (screen() ? screen()->availableGeometry() : QRect());
    if (!anchor.isEmpty())
        move(anchor.center() - QPoint(width() / 2, height() / 2));

    // The EFFECTED pixels, not the raw ones: adjustments made in Prepare Image
    // are part of what the user is looking at, so tracing the untouched file
    // would answer a question nobody asked. Read here, on the UI thread, once.
    m_source = displayCopy(node.computeEffectedImage());
    m_sourceRect = node.effectedImageBounds();
    if (m_source.isNull() || m_sourceRect.isEmpty()) {
        m_source = displayCopy(node.baseRenderImage());
        m_sourceRect = node.baseRenderImageBounds();
    }
    // The rect's SIZE is the traced pixel count, by construction rather than
    // by assumption: importTracedPaths places one traced pixel per layer pixel
    // starting at its top-left corner, so a rect that disagreed with the image
    // it came with would stretch the outlines off the picture.
    if (!m_source.isNull())
        m_sourceRect = QRectF(m_sourceRect.topLeft(), QSizeF(m_source.size()));

    buildTitleBar();
    buildUi();
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &ImageTraceDialog::applyTheme);
    syncControls();
    requestTrace();
}

ImageTraceDialog::~ImageTraceDialog()
{
    m_latestGeneration->fetch_add(1, std::memory_order_relaxed);
    if (m_traceWatcher && m_traceWatcher->isRunning())
        m_traceWatcher->waitForFinished();
}

void ImageTraceDialog::buildTitleBar()
{
    if (!TitleBar::isSupportedPlatform())
        return;
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
    m_titleBar = new TitleBar(this);
    m_titleBar->setTitleText(windowTitle());
    connect(m_titleBar, &TitleBar::minimizeClicked, this, &QWidget::showMinimized);
    connect(m_titleBar, &TitleBar::maximizeClicked, this, [this]() {
        if (isMaximized()) showNormal();
        else showMaximized();
        m_titleBar->updateMaximizeButton(isMaximized());
    });
    connect(m_titleBar, &TitleBar::closeClicked, this, &QDialog::reject);
    FramelessResizer::install(m_titleBar);
}

void ImageTraceDialog::buildUi()
{
    auto* theme = ThemeManager::instance()->current();
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    if (m_titleBar)
        outer->addWidget(m_titleBar);

    auto* root = new QWidget(this);
    root->setObjectName(QStringLiteral("imageEditRoot"));
    outer->addWidget(root, 1);
    auto* rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(theme->spaceMD, theme->spaceMD,
                                   theme->spaceMD, theme->spaceMD);
    rootLayout->setSpacing(theme->spaceMD);
    if (m_titleBar)
        FramelessResizer::install(root);

    auto* body = new QHBoxLayout;
    body->setSpacing(theme->spaceMD);
    rootLayout->addLayout(body, 1);

    auto* previewPane = new QWidget(root);
    previewPane->setObjectName(QStringLiteral("imageEditPreviewPane"));
    auto* previewLayout = new QVBoxLayout(previewPane);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(theme->spaceSM);

    m_preview = new ImagePreviewView(previewPane);
    m_preview->setPlaceholderText(tr("Tracing…"));
    previewLayout->addWidget(m_preview, 1);
    previewLayout->addWidget(buildPreviewToolbar(previewPane));
    previewLayout->addWidget(buildPreviewStatusBar(previewPane));
    body->addWidget(previewPane, 1);

    auto* side = new QWidget(root);
    side->setObjectName(QStringLiteral("imageEditPanel"));
    side->setMinimumWidth(340);
    side->setMaximumWidth(420);
    auto* sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(theme->spaceMD, theme->spaceSM,
                                   theme->spaceMD, theme->spaceSM);
    sideLayout->setSpacing(theme->spaceSM);
    sideLayout->addWidget(buildTracePanel(side));
    sideLayout->addStretch();
    body->addWidget(side);

    auto* separator = new QFrame(root);
    separator->setObjectName(QStringLiteral("imageEditSeparator"));
    separator->setFrameShape(QFrame::HLine);
    separator->setFrameShadow(QFrame::Plain);
    separator->setFixedHeight(theme->borderThinWidth);
    rootLayout->addWidget(separator);

    auto* bottom = new QHBoxLayout;
    bottom->setSpacing(theme->spaceSM);
    auto* resetAll = new QPushButton(tr("Restore Defaults"), root);
    resetAll->setObjectName(QStringLiteral("cancelBtn"));
    bottom->addWidget(resetAll);
    bottom->addStretch();
    auto* cancel = new QPushButton(tr("Cancel"), root);
    cancel->setObjectName(QStringLiteral("cancelBtn"));
    bottom->addWidget(cancel);
    m_traceButton = new QPushButton(tr("Trace"), root);
    m_traceButton->setObjectName(QStringLiteral("okBtn"));
    m_traceButton->setDefault(true);
    m_traceButton->setEnabled(false);
    bottom->addWidget(m_traceButton);
    rootLayout->addLayout(bottom);

    m_traceDebounce = new QTimer(this);
    m_traceDebounce->setSingleShot(true);
    m_traceDebounce->setInterval(kTraceDebounceMs);
    m_traceWatcher = new QFutureWatcher<TraceResult>(this);
    connect(m_traceDebounce, &QTimer::timeout, this, &ImageTraceDialog::startTrace);
    connect(m_traceWatcher, &QFutureWatcher<TraceResult>::finished,
            this, &ImageTraceDialog::traceFinished);

    connect(m_zoomBox, &ZoomComboBox::zoomRequested, this,
            [this](float zoom) { setZoom(zoom); });
    connect(m_fitButton, &QToolButton::clicked, this, &ImageTraceDialog::setFitToWindow);
    connect(m_hundredButton, &QToolButton::clicked, this, [this]() { setZoom(1.0); });
    connect(m_preview, &ImagePreviewView::scrolled, this,
            [this]() { updateDisplayedImage(); });
    connect(m_preview, &ImagePreviewView::zoomStepRequested, this,
            [this](int steps) { zoomStep(steps > 0 ? 1 : -1); });
    connect(m_originalButton, &QToolButton::toggled, this, [this](bool original) {
        m_showOriginal = original;
        if (original && m_splitButton->isChecked())
            m_splitButton->setChecked(false);
        updateDisplayedImage();
        refreshStatus();
    });
    connect(m_splitButton, &QToolButton::toggled, this, [this](bool split) {
        m_splitView = split;
        if (split && m_originalButton->isChecked())
            m_originalButton->setChecked(false);
        m_preview->setSplitEnabled(split);
        updateDisplayedImage();
        refreshStatus();
    });
    connect(resetAll, &QPushButton::clicked, this, &ImageTraceDialog::restoreDefaults);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_traceButton, &QPushButton::clicked, this, &ImageTraceDialog::commit);

    applyTheme();
    updateZoomControls();
    refreshStatus();
}

QWidget* ImageTraceDialog::buildPreviewToolbar(QWidget* parent)
{
    const auto* theme = ThemeManager::instance()->current();
    auto* bar = new QWidget(parent);
    bar->setObjectName(QStringLiteral("imageEditPreviewTools"));
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme->spaceXS);

    const auto makeButton = [bar](const QString& toolTip, bool checkable) {
        auto* button = new QToolButton(bar);
        button->setObjectName(QStringLiteral("imageEditToolButton"));
        button->setToolTip(toolTip);
        button->setCheckable(checkable);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);
        return button;
    };

    auto* zoomOut = makeButton(tr("Zoom out"), false);
    zoomOut->setText(QString::fromUtf8("−"));
    layout->addWidget(zoomOut);

    m_zoomBox = new ZoomComboBox(bar);
    m_zoomBox->setZoomRange(static_cast<float>(kMinZoom), static_cast<float>(kMaxZoom));
    m_zoomBox->setToolTip(tr("Preview zoom — 100% is one screen pixel per image pixel"));
    layout->addWidget(m_zoomBox);

    auto* zoomIn = makeButton(tr("Zoom in"), false);
    zoomIn->setText(QStringLiteral("+"));
    layout->addWidget(zoomIn);

    m_fitButton = makeButton(tr("Fit preview to window"), true);
    m_fitButton->setIcon(makeIcon(QStringLiteral(":/icons/zoom-fit.png")));
    m_fitButton->setIconSize(QSize(18, 18));
    layout->addWidget(m_fitButton);

    m_hundredButton = makeButton(tr("Show at 100%"), true);
    m_hundredButton->setIcon(makeIcon(QStringLiteral(":/icons/zoom-1-1.png")));
    m_hundredButton->setIconSize(QSize(18, 18));
    layout->addWidget(m_hundredButton);

    layout->addStretch();

    m_originalButton = makeButton(
        tr("Show the image instead of the black-and-white it is traced from"), true);
    m_originalButton->setText(tr("Image"));
    layout->addWidget(m_originalButton);

    m_splitButton = makeButton(
        tr("Split view — drag the divider to compare the image and the bitmap"), true);
    m_splitButton->setIcon(splitViewIcon());
    m_splitButton->setIconSize(QSize(18, 18));
    layout->addWidget(m_splitButton);

    connect(zoomOut, &QToolButton::clicked, this, [this]() { zoomStep(-1); });
    connect(zoomIn, &QToolButton::clicked, this, [this]() { zoomStep(1); });
    return bar;
}

QWidget* ImageTraceDialog::buildPreviewStatusBar(QWidget* parent)
{
    const auto* theme = ThemeManager::instance()->current();
    auto* bar = new QWidget(parent);
    bar->setObjectName(QStringLiteral("imageEditStatusBar"));
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme->spaceSM);

    m_statusLabel = new QLabel(bar);
    m_statusLabel->setObjectName(QStringLiteral("imageEditStatus"));
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_statusLabel->setMinimumWidth(0);
    layout->addWidget(m_statusLabel);

    // Indeterminate: potrace reports a fraction, but it cannot be read from
    // here without letting an exception out through its C callback.
    m_traceProgress = new QProgressBar(bar);
    m_traceProgress->setObjectName(QStringLiteral("imageEditProgress"));
    m_traceProgress->setRange(0, 0);
    m_traceProgress->setTextVisible(false);
    m_traceProgress->setFixedSize(110, 4);
    m_traceProgress->setVisible(false);
    layout->addWidget(m_traceProgress);

    layout->addStretch();

    m_noticeLabel = new QLabel(bar);
    m_noticeLabel->setObjectName(QStringLiteral("imageEditNotice"));
    m_noticeLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_noticeLabel->setMinimumWidth(0);
    m_noticeLabel->setVisible(false);
    layout->addWidget(m_noticeLabel);
    return bar;
}

QWidget* ImageTraceDialog::buildTracePanel(QWidget* parent)
{
    auto* panel = new QWidget(parent);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 4, 0, 6);
    layout->setSpacing(1);

    m_modeCombo = new QComboBox(panel);
    m_modeCombo->addItem(tr("Brightness cutoff"),
                         static_cast<int>(trace::TraceMode::BrightnessCutoff));
    m_modeCombo->addItem(tr("Edge detection"),
                         static_cast<int>(trace::TraceMode::EdgeDetect));
    m_modeCombo->setToolTip(
        tr("How the picture becomes black and white before it is traced. "
           "Brightness cutoff outlines everything darker than the threshold — "
           "line art, a logo, a stencil. Edge detection outlines where the "
           "picture CHANGES, which is the only thing that finds a subject in "
           "a photograph."));
    layout->addWidget(labelledRow(tr("Mode"), m_modeCombo, panel));

    m_thresholdRow = new ImageAdjustSlider(tr("Threshold"), 0, 100, 45, 0);
    m_thresholdRow->setToolTip(
        tr("Everything darker than this is traced as ink."));
    layout->addWidget(m_thresholdRow);

    m_edgeRow = new ImageAdjustSlider(tr("Edge detail"), 0, 100, 35, 0);
    m_edgeRow->setToolTip(
        tr("How strong a change counts as an edge. Lower finds more edges, "
           "including the ones that are only noise."));
    layout->addWidget(m_edgeRow);

    m_smoothingRow = new ImageAdjustSlider(tr("Smoothing"), 0, 5, 0, 1);
    m_smoothingRow->setToolTip(
        tr("Blur applied before tracing, in image pixels. The way to deal with "
           "a noisy or heavily compressed picture: it removes the speckles "
           "before they become outlines."));
    layout->addWidget(m_smoothingRow);

    m_invertCheck = new AppCheckBox(tr("Invert"), panel);
    m_invertCheck->setToolTip(tr("Trace the light areas instead of the dark ones."));
    layout->addWidget(m_invertCheck);

    auto* resultLabel = new QLabel(tr("Outlines"), panel);
    resultLabel->setContentsMargins(8, 8, 8, 0);
    layout->addWidget(resultLabel);

    m_speckleRow = new ImageAdjustSlider(tr("Ignore less than"), 0, 200, 2, 0);
    m_speckleRow->setToolTip(
        tr("Drop any outline enclosing fewer pixels than this — a dust speck, "
           "a JPEG artefact, the dot over an i at low resolution."));
    layout->addWidget(m_speckleRow);

    // Ceiling above 4/3 (~1.3333) so potrace's `alpha >= alphamax` corner test
    // can actually smooth sharp 90° corners when dragged all the way up.
    m_cornerRow = new ImageAdjustSlider(tr("Smooth corners"), 0, 1.34, 1.0, 2);
    m_cornerRow->setToolTip(
        tr("0 keeps every corner sharp; higher rounds more of them into curves."));
    layout->addWidget(m_cornerRow);

    m_optimizeRow = new ImageAdjustSlider(tr("Optimize"), 0, 1.0, 0.2, 2);
    m_optimizeRow->setToolTip(
        tr("How far a curve may stray from the pixels while replacing several "
           "segments with one. Higher means fewer nodes; 0 joins nothing."));
    layout->addWidget(m_optimizeRow);

    const auto onParamChanged = [this](double) {
        if (m_syncing) return;
        readControls();
        requestTrace();
    };
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        if (m_syncing) return;
        readControls();
        updateModeVisibility();
        requestTrace();
    });
    connect(m_thresholdRow, &ImageAdjustSlider::valueChanged, this, onParamChanged);
    connect(m_edgeRow, &ImageAdjustSlider::valueChanged, this, onParamChanged);
    connect(m_smoothingRow, &ImageAdjustSlider::valueChanged, this, onParamChanged);
    connect(m_speckleRow, &ImageAdjustSlider::valueChanged, this, onParamChanged);
    connect(m_cornerRow, &ImageAdjustSlider::valueChanged, this, onParamChanged);
    connect(m_optimizeRow, &ImageAdjustSlider::valueChanged, this, onParamChanged);
    connect(m_invertCheck, &QCheckBox::toggled, this, [this, onParamChanged](bool) {
        onParamChanged(0.0);
    });
    return panel;
}

void ImageTraceDialog::applyTheme()
{
    const auto* theme = ThemeManager::instance()->current();
    if (!theme)
        return;

    // The Prepare Image object names on purpose: the two windows are the same
    // window with a different right-hand column, and one stylesheet is what
    // keeps them from drifting apart.
    if (auto* root = findChild<QWidget*>(QStringLiteral("imageEditRoot"))) {
        root->setStyleSheet(QStringLiteral(
            "QWidget#imageEditRoot { background: %1; color: %2; }"
            "QWidget#imageEditPreviewPane { background: %1; }"
            "QWidget#imageEditPanel { background: %1; border-left: %3px solid %4; }"
            "QWidget#imageEditPanel QLabel { background: transparent; border: none; }")
            .arg(theme->colorSurface.name(), theme->colorTextPrimary.name())
            .arg(theme->borderThinWidth)
            .arg(theme->colorBorder.name()));
    }

    if (auto* tools = findChild<QWidget*>(QStringLiteral("imageEditPreviewTools"))) {
        tools->setStyleSheet(QStringLiteral(
            "QToolButton#imageEditToolButton {"
            "  background: transparent; color: %1; border: %2px solid transparent;"
            "  border-radius: %3px; padding: 2px 6px; }"
            "QToolButton#imageEditToolButton:hover { background: %4; color: %5; }"
            "QToolButton#imageEditToolButton:checked {"
            "  background: %6; border-color: %7; color: %5; }")
            .arg(theme->colorTextSecondary.name())
            .arg(theme->borderThinWidth)
            .arg(theme->radiusSM)
            .arg(theme->colorSurfaceHover.name(), theme->colorTextBright.name(),
                 theme->colorSurfaceSelected.name(), theme->colorBorderFocus.name()));
    }
    if (m_splitButton)
        m_splitButton->setIcon(splitViewIcon());

    if (auto* separator = findChild<QFrame*>(QStringLiteral("imageEditSeparator"))) {
        separator->setStyleSheet(
            QStringLiteral("QFrame#imageEditSeparator { background: %1; border: none; }")
                .arg(theme->colorBorder.name()));
    }
    if (m_traceProgress) {
        m_traceProgress->setStyleSheet(QStringLiteral(
            "QProgressBar#imageEditProgress { background: %1; border: none; border-radius: %2px; }"
            "QProgressBar#imageEditProgress::chunk { background: %3; border-radius: %2px; }")
            .arg(theme->colorSurfaceDark.name())
            .arg(theme->radiusSM)
            .arg(theme->colorAccent.name()));
    }
    const QString secondary = QStringLiteral("color: %1;").arg(theme->colorTextSecondary.name());
    if (m_statusLabel) m_statusLabel->setStyleSheet(secondary);
    if (m_noticeLabel) m_noticeLabel->setStyleSheet(secondary);
    // The overlay is drawn in the accent colour, so a theme change has to
    // recompose the frame and not only restyle the widgets.
    updateDisplayedImage();
}

// ── Controls ────────────────────────────────────────────────────────────────

void ImageTraceDialog::syncControls()
{
    m_syncing = true;
    const QSignalBlocker modeBlocker(m_modeCombo);
    for (int i = 0; i < m_modeCombo->count(); ++i) {
        if (m_modeCombo->itemData(i).toInt() == static_cast<int>(m_params.mode)) {
            m_modeCombo->setCurrentIndex(i);
            break;
        }
    }
    m_thresholdRow->setValue(m_params.threshold * 100.0);
    m_edgeRow->setValue(m_params.edgeThreshold * 100.0);
    m_smoothingRow->setValue(m_params.smoothing);
    m_invertCheck->setChecked(m_params.invert);
    m_speckleRow->setValue(m_params.speckles);
    m_cornerRow->setValue(m_params.smoothCorners);
    m_optimizeRow->setValue(m_params.optimize);

    updateModeVisibility();
    m_syncing = false;
}

void ImageTraceDialog::updateModeVisibility()
{
    // Only the threshold the chosen mode actually reads: the other one would
    // be a live control with no effect, which is worse than an absent one.
    const bool edges = m_params.mode == trace::TraceMode::EdgeDetect;
    m_thresholdRow->setVisible(!edges);
    m_edgeRow->setVisible(edges);
}

void ImageTraceDialog::readControls()
{
    m_params.mode = static_cast<trace::TraceMode>(m_modeCombo->currentData().toInt());
    m_params.threshold = m_thresholdRow->value() / 100.0;
    m_params.edgeThreshold = m_edgeRow->value() / 100.0;
    m_params.smoothing = m_smoothingRow->value();
    m_params.invert = m_invertCheck->isChecked();
    m_params.speckles = static_cast<int>(std::lround(m_speckleRow->value()));
    m_params.smoothCorners = m_cornerRow->value();
    m_params.optimize = m_optimizeRow->value();
}

void ImageTraceDialog::restoreDefaults()
{
    m_params = trace::TraceParams();
    syncControls();
    requestTrace();
}

// ── Preview ─────────────────────────────────────────────────────────────────

void ImageTraceDialog::requestTrace()
{
    if (m_traceDebounce)
        m_traceDebounce->start();
    refreshStatus();
}

void ImageTraceDialog::startTrace()
{
    if (!m_traceWatcher || m_source.isNull())
        return;
    // Superseded jobs bail out cooperatively between stages via
    // `m_latestGeneration` (potrace itself is not interruptible mid-run, so
    // any job already inside potrace_trace is discarded on arrival).
    const quint64 generation = ++m_traceGeneration;
    m_latestGeneration->store(generation, std::memory_order_relaxed);
    const auto latest = m_latestGeneration;
    const QImage source = m_source;
    const trace::TraceParams params = m_params;
    m_traceWatcher->setFuture(QtConcurrent::run([generation, latest, source, params]() {
        TraceResult result;
        result.generation = generation;
        result.outcome = trace::traceImage(source, params, [latest, generation]() {
            return latest->load(std::memory_order_relaxed) != generation;
        });
        return result;
    }));
    if (m_traceProgress)
        m_traceProgress->setVisible(true);
    refreshStatus();
}

void ImageTraceDialog::traceFinished()
{
    // A finished() left over from a future setFuture() has already replaced:
    // result() on the new, still-running one would block the UI thread.
    if (!m_traceWatcher->isFinished())
        return;
    if (m_traceProgress)
        m_traceProgress->setVisible(false);
    applyResult(m_traceWatcher->result());
}

void ImageTraceDialog::applyResult(const TraceResult& result)
{
    // A trace the user has already edited past (or that bailed out on
    // cancellation) must not land on screen.
    if (result.generation < m_shownGeneration)
        return;
    if (!result.outcome.success && result.outcome.errorMessage.isEmpty())
        return;
    m_shownGeneration = result.generation;
    if (m_traceProgress && result.generation >= m_traceGeneration)
        m_traceProgress->setVisible(false);

    m_bitmap = result.outcome.bitmap;
    m_shapes = result.outcome.shapes;
    m_nodeCount = result.outcome.nodeCount;
    m_contourCount = result.outcome.contourCount;
    m_traceError = result.outcome.success ? QString() : result.outcome.errorMessage;

    m_overlay = QPainterPath();
    for (const trace::TracedShape& shape : m_shapes)
        m_overlay.addPath(pathops::toPainterPath(shape.path));

    if (m_traceButton)
        m_traceButton->setEnabled(!m_shapes.empty());
    updateZoomControls();
    updateDisplayedImage();
    refreshStatus();
}

void ImageTraceDialog::updateDisplayedImage()
{
    if (!m_preview)
        return;
    const QImage primary = (m_showOriginal || m_bitmap.isNull()) ? m_source : m_bitmap;
    if (primary.isNull())
        return;

    const QSize frame = frameSize();
    if (frame.isEmpty())
        return;
    const double zoom = effectiveZoom();
    const QSize content(std::max(1, qRound(frame.width() * zoom)),
                        std::max(1, qRound(frame.height() * zoom)));
    // The view re-anchors its pan when the frame size changes, so it has to
    // learn the new size before being asked where the viewport now sits.
    m_preview->setContentSize(content);

    QRect tileRect(m_preview->scrollOffset(), m_preview->size());
    tileRect.adjust(-m_preview->width() / 4, -m_preview->height() / 4,
                    m_preview->width() / 4, m_preview->height() / 4);
    tileRect = tileRect.intersected(QRect(QPoint(0, 0), content));
    if (tileRect.isEmpty())
        return;

    const qreal dpr = m_preview->devicePixelRatioF();
    const auto composeTile = [&](const QImage& source) -> QPixmap {
        const QImage resampled = previewtile::resampleTile(source, content, tileRect, dpr);
        if (resampled.isNull())
            return {};
        QPixmap pixmap = QPixmap::fromImage(resampled);
        pixmap.setDevicePixelRatio(resampled.devicePixelRatio());
        return pixmap;
    };

    // ── The overlay ────────────────────────────────────────────────────
    // The outlines are drawn ON the picture while
    // the sliders move. Painted into the composed tile rather than by the
    // view, so the view stays the generic pasteboard it was ported as and
    // there is still exactly one place preview pixels are produced.
    const auto* theme = ThemeManager::instance()->current();
    const QColor accent = theme ? theme->colorAccent : QColor(0, 160, 255);
    const auto withOverlay = [&](QPixmap pixmap) -> QPixmap {
        if (pixmap.isNull() || m_overlay.isEmpty())
            return pixmap;
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.translate(-tileRect.topLeft());
        painter.scale(content.width() / double(frame.width()),
                      content.height() / double(frame.height()));
        // Cosmetic: one hairline on screen at every zoom. A scaled pen would
        // be invisible when zoomed out and a slab when zoomed in -- in both
        // cases hiding the fit it is there to show.
        QPen pen(accent);
        pen.setCosmetic(true);
        pen.setWidthF(1.3);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(m_overlay);
        painter.end();
        return pixmap;
    };

    const QPixmap tile = withOverlay(composeTile(primary));
    const QPixmap splitTile = m_splitView ? withOverlay(composeTile(m_source)) : QPixmap();
    m_preview->setTile(tileRect.topLeft(), tile, splitTile);
}

void ImageTraceDialog::refreshStatus()
{
    if (!m_statusLabel)
        return;
    const bool tracing = (m_traceWatcher && m_traceWatcher->isRunning())
        || (m_traceDebounce && m_traceDebounce->isActive());

    if (m_source.isNull()) {
        m_statusLabel->setText(tr("This layer has no pixels to trace."));
    } else if (!m_traceError.isEmpty()) {
        m_statusLabel->setText(m_traceError);
    } else if (m_shapes.empty()) {
        m_statusLabel->setText(tracing ? tr("Tracing…")
            : tr("Nothing found at this threshold."));
    } else {
        QString text = tr("%n outline(s)", nullptr, static_cast<int>(m_shapes.size()));
        text += tr(" · %1 contours · %2 nodes · %3 × %4 px")
            .arg(m_contourCount).arg(m_nodeCount)
            .arg(m_source.width()).arg(m_source.height());
        if (m_showOriginal)
            text = tr("Image · ") + text;
        if (tracing)
            text += tr(" · tracing…");
        m_statusLabel->setText(text);
    }
    m_statusLabel->setToolTip(m_statusLabel->text());

    const bool heavy = m_nodeCount > kHeavyNodeCount;
    if (m_noticeLabel) {
        m_noticeLabel->setVisible(heavy);
        m_noticeLabel->setText(
            tr("Very detailed — raise Ignore less than, Smoothing or Optimize"));
        m_noticeLabel->setToolTip(m_noticeLabel->text());
    }
}

void ImageTraceDialog::commit()
{
    // What is placed must be what the last slider move produced, so a trace
    // that is still pending, in flight, or finished-but-not-yet-delivered via
    // the event loop is resolved first. Blocking the UI thread here is the
    // right trade: this is the commit, not a preview.
    if (m_traceDebounce && m_traceDebounce->isActive()) {
        m_traceDebounce->stop();
        startTrace();
    }
    if (m_traceWatcher && m_shownGeneration < m_traceGeneration) {
        if (m_traceWatcher->isRunning())
            m_traceWatcher->waitForFinished();
        if (m_traceWatcher->isFinished())
            applyResult(m_traceWatcher->result());
    }
    if (m_shapes.empty())
        return;
    m_accepted = m_shapes;
    accept();
}

// ── Zoom ────────────────────────────────────────────────────────────────────

QSize ImageTraceDialog::frameSize() const
{
    return m_source.size();
}

double ImageTraceDialog::effectiveZoom() const
{
    if (!m_fitToWindow)
        return m_zoom;
    const QSize frame = frameSize();
    if (!m_preview || frame.isEmpty())
        return m_zoom;
    const QSize available = (m_preview->size() - QSize(2 * kFitMargin, 2 * kFitMargin))
        .expandedTo(QSize(1, 1));
    const double fit = std::min(double(available.width()) / frame.width(),
                                double(available.height()) / frame.height());
    return std::min(fit, kMaxZoom);
}

void ImageTraceDialog::setZoom(double zoom)
{
    m_fitToWindow = false;
    m_zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    updateZoomControls();
    updateDisplayedImage();
}

void ImageTraceDialog::setFitToWindow()
{
    m_fitToWindow = true;
    updateZoomControls();
    updateDisplayedImage();
}

void ImageTraceDialog::zoomStep(int direction)
{
    const double current = effectiveZoom();
    if (direction > 0) {
        for (const double stop : kZoomStops) {
            if (stop > current + 0.001) {
                setZoom(stop);
                return;
            }
        }
        setZoom(kMaxZoom);
        return;
    }
    for (auto it = std::rbegin(kZoomStops); it != std::rend(kZoomStops); ++it) {
        if (*it < current - 0.001) {
            setZoom(*it);
            return;
        }
    }
    setZoom(kMinZoom);
}

void ImageTraceDialog::updateZoomControls()
{
    if (!m_zoomBox)
        return;
    m_zoomBox->setZoom(static_cast<float>(effectiveZoom()));
    const QSignalBlocker fitBlocker(m_fitButton);
    const QSignalBlocker hundredBlocker(m_hundredButton);
    m_fitButton->setChecked(m_fitToWindow);
    m_hundredButton->setChecked(!m_fitToWindow && std::abs(m_zoom - 1.0) < 0.001);
}

void ImageTraceDialog::resizeEvent(QResizeEvent* event)
{
    QDialog::resizeEvent(event);
    if (m_fitToWindow)
        updateZoomControls();
    updateDisplayedImage();
}
