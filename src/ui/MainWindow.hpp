#pragma once

#include <QByteArray>
#include <QMainWindow>
#include <QPointer>
#include <QTabWidget>
#include <QAction>
#include <vector>

class QMenu;
#include <memory>
#include <cstdint>
#include <functional>
#include <QHash>
#include <QSet>
#include "core/Document.hpp"
#include "core/GridTypes.hpp"
#include "machine/profile/MachineProfile.hpp"
#include "controller/ImageController.hpp"
#include "tools/ToolCatalog.hpp"
#include "agent/AgentConfig.hpp"
#include "smartobject/SmartObjectData.hpp"
#include "ui/WorkspaceManager.hpp"
#include "ui/PropertiesPanel.hpp"
#include "ui/BottomPanelBar.hpp"

class QResizeEvent;
class QEvent;
class QDragEnterEvent;
class QDragMoveEvent;
class QDragLeaveEvent;
class QDropEvent;
class QSplitter;
class QStackedWidget;

class CanvasView;
class DocumentContainer;
class LayerPanel;
// Defined in ui/LayerPanel.hpp; opaque here so this header stays light.
enum class LayerSmartObjectCommand;
class HistogramPanel;
class CustomShapesPanel;
class HistoryPanel;
class OperationFlowPanel;
class ConsolePanel;
class MachinePanel;
class HelpersPanel;
class MachineBottomPanel;
class JobProgressPanel;
class MachineController;
class TitleBar;
class QLabel;
class QPushButton;
class ToolOptionsBar;
class ToolsPanel;
class AlignBar;
class SwatchesPanel;
class ColorMixerPanel;
class ColorPaletteBar;
class ZoomComboBox;
class AppSettingsDialog;
class ProgressDialog;
class QTimer;
class QDockWidget;
class HomeWorkspace;

class ImageController;
class AgentController;
class ToolExecutor;
class McpServer;
class AgentPresetManager;
class ColorEngine;
class GenerativeFillDialog;
struct DocumentSettings;

// WorkspaceHost is implemented here rather than inside WorkspaceManager
// because only MainWindow knows that the live dock layout is not always the
// one that belongs to the workspace (see setHomeDockMode).
class MainWindow : public QMainWindow, public WorkspaceHost {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    void createDefaultDocument();
    ToolExecutor* toolExecutor() const { return m_toolExecutor; }

    // Embedded MCP server ownership. main.cpp constructs the server and hands it
    // over; the settings page calls applyMcpSettings() to start/stop/rebind it
    // to the port and enabled flag stored in QSettings.
    void setMcpServer(McpServer* server) { m_mcpServer = server; }
    McpServer* mcpServer() const { return m_mcpServer; }
    void applyMcpSettings();

    // Pushes the Settings dialog's Optimization page into the one thing that
    // plans jobs. Same shape as applyMcpSettings(): the page writes QSettings
    // and this hands the stored values to the subsystem, so nothing else has
    // to know a preference changed.
    void applyOptimizationSettings();

    bool isCustomShapeIconPreloadFinished() const { return m_customShapeIconPreloadFinished; }

    // Open one or more Hazor project files (*.hburn) as new tabs. Used when
    // the OS launches the app with file arguments (extension association) or
    // via a QFileOpenEvent (macOS "Open With"). Returns the number of files
    // opened.
    int openProjectFiles(const QStringList& files);

    // Shows the window in the geometry the previous session left behind, or
    // maximized on a first run, and arms workspace autosave. main.cpp calls
    // this instead of show()/showMaximized().
    void showWithRestoredWorkspace();

    // Displays the one-time open-source & laser safety disclaimer on first
    // launch (until the user acknowledges the current version).
    void showSafetyDisclaimerIfNeeded();

    // ── WorkspaceHost ────────────────────────────────────────────────
    QByteArray captureWorkspaceState() const override;
    bool applyWorkspaceState(const QByteArray& state) override;
    void applyDefaultWorkspaceState() override;

signals:
    void customShapeIconPreloadFinished();

private slots:
    void onNewFile();
    void onOpenFile();
    void onSaveFile();
    void onSaveAsFile();
    void onImportImage();
    // Prepare Image for Engraving (feat-image-raster-flow.md §3): the
    // adjustment stack + Raster Processing of ONE image object. Three entry
    // points reach it -- a double click in the Layers panel, the Image
    // operation card's own action and the Image menu -- and they all resolve
    // to a flat index here.
    void openImagePrepareDialog(int flatIndex);
    // Trace Image: the same object, the other direction -- its pixels become
    // outlines to cut rather than intensities to engrave. Reached from the
    // Image menu; the dialog is the Prepare Image window with a tracer's
    // controls (ui/image/ImageTraceDialog.hpp).
    void openImageTraceDialog(int flatIndex);
    void traceActiveImage();
    void assignImportedImageToOperation();
    void prepareActiveImageForEngraving();
    void prepareOperationImage(OperationId operationId);
    void onEditDocument();
    void onAddLayer();
    void onRemoveLayer(int index);
    void onActiveLayerChanged(int index);
    void onMenuAddLayer();
    void onMenuNewLayerContainer();
    void onMenuRemoveLayer();
    void onMenuDuplicateLayer();
    void onMenuFillLayer();
    void onMenuMergeVisible();
    void onMenuMergeDown();
    void onMenuMergeLayers();
    void onMenuFlattenImage();
    void onMenuRasterizeLayer();
    void onMenuLayerStyles();
    void onMenuColorPicker();
    void onMenuFlipHorizontal();
    void onMenuFlipVertical();
    void onMenuResizeLayer();
    void onMenuLayerMaskAdd();
    void onMenuLayerMaskRemove();
    void onMenuLayerMaskApply();
    void onMenuLayerMaskToggle();

