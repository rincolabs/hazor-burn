#include "ImageEditDialog.hpp"

#include "cam/JobSnapshot.hpp"
#include "cam/raster/DitheredRaster.hpp"
#include "cam/raster/GraySource.hpp"
#include "cam/raster/RasterConvert.hpp"
#include "core/AdjustmentTypes.hpp"
#include "core/ColorBalanceData.hpp"
#include "core/CurvesData.hpp"
#include "core/HueSaturationData.hpp"
#include "core/LayerTreeNode.hpp"
#include "geometry/Units.hpp"
#include "histogram/HistogramCacheManager.hpp"
#include "histogram/HistogramGenerator.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/AppCheckBox.hpp"
#include "ui/CurvesEditorWidget.hpp"
#include "ui/FramelessResizer.hpp"
#include "ui/HistogramWidget.hpp"
#include "ui/IconUtils.hpp"
#include "ui/TitleBar.hpp"
#include "ui/ZoomComboBox.hpp"
#include "ui/colorpicker/ColorPickerDialog.hpp"
#include "ui/image/AdjustmentParamSpec.hpp"
#include "ui/image/ImageAdjustSlider.hpp"
#include "ui/image/ImageNodeSection.hpp"
#include "ui/image/ImagePreviewView.hpp"
#include "ui/image/PreviewTileResampler.hpp"

#include <QtConcurrent/QtConcurrent>

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QMenu>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kPreviewDebounceMs = 90;
// Narrower than the canvas's: beyond these a burn pixel is either a blur or a
// speck, and the raster grid carries no more detail either way.
constexpr double kMinZoom = 0.05;
constexpr double kMaxZoom = 8.0;
constexpr double kZoomStops[] = {0.0625, 0.125, 0.25, 1.0 / 3.0, 0.5, 2.0 / 3.0,
                                 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0};
constexpr int kFitMargin = 12;

// Burn intensities as ink on white, which is what an engraving looks like on
// the material: 255 (full power) is black, 0 (skip) is the bare surface.
QImage intensityToInk(const cam::DitheredRaster& raster)
{
    if (raster.width <= 0 || raster.height <= 0)
        return {};
    QImage out(raster.width, raster.height, QImage::Format_Grayscale8);
    for (int y = 0; y < raster.height; ++y) {
        uchar* row = out.scanLine(y);
        for (int x = 0; x < raster.width; ++x)
            row[x] = static_cast<uchar>(255 - raster.at(x, y));
    }
    return out;
}

QImage grayToImage(const cam::JobObjectRaster& payload)
{
    if (payload.width <= 0 || payload.height <= 0)
        return {};
    QImage out(payload.width, payload.height, QImage::Format_Grayscale8);
    for (int y = 0; y < payload.height; ++y) {
        uchar* row = out.scanLine(y);
        const std::uint8_t* src =
            payload.gray.data() + static_cast<std::size_t>(y) * payload.width;
        std::copy(src, src + payload.width, row);
    }
    return out;
}

// A frame split down the middle: the Original/Processed divider.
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

} // namespace

ImageEditDialog::ImageEditDialog(const LayerTreeNode& node, QSize docPx, double docDpi,
                                 double dpi, QWidget* parent)
    : QDialog(parent)
    , m_node(node)
    , m_docPx(docPx)
    , m_docDpi(docDpi > 0.0 ? docDpi : 96.0)
    , m_dpi(dpi > 0.0 ? dpi : 254.0)
{
    setWindowTitle(tr("Prepare Image for Engraving"));
    resize(1200, 660);
    setMinimumSize(900, 580);
    const QRect anchor = parent ? parent->frameGeometry()
        : (screen() ? screen()->availableGeometry() : QRect());
    if (!anchor.isEmpty())
        move(anchor.center() - QPoint(width() / 2, height() / 2));

    // The working copy: the node's own clipped adjustments, in panel order,
    // plus its Raster Processing (defaults when it has never been prepared).
    int sourceIndex = 0;
    for (const auto& child : m_node.children) {
        if (!child || !child->isAdjustmentLayer())
            continue;
        StackEntry entry;
        entry.data = *child->adjustment;
        entry.visible = child->visible;
        entry.sourceIndex = sourceIndex++;
        entry.open = false;
        m_stack.push_back(std::move(entry));
    }
    if (m_node.rasterProcess)
        m_raster = *m_node.rasterProcess;

    buildTitleBar();
    buildUi();
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &ImageEditDialog::applyTheme);
    rebuildStack();
    syncRasterControls();
    requestPreview();
}

ImageEditDialog::~ImageEditDialog()
{
    if (m_previewWatcher && m_previewWatcher->isRunning())
        m_previewWatcher->waitForFinished();
}

