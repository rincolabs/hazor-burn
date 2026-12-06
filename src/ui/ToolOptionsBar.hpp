#pragma once

#include <QToolBar>
#include <QColor>
#include <QHash>
#include <QPointer>
#include <QDialog>
#include <QVector>
#include "engine/ColorSamplerService.hpp"
#include "gradient/GradientTypes.hpp"
#include "transform/MeasureProbe.hpp"

class QStackedWidget;
class QWidget;
class QHBoxLayout;
class QSlider;
class QLabel;
class QPushButton;
class QButtonGroup;
class QComboBox;
class QCheckBox;
class QLineEdit;
class AppCheckBox;
class QFontComboBox;
class QDoubleSpinBox;
class QSpinBox;
class ScrubbableValueInput;
class GradientPresetManager;
class GradientPreviewWidget;
class PopupPanel;
class QToolButton;
class TransformFieldsWidget;

class ToolOptionsBar : public QToolBar {
    Q_OBJECT

public:
    explicit ToolOptionsBar(const QString& title, QWidget* parent = nullptr);

    void setAuxiliaryOptionsWidget(QWidget* widget);
    bool setAuxiliaryOptionsVisible(bool visible);
    void setTool(int tool);
    void setSubToolsForTool(int tool, const QVector<int>& subTools, int activeSubTool);
    void setActiveSubTool(int tool, int subTool);

    QPushButton* customShapesButton() const { return m_customShapesBtn; }

    QFont textFont() const;
    int textSize() const;
    bool textBold() const;
    bool textItalic() const;
    bool textUnderline() const;
    bool textStrikethrough() const;
    QColor textColor() const;
    int textAlign() const;
    double textTracking() const;
    double textLeading() const;

    // Crop contextual shortcuts (Etapa 2): driven by the ShortcutManager while
    // the Crop tool is active. They mutate the existing crop controls so the UI
    // and the emitted signals stay the single source of truth.
    void cycleCropGuide();     // O: None → Thirds → Golden → Grid → None
    void swapCropAspect();     // X: swap the aspect-ratio orientation (W ↔ H)

    void setTextFont(const QFont& font);
    void setTextSize(int size);
    void setTextBold(bool bold);
    void setTextItalic(bool italic);
    void setTextUnderline(bool underline);
    void setTextStrikethrough(bool strikethrough);
    void setTextColor(const QColor& color);
    void setTextAlign(int align);
    void setTextTracking(double tracking);
    void setTextLeading(double leading);
    void setForegroundColor(const QColor& color);
    void setBackgroundColor(const QColor& color);
    GradientDefinition gradientDefinition() const;

    // Selection-tool object commands, dispatched through one signal so the
    // context toolbar does not have to know about ImageController.
    enum class ObjectCommand {
        Group, Ungroup,
        BringToFront, BringForward, SendBackward, SendToBack,
        AlignLeft, AlignCenterH, AlignRight, AlignTop, AlignMiddleV, AlignBottom,
        DistributeHCentres, DistributeVCentres, DistributeHGaps, DistributeVGaps,
        FlipHorizontal, FlipVertical,
        PathCombine, PathBreakApart,
        PathUnion, PathDifference, PathIntersection, PathExclusion,
        PathDivision, PathCut,
        PathReverse, PathObjectToPath,
        PathDeleteDuplicates
    };
    // Enables the Selection tool's object controls for the current selection.
    //
    // `duplicateCandidateCount` is the one that is NOT about the selection:
    // Delete Duplicates falls back to the whole document when nothing is
    // selected, so its button is gated on what the operation would compare
    // rather than on what happens to be highlighted
    // (ImageController::duplicateCandidateCount).
    void setObjectContext(int selectionCount, bool canUngroup, int vectorPathCount,
                          bool canBreakApart, bool canConvertToPath,
                          int duplicateCandidateCount);
    // Mirrors the Properties panel's Align To selector without re-emitting.
    void setAlignTarget(int target);

    bool moveAutoSelect() const;
    int  moveAutoSelectTarget() const;
    bool showTransformControls() const;
    bool transformProportionsLocked() const;
    bool shapeTransformProportionsLocked() const;

signals:
    // Quick Selection's dab diameter in document pixels.
    void quickSelectSizeChanged(int size);
    void selectTypeChanged(int type);
    void selectModeChanged(int mode);
    void selectAntiAliasChanged(bool enabled);
    void selectAllClicked();
    void deselectClicked();
    void invertClicked();
    void generativeFillClicked();
    void cropToSelectionClicked();
    void refineEdgeClicked();
    void toleranceChanged(int value);
    void featherClicked(int radius);
    void growClicked(int pixels);
    void shrinkClicked(int pixels);
    void borderClicked(int pixels);
    void smoothClicked(int radius);