    void onImageColorAdjustments();
    void onImageResizeImage();
    void onImageResizeCanvas();
    void onImageAutoContrast();
    void onImageGaussianBlur();
    void onImageSharpen();
    void onImageMedianBlur();
    void onImageBoxBlur();
    void onImageBilateralBlur();
    void onImageMotionBlur();
    void onImageRadialBlur();
    void onImageZoomBlur();
    void onImageEdgeDetect();
    void onImageGrayscale();
    void onImageInvert();
    void onImagePosterize();
    void onImageThreshold();
    void onImageNoiseReduce();
    void onImageRemoveBg();

    void updateLayerMenuState();
    void updatePathMenuState();
    void updateAlignBarState();


    void onToolSelected(int tool);
    void showCustomShapesPanel();

    // Docking maintenance. When a tab is dragged out of a floating tab group, Qt
    // can leave the remaining single dock wrapped in a QDockWidgetGroupWindow
    // (a stray white-bordered container); that malformed wrapper crashes Qt's
    // layout code if later dragged into another floating panel. dissolveSingle
    // DockGroups() unwraps any 1-dock group into a normal standalone floating
    // window. scheduleDockMaintenance() runs it deferred + coalesced, and it
    // NEVER touches the layout while a drag is in progress (mouse button held).
    void scheduleDockMaintenance();
    void dissolveSingleDockGroups();

    // Restore every panel to its default position: the right-side panels back
    // into the default two-group split (Histogram hidden until Window menu),
    // and the on-demand floating panels (Generative Fill) back to their hidden
    // floating state. This is the layout a first
    // run starts with and the fallback whenever a stored workspace cannot be
    // restored; Window → Workspaces → Reset Workspace goes through
    // WorkspaceManager so the reset is persisted too.
    void resetDockLayout();

    // ── Window → Workspaces ──────────────────────────────────────────
    // Rebuilt on every aboutToShow so the preset list, the check mark on the
    // active one and the enablement of the preset-only commands are never
    // stale.
    void rebuildWorkspacesMenu();
    void onLoadWorkspace(const QString& name);
    void onSaveWorkspace();
    void onSaveWorkspaceAs();
    void onRenameWorkspace();
    void onDeleteWorkspace();
    void onResetWorkspace();

    void onTextFontChanged(const QFont& font);
    void onTextSizeChanged(int size);
    void onTextBoldChanged(bool bold);
    void onTextItalicChanged(bool italic);
    void onTextUnderlineChanged(bool underline);
    void onTextStrikethroughChanged(bool strikethrough);
    void onTextColorChanged(const QColor& color);
    void onTextAlignChanged(int align);
    void onTextTrackingChanged(double tracking);
    void onTextLeadingChanged(double leading);

    void onZoomChanged(float zoom);
    void onMouseCoordChanged(QPointF coord);
    void onCanvasContextMenuRequested(QPoint globalPos, int flatIndex);

    void onUndo();
    void onRedo();

    void onMinimize();
    void onMaximizeRestore();
    void onCloseWindow();