void ImageEditDialog::buildTitleBar()
{
    // Where the platform cannot support a frameless window the native bar is
    // kept rather than a second, dead one being drawn (TitleBar's own rule).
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

void ImageEditDialog::buildUi()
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
    // The root layout's own margin is the strip the resizer turns back into
    // window edges; no child reaches into it.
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
    m_preview->setPlaceholderText(tr("Preparing preview…"));
    previewLayout->addWidget(m_preview, 1);
    previewLayout->addWidget(buildPreviewToolbar(previewPane));
    previewLayout->addWidget(buildPreviewStatusBar(previewPane));
    body->addWidget(previewPane, 1);

    auto* side = new QWidget(root);
    side->setObjectName(QStringLiteral("imageEditPanel"));
    side->setMinimumWidth(380);
    side->setMaximumWidth(460);
    auto* sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(theme->spaceMD, theme->spaceSM,
                                   theme->spaceMD, theme->spaceSM);
    sideLayout->setSpacing(theme->spaceSM);

    m_histogram = new HistogramWidget(side);
    m_histogram->setHasDocument(true);
    m_histogram->setChannel(HistogramChannel::Luminosity);
    sideLayout->addWidget(m_histogram);

    m_histogramCache = new HistogramCacheManager(this);
    connect(m_histogramCache, &HistogramCacheManager::ready, this, [this]() {
        if (!m_histogram) return;
        m_histogram->setData(m_histogramCache->data());
        m_histogram->setStale(false);
    });
    connect(m_histogramCache, &HistogramCacheManager::computingChanged,
            m_histogram, &HistogramWidget::setStale);

    // ── Add adjustment ──
    auto* addRow = new QHBoxLayout;
    auto* addButton = new QToolButton(side);
    addButton->setText(tr("Add Adjustment"));
    addButton->setPopupMode(QToolButton::InstantPopup);
    auto* addMenu = new QMenu(addButton);
    // Straight from the registry, so an adjustment added to the application
    // appears here without this dialog knowing about it.
    for (const adjustments::AdjustmentInfo& info : adjustments::registry()) {
        const QString id = info.id;
        addMenu->addAction(info.displayName, this, [this, id]() { addAdjustment(id); });
    }
    addButton->setMenu(addMenu);
    addRow->addWidget(addButton);
    addRow->addStretch();
    sideLayout->addLayout(addRow);

    m_stackScroll = new QScrollArea(side);
    m_stackScroll->setObjectName(QStringLiteral("imageEditStack"));
    m_stackScroll->setWidgetResizable(true);
    m_stackScroll->setFrameShape(QFrame::NoFrame);
    m_stackScroll->viewport()->setObjectName(QStringLiteral("imageEditStackViewport"));
    m_stackHost = new QWidget(m_stackScroll);
    m_stackHost->setObjectName(QStringLiteral("imageEditStackContent"));
    m_stackLayout = new QVBoxLayout(m_stackHost);
    m_stackLayout->setContentsMargins(0, 0, 0, 0);
    m_stackLayout->setSpacing(1);
    m_stackScroll->setWidget(m_stackHost);
    sideLayout->addWidget(m_stackScroll, 1);
    body->addWidget(side);

    auto* separator = new QFrame(root);
    separator->setObjectName(QStringLiteral("imageEditSeparator"));
    separator->setFrameShape(QFrame::HLine);
    separator->setFrameShadow(QFrame::Plain);
    separator->setFixedHeight(theme->borderThinWidth);
    rootLayout->addWidget(separator);

    // Same object names the dialogs use, so these pick up the same metrics.
    auto* bottom = new QHBoxLayout;
    bottom->setSpacing(theme->spaceSM);
    auto* resetAll = new QPushButton(tr("Restore Defaults"), root);
    resetAll->setObjectName(QStringLiteral("cancelBtn"));
    bottom->addWidget(resetAll);
    bottom->addStretch();
    auto* cancel = new QPushButton(tr("Cancel"), root);
    cancel->setObjectName(QStringLiteral("cancelBtn"));
    bottom->addWidget(cancel);
    auto* apply = new QPushButton(tr("Apply"), root);
    apply->setObjectName(QStringLiteral("okBtn"));
    apply->setDefault(true);
    bottom->addWidget(apply);
    rootLayout->addLayout(bottom);

    m_previewDebounce = new QTimer(this);
    m_previewDebounce->setSingleShot(true);
    m_previewDebounce->setInterval(kPreviewDebounceMs);
    m_previewWatcher = new QFutureWatcher<PreviewResult>(this);
    connect(m_previewDebounce, &QTimer::timeout, this, &ImageEditDialog::startPreview);
    connect(m_previewWatcher, &QFutureWatcher<PreviewResult>::finished,
            this, &ImageEditDialog::previewFinished);

    connect(m_zoomBox, &ZoomComboBox::zoomRequested, this,
            [this](float zoom) { setZoom(zoom); });
    connect(m_fitButton, &QToolButton::clicked, this, &ImageEditDialog::setFitToWindow);
    connect(m_hundredButton, &QToolButton::clicked, this, [this]() { setZoom(1.0); });
    connect(m_preview, &ImagePreviewView::scrolled, this,
            [this]() { updateDisplayedImage(); });
    connect(m_preview, &ImagePreviewView::zoomStepRequested, this,
            [this](int steps) { zoomStep(steps > 0 ? 1 : -1); });
    connect(m_originalButton, &QToolButton::toggled, this, [this](bool original) {
        m_showOriginal = original;
        // Original and Split are two ways of looking at the same pair of
        // frames; both at once would leave the button lying about which half
        // is which.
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
    connect(resetAll, &QPushButton::clicked, this, [this]() {
        m_stack.clear();
        m_raster = RasterProcessData();
        rebuildStack();
        syncRasterControls();
        requestPreview();
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(apply, &QPushButton::clicked, this, [this]() {
        m_result.clear();
        m_result.reserve(m_stack.size());
        for (const StackEntry& entry : m_stack)
            m_result.push_back({entry.data, entry.visible, entry.sourceIndex});
        accept();
    });

    applyTheme();
    updateZoomControls();
    refreshStatus();
}

QWidget* ImageEditDialog::buildPreviewToolbar(QWidget* parent)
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
    m_zoomBox->setToolTip(tr("Preview zoom — 100% is one screen pixel per burn pixel"));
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

    m_originalButton = makeButton(tr("Show the source image instead of the engraving"), true);
    m_originalButton->setText(tr("Original"));
    layout->addWidget(m_originalButton);

    m_splitButton = makeButton(
        tr("Split view — drag the divider to compare source and engraving"), true);
    m_splitButton->setIcon(splitViewIcon());
    m_splitButton->setIconSize(QSize(18, 18));
    layout->addWidget(m_splitButton);

    connect(zoomOut, &QToolButton::clicked, this, [this]() { zoomStep(-1); });
    connect(zoomIn, &QToolButton::clicked, this, [this]() { zoomStep(1); });
    return bar;
}

QWidget* ImageEditDialog::buildPreviewStatusBar(QWidget* parent)
{
    const auto* theme = ThemeManager::instance()->current();
    auto* bar = new QWidget(parent);
    bar->setObjectName(QStringLiteral("imageEditStatusBar"));
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme->spaceSM);

    m_statusLabel = new QLabel(bar);
    m_statusLabel->setObjectName(QStringLiteral("imageEditStatus"));
    // Neither band may push the window wider than the panel wants it.
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_statusLabel->setMinimumWidth(0);
    layout->addWidget(m_statusLabel);

    // Indeterminate: the conversion reports no progress fraction. Visible only
    // while a render is actually running.
    m_previewProgress = new QProgressBar(bar);
    m_previewProgress->setObjectName(QStringLiteral("imageEditProgress"));
    m_previewProgress->setRange(0, 0);
    m_previewProgress->setTextVisible(false);
    m_previewProgress->setFixedSize(110, 4);
    m_previewProgress->setVisible(false);
    layout->addWidget(m_previewProgress);

    layout->addStretch();

    m_noticeLabel = new QLabel(bar);
    m_noticeLabel->setObjectName(QStringLiteral("imageEditNotice"));
    m_noticeLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_noticeLabel->setMinimumWidth(0);
    m_noticeLabel->setVisible(false);
    layout->addWidget(m_noticeLabel);
    return bar;
}

void ImageEditDialog::applyTheme()
{
    const auto* theme = ThemeManager::instance()->current();
    if (!theme)
        return;

    // One continuous surface for the whole side column; only the viewport is
    // darker, with a rule keeping the two legible apart.
    if (auto* root = findChild<QWidget*>(QStringLiteral("imageEditRoot"))) {
        root->setStyleSheet(QStringLiteral(
            "QWidget#imageEditRoot { background: %1; color: %2; }"
            "QWidget#imageEditPreviewPane { background: %1; }"
            "QWidget#imageEditPanel { background: %1; border-left: %3px solid %4; }"
            "QWidget#imageNodeSectionHeader { background: %1; border-bottom: %3px solid %4; }"
            "QWidget#imageNodeSectionContents { background: %1; }"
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
    if (m_previewProgress) {
        m_previewProgress->setStyleSheet(QStringLiteral(
            "QProgressBar#imageEditProgress { background: %1; border: none; border-radius: %2px; }"
            "QProgressBar#imageEditProgress::chunk { background: %3; border-radius: %2px; }")
            .arg(theme->colorSurfaceDark.name())
            .arg(theme->radiusSM)
            .arg(theme->colorAccent.name()));
    }
    if (m_stackScroll) {
        m_stackScroll->setStyleSheet(QStringLiteral(
            "QScrollArea#imageEditStack { background: %1; border: none; }"
            "QWidget#imageEditStackViewport { background: %1; }"
            "QWidget#imageEditStackContent { background: %1; }")
            .arg(theme->colorSurface.name()));
    }
    const QString secondary = QStringLiteral("color: %1;").arg(theme->colorTextSecondary.name());
    if (m_statusLabel) m_statusLabel->setStyleSheet(secondary);
    if (m_noticeLabel) m_noticeLabel->setStyleSheet(secondary);
}

// ── Node stack ──────────────────────────────────────────────────────────────

void ImageEditDialog::rebuildStack()
{
    // Rebuilt whole rather than patched: a reorder or a removal changes every
    // section's own index, and the stack is a handful of nodes.
    //
    // deleteLater(), not delete: this runs FROM a section's own
    // remove/move/reset signal, so deleting it outright would free the object
    // that is still emitting. Hidden first so the gap closes immediately
    // rather than at the next event-loop turn.
    while (QLayoutItem* item = m_stackLayout->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    m_rasterSection = nullptr;

    for (int i = 0; i < static_cast<int>(m_stack.size()); ++i) {
        const StackEntry& entry = m_stack[i];
        auto* section = new ImageNodeSection(
            adjustments::displayName(entry.data.type), buildAdjustmentEditor(i),
            ImageNodeSection::Adjustment, entry.open, m_stackHost);
        section->setNodeEnabled(entry.visible);
        section->setOrderAvailability(i > 0, i + 1 < static_cast<int>(m_stack.size()));
        m_stackLayout->addWidget(section);

        connect(section, &ImageNodeSection::enabledChanged, this, [this, i](bool on) {
            m_stack[i].visible = on;
            requestPreview();
        });
        connect(section, &ImageNodeSection::moveUpRequested,
                this, [this, i]() { moveAdjustment(i, -1); });
        connect(section, &ImageNodeSection::moveDownRequested,
                this, [this, i]() { moveAdjustment(i, 1); });
        connect(section, &ImageNodeSection::removeRequested,
                this, [this, i]() { removeAdjustment(i); });
        connect(section, &ImageNodeSection::resetRequested,
                this, [this, i]() { resetAdjustment(i); });
    }

    // The one node that is neither optional nor movable: every image ends up
    // as burn intensities, and this is where that happens.
    m_rasterSection = new ImageNodeSection(tr("Raster Processing"), buildRasterProcessPanel(),
                                            ImageNodeSection::Fixed, true, m_stackHost);
    m_stackLayout->addWidget(m_rasterSection);
    connect(m_rasterSection, &ImageNodeSection::resetRequested, this, [this]() {
        m_raster = RasterProcessData();
        syncRasterControls();
        requestPreview();
    });
    m_stackLayout->addStretch();
    syncRasterControls();
}

QWidget* ImageEditDialog::buildAdjustmentEditor(int index)
{
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 4, 0, 6);
    layout->setSpacing(1);
    const QString type = m_stack[index].data.type;

    // The scalar adjustments are built from the shared spec table, so their
    // ranges here are the ranges adjustments::buildToneLuts() clamps to.
    const std::vector<adjustspec::ParamSpec>& specs = adjustspec::params(type);
    if (!specs.empty()) {
        for (const adjustspec::ParamSpec& spec : specs) {
            auto* row = new ImageAdjustSlider(spec.label, spec.min, spec.max,
                                              spec.defaultValue, spec.decimals);
            row->setToolTip(spec.toolTip);
            row->setValue(m_stack[index].data.params
                              .value(spec.key, spec.defaultValue).toDouble());
            layout->addWidget(row);
            const QString key = spec.key;
            connect(row, &ImageAdjustSlider::valueChanged, this,
                    [this, index, key](double value) {
                if (m_syncing) return;
                m_stack[index].data.params[key] = value;
                requestPreview();
            });
        }
        return panel;
    }

    if (type == QLatin1String("curves")) {
        auto* editor = new CurvesEditorWidget(panel);
        editor->setStandaloneMode(true);
        editor->setCurveData(curves::CurvesData::fromParams(m_stack[index].data.params));
        layout->addWidget(editor);
        connect(editor, &CurvesEditorWidget::curveDataChanged, this, [this, index, editor]() {
            if (m_syncing) return;
            m_stack[index].data.params = editor->curveData().toParams();
            requestPreview();
        });
        return panel;
    }

    if (type == QLatin1String("colorbalance")) {
        auto data = std::make_shared<colorbalance::ColorBalanceData>(
            colorbalance::ColorBalanceData::fromParams(m_stack[index].data.params));
        auto* toneCombo = new QComboBox(panel);
        toneCombo->addItem(tr("Shadows"));
        toneCombo->addItem(tr("Midtones"));
        toneCombo->addItem(tr("Highlights"));
        toneCombo->setCurrentIndex(static_cast<int>(colorbalance::Tone::Midtones));
        layout->addWidget(labelledRow(tr("Tone"), toneCombo, panel));

        const QString axisLabels[colorbalance::kAxisCount] = {
            tr("Cyan / Red"), tr("Magenta / Green"), tr("Yellow / Blue")};
        std::vector<ImageAdjustSlider*> rows;
        for (int axis = 0; axis < colorbalance::kAxisCount; ++axis) {
            auto* row = new ImageAdjustSlider(axisLabels[axis], -100, 100, 0, 0);
            layout->addWidget(row);
            rows.push_back(row);
        }
        auto* preserve = new AppCheckBox(tr("Preserve luminosity"), panel);
        preserve->setChecked(data->preserveLuminosity);
        layout->addWidget(preserve);

        const auto reload = [this, data, toneCombo, rows]() {
            m_syncing = true;
            const auto tone = static_cast<colorbalance::Tone>(toneCombo->currentIndex());
            for (int axis = 0; axis < colorbalance::kAxisCount; ++axis)
                rows[axis]->setValue(data->value(tone, static_cast<colorbalance::Axis>(axis)));
            m_syncing = false;
        };
        reload();
        connect(toneCombo, &QComboBox::currentIndexChanged, this,
                [reload](int) { reload(); });
        for (int axis = 0; axis < colorbalance::kAxisCount; ++axis) {
            connect(rows[axis], &ImageAdjustSlider::valueChanged, this,
                    [this, index, data, toneCombo, axis](double value) {
                if (m_syncing) return;
                data->setValue(static_cast<colorbalance::Tone>(toneCombo->currentIndex()),
                               static_cast<colorbalance::Axis>(axis),
                               static_cast<int>(std::lround(value)));
                m_stack[index].data.params = data->toParams();
                requestPreview();
            });
        }
        connect(preserve, &QCheckBox::toggled, this, [this, index, data](bool on) {
            if (m_syncing) return;
            data->preserveLuminosity = on;
            m_stack[index].data.params = data->toParams();
            requestPreview();
        });
        return panel;
    }

    if (type == QLatin1String("huesaturation")) {
        auto data = std::make_shared<huesaturation::HueSaturationData>(
            huesaturation::HueSaturationData::fromParams(m_stack[index].data.params));
        // The MASTER triple only: the per-band ranges are a colour-grading
        // tool, and what reaches a laser is one grey value per pixel.
        auto* hue = new ImageAdjustSlider(tr("Hue"), -180, 180, 0, 0);
        auto* sat = new ImageAdjustSlider(tr("Saturation"), -100, 100, 0, 0);
        auto* light = new ImageAdjustSlider(tr("Lightness"), -100, 100, 0, 0);
        auto* colorize = new AppCheckBox(tr("Colorize"), panel);
        const auto& master = data->ranges[0];
        m_syncing = true;
        hue->setValue(master.hue);
        sat->setValue(master.saturation);
        light->setValue(master.lightness);
        colorize->setChecked(data->colorize);
        m_syncing = false;
        layout->addWidget(hue);
        layout->addWidget(sat);
        layout->addWidget(light);
        layout->addWidget(colorize);

        const auto push = [this, index, data, hue, sat, light, colorize]() {
            if (m_syncing) return;
            data->ranges[0].hue = static_cast<int>(std::lround(hue->value()));
            data->ranges[0].saturation = static_cast<int>(std::lround(sat->value()));
            data->ranges[0].lightness = static_cast<int>(std::lround(light->value()));
            data->colorize = colorize->isChecked();
            m_stack[index].data.params = data->toParams();
            requestPreview();
        };
        connect(hue, &ImageAdjustSlider::valueChanged, this, [push](double) { push(); });
        connect(sat, &ImageAdjustSlider::valueChanged, this, [push](double) { push(); });
        connect(light, &ImageAdjustSlider::valueChanged, this, [push](double) { push(); });
        connect(colorize, &QCheckBox::toggled, this, [push](bool) { push(); });
        return panel;
    }

    auto* note = new QLabel(tr("This adjustment has no parameters."), panel);
    note->setWordWrap(true);
    layout->addWidget(note);
    return panel;
}

void ImageEditDialog::addAdjustment(const QString& type)
{
    if (!adjustments::isKnown(type))
        return;
    StackEntry entry;
    entry.data.type = type;
    entry.data.params = adjustspec::defaultParams(type);
    entry.visible = true;
    entry.sourceIndex = -1;
    entry.open = true;
    // Newest on top, the same end of the stack the layer panel puts a new
    // adjustment at -- and the end that is applied LAST.
    m_stack.insert(m_stack.begin(), std::move(entry));
    // An insertion shifts every existing entry's index, and sourceIndex is
    // what preserves each reused adjustment's mask across Apply; it travels
    // with the entry, so nothing has to be renumbered here.
    rebuildStack();
    requestPreview();
}

void ImageEditDialog::moveAdjustment(int index, int delta)
{
    const int target = index + delta;
    if (index < 0 || index >= static_cast<int>(m_stack.size())
        || target < 0 || target >= static_cast<int>(m_stack.size())) {
        return;
    }
    std::swap(m_stack[index], m_stack[target]);
    rebuildStack();
    requestPreview();
}

void ImageEditDialog::removeAdjustment(int index)
{
    if (index < 0 || index >= static_cast<int>(m_stack.size()))
        return;
    m_stack.erase(m_stack.begin() + index);
    rebuildStack();
    requestPreview();
}

void ImageEditDialog::resetAdjustment(int index)
{
    if (index < 0 || index >= static_cast<int>(m_stack.size()))
        return;
    m_stack[index].data.params = adjustspec::defaultParams(m_stack[index].data.type);
    rebuildStack();
    requestPreview();
}

// ── Raster Processing node ──────────────────────────────────────────────────

QWidget* ImageEditDialog::buildRasterProcessPanel()
{
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 4, 0, 6);
    layout->setSpacing(1);

    m_modeCombo = new QComboBox(panel);
    for (const rasterprocess::ModeInfo& info : rasterprocess::modes())
        m_modeCombo->addItem(info.displayName, info.id);
    m_modeCombo->setToolTip(tr("How tone becomes burn intensity."));
    layout->addWidget(labelledRow(tr("Mode"), m_modeCombo, panel));

    m_algorithmCombo = new QComboBox(panel);
    m_algorithmRow = labelledRow(tr("Algorithm"), m_algorithmCombo, panel);
    layout->addWidget(m_algorithmRow);

    m_thresholdRow = new ImageAdjustSlider(tr("Threshold"), 0, 255, 128, 0);
    m_thresholdRow->setToolTip(tr("Tones at or below this burn; lighter ones are skipped."));
    layout->addWidget(m_thresholdRow);

    m_gammaRow = new ImageAdjustSlider(tr("Gamma"), 0.1, 4.0, 1.0, 2);
    m_gammaRow->setToolTip(tr("Tonal response. Above 1 burns midtones lighter."));
    layout->addWidget(m_gammaRow);

    // No "Min power" row: the low end of the power range is the OPERATION's
    // (OperationParams::minPower01, edited on the operation card and in the
    // preset editor), applied by the backend when the job is compiled. This
    // dialog prepares the image -- which pixels burn, and how dark -- and a
    // power floor was never a fact about the image.

    m_cellRow = new ImageAdjustSlider(tr("Cell size"), 2, 32, 8, 0);
    m_cellRow->setToolTip(tr("Halftone cell, in burn pixels."));
    layout->addWidget(m_cellRow);

    m_angleRow = new ImageAdjustSlider(tr("Screen angle"), 0, 90, 45, 0);
    layout->addWidget(m_angleRow);

    m_shapeCombo = new QComboBox(panel);
    for (const rasterprocess::ShapeInfo& info : rasterprocess::halftoneShapes())
        m_shapeCombo->addItem(info.displayName, info.shape);
    m_shapeRow = labelledRow(tr("Dot shape"), m_shapeCombo, panel);
    layout->addWidget(m_shapeRow);

    m_invertCheck = new AppCheckBox(tr("Invert"), panel);
    m_invertCheck->setToolTip(tr("Burn the light areas instead of the dark ones."));
    layout->addWidget(m_invertCheck);

    // D4: both read a neighbourhood, so they are pre-filters of this node
    // rather than adjustment layers -- the per-pixel adjustment model (and its
    // shader) cannot express either.
    m_sharpenRow = new ImageAdjustSlider(tr("Sharpen"), 0, 100, 0, 0);
    m_sharpenRow->setToolTip(tr("Unsharp mask applied before the conversion."));
    layout->addWidget(m_sharpenRow);

    m_denoiseRow = new ImageAdjustSlider(tr("Denoise"), 0, 100, 0, 0);
    m_denoiseRow->setToolTip(
        tr("Edge-preserving noise reduction applied before the conversion."));
    layout->addWidget(m_denoiseRow);

    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        if (m_syncing) return;
        m_raster.mode = rasterprocess::modeFromId(
            m_modeCombo->currentData().toString(), m_raster.mode);
        syncRasterControls();
        requestPreview();
    });
    connect(m_algorithmCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        if (m_syncing) return;
        m_raster.algorithm = rasterprocess::algorithmFromId(
            m_algorithmCombo->currentData().toString(), m_raster.algorithm);
        requestPreview();
    });
    connect(m_shapeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        if (m_syncing) return;
        m_raster.halftoneShape = m_shapeCombo->currentData().toInt();
        requestPreview();
    });
    const auto bind = [this](ImageAdjustSlider* row, const std::function<void(double)>& set) {
        connect(row, &ImageAdjustSlider::valueChanged, this, [this, set](double value) {
            if (m_syncing) return;
            set(value);
            requestPreview();
        });
    };
    bind(m_thresholdRow, [this](double v) { m_raster.thresholdLevel = static_cast<int>(std::lround(v)); });
    bind(m_gammaRow, [this](double v) { m_raster.gamma = v; });
    bind(m_cellRow, [this](double v) { m_raster.halftoneCellPx = static_cast<int>(std::lround(v)); });
    bind(m_angleRow, [this](double v) { m_raster.halftoneAngleDeg = v; });
    bind(m_sharpenRow, [this](double v) { m_raster.preSharpen = static_cast<int>(std::lround(v)); });
    bind(m_denoiseRow, [this](double v) { m_raster.preDenoise = static_cast<int>(std::lround(v)); });
    connect(m_invertCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (m_syncing) return;
        m_raster.invert = on;
        requestPreview();
    });
    return panel;
}