    void textFontChanged(const QFont& font);
    void textSizeChanged(int size);
    void textBoldChanged(bool bold);
    void textItalicChanged(bool italic);
    void textUnderlineChanged(bool underline);
    void textStrikethroughChanged(bool strikethrough);
    void textColorChanged(const QColor& color);
    // Live text colour preview while the colour dialog is open: every
    // intermediate colour, then one `keep` verdict when the dialog closes (OK =
    // keep + one undo step, Cancel = restore). See CanvasView::previewTextColor.
    void textColorPreviewChanged(const QColor& color);
    void textColorPreviewFinished(bool keep);
    void textAlignChanged(int align);
    void textTrackingChanged(double tracking);
    void textLeadingChanged(double leading);

    // Crop tool signals
    void cropAspectRatioChanged(const QSizeF& ratio);
    void cropCustomSizeChanged(int w, int h);
    void cropStraightenChanged(float angle);
    void cropGuideChanged(int type);
    void cropOverlayOpacityChanged(float opacity);
    void cropResetClicked();
    void cropCommitClicked();

    // Fill Bucket signals
    void fillBucketToleranceChanged(int value);
    void fillBucketColorChanged(const QColor& color);

    // Gradient tool signals
    void gradientDefinitionChanged(const GradientDefinition& definition);
    void gradientBlendModeChanged(int mode);
    void gradientOpacityChanged(int opacity);

    // Eyedropper tool signals
    void eyedropperSampleModeChanged(int mode);
    void eyedropperSampleSizeChanged(int size);
    void eyedropperForegroundPicked(const QColor& color);
    void eyedropperBackgroundPicked(const QColor& color);

    // Shape tool signals
    void shapeTypeChanged(int type);
    void shapeFillColorChanged(const QColor& color);
    void shapeFillEnabledChanged(bool enabled);
    void shapeStrokeColorChanged(const QColor& color);
    void shapeStrokeEnabledChanged(bool enabled);
    // Shared with the Pen tool's own stroke-width slider (createPenPage): the
    // Shape context bar no longer has a border-width field of its own.
    void shapeStrokeWidthChanged(int width);
    // Live preview of a selected shape layer's colours while the colour dialog
    // is open, then one `keep` verdict when it closes (OK = keep + a single undo
    // step, Cancel = restore). See ImageController::beginShapeDataPreview.
    void shapeFillColorPreviewChanged(const QColor& color);
    void shapeStrokeColorPreviewChanged(const QColor& color);
    void shapeColorPreviewFinished(bool keep);
    void shapeCornerRadiusChanged(int radius);
    void shapeSidesChanged(int sides);
    void openCustomShapesPanelRequested();

    // Zoom tool signals
    void zoomFitClicked();
    void zoomOriginalClicked();

    // Move tool signals
    // An ObjectCommand value (as int — Qt signal arguments stay metatype-free).
    void objectCommandRequested(int command);
    void alignTargetChanged(int target); // 0 = Canvas, 1 = Selection
    void moveAutoSelectChanged(bool enabled);
    void moveAutoSelectTargetChanged(int target);
    void moveShowTransformControlsChanged(bool show);
    void transformFieldEdited(int field, double value, bool proportionsLocked);
    void transformCancelClicked();
    void transformApplyClicked();
    void foregroundColorChanged(const QColor& color);
    void distortClicked();
    void perspectiveClicked();
    void distortResetClicked();
    void distortApplyClicked();
    // Trailing pair on the object context bar, right after Align/Distribute:
    // Burn and Preview reachable without opening the Operation Flow panel.
    void previewRequested();
    void burnRequested();

