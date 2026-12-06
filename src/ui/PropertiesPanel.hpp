#pragma once

#include <QColor>
#include <QSize>
#include <QString>
#include <QWidget>

class QLabel;
class QSlider;
class QDoubleSpinBox;
class QPushButton;
class QToolButton;
class QScrollArea;
class QWidget;
class AppCheckBox;
class AppComboBox;
class AlignBar;
class ScrubbableValueInput;
class TransformFieldsWidget;
class ImageController;
class CurvesEditorWidget;
class ColorBalanceAdjustmentWidget;
class HueSaturationAdjustmentWidget;
class ToneAdjustmentWidget;
class CollapsibleSection;

class PropertiesPanel : public QWidget {
    Q_OBJECT

public:
    // Which numeric transform field was committed (matches the order used by the
    // panel rows). Kept in sync with MainWindow's handler.
    enum TransformField { FieldWidth = 0, FieldHeight, FieldX, FieldY, FieldRotation };

    // Type of the active layer; drives which sections (and which header icon/label)
    // the panel shows. None hides the whole layer-transform interface.
    enum class LayerKind { None, Pixel, Text, Shape, Group, Layer, Multiple };

    // Transform anchor / reference point: the nine positions on the selection's
    // bounding box, as a 3x3 grid read left-to-right, top-to-bottom. Whichever
    // one is active is the point X/Y report and the point that STAYS PUT when
    // width, height or rotation is edited — so resizing from Bottom Right grows
    // the object up and to the left.
    enum class TransformAnchor {
        TopLeft = 0, TopCenter, TopRight,
        MiddleLeft, Center, MiddleRight,
        BottomLeft, BottomCenter, BottomRight
    };

    explicit PropertiesPanel(QWidget* parent = nullptr);

    void setController(ImageController* ctrl);

    // Header + Transform/Align/Quick-Actions interface. Pass LayerKind::None to
    // hide everything (no layer, or an unsupported type). `canTransform` reflects
    // whether the layer may be moved/scaled (false => fields shown but disabled).
    void setLayerTransformInfo(LayerKind kind,
                               double widthMm, double heightMm,
                               double posX, double posY,
                               double rotationDeg,
                               bool canTransform);

    // Whether the constrain-proportions (link) toggle is active. MainWindow reads
    // this when handling a W/H edit so it can scale the other dimension to match.
    bool proportionsLocked() const;

    // The active reference point. MainWindow reads this when applying a
    // numeric W/H/X/Y/rotation edit.
    TransformAnchor transformAnchor() const { return m_transformAnchor; }
    // Distribute needs three or more objects; MainWindow knows the count.
    void setDistributeEnabled(bool enabled);
    // Mirrors the main context bar's Align To selector without re-emitting.
    void setAlignTarget(int target);

    // ── Document / Canvas page (shown when no layer is selected) ──
    // Pushes the active document's canvas metrics into the Document page. The
    // panel only displays + forwards edits; MainWindow owns all resize logic.
    void setDocumentInfo(double widthMm, double heightMm);
    // Switches the visible view to the Document/Canvas page.
    void showDocumentProperties();
    // Whether the Canvas section's constrain-proportions toggle is active.
    bool canvasProportionsLocked() const;
    // Reflects the active document's virtual canvas backdrop colour.
    void setCanvasBackgroundColor(const QColor& color);
    // Reflects the current ruler visibility + unit without emitting signals.
    void setRulerGuideState(bool rulersVisible, int unit);
    // Reflects the current Grid section state without emitting signals.
    void setGridState(bool visible, double spacingMm, const QColor& color);

    // ── Smart Object section ──
    // What the panel shows about a Smart Object instance. The panel displays
    // and forwards; resolving the reference and running the operations is
    // ImageController's job.
    struct SmartObjectInfo {
        bool valid = false;         // false hides the whole section
        QString documentName;
        bool linked = false;
        bool linkBroken = false;
        QString path;               // Linked only: resolved absolute path
        QSize sourceSize;
        double sourceDpi = 300.0;
        int instanceCount = 0;      // how many layers display this content
    };
    void setSmartObjectInfo(const SmartObjectInfo& info);