void ImageEditDialog::syncRasterControls()
{
    if (!m_modeCombo)
        return;
    m_syncing = true;

    const QString modeId = rasterprocess::modeId(m_raster.mode);
    for (int i = 0; i < m_modeCombo->count(); ++i) {
        if (m_modeCombo->itemData(i).toString() == modeId) {
            m_modeCombo->setCurrentIndex(i);
            break;
        }
    }

    // Only the kernels this mode can actually run: Bayer is not an
    // error-diffusion kernel and the eight diffusions are not ordered ones,
    // so offering all ten under either mode would offer a no-op.
    const bool ordered = m_raster.mode == RasterMode::Ordered;
    m_algorithmCombo->clear();
    for (const rasterprocess::AlgorithmInfo& info : rasterprocess::algorithms()) {
        if (info.ordered != ordered) continue;
        m_algorithmCombo->addItem(info.displayName, info.id);
    }
    if (m_raster.usesAlgorithm()) {
        const QString wanted = rasterprocess::algorithmId(m_raster.algorithm);
        int index = m_algorithmCombo->findData(wanted);
        if (index < 0) {
            // Switching mode can orphan the stored kernel (Floyd-Steinberg
            // under Ordered); fall back to this mode's first one and keep the
            // working copy in step with what the combo shows.
            index = 0;
            m_raster.algorithm = rasterprocess::algorithmFromId(
                m_algorithmCombo->itemData(0).toString(), m_raster.algorithm);
        }
        m_algorithmCombo->setCurrentIndex(index);
    }

    m_thresholdRow->setValue(m_raster.thresholdLevel);
    m_gammaRow->setValue(m_raster.gamma);
    m_cellRow->setValue(m_raster.halftoneCellPx);
    m_angleRow->setValue(m_raster.halftoneAngleDeg);
    const int shapeIndex = m_shapeCombo->findData(m_raster.halftoneShape);
    if (shapeIndex >= 0) m_shapeCombo->setCurrentIndex(shapeIndex);
    m_invertCheck->setChecked(m_raster.invert);
    m_sharpenRow->setValue(m_raster.preSharpen);
    m_denoiseRow->setValue(m_raster.preDenoise);

    const bool halftone = m_raster.mode == RasterMode::Halftone;
    const bool grayscale = m_raster.mode == RasterMode::Grayscale;
    m_algorithmRow->setVisible(m_raster.usesAlgorithm());
    m_thresholdRow->setVisible(m_raster.mode == RasterMode::Threshold);
    m_gammaRow->setVisible(grayscale || halftone);
    m_cellRow->setVisible(halftone);
    m_angleRow->setVisible(halftone);
    m_shapeRow->setVisible(halftone);

    m_syncing = false;
}