    // Pen / Node path tools
    void penModeChanged(int mode);
    // The Measure tool's whole read-out configuration travels as one struct:
    // every control on that page feeds the same measure::Options the canvas
    // measures with, and splitting it into six signals would only give the
    // canvas six chances to measure against a half-applied configuration.
    void measureOptionsChanged(const measure::Options& options);
    void penFinishClicked();
    void penCloseClicked();
    void pathInsertNodeClicked();
    void pathRemoveNodeClicked();
    void pathNodeTypeClicked(int type);
    void pathSegmentLineClicked();
    void pathSegmentCurveClicked();
    void pathToggleClosedClicked();
    void pathSplitClicked();
    void pathJoinClicked();
    void pathReverseClicked();

public slots:
    void setMoveAutoSelect(bool enabled);
    void setMoveAutoSelectTarget(int target);
    void setShowTransformControls(bool show);
    // Enable/disable + checked-state for the Distort/Perspective buttons.
    void setDistortControlsEnabled(bool enabled);
    void setDistortModeActive(int mode); // -1 none, 3 Distort, 4 Perspective
    // Reset button is shown only when the active layer actually has a warp.
    void setDistortResetEnabled(bool enabled);
    // Apply button is enabled while a distort edit session is active.
    void setDistortApplyEnabled(bool enabled);
    void showTransformOptions(bool show);
    void setTransformValues(double widthMm, double heightMm, double posX,
                            double posY, double rotationDeg);
    void setTransformFieldsEnabled(bool enabled);
    void setShapeType(int type);
    void setShapeFillColor(const QColor& color);
    void setShapeFillEnabled(bool enabled);
    void setShapeStrokeColor(const QColor& color);
    void setShapeStrokeEnabled(bool enabled);
    void setShapeStrokeWidth(int width);
    void setShapeCornerRadius(int radius);
    void setShapeSides(int sides);
    // Width/Height/X/Y/rotation of the active shape layer, in mm — the same
    // fields and semantics as the Properties panel's Transform section.
    void setShapeTransformValues(double widthMm, double heightMm, double posX,
                                 double posY, double rotationDeg);
    void setShapeTransformFieldsEnabled(bool enabled);
    void setPathContext(bool hasEditablePath, bool hasSelectedNodes,
                        bool hasSelectedSegment, bool canJoin,
                        bool penActive, bool canClose);

private slots:
    void pickColor();

private:
    QWidget* createSelectPage();
    QWidget* createSelectionOptionsContent();
    QWidget* createZoomPage();
    QWidget* createTextPage();
    QWidget* createMovePage();
    QWidget* createTransformPage();
    QWidget* createSkewPage();
    QWidget* createCropPage();
    QWidget* createFillBucketPage();
    QWidget* createEyedropperPage();
    QWidget* createShapePage();
    QWidget* createGradientPage();
    QWidget* createPenPage();
    QWidget* createNodePage();
    QWidget* createMeasurePage();
    QWidget* createGoToPositionPage();
    // Reads the Measure page's controls into one struct and emits it.
    void emitMeasureOptions();
    void setGradientDefinition(const GradientDefinition& definition);
    void refreshGradientPreview();
    void refreshGradientPresetMenu();
    void openGradientEditor();

    QCheckBox* m_moveAutoSelect = nullptr;
    // Selection-tool object controls (see setObjectContext).
    QPushButton* m_objectGroupBtn = nullptr;
    QPushButton* m_objectUngroupBtn = nullptr;
    QToolButton* m_objectArrangeBtn = nullptr;
    QVector<QPushButton*> m_objectAlignButtons;
    QVector<QPushButton*> m_objectDistributeButtons;
    QComboBox* m_objectAlignTargetCombo = nullptr;
    QVector<QPushButton*> m_objectTwoPathButtons;
    QPushButton* m_objectPathBreakApartBtn = nullptr;
    QPushButton* m_objectPathReverseBtn = nullptr;
    QPushButton* m_objectPathObjectToPathBtn = nullptr;
    QPushButton* m_objectPathDeleteDuplicatesBtn = nullptr;
    QComboBox* m_moveAutoSelectTarget = nullptr;
    QCheckBox* m_moveShowTransformControls = nullptr;
    TransformFieldsWidget* m_transformFields = nullptr;
    QPushButton* m_transformCancelBtn = nullptr;
    QPushButton* m_transformApplyBtn = nullptr;
    QPushButton* m_distortBtn = nullptr;
    QPushButton* m_perspectiveBtn = nullptr;
    QPushButton* m_distortResetBtn = nullptr;
    QPushButton* m_distortApplyBtn = nullptr;

    QWidget* m_optionsHost = nullptr;
    QHBoxLayout* m_optionsLayout = nullptr;
    QComboBox* m_measureUnitCombo = nullptr;
    QSpinBox* m_measurePrecisionSpin = nullptr;
    AppCheckBox* m_measureBetweenCb = nullptr;
    AppCheckBox* m_measureEndpointsCb = nullptr;
    AppCheckBox* m_measureDeltasCb = nullptr;
    AppCheckBox* m_measureAngleCb = nullptr;

    QStackedWidget* m_stack = nullptr;
    QWidget* m_auxiliaryOptionsWidget = nullptr;
    QPushButton* m_colorBtn = nullptr;

    ScrubbableValueInput* m_fillToleranceSlider = nullptr;
    QPushButton* m_fillColorBtn = nullptr;
    QColor m_foreground = Qt::black;
    QColor m_background = Qt::white;

    GradientPresetManager* m_gradientPresetManager = nullptr;
    QToolButton* m_gradientPreviewBtn = nullptr;
    QButtonGroup* m_gradientKindGroup = nullptr;
    QComboBox* m_gradientBlendModeCombo = nullptr;
    ScrubbableValueInput* m_gradientOpacityInput = nullptr;
    AppCheckBox* m_gradientReverseCb = nullptr;
    AppCheckBox* m_gradientDitherCb = nullptr;
    AppCheckBox* m_gradientTransparencyCb = nullptr;
    QComboBox* m_gradientMethodCombo = nullptr;
    GradientDefinition m_gradientDefinition;