    void setMaskInfo(bool hasMask, float density, float feather);
    // Reflects the per-document rubylith overlay state without emitting signals.
    void setMaskOverlayState(bool visible, float opacity);
    void clear();

    // Swaps the panel to the Curves editor for the adjustment at `flatIndex`
    // (hosted here per the spec — same widget is reusable in a dialog later).
    void showCurvesEditor(int flatIndex);
    // Swaps the panel to the Color Balance editor for the adjustment at
    // `flatIndex`.
    void showColorBalanceEditor(int flatIndex);
    // Swaps the panel to the Hue/Saturation editor for the adjustment at
    // `flatIndex`.
    void showHueSaturationEditor(int flatIndex);
    // Exposure / Brightness / Contrast / Levels -- one editor, built from
    // adjustspec::params() for whichever of the four the node carries.
    void showToneEditor(int flatIndex);
    // Restores the default layer-properties view.
    void showLayerProperties();

    // Exposed so MainWindow can bridge the editor's image-pick requests to the
    // canvas eyedropper sampling.
    CurvesEditorWidget* curvesEditor() const { return m_curvesEditor; }
    HueSaturationAdjustmentWidget* hueSaturationEditor() const { return m_hueSaturationEditor; }

signals:
    void maskDensityChanged(float density);
    void maskFeatherBegin();
    void maskFeatherPreview(float radius);
    void maskFeatherCommit(float radius);
    void maskInvertRequested();
    void maskOverlayToggled(bool visible);
    void maskOverlayOpacityChanged(float opacity);  // 0..1

    // ── Transform / Align / Quick Actions (all shortcuts to existing editor logic) ──
    // A numeric field was committed (Enter / focus-out / scrub end). `field` is a
    // TransformField, `value` is in mm (W/H/X/Y) or degrees (rotation).
    void transformFieldEdited(int field, double value);
    void flipHorizontalRequested();
    void flipVerticalRequested();
    // Alignment button — `alignmentType` matches CanvasView::doAlignLayer (0..5).
    void alignRequested(int alignmentType);
    void alignTargetChanged(int target);   // 0 = Canvas, 1 = Selection
    // Distribute button — `mode` is an ImageController::DistributeMode value.
    void distributeRequested(int mode);
    // The reference point changed — a TransformAnchor value. X/Y are re-read
    // from the new anchor, so MainWindow refreshes the panel.
    void transformAnchorChanged(int anchor);
    void resetTransformRequested();
    // Quick Actions (Pixel only) — AI Object Selection shortcuts.
    void removeBackgroundRequested();
    void selectSubjectRequested();
    void aiUpscaleRequested();

    // ── Smart Object section ──
    void smartObjectEditRequested();
    void smartObjectUpdateRequested();
    void smartObjectRelinkRequested();

    // ── Document / Canvas page (all shortcuts to existing document logic) ──
    // A canvas dimension was committed. `field` is TransformField::FieldWidth or
    // FieldHeight; `value` is in mm. MainWindow owns the resize + proportion math.
    void canvasSizeEdited(int field, double value);
    // Preview is undo-less; accepted records one command from before to after.
    void canvasBackgroundColorPreviewed(const QColor& color);
    void canvasBackgroundColorChanged(const QColor& before, const QColor& after);
    // Rulers & Grids shortcuts.
    void rulersToggled(bool visible);
    void rulerUnitChanged(int unit);   // RulerUnit enum value
    // Grid section shortcuts.
    void gridToggled(bool visible);
    void gridSpacingChanged(double spacingMm);
    void gridColorChanged(const QColor& color);

private:
    // Paints colorSurface on the scroll wrapper only (objectName-scoped so child
    // controls keep their own theme); re-applied on themeChanged.
    void applyWrapperSurface();
    void buildTransformInterface(class QVBoxLayout* parentLayout);
    void buildDocumentInterface(class QVBoxLayout* parentLayout);
    void refreshCanvasBackgroundColorButton(const QColor& color);
    void refreshGridColorButton(const QColor& color);