// ── Preview ─────────────────────────────────────────────────────────────────

std::shared_ptr<LayerTreeNode> ImageEditDialog::buildWorkingNode() const
{
    // shallowClone is the COW snapshot made for off-thread compositing: it
    // shares pixel buffers (which detach on write) and copies the small
    // payloads. The parent pointer is restored because accumulatedTransform()
    // walks it, and dropping it would place the image as if its groups had no
    // transform at all.
    std::shared_ptr<LayerTreeNode> clone = m_node.shallowClone();
    clone->parent = m_node.parent;
    clone->children.clear();

    // The node's own adjustment children, in the order sourceIndex counts
    // them -- the same sequence ImageController::applyImagePreparation walks.
    std::vector<const LayerTreeNode*> existing;
    for (const auto& child : m_node.children) {
        if (child && child->isAdjustmentLayer())
            existing.push_back(child.get());
    }

    for (const StackEntry& entry : m_stack) {
        std::unique_ptr<LayerTreeNode> adj;
        if (entry.sourceIndex >= 0
            && entry.sourceIndex < static_cast<int>(existing.size())) {
            // A REUSED adjustment is snapshotted rather than rebuilt, because
            // Apply reuses it too: its mask, opacity and Fill survive into the
            // document, and computeEffectedImage() weighs the adjustment by all
            // three. Rebuilding it bare here meant the preview showed a masked
            // adjustment applied everywhere at full strength -- the preview
            // disagreeing with the job it exists to be.
            adj = existing[entry.sourceIndex]->shallowClone();
            adj->children.clear();
        } else {
            adj = std::make_unique<LayerTreeNode>();
            adj->type = LayerTreeNode::Type::Adjustment;
        }
        adj->adjustment = std::make_shared<AdjustmentData>(entry.data);
        adj->visible = entry.visible;
        adj->parent = clone.get();
        if (adj->layer) adj->layer->owner = adj.get();
        clone->children.push_back(std::move(adj));
    }
    clone->invalidateEffects();
    return clone;
}

