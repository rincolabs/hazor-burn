#include "MainWindow.hpp"
#include <QAbstractSpinBox>
#include "core/AdjustmentTypes.hpp"
#include "core/AppPaths.hpp"
#include "core/CrashHandler.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "geometry/Units.hpp"
#include "core/LayerTreeNode.hpp"
#include "transform/TransformController.hpp"
#include "core/ViewportCamera.hpp"
#include "renderer/CanvasView.hpp"
#include "ui/AppMessageDialog.hpp"
#include "ui/LayerPanel.hpp"
#include "ui/LayerStylesDialog.hpp"
#include "ui/PropertiesPanel.hpp"
#include "ui/ToneAdjustmentWidget.hpp"
#include "ui/image/ImageEditDialog.hpp"
#include "ui/image/ImageTraceDialog.hpp"
#include "ui/CurvesEditorWidget.hpp"
#include "ui/HueSaturationAdjustmentWidget.hpp"
#include "ui/HistogramPanel.hpp"
#include "ui/HistoryPanel.hpp"
#include "ui/OperationFlowPanel.hpp"
#include "ui/OperationSettingsDialog.hpp"
#include "ui/ArrayDialog.hpp"
#include "ui/HelpersPanel.hpp"
#include "ui/OffsetShapesDialog.hpp"
#include "ui/TestGridDialog.hpp"
#include "ui/BottomPanelBar.hpp"
#include "ui/ConsolePanel.hpp"
#include "ui/QuickOperationsPanel.hpp"
#include "ui/MachinePanel.hpp"
#include "ui/MachineBottomPanel.hpp"
#include "ui/machine/rml/MachineCalibrationScreen.hpp"
#include "ui/machine/rml/ManageMachinesScreen.hpp"
#include "ui/SafetyDisclaimerScreen.hpp"
#include "presets/PresetStore.hpp"
#include "presets/RuntimePresetService.hpp"
#include "ui/presets/PresetManagerScreen.hpp"
#include "ui/presets/PresetPicker.hpp"
#include "ui/presets/MaterialDialog.hpp"
#include "ui/rmlui/RmlUiDialog.hpp"
#include "machine/simulator/SimulatorEngine.hpp"
#include "ui/preview/PreviewController.hpp"
#include "ui/machine/VirtualMachineWindow.hpp"
#include "ui/machine/LiveMonitorWindow.hpp"
#include "ui/machine/BurnWorkspaceDialog.hpp"
#include "machine/profile/VirtualMachine.hpp"
#include "ui/JobProgressPanel.hpp"
#include "machine/calibration/CalibrationHelpers.hpp"
#include "machine/execution/MachineController.hpp"
#include "machine/profile/MachineStore.hpp"
#include "machine/transport/DeviceDiscovery.hpp"
#include "ui/LayerPanel.hpp"
#include "ui/SwatchesPanel.hpp"
#include "ui/ColorMixerPanel.hpp"
#include "ui/ColorPaletteBar.hpp"
#include "ui/ToolOptionsBar.hpp"
#include "ui/AlignBar.hpp"
#include "ui/IconUtils.hpp"
#include "ui/ToolsPanel.hpp"
#include "ui/CustomShapesPanel.hpp"
#include "ui/TitleBar.hpp"
#include "ui/HomeWorkspace.hpp"
#include "ui/NewDocumentDialog.hpp"
#include "ui/AgentConfigWidget.hpp"
#include "ui/ResizeLayerDialog.hpp"
#include "ui/dialogs/AdjustColorDialog.hpp"
#include "ui/dialogs/GaussianBlurDialog.hpp"
#include "ui/dialogs/SharpenDialog.hpp"
#include "ui/dialogs/MedianBlurDialog.hpp"
#include "ui/dialogs/EdgeDetectDialog.hpp"
#include "ui/dialogs/PosterizeDialog.hpp"
#include "ui/dialogs/ThresholdDialog.hpp"
#include "ui/dialogs/NoiseReduceDialog.hpp"
#include "ui/dialogs/RemoveBgDialog.hpp"
#include "ui/ShortcutManager.hpp"
#include "ui/AppSettingsDialog.hpp"
#include "ui/OptimizationSettings.hpp"
#include "mcp/McpServer.hpp"
#include "mcp/McpSettings.hpp"
#include "ui/GenerativeFillDialog.hpp"
#include "ui/ProgressDialog.h"
#include "ui/ZoomComboBox.hpp"
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include "ui/dialogs/ToolDialog.hpp"
#include "ui/RefineEdgeDialog.hpp"
#include "controller/Commands.hpp"
#include "core/ColorEngine.hpp"
#include "core/SwatchManager.hpp"
#include "core/GridTypes.hpp"
#include "core/GuideTypes.hpp"
#include "colorpicker/ColorPickerDialog.hpp"
#include "colorpicker/CanvasColorPickSource.hpp"

#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "core/LayerEffect.hpp"
#include "io/ImageIO.hpp"
#include "io/ProjectFileService.hpp"
#include "smartobject/ContainerRegistry.hpp"
#include "smartobject/DocumentContainer.hpp"
#include "smartobject/SmartObjectTransfer.hpp"
#include "io/RecentFilesManager.hpp"
#include "color/ColorManagementService.hpp"
#include "color/ColorProfile.hpp"
#include "ui/color/AssignProfileDialog.hpp"
#include "ui/color/ConvertToProfileDialog.hpp"
#include "ui/color/MissingProfileDialog.hpp"
#include "ui/color/ProfileMismatchDialog.hpp"
#include "ui/color/SoftProofDialog.hpp"

#include "controller/ImageController.hpp"
#include "tools/ToolExecutor.hpp"
#include "agent/AgentController.hpp"
#include "agent/AgentPresetManager.hpp"

#include <QMenuBar>
#include <QMenu>
#include <QInputDialog>
#include <QShortcut>
#include <QSignalBlocker>
#include <QApplication>
#include <QCloseEvent>
#include <QLineEdit>
#include "shape/ShapePresetFactory.hpp"
#include "shape/PathOps.hpp"
#include "io/VectorImportManager.hpp"
#include "io/SvgDocumentIO.hpp"
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QToolBar>
#include <QDebug>
#include <QDockWidget>
#include <QHash>
#include <QPointer>
#include <QChildEvent>
#include <QFileDialog>
#include <QDesktopServices>
#include <QFontDialog>
#include <QMessageBox>
#include <QOpenGLWidget>
#include <QPushButton>
#include <QLabel>
#include <QPainter>
#include <QImage>
#include <QPixmap>
#include <QGuiApplication>
#include <QWindow>
#include <QResizeEvent>
#include <QScrollArea>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QSizePolicy>
#include <QTimer>
#include <QMimeData>
#include <QUrl>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <QDockWidget>
#include <QTabBar>

static QString formattedZoomPercent(float zoom)
{
    const double percent = std::max(0.0, static_cast<double>(zoom) * 100.0);
    QString value = QString::number(percent, 'f', 1);
    if (value.endsWith(QStringLiteral(".0")))
        value.chop(2);
    return value;
}

static QString documentColorModeFromSetting(const QString& setting)
{
    if (setting.startsWith(QStringLiteral("CMYK"), Qt::CaseInsensitive))
        return QStringLiteral("CMYK Color");
    if (setting.startsWith(QStringLiteral("Grayscale"), Qt::CaseInsensitive))
        return QStringLiteral("Grayscale");
    return QStringLiteral("RGB Color");
}

static int documentBitDepthFromSetting(const QString& setting)
{
    return setting.contains(QStringLiteral("16")) ? 16 : 8;
}

static QString documentColorModeSetting(const QString& colorMode, int bitDepth)
{
    return QStringLiteral("%1, %2 bit").arg(colorMode).arg(bitDepth);
}

static int shapeToolTypeForPreset(const QString& presetId)
{
    if (presetId == QLatin1String("ellipse")) return 1;
    if (presetId == QLatin1String("line")) return 2;
    if (presetId == QLatin1String("polygon")) return 3;
    if (presetId == QLatin1String("arrow")) return 4;
    if (presetId == QLatin1String("star")) return 5;
    if (presetId == QLatin1String("custom-svg-icon")) return 6;
    return 0;
}

// Does a registered vector adapter claim this file? Qt's bundled SVG
// image-format plugin makes QImageReader::canRead() return true for an .svg
// path, which is what lets a dropped SVG reach the raster import path at all.
// It must never be handed to that path, though: importDroppedPaths() routes
// every vector format through ImageController::importVectorDocument (the same
// importer as File > Import Vector) instead of rasterizing it.
static bool isVectorDropPath(const QString& path)
{
    return vectorImportManager().adapterForFile(path) != nullptr;
}

static bool isSupportedDropImagePath(const QString& path)
{
    // .hburn isn't an image codec format — it's the project container, opened
    // via loadProjectAsNewTab() — so it must be special-cased here or a
    // dragged project is silently rejected before the drop even fires. The
    // vector formats need the same exemption: the codec registry has never
    // heard of .dxf, so without this a dragged drawing is dropped on the
    // floor before importDroppedPaths() can route it (only .svg sneaks
    // through, via Qt's SVG image plugin).
    return imageCodecRegistry().findReader(path) != nullptr
        || isVectorDropPath(path)
        || path.endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive);
}

// Size for a brand-new document opened from a dropped vector file. A file that
// states real units (an SVG width="300mm", a DXF with $INSUNITS) gets a pixel
// grid matching that physical size at the document's default resolution, so
// the artwork isn't silently rescaled; one with no stated size falls back to
// the same default a failed raster decode already uses —
// ImageController::importVectorDocument fits the geometry into whatever
// document size it is given, uniformly, so the fallback never distorts it.
static QSize vectorDocumentPixelSize(const QString& path, double dpi)
{
    const ImportedVectorDocument imported = vectorImportManager().importFile(path);
    if (imported.success && imported.hasPhysicalSize
        && imported.physicalSizeMm.width() > 0.0 && imported.physicalSizeMm.height() > 0.0) {
        return QSize(std::max(1, qRound(units::mmToPx(imported.physicalSizeMm.width(), dpi))),
                     std::max(1, qRound(units::mmToPx(imported.physicalSizeMm.height(), dpi))));
    }
    return QSize(1024, 768);
}

static QStringList extractValidDropImagePaths(const QMimeData* mime)
{
    QStringList out;
    if (!mime || !mime->hasUrls()) return out;
    for (const QUrl& u : mime->urls()) {
        if (!u.isLocalFile()) continue;
        const QString path = u.toLocalFile();
        if (isSupportedDropImagePath(path))
            out.push_back(path);
    }
    return out;
}

constexpr auto kColorGroup = "colorManagement";

// Upper bound on a new document's pixel grid, per axis. This is a limit on how
// finely a work area is SAMPLED, not on how large it may be: a document stated
// in physical units keeps its millimetres and has its preview resolution
// lowered instead (see createDocumentFromSettings). Picked so the common
// large-bed cases stay exact — 1000 × 1000 mm at 300 dpi is 11811 px, and even
// at 600 dpi it is 23622 — while a mistyped resolution cannot ask for a
// billion-pixel canvas.
constexpr int kMaxCanvasDimension = 30000;

static MissingProfilePolicy policyFromChoice(MissingProfileUserChoice choice)
{
    switch (choice) {
    case MissingProfileUserChoice::LeaveUntagged:
        return MissingProfilePolicy::LeaveUntagged;
    case MissingProfileUserChoice::AssignWorking:
        return MissingProfilePolicy::AssignWorkingSpace;
    case MissingProfileUserChoice::AssignSRgb:
        return MissingProfilePolicy::AssumeSRgb;
    }
    return MissingProfilePolicy::AssumeSRgb;
}

static ProfileMismatchPolicy policyFromChoice(ProfileMismatchUserChoice choice)
{
    switch (choice) {
    case ProfileMismatchUserChoice::PreserveEmbedded:
        return ProfileMismatchPolicy::PreserveEmbeddedProfile;
    case ProfileMismatchUserChoice::ConvertToWorking:
        return ProfileMismatchPolicy::ConvertToWorkingSpace;
    case ProfileMismatchUserChoice::AssignWorking:
        return ProfileMismatchPolicy::AssignWorkingSpace;
    }
    return ProfileMismatchPolicy::PreserveEmbeddedProfile;
}

static ColorProfile profileAfterMissingPolicy(const DocumentImage& image,
                                              const OpenColorPolicyContext& context)
{
    if (image.colorProfile.isValid())
        return image.colorProfile;

    switch (context.missingProfilePolicy) {
    case MissingProfilePolicy::AssumeSRgb:
        return ColorProfile::sRgb();
    case MissingProfilePolicy::AssignWorkingSpace:
        return context.workingSpace.isValid() ? context.workingSpace : ColorProfile::sRgb();
    case MissingProfilePolicy::AskUser:
    case MissingProfilePolicy::LeaveUntagged:
        break;
    }
    return ColorProfile::invalid();
}

static void persistMissingPolicy(MissingProfilePolicy policy)
{
    QSettings settings;
    settings.beginGroup(QString::fromLatin1(kColorGroup));
    settings.setValue(QStringLiteral("missingProfilePolicy"), static_cast<int>(policy));
    settings.endGroup();
    ColorManagementService::instance().reloadSettings();
}

static void persistMismatchPolicy(ProfileMismatchPolicy policy)
{
    QSettings settings;
    settings.beginGroup(QString::fromLatin1(kColorGroup));
    settings.setValue(QStringLiteral("profileMismatchPolicy"), static_cast<int>(policy));
    settings.endGroup();
    ColorManagementService::instance().reloadSettings();
}

static std::optional<ColorManagedOpenResult> prepareImageForOpenWithDialogs(
    QWidget* parent,
    const DocumentImage& image,
    OpenColorPolicyContext context)
{
    if (!context.workingSpace.isValid())
        context.workingSpace = ColorProfile::sRgb();

    if (!image.colorProfile.isValid()
        && context.missingProfilePolicy == MissingProfilePolicy::AskUser) {
        MissingProfileDialog dialog(context.workingSpace, parent);
        if (dialog.exec() != QDialog::Accepted)
            return std::nullopt;

        context.missingProfilePolicy = policyFromChoice(dialog.choice());
        if (dialog.dontAskAgain())
            persistMissingPolicy(context.missingProfilePolicy);
    }

    const ColorProfile mismatchSource = profileAfterMissingPolicy(image, context);
    if (mismatchSource.isValid()
        && context.workingSpace.isValid()
        && !mismatchSource.equivalentTo(context.workingSpace)
        && context.mismatchPolicy == ProfileMismatchPolicy::AskUser) {
        ProfileMismatchDialog dialog(mismatchSource, context.workingSpace, parent);
        if (dialog.exec() != QDialog::Accepted)
            return std::nullopt;

        context.mismatchPolicy = policyFromChoice(dialog.choice());
        if (dialog.dontAskAgain())
            persistMismatchPolicy(context.mismatchPolicy);
    }

    ColorManagedOpenResult result =
        ColorManagementService::instance().prepareImageForOpen(image, context);

    const QString iccWarning = image.metadata.value(QStringLiteral("iccWarning")).toString();
    if (!iccWarning.isEmpty()) {
        result.warningMessage = result.warningMessage.isEmpty()
            ? iccWarning
            : QStringLiteral("%1 %2").arg(result.warningMessage, iccWarning);
    }
    return result;
}

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    resize(1400, 850);
    setWindowTitle(tr("Hazor Burn"));
    setAcceptDrops(true);

    m_toolExecutor = new ToolExecutor(nullptr);
    m_colorEngine = new ColorEngine(this);

    // The colour dialogs are opened from panels, tool options and adjustment
    // editors, none of which knows about documents or tabs. Give them one way to
    // reach the canvas the user is looking at: the resolver is consulted per
    // call, so it keeps up with every tab switch on its own. The QPointer keeps
    // a dialog that outlives this window from calling into freed memory.
    CanvasColorPickSource::setResolver([self = QPointer<MainWindow>(this)]() -> CanvasView* {
        return self ? self->m_canvas : nullptr;
    });

    m_agentController = new AgentController(m_toolExecutor, this);
    m_presetManager = new AgentPresetManager(this);

    m_useCustomTitleBar = TitleBar::isSupportedPlatform();

    if (m_useCustomTitleBar) {
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);

        m_titleBar = new TitleBar(this);
        m_titleBar->setGeometry(0, 0, width(), TitleBar::kBarHeight);
        setContentsMargins(0, TitleBar::kBarHeight, 0, 0);

        connect(m_titleBar, &TitleBar::minimizeClicked, this, &MainWindow::onMinimize);
        connect(m_titleBar, &TitleBar::maximizeClicked, this, &MainWindow::onMaximizeRestore);
        connect(m_titleBar, &TitleBar::closeClicked, this, &MainWindow::onCloseWindow);
    }

    // Qt 6.4+ recreates an already-visible native window when its first
    // QOpenGLWidget is added because the surface changes from RasterSurface to
    // OpenGLSurface. Home deliberately starts without a document/CanvasView,
    // so prime the widget hierarchy before MainWindow is shown. This hidden
    // anchor owns no document and never initializes editor rendering resources.
    auto* openGlSurfaceAnchor = new QOpenGLWidget(this);
    openGlSurfaceAnchor->setObjectName(QStringLiteral("OpenGLSurfaceAnchor"));
    openGlSurfaceAnchor->setFixedSize(0, 0);
    openGlSurfaceAnchor->hide();


    // Build the main menu on a standalone QMenuBar. When the custom title bar is
    // active it is embedded into the title bar (see below); otherwise it falls
    // back to the traditional QMainWindow menu bar. The same instance, actions
    // and shortcuts are used either way — no duplicate menu tree.
    auto* mainMenuBar = new QMenuBar(this);
    mainMenuBar->setStyleSheet(QStringLiteral(
        "QMenuBar { padding-top: 6px; padding-bottom: 4px; }"));

    auto* fileMenu = mainMenuBar->addMenu(tr("&File"));

    auto* newAction = fileMenu->addAction(tr("&New..."));
    newAction->setShortcut(QKeySequence::New);
    ShortcutManager::instance()->registerAction("file.new", newAction);
    connect(newAction, &QAction::triggered, this, &MainWindow::onNewFile);

    auto* openAction = fileMenu->addAction(tr("&Open..."));
    openAction->setShortcut(QKeySequence::Open);
    ShortcutManager::instance()->registerAction("file.open", openAction);
    connect(openAction, &QAction::triggered, this, &MainWindow::onOpenFile);

    m_openRecentMenu = fileMenu->addMenu(tr("Open &Recent"));
    m_openRecentMenu->setToolTipsVisible(true);
    connect(m_openRecentMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildOpenRecentMenu);

    auto* saveAction = fileMenu->addAction(tr("&Save..."));
    saveAction->setShortcut(QKeySequence::Save);
    ShortcutManager::instance()->registerAction("file.save", saveAction);
    connect(saveAction, &QAction::triggered, this, &MainWindow::onSaveFile);

    auto* saveAsAction = fileMenu->addAction(tr("Save &As..."));
    saveAsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_S));
    ShortcutManager::instance()->registerAction("file.save_as", saveAsAction);
    connect(saveAsAction, &QAction::triggered, this, &MainWindow::onSaveAsFile);

    fileMenu->addSeparator();

    m_importAction = fileMenu->addAction(tr("&Import Image..."));
    m_importAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I));
    ShortcutManager::instance()->registerAction("file.import", m_importAction);
    connect(m_importAction, &QAction::triggered, this, &MainWindow::onImportImage);

    // Vector import/export are a pair of first-class File entries rather than
    // formats hidden in the raster export dialog: both directions work in
    // millimetres, which is what makes a drawing round-trip at the size it
    // claims. The import side covers every registered adapter
    // (vectorImportManager()); the export side is SVG only.
    auto* importVectorAction = fileMenu->addAction(tr("Import &Vector..."));
    ShortcutManager::instance()->registerAction("file.import_svg", importVectorAction);
    connect(importVectorAction, &QAction::triggered, this, &MainWindow::onImportVectorFile);

    auto* exportSvgAction = fileMenu->addAction(tr("Export S&VG..."));
    ShortcutManager::instance()->registerAction("file.export_svg", exportSvgAction);
    connect(exportSvgAction, &QAction::triggered, this, &MainWindow::onExportSvg);


    fileMenu->addSeparator();

    auto* exitAction = fileMenu->addAction(tr("E&xit"));
    exitAction->setShortcut(QKeySequence::Quit);
    ShortcutManager::instance()->registerAction("file.exit", exitAction);
    connect(exitAction, &QAction::triggered, this, &QWidget::close);

    auto* editMenu = mainMenuBar->addMenu(tr("&Edit"));

    auto* undoAction = editMenu->addAction(tr("&Undo"));
    undoAction->setShortcut(QKeySequence::Undo);
    ShortcutManager::instance()->registerAction("edit.undo", undoAction);
    connect(undoAction, &QAction::triggered, this, &MainWindow::onUndo);

    auto* redoAction = editMenu->addAction(tr("&Redo"));
    redoAction->setShortcut(QKeySequence::Redo);
    ShortcutManager::instance()->registerAction("edit.redo", redoAction);
    connect(redoAction, &QAction::triggered, this, &MainWindow::onRedo);

    auto* copyAction = editMenu->addAction(tr("&Copy"));
    copyAction->setShortcut(QKeySequence::Copy);
    ShortcutManager::instance()->registerAction("edit.copy", copyAction);
    connect(copyAction, &QAction::triggered, this, [this]() {
        if (auto* ctrl = activeController()) ctrl->copy();
    });

    auto* pasteAction = editMenu->addAction(tr("&Paste"));
    pasteAction->setShortcut(QKeySequence::Paste);
    ShortcutManager::instance()->registerAction("edit.paste", pasteAction);
    connect(pasteAction, &QAction::triggered, this, [this]() {
        // paste() resolves the source itself: system clipboard first (external
        // image → new pixel layer), internal rich clipboard only while the
        // system clipboard still carries our own copy marker.
        if (auto* ctrl = activeController())
            ctrl->paste();
    });

    auto* freeTransformAction = editMenu->addAction(tr("Free &Transform"));
    freeTransformAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
    ShortcutManager::instance()->registerAction("edit.free_transform", freeTransformAction);
    connect(freeTransformAction, &QAction::triggered, this, [this]() {
        if (auto* canvas = activeCanvas()) {
            if (canvas->isFreeTransformActive())
                canvas->commitFreeTransform();
            else
                canvas->beginFreeTransform();
        }
    });

    editMenu->addSeparator();

    auto* presetManagerAction = editMenu->addAction(tr("Preset &Manager..."));
    connect(presetManagerAction, &QAction::triggered, this, &MainWindow::openPresetManagerDialog);

    auto* manageMachinesAction = editMenu->addAction(tr("&Manage Machines..."));
    connect(manageMachinesAction, &QAction::triggered, this, &MainWindow::openManageMachinesDialog);

    auto* calibrateMachineAction = editMenu->addAction(tr("Ca&librate Machine..."));
    connect(calibrateMachineAction, &QAction::triggered, this, &MainWindow::openMachineCalibrationDialog);

    editMenu->addSeparator();

    auto* settingsAction = editMenu->addAction(tr("&Settings..."));
    settingsAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    ShortcutManager::instance()->registerAction("edit.settings", settingsAction);
    connect(settingsAction, &QAction::triggered, this, &MainWindow::onSettings);

    auto* layerMenu = mainMenuBar->addMenu(tr("&Layer"));

    // "New Layer" creates the ORGANIZATIONAL container — a Group whose role is
    // GroupRole::Layer, which clicks pass through and transforms never touch.
    // The pixel buffer below it is a Raster Layer, named in full so the two
    // entries cannot be mistaken for each other.
    m_newLayerContainerAction = layerMenu->addAction(tr("&New Layer"));
    m_newLayerContainerAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_L));
    ShortcutManager::instance()->registerAction("layer.new.container",
                                                m_newLayerContainerAction);
    connect(m_newLayerContainerAction, &QAction::triggered,
            this, &MainWindow::onMenuNewLayerContainer);

    m_addLayerAction = layerMenu->addAction(tr("New &Raster Layer..."));
    m_addLayerAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N));
    ShortcutManager::instance()->registerAction("layer.new", m_addLayerAction);
    connect(m_addLayerAction, &QAction::triggered, this, &MainWindow::onMenuAddLayer);

    m_removeLayerAction = layerMenu->addAction(tr("&Remove Layer"));
    m_removeLayerAction->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Delete));
    ShortcutManager::instance()->registerAction("layer.remove", m_removeLayerAction);
    connect(m_removeLayerAction, &QAction::triggered, this, &MainWindow::onMenuRemoveLayer);

    m_duplicateLayerAction = layerMenu->addAction(tr("&Duplicate Layer"));
    m_duplicateLayerAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_J));
    ShortcutManager::instance()->registerAction("layer.duplicate", m_duplicateLayerAction);
    connect(m_duplicateLayerAction, &QAction::triggered, this, &MainWindow::onMenuDuplicateLayer);

    layerMenu->addSeparator();

    // Structural actions (Etapa 12): these are QAction-owned shortcuts (like
    // New/Duplicate) so a single, registered action drives both the menu and the
    // key. They are intentionally NOT also registered as dispatcher callbacks —
    // Qt's shortcut path and the qApp key-event filter are independent, so having
    // both would risk double-firing.
    auto addLayerMenuAction = [this](QMenu* menu, const QString& id, const QString& text,
                                     void (MainWindow::*handler)()) {
        auto* action = menu->addAction(text);
        ShortcutManager::instance()->registerAction(id, action);
        connect(action, &QAction::triggered, this, handler);
        return action;
    };
    addLayerMenuAction(layerMenu, QStringLiteral("layer.group.create_from_selection"),
                       tr("&Group Layers"), &MainWindow::groupSelectedLayers);
    addLayerMenuAction(layerMenu, QStringLiteral("layer.group.ungroup"),
                       tr("&Ungroup Layers"), &MainWindow::ungroupSelectedLayers);
    addLayerMenuAction(layerMenu, QStringLiteral("layer.group.move_out"),
                       tr("Move &Out of Group"), &MainWindow::moveSelectionOutOfGroup);
    auto* arrangeMenu = layerMenu->addMenu(tr("&Arrange"));
    {
        auto addArrange = [this, arrangeMenu](const QString& id, const QString& text, int kind) {
            auto* action = arrangeMenu->addAction(text);
            ShortcutManager::instance()->registerAction(id, action);
            connect(action, &QAction::triggered, this, [this, kind]() { arrangeActiveLayer(kind); });
        };
        addArrange(QStringLiteral("layer.arrange.to_front"), tr("Bring to &Front"), 2);
        addArrange(QStringLiteral("layer.arrange.forward"),  tr("Bring &Forward"),  0);
        addArrange(QStringLiteral("layer.arrange.backward"), tr("Send &Backward"),  1);
        addArrange(QStringLiteral("layer.arrange.to_back"),  tr("Send to &Back"),   3);
    }
    // One action, label swapped in updateLayerMenuState between "Create" and
    // "Release" — the Layer menu reads as the two commands it is, while the
    // single Ctrl+Alt+G toggle keeps working on whatever the selection is.
    m_clippingMaskAction =
        addLayerMenuAction(layerMenu, QStringLiteral("layer.clipping.toggle"),
                           tr("Create &Clipping Mask"), &MainWindow::toggleActiveClipping);

    m_fillLayerAction = layerMenu->addAction(tr("&Fill Layer..."));
    m_fillLayerAction->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Backspace));
    ShortcutManager::instance()->registerAction("layer.fill", m_fillLayerAction);
    connect(m_fillLayerAction, &QAction::triggered, this, &MainWindow::onMenuFillLayer);

    layerMenu->addSeparator();

    m_rasterizeLayerAction = layerMenu->addAction(tr("Rasterize &Layer"));
    ShortcutManager::instance()->registerAction("layer.rasterize", m_rasterizeLayerAction);
    connect(m_rasterizeLayerAction, &QAction::triggered, this, &MainWindow::onMenuRasterizeLayer);

    layerMenu->addSeparator();

    auto* maskMenu = layerMenu->addMenu(tr("Layer &Mask"));
    m_layerMaskAddAction = maskMenu->addAction(tr("&Add Mask"));
    ShortcutManager::instance()->registerAction("mask.add", m_layerMaskAddAction);
    connect(m_layerMaskAddAction, &QAction::triggered, this, &MainWindow::onMenuLayerMaskAdd);
    m_layerMaskRemoveAction = maskMenu->addAction(tr("&Remove Mask"));
    ShortcutManager::instance()->registerAction("mask.remove", m_layerMaskRemoveAction);
    connect(m_layerMaskRemoveAction, &QAction::triggered, this, &MainWindow::onMenuLayerMaskRemove);
    m_layerMaskApplyAction = maskMenu->addAction(tr("&Apply Mask"));
    ShortcutManager::instance()->registerAction("mask.apply", m_layerMaskApplyAction);
    connect(m_layerMaskApplyAction, &QAction::triggered, this, &MainWindow::onMenuLayerMaskApply);
    m_layerMaskToggleAction = maskMenu->addAction(tr("&Disable Mask"));
    ShortcutManager::instance()->registerAction("mask.toggle", m_layerMaskToggleAction);
    connect(m_layerMaskToggleAction, &QAction::triggered, this, &MainWindow::onMenuLayerMaskToggle);

    maskMenu->addSeparator();
    m_layerMaskFromSelAction = maskMenu->addAction(tr("From &Selection"));
    ShortcutManager::instance()->registerAction("mask.from_selection", m_layerMaskFromSelAction);
    connect(m_layerMaskFromSelAction, &QAction::triggered, this, [this]() {
        if (m_ctrl) m_ctrl->createMaskFromSelection(m_ctrl->activeLayerIndex());
    });
    m_layerMaskInvertAction = maskMenu->addAction(tr("&Invert Mask"));
    ShortcutManager::instance()->registerAction("mask.invert", m_layerMaskInvertAction);
    connect(m_layerMaskInvertAction, &QAction::triggered, this, [this]() {
        if (m_ctrl) m_ctrl->invertLayerMask(m_ctrl->activeLayerIndex());
    });
    maskMenu->addSeparator();
    m_layerMaskCopyAction = maskMenu->addAction(tr("&Copy Mask"));
    ShortcutManager::instance()->registerAction("mask.copy", m_layerMaskCopyAction);
    connect(m_layerMaskCopyAction, &QAction::triggered, this, [this]() {
        if (m_ctrl) m_ctrl->copyLayerMask(m_ctrl->activeLayerIndex());
    });
    m_layerMaskPasteAction = maskMenu->addAction(tr("&Paste Mask"));
    ShortcutManager::instance()->registerAction("mask.paste", m_layerMaskPasteAction);
    connect(m_layerMaskPasteAction, &QAction::triggered, this, [this]() {
        if (m_ctrl) m_ctrl->pasteLayerMask(m_ctrl->activeLayerIndex());
    });
    m_layerMaskClearAction = maskMenu->addAction(tr("C&lear Mask"));
    ShortcutManager::instance()->registerAction("mask.clear", m_layerMaskClearAction);
    connect(m_layerMaskClearAction, &QAction::triggered, this, [this]() {
        if (m_ctrl) m_ctrl->clearLayerMask(m_ctrl->activeLayerIndex());
    });

    layerMenu->addSeparator();

    m_flipHorizontalAction = layerMenu->addAction(tr("Flip &Horizontal"));
    ShortcutManager::instance()->registerAction("layer.flip_h", m_flipHorizontalAction);
    connect(m_flipHorizontalAction, &QAction::triggered, this, &MainWindow::onMenuFlipHorizontal);

    m_flipVerticalAction = layerMenu->addAction(tr("Flip &Vertical"));
    ShortcutManager::instance()->registerAction("layer.flip_v", m_flipVerticalAction);
    connect(m_flipVerticalAction, &QAction::triggered, this, &MainWindow::onMenuFlipVertical);

    // ── Path ──────────────────────────────────────────────────────────────
    // Its own top-level menu rather than a submenu buried in Layer: these are
    // ten commands on vector OBJECTS, not on layers, and this is where every
    // editor the behaviour is modelled on puts them. The actions'
    // enabled state is refreshed by updatePathMenuState() so each one is
    // offered exactly when the selection can actually satisfy it.
    auto* pathMenu = mainMenuBar->addMenu(tr("&Path"));
    {
        auto addPathAction = [this, pathMenu](const QString& id, const QString& text,
                                              const QString& iconName,
                                              std::function<void()> handler) {
            auto* action = pathMenu->addAction(text);
            if (!iconName.isEmpty())
                action->setIcon(QIcon(QStringLiteral(":/icons/%1.svg").arg(iconName)));
            ShortcutManager::instance()->registerAction(id, action);
            connect(action, &QAction::triggered, this, std::move(handler));
            return action;
        };

        m_pathCombineAction = addPathAction(
            QStringLiteral("path.combine"), tr("&Combine"), QStringLiteral("path-combine"),
            [this]() { runPathOperation(PathOperation::Combine); });
        m_pathCombineAction->setToolTip(
            tr("Make one compound path out of the selected paths, keeping every "
               "contour — this is not Union, the areas are left alone. Also "
               "the inverse of Separate Contours: it puts a separated part "
               "back together."));
        m_pathBreakApartAction = addPathAction(
            QStringLiteral("path.break_apart"), tr("&Separate Contours"),
            QStringLiteral("path-break-apart"),
            [this]() { runPathOperation(PathOperation::BreakApart); });
        m_pathBreakApartAction->setToolTip(
            tr("Make each contour of a compound path its own object, grouped "
               "as one part — so a hole can be cut by a different operation "
               "than the outline, while the part still fills as a whole."));

        pathMenu->addSeparator();

        m_pathUnionAction = addPathAction(
            QStringLiteral("path.union"), tr("&Union"), QStringLiteral("path-union"),
            [this]() { runPathOperation(PathOperation::Union); });
        m_pathUnionAction->setToolTip(tr("Merge the selected areas into one."));
        m_pathDifferenceAction = addPathAction(
            QStringLiteral("path.difference"), tr("&Difference"), QStringLiteral("path-difference"),
            [this]() { runPathOperation(PathOperation::Difference); });
        m_pathDifferenceAction->setToolTip(
            tr("Subtract the shapes above from the bottom-most selected shape."));
        m_pathIntersectionAction = addPathAction(
            QStringLiteral("path.intersection"), tr("&Intersection"), QStringLiteral("path-intersection"),
            [this]() { runPathOperation(PathOperation::Intersection); });
        m_pathIntersectionAction->setToolTip(tr("Keep only the overlapping area."));
        m_pathExclusionAction = addPathAction(
            QStringLiteral("path.exclusion"), tr("E&xclusion"), QStringLiteral("path-exclusion"),
            [this]() { runPathOperation(PathOperation::Exclusion); });
        m_pathExclusionAction->setToolTip(
            tr("Keep the area covered by exactly one shape."));

        pathMenu->addSeparator();

        // Its own section between the booleans and the cutting commands: it is
        // built out of areas like a boolean, but it is the only entry in this
        // menu that takes PARAMETERS and the only one that works on a single
        // shape.
        m_pathOffsetAction = addPathAction(
            QStringLiteral("path.offset"), tr("&Offset Shapes..."),
            QStringLiteral("path-offset"),
            [this]() { runPathOperation(PathOperation::Offset); });
        m_pathOffsetAction->setToolTip(
            tr("Add a contour at a fixed distance around the selected shapes — "
               "the outline that turns a name or a logo into a cuttable part. "
               "Offsets that overlap merge into one body."));

        pathMenu->addSeparator();

        m_pathDivisionAction = addPathAction(
            QStringLiteral("path.division"), tr("Di&vision"), QStringLiteral("path-division"),
            [this]() { runPathOperation(PathOperation::Division); });
        m_pathDivisionAction->setToolTip(
            tr("Cut the bottom-most shape's area into separate objects using the "
               "shapes above it."));
        m_pathCutAction = addPathAction(
            QStringLiteral("path.cut"), tr("Cut &Path"), QStringLiteral("path-cut"),
            [this]() { runPathOperation(PathOperation::Cut); });
        m_pathCutAction->setToolTip(
            tr("Cut the bottom-most path's outline where the paths above cross "
               "it, keeping the pieces as open paths."));

        pathMenu->addSeparator();

        m_pathReverseAction = addPathAction(
            QStringLiteral("path.reverse"), tr("&Reverse"), QStringLiteral("path-reverse"),
            [this]() { runPathOperation(PathOperation::Reverse); });
        m_pathReverseAction->setToolTip(
            tr("Reverse path direction, which sets the direction the laser head "
               "travels around the contour."));
        m_pathObjectToPathAction = addPathAction(
            QStringLiteral("path.object_to_path"), tr("&Object to Path"), QStringLiteral("path-object-to-path"),
            [this]() { runPathOperation(PathOperation::ObjectToPath); });
        m_pathObjectToPathAction->setToolTip(
            tr("Turn a rectangle, ellipse, polygon or star into a freely "
               "editable path. Appearance and position are unchanged."));

        pathMenu->addSeparator();

        // Its own section, because it is the only entry here that is not a
        // construction: every command above takes operands and produces
        // geometry, this one removes geometry that is already redundant. It
        // is also the only one that acts on the whole document when nothing
        // is selected.
        m_pathDeleteDuplicatesAction = addPathAction(
            QStringLiteral("path.delete_duplicates"), tr("Delete &Duplicates"),
            QStringLiteral("path-delete-duplicates"),
            [this]() { runPathOperation(PathOperation::DeleteDuplicates); });
        m_pathDeleteDuplicatesAction->setToolTip(
            tr("Find paths that sit exactly on top of another path and remove "
               "the copies, keeping one. A doubled contour is cut twice — "
               "the same line burned over again, which scorches the edge and "
               "doubles that cut's time. Acts on the selection, or on the "
               "whole document when nothing is selected."));
    }

    auto* imageMenu = mainMenuBar->addMenu(tr("I&mage"));
    auto* prepareImageAction = imageMenu->addAction(tr("&Edit Image for Engraving..."));
    ShortcutManager::instance()->registerAction("image.prepare_engraving", prepareImageAction);
    connect(prepareImageAction, &QAction::triggered,
            this, &MainWindow::prepareActiveImageForEngraving);

    auto* traceImageAction = imageMenu->addAction(tr("&Trace Image..."));
    traceImageAction->setToolTip(
        tr("Turn a bitmap into outlines that can be cut: a threshold or an "
           "edge detector, previewed live on the picture, and the result "
           "placed over it as editable paths."));
    ShortcutManager::instance()->registerAction("image.trace", traceImageAction);
    connect(traceImageAction, &QAction::triggered,
            this, &MainWindow::traceActiveImage);

    // Same three entries as the Helpers panel (singleton, selection-driven --
    // see HelpersPanel.hpp), just reachable without that panel being open.
    // Offset Shapes reuses the Path menu's own action rather than a second
    // one, so there is exactly one place its enabled state and tooltip come
    // from.
    auto* helpersMenu = mainMenuBar->addMenu(tr("&Helpers"));
    m_helpersArrayAction = helpersMenu->addAction(tr("&Array..."));
    m_helpersArrayAction->setToolTip(
        tr("Repeat the selection across the sheet, keeping its operations."));
    ShortcutManager::instance()->registerAction("helpers.array", m_helpersArrayAction);
    connect(m_helpersArrayAction, &QAction::triggered, this, &MainWindow::openArrayDialog);

    helpersMenu->addAction(m_pathOffsetAction);

    m_helpersMaterialTestAction = helpersMenu->addAction(tr("&Material Test..."));
    m_helpersMaterialTestAction->setToolTip(
        tr("Burn a matrix of cells, each a different speed/power/passes/interval pair."));
    ShortcutManager::instance()->registerAction("helpers.material_test", m_helpersMaterialTestAction);
    connect(m_helpersMaterialTestAction, &QAction::triggered, this, &MainWindow::openTestGridDialog);

    auto* viewMenu = mainMenuBar->addMenu(tr("&View"));
    auto* zoomInAction = viewMenu->addAction(tr("Zoom &In"));
    ShortcutManager::instance()->registerAction("view.zoom_in", zoomInAction);
    connect(zoomInAction, &QAction::triggered, this, [this]() {
        if (m_canvas) m_canvas->zoomIn();
    });

    auto* zoomOutAction = viewMenu->addAction(tr("Zoom &Out"));
    ShortcutManager::instance()->registerAction("view.zoom_out", zoomOutAction);
    connect(zoomOutAction, &QAction::triggered, this, [this]() {
        if (m_canvas) m_canvas->zoomOut();
    });

    auto* zoomFitAction = viewMenu->addAction(tr("&Fit to Screen"));
    ShortcutManager::instance()->registerAction("view.zoom_fit", zoomFitAction);
    connect(zoomFitAction, &QAction::triggered, this, [this]() {
        if (m_canvas) m_canvas->fitToView();
    });

    auto* actualSizeAction = viewMenu->addAction(tr("&Actual Size"));
    ShortcutManager::instance()->registerAction("view.actual_size", actualSizeAction);
    connect(actualSizeAction, &QAction::triggered, this, [this]() {
        if (m_canvas) m_canvas->zoomToOriginal();
    });

    auto* resetViewAction = viewMenu->addAction(tr("&Reset View"));
    ShortcutManager::instance()->registerAction("view.reset", resetViewAction);
    connect(resetViewAction, &QAction::triggered, this, [this]() {
        if (m_canvas) m_canvas->zoomToOriginal();
    });

    viewMenu->addSeparator();

    m_overscrollAction = viewMenu->addAction(tr("&Overscroll"));
    m_overscrollAction->setCheckable(true);
    m_overscrollAction->setChecked(core::ViewportCamera::overscrollEnabled());
    m_overscrollAction->setToolTip(
        tr("Allow dragging the canvas past the viewport edges"));
    connect(m_overscrollAction, &QAction::toggled, this, [this](bool checked) {
        core::ViewportCamera::setOverscrollEnabled(checked);
        for (auto& tab : m_tabs) {
            if (tab.canvas) {
                tab.canvas->setOverscrollEnabled(checked);
                tab.canvas->update();
            }
        }
    });

    viewMenu->addSeparator();

    auto applyOverlaySettings = [this](const std::function<void(RulerGuideSettings&)>& mutate) {
        applyRulerGuideSetting(mutate);
    };

    m_showColorPaletteAction = viewMenu->addAction(tr("Color &Palette"));
    m_showColorPaletteAction->setCheckable(true);
    {
        QSettings s;
        const bool visible = s.value(QStringLiteral("View/colorPaletteVisible"), false).toBool();
        m_showColorPaletteAction->setChecked(visible);
    }
    connect(m_showColorPaletteAction, &QAction::toggled, this, [this](bool checked) {
        QSettings s;
        s.setValue(QStringLiteral("View/colorPaletteVisible"), checked);
        if (m_colorPaletteBar)
            m_colorPaletteBar->setVisible(checked);
    });

    m_showRulersAction = viewMenu->addAction(tr("Show &Rulers"));
    m_showRulersAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.show_rulers", m_showRulersAction);
    connect(m_showRulersAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) { s.rulers.showRulers = checked; });
    });

    m_showGuidesAction = viewMenu->addAction(tr("Show &Guides"));
    m_showGuidesAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.show_guides", m_showGuidesAction);
    connect(m_showGuidesAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) { s.guides.showGuides = checked; });
    });

    m_lockGuidesAction = viewMenu->addAction(tr("&Lock Guides"));
    m_lockGuidesAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.lock_guides", m_lockGuidesAction);
    connect(m_lockGuidesAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) { s.guides.lockGuides = checked; });
    });

    auto* clearGuidesAction = viewMenu->addAction(tr("Clear Guides"));
    ShortcutManager::instance()->registerAction("view.clear_guides", clearGuidesAction);
    connect(clearGuidesAction, &QAction::triggered, this, [this]() {
        if (auto* ctrl = activeController())
            ctrl->clearGuides();
        if (auto* canvas = activeCanvas())
            canvas->update();
    });

    auto* snapMenu = viewMenu->addMenu(tr("&Snap"));
    m_enableSnapAction = snapMenu->addAction(tr("Enable Snap"));
    m_enableSnapAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.enable_snap", m_enableSnapAction);
    connect(m_enableSnapAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) { s.snap.enabled = checked; });
    });

    m_snapToGridAction = snapMenu->addAction(tr("Snap to Grid"));
    m_snapToGridAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.snap_to_grid", m_snapToGridAction);
    connect(m_snapToGridAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) {
            s.snap.snapToGrid = checked;
            if (checked)
                s.snap.enabled = true;
        });
    });

    m_snapToObjectsAction = snapMenu->addAction(tr("Snap to Objects"));
    m_snapToObjectsAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.snap_to_objects", m_snapToObjectsAction);
    connect(m_snapToObjectsAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) {
            s.snap.snapToObjects = checked;
            if (checked)
                s.snap.enabled = true;
        });
    });

    m_snapToCanvasAction = snapMenu->addAction(tr("Snap to Canvas"));
    m_snapToCanvasAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.snap_to_canvas", m_snapToCanvasAction);
    connect(m_snapToCanvasAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) {
            s.snap.snapToCanvasBounds = checked;
            s.snap.snapToCanvasCenter = checked;
        });
    });

    m_snapToGuidesAction = snapMenu->addAction(tr("Snap to Guides"));
    m_snapToGuidesAction->setCheckable(true);
    ShortcutManager::instance()->registerAction("view.snap_to_guides", m_snapToGuidesAction);
    connect(m_snapToGuidesAction, &QAction::toggled, this, [applyOverlaySettings](bool checked) {
        applyOverlaySettings([checked](RulerGuideSettings& s) {
            s.snap.snapToGuides = checked;
            s.guides.snapToGuides = checked;
        });
    });

    snapMenu->addSeparator();
    auto* snapSettingsAction = snapMenu->addAction(tr("Snap Settings..."));
    ShortcutManager::instance()->registerAction("view.snap_settings", snapSettingsAction);
    connect(snapSettingsAction, &QAction::triggered, this, [this]() {
        showAppSettings(AppSettingsDialog::PageInterface, [this](int result) {
            if (result != QDialog::Accepted)
                return;
            reloadRulerGuideSettingsForTabs();
            updateRulerGuideActionStates();
        });
    });
    updateRulerGuideActionStates();

    viewMenu->addSeparator();
    QAction* previewAction = viewMenu->addAction(tr("&Preview Job…"));
    connect(previewAction, &QAction::triggered, this, &MainWindow::openPreviewWindow);

    // Both windows are observers, so they live next to Preview rather than
    // among the controls: opening one neither connects a machine nor changes
    // which machine is selected.
    QAction* virtualMachineAction = viewMenu->addAction(tr("&Virtual Machine Window"));
    connect(virtualMachineAction, &QAction::triggered, this, &MainWindow::openVirtualMachineWindow);

    QAction* liveMonitorAction = viewMenu->addAction(tr("&Live Monitor"));
    connect(liveMonitorAction, &QAction::triggered, this, &MainWindow::openLiveMonitorWindow);

    auto* windowMenu = mainMenuBar->addMenu(tr("&Window"));
    auto* colorPickerAction = windowMenu->addAction(tr("&Color Picker..."));
    ShortcutManager::instance()->registerAction("window.color_picker", colorPickerAction);
    connect(colorPickerAction, &QAction::triggered, this, &MainWindow::onMenuColorPicker);

    auto* customShapesAction = windowMenu->addAction(tr("Custom &Shapes"));
    connect(customShapesAction, &QAction::triggered, this, &MainWindow::showCustomShapesPanel);

    // Rebuilt every time it opens (see rebuildWorkspacesMenu): the preset list
    // and which commands apply both depend on state the menu cannot cache.
    m_workspacesMenu = windowMenu->addMenu(tr("&Workspaces"));
    connect(m_workspacesMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildWorkspacesMenu);

    auto* helpMenu = mainMenuBar->addMenu(tr("&Help"));
    auto* docsAction = helpMenu->addAction(tr("Documentation"));
    connect(docsAction, &QAction::triggered, this, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://rincolabs.org/projects/hazor-burn/")));
    });
    auto* repoAction = helpMenu->addAction(tr("Repository"));
    connect(repoAction, &QAction::triggered, this, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/rincolabs/hazor-burn")));
    });
    helpMenu->addSeparator();
    auto* hardwareTestAction = helpMenu->addAction(tr("Open &Hardware Test Project"));
    connect(hardwareTestAction, &QAction::triggered, this, [this]() {
        openBundledProjectAsNewTab(QStringLiteral(":/hardware-test/hazor-burn-hardware-test.hburn"));
    });
    helpMenu->addSeparator();
    auto* safetyNoticeAction = helpMenu->addAction(tr("Safety &Notice..."));
    connect(safetyNoticeAction, &QAction::triggered, this, &MainWindow::onSafetyDisclaimerDialog);
    auto* aboutAction = helpMenu->addAction(tr("About %1").arg(QApplication::applicationName()));
    connect(aboutAction, &QAction::triggered, this, &MainWindow::onAboutDialog);

    // Place the fully-built menu bar: inside the custom title bar when available,
    // otherwise in the traditional QMainWindow menu position as a fallback.
    if (m_useCustomTitleBar && m_titleBar) {
        m_titleBar->setMenuBar(mainMenuBar);
    } else {
        setMenuBar(mainMenuBar);
    }

    m_toolBar = new ToolOptionsBar(tr("Tool Options"), this);
    m_toolBar->setMovable(false);
    m_toolBar->setFloatable(false);
    m_toolBar->setFixedHeight(45);
    addToolBar(Qt::TopToolBarArea, m_toolBar);

    // Align bar removed from the options bar (it now lives in the Properties
    // panel, which drives alignment via its own AlignBar). Not created here:
    // parenting it to the toolbar without adding it to a layout makes it float.
    // m_alignBar stays nullptr; updateAlignBarState() guards against that.
    // m_alignBar = new AlignBar(tr("Align"), m_toolBar);
    // m_toolBar->setAuxiliaryOptionsWidget(m_alignBar);
    // m_toolBar->setAuxiliaryOptionsVisible(false);
    updateToolBarLayout();
    // The Align page is hidden until a layout-bearing tool + compatible layer
    // make it relevant (no document/tool yet at construction → hidden).
    updateAlignBarState();

    auto* centralHost = new QWidget(this);
    auto* centralLayout = new QVBoxLayout(centralHost);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);

    auto setupTabBg = [](QTabWidget* tw, const QColor& bg) {
        if (!tw) return;
        tw->setAutoFillBackground(true);
        QPalette p;
        p.setColor(QPalette::Window, bg);
        tw->setPalette(p);
        auto* tb = tw->tabBar();
        tb->setAutoFillBackground(true);
        tb->setPalette(p);
    };
    auto* thInit = ThemeManager::instance()->current();

    // A floatable panel reparents into a private dock group window when it is
    // tab-grouped (or floated), which drops any background it borrowed from the
    // QDockWidget frame — the global QWidget stylesheet defines only the font,
    // no background, so the panel falls back to the default window colour and
    // "loses the theme". Give each floatable panel a themed background scoped to
    // its own class (WA_StyledBackground so a plain QWidget subclass paints it),
    // appended so any stylesheet the panel set on itself is preserved. Used for
    // every floatable dock content below — no per-panel special-casing.
    auto themePanelBg = [](QWidget* panel, const Theme* t) {
        if (!panel || !t) return;
        panel->setAttribute(Qt::WA_StyledBackground, true);
        panel->setStyleSheet(panel->styleSheet() +
            QStringLiteral("\n%1 { background: %2; }")
                .arg(QString::fromLatin1(panel->metaObject()->className()),
                     t->colorSurface.name()));
    };

    m_tabWidget = new QTabWidget(centralHost);
    m_tabWidget->setTabsClosable(true);
    m_tabWidget->setMovable(true);
    m_tabWidget->tabBar()->setElideMode(Qt::ElideRight);
    m_homeWorkspace = new HomeWorkspace(m_tabWidget);
    const int homeIndex = m_tabWidget->addTab(m_homeWorkspace, tr("Home"));
    m_tabWidget->setTabToolTip(homeIndex, tr("Home"));
    // QTabWidget owns one close button policy for all pages; clear the Home
    // button after adding it so the fixed welcome page can never be closed.
    m_tabWidget->tabBar()->setTabButton(homeIndex, QTabBar::LeftSide, nullptr);
    m_tabWidget->tabBar()->setTabButton(homeIndex, QTabBar::RightSide, nullptr);
    setupTabBg(m_tabWidget, thInit->colorPanelBackground);

    m_workspaceSplitter = new QSplitter(Qt::Vertical, centralHost);
    m_workspaceSplitter->setChildrenCollapsible(false);
    m_workspaceSplitter->setHandleWidth(6);
    m_workspaceSplitter->addWidget(m_tabWidget);

    m_bottomPanelHost = new QStackedWidget(m_workspaceSplitter);
    m_bottomPanelHost->setObjectName(QStringLiteral("BottomPanelHost"));
    m_bottomPanelHost->setMinimumHeight(220);
    m_machineBottomPanel = new MachineBottomPanel(m_bottomPanelHost);
    m_consoleBottomPanel = new ConsolePanel(m_bottomPanelHost);
    m_bottomPanelHost->addWidget(m_machineBottomPanel);
    m_bottomPanelHost->addWidget(m_consoleBottomPanel);
    m_workspaceSplitter->addWidget(m_bottomPanelHost);
    m_workspaceSplitter->setStretchFactor(0, 1);
    m_workspaceSplitter->setStretchFactor(1, 0);
    // The default is the panel's OWN idea of how tall it needs to be, not a
    // number copied from it: the two drifted apart once already, and the panel
    // opened scrolling because this side had not been told it had grown.
    m_bottomPanelHeight = std::max(
        220, QSettings().value(QStringLiteral("Workspace/bottomPanelHeight"),
                               m_machineBottomPanel->sizeHint().height()).toInt());
    m_bottomPanelHost->hide();
    centralLayout->addWidget(m_workspaceSplitter, 1);

    m_bottomPanelBar = new BottomPanelBar(centralHost);
    centralLayout->addWidget(m_bottomPanelBar, 0);
    connect(m_bottomPanelBar, &BottomPanelBar::panelRequested,
            this, [this](BottomPanelType panel) {
        setBottomPanel(m_activeBottomPanel == panel ? BottomPanelType::None : panel);
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::closeRequested,
            this, [this]() { setBottomPanel(BottomPanelType::None); });
    connect(m_consoleBottomPanel, &ConsolePanel::closeRequested,
            this, [this]() { setBottomPanel(BottomPanelType::None); });
    connect(m_consoleBottomPanel, &ConsolePanel::errorCountChanged,
            m_bottomPanelBar, &BottomPanelBar::setConsoleErrorCount);
    connect(m_workspaceSplitter, &QSplitter::splitterMoved, this,
            [this](int, int) {
        if (!m_bottomPanelHost || !m_bottomPanelHost->isVisible())
            return;
        const QList<int> sizes = m_workspaceSplitter->sizes();
        if (sizes.size() > 1 && sizes[1] > 0) {
            m_bottomPanelHeight = sizes[1];
            QSettings().setValue(QStringLiteral("Workspace/bottomPanelHeight"),
                                 m_bottomPanelHeight);
        }
    });

    m_viewportStatusBar = new QWidget(centralHost);
    m_viewportStatusBar->setObjectName(QStringLiteral("ViewportStatusBar"));
    m_viewportStatusBar->setFixedHeight(32);

    auto* statusLayout = new QHBoxLayout(m_viewportStatusBar);
    statusLayout->setContentsMargins(
        thInit->spaceMD, thInit->spaceXS,
        thInit->spaceMD, thInit->spaceXS);
    statusLayout->setSpacing(thInit->spaceLG);

    // Icon shown immediately before status messages for blocked/locked ops;
    // hidden for normal "Ready"/info messages. Placeholder art lives at
    // :/icons/status-lock.png — swap the PNG to change it.
    m_statusIconLabel = new QLabel(m_viewportStatusBar);
    m_statusIconLabel->setObjectName(QStringLiteral("ViewportStatusIcon"));
    m_statusIconLabel->setFixedSize(16, 16);
    m_statusIconLabel->setScaledContents(true);
    m_statusIconLabel->setVisible(false);

    m_statusMessageLabel = new QLabel(tr("Ready"), m_viewportStatusBar);
    m_statusMessageLabel->setObjectName(QStringLiteral("ViewportStatusMessage"));
    m_statusMessageLabel->setMinimumWidth(0);
    m_statusMessageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    m_zoomCombo = new ZoomComboBox(m_viewportStatusBar);
    m_zoomCombo->setToolTip(tr("Zoom"));

    m_coordLabel = new QLabel(tr("X: —  Y: —"), m_viewportStatusBar);
    m_sizeLabel = new QLabel(tr("Size: —"), m_viewportStatusBar);

    statusLayout->addWidget(m_statusIconLabel, 0, Qt::AlignVCenter);
    statusLayout->addWidget(m_statusMessageLabel, 1);
    statusLayout->addWidget(m_coordLabel, 0, Qt::AlignVCenter);
    statusLayout->addWidget(m_sizeLabel, 0, Qt::AlignVCenter);

    // Snap to Grid / Snap to Objects. Checkable siblings of the buttons below,
    // reusing the same size, icon metrics and QPushButton:checked state — the
    // two modes are independent and may both be on at once.
    m_statusSnapGridBtn = new QPushButton(m_viewportStatusBar);
    m_statusSnapGridBtn->setIcon(makeIcon(":/icons/snap-grid.svg"));
    m_statusSnapGridBtn->setIconSize(QSize(24, 24));
    m_statusSnapGridBtn->setFixedSize(26, 26);
    m_statusSnapGridBtn->setCheckable(true);
    statusLayout->addWidget(m_statusSnapGridBtn, 0, Qt::AlignVCenter);

    m_statusSnapObjectsBtn = new QPushButton(m_viewportStatusBar);
    m_statusSnapObjectsBtn->setIcon(makeIcon(":/icons/snap-objects.svg"));
    m_statusSnapObjectsBtn->setIconSize(QSize(24, 24));
    m_statusSnapObjectsBtn->setFixedSize(26, 26);
    m_statusSnapObjectsBtn->setCheckable(true);
    statusLayout->addWidget(m_statusSnapObjectsBtn, 0, Qt::AlignVCenter);

    // Original / CAM display mode. A checkable sibling of the zoom buttons —
    // same size, same icon metrics, and QPushButton:checked already carries the
    // theme's selected state, so the active mode reads without a second style.
    m_statusCamViewBtn = new QPushButton(m_viewportStatusBar);
    m_statusCamViewBtn->setIcon(makeIcon(":/icons/view-cam.svg"));
    m_statusCamViewBtn->setIconSize(QSize(24, 24));
    m_statusCamViewBtn->setFixedSize(26, 26);
    m_statusCamViewBtn->setCheckable(true);
    m_statusCamViewBtn->setChecked(true);
    m_statusCamViewBtn->setToolTip(tr("Switch to Original View"));
    statusLayout->addWidget(m_statusCamViewBtn, 0, Qt::AlignVCenter);

    // Toolpath overlay, independent of CAM/Original: replaces the Design/
    // Prepare/Burn mode switcher (now removed from the main menu) as the
    // one control for whether the canvas draws toolpaths over the artwork.
    // Off by default, same as the old Design mode's starting state.
    m_statusToolpathsBtn = new QPushButton(m_viewportStatusBar);
    m_statusToolpathsBtn->setIcon(makeIcon(":/icons/operation-route.svg"));
    m_statusToolpathsBtn->setIconSize(QSize(24, 24));
    m_statusToolpathsBtn->setFixedSize(26, 26);
    m_statusToolpathsBtn->setCheckable(true);
    m_statusToolpathsBtn->setToolTip(tr("Show Toolpaths"));
    statusLayout->addWidget(m_statusToolpathsBtn, 0, Qt::AlignVCenter);

    m_statusZoomFitBtn = new QPushButton(m_viewportStatusBar);
    m_statusZoomFitBtn->setIcon(makeIcon(":/icons/zoom-fit.png"));
    m_statusZoomFitBtn->setIconSize(QSize(24, 24));
    m_statusZoomFitBtn->setFixedSize(26, 26);
    m_statusZoomFitBtn->setToolTip(tr("Fit canvas to viewport"));
    statusLayout->addWidget(m_statusZoomFitBtn, 0, Qt::AlignVCenter);

    m_statusZoom100Btn = new QPushButton(m_viewportStatusBar);
    m_statusZoom100Btn->setIcon(makeIcon(":/icons/zoom-1-1.png"));
    m_statusZoom100Btn->setIconSize(QSize(24, 24));
    m_statusZoom100Btn->setFixedSize(26, 26);
    m_statusZoom100Btn->setToolTip(tr("Zoom to original size (100%)"));
    statusLayout->addWidget(m_statusZoom100Btn, 0, Qt::AlignVCenter);

    centralLayout->addWidget(m_viewportStatusBar, 0);
    statusLayout->addWidget(m_zoomCombo, 0, Qt::AlignVCenter);

    m_colorPaletteBar = new ColorPaletteBar(centralHost);
    centralLayout->addWidget(m_colorPaletteBar, 0);
    if (m_showColorPaletteAction)
        m_colorPaletteBar->setVisible(m_showColorPaletteAction->isChecked());
    setCentralWidget(centralHost);
    applyBottomPanelTheme();
    applyViewportStatusBarTheme();
    updateCamViewButton();
    updateSnapStatusButtons();

    connect(m_tabWidget, &QTabWidget::tabCloseRequested, this, &MainWindow::onTabCloseRequested);
    connect(m_tabWidget, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);
    connect(m_tabWidget->tabBar(), &QTabBar::tabMoved, this, &MainWindow::onTabMoved);
    connect(m_homeWorkspace, &HomeWorkspace::newDocumentRequested,
            this, &MainWindow::onNewFile);
    connect(m_homeWorkspace, &HomeWorkspace::openDocumentRequested,
            this, &MainWindow::onOpenFile);
    connect(m_homeWorkspace, &HomeWorkspace::recentDocumentRequested,
            this, &MainWindow::onOpenRecentFile);
    connect(m_homeWorkspace, &HomeWorkspace::templateRequested,
            this, &MainWindow::onHomeTemplateRequested);

    // Minimal, stable docking config. GroupedDragging keeps the ability to drag
    // a floating panel onto another to group them as tabs. We deliberately do
    // NOT set AllowNestedDocks (so the user can't create side-by-side splits —
    // dropping onto a dock tabs it) nor ForceTabbedDocks. ForceTabbedDocks was
    // forcing a tab layout even on a 1-dock floating group, which crashed Qt's
    // layout activation during the 2→1 tab transition (drag a tab out of a
    // floating group). setTabPosition(AllDockWidgetAreas, …) is also gone — it
    // was the source of the "tabPosition out-of-bounds '0'" warnings (floating
    // groups have dock area 0). Programmatic splitDockWidget (our two-group
    // default) still works regardless.
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowTabbedDocks |
                   QMainWindow::GroupedDragging);
    // Tabs of tabified docks at the top (docked areas; floating groups keep Qt's
    // default since their dock area is 0).
    setTabPosition(Qt::AllDockWidgetAreas, QTabWidget::North);

    auto* toolsDock = new QDockWidget(tr("Tools"), this);
    toolsDock->setObjectName(QStringLiteral("ToolsDock"));
    toolsDock->setAllowedAreas(Qt::LeftDockWidgetArea);
    toolsDock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    toolsDock->setTitleBarWidget(new QWidget(toolsDock));
    m_toolsPanel = new ToolsPanel(m_colorEngine, this);
    toolsDock->setWidget(m_toolsPanel);
    addDockWidget(Qt::LeftDockWidgetArea, toolsDock);

    m_historyPanel = new HistoryPanel(this);
    m_propsPanel = new PropertiesPanel(this);
    m_histogramPanel = new HistogramPanel(this);
    m_swatchesPanel = new SwatchesPanel(m_colorEngine, this);
    m_colorMixerPanel = new ColorMixerPanel(m_colorEngine, this);
    // Singleton, unlike the per-document Operation Flow panel: a helper button
    // carries no document state, it acts on whatever is selected in the active
    // tab when it is pressed.
    m_helpersPanel = new HelpersPanel(this);
    connect(m_helpersPanel, &HelpersPanel::arrayRequested,
            this, &MainWindow::openArrayDialog);
    connect(m_helpersPanel, &HelpersPanel::offsetShapesRequested,
            this, &MainWindow::openOffsetShapesDialog);
    connect(m_helpersPanel, &HelpersPanel::testGridRequested,
            this, &MainWindow::openTestGridDialog);

    m_layerPanel = new LayerPanel(this);


    // Every right-side panel is its own dockable QDockWidget so the user can drag
    // an individual tab out and regroup it across docks — native QTabWidget tabs
    // cannot be moved between docks. They are tabified below to reproduce the
    // default two-group layout, but the grouping is now fully user-rearrangeable.
    windowMenu->addSeparator();
    auto makePanelDock = [&](const QString& title, const QString& objName,
                             QWidget* content) -> QDockWidget* {
        auto* dock = new QDockWidget(title, this);
        dock->setObjectName(objName);
        dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
        dock->setFeatures(QDockWidget::DockWidgetMovable |
                          QDockWidget::DockWidgetFloatable |
                          QDockWidget::DockWidgetClosable);
        dock->setWidget(content);
        watchDockTitleBar(dock);

        themePanelBg(content, thInit);
        windowMenu->addAction(dock->toggleViewAction()); // reopen after close

        return dock;
    };

    m_layersDock    = makePanelDock(tr("Layers"),     QStringLiteral("LayersDock"),     m_layerPanel);
    m_histogramDock = makePanelDock(tr("Histogram"),  QStringLiteral("HistogramDock"),  m_histogramPanel);
    m_propsDock     = makePanelDock(tr("Properties"), QStringLiteral("PropertiesDock"), m_propsPanel);
    m_helpersDock   = makePanelDock(tr("Helpers"),    QStringLiteral("HelpersDock"),    m_helpersPanel);
    m_colorDock     = makePanelDock(tr("Color"),      QStringLiteral("ColorDock"),      m_colorMixerPanel);
    m_swatchesDock  = makePanelDock(tr("Swatches"),   QStringLiteral("SwatchesDock"),   m_swatchesPanel);

    m_historyDock   = makePanelDock(tr("History"),    QStringLiteral("HistoryDock"),    m_historyPanel);

    // ── Burn view: Machine controller (CAM-ARCHITECTURE.md §C.9/§C.11) ──
    // One long-lived MachineController, independent of which document tab
    // is active (it tracks a physical connection, not per-document state).
    m_machineController = new MachineController(this);
    // The embedded firmware reports its own stepper motion, far finer than any
    // controller's status word, but machine_lib sits below sim_lib and cannot
    // reach it. Wiring the two together is this composition root's job -- and
    // from here on it is just "this machine's motion feed", with no view able
    // to tell the virtual machine from a physical one.
    connect(&SimulatorEngine::instance(), &SimulatorEngine::motion,
            m_machineController, &MachineController::noteMotion);
    // The cut-planner preferences are the controller's from the start, not
    // from the first time the Settings dialog is closed.
    applyOptimizationSettings();
    const auto& profiles = MachineStore::instance().profiles();
    if (!profiles.empty()) {
        m_machineController->setProfile(profiles.front());
        if (m_machinePanel) {
            m_machinePanel->setProfiles(profiles, profiles.front().id);
            m_machinePanel->setCapabilities(m_machineController->capabilities());
        }
        // The machine is active from here on, so its calculated presets are
        // due now -- applyMachineProfile() (the other entry point) is not on
        // this path.
        RuntimePresetService::instance().machineActivated(profiles.front().id);
    }
    m_bottomPanelBar->setMachineConnected(
        m_machineController->connectionState() != ConnectionState::Disconnected);
    syncMachineBottomPanel();
    connect(m_consoleBottomPanel, &ConsolePanel::commandRequested, this,
            [this](const QString& command) {
        if (!m_machineController->sendConsoleCommand(command)) {
            // A refusal by the safety layer has already said why, one
            // line up (the safetyEvent handler below).
            m_consoleBottomPanel->appendMessage(
                DeviceConsoleMessageKind::Error,
                tr("Command was not sent: controller is unavailable or busy, or the safety layer refused it"));
        }
    });
    // NOT connected to MachineController::protocolLine: the panel READS the
    // controller's log on its own clock instead. A slot here fires once per
    // G-code line from inside grbl's flow control, and the QTextDocument
    // work behind it used to throttle a live raster to 2.5 lines/s -- see
    // DeviceConsoleLog's header.
    m_consoleBottomPanel->setConsoleLog(&m_machineController->consoleLog());
    updateConsolePanelState();

    if (m_machinePanel) {
        connect(m_machinePanel, &MachinePanel::machineSelected, this,
                [this](MachineId id) { applyMachineProfile(id); });
        connect(m_machinePanel, &MachinePanel::connectRequested, this, [this]() {
            m_machineController->connectToMachine();
            if (m_machinePanel)
                m_machinePanel->setConnectionState(m_machineController->connectionState());
        });
        connect(m_machinePanel, &MachinePanel::disconnectRequested, this, [this]() {
            m_machineController->disconnectFromMachine();
            if (m_machinePanel)
                m_machinePanel->setConnectionState(m_machineController->connectionState());
        });
        connect(m_machinePanel, &MachinePanel::homeRequested, this, [this]() {
            if (!ensureActiveMachineCalibrated(tr("Home"))) return;
            m_machineController->home();
        });
        connect(m_machinePanel, &MachinePanel::frameRequested, this, &MainWindow::frameActiveJob);
        connect(m_machinePanel, &MachinePanel::jogRequested, this,
                [this](units::Micron dx, units::Micron dy) {
            if (!ensureActiveMachineCalibrated(tr("Jog"))) return;
            m_machineController->jog(dx, dy);
        });
        connect(m_machinePanel, &MachinePanel::unlockRequested, this,
                [this]() { m_machineController->clearAlarm(); });
        connect(m_machinePanel, &MachinePanel::manageMachinesRequested, this, &MainWindow::openManageMachinesDialog);
        connect(m_machinePanel, &MachinePanel::presetsRequested, this, &MainWindow::openPresetManagerDialog);
        connect(m_machinePanel, &MachinePanel::goToPositionRequested,
                this, &MainWindow::goToSavedPosition);
    }

    // The bottom panel drives the same controller as the dock above, plus the
    // manual verbs the dock has no room for (origin, test fire, stop).
    connect(m_machineBottomPanel, &MachineBottomPanel::machineSelected, this,
            [this](MachineId id) { applyMachineProfile(id); });
    connect(m_machineBottomPanel, &MachineBottomPanel::connectRequested, this, [this]() {
        m_machineController->connectToMachine();
        if (m_machinePanel)
            m_machinePanel->setConnectionState(m_machineController->connectionState());
        syncMachineBottomPanel();
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::disconnectRequested, this, [this]() {
        m_machineController->disconnectFromMachine();
        if (m_machinePanel)
            m_machinePanel->setConnectionState(m_machineController->connectionState());
        syncMachineBottomPanel();
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::homeRequested, this, [this]() {
        if (!ensureActiveMachineCalibrated(tr("Home"))) return;
        m_machineController->home();
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::unlockRequested,
            this, [this]() { m_machineController->clearAlarm(); });
    connect(m_machineBottomPanel, &MachineBottomPanel::jogRequested, this,
            [this](units::Micron dx, units::Micron dy, units::Micron dz, double feedMmPerMin) {
        if (!ensureActiveMachineCalibrated(tr("Jog"))) return;
        m_machineController->jog(dx, dy, dz, feedMmPerMin);
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::setOriginRequested, this, [this]() {
        if (!ensureActiveMachineCalibrated(tr("Set Origin"))) return;
        // Captured in the application, never written to the controller
        // (feat-audid-origin.md §3): the old G10 L20 moved the machine's own
        // G54 and with it every absolute job and the canvas marker.
        if (m_machineController->setWorkOrigin()) {
            showViewportStatusMessage(tr("Set the user origin to the current head position"), 4000);
        } else if (m_machineController->lastPosition().has_value()) {
            showViewportStatusMessage(
                tr("Cannot set user origin outside the bed (negative coordinates) — home or zero "
                   "the machine at its (0, 0) corner first"), 6000);
        } else {
            showViewportStatusMessage(
                tr("The controller has not reported the head position yet — connect and wait "
                   "for a status report before setting the origin"), 6000);
        }
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::goToOriginRequested, this, [this]() {
        if (!ensureActiveMachineCalibrated(tr("Go to Origin"))) return;
        m_machineController->moveToWorkOrigin();
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::goToPositionRequested,
            this, &MainWindow::goToSavedPosition);
    connect(m_machineBottomPanel, &MachineBottomPanel::clearOriginRequested, this, [this]() {
        m_machineController->clearWorkOrigin();
        showViewportStatusMessage(tr("Cleared the user origin"), 3000);
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::clearWorkOffsetRequested, this, [this]() {
        // Writing G10 L2 P1 X0 Y0 Z0 persists in controller EEPROM and can
        // erase an intentional negative-space workspace offset, so ask once
        // before modifying the controller.
        const auto offset = m_machineController->controllerWorkOffset();
        const QString body = (offset && (offset->x < 0 || offset->y < 0))
            ? tr("This sends G10 L2 P1 X0 Y0 Z0 and G92.1 to the controller, clearing its stored "
                 "work offset (currently X %1, Y %2 mm).\n\n"
                 "If your machine homes in negative machine space and relies on this G54 offset "
                 "to place work zero at the bed corner, clearing it will shift future jobs.\n\n"
                 "Clear the controller work offset?")
                  .arg(units::umToMm(offset->x), 0, 'f', 2)
                  .arg(units::umToMm(offset->y), 0, 'f', 2)
            : tr("This sends G10 L2 P1 X0 Y0 Z0 and G92.1 to the controller, aligning its work "
                 "zero with machine zero (persisted in EEPROM).\n\n"
                 "Clear the controller work offset?");
        if (!AppMessageDialog::confirm(this, tr("Zero Controller Work Offset"), body))
            return;
        if (m_machineController->clearControllerWorkOffset())
            showViewportStatusMessage(tr("Work zero aligned with the machine's zero"), 4000);
    });
    connect(m_machineController, &MachineController::workOffsetChanged,
            this, &MainWindow::syncMachineBottomPanel);
    connect(m_machineBottomPanel, &MachineBottomPanel::startFromChanged, this,
            [this](StartFrom startFrom) {
        applyJobPlacement(startFrom, m_machineController->profile().user.jobOrigin);
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::jobOriginChanged, this,
            [this](cam::JobOrigin jobOrigin) {
        applyJobPlacement(m_machineController->profile().user.startFrom, jobOrigin);
    });
    connect(m_machineController, &MachineController::userOriginChanged, this, [this]() {
        syncMachineBottomPanel();
        syncCanvasWorkArea();
        // A preview placed from the old origin is a picture of a job that
        // would now land elsewhere.
        if (m_previewController
            && m_machineController->profile().user.startFrom == StartFrom::UserOrigin) {
            m_previewController->invalidate(
                tr("The user origin changed — reopen Preview to rebuild it"));
        }
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::testFireRequested, this,
            [this](double powerPercent, int durationMs) {
        if (!ensureActiveMachineCalibrated(tr("Test Fire")))
            return;
        // A refusal here is not a device error: the controller never heard
        // the request. It is almost always the one knowable cause -- nothing
        // has told the app what S means on this board yet ($30).
        if (!m_machineController->testFire(powerPercent, durationMs)) {
            showViewportStatusMessage(
                tr("Test fire needs the controller's maximum laser power (GRBL $30) — "
                   "connect, or set it in Machine Manager"), 6000);
        }
    });
    connect(m_machineBottomPanel, &MachineBottomPanel::stopRequested,
            this, [this]() { m_machineController->stopJob(); });
    connect(m_machineBottomPanel, &MachineBottomPanel::calibrateMachineRequested,
            this, &MainWindow::openMachineCalibrationDialog);
    connect(m_machineBottomPanel, &MachineBottomPanel::manageMachinesRequested,
            this, &MainWindow::openManageMachinesDialog);

    // §9: recognize a previously registered machine when it reappears on a
    // different port (e.g. /dev/ttyUSB0 -> /dev/ttyUSB1 after a replug).
    // Runs for the lifetime of the app, independent of any wizard/dialog
    // being open -- DeviceDiscovery itself never opens the port, this just
    // corrects the stored transport target so a later Connect works; it
    // never initiates a connection on its own.
    connect(&DeviceDiscovery::instance(), &DeviceDiscovery::portAppeared, this, [this](DiscoveredPort port) {
        const MachineProfile* match = nullptr;
        int matchCount = 0;
        for (const MachineProfile& profile : MachineStore::instance().profiles()) {
            if (profile.device.isEmpty()) continue;
            if (profile.device.matches(port.vendorId, port.productId, port.serialNumber, port.byIdPath)) {
                match = &profile;
                ++matchCount;
            }
        }
        // More than one hit is genuine ambiguity (should not happen given
        // DeviceIdentity::matches()'s exact-match rule, but never guess);
        // leave it for the user via the wizard/Manage Machines instead.
        if (matchCount != 1 || !match
            || normalizeSerialPortLocation(match->transport.serialPort) == port.systemLocation) return;

        MachineProfile updated = *match;
        updated.transport.serialPort = port.systemLocation;
        MachineStore::instance().updateProfile(updated);
        if (m_machineController->profile().id == updated.id) {
            m_machineController->setProfile(updated);
            RuntimePresetService::instance().machineActivated(updated.id);
            syncCanvasWorkArea();
            updateConsolePanelState();
        }
        if (m_machinePanel)
            m_machinePanel->setProfiles(MachineStore::instance().profiles(), m_machineController->profile().id);
        syncMachineBottomPanel();
        showViewportStatusMessage(tr("Recognized \"%1\" on %2").arg(updated.name, port.systemLocation), 4000);
    });
    DeviceDiscovery::instance().subscribe();

    connect(m_machineController, &MachineController::connectionStateChanged, this,
            [this](ConnectionState state) {
        if (m_machinePanel) {
            m_machinePanel->setConnectionState(state);
            m_machinePanel->setCapabilities(m_machineController->capabilities());
        }
        syncMachineBottomPanel();
        m_bottomPanelBar->setMachineConnected(state != ConnectionState::Disconnected);
        updateOperationFlowHeaderActions();
        updateConsolePanelState();
        if (m_machinePanel)
            m_machinePanel->setFirmwareInfo(m_machineController->firmwareInfo());
        syncCanvasGoToPosition();
        // §1: a port an active session holds must not be probed again by
        // the wizard -- the second open() fails as "busy".
        QSet<QString> busy;
        if (state != ConnectionState::Disconnected
            && m_machineController->profile().transport.kind == TransportKind::Serial) {
            busy.insert(m_machineController->profile().transport.serialPort);
        }
        DeviceDiscovery::instance().setBusyPorts(busy);
    });
    connect(m_machineController, &MachineController::capabilitiesChanged, this,
            [this](const ControllerCapabilities& capabilities) {
        if (m_machinePanel)
            m_machinePanel->setCapabilities(capabilities);
        syncMachineBottomPanel();
        syncCanvasGoToPosition();
    });
    connect(m_machineController, &MachineController::statusChanged, this, [this](MachineStatus status) {
        if (m_machinePanel) {
            m_machinePanel->setMachineStatus(status);
            m_machinePanel->setConnectionState(m_machineController->connectionState());
            m_machinePanel->setFirmwareInfo(m_machineController->firmwareInfo());
        }
        syncMachineBottomPanel();
        updateConsolePanelState();
        // An alarm, and a completed homing cycle, both arrive as a status
        // report and both change what a Go To Position click would do.
        syncCanvasGoToPosition();
    });
    connect(m_machineController, &MachineController::positionChanged, this,
            [this](geometry::PointUm position) {
        if (m_machinePanel)
            m_machinePanel->setPosition(position);
        m_machineBottomPanel->setPosition(position);
    });
    connect(m_machineController, &MachineController::zPositionChanged, this,
            [this](units::Micron z) { m_machineBottomPanel->setZPosition(z); });
    connect(m_machineController, &MachineController::deviceError, this, [this](MachineError error) {
        showViewportStatusMessage(error.message, 4000);
        m_consoleBottomPanel->appendMessage(DeviceConsoleMessageKind::Error, error.message);
    });
    // The interlock's verdicts (docs/SAFETY-LAYER.md): a refusal is the
    // reason a jog, a frame or a console line did nothing, so it goes
    // where the operator is looking -- the status bar -- and into the
    // console next to the traffic it was about. A warning only goes to
    // the console: the command went out.
    connect(m_machineController, &MachineController::safetyEvent, this,
            [this](const machine::safety::SafetyEvent& event) {
        const bool blocked = event.verdict.blocked();
        const QString text = blocked
            ? tr("Safety layer refused \"%1\": %2").arg(event.command, event.verdict.summary())
            : tr("Safety layer warning for \"%1\": %2").arg(event.command, event.verdict.summary());
        m_consoleBottomPanel->appendMessage(
            blocked ? DeviceConsoleMessageKind::Error : DeviceConsoleMessageKind::Info, text);
        if (!blocked) return;
        showViewportStatusMessage(text, 6000);
        // A refused MANUAL command may have been the Go To Position tool's,
        // whose marker was drawn the moment the move was dispatched -- the
        // interlock's verdict cannot reach this thread any sooner than this.
        // Dropping the marker here is what keeps it from claiming the head
        // went somewhere it was never allowed to go.
        if (event.origin == machine::safety::CommandOrigin::Manual) {
            if (CanvasView* canvas = activeCanvas()) canvas->clearGoToPositionTarget();
        }
    });
    connect(m_machineController, &MachineController::lifecycleStateChanged, this,
            [this](JobLifecycleState state) {
        if (m_jobProgressPanel) {
            m_jobProgressPanel->setLifecycleState(state);
            m_jobProgressPanel->setValidation(m_machineController->lastValidation());
            m_jobProgressPanel->setEstimate(
                m_machineController->lastToolpath().estimate,
                !m_machineController->lastToolpath().segments.empty());
        }
        // Jog/Home/Frame depend on the JOB state too, not only the
        // connection -- see MachinePanel::updateButtons().
        if (m_machinePanel)
            m_machinePanel->setLifecycleState(state);
        syncMachineBottomPanel();
        updateOperationFlowHeaderActions();
        updateConsolePanelState();
        syncCanvasGoToPosition();
    });
    connect(m_machineController, &MachineController::progressChanged, this,
            [this](int done, int total) {
        if (m_jobProgressPanel)
            m_jobProgressPanel->setProgress(done, total);
    });

    connect(m_propsPanel, &PropertiesPanel::maskDensityChanged, this, [this](float density) {
        if (m_ctrl) m_ctrl->setMaskDensity(m_ctrl->activeLayerIndex(), density);
    });
    connect(m_propsPanel, &PropertiesPanel::maskFeatherBegin, this, [this]() {
        if (m_ctrl) m_ctrl->beginMaskFeather(m_ctrl->activeLayerIndex());
    });
    connect(m_propsPanel, &PropertiesPanel::maskFeatherPreview, this, [this](float radius) {
        if (m_ctrl) m_ctrl->previewMaskFeather(m_ctrl->activeLayerIndex(), radius);
    });
    connect(m_propsPanel, &PropertiesPanel::maskFeatherCommit, this, [this](float radius) {
        if (m_ctrl) m_ctrl->commitMaskFeather(m_ctrl->activeLayerIndex(), radius);
    });
    connect(m_propsPanel, &PropertiesPanel::maskInvertRequested, this, [this]() {
        if (m_ctrl) m_ctrl->invertLayerMask(m_ctrl->activeLayerIndex());
    });
    connect(m_propsPanel, &PropertiesPanel::maskOverlayToggled, this, [this](bool visible) {
        if (m_ctrl) m_ctrl->setMaskOverlayVisible(visible);
    });
    connect(m_propsPanel, &PropertiesPanel::maskOverlayOpacityChanged, this, [this](float opacity) {
        if (m_ctrl) m_ctrl->setMaskOverlayOpacity(opacity);
    });

    // ── Transform / Align / Quick Actions: all shortcuts to existing editor logic. ──
    connect(m_propsPanel, &PropertiesPanel::transformFieldEdited, this,
            [this](int field, double value) {
        const bool linked = m_propsPanel && m_propsPanel->proportionsLocked();
        applyPropertiesTransformEdit(field, value, linked);
    });
    connect(m_propsPanel, &PropertiesPanel::flipHorizontalRequested,
            this, &MainWindow::onMenuFlipHorizontal);
    connect(m_propsPanel, &PropertiesPanel::flipVerticalRequested,
            this, &MainWindow::onMenuFlipVertical);
    connect(m_propsPanel, &PropertiesPanel::alignRequested, this, [this](int type) {
        if (!m_canvas) return;
        switch (type) {
        case 0: m_canvas->alignLeft();    break;
        case 1: m_canvas->alignCenterH(); break;
        case 2: m_canvas->alignRight();   break;
        case 3: m_canvas->alignTop();     break;
        case 4: m_canvas->alignMiddleV(); break;
        case 5: m_canvas->alignBottom();  break;
        }
    });
    connect(m_propsPanel, &PropertiesPanel::distributeRequested, this, [this](int mode) {
        if (!m_ctrl) return;
        using DistributeMode = ImageController::DistributeMode;
        switch (mode) {
        case 0: m_ctrl->distributeSelectedNodes(DistributeMode::HorizontalCentres); break;
        case 1: m_ctrl->distributeSelectedNodes(DistributeMode::VerticalCentres);   break;
        case 2: m_ctrl->distributeSelectedNodes(DistributeMode::HorizontalGaps);    break;
        case 3: m_ctrl->distributeSelectedNodes(DistributeMode::VerticalGaps);      break;
        default: return;
        }
        refreshLayersUi();
    });
    connect(m_propsPanel, &PropertiesPanel::transformAnchorChanged, this, [this](int) {
        // X/Y now describe a different corner of the same box — nothing moved,
        // only the readout's frame of reference.
        refreshPropertiesPanel();
    });
    connect(m_propsPanel, &PropertiesPanel::alignTargetChanged, this, [this](int target) {
        if (m_canvas) m_canvas->setAlignTarget(target);
        if (m_toolBar) m_toolBar->setAlignTarget(target);
    });
    connect(m_propsPanel, &PropertiesPanel::resetTransformRequested, this, [this]() {
        if (!m_doc || !m_ctrl || m_doc->activeFlatIndex < 0) return;
        auto* node = m_doc->activeNode();
        if (!node || !node->layer || node->isPositionLocked()) return;
        if (!node->layer->hasResetTransform) {
            node->layer->resetTransform = node->transform;
            node->layer->hasResetTransform = true;
            return;
        }
        const QTransform before = node->transform;
        const QTransform after = node->layer->resetTransform;
        if (before == after) return;
        m_ctrl->setLayerTransform(m_doc->activeFlatIndex, after, &before);
    });
    // ── Smart Object section ──
    connect(m_propsPanel, &PropertiesPanel::smartObjectEditRequested, this, [this]() {
        if (m_doc) editSmartObjectContents(m_doc->activeFlatIndex);
    });
    connect(m_propsPanel, &PropertiesPanel::smartObjectUpdateRequested,
            this, &MainWindow::updateActiveSmartObjectContent);
    connect(m_propsPanel, &PropertiesPanel::smartObjectRelinkRequested,
            this, &MainWindow::relinkActiveSmartObject);

    // ── Document / Canvas page: all shortcuts to existing document logic. ──
    connect(m_propsPanel, &PropertiesPanel::canvasSizeEdited,
            this, &MainWindow::applyCanvasSizeEdit);
    connect(m_propsPanel, &PropertiesPanel::canvasBackgroundColorPreviewed,
            this, [this](const QColor& color) {
        if (m_ctrl)
            m_ctrl->previewDocumentBackgroundColor(color);
    });
    connect(m_propsPanel, &PropertiesPanel::canvasBackgroundColorChanged,
            this, [this](const QColor& before, const QColor& after) {
        if (m_ctrl)
            m_ctrl->setDocumentBackgroundColor(before, after);
    });
    connect(m_propsPanel, &PropertiesPanel::rulersToggled, this, [this](bool visible) {
        applyRulerGuideSetting([visible](RulerGuideSettings& s) {
            s.rulers.showRulers = visible;
        });
    });
    connect(m_propsPanel, &PropertiesPanel::rulerUnitChanged, this, [this](int unit) {
        applyRulerGuideSetting([unit](RulerGuideSettings& s) {
            s.rulers.unit = static_cast<RulerUnit>(unit);
        });
    });
    connect(m_propsPanel, &PropertiesPanel::gridToggled, this, [this](bool visible) {
        applyGridSetting([visible](GridSettings& s) { s.showGrid = visible; });
    });
    connect(m_propsPanel, &PropertiesPanel::gridSpacingChanged, this, [this](double spacing) {
        // One field, both axes: the per-axis values live in the settings page.
        applyGridSetting([spacing](GridSettings& s) {
            s.spacingXMm = spacing;
            s.spacingYMm = spacing;
        });
    });
    connect(m_propsPanel, &PropertiesPanel::gridColorChanged, this, [this](const QColor& color) {
        applyGridSetting([color](GridSettings& s) { s.lineColor = color; });
    });
    // Curves editor eyedropper/target: arm the active canvas to sample a pixel.
    if (auto* curvesEditor = m_propsPanel->curvesEditor()) {
        connect(curvesEditor, &CurvesEditorWidget::requestImagePick, this,
                [this](int mode) {
            if (m_canvas) m_canvas->setCurvesPickMode(mode);
        });
    }
    // Hue/Saturation editor eyedroppers: arm the active canvas to sample the
    // adjustment's input colour (mode 1 = main, 2 = add, 3 = subtract).
    if (auto* hsEditor = m_propsPanel->hueSaturationEditor()) {
        connect(hsEditor, &HueSaturationAdjustmentWidget::requestImagePick, this,
                [this](int mode) {
            if (m_canvas) m_canvas->setHueSatPickMode(mode);
        });
    }

    // Minimum width: 12.5% of screen, applied to each group's anchor dock. The
    // actual default arrangement is applied once via resetDockLayout() at the end
    // of construction (shared with Window → Workspaces → Reset Workspace).
    int minW = QGuiApplication::primaryScreen()->availableGeometry().width() / 8;
    m_histogramDock->setMinimumWidth(minW);
    m_layersDock->setMinimumWidth(minW);

    m_customShapesPanelDock = new QDockWidget(tr("Custom Shapes"), this);
    m_customShapesPanelDock->setObjectName(QStringLiteral("CustomShapesDock"));
    m_customShapesPanelDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    m_customShapesPanelDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable | QDockWidget::DockWidgetClosable);
    m_customShapesPanel = new CustomShapesPanel(this);
    m_customShapesPanelDock->setWidget(m_customShapesPanel);
    themePanelBg(m_customShapesPanel, thInit);
    addDockWidget(Qt::RightDockWidgetArea, m_customShapesPanelDock);
    m_customShapesPanelDock->setFloating(true);
    m_customShapesPanelDock->resize(380, 520);
    m_customShapesPanelDock->hide();

    connect(m_customShapesPanel, &CustomShapesPanel::iconSelected, this,
            [this](const ShapeIconInfo& icon) {
        if (m_canvas) {
            m_canvas->setCustomShapeIcon(icon);
            m_canvas->setShapeType(static_cast<int>(ShapeToolMode::CustomShape));
            m_canvas->setTool(CanvasView::Tool::Shape);
        }
        if (m_toolBar) {
            m_toolBar->setTool(static_cast<int>(CanvasView::Tool::Shape));
            m_toolBar->setShapeType(static_cast<int>(ShapeToolMode::CustomShape));
        }
        if (m_toolsPanel) {
            m_toolsPanel->setActiveShapeType(static_cast<int>(ShapeToolMode::CustomShape));
            m_toolsPanel->setActiveTool(static_cast<int>(CanvasView::Tool::Shape));
        }
    });

    auto* customShapesWatcher = new QFutureWatcher<QList<ShapeIconInfo>>(this);
    connect(customShapesWatcher, &QFutureWatcher<QList<ShapeIconInfo>>::finished, this,
            [this, customShapesWatcher]() {
        if (m_customShapesPanel) {
            connect(m_customShapesPanel, &CustomShapesPanel::iconsPrepared, this, [this, customShapesWatcher]() {
                m_customShapeIconPreloadFinished = true;
                emit customShapeIconPreloadFinished();
                customShapesWatcher->deleteLater();
            }, Qt::SingleShotConnection);
            m_customShapesPanel->setIcons(customShapesWatcher->result(), 380);
        } else {
            m_customShapeIconPreloadFinished = true;
            emit customShapeIconPreloadFinished();
            customShapesWatcher->deleteLater();
        }
    });
    customShapesWatcher->setFuture(QtConcurrent::run([]() {
        ShapeIconLibrary library;
        return library.loadBuiltInIcons();
    }));

    // After any float/dock/tab change, unwrap stray single-dock group containers
    // (the white-bordered leftover Qt leaves when a tab is dragged out of a
    // floating group) so they can never be re-merged into a crash.
    for (QDockWidget* d : { m_customShapesPanelDock,
                            m_layersDock, m_histogramDock, m_propsDock, m_helpersDock,
                            m_colorDock, m_swatchesDock, m_historyDock }) {
        // connect(d, &QDockWidget::topLevelChanged, this, [this](bool) { scheduleDockMaintenance(); });
        // connect(d, &QDockWidget::visibilityChanged, this, [this](bool) { scheduleDockMaintenance(); });
    }

    // The on-demand panels start floating but can be tabbed into the right-hand
    // column like any other; the ones built by makePanelDock() are already wired.
    for (QDockWidget* d : { m_customShapesPanelDock })
        watchDockTitleBar(d);

    // Establish the default panel arrangement (also reused by the menu action).
    resetDockLayout();

    // Every dock exists and is registered with QMainWindow by now, which is
    // the precondition for restoreState(): only here can the stored workspace
    // be put back. The default above is what stays on screen when there is
    // nothing stored or the stored blob is rejected.
    m_workspace = new WorkspaceManager(this, this, this);
    m_workspace->restoreWorkingLayout();
    m_workspace->watchDocks(panelDocks());

    // ── History Panel ──
    connect(m_historyPanel, &HistoryPanel::jumpRequested, this, [this](int idx) {
        if (!m_ctrl) return;
        m_ctrl->jumpToHistoryState(idx);
        m_canvas->syncLayersToGpu();
        m_canvas->update();
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
    });
    connect(m_historyPanel, &HistoryPanel::undoRequested, this, &MainWindow::onUndo);
    connect(m_historyPanel, &HistoryPanel::redoRequested, this, &MainWindow::onRedo);
    connect(m_historyPanel, &HistoryPanel::clearRequested, this, [this]() {
        if (m_ctrl) {
            m_ctrl->clearHistory();
            refreshHistoryPanel();
        }
    });

    setupAgents();

    m_statusMessageTimer = new QTimer(this);
    m_statusMessageTimer->setSingleShot(true);
    connect(m_statusMessageTimer, &QTimer::timeout, this, [this]() {
        if (m_statusMessageLabel)
            m_statusMessageLabel->setText(tr("Ready"));
        if (m_statusIconLabel) {
            m_statusIconLabel->clear();
            m_statusIconLabel->setVisible(false);
        }
    });

    connect(m_zoomCombo, &ZoomComboBox::zoomRequested, this, [this](float zoom) {
        if (m_canvas)
            m_canvas->setZoom(zoom);
        else if (m_zoomCombo)
            m_zoomCombo->setZoom(1.0f);
    });

    connect(m_toolsPanel, &ToolsPanel::toolSelected, this, &MainWindow::onToolSelected);
    connect(m_toolsPanel, &ToolsPanel::shapeToolSelected, this, [this](int shapeType) {
        if (m_canvas)
            m_canvas->setShapeType(shapeType);
        if (m_toolBar)
            m_toolBar->setShapeType(shapeType);
        onToolSelected(static_cast<int>(CanvasView::Tool::Shape));
        if (shapeType == static_cast<int>(ShapeToolMode::CustomShape))
            showCustomShapesPanel();
    });
    connect(m_toolsPanel, &ToolsPanel::toolGroupActivated,
            this, [this](int tool, const QString&, int activeSubTool, const QVector<int>& subTools) {
        clearSelectRefinePreview();
        int canvasTool = tool;
        if (tool == static_cast<int>(CanvasView::Tool::FillBucket)
            && activeSubTool == static_cast<int>(CanvasView::Tool::Gradient)) {
            canvasTool = static_cast<int>(CanvasView::Tool::Gradient);
        }
        // Move flyout hosts the independent Skew tool (like Fill Bucket hosts
        // Gradient): the Skew sub-tool maps to its own canvas tool.
        if (tool == static_cast<int>(CanvasView::Tool::Move)
            && activeSubTool == static_cast<int>(ToolsPanel::Skew)) {
            canvasTool = static_cast<int>(CanvasView::Tool::Skew);
        }
        // Temporarily hidden: AI Remove Tool will be released later.
        // Do not remove the implementation. Only the user-facing UI is disabled.
        /*
        if (tool == static_cast<int>(CanvasView::Tool::AiSelect)
            && activeSubTool == static_cast<int>(ToolsPanel::AiRemove)) {
            canvasTool = static_cast<int>(CanvasView::Tool::AiRemove);
        }
        */
        // Temporarily hidden: AI Remove Tool will be released later.
        // Do not remove the implementation. Only the user-facing UI is disabled.
        /*
        if (canvasTool == static_cast<int>(CanvasView::Tool::AiRemove)
            && !guardAiRemoveActivation())
            return;
        */
        if (m_canvas) {
            m_canvas->setTool(static_cast<CanvasView::Tool>(canvasTool));
            if (tool == static_cast<int>(CanvasView::Tool::Select))
                m_canvas->setSelectType(static_cast<SelectType>(activeSubTool));
        } else if (m_toolBar) {
            m_toolBar->setTool(canvasTool);
        }

        if (m_toolBar) {
            m_toolBar->setSubToolsForTool(tool, subTools, activeSubTool);
            // Temporarily hidden: AI Remove Tool will be released later.
            // Do not remove the implementation. Only the user-facing UI is disabled.
            /*
            else if (canvasTool == static_cast<int>(CanvasView::Tool::AiRemove) && m_canvas) {
                m_toolBar->setAiToolPageMode(AiToolPageMode::RemoveObject);
                m_toolBar->bindAiRemoveController(m_canvas->aiRemoveController());
            }
            */
            m_toolBar->setVisible(true);
        }
        updateToolBarLayout();
        updateDistortControls();
    });

    connect(m_layerPanel, &LayerPanel::addLayerRequested, this, &MainWindow::onAddLayer);
    connect(m_layerPanel, &LayerPanel::removeLayerRequested, this, &MainWindow::onRemoveLayer);
    connect(m_layerPanel, &LayerPanel::activeLayerChanged, this, &MainWindow::onActiveLayerChanged);
    connect(m_layerPanel, &LayerPanel::layerClicked, this, [this](int flatIndex) {
        if (m_objectEditContext == ObjectEditContext::Shape && m_doc) {
            auto* node = m_doc->nodeAt(flatIndex);
            if (node && node->id == m_objectEditId
                && m_doc->selectedFlatIndices.size() <= 1) {
                return;
            }
        }
        exitObjectEditMode();
    });
    connect(m_layerPanel, &LayerPanel::objectEditRequested, this,
            [this](int flatIndex) { enterObjectEditMode(flatIndex); });
    connect(m_layerPanel, &LayerPanel::imagePrepareRequested,
            this, &MainWindow::openImagePrepareDialog);
    connect(m_layerPanel, &LayerPanel::grayscaleViewRequested, this, [this](bool) {
        if (m_canvas) m_canvas->setGrayscaleMaskView(!m_canvas->isGrayscaleMaskView());
    });
    connect(m_layerPanel, &LayerPanel::layerStylesRequested,
            this, &MainWindow::showLayerStylesDialog);
    connect(m_layerPanel, &LayerPanel::smartObjectEditRequested,
            this, [this](int flatIndex) { editSmartObjectContents(flatIndex); });
    connect(m_layerPanel, &LayerPanel::smartObjectCommandRequested,
            this, &MainWindow::runSmartObjectCommand);

    connect(m_toolBar, &ToolOptionsBar::quickSelectSizeChanged, this, [this](int size) {
        if (m_canvas) m_canvas->setQuickSelectSize(static_cast<float>(size));
    });
    connect(m_toolBar, &ToolOptionsBar::foregroundColorChanged, this, [this](const QColor& color) {
        if (!m_colorEngine) return;
        m_colorEngine->setForegroundColor(color);
    });

    connect(m_toolBar, &ToolOptionsBar::fillBucketToleranceChanged, this, [this](int value) {
        if (m_canvas) m_canvas->setFillBucketTolerance(value);
    });
    connect(m_toolBar, &ToolOptionsBar::fillBucketColorChanged, this, [this](const QColor& color) {
        if (m_canvas) m_canvas->setFillBucketColor(color);
        if (m_colorEngine) m_colorEngine->setForegroundColor(color);
    });
    connect(m_toolBar, &ToolOptionsBar::gradientDefinitionChanged, this, [this](const GradientDefinition& definition) {
        if (m_canvas) m_canvas->setGradientDefinition(definition);
    });
    connect(m_toolBar, &ToolOptionsBar::gradientBlendModeChanged, this, [this](int mode) {
        if (m_canvas) m_canvas->setGradientBlendMode(static_cast<BlendMode>(mode));
    });
    connect(m_toolBar, &ToolOptionsBar::gradientOpacityChanged, this, [this](int opacity) {
        if (m_canvas) m_canvas->setGradientOpacity(std::clamp(opacity / 100.0f, 0.0f, 1.0f));
    });

    connect(m_toolBar, &ToolOptionsBar::openCustomShapesPanelRequested,
            this, &MainWindow::showCustomShapesPanel);

    connect(m_toolBar, &ToolOptionsBar::textFontChanged, this, &MainWindow::onTextFontChanged);
    connect(m_toolBar, &ToolOptionsBar::textSizeChanged, this, &MainWindow::onTextSizeChanged);
    connect(m_toolBar, &ToolOptionsBar::textBoldChanged, this, &MainWindow::onTextBoldChanged);
    connect(m_toolBar, &ToolOptionsBar::textItalicChanged, this, &MainWindow::onTextItalicChanged);
    connect(m_toolBar, &ToolOptionsBar::textUnderlineChanged, this, &MainWindow::onTextUnderlineChanged);
    connect(m_toolBar, &ToolOptionsBar::textStrikethroughChanged, this, &MainWindow::onTextStrikethroughChanged);
    connect(m_toolBar, &ToolOptionsBar::textColorChanged, this, &MainWindow::onTextColorChanged);
    // The text colour dialog previews on the canvas while it is open: every
    // intermediate colour repaints the selected text undo-lessly, and the one
    // undo step (or the restore) lands when the dialog closes.
    connect(m_toolBar, &ToolOptionsBar::textColorPreviewChanged, this, [this](const QColor& c) {
        if (m_canvas) m_canvas->previewTextColor(c);
    });
    connect(m_toolBar, &ToolOptionsBar::textColorPreviewFinished, this, [this](bool keep) {
        if (!m_canvas) return;
        m_canvas->endTextColorPreview(keep);
        refreshLayerPanel();
        refreshHistoryPanel();
    });
    connect(m_toolBar, &ToolOptionsBar::textAlignChanged, this, &MainWindow::onTextAlignChanged);
    connect(m_toolBar, &ToolOptionsBar::textTrackingChanged, this, &MainWindow::onTextTrackingChanged);
    connect(m_toolBar, &ToolOptionsBar::textLeadingChanged, this, &MainWindow::onTextLeadingChanged);

    connect(m_toolBar, &ToolOptionsBar::zoomFitClicked, this, [this]() {
        if (m_canvas) m_canvas->fitToView();
    });
    connect(m_toolBar, &ToolOptionsBar::zoomOriginalClicked, this, [this]() {
        if (m_canvas) m_canvas->zoomToOriginal();
    });
    // Checking a mode also turns the master switch on, so one click is enough
    // to start snapping; unchecking leaves the master alone so the other mode
    // keeps working.
    connect(m_statusSnapGridBtn, &QPushButton::clicked, this, [this](bool checked) {
        applyRulerGuideSetting([checked](RulerGuideSettings& s) {
            s.snap.snapToGrid = checked;
            if (checked)
                s.snap.enabled = true;
        });
        updateSnapStatusButtons();
    });
    connect(m_statusSnapObjectsBtn, &QPushButton::clicked, this, [this](bool checked) {
        applyRulerGuideSetting([checked](RulerGuideSettings& s) {
            s.snap.snapToObjects = checked;
            if (checked)
                s.snap.enabled = true;
        });
        updateSnapStatusButtons();
    });
    connect(m_statusCamViewBtn, &QPushButton::clicked, this, [this]() {
        if (m_ctrl)
            m_ctrl->toggleCanvasDisplayMode();
        updateCamViewButton();
    });
    connect(m_statusToolpathsBtn, &QPushButton::clicked, this, [this]() {
        updateToolpathsButton();
    });
    connect(m_statusZoomFitBtn, &QPushButton::clicked, this, [this]() {
        if (m_canvas) m_canvas->fitToView();
    });
    connect(m_statusZoom100Btn, &QPushButton::clicked, this, [this]() {
        if (m_canvas) m_canvas->zoomToOriginal();
    });

    connect(m_colorEngine, &ColorEngine::foregroundColorChanged, this, [this](const QColor& color) {
        if (m_toolBar) m_toolBar->setForegroundColor(color);
        if (m_canvas) m_canvas->setFillBucketColor(color);
        if (m_canvas) m_canvas->setShapeFillColor(color);
        // A text layer's color is only recolored by the foreground swatch when the
        // Move tool is active. Otherwise picking a colour while a text layer
        // happens to be selected must not repaint it.
        const CanvasView::Tool tool = m_canvas ? m_canvas->currentTool() : CanvasView::Tool::Move;
        if (m_canvas && tool == CanvasView::Tool::Move)
            m_canvas->setTextColor(color);
        // behavior: with Move tool and a shape selected,
        // foreground updates shape fill directly.
        if (m_doc && m_ctrl && m_canvas && tool == CanvasView::Tool::Move) {
            const int activeIndex = m_doc->activeFlatIndex;
            auto* node = m_doc->nodeAt(activeIndex);
            if (node && node->layer && node->layer->shapeData) {
                ShapeData data = *node->layer->shapeData;
                data.style.fillColor = color;
                m_ctrl->modifyShapeLayer(activeIndex, data);
            }
        }
    });
    connect(m_colorEngine, &ColorEngine::backgroundColorChanged, this, [this](const QColor& color) {
        if (m_toolBar) m_toolBar->setBackgroundColor(color);
        if (m_canvas) m_canvas->setShapeStrokeColor(color);
        // behavior: with Move tool and a shape selected,
        // background updates shape stroke directly.
        const CanvasView::Tool tool = m_canvas ? m_canvas->currentTool() : CanvasView::Tool::Move;
        if (m_doc && m_ctrl && m_canvas && tool == CanvasView::Tool::Move) {
            const int activeIndex = m_doc->activeFlatIndex;
            auto* node = m_doc->nodeAt(activeIndex);
            if (node && node->layer && node->layer->shapeData) {
                ShapeData data = *node->layer->shapeData;
                data.style.strokeColor = color;
                m_ctrl->modifyShapeLayer(activeIndex, data);
            }
        }
    });
    connect(m_colorPaletteBar, &ColorPaletteBar::foregroundColorSelected, this, [this](const QColor& color) {
        if (!m_colorEngine) return;
        m_colorEngine->setForegroundColor(color);
    });
    connect(m_colorPaletteBar, &ColorPaletteBar::backgroundColorSelected, this, [this](const QColor& color) {
        if (!m_colorEngine) return;
        m_colorEngine->setBackgroundColor(color);
    });

    // color.swap is owned by the ShortcutManager dispatcher (callback below), not
    // a QShortcut — so the Crop modal's X can outrank it by context. (color.reset
    // stays a global QShortcut for now; D is reserved for the future Skew work.)
    auto* defaultShortcut = new QShortcut(this);
    ShortcutManager::instance()->registerShortcut("color.reset_default", defaultShortcut);
    connect(defaultShortcut, &QShortcut::activated, this, [this]() {
        if (!m_colorEngine) return;
        m_colorEngine->resetDefaultColors();
    });

    m_toolBar->setForegroundColor(m_colorEngine->foregroundColor());
    m_toolBar->setBackgroundColor(m_colorEngine->backgroundColor());
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        if (m_colorEngine) m_colorEngine->save();
        SwatchManager::instance()->save();
    });

    connect(m_toolBar, &ToolOptionsBar::eyedropperSampleModeChanged, this, [this](int mode) {
        if (m_canvas) m_canvas->setEyedropperSampleMode(static_cast<SampleMode>(mode));
    });
    connect(m_toolBar, &ToolOptionsBar::eyedropperSampleSizeChanged, this, [this](int size) {
        if (m_canvas) m_canvas->setEyedropperSampleSize(static_cast<SampleSize>(size));
    });

    // Shape tool connections
    auto updateActiveShape = [this](auto mutate) {
        if (!m_doc || !m_ctrl) return;
        const int activeIndex = m_doc->activeFlatIndex;
        auto* node = m_doc->nodeAt(activeIndex);
        if (!node || !node->layer || !node->layer->shapeData) return;
        ShapeData data = *node->layer->shapeData;
        mutate(data);
        m_ctrl->modifyShapeLayer(activeIndex, data);
    };

    connect(m_toolBar, &ToolOptionsBar::shapeTypeChanged, this, [this](int type) {
        if (m_canvas) m_canvas->setShapeType(type);
        if (m_toolsPanel) m_toolsPanel->setActiveShapeType(type);
    });
    connect(m_toolBar, &ToolOptionsBar::penModeChanged, this, [this](int mode) {
        if (m_canvas) m_canvas->setPenMode(mode);
    });
    connect(m_toolBar, &ToolOptionsBar::measureOptionsChanged, this,
            [this](const measure::Options& options) {
        if (m_canvas) m_canvas->setMeasureOptions(options);
    });
    connect(m_toolBar, &ToolOptionsBar::penFinishClicked, this, [this]() {
        if (m_canvas) m_canvas->finishPenPath();
    });
    connect(m_toolBar, &ToolOptionsBar::penCloseClicked, this, [this]() {
        if (m_canvas) m_canvas->closePenPath();
    });
    connect(m_toolBar, &ToolOptionsBar::pathInsertNodeClicked, this, [this]() {
        if (m_canvas) m_canvas->insertPathNode();
    });
    connect(m_toolBar, &ToolOptionsBar::pathRemoveNodeClicked, this, [this]() {
        if (m_canvas) m_canvas->removeSelectedPathNodes();
    });
    connect(m_toolBar, &ToolOptionsBar::pathNodeTypeClicked, this, [this](int type) {
        if (m_canvas) m_canvas->setSelectedPathNodeType(type);
    });
    connect(m_toolBar, &ToolOptionsBar::pathSegmentLineClicked, this, [this]() {
        if (m_canvas) m_canvas->convertSelectedPathSegment(false);
    });
    connect(m_toolBar, &ToolOptionsBar::pathSegmentCurveClicked, this, [this]() {
        if (m_canvas) m_canvas->convertSelectedPathSegment(true);
    });
    connect(m_toolBar, &ToolOptionsBar::pathToggleClosedClicked, this, [this]() {
        if (m_canvas) m_canvas->toggleSelectedPathClosed();
    });
    connect(m_toolBar, &ToolOptionsBar::pathSplitClicked, this, [this]() {
        if (m_canvas) m_canvas->splitSelectedPath();
    });
    connect(m_toolBar, &ToolOptionsBar::pathJoinClicked, this, [this]() {
        if (m_canvas) m_canvas->joinSelectedPathNodes();
    });
    connect(m_toolBar, &ToolOptionsBar::pathReverseClicked, this, [this]() {
        if (m_canvas) m_canvas->reverseSelectedPath();
    });
    // Same mutation as updateActiveShape, but through the controller's preview
    // session: a colour dialog repaints the selected shape on every intermediate
    // value and still leaves a single undo step behind.
    auto previewActiveShape = [this](auto mutate) {
        if (!m_doc || !m_ctrl) return;
        const int activeIndex = m_doc->activeFlatIndex;
        auto* node = m_doc->nodeAt(activeIndex);
        if (!node || !node->layer || !node->layer->shapeData) return;
        m_ctrl->beginShapeDataPreview(activeIndex);
        ShapeData data = *node->layer->shapeData;
        mutate(data);
        m_ctrl->previewShapeData(data);
    };

    connect(m_toolBar, &ToolOptionsBar::shapeFillColorChanged, this, [this, updateActiveShape](const QColor& c) {
        if (m_canvas) m_canvas->setShapeFillColor(c);
        // A live preview already applied this colour and commits its own single
        // undo step when the dialog closes; editing again here would duplicate
        // the history entry.
        if (m_ctrl && m_ctrl->shapeDataPreviewActive()) return;
        updateActiveShape([&](ShapeData& data) {
            data.style.fillEnabled = true;
            data.style.fillColor = c;
        });
    });
    connect(m_toolBar, &ToolOptionsBar::shapeFillColorPreviewChanged, this,
            [this, previewActiveShape](const QColor& c) {
        if (m_canvas) m_canvas->setShapeFillColor(c);
        previewActiveShape([&](ShapeData& data) {
            data.style.fillEnabled = true;
            data.style.fillColor = c;
        });
    });
    connect(m_toolBar, &ToolOptionsBar::shapeFillEnabledChanged, this, [this, updateActiveShape](bool enabled) {
        if (m_canvas) m_canvas->setShapeFillEnabled(enabled);
        updateActiveShape([&](ShapeData& data) { data.style.fillEnabled = enabled; });
    });
    connect(m_toolBar, &ToolOptionsBar::shapeStrokeColorChanged, this, [this, updateActiveShape](const QColor& c) {
        if (m_canvas) m_canvas->setShapeStrokeColor(c);
        if (m_ctrl && m_ctrl->shapeDataPreviewActive()) return;
        updateActiveShape([&](ShapeData& data) {
            data.style.strokeEnabled = true;
            data.style.strokeColor = c;
        });
    });
    connect(m_toolBar, &ToolOptionsBar::shapeStrokeColorPreviewChanged, this,
            [this, previewActiveShape](const QColor& c) {
        if (m_canvas) m_canvas->setShapeStrokeColor(c);
        previewActiveShape([&](ShapeData& data) {
            data.style.strokeEnabled = true;
            data.style.strokeColor = c;
        });
    });
    connect(m_toolBar, &ToolOptionsBar::shapeColorPreviewFinished, this, [this](bool keep) {
        if (m_ctrl) m_ctrl->endShapeDataPreview(keep);
        if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
        refreshLayerPanel();
        refreshHistoryPanel();
    });
    connect(m_toolBar, &ToolOptionsBar::shapeStrokeEnabledChanged, this, [this, updateActiveShape](bool enabled) {
        if (m_canvas) m_canvas->setShapeStrokeEnabled(enabled);
        updateActiveShape([&](ShapeData& data) { data.style.strokeEnabled = enabled; });
    });
    connect(m_toolBar, &ToolOptionsBar::shapeStrokeWidthChanged, this, [this, updateActiveShape](int w) {
        if (m_canvas) {
            float ndcW = static_cast<float>(w) / (m_doc ? m_doc->size.width() : 500.0f) * 2.0f;
            m_canvas->setShapeStrokeWidth(ndcW);
            updateActiveShape([&](ShapeData& data) { data.style.strokeWidth = ndcW; });
        }
    });
    connect(m_toolBar, &ToolOptionsBar::shapeCornerRadiusChanged, this, [this, updateActiveShape](int r) {
        if (m_canvas) {
            float ndcR = static_cast<float>(r) / (m_doc ? m_doc->size.width() : 500.0f) * 2.0f;
            m_canvas->setShapeCornerRadius(ndcR);
            updateActiveShape([&](ShapeData& data) {
                if (data.metadata.presetId == QLatin1String("rectangle")) {
                    const QRectF localBounds = data.path.localBounds.isNull()
                        ? QRectF(0.0, 0.0, 1.0, 1.0)
                        : data.path.localBounds;
                    // ndcR is a canvas-space radius; build circular corners that
                    // account for the (possibly non-uniform) localToCanvas scale
                    // and the document's aspect (canvas->pixel) anisotropy.
                    const QPointF canvasToPixelScale(
                        std::max(1, m_doc ? m_doc->size.width() : 1) * 0.5,
                        std::max(1, m_doc ? m_doc->size.height() : 1) * 0.5);
                    data.path = ndcR > 0.0
                        ? ShapePresetFactory::createRoundedRectangleForTransform(
                              localBounds, ndcR, data.transform.localToCanvas,
                              canvasToPixelScale)
                        : ShapePresetFactory::createRectangle(localBounds);
                    data.metadata.parameters.insert(QStringLiteral("cornerRadius"), ndcR);
                    data.metadata.parametricEditable = true;
                }
            });
        }
    });
    connect(m_toolBar, &ToolOptionsBar::shapeSidesChanged, this, [this, updateActiveShape](int sides) {
        if (m_canvas) m_canvas->setShapeSides(sides);
        updateActiveShape([&](ShapeData& data) {
            const QRectF localBounds = data.path.localBounds.isNull()
                ? QRectF(0.0, 0.0, 1.0, 1.0)
                : data.path.localBounds;
            if (data.metadata.presetId == QLatin1String("polygon")) {
                data.path = ShapePresetFactory::createPolygon(localBounds, sides);
                data.metadata.parameters.insert(QStringLiteral("sides"), sides);
                data.metadata.parametricEditable = true;
            } else if (data.metadata.presetId == QLatin1String("star")) {
                StarOptions options;
                options.points = sides;
                data.path = ShapePresetFactory::createStar(localBounds, options);
                data.metadata.parameters.insert(QStringLiteral("points"), sides);
                data.metadata.parametricEditable = true;
            }
        });
    });

    connect(m_toolBar, &ToolOptionsBar::moveAutoSelectChanged, this, [this](bool enabled) {
        if (m_canvas) m_canvas->setAutoSelect(enabled);
    });
    connect(m_toolBar, &ToolOptionsBar::moveAutoSelectTargetChanged, this, [this](int target) {
        if (m_canvas) m_canvas->setAutoSelectGroup(target == 1);
    });
    connect(m_toolBar, &ToolOptionsBar::moveShowTransformControlsChanged, this, [this](bool show) {
        if (m_canvas) m_canvas->setShowTransformControls(show);
    });
    connect(m_toolBar, &ToolOptionsBar::objectCommandRequested,
            this, &MainWindow::runObjectCommand);
    connect(m_toolBar, &ToolOptionsBar::alignTargetChanged, this, [this](int target) {
        if (m_canvas) m_canvas->setAlignTarget(target);
        if (m_propsPanel) m_propsPanel->setAlignTarget(target);
    });
    connect(m_toolBar, &ToolOptionsBar::previewRequested, this, &MainWindow::openPreviewWindow);
    connect(m_toolBar, &ToolOptionsBar::burnRequested, this, &MainWindow::openBurnWorkspace);
    connect(m_toolBar, &ToolOptionsBar::distortClicked, this, [this]() {
        if (!m_canvas) return;
        // Distort/Perspective are internal modes of the Skew tool: the buttons
        // switch the mode without changing the active tool or ending the session.
        m_canvas->beginDistort(TransformMode::Distort);
        updateDistortControls();
    });
    connect(m_toolBar, &ToolOptionsBar::perspectiveClicked, this, [this]() {
        if (!m_canvas) return;
        m_canvas->beginDistort(TransformMode::Perspective);
        updateDistortControls();
    });
    connect(m_toolBar, &ToolOptionsBar::distortResetClicked, this, [this]() {
        if (m_canvas) m_canvas->resetDistort();
        updateDistortControls();
    });
    connect(m_toolBar, &ToolOptionsBar::distortApplyClicked, this, [this]() {
        // Commit the current transform and leave edit mode.
        if (m_canvas) m_canvas->commitDistort();
        updateDistortControls();
    });
    connect(m_toolBar, &ToolOptionsBar::transformFieldEdited, this,
            &MainWindow::applyPropertiesTransformEdit);
    connect(m_toolBar, &ToolOptionsBar::transformCancelClicked, this, [this]() {
        if (m_canvas) m_canvas->cancelFreeTransform();
    });
    connect(m_toolBar, &ToolOptionsBar::transformApplyClicked, this, [this]() {
        if (m_canvas) m_canvas->commitFreeTransform();
    });
    // Options-bar Align bar removed; the Properties panel's AlignBar drives
    // alignment instead (see PropertiesPanel::alignRequested / alignTargetChanged
    // / resetTransformRequested connections above). m_alignBar is never created.
    // connect(m_alignBar, &AlignBar::alignLeftClicked, this, [this]() {
    //     if (m_canvas) m_canvas->alignLeft();
    // });
    // connect(m_alignBar, &AlignBar::alignCenterHClicked, this, [this]() {
    //     if (m_canvas) m_canvas->alignCenterH();
    // });
    // connect(m_alignBar, &AlignBar::alignRightClicked, this, [this]() {
    //     if (m_canvas) m_canvas->alignRight();
    // });
    // connect(m_alignBar, &AlignBar::alignTopClicked, this, [this]() {
    //     if (m_canvas) m_canvas->alignTop();
    // });
    // connect(m_alignBar, &AlignBar::alignMiddleVClicked, this, [this]() {
    //     if (m_canvas) m_canvas->alignMiddleV();
    // });
    // connect(m_alignBar, &AlignBar::alignBottomClicked, this, [this]() {
    //     if (m_canvas) m_canvas->alignBottom();
    // });
    // connect(m_alignBar, &AlignBar::alignCenterClicked, this, [this]() {
    //     if (!m_canvas) return;
    //     m_canvas->alignCenterH();
    //     m_canvas->alignMiddleV();
    // });
    // connect(m_alignBar, &AlignBar::alignTargetChanged, this, [this](int target) {
    //     if (m_canvas) m_canvas->setAlignTarget(target);
    // });
    // connect(m_alignBar, &AlignBar::resetTransformClicked, this, [this]() {
    //     ...
    // });
    connect(m_toolBar, &ToolOptionsBar::selectTypeChanged, this, [this](int t) {
        if (m_toolsPanel) {
            m_toolsPanel->setActiveSubTool(static_cast<int>(CanvasView::Tool::Select), t);
            m_toolBar->setSubToolsForTool(static_cast<int>(CanvasView::Tool::Select),
                                          m_toolsPanel->activeSubToolsForTool(static_cast<int>(CanvasView::Tool::Select)),
                                          t);
        }
        if (m_canvas) m_canvas->setSelectType(static_cast<SelectType>(t));
    });
    connect(m_toolBar, &ToolOptionsBar::toleranceChanged, this, [this](int v) {
        if (m_canvas) m_canvas->setQuickSelectTolerance(static_cast<float>(v));
    });
    connect(m_toolBar, &ToolOptionsBar::selectModeChanged, this, [this](int m) {
        if (m_canvas) m_canvas->setSelectMode(static_cast<SelectMode>(m));
    });
    connect(m_toolBar, &ToolOptionsBar::selectAntiAliasChanged, this, [this](bool enabled) {
        if (m_canvas) m_canvas->setSelectAntiAlias(enabled);
    });
    connect(m_toolBar, &ToolOptionsBar::selectAllClicked, this, [this]() {
        if (m_ctrl) m_ctrl->executeTool("select_all", {});
    });
    connect(m_toolBar, &ToolOptionsBar::deselectClicked, this, [this]() {
        if (m_ctrl) m_ctrl->executeTool("deselect", {});
    });
    connect(m_toolBar, &ToolOptionsBar::invertClicked, this, [this]() {
        if (m_ctrl) m_ctrl->executeTool("select_invert", {});
    });
    connect(m_toolBar, &ToolOptionsBar::generativeFillClicked,
            this, &MainWindow::onGenerativeFill);
    connect(m_toolBar, &ToolOptionsBar::cropToSelectionClicked, this, [this]() {
        if (m_ctrl) m_ctrl->executeTool("crop_to_selection", {});
    });
    connect(m_toolBar, &ToolOptionsBar::cropAspectRatioChanged, this, [this](const QSizeF& r) {
        if (m_canvas) m_canvas->setCropAspectRatio(r);
    });
    connect(m_toolBar, &ToolOptionsBar::cropGuideChanged, this, [this](int t) {
        if (m_canvas) m_canvas->setCropGuideType(t);
    });
    connect(m_toolBar, &ToolOptionsBar::cropOverlayOpacityChanged, this, [this](float o) {
        if (m_canvas) m_canvas->setCropOverlayOpacity(o);
    });
    connect(m_toolBar, &ToolOptionsBar::cropStraightenChanged, this, [this](float a) {
        if (m_canvas) m_canvas->setCropStraightenAngle(a);
    });
    connect(m_toolBar, &ToolOptionsBar::cropCustomSizeChanged, this, [this](int w, int h) {
        if (m_canvas) m_canvas->setCropCustomSize(w, h);
    });
    connect(m_toolBar, &ToolOptionsBar::cropResetClicked, this, [this]() {
        if (m_canvas) { m_canvas->resetCrop(); m_canvas->update(); }
    });
    connect(m_toolBar, &ToolOptionsBar::cropCommitClicked, this, [this]() {
        if (m_canvas) m_canvas->commitCropAction();
    });
    connect(m_toolBar, &ToolOptionsBar::refineEdgeClicked, this, &MainWindow::openRefineEdgeDialog);
    connect(m_toolBar, &ToolOptionsBar::featherClicked, this, [this](int r) {
        applySelectRefinePreview(SelectRefineOp::Feather, r);
    });
    connect(m_toolBar, &ToolOptionsBar::growClicked, this, [this](int p) {
        applySelectRefinePreview(SelectRefineOp::Grow, p);
    });
    connect(m_toolBar, &ToolOptionsBar::shrinkClicked, this, [this](int p) {
        applySelectRefinePreview(SelectRefineOp::Shrink, p);
    });
    connect(m_toolBar, &ToolOptionsBar::borderClicked, this, [this](int p) {
        applySelectRefinePreview(SelectRefineOp::Border, p);
    });
    connect(m_toolBar, &ToolOptionsBar::smoothClicked, this, [this](int r) {
        applySelectRefinePreview(SelectRefineOp::Smooth, r);
    });

    auto* shortcuts = ShortcutManager::instance();
    shortcuts->registerCallback(QStringLiteral("select.all"), [this]() {
        if (m_ctrl) m_ctrl->executeTool("select_all", {});
    });
    shortcuts->registerCallback(QStringLiteral("select.deselect"), [this]() {
        if (m_ctrl) m_ctrl->executeTool("deselect", {});
    });
    shortcuts->registerCallback(QStringLiteral("select.invert"), [this]() {
        if (m_ctrl) m_ctrl->executeTool("select_invert", {});
    });
    shortcuts->registerCallback(QStringLiteral("select.refine"), [this]() {
        openRefineEdgeDialog();
    });
    shortcuts->registerCallback(QStringLiteral("selection.crop_to_selection"), [this]() {
        if (m_ctrl) m_ctrl->executeTool("crop_to_selection", {});
    });
    shortcuts->registerCallback(QStringLiteral("panel.layers.toggle"), [this]() {
        if (!m_layersDock || !m_layerPanel) return;
        if (m_layersDock->isVisible() && !m_layersDock->isHidden()) {
            m_layersDock->hide();
            return;
        }
        m_layersDock->show();
        m_layersDock->raise();
        m_layerPanel->focusLayerList();
    });
    shortcuts->registerCallback(QStringLiteral("panel.layers.focus"), [this]() {
        if (!m_layersDock || !m_layerPanel) return;
        m_layersDock->show();
        m_layersDock->raise();
        m_layerPanel->focusLayerList();
    });
    shortcuts->registerCallback(QStringLiteral("text.bold"), [this]() {
        if (!m_toolBar) return;
        const bool next = !m_toolBar->textBold();
        m_toolBar->setTextBold(next);
        onTextBoldChanged(next);
    });
    shortcuts->registerCallback(QStringLiteral("text.italic"), [this]() {
        if (!m_toolBar) return;
        const bool next = !m_toolBar->textItalic();
        m_toolBar->setTextItalic(next);
        onTextItalicChanged(next);
    });
    shortcuts->registerCallback(QStringLiteral("text.underline"), [this]() {
        if (!m_toolBar) return;
        const bool next = !m_toolBar->textUnderline();
        m_toolBar->setTextUnderline(next);
        onTextUnderlineChanged(next);
    });
    shortcuts->registerCallback(QStringLiteral("text.strikethrough"), [this]() {
        if (!m_toolBar) return;
        const bool next = !m_toolBar->textStrikethrough();
        m_toolBar->setTextStrikethrough(next);
        onTextStrikethroughChanged(next);
    });
    shortcuts->registerCallback(QStringLiteral("canvas.commit"), [this]() {
        if (!m_canvas) return;
        if (m_canvas->isDistortActive()) {
            m_canvas->commitDistort();
            updateDistortControls();
        } else if (m_canvas->isFreeTransformActive()) {
            m_canvas->commitFreeTransform();
        } else if (m_canvas->currentTool() == CanvasView::Tool::Crop && m_canvas->isCropActive()) {
            m_canvas->commitCropAction();
        }
    });
    shortcuts->registerCallback(QStringLiteral("canvas.cancel"), [this]() {
        if (!m_canvas) return;
        if (m_canvas->isDistortActive()) {
            m_canvas->cancelDistort();
            updateDistortControls();
        } else if (m_canvas->isFreeTransformActive()) {
            m_canvas->cancelFreeTransform();
        } else if (m_canvas->currentTool() == CanvasView::Tool::Crop && m_canvas->isCropActive()) {
            m_canvas->resetCrop();
            m_canvas->update();
        } else {
            exitObjectEditMode();
        }
    });

    // ── Structural layer shortcuts ──
    // Group/Ungroup/Arrange/Clipping are owned by their Layer-menu QActions (see
    // above) to avoid double-firing. The actions below have no menu home (or no
    // default key) and need the dispatcher's context gating, so they stay as
    // ShortcutManager callbacks. All share the MainWindow::refreshLayersUi member.
    shortcuts->registerCallback(QStringLiteral("layer.new.quick"), [this]() {
        if (!m_ctrl || !m_doc) return;
        if (!m_doc->size.isValid() || m_doc->size.isNull())
            m_doc->size = QSize(1024, 768);
        m_ctrl->newLayer();
        refreshLayersUi();
    });
    shortcuts->registerCallback(QStringLiteral("layer.new.group"), [this]() { groupSelectedLayers(); });
    // Select Layer Above/Below walks the flat stack (index 0 = top). "Above"
    // moves toward the front (lower index); "Below" toward the back.
    auto selectIndex = [this](int idx) {
        if (!m_ctrl || !m_doc || idx < 0 || idx >= m_doc->flatCount()) return;
        m_ctrl->setActiveNode(idx);
        refreshLayersUi();
    };
    shortcuts->registerCallback(QStringLiteral("layer.select.above"), [this, selectIndex]() {
        if (m_ctrl) selectIndex(m_ctrl->activeLayerIndex() - 1);
    });
    shortcuts->registerCallback(QStringLiteral("layer.select.below"), [this, selectIndex]() {
        if (m_ctrl) selectIndex(m_ctrl->activeLayerIndex() + 1);
    });
    shortcuts->registerCallback(QStringLiteral("layer.select.top"), [selectIndex]() { selectIndex(0); });
    shortcuts->registerCallback(QStringLiteral("layer.select.bottom"), [this, selectIndex]() {
        if (m_doc) selectIndex(m_doc->flatCount() - 1);
    });
    shortcuts->registerCallback(QStringLiteral("layer.select.all"), [this]() {
        if (!m_ctrl) return;
        m_ctrl->selectAllNodes();
        refreshLayersUi();
    });
    // Lock toggles (Etapa 9, parcial): apply one LockFlag bit across the whole
    // multi-selection, deriving the new on/off state from the active node so a
    // mixed selection settles consistently (mirrors the panel's lock buttons).
    auto toggleLockBit = [this](int flagBit) {
        if (!m_ctrl || !m_doc) return;
        std::vector<int> indices(m_doc->selectedFlatIndices.begin(),
                                 m_doc->selectedFlatIndices.end());
        if (indices.empty() && m_doc->activeFlatIndex >= 0)
            indices.push_back(m_doc->activeFlatIndex);
        if (indices.empty()) return;
        const int refIdx = (m_doc->activeFlatIndex >= 0) ? m_doc->activeFlatIndex
                                                         : indices.front();
        auto* ref = m_doc->nodeAt(refIdx);
        const bool currentlyOn = ref && (ref->lockFlags & flagBit) != 0;
        m_ctrl->setNodesLockBit(indices, flagBit, !currentlyOn);
        refreshLayersUi();
    };
    shortcuts->registerCallback(QStringLiteral("layer.lock.transparent.toggle"), [toggleLockBit]() { toggleLockBit(LockTransparent); });
    shortcuts->registerCallback(QStringLiteral("layer.lock.image.toggle"),       [toggleLockBit]() { toggleLockBit(LockImage); });
    shortcuts->registerCallback(QStringLiteral("layer.lock.position.toggle"),    [toggleLockBit]() { toggleLockBit(LockPosition); });
    shortcuts->registerCallback(QStringLiteral("layer.lock.all.toggle"),         [toggleLockBit]() { toggleLockBit(LockAll); });

    // Layer-style clipboard (Etapa 10). No default keys — customizable, and also
    // surfaced in the Layer Panel context menu. The controller routes each
    // through commitLayerEffects (undo + Lock-All gating).
    shortcuts->registerCallback(QStringLiteral("layer.effects.copy"), [this]() {
        if (m_ctrl && m_doc) m_ctrl->copyLayerEffects(m_doc->activeFlatIndex);
    });
    shortcuts->registerCallback(QStringLiteral("layer.effects.paste"), [this]() {
        if (!m_ctrl) return;
        m_ctrl->pasteLayerEffects();
        refreshLayersUi();
    });
    shortcuts->registerCallback(QStringLiteral("layer.effects.clear"), [this]() {
        if (!m_ctrl || !m_doc) return;
        m_ctrl->clearLayerEffects(m_doc->activeFlatIndex);
        refreshLayersUi();
    });
    shortcuts->registerCallback(QStringLiteral("layer.effects.toggle_all"), [this]() {
        if (!m_ctrl || !m_doc) return;
        m_ctrl->toggleAllLayerEffects(m_doc->activeFlatIndex);
        refreshLayersUi();
    });

    // ── Etapa 2: keys migrated off CanvasView::keyPressEvent onto the dispatcher.
    // The qApp event filter resolves these before the canvas handler; their scope
    // (Canvas) suppresses them while a text field / canvas text edit is active,
    // so typing '\\' and Ctrl+I-as-Italic keep working.
    shortcuts->registerCallback(QStringLiteral("canvas.edit_mask"), [this]() {
        if (m_canvas) m_canvas->toggleMaskRubylith();
    });
    // Contextual Ctrl+I: invert the mask when it is the edit target, else invert
    // the layer pixels. (Italic in a text edit is handled by text.italic, which
    // outranks this Canvas-scope action while editing text.)
    shortcuts->registerCallback(QStringLiteral("edit.invert_contextual"), [this]() {
        if (!m_ctrl || !m_canvas || !m_doc) return;
        if (m_canvas->isEditingMask())
            m_ctrl->invertLayerMask(m_doc->activeFlatIndex);
        else
            m_ctrl->executeTool("invert_colors", {});
        m_canvas->update();
    });
    // Swap FG/BG colors (X) — Canvas scope; the Crop modal's X (Modal scope)
    // outranks it while cropping.
    shortcuts->registerCallback(QStringLiteral("color.swap"), [this]() {
        if (m_colorEngine) m_colorEngine->swapForegroundBackground();
    });
    // Crop modal keys. Modal scope also covers Free Transform / Distort, so guard
    // on the Crop tool actually being active before touching the crop controls.
    auto cropSessionActive = [this]() {
        return m_canvas && m_canvas->currentTool() == CanvasView::Tool::Crop
            && m_canvas->isCropActive();
    };
    shortcuts->registerCallback(QStringLiteral("tool.crop.cycle_guides"), [this, cropSessionActive]() {
        if (m_toolBar && cropSessionActive()) m_toolBar->cycleCropGuide();
    });
    shortcuts->registerCallback(QStringLiteral("tool.crop.swap_aspect_orientation"), [this, cropSessionActive]() {
        if (m_toolBar && cropSessionActive()) m_toolBar->swapCropAspect();
    });

    {
        auto* th0 = ThemeManager::instance()->current();
        qApp->setStyleSheet(th0->globalStyleSheet());
    }
    connect(ThemeManager::instance(), &ThemeManager::themeChanged, this, [this, setupTabBg]() {
        auto* th = ThemeManager::instance()->current();
        qApp->setStyleSheet(th->globalStyleSheet());
        setupTabBg(m_tabWidget, th->colorPanelBackground);
        applyBottomPanelTheme();
        applyViewportStatusBarTheme();
    });

    // Home is the initial page, but currentChanged was connected only after
    // that page was inserted. Apply its temporary dock state once construction
    // has finished and every dock has been registered with QMainWindow.
    setHomeDockMode(true);
}

QList<QDockWidget*> MainWindow::panelDocks() const
{
    return { m_histogramDock, m_propsDock, m_helpersDock, m_colorDock, m_swatchesDock,
             m_historyDock, m_layersDock,
             m_customShapesPanelDock };
}

bool MainWindow::isDockTabbedInMainWindow(QDockWidget* dock) const
{
    // A hidden dock has no tab, and a floating one owns its window: both need
    // their title bar (it is the only handle Qt gives a floating panel here).
    if (!dock || dock->isHidden() || dock->isFloating())
        return false;

    // Docks grouped inside a floating QDockWidgetGroupWindow are reparented
    // onto that container and are no longer part of the main window's dock
    // area layout, so tabifiedDockWidgets() knows nothing about them. They keep
    // the title bar too: the group window is frameless on X11/Wayland, so
    // without it the whole group would become unmovable and unclosable.
    if (dock->parentWidget() != this)
        return false;

    // Qt lists tab mates that are currently closed as well; only a visible one
    // actually puts a second tab on screen.
    const QList<QDockWidget*> tabMates = tabifiedDockWidgets(dock);
    for (QDockWidget* mate : tabMates) {
        if (mate && !mate->isHidden())
            return true;
    }
    return false;
}

void MainWindow::updateDockTitleBar(QDockWidget* dock)
{
    if (!dock)
        return;

    const bool collapse = isDockTabbedInMainWindow(dock);
    QWidget* current = dock->titleBarWidget();
    if (collapse == (current != nullptr))
        return; // already in the wanted state

    if (collapse) {
        // An empty, zero-height title bar widget removes the bar entirely; the
        // tab above stays the drag handle for the panel.
        auto* collapsed = new QWidget(dock);
        collapsed->setFixedHeight(0);
        dock->setTitleBarWidget(collapsed);
    } else {
        dock->setTitleBarWidget(nullptr); // back to Qt's title bar, with title
        current->deleteLater();           // setTitleBarWidget() only detaches it
    }
}

void MainWindow::refreshDockTitleBars()
{
    for (QDockWidget* dock : panelDocks())
        updateDockTitleBar(dock);

    // This runs after every grouping change, which is exactly when Qt has
    // created or destroyed the tab bars the workspace autosave listens to.
    if (m_workspace)
        m_workspace->watchDockTabBars();
}

void MainWindow::scheduleRestoredDockChromeRefresh()
{
    // restoreState() recreates Qt's private dock tab bars/group windows,
    // but those new widgets do not reliably inherit the already-applied
    // application stylesheet. Re-polish them after the layout settles so
    // the native light frame/base never leaks around the restored column.
    QTimer::singleShot(0, this, [this]() {
        // restoreState() rebuilds the tab groups, so which docks deserve a
        // title bar changes with it.
        refreshDockTitleBars();

        for (QTabBar* tabBar : findChildren<QTabBar*>()) {
            tabBar->setDrawBase(false);
            tabBar->style()->unpolish(tabBar);
            tabBar->style()->polish(tabBar);
            tabBar->update();
        }
        for (QWidget* widget : findChildren<QWidget*>()) {
            if (qstrcmp(widget->metaObject()->className(),
                        "QDockWidgetGroupWindow") != 0)
                continue;
            widget->setAttribute(Qt::WA_StyledBackground, true);
            widget->style()->unpolish(widget);
            widget->style()->polish(widget);
            widget->update();
        }
    });
}

void MainWindow::scheduleDockTitleBarRefresh()
{
    if (m_dockTitleBarRefreshScheduled)
        return;
    m_dockTitleBarRefreshScheduled = true;

    // Swapping a title bar widget re-runs the dock layout, so stay out of Qt's
    // way while a drag is still in flight (mouse button held) and retry after.
    const int delayMs = (QApplication::mouseButtons() != Qt::NoButton) ? 100 : 0;
    QTimer::singleShot(delayMs, this, [this]() {
        m_dockTitleBarRefreshScheduled = false;
        if (QApplication::mouseButtons() != Qt::NoButton) {
            scheduleDockTitleBarRefresh();
            return;
        }
        refreshDockTitleBars();
    });
}

void MainWindow::watchDockTitleBar(QDockWidget* dock)
{
    if (!dock)
        return;

    // Every one of these means the tab grouping may have changed — and not only
    // for this dock: when a tab is dragged out of a group, the docks left behind
    // emit nothing at all, so each signal refreshes the whole set.
    connect(dock, &QDockWidget::dockLocationChanged, this,
            [this](Qt::DockWidgetArea) { scheduleDockTitleBarRefresh(); });
    connect(dock, &QDockWidget::topLevelChanged, this,
            [this](bool) { scheduleDockTitleBarRefresh(); });
    connect(dock, &QDockWidget::visibilityChanged, this,
            [this](bool) { scheduleDockTitleBarRefresh(); });
}

void MainWindow::updateCamViewButton()
{
    if (!m_statusCamViewBtn)
        return;
    const bool cam = m_doc && m_doc->displayMode == CanvasDisplayMode::Cam;
    m_statusCamViewBtn->setEnabled(m_doc != nullptr);
    QSignalBlocker block(m_statusCamViewBtn);
    m_statusCamViewBtn->setChecked(cam);
    m_statusCamViewBtn->setToolTip(cam ? tr("Switch to Original View")
                                       : tr("Switch to CAM View"));
}

void MainWindow::setBottomPanel(BottomPanelType panel)
{
    if (!m_bottomPanelHost || !m_workspaceSplitter || !m_bottomPanelBar)
        return;

    QWidget* target = nullptr;
    if (panel == BottomPanelType::OperationFlow) {
        if (m_activeTabIndex >= 0
            && m_activeTabIndex < static_cast<int>(m_tabs.size())) {
            target = m_tabs[m_activeTabIndex].operationFlowPanel;
        }
        if (!target)
            panel = BottomPanelType::None;
    } else if (panel == BottomPanelType::Machine) {
        target = m_machineBottomPanel;
    } else if (panel == BottomPanelType::Console) {
        target = m_consoleBottomPanel;
    }

    if (panel == BottomPanelType::None) {
        if (m_bottomPanelHost->isVisible()) {
            const QList<int> sizes = m_workspaceSplitter->sizes();
            if (sizes.size() > 1 && sizes[1] > 0) {
                m_bottomPanelHeight = sizes[1];
                QSettings().setValue(QStringLiteral("Workspace/bottomPanelHeight"),
                                     m_bottomPanelHeight);
            }
            m_bottomPanelHost->hide();
        }
        m_activeBottomPanel = BottomPanelType::None;
        m_bottomPanelBar->setActivePanel(BottomPanelType::None);
        return;
    }

    m_bottomPanelHost->setCurrentWidget(target);
    if (!m_bottomPanelHost->isVisible()) {
        m_bottomPanelHost->show();
        const QList<int> currentSizes = m_workspaceSplitter->sizes();
        int totalHeight = 0;
        for (int size : currentSizes)
            totalHeight += size;
        if (totalHeight <= 1)
            totalHeight = 650 + m_bottomPanelHeight;
        const int panelHeight = std::clamp(m_bottomPanelHeight, 1, totalHeight);
        m_workspaceSplitter->setSizes({std::max(0, totalHeight - panelHeight), panelHeight});
    }
    m_activeBottomPanel = panel;
    m_bottomPanelBar->setActivePanel(panel);
}

void MainWindow::syncBottomPanelForActiveTab()
{
    if (!m_bottomPanelBar)
        return;

    if (m_activeTabIndex < 0
        || m_activeTabIndex >= static_cast<int>(m_tabs.size())) {
        m_bottomPanelBar->setOperationCount(0);
        if (m_activeBottomPanel == BottomPanelType::OperationFlow)
            setBottomPanel(BottomPanelType::None);
        return;
    }

    const DocumentTab& tab = m_tabs[m_activeTabIndex];
    m_bottomPanelBar->setOperationCount(
        tab.document ? static_cast<int>(tab.document->operations.size()) : 0);
    if (m_activeBottomPanel == BottomPanelType::OperationFlow)
        setBottomPanel(BottomPanelType::OperationFlow);
}

void MainWindow::applyBottomPanelTheme()
{
    if (!m_bottomPanelHost)
        return;

    const Theme* theme = ThemeManager::instance()->current();
    m_bottomPanelHost->setStyleSheet(QStringLiteral(
        "QStackedWidget#BottomPanelHost,"
        " QWidget#MachineBottomPanel, QWidget#ConsoleBottomPanel {"
        " background: %1; border: none;"
        "}"
    ).arg(theme->colorPanelBackground.name()));
}

void MainWindow::updateOperationFlowHeaderActions()
{
    if (!m_machineController)
        return;

    const JobLifecycleState state = m_machineController->lifecycleState();
    const bool jobInFlight = state == JobLifecycleState::Running
        || state == JobLifecycleState::Paused
        || state == JobLifecycleState::Queued
        || state == JobLifecycleState::Planning
        || state == JobLifecycleState::Compiling;
    // Frame re-plans from the live document on every click
    // (MachineController::frame), so a connected machine that is not mid-run
    // is the whole requirement. It used to also demand a Validated
    // lifecycle, which nothing in this panel reaches: editing an operation or
    // the artwork calls invalidatePlan(), so the button spent the entire
    // workflow greyed out.
    const bool frameEnabled = m_machineController->connectionState() == ConnectionState::Ready
        && !jobInFlight;
    const bool burnEnabled = !jobInFlight;

    for (DocumentTab& tab : m_tabs) {
        if (tab.operationFlowPanel)
            tab.operationFlowPanel->setActionAvailability(frameEnabled, burnEnabled);
    }
}

void MainWindow::updateConsolePanelState()
{
    if (!m_consoleBottomPanel || !m_machineController)
        return;

    const JobLifecycleState state = m_machineController->lifecycleState();
    const bool jobInFlight = state == JobLifecycleState::Running
        || state == JobLifecycleState::Paused
        || state == JobLifecycleState::Queued
        || state == JobLifecycleState::Planning
        || state == JobLifecycleState::Compiling;
    m_consoleBottomPanel->setMachineInfo(
        m_machineController->profile(), m_machineController->firmwareInfo(),
        m_machineController->connectionState());
    m_consoleBottomPanel->setCommandEnabled(
        m_machineController->connectionState() == ConnectionState::Ready && !jobInFlight);
}

void MainWindow::syncMachineBottomPanel()
{
    if (!m_machineBottomPanel || !m_machineController)
        return;

    m_machineBottomPanel->setProfiles(MachineStore::instance().profiles(),
                                      m_machineController->profile().id);
    m_machineBottomPanel->setConnectionState(m_machineController->connectionState());
    m_machineBottomPanel->setFirmwareInfo(m_machineController->firmwareInfo());
    m_machineBottomPanel->setCapabilities(m_machineController->capabilities());
    m_machineBottomPanel->setMachineStatus(m_machineController->lastStatus());
    m_machineBottomPanel->setLifecycleState(m_machineController->lifecycleState());
    const MachineProfile& profile = m_machineController->profile();
    m_machineBottomPanel->setPlacement(profile.user.startFrom, profile.user.jobOrigin);
    m_machineBottomPanel->setUserOrigin(m_machineController->userOrigin(),
                                        m_machineController->userOriginStale());
    m_machineBottomPanel->setWorkOffset(m_machineController->controllerWorkOffset());
}

void MainWindow::applyJobPlacement(StartFrom startFrom, cam::JobOrigin jobOrigin)
{
    const MachineProfile& current = m_machineController->profile();
    if (current.user.startFrom == startFrom && current.user.jobOrigin == jobOrigin) return;

    m_machineController->setPlacement(startFrom, jobOrigin);
    // Persisted like every other UserMachineConfig choice. The virtual
    // machine is supplied by the application rather than stored, so its
    // placement lasts as long as it stays selected -- MachineStore declines
    // the update, as it does for every edit to that profile.
    if (const MachineProfile* stored = MachineStore::instance().profileById(current.id)) {
        MachineProfile updated = *stored;
        updated.user.startFrom = startFrom;
        updated.user.jobOrigin = jobOrigin;
        MachineStore::instance().updateProfile(updated);
    }
    syncMachineBottomPanel();
    if (m_previewController) {
        m_previewController->invalidate(
            tr("The job placement changed — reopen Preview to rebuild it"));
    }
}

void MainWindow::submitActiveJob()
{
    if (!m_doc || !m_machineController)
        return;
    if (!ensureActiveMachineCalibrated(tr("Burn"), /*continueAfterWizard=*/false))
        return;

    switch (m_machineController->lifecycleState()) {
        case JobLifecycleState::Planning:
        case JobLifecycleState::Compiling:
        case JobLifecycleState::Queued:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
            return;
        default:
            break;
    }

    // STAGE 1 ONLY, and asked here rather than taken off the last plan:
    // whether an assigned object sits outside the work area is a question the
    // operator has to answer BEFORE the job is planned, and planning is
    // asynchronous now -- lastToolpath() is the PREVIOUS plan until the
    // controller's worker comes back. The resolved snapshot is then moved
    // directly into submit() so stage 1 does not run a second time.
    cam::JobSnapshot snapshot =
        cam::resolveJobSnapshot(*m_doc, 50, cam::documentWorkAreaUm(*m_doc));
    if (!snapshot.outOfWorkAreaObjects.empty()) {
        const std::size_t excludedCount = snapshot.outOfWorkAreaObjects.size();
        bool hasInsideObjects = false;
        for (const cam::JobOperationSnapshot& op : snapshot.operations) {
            if (!op.objects.empty()) {
                hasInsideObjects = true;
                break;
            }
        }
        if (!hasInsideObjects) {
            AppMessageDialog::warning(
                this, tr("Objects outside the work area"),
                excludedCount == 1
                    ? tr("1 object with assigned operations is outside the work area and will not "
                         "be calculated.\n\nOnly objects inside the work area are calculated. "
                         "Move it inside the work area and try again.")
                    : tr("%1 objects with assigned operations are outside the work area and will "
                         "not be calculated.\n\nOnly objects inside the work area are calculated. "
                         "Move them inside the work area and try again.")
                          .arg(excludedCount));
            return;
        }
        const QString body = excludedCount == 1
            ? tr("1 object with assigned operations is outside the work area and will not be "
                 "calculated.\n\nOnly objects inside the work area will be calculated and burned.")
            : tr("%1 objects with assigned operations are outside the work area and will not be "
                 "calculated.\n\nOnly objects inside the work area will be calculated and burned.")
                  .arg(excludedCount);
        const int answer = AppMessageDialog::choice(
            this, tr("Objects outside the work area"), body, AppMessageDialog::Icon::Warning,
            {{tr("Cancel"), QMessageBox::RejectRole},
             {tr("Start Job"), QMessageBox::AcceptRole}},
            /*defaultIndex=*/1);
        if (answer != 1)
            return;
    }

    m_machineController->submit(std::move(snapshot));
    // Opened now so the operator can watch the run from its first move, and
    // left to fill itself in: the plan does not exist yet, and
    // VirtualMachineWindow::onLifecycleState() installs it when the lifecycle
    // reaches Running -- which is the only moment it is the plan that is
    // actually being burned.
    if (machine::isVirtualMachine(m_machineController->profile().id))
        openVirtualMachineWindow();
}

void MainWindow::frameActiveJob()
{
    if (!m_doc)
        return;
    if (!ensureActiveMachineCalibrated(tr("Frame")))
        return;

    // At the Machine panel's Jog speed, same field the canvas's Go To
    // Position tool reads via moveTo() -- framing used to go out as a bare
    // G0, ignoring that field and tracing the outline at the controller's
    // own rapid instead of the speed the operator set.
    //
    // The return value is deliberately not read: it says the request was
    // accepted for preparation, and the outline only goes out once the
    // controller's worker has planned and validated the job. A refusal
    // arrives as deviceError, which the status bar already shows.
    m_machineController->frame(*m_doc, m_machineBottomPanel->jogSpeedMmPerMin());
}

void MainWindow::openBurnWorkspace()
{
    if (!m_doc)
        return;

    if (m_machineController->connectionState() == ConnectionState::Disconnected) {
        AppMessageDialog::warning(this, tr("Burn"),
            tr("Connect a machine before opening the Burn workspace."));
        return;
    }

    if (!ensureActiveMachineCalibrated(tr("Burn"), /*continueAfterWizard=*/true))
        return;

    // How the workspace gets the run it draws, when it asks for one -- which
    // is after the operator has confirmed Start and before anything is sent
    // (see BurnWorkspaceDialog). Calculating it is the application's job, not
    // a modal dialog's: the pipeline and its progress dialog live here.
    auto requestRun = [this](BurnWorkspaceDialog::RunReady ready) {
        // A machine that cannot report its own motion cannot be DRAWN from
        // what it reports; one that can needs no simulation at all. The test
        // is whether the FIRMWARE is free, not which machine is selected,
        // because it is busy in exactly one case: it IS the connected
        // machine. The two cases are complements, so neither has to name the
        // other -- and no connection is ever disturbed to calculate a run.
        if (!m_doc || SimulatorEngine::currentOwner() != SimulatorEngine::Owner::None) {
            ready(false, nullptr, nullptr, machine::JobPlacement{}, geometry::PointUm{});
            return;
        }

        if (!m_previewController)
            m_previewController = new PreviewController(m_machineController, this);

        m_previewController->buildRun(*m_doc, std::move(ready));
    };

    // Modal, like Edit Machine: one dialog, used once, dropped on close. The
    // job is not submitted until its own Start Job verb runs -- opening it
    // does nothing to the controller.
    auto* dialog = new BurnWorkspaceDialog(m_machineController, m_doc, documentMaterialUm(),
                                           m_machineBottomPanel->jogSpeedMmPerMin(),
                                           std::move(requestRun), this);
    dialog->exec();
    // The workspace is gone, so a run still being calculated for it has
    // nobody to deliver to -- and the job it was about to start must not
    // start now. Stood down HERE because this pipeline is the application's,
    // not the dialog's: cancel() answers the pending hand-off with
    // "cancelled", which is the one answer that means the operator said no.
    // Done while the dialog is still alive so that answer is delivered rather
    // than dropped.
    if (m_previewController)
        m_previewController->cancel();
    dialog->deleteLater();
}

void MainWindow::updateSnapStatusButtons()
{
    if (!m_statusSnapGridBtn || !m_statusSnapObjectsBtn)
        return;
    const RulerGuideSettings settings = RulerGuideSettings::load();
    auto sync = [](QPushButton* button, bool checked, const QString& tip) {
        QSignalBlocker blocker(button);
        button->setChecked(checked);
        button->setToolTip(tip);
    };
    sync(m_statusSnapGridBtn, settings.snap.enabled && settings.snap.snapToGrid,
         settings.snap.enabled && settings.snap.snapToGrid
             ? tr("Snap to Grid (on)") : tr("Snap to Grid (off)"));
    sync(m_statusSnapObjectsBtn, settings.snap.enabled && settings.snap.snapToObjects,
         settings.snap.enabled && settings.snap.snapToObjects
             ? tr("Snap to Objects (on)") : tr("Snap to Objects (off)"));
}

void MainWindow::applyViewportStatusBarTheme()
{
    if (!m_viewportStatusBar)
        return;

    auto* th = ThemeManager::instance()->current();
    m_viewportStatusBar->setStyleSheet(QStringLiteral(
        "QWidget#ViewportStatusBar {"
        " background: %1;"
        " border-top: %2px solid %3;"
        "}"
        "QWidget#ViewportStatusBar QLabel {"
        " color: %4;"
        "}"
    ).arg(th->colorSurface.name())
     .arg(th->borderThinWidth)
     .arg(th->colorBorder.name())
     .arg(th->colorTextPrimary.name()));

    if (auto* barLayout = m_viewportStatusBar->layout()) {
        barLayout->setContentsMargins(
            th->spaceMD, th->spaceXS,
            th->spaceMD, th->spaceXS);
        barLayout->setSpacing(th->spaceLG);
    }
}

// Pushes the selected machine's bed into the canvas overlay. Every number
// here is ASKED FOR, not derived locally: machineOriginMarker() for the
// marker and MachineView::usableWorkArea() for the keep-out, both sitting
// next to the transform GrblCompiler/GrblSession use. That is the whole
// point -- the marker the operator aims by has to be the inverse of the
// coordinates the job commands, and a second copy of that arithmetic in a
// 6k-line UI file is exactly how the two drift apart.
void MainWindow::syncCanvasWorkArea()
{
    if (!m_canvas) return;
    MachineWorkAreaOverlay overlay;
    const MachineProfile& profile = m_machineController->profile();
    if (profile.id != kInvalidMachineId && profile.hardware.bed.widthUm > 0
        && profile.hardware.bed.heightUm > 0) {
        const MachineOriginMarker marker = machineOriginMarker(profile.hardware, profile.user);

        overlay.visible = true;
        overlay.bedWidthUm = profile.hardware.bed.widthUm;
        overlay.bedHeightUm = profile.hardware.bed.heightUm;
        overlay.usableUm = makeMachineView(profile.hardware, profile.user).usableWorkArea();
        overlay.homeUm = marker.home;
        overlay.xAxisTipUm = marker.xAxisTip;
        overlay.yAxisTipUm = marker.yAxisTip;
        if (const auto origin = m_machineController->userOrigin()) {
            overlay.hasUserOrigin = true;
            overlay.userOriginUm = *origin;
        }
    }
    m_canvas->setWorkArea(overlay);
    // The usable rect the tool labels its refusals with is the one that just
    // went into the overlay, so it is pushed on the same occasions.
    syncCanvasGoToPosition();
}

// ── Go To Position ──────────────────────────────────────────────────────────
//
// Go To Position tool (as is standard in popular laser software), answered where the machine actually
// lives. The canvas can name the point the operator clicked (it IS the work
// space) but knows nothing about MachineStore or the controller, so every
// judgement about whether that point may be driven to is made here, once, and
// the canvas is handed the sentences to show rather than the rules.
//
// Refusing versus warning follows JobValidator's own split, deliberately: not
// connected, mid-job, alarmed and off the bed are facts that make the move
// impossible or wrong, while a homing-capable machine that has not homed is a
// move whose FRAME is doubtful -- checkHoming() warns rather than blocks
// there, and one manual rapid is not a stricter case than a whole job.

QString MainWindow::goToPositionRefusal() const
{
    const MachineProfile& profile = m_machineController->profile();
    if (profile.id == kInvalidMachineId || profile.hardware.bed.widthUm <= 0
        || profile.hardware.bed.heightUm <= 0) {
        return tr("No machine selected");
    }
    if (m_machineController->connectionState() != ConnectionState::Ready)
        return tr("Not connected to the machine");
    if (m_machineController->lastStatus().major == MachineStatus::Major::Alarm) {
        // GRBL answers error:9 to every line while latched, so the rapid
        // would be rejected rather than performed (JobValidator::checkAlarm).
        return tr("Controller is in an alarm state — unlock or home it first");
    }
    // The rule that disables the jog pad, for the reason given in
    // MachinePanel::updateButtons(): a line written outside the job's
    // character-counting window overflows grbl's RX buffer and corrupts the
    // job that owns the channel. GrblSession refuses it regardless; this
    // exists so the operator is told why instead of watching nothing happen.
    switch (m_machineController->lifecycleState()) {
        case JobLifecycleState::Planning:
        case JobLifecycleState::Compiling:
        case JobLifecycleState::Running:
        case JobLifecycleState::Paused:
        case JobLifecycleState::Queued:
            return tr("A job owns the machine right now");
        default:
            break;
    }
    return QString();
}

QString MainWindow::goToPositionCaution() const
{
    if (m_machineController->capabilities().physicalHoming
        && !m_machineController->homed()) {
        return tr("Not homed since connecting — the machine's zero may not be "
                  "where the canvas thinks it is");
    }
    return QString();
}

void MainWindow::syncCanvasGoToPosition()
{
    if (!m_canvas) return;
    m_canvas->setGoToPositionStatus(goToPositionRefusal(), goToPositionCaution());
}

void MainWindow::onGoToPositionRequested(CanvasView* canvas, geometry::PointUm workUm)
{
    const QString refusal = goToPositionRefusal();
    if (!refusal.isEmpty()) {
        showViewportStatusMessage(refusal, 5000);
        return;
    }
    if (!ensureActiveMachineCalibrated(tr("Go to Position")))
        return;

    // Judged against the area a JOB is judged against (same
    // MachineView::usableWorkArea(), same rect the canvas drew), not the bed:
    // the machine's margin is a keep-out for a rapid as much as for a cut,
    // and past the soft limits grbl answers with an alarm instead of moving.
    const MachineProfile& profile = m_machineController->profile();
    const geometry::RectUm usable =
        makeMachineView(profile.hardware, profile.user).usableWorkArea();
    if (!usable.isEmpty() && !usable.contains(workUm)) {
        showViewportStatusMessage(
            tr("That point is outside %1's work area").arg(profile.name), 5000);
        return;
    }

    const QString target = tr("X %1 mm, Y %2 mm")
        .arg(units::umToMm(workUm.x), 0, 'f', 2)
        .arg(units::umToMm(workUm.y), 0, 'f', 2);

    // The marker is drawn only if the move actually went out. Everything
    // above is the APPLICATION's judgement; the interlock downstream
    // (CommandGuard, through GrblSession::sendGuardedBatch) judges the bytes
    // in the device frame with the controller's own work offset applied, so a
    // point this window thought was on the bed can still be refused -- and a
    // marker drawn for it would claim the head went somewhere it never did.
    // That refusal now arrives one event-loop pass AFTER this returns (the
    // session runs on the device thread), so the marker is CLEARED by the
    // safetyEvent handler instead of being withheld here. What `false` still
    // means is "the application would not send it" -- no machine, not ready,
    // a job holding the channel.
    // At the Jog speed the operator set in the Machine panel, as is done
    // in industry-standard laser software where the tool travels at jog speed -- not the
    // controller's rapid. One field, read here rather than copied: a second
    // speed control for this tool would be one more thing to keep in step.
    if (!m_machineController->moveTo(workUm, m_machineBottomPanel->jogSpeedMmPerMin())) {
        // Into the console, not the status bar: a safety refusal has already
        // put the actual reason there (the safetyEvent handler), and this
        // generic line must not overwrite it. Same split as the console
        // panel's own send failure.
        m_consoleBottomPanel->appendMessage(
            DeviceConsoleMessageKind::Error,
            tr("The laser head was not sent to %1: the controller is unavailable or busy, "
               "or the safety layer refused it").arg(target));
        return;
    }

    if (canvas)
        canvas->noteGoToPositionSent(workUm);

    const QString caution = goToPositionCaution();
    showViewportStatusMessage(caution.isEmpty()
        ? tr("Sending the laser head to %1").arg(target)
        : tr("Sending the laser head to %1 — %2").arg(target, caution), 4000);
}

void MainWindow::goToSavedPosition()
{
    // The Preset Manager in selection mode, restricted to Positions
    // (PresetPicker::pickPosition): the operator browses the same library
    // they maintain, and only the chosen preset's id comes back -- never a
    // copy of its coordinates, per the preset design.
    const PositionId id = PresetPicker::pickPosition(
        this, m_machineController->profile().id, m_machineController);
    if (id == kInvalidPositionId) return;
    const MachinePosition* position = PresetStore::instance().positionById(id);
    if (!position) return;

    // Through the canvas tool's own path rather than MachineController::moveTo()
    // directly, because a saved position is no safer than a clicked one: it
    // was captured on a bed that may since have been reconfigured, and it can
    // be aimed at a machine that is disconnected, alarmed or mid-job. One
    // judgement, one jog speed, one sentence to the operator for both ways in.
    //
    // No canvas is passed: the marker means "the head was sent WHERE YOU
    // CLICKED", which a button press does not claim.
    onGoToPositionRequested(nullptr, position->point);
}

void MainWindow::applyMachineProfile(MachineId id)
{
    const MachineProfile* profile = MachineStore::instance().profileById(id);
    if (!profile) return;

    // Picking a machine resizes the open document's canvas to match its bed,
    // anchored TopLeft: the work-area overlay (syncCanvasWorkArea()) always
    // draws the bed rectangle starting at document (0, 0), so keeping that
    // corner fixed is what keeps the overlay and the canvas frame agreeing
    // about where the work area actually is. Existing artwork is never moved
    // or resampled by this -- resizeCanvas() only changes which part of the
    // document the canvas frames, the same as the Canvas Size command.
    const MachineProfile previous = m_machineController->profile();
    const bool hadPrevious = previous.id != kInvalidMachineId && previous.id != id;
    const bool bedDiffers = previous.hardware.bed.widthUm != profile->hardware.bed.widthUm
        || previous.hardware.bed.heightUm != profile->hardware.bed.heightUm;

    m_machineController->setProfile(*profile);
    if (m_previewController) {
        m_previewController->invalidate(
            tr("The selected machine changed — reopen Preview to rebuild it"));
    }
    // Selecting a machine is what triggers the runtime preset calculation
    // (feat-preset-calc.md §3): every material in the library gets a Cut and
    // an Engrave estimated from THIS machine's laser, held in memory for the
    // Preset Manager to read. Here rather than inside MachineController
    // because machine_lib sits below presets/ -- and deliberately not
    // dependent on the document's selected material, since all materials
    // must have results whatever the canvas is showing.
    RuntimePresetService::instance().machineActivated(id);
    // The firmware is provisioned from the profile when its session opens, so
    // the engine has to know which machine it is standing in for by then.
    if (machine::isVirtualMachine(id))
        SimulatorEngine::instance().setMachineProfile(*profile);
    if (m_machinePanel) {
        m_machinePanel->setProfiles(MachineStore::instance().profiles(), id);
        m_machinePanel->setConnectionState(m_machineController->connectionState());
        m_machinePanel->setCapabilities(m_machineController->capabilities());
    }
    syncMachineBottomPanel();
    updateConsolePanelState();

    if (m_ctrl && m_doc && hadPrevious && bedDiffers
        && profile->hardware.bed.widthUm > 0 && profile->hardware.bed.heightUm > 0) {
        const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;
        const QSize oldSize = m_doc->size;
        const bool hadContent = !m_doc->roots.empty();

        CanvasResizeOptions options;
        options.targetSize = QSize(
            std::max(1, qRound(units::umToPx(profile->hardware.bed.widthUm, dpi))),
            std::max(1, qRound(units::umToPx(profile->hardware.bed.heightUm, dpi))));
        options.anchor = CanvasAnchor::TopLeft;
        m_ctrl->resizeCanvas(options);

        // A precise "is anything actually outside the new frame" scan would
        // have to walk the layer tree the way the compositor does; shrinking
        // with existing content is already the one case worth flagging, so
        // that is the heuristic -- growing can never hide anything, and an
        // empty document has nothing to lose.
        if (hadContent && (options.targetSize.width() < oldSize.width()
                            || options.targetSize.height() < oldSize.height())) {
            showViewportStatusMessage(
                tr("Canvas resized to \"%1\"'s work area. Some artwork may now sit outside it.")
                    .arg(profile->name),
                9000);
        }
    }

    syncCanvasWorkArea();
}

QRectF MainWindow::documentMaterialUm() const
{
    if (!m_doc || m_doc->physicalSizeMm.isEmpty())
        return {};

    return QRectF(0.0, 0.0,
                  static_cast<double>(units::mmToUm(m_doc->physicalSizeMm.width())),
                  static_cast<double>(units::mmToUm(m_doc->physicalSizeMm.height())));
}

void MainWindow::openPreviewWindow()
{
    if (!m_doc) return;

    if (!m_previewController)
        m_previewController = new PreviewController(m_machineController, this);

    m_previewController->open(*m_doc, documentMaterialUm());
}

void MainWindow::openVirtualMachineWindow()
{
    if (!m_virtualMachineWindow) {
        m_virtualMachineWindow = new VirtualMachineWindow(m_machineController, this);
        m_virtualMachineWindow->setMachine(machine::virtualMachineProfile());
    }
    // Deliberately neither connects the machine nor changes which one is
    // selected: the window is an observer, and a disconnected machine is a
    // state worth looking at.
    if (machine::isVirtualMachine(m_machineController->profile().id))
        m_virtualMachineWindow->setPlannedPath(m_machineController->lastToolpath());
    m_virtualMachineWindow->setMaterial(documentMaterialUm());
    m_virtualMachineWindow->show();
    m_virtualMachineWindow->raise();
}

void MainWindow::openLiveMonitorWindow()
{
    if (machine::isVirtualMachine(m_machineController->profile().id)) {
        openVirtualMachineWindow();
        return;
    }

    if (!m_liveMonitorWindow)
        m_liveMonitorWindow = new LiveMonitorWindow(m_machineController, this);
    m_liveMonitorWindow->setMachine(m_machineController->profile());
    m_liveMonitorWindow->setPlannedPath(m_machineController->lastToolpath());
    m_liveMonitorWindow->setMaterial(documentMaterialUm());
    m_liveMonitorWindow->show();
    m_liveMonitorWindow->raise();
}

void MainWindow::openManageMachinesDialog()
{
    auto* screen = new ManageMachinesScreen(m_machineController);
    screen->setActiveMachine(m_machineController->profile().id, m_machineController->connectionState());

    // connectToMachine()/disconnectFromMachine() below only report the state
    // they mirror SYNCHRONOUSLY (Validating, then Disconnected) -- the real
    // outcome (Connected -> Ready, or a failure back to Disconnected) arrives
    // later as its own connectionStateChanged, same as MachinePanel's own
    // badge. `screen` as the context, not `this`, so the connection is
    // dropped the moment the screen is (dialog->deleteLater() below).
    connect(m_machineController, &MachineController::connectionStateChanged, screen,
            [this, screen](ConnectionState state) {
        screen->setActiveMachine(m_machineController->profile().id, state);
    });

    connect(screen, &ManageMachinesScreen::machineSelected, this, [this, screen](MachineId id) {
        applyMachineProfile(id);
        screen->setActiveMachine(m_machineController->profile().id, m_machineController->connectionState());
    });
    connect(screen, &ManageMachinesScreen::machineUpdated, this, [this, screen](MachineId id) {
        if (m_machineController->profile().id == id) {
            // Re-applying the ACTIVE profile is not optional: GrblSession
            // holds its own copy, so a session built before the edit would
            // keep jogging, framing and reporting positions through the OLD
            // origin while the canvas marker already showed the new one --
            // the exact divergence the marker exists to rule out. setProfile()
            // rebuilds the session, which costs the connection and the
            // planned job, so say so instead of letting the panel quietly
            // fall back to Disconnected.
            const bool droppedConnection =
                m_machineController->connectionState() != ConnectionState::Disconnected;
            applyMachineProfile(id);
            if (droppedConnection) {
                AppMessageDialog::information(this, tr("Machine Reconfigured"),
                    tr("\"%1\" was disconnected so its new work area and origin could be "
                       "applied. Reconnect when you are ready; any planned job has to be "
                       "planned again.").arg(m_machineController->profile().name));
            } else {
                showViewportStatusMessage(
                    tr("Applied the new settings for \"%1\"")
                        .arg(m_machineController->profile().name), 4000);
            }
        } else {
            if (m_machinePanel) {
                m_machinePanel->setProfiles(MachineStore::instance().profiles(),
                                            m_machineController->profile().id);
            }
            syncMachineBottomPanel();
        }
        screen->setActiveMachine(m_machineController->profile().id,
                                 m_machineController->connectionState());
    });
    connect(screen, &ManageMachinesScreen::connectRequested, this, [this, screen]() {
        m_machineController->connectToMachine();
        if (m_machinePanel)
            m_machinePanel->setConnectionState(m_machineController->connectionState());
        syncMachineBottomPanel();
        screen->setActiveMachine(m_machineController->profile().id, m_machineController->connectionState());
    });
    connect(screen, &ManageMachinesScreen::disconnectRequested, this, [this, screen]() {
        m_machineController->disconnectFromMachine();
        if (m_machinePanel)
            m_machinePanel->setConnectionState(m_machineController->connectionState());
        syncMachineBottomPanel();
        screen->setActiveMachine(m_machineController->profile().id, m_machineController->connectionState());
    });

    auto* dialog = new RmlUiDialog(screen, this);
    dialog->exec();
    dialog->deleteLater();

    // The dialog may have added/edited/removed profiles -- MachinePanel's
    // combo needs the current list regardless of whether the active
    // machine itself changed.
    if (m_machinePanel)
        m_machinePanel->setProfiles(MachineStore::instance().profiles(), m_machineController->profile().id);
    syncMachineBottomPanel();
    // Also re-derive the canvas work-area overlay after additions/removals.
    // Edits to the active profile already take the machineUpdated path above,
    // which refreshes the controller and marker immediately after Save.
    syncCanvasWorkArea();
}

void MainWindow::openMachineCalibrationDialog()
{
    if (!m_machineController) return;
    const MachineProfile active = m_machineController->profile();
    if (active.id == kInvalidMachineId) {
        AppMessageDialog::information(this, tr("Machine Calibration"),
            tr("Select or add a machine first in Manage Machines."));
        return;
    }

    auto* screen = new MachineCalibrationScreen(active, m_machineController);
    connect(screen, &MachineCalibrationScreen::requestSetActive, this, [this](MachineId id) {
        applyMachineProfile(id);
    });
    connect(screen, &MachineCalibrationScreen::requestConnect, this, [this]() {
        m_machineController->connectToMachine();
        if (m_machinePanel)
            m_machinePanel->setConnectionState(m_machineController->connectionState());
        syncMachineBottomPanel();
    });
    connect(screen, &MachineCalibrationScreen::machineCalibrated, this,
            [this](MachineId id, bool orientationChanged) {
        if (m_machineController->profile().id == id && orientationChanged) {
            const bool droppedConnection =
                m_machineController->connectionState() != ConnectionState::Disconnected;
            applyMachineProfile(id);
            if (droppedConnection) {
                AppMessageDialog::information(this, tr("Machine Calibrated"),
                    tr("\"%1\" was disconnected so its verified axis orientation and origin "
                       "could be applied. Reconnect when you are ready.")
                        .arg(m_machineController->profile().name));
            } else {
                showViewportStatusMessage(
                    tr("Saved calibration for \"%1\"").arg(m_machineController->profile().name), 4000);
            }
        } else {
            if (m_machinePanel) {
                m_machinePanel->setProfiles(MachineStore::instance().profiles(),
                                            m_machineController->profile().id);
            }
            syncMachineBottomPanel();
            syncCanvasWorkArea();
            showViewportStatusMessage(
                tr("Saved calibration for \"%1\"").arg(m_machineController->profile().name), 4000);
        }
    });

    auto* dialog = new RmlUiDialog(screen, this);
    dialog->exec();
    dialog->deleteLater();

    if (m_machinePanel)
        m_machinePanel->setProfiles(MachineStore::instance().profiles(), m_machineController->profile().id);
    syncMachineBottomPanel();
    syncCanvasWorkArea();
}

bool MainWindow::ensureActiveMachineCalibrated(const QString& actionName, bool continueAfterWizard)
{
    if (!m_machineController)
        return false;
    const MachineProfile active = m_machineController->profile();
    if (!machine::calibration::requiresCalibration(active))
        return true;
    if (m_uncalibratedSessionApproved.contains(active.id))
        return true;

    const QString text = tr(
        "\"%1\" has not been calibrated yet.\n\n"
        "Axis directions, home/zero position, and laser settings ($30\xE2\x80\x93$32) have not "
        "been verified. Do you want to run Machine Calibration first, or continue with %2 "
        "without calibrating?\n\n"
        "If you continue without calibrating, you will not be asked again during this session, "
        "but this reminder will return the next time you open Hazor Burn until calibration is "
        "completed.")
        .arg(active.name, actionName);

    const int picked = AppMessageDialog::choice(
        this, tr("Machine Not Calibrated"), text, AppMessageDialog::Icon::Warning,
        {
            {tr("Cancel"), QMessageBox::RejectRole},
            {tr("Continue Without Calibrating"), QMessageBox::ActionRole},
            {tr("Run Machine Calibration"), QMessageBox::AcceptRole},
        },
        /*defaultIndex=*/2);

    if (picked == 2) {
        openMachineCalibrationDialog();
        return continueAfterWizard
            && !machine::calibration::requiresCalibration(m_machineController->profile())
            && m_machineController->connectionState() != ConnectionState::Disconnected;
    }

    if (picked == 1) {
        m_uncalibratedSessionApproved.insert(active.id);
        showViewportStatusMessage(
            tr("Continuing with \"%1\" without calibration for this session").arg(active.name), 5000);
        return true;
    }

    return false;
}

void MainWindow::showSafetyDisclaimerIfNeeded()
{
    if (SafetyDisclaimerScreen::isAccepted())
        return;

    auto* screen = new SafetyDisclaimerScreen(/*reviewOnly=*/false);
    auto* dialog = new RmlUiDialog(screen, this);
    dialog->exec();
    const bool quit = screen->requestedQuit();
    dialog->deleteLater();

    if (quit)
        QApplication::quit();
}

void MainWindow::onSafetyDisclaimerDialog()
{
    auto* screen = new SafetyDisclaimerScreen(/*reviewOnly=*/true);
    auto* dialog = new RmlUiDialog(screen, this);
    dialog->exec();
    const bool openCal = screen->requestedCalibration();
    dialog->deleteLater();

    if (openCal)
        openMachineCalibrationDialog();
}

void MainWindow::openPresetManagerDialog()
{
    auto* screen = new presetui::PresetManagerScreen(presetui::PresetManagerMode::Manage,
        m_machineController->profile().id, kInvalidMaterialId, m_machineController);
    auto* dialog = new RmlUiDialog(screen, this);
    dialog->exec();
    dialog->deleteLater();
}

void MainWindow::showViewportStatusMessage(const QString& message, int timeoutMs,
                                           const QString& iconPath)
{
    if (!m_statusMessageLabel)
        return;

    m_statusMessageLabel->setText(message.isEmpty() ? tr("Ready") : message);
    if (m_statusIconLabel) {
        if (!iconPath.isEmpty()) {
            m_statusIconLabel->setPixmap(QPixmap(iconPath));
            m_statusIconLabel->setVisible(true);
        } else {
            m_statusIconLabel->clear();
            m_statusIconLabel->setVisible(false);
        }
    }
    if (m_statusMessageTimer) {
        m_statusMessageTimer->stop();
        if (timeoutMs > 0)
            m_statusMessageTimer->start(timeoutMs);
    }
}

MainWindow::DroppedImageAction MainWindow::askDroppedImageAction()
{
    const QList<AppMessageDialog::ButtonSpec> buttons = {
        { tr("Cancel"), QMessageBox::RejectRole },
        { tr("Insert into Canvas"), QMessageBox::ActionRole },
        { tr("Open Image"), QMessageBox::AcceptRole },
    };
    const int clicked = AppMessageDialog::choice(
        this, tr("Open Image"), tr("How do you want to use this image?"),
        AppMessageDialog::Icon::Question, buttons, /*defaultIndex=*/1);
    if (clicked == 1) return DroppedImageAction::InsertIntoCanvas;
    if (clicked == 2) return DroppedImageAction::OpenAsNewDocument;
    return DroppedImageAction::Cancel;
}

bool MainWindow::openDroppedImagesAsNewDocument(const QStringList& paths)
{
    if (paths.isEmpty()) return false;

    // A dropped .hburn opens through the same project path as File > Open —
    // there is no "insert into canvas" or flatten-on-import interpretation
    // for a whole project, so it is dispatched before anything else below.
    if (paths.front().endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive)) {
        if (!loadProjectAsNewTab(paths.front())) {
            AppMessageDialog::warning(this, tr("Open Project"), tr("Failed to open project."));
            return false;
        }
        return true;
    }

    // A vector file states its own physical size and must be sized/imported as
    // geometry (see isVectorDropPath()), never run through the raster open
    // pipeline below — Qt's QImageReader can decode an SVG too, via the
    // bundled SVG image-format plugin, but that would rasterize it.
    const bool frontIsVector = isVectorDropPath(paths.front());

    ImageLoadResult loaded;
    if (!frontIsVector)
        loaded = imageCodecRegistry().readImage(paths.front());

    std::optional<ColorManagedOpenResult> colorManaged;
    if (loaded.ok) {
        colorManaged = prepareImageForOpenWithDialogs(
            this,
            loaded.image,
            ColorManagementService::instance().defaultOpenContext(paths.front()));
        if (!colorManaged)
            return false;
    }
    const QImage probe = colorManaged
        ? convertDocumentImageToQImage(colorManaged->image)
        : QImage();
    const QSize s = frontIsVector
        ? vectorDocumentPixelSize(paths.front(), /*dpi=*/300.0)
        : (probe.isNull() ? QSize(1024, 768) : probe.size());

    const QString title = QFileInfo(paths.front()).fileName();
    auto& tab = createTab(title, s);
    tab.isDirty = false;
    tab.currentProjectPath.clear();
    if (m_doc) {
        m_doc->size = s;
        m_doc->selection.resize(s.width(), s.height());
        m_doc->selection.clear();
        m_doc->selection.setActive(false);
        if (colorManaged && colorManaged->finalDocumentProfile.isValid()) {
            m_doc->setColorProfile(colorManaged->finalDocumentProfile);
            m_doc->setProfileSource(colorManaged->finalDocumentProfile.source());
        }
    }

    // A dropped vector file lands on a brand-new, otherwise-empty document —
    // the same situation File > New hands off to initializeDocumentBackground()
    // — not an "opened image" whose own pixels already carry real
    // transparency, so the canvas backdrop (Document::backgroundColor, purely
    // the virtual Background Canvas Properties edits, never the artwork's own
    // alpha) defaults to the same opaque white every other new document gets
    // instead of staying unset and showing the checkerboard through the
    // drawing's transparent padding.
    if (frontIsVector && m_ctrl)
        m_ctrl->initializeDocumentBackground(Qt::white);

    // New, empty document: there is no prior pan/zoom state to place the drop
    // relative to, so every imported path lands centered (dropCanvasNdc = origin).
    if (!importDroppedPaths(paths, QPointF(0.0, 0.0))) {
        AppMessageDialog::warning(this, tr("Import Image"),
            tr("No supported image could be imported from the dropped files."));
    }

    refreshLayerPanel();
    refreshPropertiesPanel();
    updateLayerMenuState();
    updateStatusFromDocument();
    if (colorManaged && !colorManaged->warningMessage.isEmpty())
        showViewportStatusMessage(colorManaged->warningMessage, 7000);
    return true;
}

bool MainWindow::importDroppedPaths(const QStringList& paths, const QPointF& dropCanvasNdc)
{
    if (!m_ctrl || !m_doc || paths.isEmpty()) return false;

    // A vector interchange format (see isVectorDropPath()) goes through the
    // same importer as File > Import Vector rather than
    // ImageController::importExternalImages, which rasterizes every path via
    // the codec registry.
    QStringList vectorPaths, rasterPaths;
    for (const QString& path : paths) {
        if (isVectorDropPath(path))
            vectorPaths.push_back(path);
        else
            rasterPaths.push_back(path);
    }

    bool importedAny = false;
    if (!rasterPaths.isEmpty() && m_ctrl->importExternalImages(rasterPaths, dropCanvasNdc))
        importedAny = true;

    for (const QString& path : vectorPaths) {
        QString error;
        if (m_ctrl->importVectorDocument(path, &error)) {
            importedAny = true;
            // Per file, not once at the end: each import re-selects its own
            // nodes, so this is what keeps the question about the file it
            // names instead of about the whole drop.
            deleteDuplicatePaths(DuplicatePrompt::Always);
        } else if (!error.isEmpty()) {
            AppMessageDialog::warning(this, tr("Import Vector"), error);
        }
    }

    return importedAny;
}

MainWindow::DocumentTab& MainWindow::createTab(const QString& name, const QSize& size)
{
    auto doc = std::make_shared<Document>();
    doc->name = name;
    doc->size = size;
    doc->zoom = 1.0f;
    // A document built from pixels alone (an opened image) states no physical
    // size, so derive one from the grid and the
    // default resolution. createDocumentFromSettings overrides it right after
    // with the exact value the user typed when they typed one in mm/cm/in.
    doc->ensurePhysicalSize();

    // Every tab is backed by a container, even a brand-new untitled document
    // with no Smart Object in it: that way "save the container" is the only
    // save path there is, and adding the first Smart Object later needs no
    // migration (see DocumentContainer.hpp).
    auto container = std::make_shared<DocumentContainer>(doc);
    return createTabForDocument(name, container, container->rootId());
}

MainWindow::DocumentTab& MainWindow::createTabForDocument(
    const QString& name,
    const std::shared_ptr<DocumentContainer>& container,
    const SmartObjectDocId& docId)
{
    // A tab editing a Smart Object's contents gets the container's open EDIT
    // SESSION — the isolated working copy — and not the stored document: its
    // edits must stay out of the project until Ctrl+S commits them. Every other
    // tab (the root, a linked project's own tab) borrows the stored document
    // itself, so an edit there is an edit in the container.
    std::shared_ptr<Document> doc;
    if (container) {
        doc = container->editSession(docId);
        if (!doc)
            doc = container->document(docId);
    }
    Q_ASSERT(doc);

    auto ctrl = std::make_unique<ImageController>();
    auto* ctrlPtr = ctrl.get();

    auto* page = new QWidget(this);
    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(0);

    auto* canvasRow = new QWidget(page);
    auto* canvasRowLayout = new QHBoxLayout(canvasRow);
    canvasRowLayout->setContentsMargins(0, 0, 0, 0);
    canvasRowLayout->setSpacing(0);

    auto* canvas = new CanvasView(doc.get(), ctrlPtr, canvasRow);
    if (m_toolBar)
        canvas->setGradientDefinition(m_toolBar->gradientDefinition());
    auto* quickOperations = new QuickOperationsPanel(doc.get(), canvasRow);
    canvasRowLayout->addWidget(canvas, 1);
    canvasRowLayout->addWidget(quickOperations, 0);

    auto* lowerPanel = new OperationFlowPanel(m_bottomPanelHost);
    m_bottomPanelHost->addWidget(lowerPanel);
    pageLayout->addWidget(canvasRow);

    canvas->reloadRulerGuideSettings();
    ctrlPtr->setDocument(doc.get());
    // The controller needs the container to resolve a Smart Object's docId.
    // Shared, never owned: the registry is the only owner.
    ctrlPtr->setDocumentContainer(container, docId);

    // The bottom Operation Flow is a per-document view. It relays edits to the
    // tab's controller so every change still travels through an undoable CAM
    // command, then refreshes from Document::operations as the source of truth.
    lowerPanel->setSelectedMaterial(doc->materialId);
    lowerPanel->refresh(doc->operations, doc->camGeneration);
    connect(lowerPanel, &OperationFlowPanel::selectMaterialRequested,
            this, [this, ctrlPtr, docPtr = doc.get()]() {
        const MachineId machineId = m_machineController ? m_machineController->profile().id : kInvalidMachineId;
        const MaterialDialogResult result = MaterialDialog::pick(
            this, machineId, docPtr->materialId, docPtr->operations);
        if (result.accepted)
            ctrlPtr->setProjectMaterial(result.materialId, machineId, result.updateExistingOperations);
    });
    connect(lowerPanel, &OperationFlowPanel::createOperationRequested,
            this, [this, ctrlPtr](OperationProcess process, OperationMode mode) {
        const MachineId machineId = m_machineController ? m_machineController->profile().id : kInvalidMachineId;
        ctrlPtr->createOperation(process, mode, QString(), machineId);
    });
    connect(lowerPanel, &OperationFlowPanel::deleteOperationRequested,
            ctrlPtr, [ctrlPtr](OperationId id) {
        ctrlPtr->deleteOperation(id);
    });
    connect(lowerPanel, &OperationFlowPanel::moveOperationRequested,
            ctrlPtr, [ctrlPtr](int fromIndex, int toIndex) {
        ctrlPtr->reorderOperation(fromIndex, toIndex);
    });
    connect(lowerPanel, &OperationFlowPanel::assignSelectedObjectsRequested,
            ctrlPtr, [ctrlPtr, docPtr = doc.get()](OperationId id) {
        const std::vector<int> selected(docPtr->selectedFlatIndices.begin(),
                                        docPtr->selectedFlatIndices.end());
        ctrlPtr->assignObjectsToOperation(id, selected);
    });
    connect(lowerPanel, &OperationFlowPanel::enabledToggled,
            ctrlPtr, [ctrlPtr](OperationId id, bool enabled) {
        ctrlPtr->setOperationEnabled(id, enabled);
    });
    connect(lowerPanel, &OperationFlowPanel::paramsChanged,
            ctrlPtr, [ctrlPtr](OperationId id, const OperationParams& params) {
        ctrlPtr->setOperationParams(id, params);
    });
    connect(lowerPanel, &OperationFlowPanel::modeChanged,
            ctrlPtr, [ctrlPtr](OperationId id, OperationMode mode) {
        ctrlPtr->setOperationMode(id, mode);
    });
    connect(lowerPanel, &OperationFlowPanel::prepareImageRequested,
            this, &MainWindow::prepareOperationImage);
    connect(lowerPanel, &OperationFlowPanel::settingsRequested,
            this, [this, ctrlPtr, docPtr = doc.get()](OperationId id) {
        const auto it = std::find_if(docPtr->operations.begin(), docPtr->operations.end(),
            [id](const Operation& op) { return op.id == id; });
        if (it == docPtr->operations.end())
            return;
        const OperationSettingsResult res = OperationSettingsDialog::edit(this, *it);
        if (!res.accepted)
            return;
        if (res.mode != it->mode)
            ctrlPtr->setOperationMode(id, res.mode);
        ctrlPtr->setOperationParams(id, res.params);
    });
    connect(lowerPanel, &OperationFlowPanel::createOperationFromPresetRequested,
            this, [this, ctrlPtr, docPtr = doc.get()]() {
        const OperationPresetId presetId = PresetPicker::pickOperation(
            this, m_machineController->profile().id, docPtr->materialId, m_machineController);
        if (presetId != kInvalidOperationPresetId)
            ctrlPtr->createOperationFromPreset(presetId);
    });
    connect(lowerPanel, &OperationFlowPanel::applyFlowPresetRequested,
            this, [this, ctrlPtr]() {
        const FlowPresetId flowId = PresetPicker::pickFlow(this, m_machineController->profile().id);
        if (flowId != kInvalidFlowPresetId)
            ctrlPtr->applyOperationFlow(flowId);
    });
    connect(lowerPanel, &OperationFlowPanel::saveFlowAsPresetRequested,
            this, [this, ctrlPtr]() {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save as Flow Preset"),
            tr("Name:"), QLineEdit::Normal, QString(), &ok);
        if (ok && !name.trimmed().isEmpty())
            ctrlPtr->saveOperationChainAsFlowPreset(m_machineController->profile().id, name.trimmed());
    });
    connect(lowerPanel, &OperationFlowPanel::frameRequested,
            this, &MainWindow::frameActiveJob);
    connect(lowerPanel, &OperationFlowPanel::previewRequested,
            this, &MainWindow::openPreviewWindow);
    connect(lowerPanel, &OperationFlowPanel::burnRequested,
            this, &MainWindow::openBurnWorkspace);
    connect(lowerPanel, &OperationFlowPanel::closeRequested,
            this, [this]() { setBottomPanel(BottomPanelType::None); });
    const auto refreshOperationFlow = [this, lowerPanel, docPtr = doc.get()]() {
        lowerPanel->setSelectedMaterial(docPtr->materialId);
        lowerPanel->refresh(docPtr->operations, docPtr->camGeneration);
        if (m_doc == docPtr && m_bottomPanelBar)
            m_bottomPanelBar->setOperationCount(static_cast<int>(docPtr->operations.size()));
    };
    connect(ctrlPtr, &ImageController::operationsChanged,
            lowerPanel, refreshOperationFlow);
    // Undo/redo emits documentChanged rather than operationsChanged. The
    // generation guard makes this connection free for non-CAM document edits.
    connect(ctrlPtr, &ImageController::documentChanged,
            lowerPanel, refreshOperationFlow);

    // Quick Operations is a view over the same authoritative operation/object
    // relationship as the full panels. Checking uses the existing assignment
    // entry point; unchecking is its command-backed inverse. The current
    // selection is captured at click time so a tab/selection change can never
    // apply stale flat indices.
    connect(quickOperations, &QuickOperationsPanel::assignmentToggled,
            ctrlPtr, [ctrlPtr, docPtr = doc.get()](OperationId id, bool assigned) {
        if (docPtr->selectedFlatIndices.empty())
            return;
        const std::vector<int> selected(docPtr->selectedFlatIndices.begin(),
                                        docPtr->selectedFlatIndices.end());
        if (assigned)
            ctrlPtr->assignObjectsToOperation(id, selected);
        else
            ctrlPtr->unassignObjectsFromOperation(id, selected);
    });
    // Quick Operations only offers Add while something is selected (see
    // QuickOperationsPanel::refresh()), so unlike the Operation Flow panel's
    // own Add -- a general "add a step to the pipeline" button -- every
    // operation created from here is assigned the current selection on the
    // spot: that is the one thing this panel is for, and an unchecked row
    // right after creating it would read as broken.
    connect(quickOperations, &QuickOperationsPanel::createOperationRequested,
            this, [this, ctrlPtr, docPtr = doc.get()](OperationProcess process, OperationMode mode) {
        const MachineId machineId = m_machineController ? m_machineController->profile().id : kInvalidMachineId;
        const OperationId id = ctrlPtr->createOperation(process, mode, QString(), machineId);
        if (id == kInvalidOperationId || docPtr->selectedFlatIndices.empty())
            return;
        const std::vector<int> selected(docPtr->selectedFlatIndices.begin(),
                                        docPtr->selectedFlatIndices.end());
        ctrlPtr->assignObjectsToOperation(id, selected);
    });
    connect(quickOperations, &QuickOperationsPanel::createOperationFromPresetRequested,
            this, [this, ctrlPtr, docPtr = doc.get()]() {
        const OperationPresetId presetId = PresetPicker::pickOperation(
            this, m_machineController->profile().id, docPtr->materialId, m_machineController);
        if (presetId == kInvalidOperationPresetId)
            return;
        const OperationId id = ctrlPtr->createOperationFromPreset(presetId);
        if (id == kInvalidOperationId || docPtr->selectedFlatIndices.empty())
            return;
        const std::vector<int> selected(docPtr->selectedFlatIndices.begin(),
                                        docPtr->selectedFlatIndices.end());
        ctrlPtr->assignObjectsToOperation(id, selected);
    });
    connect(quickOperations, &QuickOperationsPanel::applyFlowPresetRequested,
            this, [this, ctrlPtr, docPtr = doc.get()]() {
        const FlowPresetId flowId = PresetPicker::pickFlow(this, m_machineController->profile().id);
        if (flowId == kInvalidFlowPresetId)
            return;
        const std::vector<OperationId> ids = ctrlPtr->applyOperationFlow(flowId);
        if (ids.empty() || docPtr->selectedFlatIndices.empty())
            return;
        const std::vector<int> selected(docPtr->selectedFlatIndices.begin(),
                                        docPtr->selectedFlatIndices.end());
        for (OperationId id : ids)
            ctrlPtr->assignObjectsToOperation(id, selected);
    });
    const auto refreshQuickOperations = [quickOperations]() {
        quickOperations->refresh();
    };
    connect(ctrlPtr, &ImageController::operationsChanged,
            quickOperations, refreshQuickOperations);
    connect(ctrlPtr, &ImageController::activeLayerChanged,
            quickOperations, refreshQuickOperations);
    connect(ctrlPtr, &ImageController::selectionChanged,
            quickOperations, refreshQuickOperations);
    connect(ctrlPtr, &ImageController::layerChanged,
            quickOperations, refreshQuickOperations);
    connect(ctrlPtr, &ImageController::documentChanged,
            quickOperations, refreshQuickOperations);

    // Editing ANY document of the container can invalidate Smart Object
    // instances of it — including in other documents of the same file. The
    // refresh is debounced and always driven by the container's root
    // controller, so one cascade owner exists per file no matter how many tabs
    // are open on it.
    connect(ctrlPtr, &ImageController::imageChanged,
            this, &MainWindow::scheduleSmartObjectRefresh);
    connect(ctrlPtr, &ImageController::documentChanged,
            this, &MainWindow::scheduleSmartObjectRefresh);
    connect(ctrlPtr, &ImageController::smartObjectRenderCommitted, this,
            [this, ctrlPtr](const SmartObjectDocId&, const QStringList& affected,
                            bool marksDirty) {
        onSmartObjectRenderCommitted(ctrlPtr->documentContainerPtr(), affected, marksDirty);
    });
    connect(ctrlPtr, &ImageController::smartObjectLinkStateChanged, this,
            [this](int, bool) { refreshLayerPanel(); });

    // Adjustment editors bracket a live slider/curve drag through the controller
    // so the canvas previews on the GPU per-layer compositor instead of
    // recompositing the whole CPU projection every frame (slow on large docs).
    connect(ctrlPtr, &ImageController::adjustmentLiveEditChanged,
            canvas, &CanvasView::setAdjustmentLiveEdit);

    connect(canvas, &CanvasView::toolChanged, this, [this, canvas](int tool) {
        if (canvas == m_canvas
            && tool == static_cast<int>(CanvasView::Tool::Move)
            && m_objectEditContext == ObjectEditContext::Text) {
            m_objectEditContext = ObjectEditContext::None;
            m_objectEditId = kInvalidObjectId;
        }
        if (m_toolsPanel)
            m_toolsPanel->setActiveTool(tool);

        // Move owns the primary context unless an explicit Shape edit session
        // is active. Every other tool shows its own page.
        if (tool != static_cast<int>(CanvasView::Tool::Move)) {
            m_toolBar->setTool(tool);
            if (tool == static_cast<int>(CanvasView::Tool::Shape))
                refreshShapeTransformFields();
        } else {
            applyMoveOptionsPage();
        }
        if (tool == static_cast<int>(CanvasView::Tool::Select) && m_toolsPanel) {
            const int activeSubTool = m_toolsPanel->activeSubToolForTool(tool);
            m_toolBar->setSubToolsForTool(tool, m_toolsPanel->activeSubToolsForTool(tool), activeSubTool);
            canvas->setSelectType(static_cast<SelectType>(activeSubTool));
        }
        // Temporarily hidden: AI Remove Tool will be released later.
        // Do not remove the implementation. Only the user-facing UI is disabled.
        /*
        else if (tool == static_cast<int>(CanvasView::Tool::AiRemove)) {
            m_toolBar->setAiToolPageMode(AiToolPageMode::RemoveObject);
            m_toolBar->bindAiRemoveController(canvas->aiRemoveController());
        }
        */
        updateToolBarLayout();
        // Show/hide the transform bounding box based on the active tool:
        // restore the toolbar checkbox state when entering Move, clear it otherwise.
        if (m_canvas) {
            if (tool == static_cast<int>(CanvasView::Tool::Move))
                m_canvas->setShowTransformControls(m_toolBar->showTransformControls());
            else
                m_canvas->setShowTransformControls(false);
        }
        updateDistortControls();
        // The Align auxiliary page is gated on the active tool — re-evaluate it.
        updateAlignBarState();
    });
    connect(canvas, &CanvasView::objectEditRequested, this,
            [this, canvas](int flatIndex, int textCharIndex) {
        if (canvas == m_canvas)
            enterObjectEditMode(flatIndex, textCharIndex);
    });
    connect(canvas, &CanvasView::imagePrepareRequested, this,
            [this, canvas](int flatIndex) {
        if (canvas == m_canvas)
            openImagePrepareDialog(flatIndex);
    });
    connect(canvas, &CanvasView::selectionInteractionStarted, this,
            [this, canvas]() {
        if (canvas == m_canvas)
            exitObjectEditMode();
    });
    connect(canvas, &CanvasView::pathContextChanged, this,
            [this, canvas](bool hasPath, bool hasNodes, bool hasSegment,
                           bool canJoin, bool penActive, bool canClose) {
        if (canvas == m_canvas && m_toolBar)
            m_toolBar->setPathContext(hasPath, hasNodes, hasSegment,
                                      canJoin, penActive, canClose);
    });
    connect(canvas, &CanvasView::freeTransformStateChanged, this, [this](bool active) {
        if (!m_toolBar || !m_canvas)
            return;
        if (active) {
            refreshTransformOptionsBar();
            m_toolBar->showTransformOptions(true);
        } else if (m_canvas->currentTool() == CanvasView::Tool::Move) {
            applyMoveOptionsPage();
        } else {
            m_toolBar->setTool(static_cast<int>(m_canvas->currentTool()));
        }
        updateToolBarLayout();
    });
    connect(canvas, &CanvasView::activeTransformChanged, this, [this]() {
        refreshTransformOptionsBar();
        refreshPropertiesPanel();
    });
    connect(canvas, &CanvasView::selectTypeChanged, this, [this](int type) {
        const int selectTool = static_cast<int>(CanvasView::Tool::Select);
        if (m_toolsPanel)
            m_toolsPanel->setActiveSubTool(selectTool, type);
        if (m_toolBar) {
            if (m_toolsPanel) {
                m_toolBar->setSubToolsForTool(selectTool,
                    m_toolsPanel->activeSubToolsForTool(selectTool), type);
            } else {
                m_toolBar->setActiveSubTool(selectTool, type);
            }
        }
    });
    connect(canvas, &CanvasView::distortStateChanged, this, [this]() {
        updateDistortControls();
    });
    connect(canvas, &CanvasView::textStyleContextChanged, this, [this, canvas]() {
        if (!m_toolBar) return;
        TextSpan cs;
        ParagraphStyle ps;
        if (!canvas->currentTextContext(cs, ps)) return;
        QFont f(cs.fontFamily);
        f.setPixelSize(std::max(1, static_cast<int>(std::round(cs.fontSize))));
        f.setBold(cs.bold);
        f.setItalic(cs.italic);
        m_toolBar->setTextFont(f);
        m_toolBar->setTextSize(static_cast<int>(std::round(cs.fontSize)));
        m_toolBar->setTextBold(cs.bold);
        m_toolBar->setTextItalic(cs.italic);
        m_toolBar->setTextUnderline(cs.underline);
        m_toolBar->setTextStrikethrough(cs.strikethrough);
        m_toolBar->setTextColor(cs.color);
        m_toolBar->setTextTracking(cs.letterSpacing);
        m_toolBar->setTextAlign(static_cast<int>(ps.alignment));
        m_toolBar->setTextLeading(ps.lineHeight);
    });
    connect(canvas, &CanvasView::zoomChanged, this, [this, canvas](float zoom) {
        if (canvas == m_canvas)
            onZoomChanged(zoom);
        updateDirtyUi();
    });
    connect(canvas, &CanvasView::mouseImageCoordChanged, this, &MainWindow::onMouseCoordChanged);
    connect(canvas, &CanvasView::goToPositionRequested, this,
            [this, canvas](geometry::PointUm workUm) {
        onGoToPositionRequested(canvas, workUm);
    });
    connect(canvas, &CanvasView::undoRequested, this, &MainWindow::onUndo);
    connect(canvas, &CanvasView::redoRequested, this, &MainWindow::onRedo);
    connect(canvas, &CanvasView::contextMenuRequested, this, &MainWindow::onCanvasContextMenuRequested);
    connect(canvas, &CanvasView::colorSampled, this, [this](const QColor& color) {
        if (!m_colorEngine) return;
        m_colorEngine->setForegroundColor(color);
    });
    connect(canvas, &CanvasView::backgroundColorSampled, this, [this](const QColor& color) {
        if (!m_colorEngine) return;
        m_colorEngine->setBackgroundColor(color);
    });
    // Curves editor eyedropper/target: route the click position to the editor,
    // which samples its own bypassed input composite (no self-accumulation).
    connect(canvas, &CanvasView::curvesPickRequested, this,
            [this](const QPointF& docPos, int mode) {
        if (m_propsPanel && m_propsPanel->curvesEditor())
            m_propsPanel->curvesEditor()->pickInputColor(docPos, mode);
    });
    connect(canvas, &CanvasView::curvesTargetBegan, this, [this](const QPointF& docPos) {
        if (m_propsPanel && m_propsPanel->curvesEditor())
            m_propsPanel->curvesEditor()->targetBegan(docPos);
    });
    connect(canvas, &CanvasView::curvesTargetDragged, this, [this](int dy) {
        if (m_propsPanel && m_propsPanel->curvesEditor())
            m_propsPanel->curvesEditor()->targetDragged(dy);
    });
    connect(canvas, &CanvasView::curvesTargetEnded, this, [this]() {
        if (m_propsPanel && m_propsPanel->curvesEditor())
            m_propsPanel->curvesEditor()->targetEnded();
    });
    // Hue/Saturation editor eyedropper: route canvas picks to the editor, which
    // samples its own bypassed input composite (main = one click; add/subtract
    // are press-drag-release gestures committed as a single undo step).
    connect(canvas, &CanvasView::hueSatPickClicked, this,
            [this](const QPointF& docPos, int mode) {
        if (m_propsPanel && m_propsPanel->hueSaturationEditor())
            m_propsPanel->hueSaturationEditor()->onPickClicked(docPos, mode);
    });
    connect(canvas, &CanvasView::hueSatPickDragBegan, this,
            [this](const QPointF& docPos, int mode) {
        if (m_propsPanel && m_propsPanel->hueSaturationEditor())
            m_propsPanel->hueSaturationEditor()->onPickDragBegan(docPos, mode);
    });
    connect(canvas, &CanvasView::hueSatPickDragMoved, this, [this](const QPointF& docPos) {
        if (m_propsPanel && m_propsPanel->hueSaturationEditor())
            m_propsPanel->hueSaturationEditor()->onPickDragMoved(docPos);
    });
    connect(canvas, &CanvasView::hueSatPickDragEnded, this, [this]() {
        if (m_propsPanel && m_propsPanel->hueSaturationEditor())
            m_propsPanel->hueSaturationEditor()->onPickDragEnded();
    });
    connect(canvas, &CanvasView::hueSatPickCancelled, this, [this]() {
        if (m_propsPanel && m_propsPanel->hueSaturationEditor())
            m_propsPanel->hueSaturationEditor()->onPickCancelled();
    });
    connect(canvas, &CanvasView::externalImagesDropped, this, [this, canvas](const QStringList& paths, QPointF screenPos) {
        if (!canvas || paths.isEmpty()) return;

        // A project file always opens as its own document: skip the
        // Insert-into-Canvas/Open-Image question below, which only makes
        // sense for a plain image.
        if (paths.front().endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive)) {
            openDroppedImagesAsNewDocument(paths);
            return;
        }

        // No document open: nothing to offer a choice for, open directly.
        if (!m_ctrl || !m_doc) {
            openDroppedImagesAsNewDocument(paths);
            return;
        }

        // Insert dropped importable files directly into the active canvas.
        const QPointF ndc = canvas->screenToCanvasNdc(screenPos);
        if (!importDroppedPaths(paths, ndc)) {
            AppMessageDialog::warning(this, tr("Import Image"),
                tr("No supported image could be imported from the dropped files."));
            return;
        }
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
    });

    connect(ctrlPtr, &ImageController::imageChanged, canvas, [canvas]() {
        canvas->syncLayersToGpu();
        canvas->markSelectMaskDirty();
        canvas->update();
    });
    connect(ctrlPtr, &ImageController::layerChanged, this, [this](int flatIndex) {
        refreshLayerPanel();
        refreshPropertiesPanel();
        // Lock/property changes arrive as layerChanged (not activeLayerChanged),
        // so the lock-aware menu enable states must refresh here too — otherwise
        // they only update on the next layer (re)selection.
        updateLayerMenuState();
        // A layer's type/lock can change in place (e.g. rasterize, position lock);
        // the Align page's compatibility rule must re-evaluate on those too.
        updateAlignBarState();
        markActiveTabDirty(true);
        if (m_doc && m_toolBar) {
            // Prefer the layer that actually changed: when a Text layer is baked
            // inside a transformed group, the active node is the GROUP, so reading
            // it would miss the child's recalculated font size. Fall back to the
            // active node for in-place edits that don't carry an index.
            auto* node = m_doc->nodeAt(flatIndex);
            if (!node || !node->layer || !node->layer->textData)
                node = m_doc->activeNode();
            if (node && node->layer && node->layer->textData) {
                auto& td = *node->layer->textData;
                if (!td.spans.empty()) {
                    auto& s = td.spans.back();
                    m_toolBar->setTextSize(static_cast<int>(std::round(s.fontSize)));
                    m_toolBar->setTextColor(s.color);
                }
            }
        }
        updateDirtyUi();
    });
    connect(ctrlPtr, &ImageController::activeLayerChanged, this, [this](int idx) {
        if (m_objectEditContext == ObjectEditContext::Text && m_doc) {
            auto* active = m_doc->nodeAt(idx);
            if (!active || active->id != m_objectEditId)
                exitObjectEditMode();
        }
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
        updateAlignBarState();
        // Creating or selecting an Adjustment Layer surfaces its editor: bring the
        // Properties dock to the front of its tab stack so the controls are
        // immediately reachable.
        if (m_doc && m_propsDock) {
            auto* active = m_doc->activeNode();
            if (active && active->isAdjustmentLayer()) {
                m_propsDock->show();
                m_propsDock->raise();
            }
        }
        // A selection gesture that lands on a DIFFERENT object exits Shape
        // content editing and restores the primary Move context; clicking the
        // same shape again (still the active node) must not. That check
        // already lives in applyMoveOptionsPage() (it keeps the Shape page
        // when m_objectEditId is still the active node and clears the context
        // otherwise) — resetting the context here first would always take the
        // "otherwise" branch.
        if (m_canvas && m_canvas->currentTool() == CanvasView::Tool::Move) {
            applyMoveOptionsPage();
            updateToolBarLayout();
        }
        updateDistortControls();
        if (m_canvas) m_canvas->update();
        updateDirtyUi();
    });

    // Multi-selection changes (e.g. box-select on canvas) don't necessarily fire
    // activeLayerChanged, so refresh the Align bar on selection changes too.
    connect(ctrlPtr, &ImageController::selectionChanged, this, [this]() {
        updateAlignBarState();
        // Selection-dependent menu items (e.g. Layer Mask > From Selection) gate on
        // selection.active(); without this they'd only refresh on the next layer
        // (re)selection — so creating a selection on a freshly pasted layer left
        // "From Selection" disabled until the user clicked another layer.
        updateLayerMenuState();
        // The selection changed through some other path: the cached refine
        // base no longer matches it (re-clicking Feather would resurrect the
        // old selection). Skip while the refine itself is mutating.
        if (!m_inSelectRefine)
            clearSelectRefinePreview();
        // Multi-selecting (e.g. Shift+click) exits single-shape edit context.
        if (m_objectEditContext == ObjectEditContext::Shape && m_canvas
            && m_canvas->currentTool() == CanvasView::Tool::Move) {
            applyMoveOptionsPage();
            updateToolBarLayout();
        }
    });

    connect(ctrlPtr, &ImageController::historyChanged, this, [this]() {
        refreshHistoryPanel();
        if (m_canvas) m_canvas->update();
        markActiveTabDirty(true);
    });

    connect(ctrlPtr, &ImageController::operationsChanged, this, [this]() {
        markActiveTabDirty(true);
        // The canvas draws objects FROM the operations -- the chips under the
        // selection frame in both modes, the whole re-style in CAM -- and the
        // Layers rows carry the same chips.
        if (m_canvas) m_canvas->update();
        if (m_layerPanel) m_layerPanel->repaintRows();
        // An edited/added/removed operation makes any existing plan a lie.
        // Without this the lifecycle stayed in Validated -- the one state in
        // which Submit is clickable -- so lowering the power and clicking
        // Submit ran the machine at the OLD power. submit() re-plans anyway;
        // this is what makes the panel say so before the click.
        if (m_machineController) m_machineController->invalidatePlan();
        // An OPEN preview is a picture of the job as it was: reordering the
        // cards or editing an operation makes the timeline it is playing a
        // preview of a different job. The stamp moves too, so a calculation
        // still in flight for the old sequence cannot land on top of this.
        if (m_previewController) {
            m_previewController->invalidate(
                tr("The operations changed — reopen Preview to rebuild it"));
        }
    });

    connect(ctrlPtr, &ImageController::guidesChanged, this, [this]() {
        if (m_canvas) m_canvas->update();
        markActiveTabDirty(true);
    });

    connect(ctrlPtr, &ImageController::documentChanged, this, [this]() {
        updateStatusFromDocument();
        updateLayerMenuState();
        // Canvas resize / resolution / undo-redo arrive here; keep the Document
        // page's W/H/Resolution fields in sync with the active document.
        refreshPropertiesPanel();
        markActiveTabDirty(true);
        updateDirtyUi();
    });

    connect(ctrlPtr, &ImageController::maskEditingChanged, this, [this](bool editing) {
        Q_UNUSED(editing)
        refreshPropertiesPanel();
        updateLayerMenuState();
        updateDirtyUi();
    });

    // Keep the Properties panel's Show Overlay checkbox in sync when the
    // overlay is toggled elsewhere (e.g. the "\" shortcut on the canvas).
    connect(ctrlPtr, &ImageController::maskOverlayChanged, this, [this]() {
        refreshPropertiesPanel();
    });

    connect(ctrlPtr, &ImageController::canvasDisplayModeChanged, this,
            [this](CanvasDisplayMode) { updateCamViewButton(); });

    connect(ctrlPtr, &ImageController::operationBlocked, this, [this](const QString& msg) {
        showViewportStatusMessage(msg, 3000, QStringLiteral(":/icons/status-lock.png"));
    });

    connect(ctrlPtr, &ImageController::progressOperationStarted, this,
            [this, ctrlPtr](uint64_t jobId, const QString& message, bool cancelable) {
        m_activeProgressJobId = jobId;
        m_progressController = ctrlPtr;
        beginProgressDelayed(tr("Progress"), message, cancelable);
    });
    connect(ctrlPtr, &ImageController::progressOperationMessageChanged, this,
            [this](uint64_t jobId, const QString& message) {
        if (jobId == m_activeProgressJobId)
            setMessage(message);
    });
    connect(ctrlPtr, &ImageController::progressOperationProgressChanged, this,
            [this](uint64_t jobId, int progress) {
        if (jobId == m_activeProgressJobId)
            setProgress(progress);
    });
    connect(ctrlPtr, &ImageController::progressOperationFinished, this,
            [this](uint64_t jobId) {
        if (jobId == m_activeProgressJobId)
            closeProgress();
    });
    connect(ctrlPtr, &ImageController::progressOperationCanceled, this,
            [this](uint64_t jobId) {
        if (jobId == m_activeProgressJobId) {
            closeProgress();
            showViewportStatusMessage(tr("Operation canceled."), 2500);
        }
    });
    connect(ctrlPtr, &ImageController::progressOperationFailed, this,
            [this](uint64_t jobId, const QString& error) {
        if (jobId == m_activeProgressJobId) {
            closeProgress();
            AppMessageDialog::warning(this, tr("Progress"), error);
        }
    });

    // Window-scope delete handler via event filter (catches Delete even when LayerPanel has focus)
    qApp->installEventFilter(this);

    const int tabWidgetIndex = m_tabWidget->addTab(page, name);
    m_tabWidget->setTabToolTip(tabWidgetIndex, name);

    DocumentTab tab;
    tab.name = name;
    tab.currentProjectPath = container ? container->path() : QString();
    tab.isDirty = false;
    tab.container = container;
    tab.document = std::move(doc);
    tab.docId = docId;
    tab.page = page;
    tab.canvas = canvas;
    tab.operationFlowPanel = lowerPanel;
    tab.controller = std::move(ctrl);
    m_tabs.push_back(std::move(tab));
    updateOperationFlowHeaderActions();
    m_activeTabIndex = static_cast<int>(m_tabs.size()) - 1;
    m_doc = m_tabs.back().document.get();
    m_canvas = m_tabs.back().canvas;
    m_ctrl = m_tabs.back().controller.get();

    // Selecting the page emits currentChanged synchronously. Register its
    // DocumentTab first so onTabChanged never observes the new canvas as a
    // transient "no document" state and clears the surrounding workspace.
    m_tabWidget->setCurrentIndex(tabWidgetIndex);

    m_toolExecutor->setController(m_ctrl);
    m_layerPanel->setController(m_ctrl);
    m_propsPanel->setController(m_ctrl);
    m_histogramPanel->setController(m_ctrl);
    syncGenerativeFillPanelController();

    if (m_presetManager && !m_presetManager->presetNames(Assistant).isEmpty())
        m_agentController->applyConfig(m_presetManager->activeAssistant());

    if (m_canvas->currentTool() == CanvasView::Tool::Move) {
        applyMoveOptionsPage();
    } else {
        m_toolBar->setTool(static_cast<int>(m_canvas->currentTool()));
        if (m_canvas->currentTool() == CanvasView::Tool::Shape)
            refreshShapeTransformFields();
    }
    updateToolBarLayout();
    updateAlignBarState();
    updateDistortControls();
    if (m_colorEngine) {
        m_canvas->setFillBucketColor(m_colorEngine->foregroundColor());
        m_canvas->setShapeFillColor(m_colorEngine->foregroundColor());
    }
    refreshHistoryPanel();
    return m_tabs.back();
}

void MainWindow::reloadRulerGuideSettingsForTabs()
{
    for (auto& tab : m_tabs) {
        if (tab.canvas) {
            tab.canvas->reloadRulerGuideSettings();
            tab.canvas->update();
        }
    }
}

void MainWindow::applyRulerGuideSetting(
    const std::function<void(RulerGuideSettings&)>& mutate)
{
    RulerGuideSettings settings = RulerGuideSettings::load();
    mutate(settings);
    RulerGuideSettings::save(settings);
    reloadRulerGuideSettingsForTabs();
    updateRulerGuideActionStates();
    // Keep the Properties panel's Rulers & Grids controls in sync.
    if (m_propsPanel)
        m_propsPanel->setRulerGuideState(settings.rulers.showRulers,
                                         static_cast<int>(settings.rulers.unit));
}

void MainWindow::applyGridSetting(const std::function<void(GridSettings&)>& mutate)
{
    GridSettings settings = GridSettings::load();
    mutate(settings);
    GridSettings::save(settings);
    // The grid is drawn by the same per-tab RulerGuideOverlay as the rulers
    // and guides, so reloading that overlay also picks up the grid change.
    reloadRulerGuideSettingsForTabs();
    if (m_propsPanel)
        m_propsPanel->setGridState(settings.showGrid, settings.spacingXMm, settings.lineColor);
}

void MainWindow::updateRulerGuideActionStates()
{
    const RulerGuideSettings settings = RulerGuideSettings::load();
    auto setCheckedQuietly = [](QAction* action, bool checked) {
        if (!action)
            return;
        QSignalBlocker blocker(action);
        action->setChecked(checked);
    };

    setCheckedQuietly(m_showRulersAction, settings.rulers.showRulers);
    setCheckedQuietly(m_showGuidesAction, settings.guides.showGuides);
    setCheckedQuietly(m_lockGuidesAction, settings.guides.lockGuides);
    setCheckedQuietly(m_enableSnapAction, settings.snap.enabled);
    setCheckedQuietly(m_snapToGridAction, settings.snap.enabled && settings.snap.snapToGrid);
    setCheckedQuietly(m_snapToObjectsAction, settings.snap.enabled && settings.snap.snapToObjects);
    updateSnapStatusButtons();
    setCheckedQuietly(m_snapToCanvasAction,
                      settings.snap.snapToCanvasBounds && settings.snap.snapToCanvasCenter);
    setCheckedQuietly(m_snapToGuidesAction,
                      settings.snap.snapToGuides && settings.guides.snapToGuides);

    if (m_showColorPaletteAction) {
        QSettings s;
        const bool visible = s.value(QStringLiteral("View/colorPaletteVisible"), false).toBool();
        setCheckedQuietly(m_showColorPaletteAction, visible);
        if (m_colorPaletteBar)
            m_colorPaletteBar->setVisible(visible);
    }
}

void MainWindow::updateToolBarLayout()
{
    if (!m_toolBar)
        return;

    m_toolBar->updateGeometry();
}

CanvasView* MainWindow::activeCanvas() const
{
    return m_canvas;
}

Document* MainWindow::activeDocument() const
{
    return m_doc;
}

ImageController* MainWindow::activeController() const
{
    return m_ctrl;
}

void MainWindow::syncGenerativeFillPanelController()
{
    if (m_generativeFillPanel)
        m_generativeFillPanel->setController(m_ctrl);
}

int MainWindow::tabWidgetIndexForDocument(int documentIndex) const
{
    return documentIndex < 0 ? -1 : documentIndex + 1;
}

int MainWindow::documentIndexForTabWidget(int tabWidgetIndex) const
{
    return tabWidgetIndex <= 0 ? -1 : tabWidgetIndex - 1;
}

void MainWindow::syncDocumentTabOrder()
{
    std::vector<DocumentTab> ordered;
    ordered.reserve(m_tabs.size());
    std::vector<bool> moved(m_tabs.size(), false);

    for (int tabWidgetIndex = 1; tabWidgetIndex < m_tabWidget->count(); ++tabWidgetIndex) {
        QWidget* page = m_tabWidget->widget(tabWidgetIndex);
        for (int documentIndex = 0; documentIndex < static_cast<int>(m_tabs.size()); ++documentIndex) {
            if (!moved[documentIndex] && m_tabs[documentIndex].page == page) {
                ordered.push_back(std::move(m_tabs[documentIndex]));
                moved[documentIndex] = true;
                break;
            }
        }
    }
    if (ordered.size() == m_tabs.size())
        m_tabs = std::move(ordered);
}

void MainWindow::onTabMoved(int from, int to)
{
    Q_UNUSED(from)
    Q_UNUSED(to)
    if (!m_tabWidget || !m_homeWorkspace || m_restoringHomeTab)
        return;

    const int homeIndex = m_tabWidget->indexOf(m_homeWorkspace);
    if (homeIndex > 0) {
        m_restoringHomeTab = true;
        m_tabWidget->tabBar()->moveTab(homeIndex, 0);
        m_restoringHomeTab = false;
    }

    syncDocumentTabOrder();
    onTabChanged(m_tabWidget->currentIndex());
}

void MainWindow::setHomeDockMode(bool homeActive)
{
    const QList<QDockWidget*> editingDocks = {
        m_histogramDock, m_propsDock, m_helpersDock, m_colorDock, m_swatchesDock,
        m_historyDock, m_layersDock,
        m_customShapesPanelDock
    };

    if (homeActive) {
        if (!m_homeDockMode) {
            // QMainWindow's native state includes visibility, tabification,
            // dock sizes and floating geometry. Keeping it only in memory
            // makes the Home layout temporary rather than a workspace change.
            m_documentDockState = saveState(WorkspaceManager::kStateVersion);
            m_homeDockMode = true;
        }
        for (QDockWidget* dock : editingDocks) {
            if (dock)
                dock->hide();
        }
        return;
    }

    if (!m_homeDockMode)
        return;

    m_homeDockMode = false;
    if (!m_documentDockState.isEmpty()) {
        const QByteArray snapshot = m_documentDockState;
        m_documentDockState.clear();
        // A snapshot that no longer restores (a workspace preset parked here
        // while Home was active, saved by an older build) must not leave the
        // user with whatever half-state Qt stopped at.
        if (restoreState(snapshot, WorkspaceManager::kStateVersion))
            scheduleRestoredDockChromeRefresh();
        else
            resetDockLayout();
    }
}

void MainWindow::updateToolpathsButton()
{
    if (!m_statusToolpathsBtn)
        return;
    const bool show = m_statusToolpathsBtn->isChecked();
    m_statusToolpathsBtn->setToolTip(show ? tr("Hide Toolpaths")
                                          : tr("Show Toolpaths"));
    for (auto& tab : m_tabs) {
        if (tab.canvas)
            tab.canvas->setShowToolpaths(show);
    }
    if (m_canvas)
        syncCanvasWorkArea();
}

void MainWindow::onTabChanged(int index)
{
    // A plan is a snapshot of ONE document, and the MachineController is
    // long-lived and document-independent. Leaving a Validated plan standing
    // across a tab switch would let Submit re-plan (and burn) whichever
    // document happens to be active now.
    if (m_machineController) m_machineController->invalidatePlan();
    if (m_offsetShapesDlg)
        m_offsetShapesDlg->close();
    if (m_arrayDlg)
        m_arrayDlg->close();
    if (m_testGridDlg)
        m_testGridDlg->close();
    clearSelectRefinePreview();
    exitObjectEditMode();
    if (m_canvas && m_canvas->isFreeTransformActive()) {
        m_canvas->cancelFreeTransform();
    }

    const int documentIndex = documentIndexForTabWidget(index);
    setHomeDockMode(documentIndex < 0);
    if (documentIndex >= 0 && documentIndex < static_cast<int>(m_tabs.size())) {
        m_activeTabIndex = documentIndex;
        m_doc = m_tabs[documentIndex].document.get();
        m_canvas = m_tabs[documentIndex].canvas;
        m_ctrl = m_tabs[documentIndex].controller.get();

        m_toolExecutor->setController(m_ctrl);
        m_layerPanel->setController(m_ctrl);
            m_histogramPanel->setController(m_ctrl);
        syncGenerativeFillPanelController();

        if (m_canvas->currentTool() == CanvasView::Tool::Move) {
            applyMoveOptionsPage();
        } else {
            m_toolBar->setTool(static_cast<int>(m_canvas->currentTool()));
            if (m_canvas->currentTool() == CanvasView::Tool::Shape)
                refreshShapeTransformFields();
        }
        // Temporarily hidden: AI Remove Tool will be released later.
        // Do not remove the implementation. Only the user-facing UI is disabled.
        /*
        else if (m_canvas->currentTool() == CanvasView::Tool::AiRemove) {
            m_toolBar->setAiToolPageMode(AiToolPageMode::RemoveObject);
            m_toolBar->bindAiRemoveController(m_canvas->aiRemoveController());
        }
        */
        updateToolBarLayout();
        // The Align page depends on the active document's tool + active layer.
        updateAlignBarState();
        // Sync toolbar move-tool settings to the incoming canvas so transform
        // controls and auto-select always reflect the current toolbar state,
        // regardless of what state the canvas was in before the tab switch.
        m_canvas->setAutoSelect(m_toolBar->moveAutoSelect());
        m_canvas->setAutoSelectGroup(m_toolBar->moveAutoSelectTarget() == 1);
        m_canvas->setShowTransformControls(m_toolBar->showTransformControls());
        m_canvas->setShowToolpaths(m_statusToolpathsBtn && m_statusToolpathsBtn->isChecked());
        syncCanvasWorkArea();
        updateDistortControls();
        if (m_colorEngine) {
                m_canvas->setFillBucketColor(m_colorEngine->foregroundColor());
            m_canvas->setShapeFillColor(m_colorEngine->foregroundColor());
        }
        onZoomChanged(m_doc->zoom);

        refreshPropertiesPanel();
        refreshHistoryPanel();
        updateStatusFromDocument();
        updateLayerMenuState();
        updateDirtyUi();
    } else {
        m_activeTabIndex = -1;
        m_doc = nullptr;
        m_canvas = nullptr;
        m_ctrl = nullptr;

        m_toolExecutor->setController(nullptr);
        m_layerPanel->setController(nullptr);
            m_histogramPanel->setController(nullptr);
        m_propsPanel->setController(nullptr);
        syncGenerativeFillPanelController();
        m_propsPanel->clear();
        m_historyPanel->clear();
        if (m_zoomCombo) {
            m_zoomCombo->setZoom(1.0f);
            m_zoomCombo->setEnabled(false);
        }
        m_coordLabel->setText(tr("X: —  Y: —"));
        m_sizeLabel->setText(tr("Size: —"));
        updateLayerMenuState();
        updateDirtyUi();
    }
    syncBottomPanelForActiveTab();
}

void MainWindow::onTabCloseRequested(int index)
{
    CrashHandler::breadcrumb("onTabCloseRequested: tabWidget index", index);
    index = documentIndexForTabWidget(index);
    if (index < 0 || index >= static_cast<int>(m_tabs.size())) return;

    const auto container = m_tabs[index].container;
    const bool closingRoot = container && m_tabs[index].docId == container->rootId();

    // Closing a project closes the tabs editing its Smart Object contents too,
    // and those hold isolated working copies — so each one is asked FIRST, in
    // its own terms ("commit into the Smart Object?"). The order matters: a
    // commit makes the project unsaved, and the project's own prompt, right
    // after, is then the one that offers to write it to disk.
    if (closingRoot) {
        for (int i = 0; i < static_cast<int>(m_tabs.size()); ++i) {
            if (i == index || m_tabs[i].container != container)
                continue;
            if (!ensureTabCanBeDiscardedOrSaved(i))
                return;
        }
    }

    if (!ensureTabCanBeDiscardedOrSaved(index)) return;
    CrashHandler::breadcrumb("onTabCloseRequested: prompts cleared", index);

    // They are views into the same file, and one left open would offer to
    // "Save" a project the user just closed.
    if (closingRoot) {
        for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
            if (i == index || m_tabs[i].container != container)
                continue;
            closeTabAt(i);
            if (i < index)
                --index;
        }
        // The registry stops handing this file out. The container itself lives
        // on for as long as a Linked reference from another open project still
        // holds a shared_ptr to it — which is exactly the point of refcounting
        // it rather than deleting it here.
        if (!container->path().isEmpty())
            ContainerRegistry::instance().forget(container->path());
    }

    closeTabAt(index);
}

void MainWindow::closeTabAt(int index)
{
    if (index < 0 || index >= static_cast<int>(m_tabs.size())) return;

    CrashHandler::breadcrumb("closeTabAt: enter", index);

    auto& tab = m_tabs[index];
    // The isolated working copy exists for exactly as long as the tab editing
    // it: dropping the session here is what discards uncommitted content edits
    // (the user was asked first, in ensureTabCanBeDiscardedOrSaved) and what
    // makes the next Edit Contents start from the committed document again.
    if (tab.container && tab.docId != tab.container->rootId()) {
        CrashHandler::breadcrumb("closeTabAt: endEditSession");
        tab.container->endEditSession(tab.docId);
    }
    if (tab.canvas) {
        CrashHandler::breadcrumb("closeTabAt: cleanupDocumentLayers");
        tab.canvas->cleanupDocumentLayers();
    }
    const int tabWidgetIndex = tabWidgetIndexForDocument(index);
    QWidget* page = tab.page ? tab.page : m_tabWidget->widget(tabWidgetIndex);

    bool activeTabRemoved = (index == m_activeTabIndex);
    if (m_activeTabIndex > index)
        --m_activeTabIndex;

    // Disconnect LayerPanel and ToolExecutor from the closing tab's controller
    // before erasing m_tabs, while the ImageController is still alive. The
    // properties panel holds the adjustment editors (Curves/Color Balance),
    // which keep a pointer + documentChanged subscription to the controller —
    // detach them here too so they never touch the destroyed controller.
    CrashHandler::breadcrumb("closeTabAt: detach panels");
    m_toolExecutor->setController(nullptr);
    m_layerPanel->setController(nullptr);
    m_histogramPanel->setController(nullptr);
    if (m_propsPanel)
        m_propsPanel->setController(nullptr);

    CrashHandler::breadcrumb("closeTabAt: removeTab", tabWidgetIndex);
    m_tabWidget->blockSignals(true);
    m_tabWidget->removeTab(tabWidgetIndex);
    m_tabWidget->blockSignals(false);

    if (tab.operationFlowPanel) {
        m_bottomPanelHost->removeWidget(tab.operationFlowPanel);
        delete tab.operationFlowPanel;
        tab.operationFlowPanel = nullptr;
    }

    CrashHandler::breadcrumb("closeTabAt: delete page");
    delete page;

    CrashHandler::breadcrumb("closeTabAt: erase tab (destroys controller)");
    m_tabs.erase(m_tabs.begin() + index);
    CrashHandler::breadcrumb("closeTabAt: tab erased, remaining",
                             static_cast<long long>(m_tabs.size()));

    if (m_tabs.empty()) {
        m_activeTabIndex = -1;
        m_doc = nullptr;
        m_canvas = nullptr;
        m_ctrl = nullptr;
        m_toolExecutor->setController(nullptr);
        m_layerPanel->setController(nullptr);
            m_histogramPanel->setController(nullptr);
        syncGenerativeFillPanelController();
        m_propsPanel->clear();
        if (m_zoomCombo) {
            m_zoomCombo->setZoom(1.0f);
            m_zoomCombo->setEnabled(false);
        }
        m_coordLabel->setText(tr("X: —  Y: —"));
        m_sizeLabel->setText(tr("Size: —"));
        CrashHandler::breadcrumb("closeTabAt: show Home page");
        m_tabWidget->setCurrentIndex(0);
        setBottomPanel(BottomPanelType::None);
        updateDirtyUi();
        CrashHandler::breadcrumb("closeTabAt: done (no tabs left)");
    } else {
        if (activeTabRemoved)
            m_activeTabIndex = documentIndexForTabWidget(m_tabWidget->currentIndex());
        if (m_activeTabIndex < 0)
            m_activeTabIndex = 0;
        if (m_activeTabIndex >= static_cast<int>(m_tabs.size()))
            m_activeTabIndex = static_cast<int>(m_tabs.size()) - 1;
        m_doc = m_tabs[m_activeTabIndex].document.get();
        m_canvas = m_tabs[m_activeTabIndex].canvas;
        m_ctrl = m_tabs[m_activeTabIndex].controller.get();
        m_toolExecutor->setController(m_ctrl);
        m_layerPanel->setController(m_ctrl);
            m_histogramPanel->setController(m_ctrl);
        syncGenerativeFillPanelController();
        refreshPropertiesPanel();
        updateStatusFromDocument();
        syncBottomPanelForActiveTab();
        m_canvas->update();
        updateDirtyUi();
        CrashHandler::breadcrumb("closeTabAt: done (rebound to tab)",
                                 m_activeTabIndex);
    }
}

void MainWindow::createDefaultDocument()
{
    // Kept as the public startup hook for callers built against older versions.
    // "Default" is now the permanent Home page, not an unsaved raster document.
    if (m_tabWidget)
        m_tabWidget->setCurrentIndex(0);
}

void MainWindow::onNewFile()
{
    showNewDocumentDialog();
}

void MainWindow::onHomeTemplateRequested(const QString& name, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;

    DocumentSettings settings;
    settings.name = name;
    settings.width = width;
    settings.height = height;
    settings.unit = QStringLiteral("px");
    showNewDocumentDialog(&settings);
}

void MainWindow::showAppSettings(int page, std::function<void(int)> onFinished)
{
    if (m_settingsDlg) {
        m_settingsDlg->setCurrentPage(page);
        m_settingsDlg->raise();
        m_settingsDlg->activateWindow();
        return;
    }

    auto* dlg = new AppSettingsDialog(page, m_presetManager,
                                      m_agentController ? m_agentController->client() : nullptr,
                                      this);
    m_settingsDlg = dlg;
    if (onFinished)
        connect(dlg, &QDialog::finished, this, std::move(onFinished));
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::showNewDocumentDialog(const DocumentSettings* initialSettings)
{
    if (m_newDocumentDlg) {
        m_newDocumentDlg->raise();
        m_newDocumentDlg->activateWindow();
        return;
    }

    // Modeless: the Custom background colour opens a colour picker whose
    // eyedropper samples the canvas, so an already-open document stays
    // clickable. The document is still created only on OK.
    auto* dlg = new NewDocumentDialog(this);
    if (initialSettings)
        dlg->setSettings(*initialSettings);
    m_newDocumentDlg = dlg;
    dlg->setWindowFlags(dlg->windowFlags() | Qt::Tool);
    connect(dlg, &QDialog::accepted, this, [this, dlg]() {
        createDocumentFromSettings(dlg->settings());
    });
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::createDocumentFromSettings(const DocumentSettings& s)
{

    double ppi = (s.resolutionUnit.startsWith("Pixels/cm"))
                     ? s.resolution * 2.54
                     : s.resolution;

    auto toInches = [](double v, const QString& u) -> double {
        if (u.startsWith("Inch") || u.startsWith("in")) return v;
        if (u.startsWith("cm"))   return v / 2.54;
        if (u.startsWith("mm"))   return v / 25.4;
        if (u.startsWith("px"))   return v;
        return v;
    };

    // The physical extent the user asked for, kept exact: it is the primary
    // truth about the work area (Document::physicalSizeMm) and the pixel grid
    // below is a sampling of it. A document given in px has no stated physical
    // size — it is derived from the pixels and the resolution instead.
    QSizeF physicalMm;
    int wPx, hPx;
    if (s.unit.startsWith("px")) {
        wPx = static_cast<int>(std::round(s.width));
        hPx = static_cast<int>(std::round(s.height));
    } else {
        physicalMm = QSizeF(toInches(s.width, s.unit) * units::kMmPerInch,
                            toInches(s.height, s.unit) * units::kMmPerInch);
        wPx = static_cast<int>(std::round(toInches(s.width, s.unit) * ppi));
        hPx = static_cast<int>(std::round(toInches(s.height, s.unit) * ppi));
    }

    wPx = std::max(1, wPx);
    hPx = std::max(1, hPx);

    // The New Document dialog accepts up to 99999 units at up to 9999 dpi, and
    // nothing downstream rejected the product — a slip of the resolution field
    // asked for a canvas of a billion pixels and the first composite tried to
    // allocate it. Cap the SAMPLING, never the work area: a document stated in
    // physical units keeps its exact millimetres and has its preview
    // resolution lowered to fit, so geometry (and any future toolpath) is
    // untouched and only the raster detail of the preview gives way. One scale
    // factor for both axes, so pixels stay square.
    if (wPx > kMaxCanvasDimension || hPx > kMaxCanvasDimension) {
        const double fit = static_cast<double>(kMaxCanvasDimension)
                         / std::max(wPx, hPx);
        const double requestedPpi = ppi;
        if (!physicalMm.isEmpty()) {
            ppi = std::max(1.0, ppi * fit);
            const QSize fitted = Document::pixelSizeForPhysical(physicalMm, ppi);
            wPx = fitted.width();
            hPx = fitted.height();
            showViewportStatusMessage(
                tr("%1 dpi would need a canvas larger than %2 px; this document "
                   "keeps its size and previews at %3 dpi.")
                    .arg(requestedPpi, 0, 'f', 0)
                    .arg(kMaxCanvasDimension)
                    .arg(ppi, 0, 'f', 0),
                9000);
        } else {
            // Stated in pixels: there is no physical size to protect, so the
            // pixel request itself is what gets clamped.
            wPx = std::min(wPx, kMaxCanvasDimension);
            hPx = std::min(hPx, kMaxCanvasDimension);
            showViewportStatusMessage(
                tr("Canvas limited to %1 px per side.").arg(kMaxCanvasDimension),
                9000);
        }
    }

    QSize pixelSize(wPx, hPx);
    auto& tab = createTab(s.name, pixelSize);
    if (tab.document) {
        tab.document->resolutionDpi = ppi;
        if (physicalMm.isEmpty())
            tab.document->syncPhysicalSizeFromPixels();
        else
            tab.document->physicalSizeMm = physicalMm;
        tab.document->colorMode = documentColorModeFromSetting(s.colorMode);
        tab.document->bitDepth = documentBitDepthFromSetting(s.colorMode);
        // Apply the chosen working-space / colour profile to the new document.
        if (s.colorManaged) {
            const ColorProfile prof = ColorProfile::fromKind(s.colorProfileKind);
            if (prof.isValid()) {
                tab.document->setColorProfile(prof);
                tab.document->setProfileSource(ColorProfileSource::GeneratedDefault);
            }
        } else {
            tab.document->setColorProfile(ColorProfile::invalid());
            tab.document->setProfileSource(ColorProfileSource::Missing);
        }
    }

    // Part of the document's initial state, not a first edit: the canvas
    // backdrop colour is a Document field, not a layer, so the new document
    // opens with an empty layer tree and an empty Undo history.
    if (m_ctrl) {
        m_ctrl->initializeDocumentBackground(
            s.background == "Transparent" ? QColor(Qt::transparent)
                                          : s.backgroundColor);
    }
    // The machine the New Project dialog's work area came from becomes the
    // active one everywhere else (Machine dock, bottom bar) too -- this is a
    // no-op resize, since the tab above was already created at that machine's
    // bed size, but it is what makes the dock/bottom bar agree with what the
    // dialog just showed.
    if (s.machineId != kInvalidMachineId)
        applyMachineProfile(s.machineId);
    tab.isDirty = false;
    tab.currentProjectPath.clear();

    refreshLayerPanel();
    refreshPropertiesPanel();
    updateStatusFromDocument();
    updateLayerMenuState();
    // Open at Fit to Screen rather than 100%: a print-resolution preset is far
    // larger than the viewport, and the zoom indicator should report the zoom
    // the user is actually looking at. fitToView() emits zoomChanged(), which
    // is what drives the status-bar zoom combo, and defers itself to the first
    // resizeGL when the brand-new tab's canvas has no laid-out size yet.
    m_canvas->fitToView();
    m_canvas->update();
    updateDirtyUi();
}

void MainWindow::onOpenFile()
{
    // Build a single combined filter: all image formats + project files (*.hburn)
    QString combinedFilter = imageCodecRegistry().openFileFilter()
        .section(QStringLiteral(";;"), 0, 0);
    const int parenClose = combinedFilter.lastIndexOf(QLatin1Char(')'));
    if (parenClose != -1)
        combinedFilter.insert(parenClose, QStringLiteral(" *.hburn *.HBURN"));

    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open Project or Image"), {}, combinedFilter);
    if (path.isEmpty()) return;

    openPathAsNewTab(path);
}

void MainWindow::openPathAsNewTab(const QString& path)
{
    if (path.endsWith(".hburn", Qt::CaseInsensitive)) {
        if (!loadProjectAsNewTab(path)) {
            AppMessageDialog::warning(this, tr("Open Project"), tr("Failed to open project."));
        }
        return;
    }

    openImageFileAsNewTab(path);
}

void MainWindow::onOpenRecentFile(const QString& path)
{
    const QString absolutePath = QFileInfo(path).absoluteFilePath();
    for (int i = 0; i < static_cast<int>(m_tabs.size()); ++i) {
        if (!m_tabs[i].sourcePath.isEmpty() && m_tabs[i].sourcePath == absolutePath) {
            m_tabWidget->setCurrentIndex(tabWidgetIndexForDocument(i));
            return;
        }
    }

    if (!QFileInfo(path).isFile()) {
        const QList<AppMessageDialog::ButtonSpec> buttons = {
            { tr("Remove from List"), QMessageBox::DestructiveRole },
            { tr("OK"), QMessageBox::AcceptRole },
        };
        const int clicked = AppMessageDialog::choice(
            this, tr("File Not Found"),
            tr("\"%1\" could not be found.").arg(QFileInfo(path).fileName()),
            AppMessageDialog::Icon::Warning, buttons, /*defaultIndex=*/1,
            tr("It may have been moved, renamed, or deleted. Remove it from the "
               "Recent Files list?"));
        if (clicked == 0)
            RecentFilesManager::instance()->removeFile(path);
        return;
    }

    openPathAsNewTab(path);
}

void MainWindow::rebuildOpenRecentMenu()
{
    m_openRecentMenu->clear();

    const QStringList files = RecentFilesManager::instance()->files();
    if (files.isEmpty()) {
        QAction* noneAction = m_openRecentMenu->addAction(tr("No Recent Files"));
        noneAction->setEnabled(false);
    } else {
        for (const QString& path : files) {
            QAction* action = m_openRecentMenu->addAction(QFileInfo(path).fileName());
            action->setToolTip(path);
            connect(action, &QAction::triggered, this, [this, path]() {
                onOpenRecentFile(path);
            });
        }
    }

    m_openRecentMenu->addSeparator();
    QAction* clearAction = m_openRecentMenu->addAction(tr("Clear Recent Files"));
    clearAction->setEnabled(!files.isEmpty());
    connect(clearAction, &QAction::triggered, this, []() {
        RecentFilesManager::instance()->clear();
    });
}

void MainWindow::openImageFileAsNewTab(const QString& path)
{
    beginProgressDelayed(tr("Progress"), tr("Opening Image"), false);
    auto* watcher = new QFutureWatcher<ImageLoadResult>(this);
    connect(watcher, &QFutureWatcher<ImageLoadResult>::finished, this, [this, watcher, path]() {
        const ImageLoadResult loaded = watcher->result();
        watcher->deleteLater();
        closeProgress();

        if (!loaded.ok) {
            AppMessageDialog::warning(this, tr("Could Not Open Image"), loaded.errorMessage);
            return;
        }

        const std::optional<ColorManagedOpenResult> colorManaged =
            prepareImageForOpenWithDialogs(
                this,
                loaded.image,
                ColorManagementService::instance().defaultOpenContext(path));
        if (!colorManaged)
            return;

        QImage preview = convertDocumentImageToQImage(colorManaged->image).convertToFormat(QImage::Format_RGBA8888);
        if (preview.isNull()) {
            AppMessageDialog::warning(this, tr("Could Not Open Image"),
                tr("The image was decoded but could not be converted for the current document pipeline."));
            return;
        }

        m_tabWidget->setUpdatesEnabled(false);
        const QString title = QFileInfo(path).fileName();
        auto& tab = createTab(title, QSize(preview.width(), preview.height()));
        if (m_doc) {
            m_doc->setColorProfile(colorManaged->finalDocumentProfile);
            m_doc->setProfileSource(colorManaged->finalDocumentProfile.source());
        }

        if (m_ctrl) {
            auto node = std::make_unique<LayerTreeNode>();
            node->type = LayerTreeNode::Type::Layer;
            node->name = title;
            node->layer = std::make_shared<Layer>();
            node->layer->name = title;
            node->layer->cpuImage = preview;
            node->layer->owner = node.get();
            // Required: without this, "Reset Position" stores the post-first-move position
            // as the origin instead of resetting to the original on the first click.
            node->layer->resetTransform = node->transform;
            node->layer->hasResetTransform = true;
            m_doc->selection.resize(preview.width(), preview.height());
            m_doc->roots.push_back(std::move(node));
            m_doc->activeFlatIndex = 0;
            // Required: Move tool reads selectedFlatIndices via collectTransformableSelectedIndices.
            // Without this, m_multiMoveIndices stays empty and m_moving never becomes true,
            // so the layer cannot be moved until the user deselects and reselects it.
            m_doc->selectedFlatIndices.clear();
            m_doc->selectedFlatIndices.insert(0);
            m_canvas->syncLayersToGpu();
            // Fit the (possibly large) image into the viewport instead of showing
            // it over-zoomed at 100%. Deferred internally if the new tab's canvas
            // isn't laid out yet.
            m_canvas->fitToView();
            m_canvas->update();
        }

        tab.currentProjectPath.clear();
        tab.sourcePath = QFileInfo(path).absoluteFilePath();
        tab.isDirty = false;
        RecentFilesManager::instance()->addFile(path);
        m_tabWidget->setUpdatesEnabled(true);
        updateStatusFromDocument();
        if (!colorManaged->warningMessage.isEmpty())
            showViewportStatusMessage(colorManaged->warningMessage, 7000);
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
        updateDirtyUi();
    });
    watcher->setFuture(QtConcurrent::run([path]() {
        return imageCodecRegistry().readImage(path);
    }));
}


int MainWindow::tabIndexForDocument(const DocumentContainer* container,
                                    const SmartObjectDocId& docId) const
{
    if (!container || docId.isEmpty())
        return -1;
    for (int i = 0; i < static_cast<int>(m_tabs.size()); ++i) {
        if (m_tabs[i].container.get() == container && m_tabs[i].docId == docId)
            return i;
    }
    return -1;
}

int MainWindow::flatIndexOfNodeIn(const Document* doc, const LayerTreeNode* node)
{
    if (!doc || !node)
        return -1;
    const auto flat = doc->flatten();
    const auto it = std::find(flat.begin(), flat.end(), node);
    return it == flat.end() ? -1 : static_cast<int>(it - flat.begin());
}

void MainWindow::showProgress(const QString& title, const QString& message, bool cancelable)
{
    if (!m_progressDialog) {
        m_progressDialog = new ProgressDialog(this);
        connect(m_progressDialog, &ProgressDialog::cancelRequested,
                this, &MainWindow::handleProgressCancel);
    }

    m_progressDialog->setWindowTitle(title.isEmpty() ? tr("Progress") : title);
    m_progressDialog->setMessage(message);
    m_progressDialog->setCancelable(cancelable);
    m_progressDialog->setProgressValue(-1);
    m_progressDialog->show();
    m_progressDialog->raise();
    m_progressDialog->activateWindow();
}

void MainWindow::beginProgressDelayed(const QString& title, const QString& message, bool cancelable)
{
    m_progressActive = true;
    m_pendingProgressTitle = title;
    m_pendingProgressMessage = message;
    m_pendingProgressCancelable = cancelable;

    QApplication::setOverrideCursor(Qt::BusyCursor);

    if (!m_progressShowTimer) {
        m_progressShowTimer = new QTimer(this);
        m_progressShowTimer->setSingleShot(true);
        connect(m_progressShowTimer, &QTimer::timeout, this, [this]() {
            if (m_progressActive)
                showProgress(m_pendingProgressTitle, m_pendingProgressMessage,
                             m_pendingProgressCancelable);
        });
    }

    if (m_progressDialog)
        m_progressDialog->hide();
    m_progressShowTimer->start(220);
}

void MainWindow::setProgress(int value)
{
    if (m_progressDialog && m_progressDialog->isVisible())
        m_progressDialog->setProgressValue(value);
}

void MainWindow::setMessage(const QString& message)
{
    m_pendingProgressMessage = message;
    if (m_progressDialog && m_progressDialog->isVisible())
        m_progressDialog->setMessage(message);
}

void MainWindow::closeProgress()
{
    m_progressActive = false;
    m_activeProgressJobId = 0;
    m_progressController.clear();
    if (m_progressShowTimer)
        m_progressShowTimer->stop();
    if (m_progressDialog)
        m_progressDialog->hide();
    QApplication::restoreOverrideCursor();
}

bool MainWindow::wasCanceled() const
{
    return m_progressDialog && m_progressDialog->wasCanceled();
}

void MainWindow::handleProgressCancel()
{
    if (m_activeProgressJobId != 0 && m_progressController)
        m_progressController->cancelLongOperation(m_activeProgressJobId);
}

void MainWindow::onSaveFile()
{
    saveProjectForTab(m_activeTabIndex, false);
}

void MainWindow::onSaveAsFile()
{
    saveProjectForTab(m_activeTabIndex, true);
}

bool MainWindow::saveProjectForTab(int index, bool saveAs)
{
    if (index < 0 || index >= static_cast<int>(m_tabs.size()))
        return false;
    if (!m_tabs[index].document)
        return false;

    // Ctrl+S in a content tab does NOT write the project to disk: it COMMITS
    // the tab's isolated working copy into the embedded Smart Object, updates
    // every instance and marks the project as needing a save. Saving the
    // contents and writing the project are two different acts. Writing the
    // whole .hburn here would also flush unrelated edits the user made in the
    // main document and had not chosen to save yet.
    if (m_tabs[index].container
        && m_tabs[index].docId != m_tabs[index].container->rootId()) {
        if (!saveAs)
            return commitEmbeddedContent(index);
        // Save As from a content tab still means "write the project somewhere
        // else" — the container is the only thing there is a file for, and
        // writing the contents alone is Convert to Linked. But the file has to
        // match what the user is looking at, so the isolated edits are
        // committed first instead of being silently left out of the copy.
        if (m_tabs[index].isDirty && !commitEmbeddedContent(index))
            return false;
    }

    // Save is a CONTAINER operation, not a document one: a .hburn holds the root
    // document plus every embedded Smart Object document, and one file has one
    // save path. The path/dirty bookkeeping belongs to the root tab — the tab
    // that owns the file name.
    const int targetIndex = rootTabIndexForContainer(m_tabs[index].container.get(), index);
    auto& tab = m_tabs[targetIndex];
    const auto container = tab.container;

    QString path = tab.currentProjectPath;
    const bool choosingNewPath = saveAs || path.isEmpty();
    if (choosingNewPath) {
        QString suggested = tab.name;
        if (!suggested.endsWith(".hburn", Qt::CaseInsensitive))
            suggested += ".hburn";
        path = QFileDialog::getSaveFileName(
            this, tr("Save Project As"), suggested,
            tr("Hazor Burn (*.hburn)"));
        if (path.isEmpty())
            return false;
        if (!path.endsWith(".hburn", Qt::CaseInsensitive))
            path += ".hburn";
    }

    // Linked Smart Object paths are stored relative to the .hburn that holds
    // them, so writing the project somewhere else has to rewrite them BEFORE
    // the save — otherwise the file goes out with links resolved against a
    // location it no longer has. Not an undo step: it preserves the exact same
    // references, expressed from the file's new home.
    if (container && choosingNewPath)
        smartobject::rebaseLinkedPaths(*container, path);

    beginProgressDelayed(tr("Progress"), tr("Saving Document"), false);

    QFutureWatcher<QPair<bool, QString>> watcher;
    QEventLoop loop;
    connect(&watcher, &QFutureWatcher<QPair<bool, QString>>::finished,
            &loop, &QEventLoop::quit);
    // The container is captured by shared_ptr so the worker cannot outlive it.
    watcher.setFuture(QtConcurrent::run(
        [container, doc = tab.document.get(), path]() {
        QString err;
        const bool ok = container
            ? ProjectFileService::saveContainer(*container, path, &err)
            : ProjectFileService::saveProject(*doc, path, &err);
        return QPair<bool, QString>(ok, err);
    }));
    loop.exec();

    const auto result = watcher.result();
    closeProgress();

    if (!result.first) {
        AppMessageDialog::warning(this, tr("Save Project"),
            result.second.isEmpty() ? tr("Failed to save project.") : result.second);
        return false;
    }

    // Re-key the registry before anything else: after a Save As the container is
    // reachable at the new path and must no longer answer to the old one.
    if (container)
        ContainerRegistry::instance().registerContainer(container, path);

    tab.currentProjectPath = path;
    tab.name = QFileInfo(path).fileName();
    tab.isDirty = false;
    if (choosingNewPath) {
        tab.sourcePath = QFileInfo(path).absoluteFilePath();
        RecentFilesManager::instance()->addFile(path);
    }
    // Other tabs of the same container were written along with it — but NOT a
    // content tab with uncommitted edits: those live in a working copy the save
    // deliberately did not pick up, so its asterisk has to stay. What reached
    // the disk is everything that had been committed.
    for (auto& other : m_tabs) {
        if (other.container != container)
            continue;
        if (other.isDirty && other.docId != container->rootId())
            continue;
        other.isDirty = false;
    }
    updateDirtyUi();

    if (m_homeWorkspace)
        m_homeWorkspace->storeDocumentThumbnail(path, tab.document.get());

    // A project that other open projects LINK to just changed on disk. Their
    // instances have to re-render, and each of them is then unsaved in its own
    // right: the cached render is part of a .hburn, so a dependent's file no
    // longer matches what is in memory. Their files are deliberately NOT
    // written — only the project the user asked to save was.
    scheduleSmartObjectRefresh();
    return true;
}

bool MainWindow::commitEmbeddedContent(int index)
{
    if (index < 0 || index >= static_cast<int>(m_tabs.size()))
        return false;
    auto& tab = m_tabs[index];
    if (!tab.container || !tab.controller)
        return false;

    // Nothing to commit is not a failure, and it must not mark the project
    // unsaved: Ctrl+S on an untouched content tab would otherwise make the
    // whole .hburn look edited for no reason.
    if (!tab.isDirty) {
        showViewportStatusMessage(tr("Smart Object contents are already up to date."), 2000);
        return true;
    }

    // THIS is where the content tab's isolated working copy becomes the
    // project's content: it is copied into the stored document, every instance
    // of it re-renders, and the project starts differing from its file. The
    // commit is driven by the container's ROOT controller — one cascade owner
    // per file, whichever tab asked (see flushSmartObjectRefresh).
    const SmartObjectDocId docId = tab.docId;
    const auto container = tab.container;
    auto* root = rootControllerForContainer(container.get());
    if (!root || !root->commitSmartObjectEditSession(docId)) {
        AppMessageDialog::warning(this, tr("Smart Object"),
            tr("This Smart Object's contents could not be committed: its document "
               "is no longer part of the project."));
        return false;
    }

    tab.isDirty = false;                    // the content is committed
    markContainerRootDirty(container);      // the .hburn is not written yet
    updateDirtyUi();
    showViewportStatusMessage(
        tr("Smart Object contents updated. Save the project to write them to disk."),
        3000);
    return true;
}

void MainWindow::markContainerRootDirty(const std::shared_ptr<DocumentContainer>& container)
{
    if (!container)
        return;
    const int rootTab = tabIndexForDocument(container.get(), container->rootId());
    if (rootTab < 0 || m_tabs[rootTab].isDirty)
        return;
    m_tabs[rootTab].isDirty = true;
    updateDirtyUi();
}

int MainWindow::rootTabIndexForContainer(const DocumentContainer* container,
                                         int fallbackIndex) const
{
    if (!container)
        return fallbackIndex;
    const int rootTab = tabIndexForDocument(container, container->rootId());
    return rootTab >= 0 ? rootTab : fallbackIndex;
}

bool MainWindow::ensureTabCanBeDiscardedOrSaved(int index)
{
    if (index < 0 || index >= static_cast<int>(m_tabs.size()))
        return true;
    auto& tab = m_tabs[index];
    if (!tab.isDirty)
        return true;

    // A tab editing a Smart Object's contents edits a working copy that lives
    // only as long as the tab, so closing it DOES discard uncommitted work —
    // and the prompt's "Save" means "commit into the Smart Object", not "write
    // the file". Before isolation there was nothing to ask here; now there is.
    const bool isContentTab = tab.container && tab.docId != tab.container->rootId();

    const QString displayName = isContentTab
        ? tab.name
        : (tab.currentProjectPath.isEmpty() ? tab.name
                                            : QFileInfo(tab.currentProjectPath).fileName());

    const QList<AppMessageDialog::ButtonSpec> buttons = {
        { isContentTab ? tr("Commit") : tr("Save"), QMessageBox::AcceptRole },
        { tr("Discard"), QMessageBox::DestructiveRole },
        { tr("Cancel"), QMessageBox::RejectRole },
    };
    const int clicked = AppMessageDialog::choice(
        this, tr("Unsaved Changes"),
        isContentTab
            ? tr("The Smart Object contents \"%1\" have changes that are not in "
                 "the project yet.").arg(displayName)
            : tr("The project \"%1\" has unsaved changes.").arg(displayName),
        AppMessageDialog::Icon::Warning, buttons, /*defaultIndex=*/0,
        isContentTab ? tr("Do you want to commit them to the Smart Object?")
                     : tr("Do you want to save your changes?"));

    if (clicked == 0)
        return saveProjectForTab(index, false);
    if (clicked == 1)
        return true;
    return false;
}

void MainWindow::markActiveTabDirty(bool dirty)
{
    if (m_activeTabIndex < 0 || m_activeTabIndex >= static_cast<int>(m_tabs.size()))
        return;
    auto& tab = m_tabs[m_activeTabIndex];
    bool changed = tab.isDirty != dirty;
    tab.isDirty = dirty;

    // The dirty mark stops HERE, deliberately: a content tab edits an isolated
    // working copy, so the project it belongs to still matches its file. What
    // marks the project unsaved is the commit (commitEmbeddedContent), not the
    // edit — and the content tab's own asterisk is what says "these changes are
    // not in the project yet". Closing the tab with the mark set prompts, so
    // nothing is lost silently.

    if (changed)
        updateDirtyUi();
}

QString MainWindow::documentFileName(const DocumentTab& tab) const
{
    QString name;
    if (!tab.currentProjectPath.isEmpty())
        name = QFileInfo(tab.currentProjectPath).fileName();
    else if (!tab.sourcePath.isEmpty())
        name = QFileInfo(tab.sourcePath).fileName();
    else if (!tab.name.isEmpty())
        name = tab.name;
    else if (tab.document)
        name = tab.document->name;
    return name.isEmpty() ? tr("Untitled") : name;
}

QString MainWindow::documentTabTitle(const DocumentTab& tab) const
{
    const QString fileName = documentFileName(tab);
    if (!tab.document)
        return tab.isDirty ? fileName + QStringLiteral(" *") : fileName;

    const Document& document = *tab.document;
    const float zoom = std::isfinite(document.zoomTarget)
        ? document.zoomTarget : document.zoom;

    QString layerName;
    if (const auto* node = document.activeNode()) {
        layerName = node->name;
        if (layerName.isEmpty() && node->layer)
            layerName = node->layer->name;
    }

    QString details = layerName;
    if (tab.controller && tab.controller->isEditingMask()) {
        details = details.isEmpty()
            ? tr("Layer Mask")
            : QStringLiteral("%1, %2").arg(details, tr("Layer Mask"));
    }

    QString title = QStringLiteral("%1 @ %2%")
        .arg(fileName, formattedZoomPercent(zoom));
    if (!details.isEmpty())
        title += QStringLiteral(" (%1)").arg(details);
    if (tab.isDirty)
        title += QStringLiteral(" *");
    return title;
}

void MainWindow::updateDirtyUi()
{
    // EVERY tab's label is refreshed, not just the active one. A change can now
    // reach a project the user is not looking at — committing a Smart Object's
    // contents marks the main document unsaved, and saving a linked file marks
    // the projects that display it unsaved — and an asterisk that only appears
    // once you switch to the tab is an asterisk nobody sees in time.
    QString activeTitle = tr("Hazor Burn");

    for (int i = 0; i < static_cast<int>(m_tabs.size()); ++i) {
        const auto& tab = m_tabs[i];
        const QString fullTabTitle = documentTabTitle(tab);
        const int tabWidgetIndex = tabWidgetIndexForDocument(i);
        if (tabWidgetIndex < m_tabWidget->count()) {
            if (m_tabWidget->tabText(tabWidgetIndex) != fullTabTitle)
                m_tabWidget->setTabText(tabWidgetIndex, fullTabTitle);
            if (m_tabWidget->tabToolTip(tabWidgetIndex) != fullTabTitle)
                m_tabWidget->setTabToolTip(tabWidgetIndex, fullTabTitle);
        }
        if (i == m_activeTabIndex) {
            const QString windowDocumentName = documentFileName(tab)
                + (tab.isDirty ? QStringLiteral(" *") : QString());
            activeTitle = QStringLiteral("%1 - Hazor Burn").arg(windowDocumentName);
        }
    }

    setWindowTitle(activeTitle);
}

bool MainWindow::loadProjectAsNewTab(const QString& path)
{
    // Through the registry, never ProjectFileService directly: one container per
    // physical file for the whole application. Opening a .hburn that a Linked
    // Smart Object already pulled in adopts that same container instead of
    // building a second Document for the same bytes (see ContainerRegistry.hpp).
    QString error;
    auto container = ContainerRegistry::instance().open(path, &error);
    if (!container || !container->rootDocument()) {
        AppMessageDialog::warning(this, tr("Open Project"),
            error.isEmpty() ? tr("Invalid project file.") : error);
        return false;
    }

    // A second tab for the same (container, document) would give one Document
    // two CommandHistories and two dirty flags. Reactivate instead — the same
    // rule "Edit Contents" follows for an already-open Smart Object document.
    const int existingTab = tabIndexForDocument(container.get(), container->rootId());
    if (existingTab >= 0) {
        m_tabWidget->setCurrentIndex(tabWidgetIndexForDocument(existingTab));
        RecentFilesManager::instance()->addFile(path);
        return true;
    }

    return adoptContainerAsNewTab(container, QFileInfo(path).fileName(), path);
}

bool MainWindow::openBundledProjectAsNewTab(const QString& resourcePath)
{
    // Load directly via ProjectFileService rather than ContainerRegistry:
    // bundled projects live in read-only Qt resources (":/..."), so they must
    // not be registered as writable files on disk or added to Recent Files.
    // Clearing the container path ensures Save prompts via Save As.
    const ContainerLoadResult loaded = ProjectFileService::loadContainer(resourcePath);
    if (!loaded.ok || !loaded.container || !loaded.container->rootDocument()) {
        AppMessageDialog::warning(this, tr("Open Project"),
            loaded.error.isEmpty() ? tr("Invalid project file.") : loaded.error);
        return false;
    }

    loaded.container->setPath(QString());
    return adoptContainerAsNewTab(loaded.container, QFileInfo(resourcePath).fileName(), QString());
}

bool MainWindow::adoptContainerAsNewTab(
    const std::shared_ptr<DocumentContainer>& container,
    const QString& tabName,
    const QString& path)
{
    // The loaded document is adopted as-is — no clone of the layer tree. The
    // previous code cloned it because loadProject() handed back loose roots the
    // tab had to copy into its own Document; documentFromJson() now builds the
    // real Document, and cloning it here would detach the tab from the
    // container that has to save it.
    auto& tab = createTabForDocument(tabName, container, container->rootId());
    if (!tab.document || !tab.controller)
        return false;

    // NOTE: masks live in the layer's base-pixel space anchored by maskOrigin
    // (see Layer::maskTargetBounds / DocumentCompositor), and ProjectFileService
    // round-trips them exactly. No post-load mask resizing here: a stale
    // "migrate to canvas-sized" pass used to warp every sub-canvas mask up to the
    // document size, which corrupted correctly-saved layer-space masks (the
    // renderer still sampled them at layer size, so the mask shrank on reload).

    if (!path.isEmpty()) {
        tab.currentProjectPath = path;
        tab.sourcePath = QFileInfo(path).absoluteFilePath();
        RecentFilesManager::instance()->addFile(path);
    }
    tab.name = tabName;
    tab.isDirty = false;
    m_activeTabIndex = documentIndexForTabWidget(m_tabWidget->currentIndex());
    m_doc = tab.document.get();
    m_ctrl = tab.controller.get();
    m_canvas = tab.canvas;
    m_canvas->syncLayersToGpu();
    m_canvas->update();
    refreshLayerPanel();
    refreshPropertiesPanel();
    refreshHistoryPanel();
    updateLayerMenuState();
    updateStatusFromDocument();
    updateDirtyUi();
    if (!path.isEmpty() && m_homeWorkspace)
        m_homeWorkspace->storeDocumentThumbnail(path, tab.document.get());
    // Validates every Smart Object reference in the file (so a Linked target
    // that moved gets its broken badge) and re-renders only the genuinely stale
    // ones — a persisted render is trusted.
    tab.controller->refreshAllSmartObjectInstances(/*afterLoad=*/true);
    return true;
}

int MainWindow::openProjectFiles(const QStringList& files)
{
    int opened = 0;
    for (const QString& path : files) {
        if (!path.endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive))
            continue;
        if (!QFileInfo(path).isFile()) {
            AppMessageDialog::warning(this, tr("Open Project"),
                tr("File not found:\n%1").arg(path));
            continue;
        }
        if (loadProjectAsNewTab(path))
            ++opened;
    }
    if (opened > 0)
        raise();
    return opened;
}

// The raster DPI this object will actually be burned at: the first enabled
// Image Raster operation that references it, or OperationParams' own default
// when nothing does yet. The dialog previews on that grid, so a preview of an
// unassigned image is still the preview of the default operation.
static double rasterDpiForObject(const Document* doc, ObjectId id)
{
    if (!doc) return OperationParams{}.dpi;
    for (const Operation& op : doc->operations) {
        if (!op.enabled) continue;
        if (op.mode != OperationMode::ImageRaster)
            continue;
        for (const ObjectRef& ref : op.objects) {
            if (ref.id == id && op.params.dpi > 0.0)
                return op.params.dpi;
        }
    }
    return OperationParams{}.dpi;
}

// §C.3's "assign on creation": an imported image is something the user
// intends to BURN, so it arrives already attached to an Engrave/Image Raster
// operation instead of sitting unreferenced until they notice. Used to be
// gated on the (now-removed) Prepare/Burn view mode; with no Design/Prepare/
// Burn distinction left in the UI, every import takes this path.
void MainWindow::assignImportedImageToOperation()
{
    if (!m_ctrl || !m_doc)
        return;
    const LayerTreeNode* node = m_doc->activeNode();
    if (!node || !node->layer || node->baseRenderImageSize().isEmpty())
        return;

    // Reuse the first Image Raster operation rather than adding one per
    // import: a sheet of photos burned the same way is one operation, and
    // splitting it would also split the execution order for no reason.
    OperationId target = kInvalidOperationId;
    for (const Operation& op : m_doc->operations) {
        if (op.mode == OperationMode::ImageRaster) { target = op.id; break; }
    }
    if (target == kInvalidOperationId) {
        const MachineId machineId = m_machineController ? m_machineController->profile().id : kInvalidMachineId;
        target = m_ctrl->createOperation(OperationProcess::Engrave,
                                         OperationMode::ImageRaster, tr("Image"), machineId);
    }
    if (target == kInvalidOperationId)
        return;
    m_ctrl->assignObjectsToOperation(target, {m_doc->activeFlatIndex});
}

void MainWindow::openImagePrepareDialog(int flatIndex)
{
    if (!m_ctrl || !m_doc)
        return;
    LayerTreeNode* node = m_doc->nodeAt(flatIndex);
    if (!node || !node->layer || node->layer->isTextLayer() || node->layer->isShapeLayer()
        || node->baseRenderImageSize().isEmpty()) {
        AppMessageDialog::warning(this, tr("Prepare Image for Engraving"),
            tr("Select an image layer first. Text and vector objects are cut from their "
               "outlines, not engraved from pixels."));
        return;
    }
    // Same last line of defence as the assignment entry point: the preparation
    // is stored against the object's stable id, so it has to have one.
    if (node->id == kInvalidObjectId)
        node->id = m_doc->allocateObjectId();

    ImageEditDialog dialog(*node, m_doc->size, m_doc->resolutionDpi,
                           rasterDpiForObject(m_doc, node->id), this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_ctrl->applyImagePreparation(node->id, dialog.adjustments(), dialog.rasterProcess());
    if (m_canvas) {
        m_canvas->syncLayersToGpu();
        m_canvas->update();
    }
    refreshLayerPanel();
    refreshPropertiesPanel();
}

void MainWindow::prepareActiveImageForEngraving()
{
    if (!m_doc)
        return;
    openImagePrepareDialog(m_doc->activeFlatIndex);
}

// Trace Image.
//
// The same entry conditions as Prepare Image -- one image object, by flat
// index, with a stable id minted before anything is stored against it -- and
// the same shape: the dialog edits nothing, and one controller call turns what
// it hands back into objects in a single history step.
void MainWindow::openImageTraceDialog(int flatIndex)
{
    if (!m_ctrl || !m_doc)
        return;
    LayerTreeNode* node = m_doc->nodeAt(flatIndex);
    if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer
        || node->layer->isTextLayer() || node->layer->isShapeLayer()
        || node->baseRenderImageSize().isEmpty()) {
        AppMessageDialog::warning(this, tr("Trace Image"),
            tr("Select an image layer first. Text and vector objects are already "
               "outlines — there is nothing in them to trace."));
        return;
    }
    // The traced paths are placed against the object's stable id, so it has to
    // have one before the dialog opens.
    if (node->id == kInvalidObjectId)
        node->id = m_doc->allocateObjectId();
    const ObjectId sourceId = node->id;

    ImageTraceDialog dialog(*node, this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    QString error;
    if (!m_ctrl->importTracedPaths(sourceId, dialog.sourceRectPx(),
                                   dialog.shapes(), &error)) {
        AppMessageDialog::warning(this, tr("Trace Image"),
            error.isEmpty() ? tr("Tracing produced no outlines.") : error);
        return;
    }
    if (m_canvas) {
        m_canvas->syncLayersToGpu();
        m_canvas->update();
    }
    refreshLayersUi();
}

void MainWindow::traceActiveImage()
{
    if (!m_doc)
        return;
    openImageTraceDialog(m_doc->activeFlatIndex);
}

void MainWindow::prepareOperationImage(OperationId operationId)
{
    if (!m_doc)
        return;
    const Operation* operation = nullptr;
    for (const Operation& op : m_doc->operations) {
        if (op.id == operationId) { operation = &op; break; }
    }
    if (!operation)
        return;

    // The first image object the operation references. An operation may carry
    // several, and each keeps its own preparation (D1) -- there is no "the"
    // image, so the card opens the first and the Layers panel reaches the rest.
    const std::vector<LayerTreeNode*> flat = m_doc->flatten();
    for (const ObjectRef& ref : operation->objects) {
        for (std::size_t i = 0; i < flat.size(); ++i) {
            const LayerTreeNode* node = flat[i];
            if (!node || node->id != ref.id || !node->layer) continue;
            if (node->layer->isTextLayer() || node->layer->isShapeLayer()) continue;
            if (node->baseRenderImageSize().isEmpty()) continue;
            openImagePrepareDialog(static_cast<int>(i));
            return;
        }
    }
    AppMessageDialog::warning(this, tr("Prepare Image for Engraving"),
        tr("This operation has no image object assigned to it yet."));
}

void MainWindow::onImportImage()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import Image"), {},
        imageCodecRegistry().openFileFilter());
    if (path.isEmpty()) return;

    beginProgressDelayed(tr("Progress"), tr("Importing Image"), false);
    auto* watcher = new QFutureWatcher<ImageLoadResult>(this);
    connect(watcher, &QFutureWatcher<ImageLoadResult>::finished, this, [this, watcher, path]() {
        const ImageLoadResult loaded = watcher->result();
        watcher->deleteLater();
        closeProgress();

        if (!loaded.ok) {
            AppMessageDialog::warning(this, tr("Could Not Import Image"), loaded.errorMessage);
            return;
        }

        OpenColorPolicyContext colorContext =
            ColorManagementService::instance().defaultOpenContext(path);
        if (m_doc) {
            colorContext.workingSpace = m_doc->colorProfile().isValid()
                ? m_doc->colorProfile()
                : ColorProfile::sRgb();
            colorContext.mismatchPolicy = ProfileMismatchPolicy::ConvertToWorkingSpace;
        }
        std::optional<ColorManagedOpenResult> colorManaged =
            prepareImageForOpenWithDialogs(this, loaded.image, colorContext);
        if (!colorManaged)
            return;

        QImage img = convertDocumentImageToQImage(colorManaged->image).convertToFormat(QImage::Format_RGBA8888);
        if (img.isNull()) {
            AppMessageDialog::warning(this, tr("Could Not Import Image"),
                tr("The image was decoded but could not be converted for the current document pipeline."));
            return;
        }

        if (!m_ctrl || !m_doc) {
            auto& tab = createTab(QFileInfo(path).fileName(), img.size());
            if (m_ctrl && m_doc) {
                m_doc->setColorProfile(colorManaged->finalDocumentProfile);
                m_doc->setProfileSource(colorManaged->finalDocumentProfile.source());
                m_ctrl->importImage(std::move(img), QFileInfo(path).completeBaseName());
                tab.isDirty = false;
                tab.currentProjectPath.clear();
                refreshLayerPanel();
                refreshPropertiesPanel();
                updateStatusFromDocument();
                if (!colorManaged->warningMessage.isEmpty())
                    showViewportStatusMessage(colorManaged->warningMessage, 7000);
                updateLayerMenuState();
            }
            return;
        }

        m_ctrl->importImage(std::move(img), QFileInfo(path).completeBaseName());
        assignImportedImageToOperation();
        if (m_canvas) m_canvas->syncLayersToGpu();
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
        if (!colorManaged->warningMessage.isEmpty())
            showViewportStatusMessage(colorManaged->warningMessage, 7000);
    });
    watcher->setFuture(QtConcurrent::run([path]() {
        return imageCodecRegistry().readImage(path);
    }));
}

void MainWindow::onEditDocument()
{
    if (!m_doc) return;

    m_tabWidget->setUpdatesEnabled(false);
    NewDocumentDialog dlg(this, NewDocumentDialog::Mode::Edit);

    DocumentSettings s;
    s.name = m_doc->name;
    s.width = static_cast<double>(m_doc->size.width());
    s.height = static_cast<double>(m_doc->size.height());
    s.unit = "px";
    s.resolution = static_cast<int>(std::round(m_doc->resolutionDpi));
    s.resolutionUnit = "Pixels/Inch";
    s.colorMode = documentColorModeSetting(m_doc->colorMode, m_doc->bitDepth);
    s.background = "White";
    s.backgroundColor = Qt::white;
    s.colorManaged = m_doc->isColorManaged();
    s.colorProfileKind = m_doc->colorProfile().kind();

    dlg.setSettings(s);

    if (dlg.exec() != QDialog::Accepted) {
        m_tabWidget->setUpdatesEnabled(true);
        return;
    }
    m_tabWidget->setUpdatesEnabled(true);

    s = dlg.settings();

    auto toInches = [](double v, const QString& u) -> double {
        if (u.startsWith("Inch") || u.startsWith("in")) return v;
        if (u.startsWith("cm"))   return v / 2.54;
        if (u.startsWith("mm"))   return v / 25.4;
        if (u.startsWith("px"))   return v;
        return v;
    };

    double ppi = (s.resolutionUnit.startsWith("Pixels/cm"))
                     ? s.resolution * 2.54
                     : s.resolution;

    QSizeF physicalMm;
    int wPx, hPx;
    if (s.unit.startsWith("px")) {
        wPx = static_cast<int>(std::round(s.width));
        hPx = static_cast<int>(std::round(s.height));
    } else {
        physicalMm = QSizeF(toInches(s.width, s.unit) * units::kMmPerInch,
                            toInches(s.height, s.unit) * units::kMmPerInch);
        wPx = static_cast<int>(std::round(toInches(s.width, s.unit) * ppi));
        hPx = static_cast<int>(std::round(toInches(s.height, s.unit) * ppi));
    }
    QSize newSize(std::max(1, wPx), std::max(1, hPx));

    const QString newColorMode = documentColorModeFromSetting(s.colorMode);
    const int newBitDepth = documentBitDepthFromSetting(s.colorMode);
    const bool metadataChanged = m_doc->name != s.name
        || !qFuzzyCompare(m_doc->resolutionDpi, ppi)
        || m_doc->colorMode != newColorMode
        || m_doc->bitDepth != newBitDepth;

    m_doc->name = s.name;
    if (m_activeTabIndex >= 0
        && m_activeTabIndex < static_cast<int>(m_tabs.size())
        && m_tabs[m_activeTabIndex].currentProjectPath.isEmpty()
        && m_tabs[m_activeTabIndex].sourcePath.isEmpty()) {
        m_tabs[m_activeTabIndex].name = s.name;
    }
    m_doc->resolutionDpi = ppi;
    m_doc->colorMode = newColorMode;
    m_doc->bitDepth = newBitDepth;

    if (m_ctrl && m_doc->size != newSize)
        m_ctrl->resizeDocument(newSize);
    else if (m_canvas)
        m_canvas->update();

    // Last, so it wins over the resize: resizeDocument() re-derives the
    // physical extent from the new pixel grid, and a size the user stated in
    // mm/cm/in is exact where that round trip is not (Document::physicalSizeMm
    // explains the rounding). A size given in px states no physical extent, so
    // there the derived value is the right answer.
    if (!physicalMm.isEmpty())
        m_doc->physicalSizeMm = physicalMm;
    else
        m_doc->syncPhysicalSizeFromPixels();

    // Apply a colour-profile change as an Assign (changes interpretation, not
    // pixels — undoable), consistent with Edit > Assign Profile.
    const ColorProfile targetProfile = s.colorManaged
        ? ColorProfile::fromKind(s.colorProfileKind)
        : ColorProfile::invalid();
    const bool profileChanged = (s.colorManaged != m_doc->isColorManaged())
        || (s.colorManaged && !targetProfile.equivalentTo(m_doc->colorProfile()));
    if (profileChanged && m_ctrl) {
        auto cmd = std::make_unique<AssignProfileCommand>(m_doc, targetProfile);
        cmd->execute();
        m_ctrl->pushCommand(std::move(cmd));
        if (m_canvas)
            m_canvas->update();
    }

    refreshLayerPanel();
    refreshPropertiesPanel();
    updateStatusFromDocument();
    if (metadataChanged)
        markActiveTabDirty(true);
    updateDirtyUi();
}

void MainWindow::onAddLayer()
{
    if (!m_ctrl) return;

    if (!m_doc->size.isValid() || m_doc->size.isNull())
        m_doc->size = QSize(1024, 768);
    m_ctrl->newLayer();
    m_canvas->syncLayersToGpu();
    refreshPropertiesPanel();
}

void MainWindow::refreshLayersUi()
{
    if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
    refreshLayerPanel();
    refreshPropertiesPanel();
    updateLayerMenuState();
}

void MainWindow::groupSelectedLayers()
{
    if (!m_ctrl) return;
    // groupSelectedNodes(), not newGroup(): the latter creates an EMPTY group
    // when nothing is selected and silently skips selected groups (so nesting
    // was impossible), and it spent several history entries on one action.
    if (m_ctrl->canGroupSelection())
        m_ctrl->groupSelectedNodes();
    else
        m_ctrl->newGroup();   // nothing selected: an empty group is the ask
    refreshLayersUi();
}

void MainWindow::moveSelectionOutOfGroup()
{
    if (!m_ctrl) return;
    m_ctrl->moveSelectedNodesOutOfGroup();
    refreshLayersUi();
}

void MainWindow::ungroupSelectedLayers()
{
    if (!m_ctrl) return;
    m_ctrl->ungroupSelectedNodes();
    refreshLayersUi();
}

void MainWindow::arrangeActiveLayer(int kind)
{
    if (!m_ctrl || !m_doc) return;
    // Reorders each selected node within its OWN parent.
    //
    // The previous implementation moved the active node by FLAT index, which
    // conflates two different things: a flat index step can cross a group
    // boundary, so "Send to Back" on a layer inside a group used to push it
    // out of that group and down the root stack. Stacking order is a sibling
    // relationship; reorderSelectedNodes treats it as one, and it acts on the
    // whole selection rather than only the active node.
    using OrderCommand = ImageController::OrderCommand;
    switch (kind) {
    case 0: m_ctrl->reorderSelectedNodes(OrderCommand::BringForward); break;
    case 1: m_ctrl->reorderSelectedNodes(OrderCommand::SendBackward); break;
    case 2: m_ctrl->reorderSelectedNodes(OrderCommand::BringToFront); break;
    case 3: m_ctrl->reorderSelectedNodes(OrderCommand::SendToBack);   break;
    default: return;
    }
    refreshLayersUi();
}

// ── Path operations ─────────────────────────────────────────────────────────

// The ONE place the duplicate check becomes a conversation with the user, so
// the Path menu, the context toolbar and the post-import check cannot drift
// apart on wording or on what they offer.
//
// The number the dialog states is the number that gets deleted: the question
// and the removal collect candidates the same way
// (ImageController::findDuplicatePaths / removeDuplicatePaths) and the dialog
// is modal, so nothing can touch the document in between.
void MainWindow::deleteDuplicatePaths(DuplicatePrompt prompt)
{
    if (!m_ctrl || !m_doc) return;

    const ImageController::DuplicatePathReport report = m_ctrl->findDuplicatePaths();
    if (report.isEmpty()) {
        // Only the explicit gesture gets an answer. An import that was clean
        // says nothing at all: the user asked to open a file, not to be told
        // about a problem it does not have.
        if (prompt == DuplicatePrompt::Never)
            showViewportStatusMessage(tr("No duplicate paths found."), 3000);
        return;
    }

    if (prompt == DuplicatePrompt::Always) {
        // Asked rather than done, because this runs on an import the user
        // never asked to have modified -- and because coincident contours are
        // occasionally deliberate (a second pass at a different power, set up
        // in whatever program wrote the file). The default is the harmless
        // button, the same rule AppMessageDialog::confirm() follows.
        const QList<AppMessageDialog::ButtonSpec> buttons = {
            {tr("Delete Duplicates"), QMessageBox::AcceptRole},
            {tr("Keep Them"),         QMessageBox::RejectRole},
        };
        const int answer = AppMessageDialog::choice(
            this, tr("Duplicate Paths"),
            tr("%n path(s) in this file sit exactly on top of another path.",
               nullptr, report.duplicateObjects),
            AppMessageDialog::Icon::Question, buttons, /*defaultIndex=*/1,
            tr("A doubled contour is cut twice — the same line burned over "
               "again, which scorches the edge and doubles that cut's time. "
               "Delete the copies, keeping one of each?"));
        if (answer != 0)
            return;
    }

    const int removed = m_ctrl->removeDuplicatePaths();
    if (removed <= 0) {
        showViewportStatusMessage(tr("No duplicate paths were removed."), 3000);
        return;
    }
    refreshLayersUi();
    showViewportStatusMessage(tr("Removed %n duplicate path(s).", nullptr, removed),
                              4000);
}

void MainWindow::runPathOperation(PathOperation op)
{
    if (!m_ctrl) return;
    switch (op) {
    case PathOperation::Combine:      m_ctrl->combineSelectedPaths();    break;
    case PathOperation::BreakApart:   m_ctrl->breakApartSelectedPaths(); break;
    case PathOperation::Union:
        m_ctrl->applyBooleanOperation(pathops::BooleanOp::Union);        break;
    case PathOperation::Difference:
        m_ctrl->applyBooleanOperation(pathops::BooleanOp::Difference);   break;
    case PathOperation::Intersection:
        m_ctrl->applyBooleanOperation(pathops::BooleanOp::Intersection); break;
    case PathOperation::Exclusion:
        m_ctrl->applyBooleanOperation(pathops::BooleanOp::Exclusion);    break;
    case PathOperation::Offset:       openOffsetShapesDialog();          return;
    case PathOperation::Division:     m_ctrl->divideSelectedPaths();     break;
    case PathOperation::Cut:          m_ctrl->cutSelectedPaths();        break;
    case PathOperation::Reverse:      m_ctrl->reverseSelectedPaths();    break;
    case PathOperation::ObjectToPath: m_ctrl->convertSelectionToPaths(); break;
    case PathOperation::DeleteDuplicates:
        // Reports its own outcome, so it leaves the shared refreshLayersUi()
        // tail below to run as usual.
        deleteDuplicatePaths(DuplicatePrompt::Never);
        break;
    }
    if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
    refreshLayersUi();
}

// Offset Shapes.
//
// Modeless and Qt::Tool, the same shape onNewFile() uses for the New Document
// dialog: MainWindow is frameless with a title bar of its own, so a modal
// QDialog comes up as an undecorated panel pinned over the canvas -- it cannot
// be dragged aside, and it covers the artwork whose new outline the user is
// trying to judge. As a real window it can be moved off the work, and the
// canvas stays live underneath so panning and zooming still answer.
//
// The preview is drawn by the canvas overlay and lives nowhere in the
// document, so every way out of the dialog -- Apply, Cancel, closing the
// window -- only has to take the overlay down.
void MainWindow::refreshOffsetShapesPreview()
{
    auto* dlg = qobject_cast<OffsetShapesDialog*>(m_offsetShapesDlg.data());
    if (!dlg || !m_ctrl || !m_canvas) return;
    const pathops::OffsetResult offset = m_ctrl->previewSelectedPathOffset(dlg->params());
    std::vector<VectorPath> paths = offset.outward;
    paths.insert(paths.end(), offset.inward.begin(), offset.inward.end());
    m_canvas->setGeometryPreview(paths);
}

void MainWindow::openOffsetShapesDialog()
{
    if (!m_ctrl) return;
    if (m_offsetShapesDlg) {
        m_offsetShapesDlg->raise();
        m_offsetShapesDlg->activateWindow();
        return;
    }
    if (!m_ctrl->canOffsetSelection()) {
        showViewportStatusMessage(tr("Select at least one shape to offset."), 4000);
        return;
    }
    // All three modeless dialogs share CanvasView's geometry preview slot.
    if (m_arrayDlg)
        m_arrayDlg->close();
    if (m_testGridDlg)
        m_testGridDlg->close();

    auto* dlg = new OffsetShapesDialog(this);
    m_offsetShapesDlg = dlg;
    dlg->setWindowFlags(dlg->windowFlags() | Qt::Tool);
    dlg->setAttribute(Qt::WA_DeleteOnClose);

    const QPointer<CanvasView> previewCanvas = m_canvas;
    const QPointer<ImageController> targetCtrl = m_ctrl;
    const auto hookDocumentSignals = [this, dlg, targetCtrl]() {
        if (!targetCtrl) return;
        // The window is modeless, so the selection or artwork can change
        // underneath it. Scoped to `dlg` so closing tears the hooks down.
        connect(targetCtrl, &ImageController::selectionChanged, dlg,
                [this]() { refreshOffsetShapesPreview(); });
        connect(targetCtrl, &ImageController::imageChanged, dlg,
                [this]() { refreshOffsetShapesPreview(); });
    };

    connect(dlg, &OffsetShapesDialog::paramsChanged,
            this, &MainWindow::refreshOffsetShapesPreview);
    hookDocumentSignals();
    connect(dlg, &OffsetShapesDialog::applyRequested, this,
            [this, dlg, targetCtrl, hookDocumentSignals]() {
        if (!m_ctrl || m_ctrl != targetCtrl) {
            dlg->reject();
            return;
        }
        // Stop following selection/image changes BEFORE applying: inserting or
        // replacing selects the new outline, which would otherwise trigger a
        // wasted preview recompute on the result right before closing.
        QObject::disconnect(m_ctrl, &ImageController::selectionChanged, dlg, nullptr);
        QObject::disconnect(m_ctrl, &ImageController::imageChanged, dlg, nullptr);

        ImageController::OffsetRequest request;
        request.params = dlg->params();
        request.deleteOriginals = dlg->deleteOriginals();
        if (m_ctrl->offsetSelectedPaths(request)) {
            if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
            refreshLayersUi();
            dlg->accept();
        } else {
            // Keep the dialog open so the user can adjust the distance instead
            // of reopening from scratch.
            hookDocumentSignals();
        }
    });
    // Covers Cancel, Apply and the window's own close button alike -- always
    // clears the specific canvas that hosted the preview, even across tab
    // switches.
    connect(dlg, &QObject::destroyed, this, [previewCanvas]() {
        if (previewCanvas) previewCanvas->clearGeometryPreview();
    });

    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    refreshOffsetShapesPreview();
}

// Array, from the Helpers panel. Same shape as the Offset dialog above -- a
// modeless Qt::Tool window with a canvas overlay for the preview -- because the
// judgement being made is the same kind: a number typed against artwork that
// has to stay visible while it is typed.
void MainWindow::refreshArrayPreview()
{
    auto* dlg = qobject_cast<ArrayDialog*>(m_arrayDlg.data());
    if (!dlg || !m_ctrl || !m_canvas) return;
    const objarray::Params params = dlg->params();
    // The dialog asks for a quantity; the controller is the only side that
    // knows the selection's size and the sheet it has to fit on, so the plan
    // comes back from there and the dialog reports what it says.
    dlg->setPlan(m_ctrl->previewSelectedObjectArray(params));
    m_canvas->setGeometryPreview(m_ctrl->objectArrayPreviewPaths(params));
}

void MainWindow::openArrayDialog()
{
    if (!m_ctrl) return;
    if (m_arrayDlg) {
        m_arrayDlg->raise();
        m_arrayDlg->activateWindow();
        return;
    }
    if (!m_ctrl->canArraySelection()) {
        showViewportStatusMessage(tr("Select a part to repeat."), 4000);
        return;
    }
    // All three modeless dialogs share CanvasView's geometry preview slot.
    if (m_offsetShapesDlg)
        m_offsetShapesDlg->close();
    if (m_testGridDlg)
        m_testGridDlg->close();

    auto* dlg = new ArrayDialog(this);
    m_arrayDlg = dlg;
    dlg->setWindowFlags(dlg->windowFlags() | Qt::Tool);
    dlg->setAttribute(Qt::WA_DeleteOnClose);

    const QPointer<CanvasView> previewCanvas = m_canvas;
    const QPointer<ImageController> targetCtrl = m_ctrl;
    const auto hookDocumentSignals = [this, dlg, targetCtrl]() {
        if (!targetCtrl) return;
        // The window is modeless, so the selection or artwork (move/resize) can
        // change underneath it. Scoped to `dlg` so closing tears the hooks down.
        connect(targetCtrl, &ImageController::selectionChanged, dlg,
                [this]() { refreshArrayPreview(); });
        connect(targetCtrl, &ImageController::imageChanged, dlg,
                [this]() { refreshArrayPreview(); });
    };

    connect(dlg, &ArrayDialog::paramsChanged,
            this, &MainWindow::refreshArrayPreview);
    hookDocumentSignals();
    connect(dlg, &ArrayDialog::applyRequested, this,
            [this, dlg, targetCtrl, hookDocumentSignals]() {
        if (!m_ctrl || m_ctrl != targetCtrl) {
            dlg->reject();
            return;
        }
        // Stop following selection/image changes BEFORE applying. The array
        // selects its own result, so the hooks above would fire mid-apply and
        // rebuild the overlay against a selection that is now the whole
        // finished sheet — measuring a cell the size of the array and asking
        // for N copies of THAT.
        QObject::disconnect(m_ctrl, &ImageController::selectionChanged, dlg, nullptr);
        QObject::disconnect(m_ctrl, &ImageController::imageChanged, dlg, nullptr);

        ImageController::ArrayRequest request;
        request.params = dlg->params();
        const int copies = m_ctrl->arraySelectedObjects(request);
        if (copies > 0) {
            if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
            refreshLayersUi();
            showViewportStatusMessage(
                tr("Array: %1 copies added.").arg(copies), 4000);
            dlg->accept();
        } else {
            // Keep the dialog open so the user can adjust quantity/spacing or
            // reposition the part instead of reopening from scratch.
            hookDocumentSignals();
            refreshArrayPreview();
        }
    });
    // Covers Cancel, Apply and the window's own close button alike -- always
    // clears the specific canvas that hosted the preview, even across tab
    // switches.
    connect(dlg, &QObject::destroyed, this, [previewCanvas]() {
        if (previewCanvas) previewCanvas->clearGeometryPreview();
    });

    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    refreshArrayPreview();
}

// Material Test, from the Helpers panel. Same modeless-window +
// canvas-overlay shape as Array and Offset Shapes above, but there is no
// selection driving the preview -- the generator creates its own artwork --
// so only imageChanged (a sheet resize) is worth following, not selection.
void MainWindow::refreshTestGridPreview()
{
    auto* dlg = qobject_cast<TestGridDialog*>(m_testGridDlg.data());
    if (!dlg || !m_ctrl || !m_canvas) return;
    const testgrid::Params params = dlg->params();
    // The dialog asks for a layout; the controller is the only side that
    // knows the sheet it has to fit on, so the plan comes back from there.
    dlg->setPlan(m_ctrl->previewTestGrid(params));
    m_canvas->setGeometryPreview(m_ctrl->testGridPreviewPaths(params));
}

void MainWindow::openTestGridDialog()
{
    if (!m_ctrl) return;
    if (m_testGridDlg) {
        m_testGridDlg->raise();
        m_testGridDlg->activateWindow();
        return;
    }
    // All three modeless dialogs share CanvasView's geometry preview slot.
    if (m_arrayDlg)
        m_arrayDlg->close();
    if (m_offsetShapesDlg)
        m_offsetShapesDlg->close();

    // Seeded like ImageController::createOperation() seeds a new Engrave
    // operation: the calculated preset for (machine, material) when both are
    // known, a safe non-zero fallback otherwise -- there is no existing
    // operation here to read defaults from instead.
    const MachineId machineId = m_machineController ? m_machineController->profile().id
                                                     : kInvalidMachineId;
    OperationParams engraveSeed;
    engraveSeed.speedMmPerSec = 100.0;
    engraveSeed.power01 = 0.5;
    engraveSeed.passes = 1;
    engraveSeed.dpi = 254.0;
    if (m_doc && m_doc->materialId != kInvalidMaterialId && machineId != kInvalidMachineId) {
        if (const auto preset = RuntimePresetService::instance().startingPresetFor(
                machineId, m_doc->materialId, OperationProcess::Engrave)) {
            engraveSeed = preset->params;
        }
    }
    const std::optional<double> maxSpeed = m_machineController
        ? m_machineController->effectiveMaxSpeedMmPerSec() : std::nullopt;

    // Labels are always Engrave (ImageController::generateTestGrid()), so
    // they share the same seed as the base parameters.
    auto* dlg = new TestGridDialog(engraveSeed, engraveSeed, maxSpeed, this);
    m_testGridDlg = dlg;
    dlg->setWindowFlags(dlg->windowFlags() | Qt::Tool);
    dlg->setAttribute(Qt::WA_DeleteOnClose);

    const QPointer<CanvasView> previewCanvas = m_canvas;
    const QPointer<ImageController> targetCtrl = m_ctrl;
    const auto hookDocumentSignals = [this, dlg, targetCtrl]() {
        if (!targetCtrl) return;
        // The window is modeless, so the sheet can be resized underneath it.
        connect(targetCtrl, &ImageController::imageChanged, dlg,
                [this]() { refreshTestGridPreview(); });
    };

    connect(dlg, &TestGridDialog::paramsChanged,
            this, &MainWindow::refreshTestGridPreview);
    hookDocumentSignals();
    connect(dlg, &TestGridDialog::applyRequested, this,
            [this, dlg, targetCtrl, hookDocumentSignals]() {
        if (!m_ctrl || m_ctrl != targetCtrl) {
            dlg->reject();
            return;
        }
        QObject::disconnect(m_ctrl, &ImageController::imageChanged, dlg, nullptr);

        ImageController::TestGridRequest request;
        request.params = dlg->params();
        request.cellProcess = dlg->cellProcess();
        request.cellMode = dlg->cellMode();
        request.baseParams = dlg->baseParams();
        request.materialId = m_doc ? m_doc->materialId : kInvalidMaterialId;
        request.labelMode = dlg->labelMode();
        request.labelParams = dlg->labelParams();
        const int cells = m_ctrl->generateTestGrid(request);
        if (cells > 0) {
            if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
            refreshLayersUi();
            showViewportStatusMessage(
                tr("Material Test: %1 cells created.").arg(cells), 4000);
            dlg->accept();
        } else {
            // Keep the dialog open so the user can adjust the layout instead
            // of reopening from scratch.
            hookDocumentSignals();
            refreshTestGridPreview();
        }
    });
    // Covers Cancel, Apply and the window's own close button alike -- always
    // clears the specific canvas that hosted the preview, even across tab
    // switches.
    connect(dlg, &QObject::destroyed, this, [previewCanvas]() {
        if (previewCanvas) previewCanvas->clearGeometryPreview();
    });

    dlg->show();
    dlg->raise();
    dlg->activateWindow();
    refreshTestGridPreview();
}

void MainWindow::onImportVectorFile()
{
    if (!m_ctrl || !m_doc) return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import Vector"), QString(),
        vectorImportManager().openFileFilter());
    if (path.isEmpty()) return;

    QString error;
    if (!m_ctrl->importVectorDocument(path, &error)) {
        AppMessageDialog::warning(this, tr("Import Vector"),
                                  error.isEmpty() ? tr("The file could not be imported.")
                                                  : error);
        return;
    }
    // Checked here rather than inside the importer: the import is one history
    // step and the cleanup is another, so the user can keep the import and
    // undo only the deletion. The import leaves its own nodes selected, which
    // is what scopes the check to the file that just arrived.
    deleteDuplicatePaths(DuplicatePrompt::Always);
    refreshLayersUi();
}

void MainWindow::onExportSvg()
{
    if (!m_doc) return;
    QString path = QFileDialog::getSaveFileName(
        this, tr("Export SVG"),
        m_doc->name.isEmpty() ? QStringLiteral("untitled.svg")
                              : m_doc->name + QStringLiteral(".svg"),
        tr("SVG files (*.svg)"));
    if (path.isEmpty()) return;
    // The GTK/native dialogs do not all add the filter's suffix, and a file
    // written without one reopens as "unknown type" in every other tool.
    if (!path.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive))
        path += QStringLiteral(".svg");

    QString error;
    if (!svgio::exportDocument(*m_doc, path, &error)) {
        AppMessageDialog::warning(this, tr("Export SVG"),
                                  error.isEmpty() ? tr("The SVG could not be written.")
                                                  : error);
    }
}

void MainWindow::runObjectCommand(int command)
{
    if (!m_ctrl) return;
    using ObjectCommand = ToolOptionsBar::ObjectCommand;
    using DistributeMode = ImageController::DistributeMode;

    // Alignment stays on CanvasView (it already owns the Properties panel's
    // Align bar and the canvas-vs-selection target rule); everything else is a
    // controller operation. One dispatcher so the context toolbar, the Path
    // menu and the layer panel's context menu cannot drift apart.
    auto align = [this](int type) {
        if (!m_canvas) return;
        switch (type) {
        case 0: m_canvas->alignLeft();    break;
        case 1: m_canvas->alignCenterH(); break;
        case 2: m_canvas->alignRight();   break;
        case 3: m_canvas->alignTop();     break;
        case 4: m_canvas->alignMiddleV(); break;
        case 5: m_canvas->alignBottom();  break;
        }
    };

    switch (static_cast<ObjectCommand>(command)) {
    case ObjectCommand::Group:         groupSelectedLayers();   return;
    case ObjectCommand::Ungroup:       ungroupSelectedLayers(); return;
    case ObjectCommand::BringToFront:  arrangeActiveLayer(2);   return;
    case ObjectCommand::BringForward:  arrangeActiveLayer(0);   return;
    case ObjectCommand::SendBackward:  arrangeActiveLayer(1);   return;
    case ObjectCommand::SendToBack:    arrangeActiveLayer(3);   return;
    case ObjectCommand::AlignLeft:     align(0); return;
    case ObjectCommand::AlignCenterH:  align(1); return;
    case ObjectCommand::AlignRight:    align(2); return;
    case ObjectCommand::AlignTop:      align(3); return;
    case ObjectCommand::AlignMiddleV:  align(4); return;
    case ObjectCommand::AlignBottom:   align(5); return;
    case ObjectCommand::DistributeHCentres:
        m_ctrl->distributeSelectedNodes(DistributeMode::HorizontalCentres); break;
    case ObjectCommand::DistributeVCentres:
        m_ctrl->distributeSelectedNodes(DistributeMode::VerticalCentres); break;
    case ObjectCommand::DistributeHGaps:
        m_ctrl->distributeSelectedNodes(DistributeMode::HorizontalGaps); break;
    case ObjectCommand::DistributeVGaps:
        m_ctrl->distributeSelectedNodes(DistributeMode::VerticalGaps); break;
    case ObjectCommand::FlipHorizontal: onMenuFlipHorizontal(); return;
    case ObjectCommand::FlipVertical:   onMenuFlipVertical();   return;
    case ObjectCommand::PathCombine:
        runPathOperation(PathOperation::Combine); return;
    case ObjectCommand::PathBreakApart:
        runPathOperation(PathOperation::BreakApart); return;
    case ObjectCommand::PathUnion:
        runPathOperation(PathOperation::Union); return;
    case ObjectCommand::PathDifference:
        runPathOperation(PathOperation::Difference); return;
    case ObjectCommand::PathIntersection:
        runPathOperation(PathOperation::Intersection); return;
    case ObjectCommand::PathExclusion:
        runPathOperation(PathOperation::Exclusion); return;
    case ObjectCommand::PathDivision:
        runPathOperation(PathOperation::Division); return;
    case ObjectCommand::PathCut:
        runPathOperation(PathOperation::Cut); return;
    case ObjectCommand::PathReverse:
        runPathOperation(PathOperation::Reverse); return;
    case ObjectCommand::PathObjectToPath:
        runPathOperation(PathOperation::ObjectToPath); return;
    case ObjectCommand::PathDeleteDuplicates:
        runPathOperation(PathOperation::DeleteDuplicates); return;
    }
    refreshLayersUi();
}

void MainWindow::updatePathMenuState()
{
    // The Helpers panel asks the same "what can this selection do" question,
    // so it refreshes from the same point rather than carrying its own set of
    // call sites. Ahead of the guard below because it does not depend on the
    // Path menu having been built yet.
    if (m_helpersPanel)
        m_helpersPanel->setSelectionState(m_ctrl && m_ctrl->canArraySelection(),
                                          m_ctrl && m_ctrl->canOffsetSelection(),
                                          m_ctrl != nullptr);
    // The Helpers menu asks the same question for its own two non-shared
    // entries (Offset Shapes is m_pathOffsetAction, gated below).
    if (m_helpersArrayAction)
        m_helpersArrayAction->setEnabled(m_ctrl && m_ctrl->canArraySelection());
    if (m_helpersMaterialTestAction)
        m_helpersMaterialTestAction->setEnabled(m_ctrl != nullptr);

    if (!m_ctrl || !m_pathCombineAction) return;
    // Enabled exactly when the selection can satisfy the operation, counted
    // the same way the operations themselves collect operands — so a greyed
    // entry always means "this selection cannot do that", never a stale guess.
    const int paths = m_ctrl->selectedVectorPathCount();
    const bool twoOrMore = paths >= 2;
    m_pathCombineAction->setEnabled(twoOrMore);
    m_pathUnionAction->setEnabled(twoOrMore);
    m_pathDifferenceAction->setEnabled(twoOrMore);
    m_pathIntersectionAction->setEnabled(twoOrMore);
    m_pathExclusionAction->setEnabled(twoOrMore);
    // One shape is enough here: growing a single outline into a body is the
    // whole point, so gating this on `twoOrMore` would grey it out in its most
    // common use.
    if (m_pathOffsetAction)
        m_pathOffsetAction->setEnabled(m_ctrl->canOffsetSelection());
    m_pathDivisionAction->setEnabled(twoOrMore);
    m_pathCutAction->setEnabled(twoOrMore);
    m_pathBreakApartAction->setEnabled(m_ctrl->canBreakApartSelection());
    m_pathReverseAction->setEnabled(paths >= 1);
    m_pathObjectToPathAction->setEnabled(m_ctrl->canConvertSelectionToPaths());
    if (m_pathDeleteDuplicatesAction) {
        // The only entry here NOT gated on the selection: with nothing
        // selected this one answers for the whole document, so gating it on
        // `paths` would grey out exactly the case it is most used in.
        m_pathDeleteDuplicatesAction->setEnabled(
            m_ctrl->duplicateCandidateCount() >= 2);
    }
}

void MainWindow::toggleActiveClipping()
{
    if (!m_ctrl || !m_doc) return;
    auto* node = m_doc->activeNode();
    if (!node) return;

    // Two mechanisms share this one command, because the user is asking for one
    // thing ("clip this to the layer below") and the model stores it differently
    // per node type:
    //  - a Layer node carries a `clipped` flag and the compositors read the base
    //    layer's alpha straight off its sibling (LayerTreeNode::isClippedLayer);
    //  - an Adjustment node clips by BECOMING its host layer's child, which is
    //    Single Layer Mode and is handled below.
    if (node->type == LayerTreeNode::Type::Layer && node->layer) {
        std::vector<int> indices(m_doc->selectedFlatIndices.begin(),
                                 m_doc->selectedFlatIndices.end());
        if (indices.empty() && m_doc->activeFlatIndex >= 0)
            indices.push_back(m_doc->activeFlatIndex);
        m_ctrl->toggleClippingMask(indices);
        refreshLayersUi();
        return;
    }

    // "Single-Layer-Mode" here is a parent relationship: a clipped adjustment is
    // a child of its host Layer. The toggle moves the active adjustment between
    // the host's child list and the normal stack (both ops push an atomic
    // LayerTreeStateCommand).
    if (!node->isAdjustmentLayer()) return;
    const int adjIdx = m_doc->activeFlatIndex;
    const auto flat = m_doc->flatten();
    if (node->parent && node->parent->type == LayerTreeNode::Type::Layer) {
        // Release: re-insert into the stack just above the former host layer.
        int parentIdx = -1;
        for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
            if (flat[i] == node->parent) { parentIdx = i; break; }
        }
        if (parentIdx >= 0)
            m_ctrl->moveAdjustmentToStack(adjIdx, parentIdx);
    } else {
        // Clip: attach to the first raster/text/shape Layer below it.
        int targetIdx = -1;
        for (int i = adjIdx + 1; i < static_cast<int>(flat.size()); ++i) {
            if (flat[i] && flat[i]->type == LayerTreeNode::Type::Layer && flat[i]->layer) {
                targetIdx = i;
                break;
            }
        }
        if (targetIdx >= 0)
            m_ctrl->moveAdjustmentToLayer(adjIdx, targetIdx);
    }
    refreshLayersUi();
}

void MainWindow::onRemoveLayer(int index)
{
    if (!m_ctrl) return;
    m_ctrl->removeNode(index);
    m_canvas->syncLayersToGpu();
    m_canvas->update();
    refreshPropertiesPanel();
}

void MainWindow::onActiveLayerChanged(int index)
{
    if (!m_doc || !m_canvas || !m_ctrl) return;

    if (index >= 0 && index < m_doc->flatCount()) {
        m_ctrl->setActiveNode(index);
        m_canvas->update();
        refreshPropertiesPanel();

        auto* node = m_doc->nodeAt(index);
        syncTextOptionsBar(node);
        syncShapeOptionsBar(node);
    }
    updateDistortControls();
}

bool MainWindow::syncTextOptionsBar(LayerTreeNode* node)
{
    if (!m_toolBar || !node || !node->layer || !node->layer->textData)
        return false;

    auto& td = *node->layer->textData;
    if (!td.spans.empty()) {
        const auto& s = td.spans.back();
        QFont f(s.fontFamily);
        f.setPixelSize(static_cast<int>(s.fontSize));
        f.setBold(s.bold);
        f.setItalic(s.italic);
        m_toolBar->setTextFont(f);
        m_toolBar->setTextSize(static_cast<int>(s.fontSize));
        m_toolBar->setTextBold(s.bold);
        m_toolBar->setTextItalic(s.italic);
        m_toolBar->setTextUnderline(s.underline);
        m_toolBar->setTextStrikethrough(s.strikethrough);
        m_toolBar->setTextColor(s.color);
        m_toolBar->setTextTracking(s.letterSpacing);
    }
    m_toolBar->setTextLeading(td.lineSpacing);
    m_toolBar->setTextAlign(static_cast<int>(td.align));
    return true;
}

bool MainWindow::syncShapeOptionsBar(LayerTreeNode* node)
{
    if (!m_toolBar || !m_canvas || !m_doc) return false;
    if (!node || !node->layer || !node->layer->shapeData) return false;

    const ShapeData& sd = *node->layer->shapeData;
    const double docW = static_cast<double>(std::max(1, m_doc->size.width()));
    const int type = shapeToolTypeForPreset(sd.metadata.presetId);
    // strokeWidth and cornerRadius are stored normalised (px = normalised * docW
    // * 0.5); mirror the forward conversion used by the shape signal handlers.
    const double cornerRadiusNorm =
        sd.metadata.parameters.value(QStringLiteral("cornerRadius")).toDouble();
    const int strokePx = qRound(sd.style.strokeWidth * docW * 0.5);
    const int radiusPx = qRound(cornerRadiusNorm * docW * 0.5);
    int sides = 6;
    if (sd.metadata.presetId == QLatin1String("polygon"))
        sides = sd.metadata.parameters.value(QStringLiteral("sides"), 6).toInt();
    else if (sd.metadata.presetId == QLatin1String("star"))
        sides = sd.metadata.parameters.value(QStringLiteral("points"), 6).toInt();
    const float opacity = std::clamp(node->opacity, 0.0f, 1.0f);

    m_toolBar->setShapeType(type);
    if (m_toolsPanel)
        m_toolsPanel->setActiveShapeType(type);
    m_toolBar->setShapeFillColor(sd.style.fillColor);
    m_toolBar->setShapeFillEnabled(sd.style.fillEnabled);
    m_toolBar->setShapeStrokeColor(sd.style.strokeColor);
    m_toolBar->setShapeStrokeEnabled(sd.style.strokeEnabled);
    m_toolBar->setShapeStrokeWidth(strokePx);
    m_toolBar->setShapeCornerRadius(radiusPx);
    m_toolBar->setShapeSides(sides);
    refreshShapeTransformFields(node);

    // Sync the canvas shape-tool defaults so a subsequently drawn shape inherits
    // the selected layer's style.
    m_canvas->setShapeType(type);
    m_canvas->setShapeFillColor(sd.style.fillColor);
    m_canvas->setShapeFillEnabled(sd.style.fillEnabled);
    m_canvas->setShapeStrokeColor(sd.style.strokeColor);
    m_canvas->setShapeStrokeEnabled(sd.style.strokeEnabled);
    m_canvas->setShapeStrokeWidth(static_cast<float>(sd.style.strokeWidth));
    m_canvas->setShapeOpacity(opacity);
    m_canvas->setShapeAntiAlias(sd.style.antiAlias);
    m_canvas->setShapeCornerRadius(static_cast<float>(cornerRadiusNorm));
    m_canvas->setShapeSides(sides);
    return true;
}

void MainWindow::applyMoveOptionsPage()
{
    if (!m_toolBar) return;
    if (m_canvas && m_canvas->isFreeTransformActive()) {
        refreshTransformOptionsBar();
        m_toolBar->showTransformOptions(true);
        return;
    }
    // Selection never changes the primary Move context. Shape parameters are
    // exposed only for the explicit edit session entered by double click.
    if (m_objectEditContext == ObjectEditContext::Shape && m_doc) {
        auto* node = m_doc->nodeById(m_objectEditId);
        if (node && node == m_doc->activeNode()
            && m_doc->selectedFlatIndices.size() <= 1
            && syncShapeOptionsBar(node)) {
            m_toolBar->setTool(static_cast<int>(CanvasView::Tool::Shape));
            return;
        }
        m_objectEditContext = ObjectEditContext::None;
        m_objectEditId = kInvalidObjectId;
    }
    m_toolBar->setTool(static_cast<int>(CanvasView::Tool::Move));
}

void MainWindow::enterObjectEditMode(int flatIndex, int textCharIndex)
{
    if (!m_doc || !m_ctrl || !m_canvas || !m_toolBar)
        return;
    auto* node = m_doc->nodeAt(flatIndex);
    if (!node || !node->layer)
        return;

    exitObjectEditMode();
    m_ctrl->setActiveNode(flatIndex);

    if (node->layer->isTextLayer()) {
        syncTextOptionsBar(node);
        m_objectEditContext = ObjectEditContext::Text;
        m_objectEditId = node->id;
        if (!m_canvas->beginTextLayerEdit(flatIndex, textCharIndex,
                                          textCharIndex >= 0)) {
            m_objectEditContext = ObjectEditContext::None;
            m_objectEditId = kInvalidObjectId;
            applyMoveOptionsPage();
        }
    } else if (node->layer->isShapeLayer()) {
        m_objectEditContext = ObjectEditContext::Shape;
        m_objectEditId = node->id;
        syncShapeOptionsBar(node);
        m_toolBar->setTool(static_cast<int>(CanvasView::Tool::Shape));
    }
    updateToolBarLayout();
    updateAlignBarState();
}

bool MainWindow::exitObjectEditMode()
{
    if (m_objectEditContext == ObjectEditContext::None)
        return false;

    const ObjectEditContext previous = m_objectEditContext;
    m_objectEditContext = ObjectEditContext::None;
    m_objectEditId = kInvalidObjectId;

    if (previous == ObjectEditContext::Text && m_canvas
        && m_canvas->isContextualTextEditing()) {
        m_canvas->finishContextualTextEdit();
    } else if (m_canvas && m_canvas->currentTool() == CanvasView::Tool::Move) {
        applyMoveOptionsPage();
        updateToolBarLayout();
        updateAlignBarState();
    }
    return true;
}

void MainWindow::updateDistortControls()
{
    if (!m_toolBar) return;
    // Distort/Perspective live on the Skew tool's options page.
    const bool onSkew = m_canvas
        && m_canvas->currentTool() == CanvasView::Tool::Skew;
    const bool supported = onSkew && m_canvas
        && m_canvas->activeLayerSupportsDistort();
    m_toolBar->setDistortControlsEnabled(supported);
    int activeMode = -1;
    if (m_canvas && m_canvas->isDistortActive())
        activeMode = static_cast<int>(m_canvas->distortMode());
    m_toolBar->setDistortModeActive(activeMode);
    // Reset is available when the active layer actually carries a warp.
    m_toolBar->setDistortResetEnabled(supported && m_canvas
                                      && m_canvas->activeLayerHasDistort());
    // Apply commits the live session and exits edit mode.
    m_toolBar->setDistortApplyEnabled(supported && m_canvas
                                      && m_canvas->isDistortActive());
}

void MainWindow::updateLayerMenuState()
{
    bool hasDoc = (m_doc != nullptr);
    bool hasLayer = hasDoc && m_ctrl && m_ctrl->activeLayer() != nullptr;
    bool hasMultiple = hasDoc && m_doc->flatCount() >= 2;
    // Lock-derived gating mirrors the controller guards so the menu disables what
    // the operation would refuse anyway (locks evaluated only here, not deep in
    // the ops). See LayerTreeNode lock helpers / ImageController::checkDestructiveOp.
    auto* activeNode = (hasDoc && m_ctrl) ? m_doc->activeNode() : nullptr;
    bool isAdjustment = activeNode
        && activeNode->type == LayerTreeNode::Type::Adjustment;
    // Adjustment layers carry a (mask-only) Layer, but have no editable pixels.
    bool isRasterLayer = hasLayer && !isAdjustment
        && !m_ctrl->activeLayer()->isTextLayer()
        && !m_ctrl->activeLayer()->isShapeLayer();

    bool pixelsLocked   = activeNode && activeNode->isPixelEditingLocked();
    bool positionLocked = activeNode && activeNode->isPositionLocked();
    bool fullyLocked    = activeNode && activeNode->isFullyLocked();
    bool canEditPixels      = isRasterLayer && !pixelsLocked;
    bool canTransformPixels = canEditPixels && !positionLocked;
    // Flip H/V is a transform operation for any spatial layer/node, so it is
    // gated on Lock Position rather than Lock Image Pixels. Groups/multi flip
    // "as one area"; see ImageController::flipNodesAsUnit.
    bool isGroupNode = activeNode
        && activeNode->type == LayerTreeNode::Type::Group;
    bool multiSelected = hasDoc && m_doc->selectedFlatIndices.size() > 1;
    bool canFlipLayer = (hasLayer || isGroupNode || multiSelected)
        && !isAdjustment
        && !positionLocked;

    // Merge Down needs a real target: the next Layer sibling below the active
    // node in the SAME container (mergeDownTargetFlat never crosses a group
    // boundary and skips adjustment slots) — a flat-index heuristic gets both
    // of those wrong.
    bool hasMergeDownTarget = hasDoc && m_ctrl
                       && m_doc->activeFlatIndex >= 0
                       && m_ctrl->mergeDownTargetFlat(m_doc->activeFlatIndex) >= 0;
    bool hasMask = hasLayer && m_ctrl->hasLayerMask(m_ctrl->activeLayerIndex());

    m_addLayerAction->setEnabled(hasDoc);
    if (m_newLayerContainerAction)
        m_newLayerContainerAction->setEnabled(hasDoc);
    if (m_adjustmentLayerMenu) m_adjustmentLayerMenu->setEnabled(hasDoc);
    // Adjustment nodes (no pixels) can still be removed/duplicated, hence the
    // node-aware hasLayer test rather than isRasterLayer.
    bool hasNode = hasDoc && activeNode != nullptr;
    m_removeLayerAction->setEnabled((hasLayer || isAdjustment) && !fullyLocked);
    m_duplicateLayerAction->setEnabled(hasLayer || isAdjustment);
    Q_UNUSED(hasNode);
    m_fillLayerAction->setEnabled(canEditPixels);
    if (m_mergeVisibleAction)
        m_mergeVisibleAction->setEnabled(hasLayer && hasMultiple && !m_ctrl->anyFullyLockedVisibleLayer());
    if (m_mergeDownAction)
        m_mergeDownAction->setEnabled(hasMergeDownTarget && !pixelsLocked);
    if (m_mergeLayersAction)
        m_mergeLayersAction->setEnabled(hasLayer && hasMultiple && !m_ctrl->anyFullyLockedVisibleLayer());
    if (m_flattenImageAction)
        m_flattenImageAction->setEnabled(hasDoc && m_ctrl && m_doc->flatCount() >= 1 && !m_ctrl->anyFullyLockedVisibleLayer());
    m_rasterizeLayerAction->setEnabled(hasLayer && !isAdjustment && !pixelsLocked);

    // Clipping Mask: the label states which of the two commands the current
    // selection would run, and the entry is disabled when neither applies (no
    // layer below to clip to, and nothing clipped to release).
    if (m_clippingMaskAction) {
        const int activeIdx = hasDoc ? m_doc->activeFlatIndex : -1;
        const bool clipped  = m_ctrl && m_ctrl->isClippingMask(activeIdx);
        const bool isBase   = m_ctrl && m_ctrl->isClippingMaskBase(activeIdx);
        const bool canClip  = m_ctrl && m_ctrl->canCreateClippingMask(activeIdx);
        // An adjustment keeps the Single-Layer-Mode meaning of this command, so
        // it stays enabled for one whenever a host layer exists below it.
        const bool adjustmentClip = isAdjustment && activeNode
            && (activeNode->parent
                    ? activeNode->parent->type == LayerTreeNode::Type::Layer
                    : hasMultiple);
        m_clippingMaskAction->setText((clipped || isBase)
                                          ? tr("Release &Clipping Mask")
                                          : tr("Create &Clipping Mask"));
        m_clippingMaskAction->setEnabled(clipped || isBase || canClip || adjustmentClip);
    
    // The Path menu and the Selection tool's context controls answer the same
    // question about the same selection, so they refresh here rather than
    // needing their own sets of call sites.
    updatePathMenuState();
    if (m_toolBar && m_ctrl && m_doc) {
        m_toolBar->setObjectContext(
            static_cast<int>(m_doc->selectedFlatIndices.size()),
            m_ctrl->canUngroupSelection(),
            m_ctrl->selectedVectorPathCount(),
            m_ctrl->canBreakApartSelection(),
            m_ctrl->canConvertSelectionToPaths(),
            m_ctrl->duplicateCandidateCount());
    }
}

    // Smart Objects. Per-item gating, not one "is this a Smart Object?" switch:
    // it is what tells the user WHY something is unavailable — Embed Linked
    // greys out on an embedded instance, not on every Smart Object.
    if (m_smartObjectMenu) {
        const auto smartData = (hasDoc && m_ctrl)
            ? m_ctrl->smartObjectDataAt(m_doc->activeFlatIndex) : nullptr;
        const bool isSmartObject = smartData != nullptr;
        const bool isLinked = isSmartObject
            && smartData->mode == SmartObjectStorageMode::Linked;
        const bool isEmbedded = isSmartObject && !isLinked;

        m_smartObjectMenu->setEnabled(hasDoc);
        // Converting a Smart Object into another one is legal — that is how
        // you nest them.
        m_smartObjectConvertAction->setEnabled(
            (hasLayer || isAdjustment || isGroupNode || multiSelected) && !fullyLocked);
        m_smartObjectViaCopyAction->setEnabled(isSmartObject);
        m_smartObjectEditAction->setEnabled(isSmartObject);
        m_smartObjectReplaceAction->setEnabled(isSmartObject && !pixelsLocked);
        // Relink / Update / Embed Linked are Linked-only: embedded content has
        // no file to re-point at and can never be out of date, because editing
        // it invalidates its instances immediately.
        m_smartObjectRelinkAction->setEnabled(isLinked && !pixelsLocked);
        m_smartObjectUpdateAction->setEnabled(isLinked);
        m_smartObjectToEmbeddedAction->setEnabled(isLinked && !pixelsLocked);
        m_smartObjectToLinkedAction->setEnabled(isEmbedded && !pixelsLocked);
    }
    // Place is a File-menu action: it needs an open document and nothing else.
    if (m_smartObjectPlaceEmbeddedAction)
        m_smartObjectPlaceEmbeddedAction->setEnabled(hasDoc);
    if (m_smartObjectPlaceLinkedAction)
        m_smartObjectPlaceLinkedAction->setEnabled(hasDoc);
    if (m_layerStylesAction) m_layerStylesAction->setEnabled(hasLayer && !isAdjustment && !fullyLocked);
    m_layerMaskAddAction->setEnabled(hasLayer && !hasMask && !fullyLocked);
    m_layerMaskRemoveAction->setEnabled(hasLayer && hasMask && !fullyLocked);
    m_layerMaskApplyAction->setEnabled(hasLayer && hasMask && !pixelsLocked);
    m_layerMaskToggleAction->setEnabled(hasLayer && hasMask);
    m_layerMaskFromSelAction->setEnabled(hasLayer && !fullyLocked && m_doc && m_doc->selection.active() && !m_doc->selection.isEmpty());
    m_layerMaskInvertAction->setEnabled(hasLayer && hasMask && !fullyLocked);
    m_layerMaskCopyAction->setEnabled(hasLayer && hasMask);
    m_layerMaskPasteAction->setEnabled(hasLayer && !fullyLocked && m_ctrl && m_ctrl->hasCopiedMask());
    m_layerMaskClearAction->setEnabled(hasLayer && hasMask && !fullyLocked);
    if (hasLayer && hasMask)
        m_layerMaskToggleAction->setText(m_ctrl->isLayerMaskEnabled(m_ctrl->activeLayerIndex())
            ? tr("&Disable Mask") : tr("&Enable Mask"));
    m_flipHorizontalAction->setEnabled(canFlipLayer);
    m_flipVerticalAction->setEnabled(canFlipLayer);
    if (m_resizeLayerAction) m_resizeLayerAction->setEnabled(canTransformPixels);

    if (m_colorAdjAction)   m_colorAdjAction->setEnabled(canEditPixels);
    if (m_gaussianAction)   m_gaussianAction->setEnabled(canEditPixels);
    if (m_medianAction)     m_medianAction->setEnabled(canEditPixels);
    if (m_boxBlurAction)        m_boxBlurAction->setEnabled(canEditPixels);
    if (m_bilateralBlurAction)  m_bilateralBlurAction->setEnabled(canEditPixels);
    if (m_motionBlurAction)     m_motionBlurAction->setEnabled(canEditPixels);
    if (m_radialBlurAction)     m_radialBlurAction->setEnabled(canEditPixels);
    if (m_zoomBlurAction)       m_zoomBlurAction->setEnabled(canEditPixels);
    if (m_sharpenAction)    m_sharpenAction->setEnabled(canEditPixels);
    if (m_posterizeAction)  m_posterizeAction->setEnabled(canEditPixels);
    if (m_thresholdAction)  m_thresholdAction->setEnabled(canEditPixels);
    if (m_edgesAction)      m_edgesAction->setEnabled(canEditPixels);
    if (m_grayscaleAction)  m_grayscaleAction->setEnabled(canEditPixels);
    if (m_invertAction)     m_invertAction->setEnabled(canEditPixels);
    if (m_noiseAction)      m_noiseAction->setEnabled(canEditPixels);
    if (m_removeBgAction)   m_removeBgAction->setEnabled(canEditPixels);
}

void MainWindow::updateAlignBarState()
{
    if (!m_alignBar) return;

    // Align operates on any transformable entity: a single layer, a single
    // Group (using its aggregate bounds), or a multi-selection (treated as one
    // composite entity). Only a hard position lock disables it.
    bool hasAlignableEntity = false;
    if (m_doc) {
        if (m_doc->selectedFlatIndices.size() > 1) {
            hasAlignableEntity = true;
        } else if (auto* node = m_doc->activeNode()) {
            hasAlignableEntity = node->canTransform()
                && (node->type == LayerTreeNode::Type::Layer
                    || node->type == LayerTreeNode::Type::Group);
        }
    }

    // The Align bar is a shared "auxiliary page" of the options bar shown to the
    // right of the current tool page. Its visibility is governed by its own rule —
    // independent of (and never owned by) any single tool: it appears only when a
    // layout-bearing tool is active (Move / Shape / Text) AND a compatible entity
    // is selected (Group / Text / Shape / Pixel layer, or a multi-selection). This
    // keeps the rule in one place rather than scattered across the individual tools.
    const bool toolAllowsAlign = m_canvas
        && (m_canvas->currentTool() == CanvasView::Tool::Move
            || m_canvas->currentTool() == CanvasView::Tool::Shape
            || m_canvas->currentTool() == CanvasView::Tool::Text);
    const bool showAlignPage = toolAllowsAlign && hasAlignableEntity;

    if (m_toolBar && m_toolBar->setAuxiliaryOptionsVisible(showAlignPage)) {
        // The auxiliary options content changed: refresh the options bar geometry.
        updateToolBarLayout();
    }
    // When shown the entity is alignable by construction, so keep the buttons live.
    m_alignBar->updateButtons(showAlignPage);
}

void MainWindow::onToolSelected(int tool)
{
    clearSelectRefinePreview();
    exitObjectEditMode();
    if (m_canvas)
        m_canvas->setTool(static_cast<CanvasView::Tool>(tool));
    else if (m_toolBar)
        m_toolBar->setTool(tool);

    if (m_toolBar) {
        // Temporarily hidden: AI Remove Tool will be released later.
        // Do not remove the implementation. Only the user-facing UI is disabled.
        /*
        else if (tool == static_cast<int>(CanvasView::Tool::AiRemove) && m_canvas) {
            m_toolBar->setAiToolPageMode(AiToolPageMode::RemoveObject);
            m_toolBar->bindAiRemoveController(m_canvas->aiRemoveController());
        }
        */
        m_toolBar->setVisible(true);
    }
    updateToolBarLayout();
    updateDistortControls();
}


void MainWindow::showCustomShapesPanel()
{
    if (!m_customShapesPanelDock) return;

    if (!m_customShapesPanelFirstShown) {
        m_customShapesPanelFirstShown = true;
        m_customShapesPanelDock->setFloating(true);
        const QSize sz(380, 520);
        m_customShapesPanelDock->resize(sz);
        if (m_toolBar && m_toolBar->customShapesButton()) {
            const QPoint pos = m_toolBar->customShapesButton()->mapToGlobal(
                QPoint(0, m_toolBar->customShapesButton()->height() + 4));
            m_customShapesPanelDock->move(pos);
        } else {
            const QRect host = geometry();
            m_customShapesPanelDock->move(host.center() - QPoint(sz.width() / 2, sz.height() / 2));
        }
    }

    m_customShapesPanelDock->show();
    m_customShapesPanelDock->raise();
    m_customShapesPanelDock->activateWindow();
}

void MainWindow::childEvent(QChildEvent* e)
{
    QMainWindow::childEvent(e);
    // A dock group window being added/removed as a child is the only reliable
    // notification that the dock layout changed in a way that can leave a stray
    // single-dock container (the lone remaining dock emits no QDockWidget
    // signal). Schedule a maintenance pass; it defers past any active drag.
    // Restrict to widget children: non-widget children (e.g. the internal
    // singleShot timer objects) would otherwise reschedule us in a tight loop.
    // if (e && (e->added() || e->removed()) && e->child() && e->child()->isWidgetType())
    //     scheduleDockMaintenance();
}

void MainWindow::scheduleDockMaintenance()
{
    return;
    // Coalesce the burst of signals one drag/close emits into a single pass.
    if (m_dockMaintenanceScheduled || m_inDockMaintenance) return;
    m_dockMaintenanceScheduled = true;
    QTimer::singleShot(0, this, [this]() {
        m_dockMaintenanceScheduled = false;
        dissolveSingleDockGroups();
    });
}

void MainWindow::dissolveSingleDockGroups()
{
    if (m_inDockMaintenance) return;

    // Reorganising dock containers while Qt is mid-drag (a mouse button is held)
    // is exactly what crashed before — wait until the drag settles and retry.
    if (QApplication::mouseButtons() != Qt::NoButton) {
        if (!m_dockMaintenanceScheduled) {
            m_dockMaintenanceScheduled = true;
            QTimer::singleShot(100, this, [this]() {
                m_dockMaintenanceScheduled = false;
                dissolveSingleDockGroups();
            });
        }
        return;
    }

    m_inDockMaintenance = true;

    // ── DIAGNOSTIC: list EVERY QDockWidgetGroupWindow with its dock count, the
    // dock titles, and whether it is visible. Critical question to answer from
    // the log: does a normally-floated single dock ALSO show up
    // as a 1-dock group (i.e. floating is always wrapped under GroupedDragging),
    // or only the split-leftover one?
    int groupCount = 0;
    for (QWidget* w : findChildren<QWidget*>()) {
        if (qstrcmp(w->metaObject()->className(), "QDockWidgetGroupWindow") != 0)
            continue;
        ++groupCount;
        const QList<QDockWidget*> docks = w->findChildren<QDockWidget*>();
        QStringList titles;
        for (QDockWidget* d : docks)
            titles << (d->windowTitle() + (d->isHidden() ? "(hidden)" : ""));
    }

    // When a tab is dragged out of a floating tab group, Qt can leave the lone
    // remaining dock wrapped in a QDockWidgetGroupWindow container (a stray
    // white-bordered frame instead of a plain floating dock). Unwrap any 1-dock
    // group: detach the dock into a normal standalone floating window, which
    // empties the container so Qt drops it. QPointer + re-validate for safety.
    QList<QPointer<QWidget>> singles;
    for (QWidget* w : findChildren<QWidget*>()) {
        if (qstrcmp(w->metaObject()->className(), "QDockWidgetGroupWindow") == 0 &&
            w->findChildren<QDockWidget*>().size() == 1)
            singles.append(w);
    }
    for (const QPointer<QWidget>& wp : singles) {
        QWidget* w = wp.data();
        if (!w) continue;
        const QList<QDockWidget*> docks = w->findChildren<QDockWidget*>();
        if (docks.size() != 1) continue; // state changed since collection
        QDockWidget* d = docks.front();
        const QRect geom = w->geometry();
        const bool wasVisible = !d->isHidden();
        addDockWidget(Qt::RightDockWidgetArea, d); // detach from the group window
        d->setFloating(true);                      // → plain standalone floater
        if (geom.isValid())
            d->setGeometry(geom);                  // keep it where the group was
        if (wasVisible)
            d->show();
    }

    m_inDockMaintenance = false;
}

void MainWindow::resetDockLayout()
{
    if (!m_layersDock) return; // docks not built yet

    // A reset is a change to the *editing* layout, but on the Home tab every
    // editing dock is hidden and showing them below would spill panels over
    // the Home page. Step out of Home mode, lay the default out, then step
    // back in: re-entering snapshots the fresh arrangement for the next
    // document tab and hides the docks again, all within one event loop
    // iteration so nothing is ever painted in between.
    const bool homeActive = m_homeDockMode;
    if (homeActive)
        setHomeDockMode(false);

    // Pull every right-side panel back into the right dock area, docked and
    // visible, so the regrouping below starts from a known state regardless of
    // where the user dragged / floated / closed them. Histogram, Color and
    // Swatches are hidden again after tabification so they only appear when
    // opened from Window.
    const QList<QDockWidget*> panels = {
        m_histogramDock, m_propsDock, m_helpersDock, m_colorDock, m_swatchesDock,
        m_historyDock, m_layersDock
    };
    for (QDockWidget* d : panels) {
        addDockWidget(Qt::RightDockWidgetArea, d);
        d->setFloating(false);
        d->show();
    }

    // Default arrangement: smaller TOP group [Properties | Helpers | History]
    // over the larger BOTTOM group [Layers]. Split first, then tabify into each
    // cell. Histogram, Color and Swatches are kept in this tab group (so they
    // land here when reopened) but start hidden.
    splitDockWidget(m_histogramDock, m_layersDock, Qt::Vertical);
    tabifyDockWidget(m_histogramDock, m_propsDock);
    tabifyDockWidget(m_propsDock, m_helpersDock);
    tabifyDockWidget(m_helpersDock, m_colorDock);
    tabifyDockWidget(m_colorDock, m_swatchesDock);
    tabifyDockWidget(m_swatchesDock, m_historyDock);

    resizeDocks({m_histogramDock, m_layersDock}, {3, 7}, Qt::Vertical);

    // Size the right column to its default width (clamped up to the minimum
    // width on wider screens); otherwise Qt's dock layout sizes it from the
    // panels' sizeHint(), which renders wider than intended.
    constexpr int kDefaultRightDockWidth = 312;
    const int minW = QGuiApplication::primaryScreen()->availableGeometry().width() / 8;
    const int defaultW = qMax(minW, kDefaultRightDockWidth);
    resizeDocks({m_layersDock}, {defaultW}, Qt::Horizontal);

    m_propsDock->raise(); // default active tab per group
    m_layersDock->raise();
    m_histogramDock->hide();
    m_colorDock->hide();
    m_swatchesDock->hide();

    QTimer::singleShot(0, this, [this]() {
        refreshDockTitleBars();

        // tabifyDockWidget() creates new internal QTabBar instances that are
        // not re-polished automatically, so all stylesheet rules are ignored.
        // Force a full re-polish on every tab bar child.
        for (QTabBar* tb : findChildren<QTabBar*>()) {
            tb->style()->unpolish(tb);
            tb->style()->polish(tb);
        }

        const QRect available = screen()->availableGeometry();
        if (!available.contains(frameGeometry()))
            setGeometry(geometry().intersected(available));
    });

    // On-demand floating panels go back to their default hidden+floating state.
    for (QDockWidget* d : { m_customShapesPanelDock }) {
        if (!d) continue;
        addDockWidget(Qt::RightDockWidgetArea, d);
        d->setFloating(true);
        d->hide();
    }

    if (homeActive)
        setHomeDockMode(true);
}

void MainWindow::onTextFontChanged(const QFont& font)
{
    if (m_canvas)
        m_canvas->setTextFont(font);
}

void MainWindow::onTextSizeChanged(int size)
{
    if (m_canvas)
        m_canvas->setTextSize(size);
}

void MainWindow::onTextBoldChanged(bool bold)
{
    if (m_canvas)
        m_canvas->setTextBold(bold);
}

void MainWindow::onTextItalicChanged(bool italic)
{
    if (m_canvas)
        m_canvas->setTextItalic(italic);
}

void MainWindow::onTextUnderlineChanged(bool underline)
{
    if (m_canvas)
        m_canvas->setTextUnderline(underline);
}

void MainWindow::onTextStrikethroughChanged(bool strikethrough)
{
    if (m_canvas)
        m_canvas->setTextStrikethrough(strikethrough);
}

void MainWindow::onTextColorChanged(const QColor& color)
{
    // The text colour control is an explicit instruction to recolour the
    // selected text, so it applies whatever the active tool is — unlike the
    // foreground swatch, which only recolours text under the Move tool (see the
    // ColorEngine::foregroundColorChanged handler). Routing this through the
    // foreground alone used to swallow the change for every other tool, the Text
    // tool itself included.
    if (m_canvas)
        m_canvas->setTextColor(color);
    // Keep the foreground in sync: it is what the next text layer is created with.
    if (m_colorEngine)
        m_colorEngine->setForegroundColor(color);
}

void MainWindow::onTextAlignChanged(int align)
{
    if (m_canvas)
        m_canvas->setTextAlign(align);
}

void MainWindow::onTextTrackingChanged(double tracking)
{
    if (m_canvas)
        m_canvas->setTextTracking(tracking);
}

void MainWindow::onTextLeadingChanged(double leading)
{
    if (m_canvas)
        m_canvas->setTextLeading(leading);
}

void MainWindow::onUndo()
{
    clearSelectRefinePreview();
    if (m_ctrl && m_ctrl->history().canUndo()) {
        m_ctrl->undo();
        m_canvas->syncLayersToGpu();
        m_canvas->update();
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
    }
}

void MainWindow::onRedo()
{
    clearSelectRefinePreview();
    if (m_ctrl && m_ctrl->history().canRedo()) {
        m_ctrl->redo();
        m_canvas->syncLayersToGpu();
        m_canvas->update();
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
    }
}

void MainWindow::openRefineEdgeDialog()
{
    if (!m_ctrl || !m_ctrl->document()) return;
    auto* doc = m_ctrl->document();
    if (!doc->selection.active() || doc->selection.isEmpty()) return;

    // Refine against the document composite: the selection mask is doc-sized,
    // while layer images may be transformed, tiled, or stale.
    QImage srcImage = compositeImage(doc);
    if (srcImage.isNull())
        srcImage = QImage(doc->size, QImage::Format_RGBA8888);

    RefineEdgeDialog dlg(doc->selection.image(), srcImage, this);
    if (dlg.exec() == QDialog::Accepted) {
        QImage before = doc->selection.image().copy();
        bool beforeActive = doc->selection.active();
        doc->selection.setImage(dlg.resultMask().copy());
        doc->selection.setActive(true);
        m_ctrl->history().push(std::make_unique<SelectionCommand>(
            doc, before, doc->selection.image().copy(),
            beforeActive, true, "refine_edge"));
        emit m_ctrl->selectionChanged();
        emit m_ctrl->imageChanged();
    }
}

void MainWindow::clearSelectRefinePreview()
{
    m_selectRefineBaseMask = QImage();
    m_selectRefineBaseActive = false;
    m_selectRefineOp = SelectRefineOp::None;
}

void MainWindow::applySelectRefinePreview(SelectRefineOp op, int value)
{
    if (!m_doc || !m_ctrl || op == SelectRefineOp::None)
        return;
    if (!m_doc->selection.active() || m_doc->selection.isEmpty())
        return;

    if (m_selectRefineBaseMask.isNull()
        || m_selectRefineOp != op
        || m_selectRefineBaseMask.size() != m_doc->selection.image().size()) {
        m_selectRefineBaseMask = m_doc->selection.image().copy();
        m_selectRefineBaseActive = m_doc->selection.active();
        m_selectRefineOp = op;
    }

    QImage before = m_doc->selection.image().copy();
    bool beforeActive = m_doc->selection.active();

    m_doc->selection.setImage(m_selectRefineBaseMask.copy());
    m_doc->selection.setActive(m_selectRefineBaseActive);

    const char* opName = "select_refine";
    switch (op) {
        case SelectRefineOp::Feather: m_doc->selection.feather(static_cast<float>(value)); opName = "select_feather"; break;
        case SelectRefineOp::Grow:    m_doc->selection.grow(value); opName = "select_grow"; break;
        case SelectRefineOp::Shrink:  m_doc->selection.shrink(value); opName = "select_shrink"; break;
        case SelectRefineOp::Border:  m_doc->selection.border(value); opName = "select_border"; break;
        case SelectRefineOp::Smooth:  m_doc->selection.smooth(static_cast<float>(value)); opName = "select_smooth"; break;
        case SelectRefineOp::None: break;
    }
    m_doc->selection.setActive(!m_doc->selection.isEmpty());

    // The agent path (select_feather etc.) is undoable; the toolbar path must
    // be too, or these refines are permanent.
    QImage after = m_doc->selection.image().copy();
    bool afterActive = m_doc->selection.active();
    if (after != before || afterActive != beforeActive) {
        m_ctrl->history().push(std::make_unique<SelectionCommand>(
            m_doc, before, std::move(after),
            beforeActive, afterActive, opName));
    }

    // Re-upload the ants texture without dropping the refine base we just set.
    m_inSelectRefine = true;
    emit m_ctrl->selectionChanged();
    m_inSelectRefine = false;
    emit m_ctrl->imageChanged();
}

void MainWindow::onZoomChanged(float zoom)
{
    if (!m_zoomCombo)
        return;

    m_zoomCombo->setEnabled(m_canvas != nullptr);
    m_zoomCombo->setZoom(zoom);
}

void MainWindow::onMouseCoordChanged(QPointF coord)
{
    m_coordLabel->setText(tr("X: %1  Y: %2")
        .arg(static_cast<int>(coord.x()))
        .arg(static_cast<int>(coord.y())));
}

void MainWindow::updateStatusFromDocument()
{
    if (!m_doc) {
        if (m_zoomCombo) {
            m_zoomCombo->setZoom(1.0f);
            m_zoomCombo->setEnabled(false);
        }
        m_sizeLabel->setText(tr("Size: —"));
        if (m_colorProfileLabel)
            m_colorProfileLabel->setText(tr("Color: —"));
        if (m_proofColorsAction) {
            QSignalBlocker block(m_proofColorsAction);
            m_proofColorsAction->setChecked(false);
            m_proofColorsAction->setEnabled(false);
        }
        updateCamViewButton();
        return;
    }
    if (m_zoomCombo)
        m_zoomCombo->setEnabled(true);
    updateCamViewButton();
    m_sizeLabel->setText(tr("Size: %1×%2")
        .arg(m_doc->size.width())
        .arg(m_doc->size.height()));
    if (m_colorProfileLabel) {
        QString profileText = m_doc->isColorManaged()
            ? m_doc->colorProfile().displayName()
            : tr("Untagged");
        if (m_doc->profileSource() == ColorProfileSource::AssumedByPolicy)
            profileText = tr("%1 (assumed)").arg(profileText);
        QString labelText = tr("Color: %1").arg(profileText);
        QString tip = profileText;
        if (m_doc->softProofEnabled()) {
            const QString proofName = m_doc->softProofSettings().proofProfile.displayName();
            labelText += tr("  •  Proof: %1").arg(proofName);
            tip += tr("\nSoft proofing: %1").arg(proofName);
        }
        m_colorProfileLabel->setText(labelText);
        m_colorProfileLabel->setToolTip(tip);
    }
    // Keep the Proof Colors check state in sync when switching documents/tabs.
    if (m_proofColorsAction) {
        QSignalBlocker block(m_proofColorsAction);
        m_proofColorsAction->setChecked(m_doc->softProofEnabled());
        m_proofColorsAction->setEnabled(true);
    }
    onZoomChanged(m_doc->zoom);
}

void MainWindow::refreshLayerPanel()
{
    if (m_layerPanel)
        m_layerPanel->refresh();
}

namespace {

// Display label for a document in a dialog's document combo.
QString documentComboLabel(const QString& name, bool dirty)
{
    return dirty ? name + QStringLiteral(" *") : name;
}

} // namespace

std::vector<QString> MainWindow::openDocumentLabels() const
{
    std::vector<QString> labels;
    for (const auto& tab : m_tabs)
        labels.push_back(documentComboLabel(tab.name, tab.isDirty));
    return labels;
}

namespace {
// W/H/X/Y/rotation a layer's Transform panel should display, derived from the
// node's VISUAL frame (the same oriented box the canvas draws via
// TransformController::cornersFromNode) — never node->transform directly.
//
// This matters for Shape layers: committing a free transform bakes the rotation
// into the shape geometry and rebuilds node->transform AXIS-ALIGNED around the
// new rotated-AABB raster (see placement::writeNodePlacement's bake).
// Reading node->transform there reports rotation 0 and the bounding-box size, so
// the fields jumped on commit. visualFrameForNode reconstructs the oriented box
// from the geometry, so the values are invariant across the bake and match what
// the user saw mid-gesture.
struct LayerTransformMetrics {
    double wPx = 0.0;
    double hPx = 0.0;
    double xPx = 0.0;
    double yPx = 0.0;
    double rotDeg = 0.0;
};

// The point on a frame's axis-aligned bounding box that the chosen reference
// point names, in canvas NDC. NDC is Y-UP, so the grid's top row is maxY.
QPointF anchorPointOf(const QTransform& frame,
                      PropertiesPanel::TransformAnchor anchor)
{
    const QPolygonF corners = TransformController::cornersFromTransform(frame);
    double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
    for (const QPointF& p : corners) {
        minX = std::min(minX, p.x());
        maxX = std::max(maxX, p.x());
        minY = std::min(minY, p.y());
        maxY = std::max(maxY, p.y());
    }
    const int index = static_cast<int>(anchor);
    const int col = index % 3;
    const int row = index / 3;
    const double x = col == 0 ? minX : (col == 1 ? (minX + maxX) * 0.5 : maxX);
    const double y = row == 0 ? maxY : (row == 1 ? (minY + maxY) * 0.5 : minY);
    return QPointF(x, y);
}

LayerTransformMetrics computeFrameMetrics(const QTransform& frame,
                                          const QSize& docSize,
                                          PropertiesPanel::TransformAnchor anchor)
{
    const double docW = std::max(1, docSize.width());
    const double docH = std::max(1, docSize.height());

    float hw, hh, rotRad;
    QPointF center;
    TransformController::decompose(frame, hw, hh, center, rotRad);

    // X/Y report the REFERENCE POINT, not always the top-left corner, so the
    // numbers describe the same spot the next numeric edit will hold fixed.
    const QPointF anchorNdc = anchorPointOf(frame, anchor);

    // Rotation in the aspect-corrected VISUAL space (metric = document pixel
    // dimensions), the same space the canvas drag-rotate uses. A raw-NDC angle
    // disagrees with what's on screen on non-square documents.
    float vhw, vhh, vrot;
    QPointF vcenter;
    TransformController::decomposeVisual(frame, QPointF(docW, docH),
                                         QSize(1, 1), vhw, vhh, vcenter, vrot);

    LayerTransformMetrics m;
    m.wPx = std::abs(hw) * docW;
    m.hPx = std::abs(hh) * docH;
    m.xPx = (anchorNdc.x() + 1.0) * docW * 0.5;   // reference point, px
    m.yPx = (1.0 - anchorNdc.y()) * docH * 0.5;   // px, y-down
    m.rotDeg = vrot * 180.0 / M_PI;
    return m;
}

LayerTransformMetrics computeLayerTransformMetrics(const LayerTreeNode* node,
                                                   const QSize& docSize)
{
    return computeFrameMetrics(
        TransformController::visualFrameForNode(node, docSize), docSize,
        PropertiesPanel::TransformAnchor::TopLeft);
}

// The Transform fields display the physical work area (mm), while all of the
// geometry above — and the frame math in applyPropertiesTransformEdit — stays
// in document pixels. Convert only at this UI boundary, same as the Canvas
// section's W/H/X/Y fields.
double pxToMm(double px, double dpi)
{
    return units::pxToMm(px, dpi);
}

double mmToPx(double mm, double dpi)
{
    return units::mmToPx(mm, dpi);
}
} // namespace

MainWindow::TransformTarget MainWindow::currentTransformTarget() const
{
    TransformTarget target;
    if (!m_doc || m_doc->flatCount() == 0)
        return target;

    // Every selected node is a target. That a group and one of its own
    // children cannot both be selected — which would land the group's change
    // on the child twice — is Document::normalizeSelection()'s guarantee, no
    // longer a filter restated here.
    const auto flat = m_doc->flatten();
    for (int idx : m_doc->selectedFlatIndices) {
        if (idx < 0 || idx >= static_cast<int>(flat.size())) continue;
        auto* node = flat[idx];
        if (!node || node->type == LayerTreeNode::Type::Adjustment) continue;
        target.nodes.push_back(node);
    }

    if (target.nodes.empty()) {
        // Nothing multi-selected, but there can still be an active node (the
        // layer panel's current row).
        auto* active = m_doc->activeNode();
        if (!active || active->type == LayerTreeNode::Type::Adjustment)
            return target;
        target.nodes.push_back(active);
    }

    bool ok = false;
    if (target.nodes.size() > 1) {
        target.kind = PropertiesPanel::LayerKind::Multiple;
        target.frame = TransformController::selectionFrameTransform(target.nodes, m_doc->size, &ok);
        target.node = nullptr;
    } else {
        LayerTreeNode* node = target.nodes.front();
        target.node = node;
        if (node->type == LayerTreeNode::Type::Group) {
            target.kind = node->isSelectionTransparent()
                ? PropertiesPanel::LayerKind::Layer
                : PropertiesPanel::LayerKind::Group;
            // A group has no `layer`, so visualFrameForNode() would hand back
            // the raw accumulated transform — the whole canvas for an
            // untransformed group. The aggregate child box is the real answer.
            target.frame = TransformController::groupFrameTransform(node, m_doc->size, &ok);
        } else if (node->layer) {
            ok = true;
            target.frame = TransformController::visualFrameForNode(node, m_doc->size);
            if (node->layer->isTextLayer())
                target.kind = PropertiesPanel::LayerKind::Text;
            else if (node->layer->isShapeLayer())
                target.kind = PropertiesPanel::LayerKind::Shape;
            else
                target.kind = PropertiesPanel::LayerKind::Pixel;
        }
    }
    if (!ok)
        return target;

    target.valid = true;
    target.canTransform = true;
    for (const LayerTreeNode* node : target.nodes) {
        if (!node->canTransform()) { target.canTransform = false; break; }
    }
    return target;
}

void MainWindow::refreshPropertiesPanel()
{
    // Each tab owns its ImageController, so the adjustment editors must always
    // be bound to the active document's controller. Re-point here (idempotent
    // when unchanged) so switching document/tab/layer never leaves them reading
    // a background document's nodes.
    if (m_propsPanel)
        m_propsPanel->setController(m_ctrl);

    if (!m_doc) {
        m_propsPanel->clear();
        refreshShapeTransformFields();
        return;
    }
    refreshShapeTransformFields();
    // A Group or a multi-selection is a transformable entity in its own right
    // and gets the Transform/Align interface, measured on its aggregate box.
    // Only a genuinely empty selection falls back to the Document page.
    const TransformTarget target = currentTransformTarget();
    auto* node = (m_doc->flatCount() > 0) ? m_doc->activeNode() : nullptr;
    const bool aggregate = target.valid
        && (target.kind == PropertiesPanel::LayerKind::Group
            || target.kind == PropertiesPanel::LayerKind::Layer
            || target.kind == PropertiesPanel::LayerKind::Multiple);
    if (aggregate) {
        m_propsPanel->showLayerProperties();
        const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;
        const LayerTransformMetrics m = computeFrameMetrics(
            target.frame, m_doc->size, m_propsPanel->transformAnchor());
        m_propsPanel->setLayerTransformInfo(
            target.kind, pxToMm(m.wPx, dpi), pxToMm(m.hPx, dpi),
            pxToMm(m.xPx, dpi), pxToMm(m.yPx, dpi), m.rotDeg, target.canTransform);
        // Three objects are the minimum distribution can act on.
        m_propsPanel->setDistributeEnabled(target.canTransform
                                           && target.nodes.size() >= 3);
        m_propsPanel->setSmartObjectInfo({});
        m_propsPanel->setMaskInfo(false, 1.0f, 0.0f);
        return;
    }
    if (!node || !node->layer) {
        refreshPropertiesDocumentPage();
        return;
    }

    // Adjustment layers show their dedicated editor instead of the default
    // layer-properties view.
    if (node->isAdjustmentLayer()
        && node->adjustment->type == QLatin1String("curves")) {
        m_propsPanel->showCurvesEditor(m_doc->activeFlatIndex);
        return;
    }
    if (node->isAdjustmentLayer()
        && node->adjustment->type == QLatin1String("colorbalance")) {
        m_propsPanel->showColorBalanceEditor(m_doc->activeFlatIndex);
        return;
    }
    if (node->isAdjustmentLayer()
        && node->adjustment->type == QLatin1String("huesaturation")) {
        m_propsPanel->showHueSaturationEditor(m_doc->activeFlatIndex);
        return;
    }
    // Exposure / Brightness / Contrast / Levels all land in the one
    // scalar-parameter editor, which asks its own table whether it can show
    // the type rather than being listed here four times.
    if (node->isAdjustmentLayer()
        && ToneAdjustmentWidget::handles(node->adjustment->type)) {
        m_propsPanel->showToneEditor(m_doc->activeFlatIndex);
        return;
    }
    m_propsPanel->showLayerProperties();

    // ── Transform interface: derive W/H/X/Y/rotation in document pixels from the
    // layer's transform (the panel never owns transform math — it only displays
    // and forwards edits back through applyPropertiesTransformEdit). ──
    PropertiesPanel::LayerKind kind = PropertiesPanel::LayerKind::Pixel;
    if (node->layer->isTextLayer())
        kind = PropertiesPanel::LayerKind::Text;
    else if (node->layer->isShapeLayer())
        kind = PropertiesPanel::LayerKind::Shape;

    const LayerTransformMetrics m = computeFrameMetrics(
        TransformController::visualFrameForNode(node, m_doc->size), m_doc->size,
        m_propsPanel->transformAnchor());
    const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;

    m_propsPanel->setLayerTransformInfo(kind, pxToMm(m.wPx, dpi), pxToMm(m.hPx, dpi),
                                        pxToMm(m.xPx, dpi), pxToMm(m.yPx, dpi), m.rotDeg,
                                        node->canTransform() && !node->isPositionLocked());
    m_propsPanel->setDistributeEnabled(false);

    PropertiesPanel::SmartObjectInfo smartInfo;
    if (const auto data = m_ctrl ? m_ctrl->smartObjectDataAt(m_doc->activeFlatIndex)
                                 : nullptr) {
        smartInfo.valid = true;
        smartInfo.linked = data->mode == SmartObjectStorageMode::Linked;
        smartInfo.linkBroken = data->linkBroken;
        smartInfo.path = m_ctrl->smartObjectLinkedPathAt(m_doc->activeFlatIndex);
        smartInfo.sourceSize = data->state.sourceSize;
        smartInfo.sourceDpi = data->state.sourceDpi;
        smartInfo.instanceCount = m_ctrl->smartObjectInstanceCountAt(m_doc->activeFlatIndex);
        if (auto* container = m_ctrl->documentContainer()) {
            if (const auto referenced = container->document(data->docId))
                smartInfo.documentName = referenced->name;
        }
        if (smartInfo.documentName.isEmpty()) {
            smartInfo.documentName = smartInfo.linked
                ? QFileInfo(data->linkedPath).completeBaseName() : node->name;
        }
    }
    m_propsPanel->setSmartObjectInfo(smartInfo);

    bool hasMask = node->layer && !node->layer->maskImage.isNull();
    m_propsPanel->setMaskInfo(hasMask, node->layer->maskDensity, node->layer->maskFeather);
    if (hasMask && m_ctrl)
        m_propsPanel->setMaskOverlayState(m_ctrl->isMaskOverlayVisible(),
                                          m_ctrl->maskOverlayOpacity());
}

void MainWindow::refreshTransformOptionsBar()
{
    if (!m_toolBar)
        return;

    const bool active = m_canvas && m_canvas->isFreeTransformActive();
    auto* node = (m_doc && m_doc->flatCount() > 0) ? m_doc->activeNode() : nullptr;
    if (!active || !node || !node->canTransform() || !m_doc) {
        m_toolBar->setTransformFieldsEnabled(false);
        return;
    }

    const LayerTransformMetrics m = computeLayerTransformMetrics(node, m_doc->size);
    const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;

    m_toolBar->setTransformValues(pxToMm(m.wPx, dpi), pxToMm(m.hPx, dpi),
                                  pxToMm(m.xPx, dpi), pxToMm(m.yPx, dpi), m.rotDeg);
    m_toolBar->setTransformFieldsEnabled(true);
}

void MainWindow::refreshShapeTransformFields(LayerTreeNode* node)
{
    if (!m_toolBar) return;
    if (!node && m_doc && m_doc->selectedFlatIndices.size() <= 1) {
        auto* active = m_doc->activeNode();
        if (active && active->layer && active->layer->isShapeLayer())
            node = active;
    }
    if (!m_doc || !node || !node->layer || !node->layer->isShapeLayer()) {
        m_toolBar->setShapeTransformFieldsEnabled(false);
        return;
    }

    const PropertiesPanel::TransformAnchor anchor = m_propsPanel
        ? m_propsPanel->transformAnchor() : PropertiesPanel::TransformAnchor::TopLeft;
    const LayerTransformMetrics m = computeFrameMetrics(
        TransformController::visualFrameForNode(node, m_doc->size), m_doc->size, anchor);
    const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;

    m_toolBar->setShapeTransformValues(pxToMm(m.wPx, dpi), pxToMm(m.hPx, dpi),
                                       pxToMm(m.xPx, dpi), pxToMm(m.yPx, dpi), m.rotDeg);
    m_toolBar->setShapeTransformFieldsEnabled(
        node->canTransform() && !node->isPositionLocked());
}

void MainWindow::applyPropertiesTransformEdit(int field, double value,
                                              bool proportionsLocked)
{
    if (!m_doc || !m_ctrl || !m_canvas) return;
    // The panel edits whatever it is measuring: one layer, a Group as a unit,
    // or a whole multi-selection as one composite entity. Resolving the target
    // the same way the display did is what keeps the number typed in and the
    // number shown describing the same box.
    const TransformTarget target = currentTransformTarget();
    if (!target.valid || !target.canTransform) return;
    LayerTreeNode* node = target.node;

    // The W/H/X/Y fields are edited in mm; convert back to the document pixel
    // grid the frame math below operates on. Rotation is already in degrees.
    if (field != PropertiesPanel::FieldRotation) {
        const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;
        value = mmToPx(value, dpi);
    }

    const double docW = std::max(1, m_doc->size.width());
    const double docH = std::max(1, m_doc->size.height());

    // Edit the VISUAL frame (the on-screen oriented box the panel displayed),
    // not node->transform directly. For Shape layers the commit-time bake
    // stores rotation in the geometry and leaves node->transform axis-aligned,
    // so editing node->transform would disagree with the shown W/H/X/Y/
    // rotation. The resulting new frame is converted back to a local transform
    // via the world-delta model below.
    const QTransform frame = target.frame;
    const PropertiesPanel::TransformAnchor anchor =
        m_propsPanel ? m_propsPanel->transformAnchor()
                     : PropertiesPanel::TransformAnchor::TopLeft;

    float hw, hh, rotRad, shear;
    QPointF center;
    TransformController::decompose(frame, hw, hh, center, rotRad, &shear);

    // The reference point is what stays put: resizing from Bottom Right grows
    // the object up and to the left, and X/Y place THAT point rather than
    // always the top-left corner.
    const QPointF curAnchor = anchorPointOf(frame, anchor);
    const double curWpx = std::abs(hw) * docW;
    const double curHpx = std::abs(hh) * docH;

    // Re-centres `candidate` so its reference point lands back on `keep`.
    auto holdAnchor = [&](const QTransform& candidate, float chw, float chh,
                          float crot, const QPointF& ccenter,
                          const QPointF& keep, float cshear) {
        const QPointF moved = anchorPointOf(candidate, anchor);
        return TransformController::compose(
            chw, chh,
            QPointF(ccenter.x() + (keep.x() - moved.x()),
                    ccenter.y() + (keep.y() - moved.y())),
            crot, cshear);
    };

    const bool linked = proportionsLocked;

    QTransform newFrame = frame;
    switch (field) {
    case PropertiesPanel::FieldWidth:
    case PropertiesPanel::FieldHeight: {
        double newHw = hw, newHh = hh;
        if (field == PropertiesPanel::FieldWidth) {
            const double newWpx = std::max(1.0, value);
            newHw = (hw < 0 ? -1.0 : 1.0) * newWpx / docW;
            if (linked && curWpx > 1e-6)
                newHh = hh * (newWpx / curWpx);
        } else {
            const double newHpx = std::max(1.0, value);
            newHh = (hh < 0 ? -1.0 : 1.0) * newHpx / docH;
            if (linked && curHpx > 1e-6)
                newHw = hw * (newHpx / curHpx);
        }
        const QTransform tentative =
            TransformController::compose(newHw, newHh, center, rotRad, shear);
        newFrame = holdAnchor(tentative, newHw, newHh, rotRad, center, curAnchor,
                              shear);
        break;
    }
    case PropertiesPanel::FieldX: {
        const double curXpx = (curAnchor.x() + 1.0) * docW * 0.5;
        const double dNdcX = 2.0 * (value - curXpx) / docW;
        newFrame = TransformController::compose(hw, hh,
                    QPointF(center.x() + dNdcX, center.y()), rotRad, shear);
        break;
    }
    case PropertiesPanel::FieldY: {
        const double curYpx = (1.0 - curAnchor.y()) * docH * 0.5;
        const double dNdcY = -2.0 * (value - curYpx) / docH;
        newFrame = TransformController::compose(hw, hh,
                    QPointF(center.x(), center.y() + dNdcY), rotRad, shear);
        break;
    }
    case PropertiesPanel::FieldRotation: {
        // The frame lives in canvas NDC, which is anisotropic on a non-square
        // document; composing a rotation there (compose) shears the layer — the
        // bug this fixes. Rebuild the frame in the aspect-corrected VISUAL space
        // (metric = document pixel dimensions), exactly like the canvas
        // drag-rotate, so the result is a clean visual rotation.
        const QPointF halfExtents(docW, docH);
        const QSize vp(1, 1);
        float vhw, vhh, vrot, vshear;
        QPointF vcenter;
        TransformController::decomposeVisual(frame, halfExtents, vp,
                                             vhw, vhh, vcenter, vrot, &vshear);
        const double newRot = value * M_PI / 180.0;
        newFrame = TransformController::composeVisual(vhw, vhh, vcenter,
                                                  static_cast<float>(newRot),
                                                  halfExtents, vp, vshear);
        // composeVisual rotates about the frame's centre; the reference point
        // is what the user expects to stay nailed down, so shift the result
        // back by however far that point moved.
        {
            float nhw, nhh, nrot, nshear;
            QPointF ncenter;
            TransformController::decompose(newFrame, nhw, nhh, ncenter, nrot,
                                           &nshear);
            newFrame = holdAnchor(newFrame, nhw, nhh, nrot, ncenter, curAnchor,
                                  nshear);
        }
        break;
    }
    default:
        return;
    }

    // Convert the edited visual frame back into a local node->transform via the
    // world-delta model (local' = local · P · M · P⁻¹, with M = frame⁻¹·newFrame
    // the canvas-NDC delta and P the parent's accumulated transform). This keeps
    // grouped/nested layers correct, and for a full-base ungrouped layer it
    // reduces to node->transform = newFrame (there frame == node->transform).
    bool ok = false;
    const QTransform frameInv = frame.inverted(&ok);
    if (!ok) return;
    const QTransform worldDelta = frameInv * newFrame;

    if (!node) {
        // Multi-selection: one world delta, applied to every member, as a
        // single history entry. Each member converts it into its own parent
        // frame, so objects inside different (or differently scaled) groups
        // all move by the same amount on screen.
        if (!m_canvas->applyWorldDeltaToSelection(worldDelta)) {
            refreshPropertiesPanel();
            refreshTransformOptionsBar();
        }
        return;
    }

    // local' = local · P · M · P⁻¹, with M the canvas-NDC delta and P the
    // parent's accumulated transform. This keeps grouped/nested layers
    // correct, and for a full-base ungrouped layer it reduces to
    // node->transform = newFrame (there frame == node->transform).
    QTransform parentAccum;
    for (auto* p = node->parent; p; p = p->parent)
        parentAccum = parentAccum * p->transform;

    const QTransform parentInv = parentAccum.inverted(&ok);
    if (!ok) return;
    const QTransform newLocal = node->transform * parentAccum * worldDelta * parentInv;

    // Routed through the canvas so per-type baking (text font size, shape
    // re-render) and undo grouping match a manual transform.
    if (!m_canvas->applyTransformFromPanel(newLocal)) {
        refreshPropertiesPanel();
        refreshTransformOptionsBar();
    }
}

void MainWindow::refreshPropertiesDocumentPage()
{
    if (!m_propsPanel || !m_doc)
        return;
    m_doc->ensurePhysicalSize();
    const double wMm = m_doc->physicalSizeMm.width();
    const double hMm = m_doc->physicalSizeMm.height();
    m_propsPanel->setDocumentInfo(wMm, hMm);
    m_propsPanel->setCanvasBackgroundColor(m_doc->backgroundColor);
    const RulerGuideSettings rg = RulerGuideSettings::load();
    m_propsPanel->setRulerGuideState(rg.rulers.showRulers,
                                     static_cast<int>(rg.rulers.unit));
    const GridSettings grid = GridSettings::load();
    m_propsPanel->setGridState(grid.showGrid, grid.spacingXMm, grid.lineColor);
    m_propsPanel->showDocumentProperties();
}

void MainWindow::applyCanvasSizeEdit(int field, double value)
{
    if (!m_ctrl || !m_doc)
        return;

    const int oldW = std::max(1, m_doc->size.width());
    const int oldH = std::max(1, m_doc->size.height());
    const bool linked = m_propsPanel && m_propsPanel->canvasProportionsLocked();

    // The panel edits the physical work area in mm; CanvasResizeOptions below
    // still operates on the pixel grid, so convert at the document's DPI.
    const double dpi = m_doc->resolutionDpi > 0.0 ? m_doc->resolutionDpi : 96.0;
    const double valuePx = mmToPx(value, dpi);

    int newW = oldW;
    int newH = oldH;
    if (field == PropertiesPanel::FieldWidth) {
        newW = std::max(1, static_cast<int>(std::lround(valuePx)));
        if (linked)
            newH = std::max(1, static_cast<int>(std::lround(
                static_cast<double>(oldH) * newW / oldW)));
    } else if (field == PropertiesPanel::FieldHeight) {
        newH = std::max(1, static_cast<int>(std::lround(valuePx)));
        if (linked)
            newW = std::max(1, static_cast<int>(std::lround(
                static_cast<double>(oldW) * newH / oldH)));
    } else {
        return;  // X/Y have no canvas offset concept.
    }

    const QSize target(newW, newH);
    if (target == m_doc->size) {
        // No change requested — restore the displayed value to the real size.
        refreshPropertiesDocumentPage();
        return;
    }

    // This is a Canvas control: change the canvas frame without resampling the
    // content (crop/pad around the centre), exactly like the orientation buttons.
    // The link button only decides the proportional target — never the resize type.
    CanvasResizeOptions options;
    options.targetSize = target;
    options.anchor = CanvasAnchor::Center;
    options.fillExtension = false;

    const qint64 area = static_cast<qint64>(oldW) * oldH;
    if (area >= m_doc->perfConfig.autoTileMinArea)
        m_ctrl->resizeCanvasAsync(options);
    else
        m_ctrl->resizeCanvas(options);
}

void MainWindow::refreshHistoryPanel()
{
    if (!m_ctrl) {
        m_historyPanel->clear();
        return;
    }
    m_historyPanel->refresh(
        m_ctrl->historyStateNames(),
        m_ctrl->history().currentIndex());
}

void MainWindow::resizeEvent(QResizeEvent* e)
{
    if (m_titleBar)
        m_titleBar->resize(e->size().width(), TitleBar::kBarHeight);
    QMainWindow::resizeEvent(e);
    updateToolBarLayout();
}

void MainWindow::changeEvent(QEvent* e)
{
    if (e->type() == QEvent::WindowStateChange && m_titleBar)
        m_titleBar->updateMaximizeButton(isMaximized());
    QMainWindow::changeEvent(e);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e)
{
    // CanvasView handles drag/drop when a document tab exists.
    if (m_canvas) {
        e->ignore();
        return;
    }
    if (!extractValidDropImagePaths(e->mimeData()).isEmpty()) {
        e->acceptProposedAction();
        return;
    }
    e->ignore();
}

void MainWindow::dragMoveEvent(QDragMoveEvent* e)
{
    if (m_canvas) {
        e->ignore();
        return;
    }
    if (!extractValidDropImagePaths(e->mimeData()).isEmpty()) {
        e->acceptProposedAction();
        return;
    }
    e->ignore();
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent* e)
{
    Q_UNUSED(e)
}

void MainWindow::dropEvent(QDropEvent* e)
{
    // If there is an active canvas, let CanvasView process the drop.
    if (m_canvas) {
        e->ignore();
        return;
    }

    const QStringList paths = extractValidDropImagePaths(e->mimeData());
    if (paths.isEmpty()) {
        e->ignore();
        return;
    }

    // No document open at all: nothing to offer a choice for, open directly.
    if (!openDroppedImagesAsNewDocument(paths)) {
        e->ignore();
        return;
    }
    e->acceptProposedAction();
}

bool MainWindow::eventFilter(QObject* obj, QEvent* event)
{
    if (event->type() == QEvent::ShortcutOverride) {
        if (m_canvas && m_canvas->isTextEditing()) {
            auto* keyEvent = static_cast<QKeyEvent*>(event);
            const int key = keyEvent->key();
            const Qt::KeyboardModifiers mods = keyEvent->modifiers();
            const bool ctrl = mods & Qt::ControlModifier;
            const bool alt  = mods & Qt::AltModifier;
            const bool meta = mods & Qt::MetaModifier;

            // Navigation keys: allow Shift (selection) and Ctrl (word) modifiers.
            const bool isNavKey =
                key == Qt::Key_Left || key == Qt::Key_Right ||
                key == Qt::Key_Up   || key == Qt::Key_Down  ||
                key == Qt::Key_Home || key == Qt::Key_End;

            // Plain editing keys (Backspace/Delete/Enter/Escape).
            const bool isEditKey =
                key == Qt::Key_Delete || key == Qt::Key_Backspace ||
                key == Qt::Key_Return || key == Qt::Key_Enter ||
                key == Qt::Key_Escape;

            // Printable typing — never a Ctrl/Alt/Meta combo, so that
            // single-key tool shortcuts (B, E, T, …) insert characters instead.
            const QString text = keyEvent->text();
            const bool isPrintable = !ctrl && !alt && !meta
                && !text.isEmpty() && text[0].isPrint();

            // Clipboard + select-all the text editor implements itself. Without
            // consuming these, the global Edit actions fire while editing — e.g.
            // Ctrl+V triggers "paste layer" and duplicates the layer instead of
            // pasting text. Ctrl+Z / Ctrl+S / … still pass through to the app.
            const bool isCtrlEditingCombo = ctrl && !alt && !meta &&
                (key == Qt::Key_A || key == Qt::Key_C ||
                 key == Qt::Key_X || key == Qt::Key_V);

            const bool consume =
                (isNavKey  && !alt && !meta) ||
                (isEditKey && !alt && !meta) ||
                isPrintable ||
                isCtrlEditingCombo;

            if (consume) {
                event->accept();
                return true;
            }
        }
    }
    if (event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        auto* w = qobject_cast<QWidget*>(obj);
        const bool textInputFocused = w
            && (qobject_cast<QLineEdit*>(w)
                || qobject_cast<QTextEdit*>(w)
                || qobject_cast<QPlainTextEdit*>(w)
                || qobject_cast<QAbstractSpinBox*>(w));
        ShortcutManager::DispatchContext context;
        context.textInputFocused = textInputFocused;
        context.popupActive = QApplication::activePopupWidget() != nullptr;
        context.textCanvasEditingActive = m_canvas && m_canvas->isTextEditing();
        context.modalActive = m_canvas
            && (m_canvas->isDistortActive()
                || m_canvas->isFreeTransformActive()
                || (m_canvas->currentTool() == CanvasView::Tool::Crop && m_canvas->isCropActive()));
        context.canvasFocused = m_canvas && w && (w == m_canvas || m_canvas->isAncestorOf(w));
        context.layerPanelFocused = m_layerPanel && w
            && (w == m_layerPanel || m_layerPanel->isAncestorOf(w));
        context.toolActive = m_canvas != nullptr;
        context.moveToolActive = m_canvas && m_canvas->currentTool() == CanvasView::Tool::Move;
        context.maskEditActive = m_canvas && m_canvas->isEditingMask();
        if (auto* layer = m_doc ? m_doc->activeLayer() : nullptr)
            context.maskTargetActive = !layer->maskImage.isNull();

        if (ShortcutManager::instance()->dispatchShortcut(
                ShortcutManager::eventSequence(keyEvent), context)) {
            event->accept();
            return true;
        }

        if (keyEvent->key() == Qt::Key_Delete || keyEvent->key() == Qt::Key_Backspace) {
            if (!w) return false;
            // Let CanvasView handle Delete itself (text editing, etc.)
            if (w == m_canvas) return false;
            // Let text input widgets handle Delete normally
            if (textInputFocused)
                return false;
            // Otherwise intercept: CanvasView won't see this key event
            if (m_doc && m_ctrl) {
                if (m_doc->selection.active() && !m_doc->selection.isEmpty()) {
                    m_ctrl->executeTool("delete_selected", {});
                    return true;
                } else if (m_ctrl->activeLayer()) {
                    m_ctrl->executeTool("remove_layer", {});
                    return true;
                }
            }
        }
    }
    return QMainWindow::eventFilter(obj, event);
}

void MainWindow::onMinimize()
{
    showMinimized();
}

void MainWindow::onMaximizeRestore()
{
    if (isMaximized())
        showNormal();
    else
        showMaximized();
    if (m_titleBar)
        m_titleBar->updateMaximizeButton(isMaximized());
}

void MainWindow::onCloseWindow()
{
    close();
}

void MainWindow::closeEvent(QCloseEvent* e)
{
    for (int i = static_cast<int>(m_tabs.size()) - 1; i >= 0; --i) {
        if (!ensureTabCanBeDiscardedOrSaved(i)) {
            e->ignore();
            return;
        }
    }
    // Put the real editing layout back before persisting it: the Home-only
    // all-hidden state must never be what the next session restores.
    setHomeDockMode(false);
    // Final, undebounced write, and the one that catches changes no signal
    // reports in time — a tab reordered inside its group moments before
    // quitting, or a window moved without being resized.
    if (m_workspace)
        m_workspace->saveNow();
    e->accept();
}

void MainWindow::setupAgents()
{
    m_presetManager->loadAll();
    if (m_generativeFillPanel)
        m_generativeFillPanel->reloadPresets();

    m_agentController->applyConfig(m_presetManager->activeAssistant());

    connect(m_presetManager, &AgentPresetManager::presetsChanged, this, [this]() {
        if (m_generativeFillPanel)
            m_generativeFillPanel->reloadPresets();
    });
}

void MainWindow::onAgentSelected(const QString& name)
{
    if (!m_presetManager->exists(name)) {
        return;
    }

    m_presetManager->setActivePreset(name);
    m_agentController->applyConfig(m_presetManager->activePreset());
}

void MainWindow::onGenerativeFill()
{
    if (!m_ctrl || !m_generativeFillDock || !m_generativeFillPanel)
        return;
    if (m_presetManager->presetNames(Generative).isEmpty()) {
        AppMessageDialog::information(this, tr("Generative Fill"),
            tr("No Generative preset is configured. Open the AI Agent settings "
               "and create a preset of type \"Generative\" first."));
        return;
    }

    m_generativeFillPanel->setController(m_ctrl);
    m_generativeFillPanel->reloadPresets();
    m_generativeFillDock->setFloating(true);
    if (m_toolBar) {
        const QPoint pos = m_toolBar->mapToGlobal(QPoint(0, m_toolBar->height()));
        m_generativeFillDock->move(pos);
    }
    m_generativeFillDock->show();
    m_generativeFillDock->raise();
    m_generativeFillDock->activateWindow();
}

void MainWindow::onConfigureAgent()
{
    showAppSettings(AppSettingsDialog::PageAIAgent, [this](int result) {
        if (result != QDialog::Accepted)
            return;
        m_presetManager->loadAll();
        if (m_generativeFillPanel)
            m_generativeFillPanel->reloadPresets();

        QStringList assistants = m_presetManager->presetNames(Assistant);
        QString name = m_presetManager->activeAssistantName();
        if (m_presetManager->exists(name) &&
            m_presetManager->preset(name).kind == Assistant) {
            onAgentSelected(name);
        } else if (!assistants.isEmpty()) {
            onAgentSelected(assistants.first());
        }
    });
}

void MainWindow::applyOptimizationSettings()
{
    if (m_machineController)
        m_machineController->setOverlapRemoval(OptimizationSettings::overlapRemoval());
}

void MainWindow::applyMcpSettings()
{
    if (!m_mcpServer)
        return;

    const bool wantEnabled = McpSettings::enabled();
    const quint16 wantPort = McpSettings::port();

    if (!wantEnabled) {
        if (m_mcpServer->isListening())
            m_mcpServer->stop();
        return;
    }

    // Enabled: (re)bind only if not already listening on the desired port.
    if (m_mcpServer->isListening()) {
        if (m_mcpServer->serverPort() == wantPort)
            return;
        m_mcpServer->stop();
    }

    if (!m_mcpServer->start(wantPort))
        qWarning() << "Failed to start MCP server on port" << wantPort;
}

void MainWindow::onSettings()
{
    showAppSettings(AppSettingsDialog::PageGeneral, [this](int result) {
        if (result != QDialog::Accepted)
            return;
        reloadRulerGuideSettingsForTabs();
        updateRulerGuideActionStates();
    });
}


void MainWindow::onCanvasContextMenuRequested(QPoint globalPos, int flatIndex)
{
    if (!m_ctrl || !m_doc || !m_canvas) return;

    QMenu menu(this);

    int idx = m_ctrl->activeLayerIndex();
    bool hasLayer = idx >= 0;
    int flatCount = m_doc->flatCount();
    bool hasSelection = m_doc->selection.active() && !m_doc->selection.isEmpty();

    // The object actually under the cursor, not whatever was last selected --
    // same eligibility test as Prepare Image / Trace Image's own entry points.
    LayerTreeNode* clickedNode = flatIndex >= 0 ? m_doc->nodeAt(flatIndex) : nullptr;
    bool clickedIsImage = clickedNode && clickedNode->layer
        && clickedNode->layer->hasDirectlyEditablePixels()
        && !clickedNode->baseRenderImageSize().isEmpty();

    auto refreshAll = [this]() {
        if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
        refreshLayerPanel();
        refreshPropertiesPanel();
        updateLayerMenuState();
    };

    if (clickedIsImage) {
        // ── Image ────────────────────────────────────────────────────
        connect(menu.addAction(tr("Trace Image...")), &QAction::triggered,
                this, [this, flatIndex]() { openImageTraceDialog(flatIndex); });
        connect(menu.addAction(tr("Prepare Image for Engraving...")), &QAction::triggered,
                this, [this, flatIndex]() { openImagePrepareDialog(flatIndex); });
        menu.addSeparator();
    }

    if (hasLayer) {
        // ── Layer ────────────────────────────────────────────────────
        menu.addAction(tr("Rename Layer"), [this, idx]() {
            if (!m_ctrl) return;
            auto* node = m_doc->nodeAt(idx);
            if (!node) return;
            bool ok;
            QString newName = QInputDialog::getText(
                this, tr("Rename"), tr("Name:"),
                QLineEdit::Normal, node->name, &ok);
            if (ok)
                m_ctrl->renameNode(idx, newName);
        });

        menu.addAction(m_duplicateLayerAction);
        menu.addAction(m_removeLayerAction);

        auto* convertAction = menu.addAction(tr("Convert Layer"));
        convertAction->setEnabled(m_rasterizeLayerAction->isEnabled());
        connect(convertAction, &QAction::triggered, this, &MainWindow::onMenuRasterizeLayer);

        auto* ungroupAction = menu.addAction(tr("Ungroup"));
        ungroupAction->setEnabled(m_ctrl->canUngroupSelection());
        connect(ungroupAction, &QAction::triggered, this, &MainWindow::ungroupSelectedLayers);

        menu.addSeparator();

        // ── Organization ──────────────────────────────────────────────
        auto* bringForwardAction = menu.addAction(tr("Bring Forward"));
        bringForwardAction->setEnabled(idx > 0);
        connect(bringForwardAction, &QAction::triggered, this, [this, idx, refreshAll]() {
            if (!m_ctrl || !m_doc) return;
            m_ctrl->reorderNode(idx, idx - 1);
            refreshAll();
        });

        auto* sendBackwardAction = menu.addAction(tr("Send Backward"));
        sendBackwardAction->setEnabled(idx < flatCount - 1);
        connect(sendBackwardAction, &QAction::triggered, this, [this, idx, refreshAll]() {
            if (!m_ctrl || !m_doc) return;
            m_ctrl->reorderNode(idx, idx + 2);
            refreshAll();
        });

        auto* bringToFrontAction = menu.addAction(tr("Bring To Front"));
        bringToFrontAction->setEnabled(idx > 0);
        connect(bringToFrontAction, &QAction::triggered, this, [this, idx, refreshAll]() {
            if (!m_ctrl || !m_doc) return;
            m_ctrl->reorderNode(idx, 0);
            refreshAll();
        });

        auto* sendToBackAction = menu.addAction(tr("Send To Back"));
        sendToBackAction->setEnabled(idx < flatCount - 1);
        connect(sendToBackAction, &QAction::triggered, this, [this, idx, flatCount, refreshAll]() {
            if (!m_ctrl || !m_doc) return;
            m_ctrl->reorderNode(idx, flatCount);
            refreshAll();
        });

        menu.addSeparator();

        // ── Transform ────────────────────────────────────────────────
        auto* freeTransformAction = menu.addAction(tr("Free Transform"));
        freeTransformAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_T));
        connect(freeTransformAction, &QAction::triggered, this, [this]() {
            if (auto* canvas = activeCanvas()) {
                if (canvas->isFreeTransformActive())
                    canvas->commitFreeTransform();
                else
                    canvas->beginFreeTransform();
            }
        });

        menu.addAction(m_flipHorizontalAction);
        menu.addAction(m_flipVerticalAction);

        menu.addSeparator();

        // ── Selection ────────────────────────────────────────────────
        auto* selectAllAction = menu.addAction(tr("Select All"));
        selectAllAction->setShortcut(QKeySequence::SelectAll);
        connect(selectAllAction, &QAction::triggered, this, [this]() {
            if (m_ctrl) m_ctrl->executeTool("select_all", {});
        });

        auto* deselectAction = menu.addAction(tr("Deselect"));
        deselectAction->setEnabled(hasSelection);
        connect(deselectAction, &QAction::triggered, this, [this]() {
            if (m_ctrl) m_ctrl->executeTool("deselect", {});
        });

        auto* invertSelAction = menu.addAction(tr("Invert Selection"));
        invertSelAction->setEnabled(hasSelection);
        connect(invertSelAction, &QAction::triggered, this, [this]() {
            if (m_ctrl) m_ctrl->executeTool("select_invert", {});
        });

        menu.addSeparator();

        // ── Clipboard ────────────────────────────────────────────────
        auto* cutAction = menu.addAction(tr("Cut"));
        cutAction->setShortcut(QKeySequence::Cut);
        cutAction->setEnabled(hasSelection);
        connect(cutAction, &QAction::triggered, this, [this]() {
            if (!m_ctrl || !m_doc) return;
            m_ctrl->copy();
            m_ctrl->executeTool("delete_selected", {});
            if (m_canvas) { m_canvas->syncLayersToGpu(); m_canvas->update(); }
        });

        auto* copyAction = menu.addAction(tr("Copy"));
        copyAction->setShortcut(QKeySequence::Copy);
        connect(copyAction, &QAction::triggered, this, [this]() {
            if (auto* ctrl = activeController()) ctrl->copy();
        });

        auto* pasteAction = menu.addAction(tr("Paste"));
        pasteAction->setShortcut(QKeySequence::Paste);
        connect(pasteAction, &QAction::triggered, this, [this]() {
            // paste() resolves system vs internal clipboard itself.
            if (auto* ctrl = activeController())
                ctrl->paste();
        });

    } else {
        // ── No layer selected ─────────────────────────────────────────
        auto* pasteAction = menu.addAction(tr("Paste"));
        pasteAction->setShortcut(QKeySequence::Paste);
        connect(pasteAction, &QAction::triggered, this, [this]() {
            if (auto* ctrl = activeController())
                ctrl->paste();
        });

        auto* selectAllAction = menu.addAction(tr("Select All"));
        selectAllAction->setShortcut(QKeySequence::SelectAll);
        connect(selectAllAction, &QAction::triggered, this, [this]() {
            if (m_ctrl) m_ctrl->executeTool("select_all", {});
        });
    }

    menu.exec(globalPos);
}

// ─────────────────────────────────────────────────────────────────────────
// Smart Objects
// ─────────────────────────────────────────────────────────────────────────

ImageController* MainWindow::rootControllerForContainer(const DocumentContainer* container) const
{
    if (!container)
        return nullptr;
    const int rootTab = tabIndexForDocument(container, container->rootId());
    if (rootTab < 0)
        return nullptr;
    return m_tabs[rootTab].controller.get();
}

void MainWindow::scheduleSmartObjectRefresh()
{
    if (!m_smartObjectRefreshTimer) {
        m_smartObjectRefreshTimer = new QTimer(this);
        m_smartObjectRefreshTimer->setSingleShot(true);
        connect(m_smartObjectRefreshTimer, &QTimer::timeout,
                this, &MainWindow::flushSmartObjectRefresh);
    }
    // Restarted on every change, so a stroke or a slider drag produces exactly
    // one refresh once the user pauses.
    m_smartObjectRefreshTimer->start(200);
}

void MainWindow::flushSmartObjectRefresh()
{
    // Every open project is rechecked, not just the one that reported a change.
    // Two cases need it and neither names a document:
    //   • a Linked Smart Object in A.hburn watching B.hburn, when the user edits
    //     (or saves) B.hburn in its own tab — A's container never hears about it;
    //   • undo/redo of Replace Contents, which swaps the document stored under
    //     a docId without any particular document "changing".
    // The pass is O(nodes) with no file I/O and only dispatches genuinely stale
    // instances, so running it wholesale once the user pauses is cheaper than
    // the bookkeeping needed to narrow it.
    for (auto& tab : m_tabs) {
        if (!tab.container || !tab.controller)
            continue;
        // One controller drives a container's cascade: the root document's.
        // Letting each tab drive its own would mean several render services
        // compositing the same documents, each unaware of the others' commits.
        if (tab.docId != tab.container->rootId())
            continue;
        tab.controller->refreshAllSmartObjectInstances();
    }
}

void MainWindow::onSmartObjectRenderCommitted(
    const std::shared_ptr<DocumentContainer>& container,
    const QStringList& affectedDocuments, bool marksDirty)
{
    if (!container)
        return;
    for (auto& tab : m_tabs) {
        if (tab.container != container || !affectedDocuments.contains(tab.docId))
            continue;
        if (tab.canvas) {
            tab.canvas->syncLayersToGpu();
            tab.canvas->update();
        }
    }
    // The render that just landed IS part of the file (it is what an
    // unresolvable link falls back to), so a document whose instances changed
    // no longer matches its .hburn. `marksDirty` is false only for the pass that
    // regenerates renders already stored on disk, right after a load —
    // flagging a project as edited just for opening it would be wrong.
    if (marksDirty && !affectedDocuments.isEmpty())
        markContainerRootDirty(container);
    // The instance's thumbnail and the Properties page both read the payload,
    // which just changed.
    refreshLayerPanel();
    refreshPropertiesPanel();
}

void MainWindow::editSmartObjectContents(int flatIndex)
{
    if (!m_ctrl || !m_doc)
        return;
    const auto data = m_ctrl->smartObjectDataAt(flatIndex);
    if (!data)
        return;
    m_ctrl->setActiveNode(flatIndex);

    if (data->mode == SmartObjectStorageMode::Linked) {
        // A Linked Smart Object's content is just another project: open it as a
        // normal tab (loadProjectAsNewTab reactivates the existing one when the
        // file is already open, which is the same container either way).
        const QString path = m_ctrl->smartObjectLinkedPathAt(flatIndex);
        if (path.isEmpty() || !QFileInfo(path).isFile()) {
            AppMessageDialog::warning(this, tr("Smart Object"),
                tr("The linked file \"%1\" could not be found. Use Relink… to point "
                   "this Smart Object at its file.")
                    .arg(QFileInfo(data->linkedPath).fileName()));
            return;
        }
        loadProjectAsNewTab(path);
        return;
    }

    auto container = m_ctrl->documentContainerPtr();
    if (!container)
        return;
    auto content = container->document(data->docId);
    if (!content) {
        AppMessageDialog::warning(this, tr("Smart Object"),
            tr("This Smart Object's document is missing from the project."));
        return;
    }

    // One tab per document: a second one would give the same Document two
    // command histories, and an undo in either would surprise the other.
    const int existing = tabIndexForDocument(container.get(), data->docId);
    if (existing >= 0) {
        m_tabWidget->setCurrentIndex(tabWidgetIndexForDocument(existing));
        return;
    }

    // The tab works on a COPY of the document, the way editing a separate
    // content document does. Until Ctrl+S commits it, the instances keep
    // showing the stored content and the project is genuinely unmodified —
    // which is also what makes "close the content tab and lose the
    // experiment" a real option.
    container->beginEditSession(data->docId, smartobject::cloneDocument(*content));

    auto& tab = createTabForDocument(content->name, container, data->docId);
    // The content tab has no file of its own — Ctrl+S commits into the
    // container, and only saving the project writes the .hburn (saveProjectForTab).
    tab.currentProjectPath.clear();
    tab.sourcePath.clear();
    tab.isDirty = false;
    m_activeTabIndex = documentIndexForTabWidget(m_tabWidget->currentIndex());
    m_doc = tab.document.get();
    m_ctrl = tab.controller.get();
    m_canvas = tab.canvas;
    if (m_canvas) {
        m_canvas->syncLayersToGpu();
        m_canvas->update();
    }
    refreshLayerPanel();
    refreshPropertiesPanel();
    refreshHistoryPanel();
    updateLayerMenuState();
    updateStatusFromDocument();
    updateDirtyUi();
}

void MainWindow::convertSelectionToSmartObject()
{
    if (!m_ctrl || !m_doc)
        return;
    std::vector<int> indices = m_doc->selectedList();
    if (indices.empty() && m_doc->activeFlatIndex >= 0)
        indices.push_back(m_doc->activeFlatIndex);
    if (m_ctrl->convertToSmartObject(indices) < 0)
        return;
    markActiveTabDirty(true);
    refreshLayersUi();
}

void MainWindow::placeSmartObject(bool linked)
{
    if (!m_ctrl || !m_doc)
        return;
    const QString path = QFileDialog::getOpenFileName(
        this,
        linked ? tr("Place Linked") : tr("Place Embedded"),
        QString(), tr("Hazor Burn (*.hburn)"));
    if (path.isEmpty())
        return;

    const int index = linked ? m_ctrl->placeLinkedDocument(path)
                             : m_ctrl->placeEmbeddedDocument(path);
    if (index < 0)
        return;
    markActiveTabDirty(true);
    refreshLayersUi();
}

void MainWindow::runSmartObjectCommand(int flatIndex, LayerSmartObjectCommand command)
{
    if (!m_ctrl || !m_doc || flatIndex < 0)
        return;
    // Every slot below acts on the ACTIVE layer, so the layer the menu was
    // opened on becomes active first. That also matches what the user sees: the
    // row they right-clicked ends up selected.
    if (m_doc->activeFlatIndex != flatIndex) {
        m_ctrl->setActiveNode(flatIndex);
        refreshLayerPanel();
    }

    switch (command) {
    case LayerSmartObjectCommand::Convert:
        convertSelectionToSmartObject();
        break;
    case LayerSmartObjectCommand::ViaCopy:
        newSmartObjectViaCopy();
        break;
    case LayerSmartObjectCommand::EditContents:
        editSmartObjectContents(flatIndex);
        break;
    case LayerSmartObjectCommand::ReplaceContents:
        replaceActiveSmartObjectContents();
        break;
    case LayerSmartObjectCommand::RelinkToFile:
        relinkActiveSmartObject();
        break;
    case LayerSmartObjectCommand::UpdateModified:
        updateActiveSmartObjectContent();
        break;
    case LayerSmartObjectCommand::ConvertToLinked:
        convertActiveSmartObjectStorage(/*toLinked=*/true);
        break;
    case LayerSmartObjectCommand::EmbedLinked:
        convertActiveSmartObjectStorage(/*toLinked=*/false);
        break;
    case LayerSmartObjectCommand::Rasterize:
        onMenuRasterizeLayer();
        break;
    }
}

void MainWindow::newSmartObjectViaCopy()
{
    if (!m_ctrl || !m_doc)
        return;
    if (m_ctrl->newSmartObjectViaCopy(m_doc->activeFlatIndex) < 0)
        return;
    markActiveTabDirty(true);
    refreshLayersUi();
}

void MainWindow::replaceActiveSmartObjectContents()
{
    if (!m_ctrl || !m_doc)
        return;
    const int flatIndex = m_doc->activeFlatIndex;
    if (!m_ctrl->smartObjectDataAt(flatIndex))
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Replace Contents"), QString(), tr("Hazor Burn (*.hburn)"));
    if (path.isEmpty())
        return;
    if (!m_ctrl->replaceSmartObjectContents(flatIndex, path))
        return;
    markActiveTabDirty(true);
    refreshLayersUi();
}

void MainWindow::relinkActiveSmartObject()
{
    if (!m_ctrl || !m_doc)
        return;
    const int flatIndex = m_doc->activeFlatIndex;
    if (!m_ctrl->smartObjectDataAt(flatIndex))
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Relink Smart Object"), QString(), tr("Hazor Burn (*.hburn)"));
    if (path.isEmpty())
        return;
    if (!m_ctrl->relinkSmartObject(flatIndex, path))
        return;
    markActiveTabDirty(true);
    refreshLayersUi();
}

void MainWindow::updateActiveSmartObjectContent()
{
    if (!m_ctrl || !m_doc)
        return;
    if (m_ctrl->updateSmartObjectContent(m_doc->activeFlatIndex))
        refreshLayersUi();
}

void MainWindow::convertActiveSmartObjectStorage(bool toLinked)
{
    if (!m_ctrl || !m_doc)
        return;
    const int flatIndex = m_doc->activeFlatIndex;
    const auto data = m_ctrl->smartObjectDataAt(flatIndex);
    if (!data)
        return;

    bool ok = false;
    if (toLinked) {
        // Converting to Linked has to produce the external file first, so it
        // needs a path from the user before anything is changed.
        QString suggested = m_doc->nodeAt(flatIndex) ? m_doc->nodeAt(flatIndex)->name
                                                     : tr("Smart Object");
        if (!suggested.endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive))
            suggested += QStringLiteral(".hburn");
        QString path = QFileDialog::getSaveFileName(
            this, tr("Convert to Linked"), suggested, tr("Hazor Burn (*.hburn)"));
        if (path.isEmpty())
            return;
        if (!path.endsWith(QStringLiteral(".hburn"), Qt::CaseInsensitive))
            path += QStringLiteral(".hburn");
        ok = m_ctrl->convertSmartObjectToLinked(flatIndex, path);
    } else {
        ok = m_ctrl->convertSmartObjectToEmbedded(flatIndex);
    }
    if (!ok)
        return;
    markActiveTabDirty(true);
    refreshLayersUi();
}