    void onTabCloseRequested(int index);
    void onTabChanged(int index);
    void onSettings();
    void onSafetyDisclaimerDialog();
    void onAboutDialog();
    void onConfigureAgent();
    void onGenerativeFill();
    void onAgentSelected(const QString& name);


protected:
    void resizeEvent(QResizeEvent* e) override;
    void changeEvent(QEvent* e) override;
    void closeEvent(QCloseEvent* e) override;
    // Dock group windows are created/destroyed as direct children of the main
    // window; this is the only reliable signal for "the dock layout changed"
    // (the lone dock left after a tab is dragged out of a floating group emits
    // no QDockWidget signal). Used to schedule single-dock-group cleanup.
    void childEvent(QChildEvent* e) override;
    bool eventFilter(QObject* obj, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    enum class SelectRefineOp {
        None,
        Feather,
        Grow,
        Shrink,
        Border,
        Smooth
    };

    void clearSelectRefinePreview();
    void applySelectRefinePreview(SelectRefineOp op, int value);
    void openRefineEdgeDialog();

    struct DocumentTab {
        QString name;
        QString currentProjectPath;
        // Absolute path of the file this tab was opened from (project, RAW or
        // plain image) — empty for untitled/new documents. Used by Open Recent
        // to detect an already-open file and activate its tab instead of
        // reopening it. Distinct from currentProjectPath, which only tracks the
        // .hburn Save/Save As target.
        QString sourcePath;
        bool isDirty = false;
        // The .hburn this tab's document belongs to. Owned by ContainerRegistry;
        // the tab only borrows a reference, which is what keeps the container
        // (and every embedded document in it) alive while any of its tabs is
        // open — and keeps it alive after they all close, if a Linked
        // reference from another project still points at it.
        std::shared_ptr<DocumentContainer> container;
        // Shared, not unique: a project tab's document is also held by the
        // container, so neither side may own it exclusively. An undo in the
        // parent that removes a Smart Object instance must not invalidate the
        // child tab, and closing the child tab must not destroy a document the
        // file still has to save — refcount gives both.
        //
        // For a tab editing a Smart Object's CONTENTS this is the container's
        // open edit session: an isolated working copy, not the stored document
        // (DocumentContainer::beginEditSession). Ctrl+S commits it; closing the
        // tab discards it.
        std::shared_ptr<Document> document;
        // Which document of `container` this tab edits. Equals
        // container->rootId() for an ordinary project tab.
        SmartObjectDocId docId;
        QWidget* page = nullptr;
        CanvasView* canvas = nullptr;
        OperationFlowPanel* operationFlowPanel = nullptr;
        std::unique_ptr<ImageController> controller;
    };

    void showLayerStylesDialog(int flatIndex);
    void refreshLayerPanel();
    void refreshPropertiesPanel();

    // Drag-and-drop of image file(s): when a document is already open, asks
    // whether to open them as a new document or insert them into the active
    // canvas as new layers. Cancel discards the drop.
    enum class DroppedImageAction { OpenAsNewDocument, InsertIntoCanvas, Cancel };
    DroppedImageAction askDroppedImageAction();
    // Opens dropped image file(s) directly as a new document: reuses the same
    // color-management-aware open pipeline as Open Image (prepareImageForOpenWithDialogs),
    // then imports every path as a layer via ImageController::importExternalImages.
    // Returns false if the user canceled before a tab was created.
    bool openDroppedImagesAsNewDocument(const QStringList& paths);
    // Shared tail of both drop destinations (new document and insert into the
    // active canvas): splits `paths` by extension so every registered vector
    // format is imported as geometry (ImageController::importVectorDocument)
    // while every other supported path still rasterizes as a layer
    // (ImageController::importExternalImages).
    // Returns true if at least one path imported.
    bool importDroppedPaths(const QStringList& paths, const QPointF& dropCanvasNdc);

    // Structural layer operations shared by the Layer menu actions and the
    // ShortcutManager callbacks (single source of truth for the behaviour).
    void refreshLayersUi();         // canvas sync + panel/properties/menu refresh
    void groupSelectedLayers();     // Ctrl+G
    void ungroupSelectedLayers();   // Ctrl+Shift+G
    void arrangeActiveLayer(int kind); // 0=forward 1=backward 2=front 3=back
    void moveSelectionOutOfGroup();

    // The Path menu's ten commands, as one enum, so the menu, the context
    // toolbar and the layer panel's context menu all dispatch through one
    // function instead of each wiring ten controller calls.
    enum class PathOperation {
        Combine, BreakApart,
        Union, Difference, Intersection, Exclusion,
        Offset,
        Division, Cut,
        Reverse, ObjectToPath,
        DeleteDuplicates
    };
    void runPathOperation(PathOperation op);
    // Offset Shapes: the only path operation with parameters, so the only one
    // that opens a dialog. Owns the dialog AND the canvas preview the dialog
    // drives, because the preview has to be torn down on every way out
    // (Apply, Cancel, closing the window).
    void openOffsetShapesDialog();
    void refreshOffsetShapesPreview();
    // The Helpers panel's Array button: the same modeless-window +
    // canvas-overlay shape the Offset dialog above uses.
    void openArrayDialog();
    void refreshArrayPreview();
    // The Helpers panel's Material Test button: same shape again, but there
    // is no selection to act on (it creates art from nothing), so it is
    // gated on a document being open rather than on canArraySelection().
    void openTestGridDialog();
    void refreshTestGridPreview();
    // Delete Duplicates, shared by the Path menu, the Selection tool's context
    // toolbar and the check that runs after a vector import.
    //
    // `Prompt::Always` asks before removing anything and stays SILENT when
    // there is nothing to remove: that is the import case, where the user did
    // not ask for this and a clean file must not be interrupted to be told so.
    // `Prompt::Never` is the explicit gesture -- it runs, and reports what it
    // did (including "nothing") in the viewport status strip.
    enum class DuplicatePrompt { Always, Never };
    void deleteDuplicatePaths(DuplicatePrompt prompt);
    // Dispatches a ToolOptionsBar::ObjectCommand from the Selection tool's
    // context toolbar.
    void runObjectCommand(int command);
    void onImportVectorFile();
    void onExportSvg();
    void toggleActiveClipping();    // Ctrl+Alt+G (Create/Release Clipping Mask)
    // Applies a numeric Transform-panel edit (W/H/X/Y/rotation) to the active
    // layer through the centralized transform path. `field` is a
    // PropertiesPanel::TransformField; `value` is mm or degrees, and
    // `proportionsLocked` comes directly from the widget that initiated the edit.
    void applyPropertiesTransformEdit(int field, double value, bool proportionsLocked);

    // What the Properties panel's Transform section is measuring and editing:
    // one layer, a Group as a unit, or a multi-selection as one composite
    // entity. Resolved in ONE place so the displayed numbers and the numeric
    // edits can never be describing different boxes.
    struct TransformTarget {
        QTransform frame;                   // canvas-NDC visual frame
        LayerTreeNode* node = nullptr;      // null for a multi-selection
        std::vector<LayerTreeNode*> nodes;  // everything a world delta reaches
        PropertiesPanel::LayerKind kind = PropertiesPanel::LayerKind::None;
        bool valid = false;
        bool canTransform = false;
    };
    TransformTarget currentTransformTarget() const;
    void refreshTransformOptionsBar();
    // Pushes the active document's canvas metrics into the Properties panel's
    // Document/Canvas page (shown when no layer is selected).
    void refreshPropertiesDocumentPage();
    // Document-page canvas edits — all routed through the existing resize logic.
    void applyCanvasSizeEdit(int field, double value);   // resize canvas (no resample)
    void refreshHistoryPanel();
    std::vector<QString> openDocumentLabels() const;
    void updateStatusFromDocument();
    // Mirrors the active document's canvas display mode onto the status-bar
    // toggle; the mode is per document, so a tab switch has to re-sync it.
    void updateCamViewButton();
    // Syncs the status bar's toolpaths toggle label and applies it to every
    // open tab's canvas -- the one control for the overlay now that the
    // Design/Prepare/Burn mode switcher is gone.
    void updateToolpathsButton();
    void setBottomPanel(BottomPanelType panel);
    void syncBottomPanelForActiveTab();
    void applyBottomPanelTheme();
    void updateOperationFlowHeaderActions();
    void updateConsolePanelState();
    // The Burn view's dock and the bottom panel watch the same controller;
    // pushing state to one and forgetting the other is how the two readouts
    // drift apart, so the bottom panel is refreshed from the controller in
    // one place.
    void syncMachineBottomPanel();
    void submitActiveJob();
    // Every Frame button routes here, so the active document reaches
    // MachineController::frame() and the outline traced is re-planned from
    // what is on the canvas right now.
    void frameActiveJob();
    // The Operation Flow panel's Burn button: opens the confirm-before-firing
    // workspace (BurnWorkspaceDialog) instead of submitting straight away --
    // the job is only sent once the dialog's own Start Job verb is used.
    void openBurnWorkspace();
    // Start From / Job Origin for the selected machine: applied to the
    // controller (which re-places any plan on screen) and persisted with the
    // profile, the one place every other UserMachineConfig choice lives.
    void applyJobPlacement(StartFrom startFrom, cam::JobOrigin jobOrigin);
    QString documentFileName(const DocumentTab& tab) const;
    QString documentTabTitle(const DocumentTab& tab) const;
    void updateDirtyUi();
    void markActiveTabDirty(bool dirty = true);
    bool ensureTabCanBeDiscardedOrSaved(int index);
    bool saveProjectForTab(int index, bool saveAs);
    bool loadProjectAsNewTab(const QString& path);
    // Opens an embedded .hburn resource as a fresh untitled-on-disk project
    // tab (not registered in ContainerRegistry or RecentFilesManager, so Save
    // prompts via Save As).
    bool openBundledProjectAsNewTab(const QString& resourcePath);
    bool adoptContainerAsNewTab(const std::shared_ptr<DocumentContainer>& container,
                                const QString& tabName,
                                const QString& path);
    void showProgress(const QString& title, const QString& message, bool cancelable);
    void beginProgressDelayed(const QString& title, const QString& message, bool cancelable);
    void setProgress(int value);
    void setMessage(const QString& message);
    void closeProgress();
    bool wasCanceled() const;
    void handleProgressCancel();
    void setupAgents();
    void reloadRulerGuideSettingsForTabs();
    void updateRulerGuideActionStates();
    // Mutates the persisted ruler/guide overlay settings, then reloads the tabs
    // and re-syncs the View-menu + Properties-panel controls. Single source of
    // truth shared by the View menu and the Properties panel's Rulers & Grids
    // section.
    void applyRulerGuideSetting(const std::function<void(RulerGuideSettings&)>& mutate);
    // Mutates the persisted Grid section preference, then reloads the tabs
    // and re-syncs the Properties panel's Grid controls.
    void applyGridSetting(const std::function<void(GridSettings&)>& mutate);
    void updateToolBarLayout();
    void syncGenerativeFillPanelController();
    void applyViewportStatusBarTheme();
    // Keeps the two Status Bar snap toggles showing the persisted settings.
    void updateSnapStatusButtons();
    void showViewportStatusMessage(const QString& message, int timeoutMs,
                                   const QString& iconPath = QString());
    // Shared by MachinePanel's combo and ManageMachinesScreen's "Set Active"
    // (feat-discovery-machine.md §8) -- applies the profile to
    // MachineController AND keeps MachinePanel's own combo in sync,
    // regardless of which of the two actually triggered the change.
    void applyMachineProfile(MachineId id);
    // Derives the canvas's work-area overlay from the selected machine --
    // called whenever the profile, the active canvas or the view mode
    // changes. See the .cpp.
    void syncCanvasWorkArea();
    // Keeps the Go To Position tool's read-out honest about the machine it is
    // aiming at -- called from the same handlers that re-enable the manual
    // verbs, because it answers the same question they do.
    void syncCanvasGoToPosition();
    // The canvas was clicked with the Go To Position tool. `canvas` is the
    // view that asked rather than the active one, so the marker goes back
    // where the click came from.
    void onGoToPositionRequested(CanvasView* canvas, geometry::PointUm workUm);
    // Why such a click cannot move the head right now (empty when it can),
    // and the caution a move that DOES go out carries. One answer each, read
    // by the click AND by the read-out that previews it, so what the operator
    // is promised and what happens cannot drift apart.
    QString goToPositionRefusal() const;
    QString goToPositionCaution() const;
    // Both "Go to position" buttons (the Machine tab's action grid and the
    // Burn view's MachinePanel): pick a saved position out of the Preset
    // Manager in selection mode, then drive to it through the same path a
    // canvas click takes, so the two ways of asking cannot drift apart.
    void goToSavedPosition();
    void openManageMachinesDialog();
    void openMachineCalibrationDialog();
    bool ensureActiveMachineCalibrated(const QString& actionName, bool continueAfterWizard = false);
    void openPresetManagerDialog();
    // Pre-calculates the active document on the embedded firmware and plays it
    // back on a timeline. Connects nothing, sends nothing to a machine and
    // leaves the selected machine alone, whichever one it is.
    void openPreviewWindow();
    // The virtual machine's own window: opened or raised, never connected from
    // here, and never a reason to change which machine is selected.
    void openVirtualMachineWindow();
    // Follows the physical machine using the reports the session already
    // collects. Opens no connection and starts no polling of its own.
    void openLiveMonitorWindow();
    // The stock being cut, in work-space micrometres: the document's own
    // physical extent, which is the primary truth about how big the work is
    // (Document::physicalSizeMm) rather than its pixel size at some DPI.
    QRectF documentMaterialUm() const;
    // One window of each kind: a second would be a second observer of state
    // that has exactly one owner.
    QPointer<class VirtualMachineWindow> m_virtualMachineWindow;
    QPointer<class LiveMonitorWindow> m_liveMonitorWindow;
    // The Preview's whole episode -- progress dialog, off-thread calculation,
    // window and cancellation. It owns the window, so this class does not.
    class PreviewController* m_previewController = nullptr;
    // Sync the Move options bar's Distort/Perspective buttons (enabled state +
    // which mode is active) with the canvas and the active layer type.
    void updateDistortControls();

    // While the Move canvas tool is active, show its primary options unless an
    // explicit object-edit session was entered by double click.
    void applyMoveOptionsPage();

    enum class ObjectEditContext { None, Text, Shape };
    void enterObjectEditMode(int flatIndex, int textCharIndex = -1);
    bool exitObjectEditMode();

    bool syncTextOptionsBar(LayerTreeNode* node);

    // Push a shape layer's style/metadata into the Shape options bar (and the
    // canvas shape-tool defaults) when explicit object editing begins. Returns
    // true if `node` is a shape layer.
    bool syncShapeOptionsBar(LayerTreeNode* node);
    // Pushes `node`'s (or the active single shape layer's) W/H/X/Y/rotation (mm)
    // into the Shape context bar's Transform fields, same measurement as the
    // Properties panel's Transform section (computeFrameMetrics + anchor).
    // Disables the fields when no single shape layer is active.
    void refreshShapeTransformFields(LayerTreeNode* node = nullptr);

    void execToolDialog(class ToolDialog* dlg, const QString& toolName,
                         const QVariantMap& defaultParams);

    // Opens Settings on `page`, modeless and single-instance, calling
    // `onFinished` with the dialog's result when it closes. Modeless because the
    // Interface page hosts a colour picker (guide colour) whose eyedropper has to
    // click the canvas — exec() would swallow every one of those clicks. Follows
    // execToolDialog's pattern: Qt::Tool + show() + deleteLater.
    void showAppSettings(int page, std::function<void(int)> onFinished = {});

    void showNewDocumentDialog(const DocumentSettings* initialSettings = nullptr);
    void createDocumentFromSettings(const DocumentSettings& settings);
    void onHomeTemplateRequested(const QString& name, int width, int height);
    int tabWidgetIndexForDocument(int documentIndex) const;
    int documentIndexForTabWidget(int tabWidgetIndex) const;
    void onTabMoved(int from, int to);
    void syncDocumentTabOrder();
    void setHomeDockMode(bool homeActive);
    DocumentTab& createTab(const QString& name, const QSize& size);
    // Opens an existing document of `container` in a new tab, sharing it rather
    // than copying it (Smart Object "Edit Contents", and the tail of createTab).
    DocumentTab& createTabForDocument(const QString& name,
                                      const std::shared_ptr<DocumentContainer>& container,
                                      const SmartObjectDocId& docId);
    // Shared tail of onOpenFile() and Open Recent: dispatches `path` to the
    // project (.hburn) or plain-image open flow by extension. Centralizing
    // this means both entry points register successful opens with
    // RecentFilesManager the same way and never grow a parallel open path.
    void openPathAsNewTab(const QString& path);
    // Opens `path` as a plain image document (imageCodecRegistry() + the
    // colour-management dialogs), off the UI thread. Extracted from
    // onOpenFile() so Open Recent can reuse it verbatim.
    void openImageFileAsNewTab(const QString& path);
    // File > Open Recent item handler: activates the tab already showing
    // `path` if there is one, offers to remove `path` from the list if it no
    // longer exists, otherwise opens it via openPathAsNewTab().
    void onOpenRecentFile(const QString& path);
    // Rebuilds the Open Recent submenu from RecentFilesManager::files() —
    // connected to the submenu's aboutToShow() so it is always current.
    void rebuildOpenRecentMenu();
    // Current flat index of `node` in `doc`, or -1 if it is no longer there.
    // Needed because a non-modal window (Hazor Develop) outlives the index it
    // was opened with, and may be applied while another tab is active.
    // Index of the tab already editing (container, docId), or -1. One tab per
    // document: a second one would mean two CommandHistories over the same
    // Document.
    int tabIndexForDocument(const DocumentContainer* container,
                            const SmartObjectDocId& docId) const;
    // Tab that owns `container`'s file name and dirty state (its root
    // document's tab), or `fallbackIndex` when that tab is not open.
    int rootTabIndexForContainer(const DocumentContainer* container,
                                 int fallbackIndex) const;
    // Tears one tab down (GL cleanup, panel detach, erase) with no save prompt
    // and no companion-tab handling — onTabCloseRequested() owns those.
    // Erasing the tab does NOT destroy its Document: the container holds it too.
    void closeTabAt(int index);

    // Ctrl+S on an embedded Smart Object's tab: commits the content (refreshes
    // every instance of it) and marks the project unsaved, WITHOUT writing the
    // .hburn. Embedded content reaches the disk when the project itself is saved
    // — see saveProjectForTab().
    bool commitEmbeddedContent(int index);
    // Marks a container's root tab unsaved whichever tab is active. Used when a
    // change reaches a project indirectly: committed embedded content, or a
    // Smart Object render that changed a document's stored representation.
    void markContainerRootDirty(const std::shared_ptr<DocumentContainer>& container);

    // ── Smart Objects ───────────────────────────────────────────────────
    // Opens (or reactivates) the tab that edits the Smart Object at
    // `flatIndex`. Embedded content becomes a tab over the container's own
    // document; a Linked one opens its .hburn as an ordinary project tab. Mirrors
    // Identity is tracked by node, not by flat index.
    void editSmartObjectContents(int flatIndex);
    void convertSelectionToSmartObject();
    void placeSmartObject(bool linked);
    // Single entry point for the Layers-panel context menu: selects the layer
    // the menu was opened on, then runs the same slot the Layer ▸ Smart Objects
    // action runs. Nothing is reimplemented here.
    void runSmartObjectCommand(int flatIndex, LayerSmartObjectCommand command);
    void newSmartObjectViaCopy();
    void replaceActiveSmartObjectContents();
    void relinkActiveSmartObject();
    void updateActiveSmartObjectContent();
    void convertActiveSmartObjectStorage(bool toLinked);
    // Coalesces "something changed" into one refresh pass. A Smart Object
    // re-render is a full document composite, so an edit on embedded
    // content must not schedule one per dab.
    void scheduleSmartObjectRefresh();
    void flushSmartObjectRefresh();
    void onSmartObjectRenderCommitted(const std::shared_ptr<DocumentContainer>& container,
                                      const QStringList& affectedDocuments,
                                      bool marksDirty);
    // Controller of the tab that owns `container`'s cascade (its root
    // document's tab), or null.
    ImageController* rootControllerForContainer(const DocumentContainer* container) const;
    static int flatIndexOfNodeIn(const Document* doc, const LayerTreeNode* node);
    CanvasView* activeCanvas() const;
    Document* activeDocument() const;
    ImageController* activeController() const;

    QTabWidget* m_tabWidget = nullptr;
    HomeWorkspace* m_homeWorkspace = nullptr;
    std::vector<DocumentTab> m_tabs;
    bool m_restoringHomeTab = false;
    // In-memory only: entering Home temporarily hides the editing docks, while
    // this snapshot preserves their visibility, tab groups, sizes and floating
    // geometry for the next document tab. It is never written to QSettings
    // directly — captureWorkspaceState() reads it so that a workspace saved
    // from the Home tab still describes the editing layout.
    QByteArray m_documentDockState;
    bool m_homeDockMode = false;

    WorkspaceManager* m_workspace = nullptr;
    QMenu* m_workspacesMenu = nullptr;

    // ── Smart Object refresh debounce (see scheduleSmartObjectRefresh) ──
    QTimer* m_smartObjectRefreshTimer = nullptr;
    QAction* m_smartObjectConvertAction = nullptr;
    QAction* m_smartObjectPlaceEmbeddedAction = nullptr;
    QAction* m_smartObjectPlaceLinkedAction = nullptr;
    QAction* m_smartObjectViaCopyAction = nullptr;
    QAction* m_smartObjectReplaceAction = nullptr;
    QAction* m_smartObjectEditAction = nullptr;
    QAction* m_smartObjectRelinkAction = nullptr;
    QAction* m_smartObjectUpdateAction = nullptr;
    QAction* m_smartObjectToEmbeddedAction = nullptr;
    QAction* m_smartObjectToLinkedAction = nullptr;
    QMenu* m_smartObjectMenu = nullptr;
    int m_activeTabIndex = -1;

    Document* m_doc = nullptr;
    CanvasView* m_canvas = nullptr;
    ImageController* m_ctrl = nullptr;
    ObjectEditContext m_objectEditContext = ObjectEditContext::None;
    ObjectId m_objectEditId = kInvalidObjectId;

    LayerPanel* m_layerPanel = nullptr;
    PropertiesPanel* m_propsPanel = nullptr;
    HistogramPanel* m_histogramPanel = nullptr;
    HistoryPanel* m_historyPanel = nullptr;
    HelpersPanel* m_helpersPanel = nullptr;
    MachinePanel* m_machinePanel = nullptr;
    JobProgressPanel* m_jobProgressPanel = nullptr;
    MachineController* m_machineController = nullptr;
    // Physical machines the operator explicitly chose to operate without
    // calibrating during THIS app session (in-memory only; prompts once again
    // on the next launch until calibration is actually completed).
    QSet<MachineId> m_uncalibratedSessionApproved;
    ToolOptionsBar* m_toolBar = nullptr;
    ToolsPanel* m_toolsPanel = nullptr;
    AlignBar* m_alignBar = nullptr;
    SwatchesPanel* m_swatchesPanel = nullptr;
    ColorMixerPanel* m_colorMixerPanel = nullptr;
    ColorPaletteBar* m_colorPaletteBar = nullptr;
    QSplitter* m_workspaceSplitter = nullptr;
    QStackedWidget* m_bottomPanelHost = nullptr;
    MachineBottomPanel* m_machineBottomPanel = nullptr;
    ConsolePanel* m_consoleBottomPanel = nullptr;
    BottomPanelBar* m_bottomPanelBar = nullptr;
    BottomPanelType m_activeBottomPanel = BottomPanelType::None;
    int m_bottomPanelHeight = 352;
    QWidget* m_viewportStatusBar = nullptr;
    QLabel* m_statusIconLabel = nullptr;
    QLabel* m_statusMessageLabel = nullptr;
    ZoomComboBox* m_zoomCombo = nullptr;
    QPushButton* m_statusSnapGridBtn = nullptr;
    QPushButton* m_statusSnapObjectsBtn = nullptr;
    QPushButton* m_statusCamViewBtn = nullptr;
    QPushButton* m_statusToolpathsBtn = nullptr;
    QPushButton* m_statusZoomFitBtn = nullptr;
    QPushButton* m_statusZoom100Btn = nullptr;
    CustomShapesPanel* m_customShapesPanel = nullptr;
    QDockWidget* m_customShapesPanelDock = nullptr;
    bool m_customShapesPanelFirstShown = false;
    bool m_customShapeIconPreloadFinished = false;
    bool m_dockMaintenanceScheduled = false; // a deferred maintenance pass is queued
    bool m_inDockMaintenance = false;        // guards reentrancy during maintenance
    QDockWidget* m_generativeFillDock = nullptr;
    GenerativeFillDialog* m_generativeFillPanel = nullptr;

    // Right-side panel docks (each individually dockable). Held as members so
    // resetDockLayout() can restore the default arrangement.
    QDockWidget* m_layersDock = nullptr;
    QDockWidget* m_histogramDock = nullptr;
    QDockWidget* m_propsDock = nullptr;
    QDockWidget* m_helpersDock = nullptr;
    QDockWidget* m_colorDock = nullptr;
    QDockWidget* m_swatchesDock = nullptr;
    QDockWidget* m_historyDock = nullptr;

    ToolExecutor* m_toolExecutor = nullptr;
    McpServer* m_mcpServer = nullptr;
    AgentController* m_agentController = nullptr;
    AgentPresetManager* m_presetManager = nullptr;
    ColorEngine* m_colorEngine = nullptr;

    TitleBar* m_titleBar = nullptr;
    bool m_useCustomTitleBar = false;

    QLabel* m_coordLabel = nullptr;
    QLabel* m_sizeLabel = nullptr;
    QLabel* m_colorProfileLabel = nullptr;
    QTimer* m_statusMessageTimer = nullptr;

    ProgressDialog* m_progressDialog = nullptr;
    QTimer* m_progressShowTimer = nullptr;
    QString m_pendingProgressTitle;
    QString m_pendingProgressMessage;
    bool m_pendingProgressCancelable = false;
    bool m_progressActive = false;
    uint64_t m_activeProgressJobId = 0;
    QPointer<ImageController> m_progressController;

    // Dialogs that used to run under exec() and are now modeless, so that the
    // colour pickers they host can reach the canvas with the eyedropper. Being
    // modeless leaves their menu item clickable while one is open, so each gets a
    // single-instance guard: a second invocation raises the open dialog.
    // m_menuColorDlg covers the colour-only commands (Fill Layer, New Solid
    // Color Layer).
    QPointer<QDialog> m_menuColorDlg;
    QPointer<class AppSettingsDialog> m_settingsDlg;
    QPointer<QDialog> m_canvasSizeDlg;
    QPointer<QDialog> m_newDocumentDlg;
    // Offset Shapes is modeless, so a second invocation has to raise the open
    // window rather than stack another one over it.
    QPointer<QDialog> m_offsetShapesDlg;
    QPointer<QDialog> m_arrayDlg;
    QPointer<QDialog> m_testGridDlg;

    // AI Select loading dialog (separate from the ImageController-driven progress
    // above; cancellation routes to the AI controller, not a long-operation job).

    QMenu* m_openRecentMenu = nullptr;
    QAction* m_importAction = nullptr;
    QAction* m_addLayerAction = nullptr;
    QAction* m_newLayerContainerAction = nullptr;
    QAction* m_removeLayerAction = nullptr;
    QAction* m_duplicateLayerAction = nullptr;
    QMenu* m_adjustmentLayerMenu = nullptr;
    QAction* m_fillLayerAction = nullptr;
    QAction* m_mergeVisibleAction = nullptr;
    QAction* m_mergeDownAction = nullptr;
    QAction* m_mergeLayersAction = nullptr;
    QAction* m_flattenImageAction = nullptr;
    QAction* m_rasterizeLayerAction = nullptr;
    // Layer ▸ Create/Release Clipping Mask — one action whose label follows the
    // selection (see updateLayerMenuState).
    QAction* m_clippingMaskAction = nullptr;
    // ── Path menu ── enabled state refreshed by updatePathMenuState().
    QAction* m_pathCombineAction = nullptr;
    QAction* m_pathBreakApartAction = nullptr;
    QAction* m_pathUnionAction = nullptr;
    QAction* m_pathDifferenceAction = nullptr;
    QAction* m_pathIntersectionAction = nullptr;
    QAction* m_pathExclusionAction = nullptr;
    QAction* m_pathOffsetAction = nullptr;
    QAction* m_pathDivisionAction = nullptr;
    QAction* m_pathCutAction = nullptr;
    QAction* m_pathReverseAction = nullptr;
    QAction* m_pathObjectToPathAction = nullptr;
    QAction* m_pathDeleteDuplicatesAction = nullptr;
    // ── Helpers menu ── enabled state refreshed by updatePathMenuState(),
    // alongside m_helpersPanel (the same "what can this selection do"
    // question). Offset Shapes reuses m_pathOffsetAction rather than a
    // fourth action, since it is the exact same command.
    QAction* m_helpersArrayAction = nullptr;
    QAction* m_helpersMaterialTestAction = nullptr;
    QAction* m_layerStylesAction = nullptr;
    QAction* m_flipHorizontalAction = nullptr;
    QAction* m_flipVerticalAction = nullptr;
    QAction* m_resizeLayerAction = nullptr;
    QAction* m_colorAdjAction = nullptr;
    QAction* m_gaussianAction = nullptr;
    QAction* m_medianAction = nullptr;
    QAction* m_boxBlurAction = nullptr;
    QAction* m_bilateralBlurAction = nullptr;
    QAction* m_motionBlurAction = nullptr;
    QAction* m_radialBlurAction = nullptr;
    QAction* m_zoomBlurAction = nullptr;
    QAction* m_sharpenAction = nullptr;
    QAction* m_posterizeAction = nullptr;
    QAction* m_thresholdAction = nullptr;
    QAction* m_edgesAction = nullptr;
    QAction* m_grayscaleAction = nullptr;
    QAction* m_invertAction = nullptr;
    QAction* m_noiseAction = nullptr;
    QAction* m_removeBgAction = nullptr;
    QAction* m_layerMaskAddAction = nullptr;
    QAction* m_layerMaskRemoveAction = nullptr;
    QAction* m_layerMaskApplyAction = nullptr;
    QAction* m_layerMaskToggleAction = nullptr;
    QAction* m_layerMaskFromSelAction = nullptr;
    QAction* m_layerMaskInvertAction = nullptr;
    QAction* m_layerMaskCopyAction = nullptr;
    QAction* m_layerMaskPasteAction = nullptr;
    QAction* m_layerMaskClearAction = nullptr;
    QAction* m_showColorPaletteAction = nullptr;
    QAction* m_showRulersAction = nullptr;
    QAction* m_showGuidesAction = nullptr;
    QAction* m_lockGuidesAction = nullptr;
    QAction* m_enableSnapAction = nullptr;
    QAction* m_snapToGridAction = nullptr;
    QAction* m_snapToObjectsAction = nullptr;
    QAction* m_snapToCanvasAction = nullptr;
    QAction* m_snapToGuidesAction = nullptr;
    QAction* m_overscrollAction = nullptr;
    QAction* m_proofColorsAction = nullptr;

    QImage m_selectRefineBaseMask;
    bool m_selectRefineBaseActive = false;
    SelectRefineOp m_selectRefineOp = SelectRefineOp::None;
    // Guards the selectionChanged-driven base invalidation while the refine
    // itself is mutating the selection.
    bool m_inSelectRefine = false;

    // ── Dock title bars ──────────────────────────────────────────────────────
    // A dock tabified inside the main window already shows its name on the tab,
    // so Qt's own title bar under it only repeats the information. Collapse it
    // there and keep it everywhere else: for a floating panel the title bar is
    // the only handle to move or close it (on X11/Wayland Qt draws no native
    // frame for dock windows).
    // Every panel dock that participates in this, in one place.
    QList<QDockWidget*> panelDocks() const;
    bool isDockTabbedInMainWindow(QDockWidget* dock) const;
    void updateDockTitleBar(QDockWidget* dock);
    void refreshDockTitleBars();
    // restoreState() rebuilds Qt's private dock tab bars and group windows,
    // and those fresh widgets do not reliably inherit the application
    // stylesheet. Every caller of restoreState() must queue this.
    void scheduleRestoredDockChromeRefresh();
    // Deferred + coalesced, and never swaps title bars mid-drag.
    void scheduleDockTitleBarRefresh();
    // Subscribes a dock to the signals that can change its tabbed state.
    void watchDockTitleBar(QDockWidget* dock);
    bool m_dockTitleBarRefreshScheduled = false;
};