void ImageEditDialog::requestPreview()
{
    if (m_previewDebounce)
        m_previewDebounce->start();
    refreshStatus();
}

void ImageEditDialog::startPreview()
{
    if (!m_previewWatcher)
        return;
    // Superseded jobs are discarded by generation rather than cancelled: the
    // conversion is a tight pixel loop with nothing to interrupt it at.
    const quint64 generation = ++m_previewGeneration;
    std::shared_ptr<LayerTreeNode> working = buildWorkingNode();
    const RasterProcessData cfg = m_raster;
    const QSize docPx = m_docPx;
    const double docDpi = m_docDpi;
    const double dpi = m_dpi;
    const bool needOriginal = m_original.isNull();
    // Its own snapshot, not the live node: computeEffectedImage() writes the
    // node's mutable bake caches, so resolving the live one off this thread
    // would race the canvas doing the same thing.
    std::shared_ptr<LayerTreeNode> base;
    if (needOriginal) {
        base = m_node.shallowClone();
        base->parent = m_node.parent;
        base->children.clear();
        base->invalidateEffects();
    }

    m_previewWatcher->setFuture(QtConcurrent::run(
        [generation, working, cfg, docPx, docDpi, dpi, base]() {
            PreviewResult result;
            result.generation = generation;
            // The SAME pair the toolpath is generated from (D2): resolve the
            // object at the operation's DPI, then convert. A second
            // implementation here is exactly what would let the preview lie.
            const cam::JobObjectRaster payload =
                cam::resolveRasterObject(*working, docPx, docDpi, dpi);
            if (payload.width <= 0 || payload.height <= 0)
                return result;
            const cam::GraySource src{payload.gray.data(), payload.width,
                                      payload.width, payload.height};
            result.processed = intensityToInk(cam::convertRaster(src, cfg));
            result.rasterWidth = payload.width;
            result.rasterHeight = payload.height;
            result.widthMm = units::umToMm(payload.stepXUm * payload.width);
            result.heightMm = units::umToMm(payload.stepYUm * payload.height);
            if (base) {
                // The source tone on the same grid, with no adjustments and no
                // conversion: the comparison half never changes, so it is
                // produced once.
                result.original = grayToImage(
                    cam::resolveRasterObject(*base, docPx, docDpi, dpi));
            }
            return result;
        }));
    if (m_previewProgress)
        m_previewProgress->setVisible(true);
    refreshStatus();
}