    ImageController* m_controller = nullptr;

    QScrollArea* m_scroll = nullptr;         // surface-coloured scroll wrapper
    QWidget* m_layerSection = nullptr;       // default layer-properties view
    QWidget* m_documentSection = nullptr;    // document/canvas view (no layer)
    CurvesEditorWidget* m_curvesEditor = nullptr;
    ColorBalanceAdjustmentWidget* m_colorBalanceEditor = nullptr;
    HueSaturationAdjustmentWidget* m_hueSaturationEditor = nullptr;
    ToneAdjustmentWidget* m_toneEditor = nullptr;

    // ── Header ──
    QWidget* m_headerRow = nullptr;
    QLabel* m_headerIcon = nullptr;
    QLabel* m_headerLabel = nullptr;

    // ── Transform section ──
    CollapsibleSection* m_transformSection = nullptr;
    TransformFieldsWidget* m_transformFields = nullptr;
    QPushButton* m_flipHButton = nullptr;
    QPushButton* m_flipVButton = nullptr;
    // ── Reference point (3x3) ──
    QWidget* m_anchorGrid = nullptr;
    QToolButton* m_anchorButtons[9] = {};
    TransformAnchor m_transformAnchor = TransformAnchor::TopLeft;
    void refreshAnchorButtons();

    // ── Align section ──
    CollapsibleSection* m_alignSection = nullptr;
    AlignBar* m_alignBar = nullptr;
    QPushButton* m_distributeButtons[4] = {};

    // ── Quick Actions section ──
    CollapsibleSection* m_quickSection = nullptr;
    QPushButton* m_removeBgButton = nullptr;
    QPushButton* m_selectSubjectButton = nullptr;
    QPushButton* m_aiUpscaleButton = nullptr;

    // ── Layer Mask section ──
    CollapsibleSection* m_smartObjectSection = nullptr;
    QLabel* m_smartObjectNameLabel = nullptr;
    QLabel* m_smartObjectModeLabel = nullptr;
    QLabel* m_smartObjectPathLabel = nullptr;
    QLabel* m_smartObjectSizeLabel = nullptr;
    QLabel* m_smartObjectInstancesLabel = nullptr;
    QPushButton* m_smartObjectEditButton = nullptr;
    QPushButton* m_smartObjectUpdateButton = nullptr;
    QPushButton* m_smartObjectRelinkButton = nullptr;

    CollapsibleSection* m_maskSection = nullptr;
    QSlider* m_densitySlider = nullptr;
    QLabel* m_densityLabel = nullptr;
    QSlider* m_featherSlider = nullptr;
    QLabel* m_featherLabel = nullptr;
    QPushButton* m_invertButton = nullptr;
    AppCheckBox* m_overlayCheck = nullptr;
    QLabel* m_overlayOpacityTitle = nullptr;
    ScrubbableValueInput* m_overlayOpacity = nullptr;

    // ── Document / Canvas page ──
    QPushButton* m_canvasLinkButton = nullptr;
    QDoubleSpinBox* m_canvasWInput = nullptr;
    QDoubleSpinBox* m_canvasHInput = nullptr;
    QDoubleSpinBox* m_canvasXInput = nullptr;
    QDoubleSpinBox* m_canvasYInput = nullptr;
    QPushButton* m_canvasBackgroundColorButton = nullptr;
    QColor m_canvasBackgroundColor;
    QToolButton* m_rulersToggle = nullptr;
    AppComboBox* m_unitCombo = nullptr;

    // ── Grid section ──
    QToolButton* m_gridToggle = nullptr;
    QDoubleSpinBox* m_gridSpacingInput = nullptr;
    QPushButton* m_gridColorButton = nullptr;
    QColor m_gridColor;
};