    QButtonGroup* m_selectTypeGroup = nullptr;
    QButtonGroup* m_selectModeGroup = nullptr;
    QCheckBox* m_selectAntiAliasCb = nullptr;
    QHash<int, QPushButton*> m_selectTypeButtons;
    ScrubbableValueInput* m_selectToleranceSlider = nullptr;
    ScrubbableValueInput* m_selectSizeSlider = nullptr;
    QPushButton* m_selectionOptionsBtn = nullptr;
    PopupPanel* m_selectionOptionsPanel = nullptr;
    bool m_selectionOptionsSuppressClick = false;

    // Crop tool widgets
    QComboBox* m_cropRatioCombo = nullptr;
    QSpinBox* m_cropWidthSpin = nullptr;
    QSpinBox* m_cropHeightSpin = nullptr;
    ScrubbableValueInput* m_cropStraightenSlider = nullptr;
    QComboBox* m_cropGuideCombo = nullptr;
    ScrubbableValueInput* m_cropOverlaySlider = nullptr;
    QPushButton* m_cropResetBtn = nullptr;
    QPushButton* m_cropCommitBtn = nullptr;

    // Shape tool widgets
    QButtonGroup* m_shapeTypeGroup = nullptr;
    QPushButton* m_customShapesBtn = nullptr;
    AppCheckBox* m_shapeFillCb = nullptr;
    QPushButton* m_shapeFillColorBtn = nullptr;
    AppCheckBox* m_shapeStrokeCb = nullptr;
    QPushButton* m_shapeStrokeColorBtn = nullptr;
    TransformFieldsWidget* m_shapeTransformFields = nullptr;
    ScrubbableValueInput* m_shapeCornerRadiusSlider = nullptr;
    ScrubbableValueInput* m_shapeSidesInput = nullptr;
    QLabel* m_shapeCornerRadiusLabel = nullptr;
    QColor m_shapeFillColor{Qt::transparent};
    QColor m_shapeStrokeColor{Qt::black};

    // Pen / Node tool widgets
    QButtonGroup* m_penModeGroup = nullptr;
    QPushButton* m_penFinishBtn = nullptr;
    QPushButton* m_penCloseBtn = nullptr;
    AppCheckBox* m_penFillCb = nullptr;
    QPushButton* m_penFillColorBtn = nullptr;
    AppCheckBox* m_penStrokeCb = nullptr;
    QPushButton* m_penStrokeColorBtn = nullptr;
    ScrubbableValueInput* m_penStrokeWidthSlider = nullptr;
    QPushButton* m_pathInsertBtn = nullptr;
    QPushButton* m_pathRemoveBtn = nullptr;
    QVector<QPushButton*> m_pathNodeTypeButtons;
    QPushButton* m_pathLineBtn = nullptr;
    QPushButton* m_pathCurveBtn = nullptr;
    QPushButton* m_pathToggleClosedBtn = nullptr;
    QPushButton* m_pathSplitBtn = nullptr;
    QPushButton* m_pathJoinBtn = nullptr;
    QPushButton* m_pathReverseBtn = nullptr;

    QFontComboBox* m_fontCombo = nullptr;
    ScrubbableValueInput* m_fontSizeSlider = nullptr;
    ScrubbableValueInput* m_trackingSlider = nullptr;
    ScrubbableValueInput* m_leadingSlider = nullptr;
    QPushButton* m_boldBtn = nullptr;
    QPushButton* m_italicBtn = nullptr;
    QPushButton* m_underlineBtn = nullptr;
    QPushButton* m_strikethroughBtn = nullptr;
    QPushButton* m_textColorBtn = nullptr;
    // The colour the text button shows: the selected text's colour when a text
    // layer is active, otherwise the foreground. Seeds the colour dialog, so it
    // opens on the colour the user sees rather than on the foreground swatch.
    QColor m_textColor = Qt::black;
    QButtonGroup* m_alignGroup = nullptr;

    QPointer<QDialog> m_foregroundColorDlg;
    QPointer<QDialog> m_fillColorDlg;
    QPointer<QDialog> m_textColorDlg;
    QPointer<QDialog> m_shapeFillDlg;
    QPointer<QDialog> m_shapeStrokeDlg;
    // The gradient editor is modeless too: it hosts a colour picker for the
    // stops, and that picker's eyedropper has to be able to click the canvas.
    QPointer<class GradientEditorDialog> m_gradientEditorDlg;
};