void ImageEditDialog::previewFinished()
{
    // A finished() left over from a future that setFuture() has already
    // replaced: result() on the NEW, still-running one would block the UI
    // thread until it completes. Its own finished() is still coming.
    if (!m_previewWatcher->isFinished())
        return;
    const PreviewResult result = m_previewWatcher->result();
    if (m_previewProgress)
        m_previewProgress->setVisible(false);
    // A render the user has already edited past must not land on screen.
    if (result.generation < m_shownGeneration)
        return;
    m_shownGeneration = result.generation;

    if (result.processed.isNull()) {
        m_previewError = tr("This layer has no pixels to engrave.");
        refreshStatus();
        return;
    }
    m_previewError.clear();
    m_processed = result.processed;
    if (!result.original.isNull())
        m_original = result.original;
    m_rasterWidth = result.rasterWidth;
    m_rasterHeight = result.rasterHeight;
    m_widthMm = result.widthMm;
    m_heightMm = result.heightMm;

    if (m_histogramCache) {
        HistogramGenerator::Options options;
        options.source = HistogramSource::EntireImage;
        options.autoDownsample = true;
        options.maxSampledPixels = 500'000;
        HistogramKey key;
        key.generation = ++m_histogramGeneration;
        key.source = HistogramSource::EntireImage;
        m_histogramCache->request(m_processed.convertToFormat(QImage::Format_RGBA8888),
                                  QImage(), key, options);
    }

    updateZoomControls();
    updateDisplayedImage();
    refreshStatus();
}

void ImageEditDialog::updateDisplayedImage()
{
    if (!m_preview)
        return;
    const QImage primary = (m_showOriginal && !m_splitView && !m_original.isNull())
        ? m_original : m_processed;
    if (primary.isNull())
        return;

    const QSize frame = frameSize();
    if (frame.isEmpty())
        return;
    const double zoom = effectiveZoom();
    const QSize content(std::max(1, qRound(frame.width() * zoom)),
                        std::max(1, qRound(frame.height() * zoom)));
    // The view re-anchors its pan around the viewport centre when the frame
    // size changes, so it has to learn the new size before being asked where
    // the viewport now sits.
    m_preview->setContentSize(content);

    // Only the visible part is composed, plus a margin so a pan drag does not
    // immediately expose unpainted pasteboard. Scaling the whole frame would
    // allocate gigabytes at the top of the zoom range.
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

    const QPixmap tile = composeTile(primary);
    m_splitTile = m_splitView ? composeTile(m_original) : QPixmap();
    m_preview->setTile(tileRect.topLeft(), tile, m_splitTile);
}

void ImageEditDialog::refreshStatus()
{
    if (!m_statusLabel)
        return;
    const bool rendering = (m_previewWatcher && m_previewWatcher->isRunning())
        || (m_previewDebounce && m_previewDebounce->isActive());

    if (!m_previewError.isEmpty()) {
        m_statusLabel->setText(m_previewError);
    } else if (m_rasterWidth <= 0) {
        m_statusLabel->setText(rendering ? tr("Rendering…") : QString());
    } else {
        QString text = tr("%1 × %2 burn pixels · %3 × %4 mm at %5 dpi")
            .arg(m_rasterWidth).arg(m_rasterHeight)
            .arg(m_widthMm, 0, 'f', 1).arg(m_heightMm, 0, 'f', 1)
            .arg(m_dpi, 0, 'f', 0);
        if (m_showOriginal && !m_splitView)
            text = tr("Source image · ") + text;
        if (rendering)
            text += tr(" · rendering…");
        m_statusLabel->setText(text);
    }
    m_statusLabel->setToolTip(m_statusLabel->text());

    // The one thing about this node a user cannot see in the preview: a
    // modulated raster needs M4, or the engraving burns dark wherever the head
    // accelerates. JobValidator refuses to let a job run without saying so
    // too; this is the same fact, where the choice is made.
    const bool modulated = m_raster.mode == RasterMode::Grayscale
        || m_raster.mode == RasterMode::Halftone;
    if (m_noticeLabel) {
        m_noticeLabel->setVisible(modulated);
        m_noticeLabel->setText(
            tr("Modulated power — set the operation's power mode to Dynamic (M4)"));
        m_noticeLabel->setToolTip(m_noticeLabel->text());
    }
}

// ── Zoom ────────────────────────────────────────────────────────────────────

QSize ImageEditDialog::frameSize() const
{
    if (m_rasterWidth > 0 && m_rasterHeight > 0)
        return QSize(m_rasterWidth, m_rasterHeight);
    return m_processed.size();
}

double ImageEditDialog::effectiveZoom() const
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
    // No lower clamp: a frame too large to fit even at the minimum zoom must
    // still report what it is actually showing, or the composed tile and the
    // viewport would disagree about where the frame is.
    return std::min(fit, kMaxZoom);
}

void ImageEditDialog::setZoom(double zoom)
{
    m_fitToWindow = false;
    m_zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    updateZoomControls();
    updateDisplayedImage();
}

void ImageEditDialog::setFitToWindow()
{
    m_fitToWindow = true;
    updateZoomControls();
    updateDisplayedImage();
}

void ImageEditDialog::zoomStep(int direction)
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

void ImageEditDialog::updateZoomControls()
{
    if (!m_zoomBox)
        return;
    // The readout is the zoom actually on screen, Fit included.
    m_zoomBox->setZoom(static_cast<float>(effectiveZoom()));
    const QSignalBlocker fitBlocker(m_fitButton);
    const QSignalBlocker hundredBlocker(m_hundredButton);
    m_fitButton->setChecked(m_fitToWindow);
    m_hundredButton->setChecked(!m_fitToWindow && std::abs(m_zoom - 1.0) < 0.001);
}

void ImageEditDialog::resizeEvent(QResizeEvent* event)
{
    QDialog::resizeEvent(event);
    if (m_fitToWindow)
        updateZoomControls();
    updateDisplayedImage();
}
