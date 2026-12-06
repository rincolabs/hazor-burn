#include "ToolOptionsBar.hpp"
#include "PopupPanel.hpp"
#include "ScrubbableValueInput.h"
#include "IconUtils.hpp"
#include "ui/ShortcutManager.hpp"
#include "ui/TransformFieldsWidget.hpp"
#include "gradient/GradientPresetManager.hpp"
#include "gradient/GradientRenderer.hpp"
#include "renderer/BlendRules.hpp"
#include "ui/gradient/GradientEditorDialog.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QStackedWidget>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QButtonGroup>
#include <QComboBox>
#include <QCheckBox>
#include <QFontComboBox>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QLineEdit>
#include "colorpicker/ColorPickerDialog.hpp"
#include <QInputDialog>
#include "ui/AppCheckBox.hpp"
#include "ui/ToolBarSeparator.hpp"
#include <QPainter>
#include <QPixmap>
#include <QFrame>
#include <QMenu>
#include <QAction>
#include <QSignalBlocker>
#include <QIconEngine>
#include <algorithm>
#include <cmath>

namespace {

// Preview and Burn, drawn the same way OperationFlowPanel's header icons are
// (a vector picture, not a themed asset) so the Burn button can carry the
// same icon on its orange background as the Operation Flow panel's own.
class ContextActionIconEngine final : public QIconEngine {
public:
    enum class Kind { Preview, Burn };

    ContextActionIconEngine(Kind kind, const QColor& color)
        : m_kind(kind)
        , m_color(color)
    {
    }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override
    {
        const QColor color = mode == QIcon::Disabled
            ? ThemeManager::instance()->current()->colorTextDisabled
            : m_color;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->translate(rect.topLeft());
        painter->scale(rect.width() / 14.0, rect.height() / 14.0);

        if (m_kind == Kind::Preview) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(color);
            painter->drawPolygon(QPolygonF{QPointF(3, 1.8), QPointF(11.2, 7), QPointF(3, 12.2)});
        } else {
            painter->setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawLine(QPointF(7, 1), QPointF(7, 4));
            painter->drawLine(QPointF(7, 10), QPointF(7, 13));
            painter->drawLine(QPointF(1, 7), QPointF(4, 7));
            painter->drawLine(QPointF(10, 7), QPointF(13, 7));
            painter->drawLine(QPointF(2.8, 2.8), QPointF(4.8, 4.8));
            painter->drawLine(QPointF(9.2, 9.2), QPointF(11.2, 11.2));
            painter->drawLine(QPointF(2.8, 11.2), QPointF(4.8, 9.2));
            painter->drawLine(QPointF(9.2, 4.8), QPointF(11.2, 2.8));
        }
        painter->restore();
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap result(size);
        result.fill(Qt::transparent);
        QPainter painter(&result);
        paint(&painter, QRect(QPoint(), size), mode, state);
        return result;
    }

    QIconEngine* clone() const override { return new ContextActionIconEngine(m_kind, m_color); }

private:
    Kind m_kind;
    QColor m_color;
};

} // namespace

static QString colorBtnStyle(const QColor& c)
{
    auto* t = ThemeManager::instance()->current();
    return QStringLiteral("background-color: %1; border: 1px solid %2; border-radius: %3px;")
        .arg(c.name())
        .arg(t->colorBorder.name())
        .arg(t->radiusSM);
}

static int scrubInt(double value)
{
    return static_cast<int>(std::lround(value));
}

static void bindShortcutTooltip(QWidget* widget, const QString& actionId, const QString& baseText)
{
    auto update = [widget, actionId, baseText]() {
        if (widget)
            widget->setToolTip(ShortcutManager::instance()->shortcutTooltipText(actionId, baseText));
    };
    update();
    QObject::connect(ShortcutManager::instance(), &ShortcutManager::shortcutsChanged,
                     widget, update);
}

static constexpr int kToolOptionSpacing = 4;
static constexpr int kFontPopupMinWidth = 400;
static constexpr int kFontPopupMinHeight = 500;
static constexpr int kFontPopupItemHeight = 82;
static constexpr int kSelectToolId = 1;

class CurrentPageStackedWidget : public QStackedWidget {
public:
    using QStackedWidget::QStackedWidget;

    QSize sizeHint() const override
    {
        return currentWidget() ? currentWidget()->sizeHint() : QStackedWidget::sizeHint();
    }

    QSize minimumSizeHint() const override
    {
        return currentWidget() ? currentWidget()->minimumSizeHint() : QStackedWidget::minimumSizeHint();
    }
};

class FontPopupComboBox : public QFontComboBox {
public:
    using QFontComboBox::QFontComboBox;

protected:
    void showPopup() override
    {
        QFontComboBox::showPopup();

        auto* popupView = view();
        if (!popupView) return;

        popupView->setMinimumSize(kFontPopupMinWidth, kFontPopupMinHeight);
        if (auto* popupWindow = popupView->window()) {
            popupWindow->setMinimumSize(kFontPopupMinWidth, kFontPopupMinHeight);
            popupWindow->resize(qMax(popupWindow->width(), kFontPopupMinWidth),
                                qMax(popupWindow->height(), kFontPopupMinHeight));
        }
    }
};

static void configureOptionsLayout(QHBoxLayout* layout, const Theme* theme)
{
    if (!layout || !theme) return;
    layout->setContentsMargins(4, 0, 0, 0);
    layout->setSpacing(kToolOptionSpacing);
}

ToolOptionsBar::ToolOptionsBar(const QString& title, QWidget* parent)
    : QToolBar(title, parent)
{
    m_gradientPresetManager = new GradientPresetManager(this);
    m_gradientPresetManager->loadPresets();
    m_gradientDefinition = m_gradientPresetManager->currentGradient();

    m_optionsHost = new QWidget(this);
    m_optionsHost->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_optionsLayout = new QHBoxLayout(m_optionsHost);
    m_optionsLayout->setContentsMargins(0, 0, 0, 0);
    m_optionsLayout->setSpacing(kToolOptionSpacing);
    addWidget(m_optionsHost);

    m_stack = new CurrentPageStackedWidget(m_optionsHost);
    m_stack->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_optionsLayout->addWidget(m_stack);

    auto* empty = new QWidget(this);
    auto* emptyLay = new QHBoxLayout(empty);
    configureOptionsLayout(emptyLay, ThemeManager::instance()->current());
    emptyLay->addWidget(new QLabel(tr("Select a tool to see options")));
    emptyLay->addStretch();
    m_stack->addWidget(empty); // page 0

    m_stack->addWidget(createSelectPage()); // page 1 (Select)
    m_stack->addWidget(createZoomPage());  // page 2 (Zoom)
    m_stack->addWidget(new QWidget(this)); // page 3 (Hand — no options)
    m_stack->addWidget(createTextPage());  // page 4 (Text)
    m_stack->addWidget(createMovePage());  // page 5 (Move)
    m_stack->addWidget(createCropPage());  // page 6 (Crop)
    m_stack->addWidget(createFillBucketPage());  // page 7 (Fill Bucket)
    m_stack->addWidget(createEyedropperPage());  // page 8 (Eyedropper)
    m_stack->addWidget(createShapePage());  // page 9 (Shape)
    m_stack->addWidget(createGradientPage());  // page 10 (Gradient)
    m_stack->addWidget(createSkewPage());  // page 11 (Skew — Distort/Perspective)
    m_stack->addWidget(createTransformPage());  // page 12 (Free Transform)
    m_stack->addWidget(createPenPage());  // page 13 (Pen)
    m_stack->addWidget(createNodePage()); // page 14 (Node)
    m_stack->addWidget(createMeasurePage()); // page 15 (Measure)
    m_stack->addWidget(createGoToPositionPage()); // page 16 (Go To Position)

    m_stack->setCurrentIndex(0);
}

void ToolOptionsBar::setAuxiliaryOptionsWidget(QWidget* widget)
{
    if (m_auxiliaryOptionsWidget == widget)
        return;
    m_auxiliaryOptionsWidget = widget;
    if (!widget)
        return;

    widget->setParent(m_optionsHost);
    m_optionsLayout->addWidget(widget);
}

bool ToolOptionsBar::setAuxiliaryOptionsVisible(bool visible)
{
    if (!m_auxiliaryOptionsWidget)
        return false;

    const bool changed = m_auxiliaryOptionsWidget->isVisible() != visible;
    m_auxiliaryOptionsWidget->setVisible(visible);
    if (changed) {
        m_optionsHost->updateGeometry();
        updateGeometry();
    }
    return changed;
}

void ToolOptionsBar::setTool(int tool)
{
    // `tool` is a CanvasView::Tool / ToolsPanel::ToolId value, so this table is
    // indexed by that enum and the two change together.
    // stack: 0=empty, 1=select, 2=zoom, 3=hand-empty, 4=text, 5=move, 6=crop,
    // 7=fillbucket, 8=eyedropper, 9=shape, 10=gradient, 11=skew,
    // 12=free-transform, 13=pen, 14=node, 15=measure, 16=goto-position
    static const int toolToPage[] = {
        5,   // Move
        1,   // Select
        2,   // Zoom
        3,   // Hand
        4,   // Text
        6,   // Crop
        7,   // FillBucket
        8,   // Eyedropper
        9,   // Shape
        10,  // Gradient
        11,  // Skew
        13,  // Pen
        14,  // Node
        15,  // Measure
        16,  // Go To Position
    };
    constexpr int kToolCount = static_cast<int>(std::size(toolToPage));
    const int idx = (tool >= 0 && tool < kToolCount) ? toolToPage[tool] : 0;
    m_stack->setCurrentIndex(idx);
    m_stack->updateGeometry();
    m_optionsHost->updateGeometry();
    updateGeometry();
}

void ToolOptionsBar::setSubToolsForTool(int tool, const QVector<int>& subTools, int activeSubTool)
{
    if (tool != kSelectToolId)
        return;

    const bool showAll = subTools.isEmpty();
    for (auto it = m_selectTypeButtons.begin(); it != m_selectTypeButtons.end(); ++it) {
        if (it.value())
            it.value()->setVisible(showAll || subTools.contains(it.key()));
    }

    setActiveSubTool(tool, activeSubTool);
}

void ToolOptionsBar::setActiveSubTool(int tool, int subTool)
{
    if (tool != kSelectToolId || !m_selectTypeGroup)
        return;

    auto* btn = m_selectTypeButtons.value(subTool, nullptr);
    if (!btn)
        return;

    QSignalBlocker blocker(m_selectTypeGroup);
    btn->setChecked(true);

    if (m_selectToleranceSlider)
        m_selectToleranceSlider->setVisible(subTool == 3 || subTool == 4);
    if (m_selectSizeSlider)
        m_selectSizeSlider->setVisible(subTool == 4);
}

QWidget* ToolOptionsBar::createZoomPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    auto* fitBtn = new QPushButton(w);
    fitBtn->setIcon(makeIcon(":/icons/zoom-fit.png"));
    fitBtn->setIconSize(QSize(24, 24));
    fitBtn->setFixedSize(26, 26);
    fitBtn->setToolTip(tr("Fit canvas to viewport"));
    lay->addWidget(fitBtn);

    lay->addWidget(new ToolBarSeparator(this));

    auto* originalBtn = new QPushButton(w);
    originalBtn->setIcon(makeIcon(":/icons/zoom-1-1.png"));
    originalBtn->setIconSize(QSize(24, 24));
    originalBtn->setFixedSize(26, 26);
    originalBtn->setToolTip(tr("Zoom to original size (100%)"));
    lay->addWidget(originalBtn);

    lay->addStretch();

    connect(fitBtn,      &QPushButton::clicked, this, &ToolOptionsBar::zoomFitClicked);
    connect(originalBtn, &QPushButton::clicked, this, &ToolOptionsBar::zoomOriginalClicked);

    return w;
}

QWidget* ToolOptionsBar::createSelectPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    m_selectTypeGroup = new QButtonGroup(this);
    m_selectTypeGroup->setExclusive(true);
    auto addTypeBtn = [&](const QString& iconPath, const QString& tooltip, int id,
                          const QString& shortcutId) {
        auto* btn = new QPushButton(this);
        btn->setIcon(makeIcon(iconPath));
        btn->setIconSize(QSize(24, 24));
        btn->setFixedSize(26, 26);
        btn->setCheckable(true);
        btn->setChecked(id == 0);
        bindShortcutTooltip(btn, shortcutId, tooltip);
        m_selectTypeGroup->addButton(btn, id);
        m_selectTypeButtons.insert(id, btn);
        lay->addWidget(btn);
    };
    addTypeBtn(":/icons/select-rect.png",    tr("Rectangular Selection"), 0, QStringLiteral("tool.selection.marquee_rect"));
    addTypeBtn(":/icons/select-ellipse.png", tr("Elliptical Selection"), 1, QStringLiteral("tool.selection.marquee_ellipse"));
    addTypeBtn(":/icons/select-lasso.png",   tr("Lasso Selection"), 2, QStringLiteral("tool.selection.lasso"));
    addTypeBtn(":/icons/select-wand.png",    tr("Magic Wand"), 3, QStringLiteral("tool.selection.magic_wand"));
    addTypeBtn(":/icons/select-quick.png",   tr("Quick Selection"), 4, QStringLiteral("tool.selection.quick_selection"));
    addTypeBtn(":/icons/select-magnet.png",  tr("Magnetic Lasso"), 5, QStringLiteral("tool.selection.magnetic_lasso"));
    addTypeBtn(":/icons/select-polylasso.png",   tr("Polygonal Lasso"), 6, QStringLiteral("tool.selection.polygonal_lasso"));

    lay->addWidget(new ToolBarSeparator(this));

    // Quick Selection's dab diameter. It used to drive the brush engine's
    // global size; it owns the value now (CanvasView::setQuickSelectSize).
    m_selectSizeSlider = new ScrubbableValueInput(tr("Size"), 1, 1000, 20, tr("px"), 1, this);
    m_selectSizeSlider->setVisible(false);
    lay->addWidget(m_selectSizeSlider);
    connect(m_selectSizeSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit quickSelectSizeChanged(scrubInt(v));
    });

    m_selectToleranceSlider = new ScrubbableValueInput(tr("Tolerance"), 1, 200, 32, QString(), 1, this);
    m_selectToleranceSlider->setVisible(false);
    lay->addWidget(m_selectToleranceSlider);
    connect(m_selectToleranceSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit toleranceChanged(scrubInt(v));
    });

    lay->addWidget(new ToolBarSeparator(this));

    auto* featherSlider = new ScrubbableValueInput(tr("Feather"), 0, 64, 3, tr("px"), 1, this);
    lay->addWidget(featherSlider);
    connect(featherSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit featherClicked(scrubInt(v));
    });

    lay->addWidget(new ToolBarSeparator(this));
    m_selectModeGroup = new QButtonGroup(this);
    m_selectModeGroup->setExclusive(true);
    auto addModeBtn = [&](const QString& iconPath, const QString& tooltip, int id) {
        auto* btn = new QPushButton(this);
        btn->setIcon(makeIcon(iconPath));
        btn->setIconSize(QSize(24, 24));
        btn->setFixedSize(26, 26);
        btn->setCheckable(true);
        btn->setChecked(id == 0);
        btn->setToolTip(tooltip);
        m_selectModeGroup->addButton(btn, id);
        lay->addWidget(btn);
    };
    addModeBtn(":/icons/selection-new.png",       tr("New Selection"),        0);
    addModeBtn(":/icons/selection-add.png",        tr("Add to Selection"),     1);
    addModeBtn(":/icons/selection-subtract.png",   tr("Subtract from Selection"), 2);
    addModeBtn(":/icons/selection-intersect.png",  tr("Intersect with Selection"), 3);

    lay->addWidget(new ToolBarSeparator(this));
    m_selectAntiAliasCb = new AppCheckBox(tr("Anti-Alias"), this);
    m_selectAntiAliasCb->setChecked(false);
    lay->addWidget(m_selectAntiAliasCb);
    connect(m_selectAntiAliasCb, &QCheckBox::toggled, this, &ToolOptionsBar::selectAntiAliasChanged);

    lay->addWidget(new ToolBarSeparator(this));

    auto* invertBtn = new QPushButton(tr("Invert"), this);
    // invertBtn->setFixedHeight(24);
    bindShortcutTooltip(invertBtn, QStringLiteral("select.invert"), tr("Invert Selection"));
    connect(invertBtn, &QPushButton::clicked, this, &ToolOptionsBar::invertClicked);
    lay->addWidget(invertBtn);

    lay->addWidget(new ToolBarSeparator(this));

    m_selectionOptionsBtn = new QPushButton(this);
    m_selectionOptionsBtn->setIcon(makeIcon(":/icons/select-settings.png"));
    m_selectionOptionsBtn->setIconSize(QSize(24, 24));
    m_selectionOptionsBtn->setFixedSize(34, 34);
    m_selectionOptionsBtn->setToolTip(tr("Options"));
    lay->addWidget(m_selectionOptionsBtn);

    m_selectionOptionsPanel = new PopupPanel(this);
    m_selectionOptionsPanel->setContentWidget(createSelectionOptionsContent());
    connect(m_selectionOptionsBtn, &QPushButton::pressed, this, [this]() {
        if (m_selectionOptionsPanel && m_selectionOptionsPanel->isVisible()) {
            m_selectionOptionsPanel->hide();
            m_selectionOptionsSuppressClick = true;
        }
    });
    connect(m_selectionOptionsBtn, &QPushButton::clicked, this, [this]() {
        if (m_selectionOptionsSuppressClick) {
            m_selectionOptionsSuppressClick = false;
            return;
        }
        if (m_selectionOptionsPanel)
            m_selectionOptionsPanel->toggleAnchoredTo(m_selectionOptionsBtn);
    });

    lay->addStretch();

    connect(m_selectTypeGroup, &QButtonGroup::idClicked, this, [this](int id) {
        // Magic Wand (3) and Quick Selection (4) use tolerance; Quick Selection
        // additionally exposes its dab size.
        m_selectToleranceSlider->setVisible(id == 3 || id == 4);
        if (m_selectSizeSlider)
            m_selectSizeSlider->setVisible(id == 4);
    });
    connect(m_selectTypeGroup, &QButtonGroup::idClicked, this, &ToolOptionsBar::selectTypeChanged);
    connect(m_selectModeGroup, &QButtonGroup::idClicked, this, &ToolOptionsBar::selectModeChanged);

    return w;
}


QWidget* ToolOptionsBar::createSelectionOptionsContent()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(m_selectionOptionsPanel);
    w->setMinimumWidth(260);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; font-weight: 600; }")
        .arg(t->colorTextBright.name()));

    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(t->spaceMD, t->spaceMD, t->spaceMD, t->spaceMD);
    lay->setSpacing(t->spaceSM);

    auto* actionsLabel = new QLabel(tr("Actions"), w);
    lay->addWidget(actionsLabel);

    auto* actionRow1 = new QWidget(w);
    auto* actionRow1Lay = new QHBoxLayout(actionRow1);
    actionRow1Lay->setContentsMargins(0, 0, 0, 0);
    actionRow1Lay->setSpacing(t->spaceSM);

    auto* selectAllBtn = new QPushButton(tr("Select All"), actionRow1);
    // selectAllBtn->setFixedHeight(24);
    bindShortcutTooltip(selectAllBtn, QStringLiteral("select.all"), tr("Select All"));
    connect(selectAllBtn, &QPushButton::clicked, this, &ToolOptionsBar::selectAllClicked);
    actionRow1Lay->addWidget(selectAllBtn);

    auto* deselectBtn = new QPushButton(tr("Select None"), actionRow1);
    // deselectBtn->setFixedHeight(24);
    bindShortcutTooltip(deselectBtn, QStringLiteral("select.deselect"), tr("Select None"));
    connect(deselectBtn, &QPushButton::clicked, this, &ToolOptionsBar::deselectClicked);
    actionRow1Lay->addWidget(deselectBtn);
    lay->addWidget(actionRow1);

    auto* actionRow2 = new QWidget(w);
    auto* actionRow2Lay = new QHBoxLayout(actionRow2);
    actionRow2Lay->setContentsMargins(0, 0, 0, 0);
    actionRow2Lay->setSpacing(t->spaceSM);

    // auto* refineBtn = new QPushButton(tr("Refine Selection"), actionRow2);
    // // refineBtn->setFixedHeight(24);
    // bindShortcutTooltip(refineBtn, QStringLiteral("select.refine"), tr("Refine Selection"));
    // connect(refineBtn, &QPushButton::clicked, this, &ToolOptionsBar::refineEdgeClicked);
    // actionRow2Lay->addWidget(refineBtn);

    auto* cropBtn = new QPushButton(tr("Crop To Selection"), actionRow2);
    // cropBtn->setFixedHeight(24);
    bindShortcutTooltip(cropBtn,
                        QStringLiteral("selection.crop_to_selection"),
                        tr("Crop To Selection"));
    connect(cropBtn, &QPushButton::clicked, this, &ToolOptionsBar::cropToSelectionClicked);
    actionRow2Lay->addWidget(cropBtn);
    lay->addWidget(actionRow2);

    auto* separator = new QFrame(w);
    separator->setFrameShape(QFrame::HLine);
    separator->setStyleSheet(QStringLiteral("color: %1; background: %1;")
        .arg(t->colorBorder.name()));
    lay->addWidget(separator);

    auto* modifiersLabel = new QLabel(tr("Selection Modifiers"), w);
    lay->addWidget(modifiersLabel);

    auto addModifier = [&](ScrubbableValueInput* slider) {
        slider->setMinimumWidth(220);
        lay->addWidget(slider);
    };

    auto* growSlider = new ScrubbableValueInput(tr("Grow"), 1, 64, 2, tr("px"), 1, w);
    addModifier(growSlider);
    connect(growSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit growClicked(scrubInt(v));
    });

    auto* shrinkSlider = new ScrubbableValueInput(tr("Shrink"), 1, 64, 2, tr("px"), 1, w);
    addModifier(shrinkSlider);
    connect(shrinkSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit shrinkClicked(scrubInt(v));
    });

    auto* borderSlider = new ScrubbableValueInput(tr("Border"), 1, 64, 2, tr("px"), 1, w);
    addModifier(borderSlider);
    connect(borderSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit borderClicked(scrubInt(v));
    });

    auto* smoothSlider = new ScrubbableValueInput(tr("Smooth"), 1, 20, 2, tr("px"), 1, w);
    addModifier(smoothSlider);
    connect(smoothSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit smoothClicked(scrubInt(v));
    });

    return w;
}

QWidget* ToolOptionsBar::createTextPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    m_fontCombo = new FontPopupComboBox(this);
    m_fontCombo->setFixedWidth(140);
    m_fontCombo->setStyleSheet(
        QStringLiteral("QFontComboBox { color: white; }"));
    if (auto* fontPopup = m_fontCombo->view()) {
        fontPopup->setMinimumSize(kFontPopupMinWidth, kFontPopupMinHeight);
        fontPopup->setStyleSheet(
            QStringLiteral("QAbstractItemView { color: white; background: %1; padding: %2px; }"
                "QAbstractItemView::item { color: white; padding: 22px; min-height: 62px; }"
                "QAbstractItemView::item:selected { background: %3; }")
                .arg(t->colorBackgroundPrimary.name())
                .arg(t->spaceSM)
                .arg(t->colorSurfaceSelected.name()));
    }
    if (auto* fontModel = m_fontCombo->model()) {
        const QSize itemSize(kFontPopupMinWidth, kFontPopupItemHeight);
        for (int row = 0; row < fontModel->rowCount(); ++row)
            fontModel->setData(fontModel->index(row, 0), itemSize, Qt::SizeHintRole);
    }
    lay->addWidget(m_fontCombo);
    connect(m_fontCombo, &QFontComboBox::currentFontChanged, this, &ToolOptionsBar::textFontChanged);

    lay->addWidget(new ToolBarSeparator(this));

    m_fontSizeSlider = new ScrubbableValueInput(tr("Size"), 4, 1500, 32, tr("px"), 1, this);
    lay->addWidget(m_fontSizeSlider);
    connect(m_fontSizeSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit textSizeChanged(scrubInt(v));
    });

    lay->addWidget(new ToolBarSeparator(this));

    m_boldBtn = new QPushButton(makeIcon(":/icons/text-bold.png"), QString(), this);
    m_boldBtn->setCheckable(true);
    m_boldBtn->setFixedSize(26, 26);
    m_boldBtn->setIconSize(QSize(24, 24));
    bindShortcutTooltip(m_boldBtn, QStringLiteral("text.bold"), tr("Bold"));
    lay->addWidget(m_boldBtn);
    connect(m_boldBtn, &QPushButton::toggled, this, &ToolOptionsBar::textBoldChanged);

    m_italicBtn = new QPushButton(makeIcon(":/icons/text-italic.png"), QString(), this);
    m_italicBtn->setCheckable(true);
    m_italicBtn->setFixedSize(26, 26);
    m_italicBtn->setIconSize(QSize(24, 24));
    bindShortcutTooltip(m_italicBtn, QStringLiteral("text.italic"), tr("Italic"));
    lay->addWidget(m_italicBtn);
    connect(m_italicBtn, &QPushButton::toggled, this, &ToolOptionsBar::textItalicChanged);

    m_underlineBtn = new QPushButton(makeIcon(":/icons/text-underline.png"), QString(), this);
    m_underlineBtn->setCheckable(true);
    m_underlineBtn->setFixedSize(26, 26);
    m_underlineBtn->setIconSize(QSize(24, 24));
    bindShortcutTooltip(m_underlineBtn, QStringLiteral("text.underline"), tr("Underline"));
    lay->addWidget(m_underlineBtn);
    connect(m_underlineBtn, &QPushButton::toggled, this, &ToolOptionsBar::textUnderlineChanged);

    m_strikethroughBtn = new QPushButton(makeIcon(":/icons/text-strikethrough.png"), QString(), this);
    m_strikethroughBtn->setCheckable(true);
    m_strikethroughBtn->setFixedSize(26, 26);
    m_strikethroughBtn->setIconSize(QSize(24, 24));
    bindShortcutTooltip(m_strikethroughBtn, QStringLiteral("text.strikethrough"), tr("Strikethrough"));
    lay->addWidget(m_strikethroughBtn);
    connect(m_strikethroughBtn, &QPushButton::toggled, this, &ToolOptionsBar::textStrikethroughChanged);

    lay->addWidget(new ToolBarSeparator(this));

    m_textColorBtn = new QPushButton(this);
    m_textColorBtn->setFixedSize(24, 24);
    m_textColorBtn->setToolTip(tr("Text Color"));
    m_textColorBtn->setStyleSheet(colorBtnStyle(Qt::black));
    lay->addWidget(m_textColorBtn);
    connect(m_textColorBtn, &QPushButton::clicked, this, [this]() {
        if (m_textColorDlg) { m_textColorDlg->raise(); m_textColorDlg->activateWindow(); return; }
        auto* dlg = new ColorPickerDialog(m_textColor, ColorPickerMode::Foreground, this);
        m_textColorDlg = dlg;
        // The selected text follows the dialog while it is open (including its
        // eyedropper), so the user judges the colour on the canvas instead of on
        // a swatch. Cancel re-emits the original colour through the same signal;
        // the `keep` verdict below turns the whole session into one undo step.
        connect(dlg, &ColorPickerDialog::colorPreviewChanged, this, [this](const QColor& c) {
            m_textColor = c;
            m_textColorBtn->setStyleSheet(colorBtnStyle(c));
            emit textColorPreviewChanged(c);
        });
        connect(dlg, &ColorPickerDialog::colorAccepted, this, [this](const QColor& c) {
            m_textColor = c;
            m_textColorBtn->setStyleSheet(colorBtnStyle(c));
            emit textColorChanged(c);
            emit foregroundColorChanged(c);
        });
        connect(dlg, &QDialog::finished, this, [this](int result) {
            emit textColorPreviewFinished(result == QDialog::Accepted);
        });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showModeless();
    });

    lay->addWidget(new ToolBarSeparator(this));

    m_alignGroup = new QButtonGroup(this);
    m_alignGroup->setExclusive(true);
    struct { const char* icon; const char* tooltip; } alignDefs[3] = {
        {":/icons/format-align-left.png",   QT_TR_NOOP("Align Left")},
        {":/icons/format-align-center.png", QT_TR_NOOP("Align Center")},
        {":/icons/format-align-right.png",  QT_TR_NOOP("Align Right")},
    };
    for (int i = 0; i < 3; ++i) {
        auto* btn = new QPushButton(makeIcon(alignDefs[i].icon), QString(), this);
        btn->setCheckable(true);
        btn->setChecked(i == 0);
        btn->setFixedSize(28, 28);
        btn->setIconSize(QSize(24, 24));
        btn->setToolTip(tr(alignDefs[i].tooltip));
        m_alignGroup->addButton(btn, i);
        lay->addWidget(btn);
    }
    connect(m_alignGroup, &QButtonGroup::idClicked, this, &ToolOptionsBar::textAlignChanged);

    lay->addWidget(new ToolBarSeparator(this));

    m_trackingSlider = new ScrubbableValueInput(tr("Track"), -200, 400, 0, QString(), 10, this);
    lay->addWidget(m_trackingSlider);
    connect(m_trackingSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit textTrackingChanged(scrubInt(v) / 10.0);
    });

    lay->addWidget(new ToolBarSeparator(this));

    m_leadingSlider = new ScrubbableValueInput(tr("Lead"), 5, 50, 12, QString(), 1, this);
    lay->addWidget(m_leadingSlider);
    connect(m_leadingSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit textLeadingChanged(scrubInt(v) / 10.0);
    });

    lay->addStretch();
    return w;
}

QFont ToolOptionsBar::textFont() const
{
    return m_fontCombo ? m_fontCombo->currentFont() : QFont();
}

int ToolOptionsBar::textSize() const
{
    return m_fontSizeSlider ? scrubInt(m_fontSizeSlider->value()) : 32;
}

bool ToolOptionsBar::textBold() const
{
    return m_boldBtn ? m_boldBtn->isChecked() : false;
}

bool ToolOptionsBar::textItalic() const
{
    return m_italicBtn ? m_italicBtn->isChecked() : false;
}

bool ToolOptionsBar::textUnderline() const
{
    return m_underlineBtn ? m_underlineBtn->isChecked() : false;
}

bool ToolOptionsBar::textStrikethrough() const
{
    return m_strikethroughBtn ? m_strikethroughBtn->isChecked() : false;
}

QColor ToolOptionsBar::textColor() const
{
    return m_textColor;
}

int ToolOptionsBar::textAlign() const
{
    return m_alignGroup ? m_alignGroup->checkedId() : 0;
}

double ToolOptionsBar::textTracking() const
{
    return m_trackingSlider ? scrubInt(m_trackingSlider->value()) / 10.0 : 0.0;
}

double ToolOptionsBar::textLeading() const
{
    return m_leadingSlider ? scrubInt(m_leadingSlider->value()) / 10.0 : 1.2;
}

void ToolOptionsBar::setTextFont(const QFont& font)
{
    if (!m_fontCombo) return;
    m_fontCombo->blockSignals(true);
    m_fontCombo->setCurrentFont(font);
    m_fontCombo->blockSignals(false);
}

void ToolOptionsBar::setTextSize(int size)
{
    if (!m_fontSizeSlider) return;
    m_fontSizeSlider->blockSignals(true);
    m_fontSizeSlider->setValue(size);
    m_fontSizeSlider->blockSignals(false);
}

void ToolOptionsBar::setTextBold(bool bold)
{
    if (!m_boldBtn) return;
    m_boldBtn->blockSignals(true);
    m_boldBtn->setChecked(bold);
    m_boldBtn->blockSignals(false);
}

void ToolOptionsBar::setTextItalic(bool italic)
{
    if (!m_italicBtn) return;
    m_italicBtn->blockSignals(true);
    m_italicBtn->setChecked(italic);
    m_italicBtn->blockSignals(false);
}

void ToolOptionsBar::setTextUnderline(bool underline)
{
    if (!m_underlineBtn) return;
    m_underlineBtn->blockSignals(true);
    m_underlineBtn->setChecked(underline);
    m_underlineBtn->blockSignals(false);
}

void ToolOptionsBar::setTextStrikethrough(bool strikethrough)
{
    if (!m_strikethroughBtn) return;
    m_strikethroughBtn->blockSignals(true);
    m_strikethroughBtn->setChecked(strikethrough);
    m_strikethroughBtn->blockSignals(false);
}

void ToolOptionsBar::setTextColor(const QColor& color)
{
    if (color.isValid())
        m_textColor = color;
    if (!m_textColorBtn) return;
    m_textColorBtn->blockSignals(true);
    m_textColorBtn->setStyleSheet(colorBtnStyle(color));
    m_textColorBtn->blockSignals(false);
}

void ToolOptionsBar::setTextAlign(int align)
{
    if (!m_alignGroup) return;
    auto* btn = m_alignGroup->button(align);
    if (btn) {
        m_alignGroup->blockSignals(true);
        btn->setChecked(true);
        m_alignGroup->blockSignals(false);
    }
}

void ToolOptionsBar::setTextTracking(double tracking)
{
    if (!m_trackingSlider) return;
    int v = static_cast<int>(std::round(tracking * 10.0));
    v = qBound(-200, v, 400);
    m_trackingSlider->blockSignals(true);
    m_trackingSlider->setValue(v);
    m_trackingSlider->blockSignals(false);
}

void ToolOptionsBar::setTextLeading(double leading)
{
    if (!m_leadingSlider) return;
    int v = static_cast<int>(std::round(leading * 10.0));
    v = qBound(5, v, 50);
    m_leadingSlider->blockSignals(true);
    m_leadingSlider->setValue(v);
    m_leadingSlider->blockSignals(false);
}

QWidget* ToolOptionsBar::createMovePage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t->colorTextBright.name()));
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    // Burn always auto-selects the object under the pointer. Keep the backing
    // control for the existing signal/API contract, but do not expose a choice
    // that is not useful in this object-oriented workflow.
    m_moveAutoSelect = new AppCheckBox(tr("Auto-Select"));
    m_moveAutoSelect->setChecked(true);
    m_moveAutoSelect->setFixedHeight(24);
    m_moveAutoSelect->setVisible(false);
    lay->addWidget(m_moveAutoSelect);

    // Layer / Group combo (hidden)
    m_moveAutoSelectTarget = new QComboBox();
    m_moveAutoSelectTarget->addItem(tr("Layer"));
    m_moveAutoSelectTarget->addItem(tr("Group"));
    m_moveAutoSelectTarget->setFixedWidth(70);
    m_moveAutoSelectTarget->setEnabled(true);
    m_moveAutoSelectTarget->setVisible(false);
    lay->addWidget(m_moveAutoSelectTarget);

    // Transform handles are likewise an invariant of the Move tool.
    m_moveShowTransformControls = new AppCheckBox(tr("Show Transform Controls"));
    m_moveShowTransformControls->setChecked(true);
    m_moveShowTransformControls->setFixedHeight(24);
    m_moveShowTransformControls->setVisible(false);
    lay->addWidget(m_moveShowTransformControls);

    // ── Object commands ──────────────────────────────────────────────────
    // Group / Ungroup stay directly accessible. Arrange retains its compact
    // family menu, while Path, Align and Distribute operations are visible
    // because their icons communicate the result better than popup text rows.
    lay->addWidget(new ToolBarSeparator(this));

    auto commandButton = [this, lay](const QString& icon, const QString& tip,
                                     const QString& shortcutId, int command) {
        auto* button = new QPushButton(this);
        button->setIcon(makeIcon(icon));
        button->setIconSize(QSize(24, 24));
        button->setFixedSize(30, 30);
        if (shortcutId.isEmpty())
            button->setToolTip(tip);
        else
            bindShortcutTooltip(button, shortcutId, tip);
        connect(button, &QPushButton::clicked, this, [this, command]() {
            emit objectCommandRequested(command);
        });
        lay->addWidget(button);
        return button;
    };

    m_objectGroupBtn = commandButton(
        QStringLiteral(":/icons/object-group.svg"), tr("Group selection"),
        QStringLiteral("layer.group.create_from_selection"),
        static_cast<int>(ObjectCommand::Group));
    m_objectUngroupBtn = commandButton(
        QStringLiteral(":/icons/object-ungroup.svg"), tr("Ungroup"),
        QStringLiteral("layer.group.ungroup"),
        static_cast<int>(ObjectCommand::Ungroup));

    struct Entry { const char* icon; const char* text; ObjectCommand command; };
    auto menuButton = [this, lay](const QString& icon, const QString& tip,
                                  const QVector<Entry>& entries) {
        auto* button = new QToolButton(this);
        button->setIcon(makeIcon(icon));
        button->setIconSize(QSize(24, 24));
        button->setFixedSize(40, 30);
        button->setToolTip(tip);
        button->setPopupMode(QToolButton::InstantPopup);
        auto* menu = new QMenu(button);
        menu->setStyleSheet(QStringLiteral("QMenu { icon-size: 24px; }"));
        for (const Entry& entry : entries) {
            if (!entry.text) { menu->addSeparator(); continue; }
            QAction* action = menu->addAction(makeIcon(QString::fromLatin1(entry.icon)),
                                              tr(entry.text));
            const int command = static_cast<int>(entry.command);
            connect(action, &QAction::triggered, this, [this, command]() {
                emit objectCommandRequested(command);
            });
        }
        button->setMenu(menu);
        lay->addWidget(button);
        return button;
    };

    m_objectArrangeBtn = menuButton(
        QStringLiteral(":/icons/arrange-front.svg"), tr("Arrange"), {
        {":/icons/arrange-front.svg",    QT_TR_NOOP("Bring to Front"), ObjectCommand::BringToFront},
        {":/icons/arrange-forward.svg",  QT_TR_NOOP("Bring Forward"),  ObjectCommand::BringForward},
        {":/icons/arrange-backward.svg", QT_TR_NOOP("Send Backward"),  ObjectCommand::SendBackward},
        {":/icons/arrange-back.svg",     QT_TR_NOOP("Send to Back"),   ObjectCommand::SendToBack},
    });

    commandButton(QStringLiteral(":/icons/flip-horizontal.png"), tr("Flip horizontal"),
                  QString(), static_cast<int>(ObjectCommand::FlipHorizontal));
    commandButton(QStringLiteral(":/icons/flip-vertical.png"), tr("Flip vertical"),
                  QString(), static_cast<int>(ObjectCommand::FlipVertical));

    lay->addWidget(new ToolBarSeparator(this));

    m_objectTwoPathButtons.append(commandButton(
        QStringLiteral(":/icons/path-combine.svg"), tr("Combine"), QString(),
        static_cast<int>(ObjectCommand::PathCombine)));
    m_objectPathBreakApartBtn = commandButton(
        QStringLiteral(":/icons/path-break-apart.svg"), tr("Separate Contours"), QString(),
        static_cast<int>(ObjectCommand::PathBreakApart));

    lay->addWidget(new ToolBarSeparator(this));

    const struct { const char* icon; const char* tip; ObjectCommand command; } pathBooleanCommands[] = {
        {":/icons/path-union.svg",        QT_TR_NOOP("Union"),        ObjectCommand::PathUnion},
        {":/icons/path-difference.svg",   QT_TR_NOOP("Difference"),   ObjectCommand::PathDifference},
        {":/icons/path-intersection.svg", QT_TR_NOOP("Intersection"), ObjectCommand::PathIntersection},
        {":/icons/path-exclusion.svg",    QT_TR_NOOP("Exclusion"),    ObjectCommand::PathExclusion},
        {":/icons/path-division.svg",     QT_TR_NOOP("Division"),     ObjectCommand::PathDivision},
        {":/icons/path-cut.svg",          QT_TR_NOOP("Cut Path"),     ObjectCommand::PathCut},
    };
    for (const auto& pathCommand : pathBooleanCommands) {
        m_objectTwoPathButtons.append(commandButton(
            QString::fromLatin1(pathCommand.icon), tr(pathCommand.tip), QString(),
            static_cast<int>(pathCommand.command)));
    }

    lay->addWidget(new ToolBarSeparator(this));

    m_objectPathReverseBtn = commandButton(
        QStringLiteral(":/icons/path-reverse.svg"), tr("Reverse"), QString(),
        static_cast<int>(ObjectCommand::PathReverse));
    m_objectPathObjectToPathBtn = commandButton(
        QStringLiteral(":/icons/path-object-to-path.svg"), tr("Object to Path"), QString(),
        static_cast<int>(ObjectCommand::PathObjectToPath));
    // Not grouped with the booleans: this one does not take a selection of
    // operands and produce geometry, it removes objects that are already
    // redundant -- and with nothing selected it answers for the whole
    // document, which no other button on this bar does.
    m_objectPathDeleteDuplicatesBtn = commandButton(
        QStringLiteral(":/icons/path-delete-duplicates.svg"),
        tr("Delete duplicate paths stacked on top of each other"), QString(),
        static_cast<int>(ObjectCommand::PathDeleteDuplicates));

    // Keep these high-frequency geometry commands expanded and grouped at the
    // end of the primary context bar. The two separators make Align and
    // Distribute independently scannable without hiding either family in a
    // menu.
    lay->addWidget(new ToolBarSeparator(this));

    const struct { const char* icon; const char* tip; ObjectCommand command; } alignCommands[] = {
        {":/icons/align-horizontal-left.png",   QT_TR_NOOP("Align Left"),               ObjectCommand::AlignLeft},
        {":/icons/align-horizontal-center.png", QT_TR_NOOP("Align Horizontal Centers"), ObjectCommand::AlignCenterH},
        {":/icons/align-horizontal-right.png",  QT_TR_NOOP("Align Right"),              ObjectCommand::AlignRight},
        {":/icons/align-vertical-top.png",      QT_TR_NOOP("Align Top"),                ObjectCommand::AlignTop},
        {":/icons/align-vertical-center.png",   QT_TR_NOOP("Align Vertical Centers"),   ObjectCommand::AlignMiddleV},
        {":/icons/align-vertical-bottom.png",   QT_TR_NOOP("Align Bottom"),             ObjectCommand::AlignBottom},
    };
    for (const auto& alignCommand : alignCommands) {
        m_objectAlignButtons.append(commandButton(
            QString::fromLatin1(alignCommand.icon), tr(alignCommand.tip), QString(),
            static_cast<int>(alignCommand.command)));
    }

    auto* alignTargetLabel = new QLabel(tr("Align To:"), this);
    lay->addWidget(alignTargetLabel);
    m_objectAlignTargetCombo = new QComboBox(this);
    m_objectAlignTargetCombo->addItem(tr("Canvas"), 0);
    m_objectAlignTargetCombo->addItem(tr("Selection"), 1);
    m_objectAlignTargetCombo->setFixedWidth(100);
    lay->addWidget(m_objectAlignTargetCombo);
    connect(m_objectAlignTargetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
                emit alignTargetChanged(m_objectAlignTargetCombo->itemData(index).toInt());
            });

    lay->addWidget(new ToolBarSeparator(this));

    const struct { const char* icon; const char* tip; ObjectCommand command; } distributeCommands[] = {
        {":/icons/distribute-h-centers.svg", QT_TR_NOOP("Distribute Horizontal Centers"), ObjectCommand::DistributeHCentres},
        {":/icons/distribute-v-centers.svg", QT_TR_NOOP("Distribute Vertical Centers"),   ObjectCommand::DistributeVCentres},
        {":/icons/distribute-h-gaps.svg",    QT_TR_NOOP("Distribute Horizontal Spacing"), ObjectCommand::DistributeHGaps},
        {":/icons/distribute-v-gaps.svg",    QT_TR_NOOP("Distribute Vertical Spacing"),   ObjectCommand::DistributeVGaps},
    };
    for (const auto& distributeCommand : distributeCommands) {
        m_objectDistributeButtons.append(commandButton(
            QString::fromLatin1(distributeCommand.icon), tr(distributeCommand.tip), QString(),
            static_cast<int>(distributeCommand.command)));
    }

    // Burn and Preview, reachable from the object context bar without first
    // opening the Operation Flow panel -- the same two verbs its header
    // already exposes (OperationFlowPanel::frameRequested/previewRequested/
    // burnRequested), just closer to where the selection tools already are.
    lay->addWidget(new ToolBarSeparator(this));

    auto* previewBtn = new QPushButton(tr("Preview"), this);
    previewBtn->setIcon(QIcon(new ContextActionIconEngine(
        ContextActionIconEngine::Kind::Preview, t->colorTextPrimary)));
    previewBtn->setIconSize(QSize(14, 14));
    previewBtn->setFixedHeight(28);
    previewBtn->setToolTip(tr("Open the Preview window for the current job"));
    connect(previewBtn, &QPushButton::clicked, this, &ToolOptionsBar::previewRequested);
    lay->addWidget(previewBtn);

    // Coloured like the Operation Flow panel's own Burn button (same accent,
    // same icon) since this is the same verb, just reachable without first
    // opening that panel.
    auto* burnBtn = new QPushButton(tr("Burn"), this);
    burnBtn->setIcon(QIcon(new ContextActionIconEngine(
        ContextActionIconEngine::Kind::Burn, t->colorTextInverted)));
    burnBtn->setIconSize(QSize(14, 14));
    burnBtn->setFixedHeight(28);
    burnBtn->setToolTip(tr("Open the Burn workspace"));
    burnBtn->setStyleSheet(QStringLiteral(
        "QPushButton {"
        "  background: %1; border: 1px solid %1; border-radius: %2px;"
        "  color: %3; font-weight: 600; padding: 0 14px;"
        "}"
        "QPushButton:hover { background: %4; border-color: %4; }"
        "QPushButton:pressed { background: %5; border-color: %5; }"
        "QPushButton:disabled { background: %6; border-color: %7; color: %8; }")
        .arg(t->colorOperationAccent.name())
        .arg(t->radiusMD)
        .arg(t->colorTextInverted.name())
        .arg(t->colorOperationAccentHover.name())
        .arg(t->colorOperationAccentPressed.name())
        .arg(t->colorSurface.name())
        .arg(t->colorBorderLight.name())
        .arg(t->colorTextDisabled.name()));
    connect(burnBtn, &QPushButton::clicked, this, &ToolOptionsBar::burnRequested);
    lay->addWidget(burnBtn);

    lay->addStretch();

    // Connections
    connect(m_moveAutoSelect, &QCheckBox::toggled, this, [this](bool checked) {
        m_moveAutoSelectTarget->setEnabled(checked);
        emit moveAutoSelectChanged(checked);
    });

    connect(m_moveAutoSelectTarget, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ToolOptionsBar::moveAutoSelectTargetChanged);

    connect(m_moveShowTransformControls, &QCheckBox::toggled,
            this, &ToolOptionsBar::moveShowTransformControlsChanged);

    setObjectContext(0, false, 0, false, false, 0);
    return w;
}

void ToolOptionsBar::setObjectContext(int selectionCount, bool canUngroup,
                                      int vectorPathCount, bool canBreakApart,
                                      bool canConvertToPath,
                                      int duplicateCandidateCount)
{
    if (m_objectGroupBtn) m_objectGroupBtn->setEnabled(selectionCount >= 1);
    if (m_objectUngroupBtn) m_objectUngroupBtn->setEnabled(canUngroup);
    if (m_objectArrangeBtn) m_objectArrangeBtn->setEnabled(selectionCount >= 1);
    for (auto* button : m_objectAlignButtons)
        button->setEnabled(selectionCount >= 1);
    if (m_objectAlignTargetCombo)
        m_objectAlignTargetCombo->setEnabled(selectionCount >= 1);
    for (auto* button : m_objectDistributeButtons)
        button->setEnabled(selectionCount >= 3);
    for (auto* button : m_objectTwoPathButtons)
        button->setEnabled(vectorPathCount >= 2);
    if (m_objectPathBreakApartBtn) m_objectPathBreakApartBtn->setEnabled(canBreakApart);
    if (m_objectPathReverseBtn) m_objectPathReverseBtn->setEnabled(vectorPathCount >= 1);
    if (m_objectPathObjectToPathBtn)
        m_objectPathObjectToPathBtn->setEnabled(canConvertToPath);
    // Two objects is the floor for "is one of them a copy of the other".
    if (m_objectPathDeleteDuplicatesBtn)
        m_objectPathDeleteDuplicatesBtn->setEnabled(duplicateCandidateCount >= 2);
}

void ToolOptionsBar::setAlignTarget(int target)
{
    if (!m_objectAlignTargetCombo) return;
    const int index = m_objectAlignTargetCombo->findData(target);
    if (index < 0 || index == m_objectAlignTargetCombo->currentIndex()) return;
    const QSignalBlocker block(m_objectAlignTargetCombo);
    m_objectAlignTargetCombo->setCurrentIndex(index);
}

QWidget* ToolOptionsBar::createTransformPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t->colorTextBright.name()));
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    m_transformFields = new TransformFieldsWidget(TransformFieldsMode::OptionsBar, w);
    lay->addWidget(m_transformFields);

    lay->addSpacing(t->spaceSM);

    m_transformCancelBtn = new QPushButton(w);
    m_transformCancelBtn->setIcon(makeIcon(":/icons/ui-cancel.png"));
    m_transformCancelBtn->setIconSize(QSize(20, 20));
    m_transformCancelBtn->setFixedSize(26, 26);
    bindShortcutTooltip(m_transformCancelBtn,
                        QStringLiteral("canvas.cancel"),
                        tr("Cancel transform"));
    lay->addWidget(m_transformCancelBtn);

    m_transformApplyBtn = new QPushButton(w);
    m_transformApplyBtn->setIcon(makeIcon(":/icons/ui-apply.png"));
    m_transformApplyBtn->setIconSize(QSize(20, 20));
    m_transformApplyBtn->setFixedSize(26, 26);
    bindShortcutTooltip(m_transformApplyBtn,
                        QStringLiteral("canvas.commit"),
                        tr("Apply transform"));
    lay->addWidget(m_transformApplyBtn);

    lay->addStretch();

    connect(m_transformFields, &TransformFieldsWidget::fieldEdited,
            this, [this](int field, double value) {
        emit transformFieldEdited(field, value, transformProportionsLocked());
    });
    connect(m_transformCancelBtn, &QPushButton::clicked,
            this, &ToolOptionsBar::transformCancelClicked);
    connect(m_transformApplyBtn, &QPushButton::clicked,
            this, &ToolOptionsBar::transformApplyClicked);

    return w;
}

QWidget* ToolOptionsBar::createSkewPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t->colorTextBright.name()));
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    // Distort / Perspective (enabled only when a raster layer is active). These
    // reuse the exact handlers/commands previously hosted on the Move page.
    m_distortBtn = new QPushButton(tr("Distort"));
    m_distortBtn->setCheckable(true);
    // m_distortBtn->setFixedHeight(24);
    m_distortBtn->setEnabled(false);
    m_distortBtn->setToolTip(tr("Distort: drag each corner freely"));
    lay->addWidget(m_distortBtn);

    m_perspectiveBtn = new QPushButton(tr("Perspective"));
    m_perspectiveBtn->setCheckable(true);
    // m_perspectiveBtn->setFixedHeight(24);
    m_perspectiveBtn->setEnabled(false);
    m_perspectiveBtn->setToolTip(tr("Perspective: coupled corner dragging"));
    lay->addWidget(m_perspectiveBtn);

    m_distortResetBtn = new QPushButton(this);
    m_distortResetBtn->setIcon(makeIcon(":/icons/transform-reset.png"));
    m_distortResetBtn->setIconSize(QSize(24, 24));
    m_distortResetBtn->setFixedSize(26, 26);
    m_distortResetBtn->setEnabled(false);
    m_distortResetBtn->setToolTip(tr("Reset distort/perspective to the original shape"));
    lay->addWidget(m_distortResetBtn);

    m_distortApplyBtn = new QPushButton(this);
    m_distortApplyBtn->setIcon(makeIcon(":/icons/skew-apply.png"));
    m_distortApplyBtn->setIconSize(QSize(24, 24));
    m_distortApplyBtn->setFixedSize(26, 26);
    m_distortApplyBtn->setEnabled(false);
    bindShortcutTooltip(m_distortApplyBtn,
                        QStringLiteral("canvas.commit"),
                        tr("Apply the transform and exit edit mode"));
    lay->addWidget(m_distortApplyBtn);

    lay->addStretch();

    connect(m_distortBtn, &QPushButton::clicked, this, &ToolOptionsBar::distortClicked);
    connect(m_perspectiveBtn, &QPushButton::clicked, this, &ToolOptionsBar::perspectiveClicked);
    connect(m_distortResetBtn, &QPushButton::clicked, this, &ToolOptionsBar::distortResetClicked);
    connect(m_distortApplyBtn, &QPushButton::clicked, this, &ToolOptionsBar::distortApplyClicked);

    return w;
}

void ToolOptionsBar::setDistortControlsEnabled(bool enabled)
{
    if (m_distortBtn) m_distortBtn->setEnabled(enabled);
    if (m_perspectiveBtn) m_perspectiveBtn->setEnabled(enabled);
    if (!enabled) {
        setDistortModeActive(-1);
        setDistortResetEnabled(false);
        setDistortApplyEnabled(false);
    }
}

void ToolOptionsBar::setDistortResetEnabled(bool enabled)
{
    if (m_distortResetBtn) m_distortResetBtn->setEnabled(enabled);
}

void ToolOptionsBar::setDistortApplyEnabled(bool enabled)
{
    if (m_distortApplyBtn) m_distortApplyBtn->setEnabled(enabled);
}

void ToolOptionsBar::setDistortModeActive(int mode)
{
    // mode matches TransformMode: 3 = Distort, 4 = Perspective, -1 = none.
    if (m_distortBtn) {
        QSignalBlocker b(m_distortBtn);
        m_distortBtn->setChecked(mode == 3);
    }
    if (m_perspectiveBtn) {
        QSignalBlocker b(m_perspectiveBtn);
        m_perspectiveBtn->setChecked(mode == 4);
    }
}

QWidget* ToolOptionsBar::createCropPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t->colorTextBright.name()));
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    // Aspect ratio combo
    lay->addWidget(new QLabel(tr("Ratio:")));
    m_cropRatioCombo = new QComboBox();
    m_cropRatioCombo->addItem(tr("Free"),   QSizeF(0, 0));
    m_cropRatioCombo->addItem(tr("Original"), QSizeF(-1, -1));
    m_cropRatioCombo->addItem(tr("1:1 Square"), QSizeF(1, 1));
    m_cropRatioCombo->addItem(tr("4:3"), QSizeF(4, 3));
    m_cropRatioCombo->addItem(tr("16:9"), QSizeF(16, 9));
    m_cropRatioCombo->addItem(tr("3:2"), QSizeF(3, 2));
    m_cropRatioCombo->addItem(tr("2:3"), QSizeF(2, 3));
    m_cropRatioCombo->addItem(tr("Custom"), QSizeF(-2, -2));
    m_cropRatioCombo->setFixedWidth(110);
    lay->addWidget(m_cropRatioCombo);

    // Custom width/height spinboxes
    m_cropWidthSpin = new QSpinBox();
    m_cropWidthSpin->setRange(1, 100000);
    m_cropWidthSpin->setValue(1920);
    m_cropWidthSpin->setFixedWidth(60);
    m_cropWidthSpin->setEnabled(false);
    lay->addWidget(m_cropWidthSpin);

    auto* xLabel = new QLabel(tr("×"));
    xLabel->setFixedWidth(12);
    xLabel->setAlignment(Qt::AlignCenter);
    lay->addWidget(xLabel);

    m_cropHeightSpin = new QSpinBox();
    m_cropHeightSpin->setRange(1, 100000);
    m_cropHeightSpin->setValue(1080);
    m_cropHeightSpin->setFixedWidth(60);
    m_cropHeightSpin->setEnabled(false);
    lay->addWidget(m_cropHeightSpin);

    // Separator

    lay->addWidget(new ToolBarSeparator(this));

    // Straighten slider
    m_cropStraightenSlider = new ScrubbableValueInput(tr("Straighten"), -450, 450, 0, tr("°"), 1, this);
    lay->addWidget(m_cropStraightenSlider);

    lay->addWidget(new ToolBarSeparator(this));

    // Guide overlay combo
    lay->addWidget(new QLabel(tr("Guides:")));
    m_cropGuideCombo = new QComboBox();
    m_cropGuideCombo->addItem(tr("None"), 0);
    m_cropGuideCombo->addItem(tr("Rule of Thirds"), 1);
    m_cropGuideCombo->addItem(tr("Golden Ratio"), 2);
    m_cropGuideCombo->addItem(tr("Grid"), 3);
    m_cropGuideCombo->setCurrentIndex(1);
    m_cropGuideCombo->setFixedWidth(120);
    lay->addWidget(m_cropGuideCombo);

    // Separator
    lay->addWidget(new ToolBarSeparator(this));

    // Overlay opacity
    m_cropOverlaySlider = new ScrubbableValueInput(tr("Overlay"), 0, 100, 40, tr("%"), 1, this);
    lay->addWidget(m_cropOverlaySlider);

    lay->addWidget(new ToolBarSeparator(this));

    // Reset button
    m_cropResetBtn = new QPushButton(this);
    m_cropResetBtn->setIcon(makeIcon(":/icons/crop-reset.png"));
    m_cropResetBtn->setIconSize(QSize(24, 24));
    m_cropResetBtn->setFixedSize(26, 26);
    bindShortcutTooltip(m_cropResetBtn, QStringLiteral("canvas.cancel"), tr("Reset Crop"));
    lay->addWidget(m_cropResetBtn);

    m_cropCommitBtn = new QPushButton(this);
    m_cropCommitBtn->setIcon(makeIcon(":/icons/crop-apply.png"));
    m_cropCommitBtn->setIconSize(QSize(24, 24));
    m_cropCommitBtn->setFixedSize(26, 26);
    bindShortcutTooltip(m_cropCommitBtn, QStringLiteral("canvas.commit"), tr("Apply Crop"));
    lay->addWidget(m_cropCommitBtn);

    lay->addStretch();

    // Connections
    connect(m_cropRatioCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
        QSizeF ratio = m_cropRatioCombo->itemData(idx).toSizeF();
        bool custom = (ratio.width() == -2);
        m_cropWidthSpin->setEnabled(custom);
        m_cropHeightSpin->setEnabled(custom);
        emit cropAspectRatioChanged(ratio);
        if (custom) {
            // Custom → immediately apply current W×H to crop rect
            emit cropCustomSizeChanged(m_cropWidthSpin->value(), m_cropHeightSpin->value());
        }
    });

    connect(m_cropWidthSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
        if (!m_cropRatioCombo || m_cropRatioCombo->currentData().toSizeF().width() != -2)
            return;
        emit cropCustomSizeChanged(v, m_cropHeightSpin->value());
    });

    connect(m_cropHeightSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) {
        if (!m_cropRatioCombo || m_cropRatioCombo->currentData().toSizeF().width() != -2)
            return;
        emit cropCustomSizeChanged(m_cropWidthSpin->value(), v);
    });

    connect(m_cropStraightenSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit cropStraightenChanged(static_cast<float>(scrubInt(v)) / 10.0f);
    });

    connect(m_cropGuideCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ToolOptionsBar::cropGuideChanged);

    connect(m_cropOverlaySlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit cropOverlayOpacityChanged(static_cast<float>(scrubInt(v)) / 100.0f);
    });

    connect(m_cropResetBtn, &QPushButton::clicked,
            this, &ToolOptionsBar::cropResetClicked);

    connect(m_cropCommitBtn, &QPushButton::clicked,
            this, &ToolOptionsBar::cropCommitClicked);

    return w;
}

void ToolOptionsBar::cycleCropGuide()
{
    if (!m_cropGuideCombo) return;
    const int n = m_cropGuideCombo->count();
    if (n <= 0) return;
    // currentIndexChanged → cropGuideChanged is emitted by the existing connect.
    m_cropGuideCombo->setCurrentIndex((m_cropGuideCombo->currentIndex() + 1) % n);
}

void ToolOptionsBar::swapCropAspect()
{
    if (!m_cropRatioCombo) return;
    const QSizeF ratio = m_cropRatioCombo->currentData().toSizeF();
    // Free (0,0) and Original (-1,-1) have no orientation to swap.
    if (ratio.width() == 0 || ratio.width() == -1) return;

    if (ratio.width() == -2) {
        // Custom: swap the W/H spinboxes (block their valueChanged so the swap
        // applies as a single cropCustomSizeChanged, not two intermediate ones).
        if (!m_cropWidthSpin || !m_cropHeightSpin) return;
        const int w = m_cropWidthSpin->value();
        const int h = m_cropHeightSpin->value();
        m_cropWidthSpin->blockSignals(true);
        m_cropHeightSpin->blockSignals(true);
        m_cropWidthSpin->setValue(h);
        m_cropHeightSpin->setValue(w);
        m_cropWidthSpin->blockSignals(false);
        m_cropHeightSpin->blockSignals(false);
        emit cropCustomSizeChanged(h, w);
        return;
    }

    // Fixed ratio: apply the swapped orientation. Prefer selecting a combo item
    // that matches (e.g. 3:2 ↔ 2:3) so the label stays in sync; otherwise apply
    // the swapped ratio directly and leave the combo label as-is.
    const QSizeF swapped(ratio.height(), ratio.width());
    for (int i = 0; i < m_cropRatioCombo->count(); ++i) {
        if (m_cropRatioCombo->itemData(i).toSizeF() == swapped) {
            m_cropRatioCombo->setCurrentIndex(i);   // emits cropAspectRatioChanged
            return;
        }
    }
    emit cropAspectRatioChanged(swapped);
}

QWidget* ToolOptionsBar::createFillBucketPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    m_fillToleranceSlider = new ScrubbableValueInput(tr("Tolerance"), 0, 255, 32, QString(), 1, this);
    lay->addWidget(m_fillToleranceSlider);

    lay->addWidget(new ToolBarSeparator(this));

    m_fillColorBtn = new QPushButton(this);
    m_fillColorBtn->setFixedSize(24, 24);
    m_fillColorBtn->setStyleSheet(colorBtnStyle(Qt::black));
    lay->addWidget(m_fillColorBtn);

    lay->addStretch();

    connect(m_fillToleranceSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit fillBucketToleranceChanged(scrubInt(v));
    });

    connect(m_fillColorBtn, &QPushButton::clicked, this, [this]() {
        if (m_fillColorDlg) { m_fillColorDlg->raise(); m_fillColorDlg->activateWindow(); return; }
        auto* dlg = new ColorPickerDialog(m_foreground, ColorPickerMode::Foreground, this);
        m_fillColorDlg = dlg;
        connect(dlg, &ColorPickerDialog::colorAccepted, this, [this](const QColor& c) {
            m_fillColorBtn->setStyleSheet(colorBtnStyle(c));
            emit fillBucketColorChanged(c);
        });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showModeless();
    });

    return w;
}

QWidget* ToolOptionsBar::createGradientPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    m_gradientPreviewBtn = new QToolButton(this);
    m_gradientPreviewBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_gradientPreviewBtn->setPopupMode(QToolButton::MenuButtonPopup);
    m_gradientPreviewBtn->setFixedSize(150, 24);
    m_gradientPreviewBtn->setIconSize(QSize(126, 18));
    m_gradientPreviewBtn->setMenu(new QMenu(m_gradientPreviewBtn));
    lay->addWidget(m_gradientPreviewBtn);

    m_gradientKindGroup = new QButtonGroup(this);
    m_gradientKindGroup->setExclusive(true);
    auto addKindButtonIcon = [&](const QString& iconPath, GradientKind kind, const QString& tip) {
        auto* btn = new QPushButton(this);
        btn->setCheckable(true);
        btn->setFixedSize(30, 30);
        btn->setIconSize(QSize(24, 24));
        btn->setIcon(QIcon(iconPath));
        btn->setToolTip(tip);
        const int id = static_cast<int>(kind);
        m_gradientKindGroup->addButton(btn, id);
        lay->addWidget(btn);
        if (m_gradientDefinition.kind == kind)
            btn->setChecked(true);
    };
    
    lay->addWidget(new ToolBarSeparator(this));

    addKindButtonIcon(QStringLiteral(":/icons/gradient-linear.png"), GradientKind::Linear, tr("Linear Gradient"));
    addKindButtonIcon(QStringLiteral(":/icons/gradient-radial.png"), GradientKind::Radial, tr("Radial Gradient"));
    addKindButtonIcon(QStringLiteral(":/icons/gradient-angle.png"), GradientKind::Angle, tr("Angle Gradient"));
    addKindButtonIcon(QStringLiteral(":/icons/gradient-reflected.png"), GradientKind::Reflected, tr("Reflected Gradient"));
    addKindButtonIcon(QStringLiteral(":/icons/gradient-diamond.png"), GradientKind::Diamond, tr("Diamond Gradient"));

    lay->addWidget(new ToolBarSeparator(this));

    lay->addWidget(new QLabel(tr("Mode:")));
    m_gradientBlendModeCombo = new QComboBox(this);
    // Same grouped picker as the layer panel (renderer/BlendRules.hpp); the
    // BlendMode value rides in the item data, not in the row index.
    for (const auto& e : blend::pickerEntries()) {
        if (!e.label) {
            m_gradientBlendModeCombo->insertSeparator(m_gradientBlendModeCombo->count());
            continue;
        }
        m_gradientBlendModeCombo->addItem(tr(e.label), static_cast<int>(e.mode));
    }
    // Wider than the other tool combos: the grouped picker carries longer
    // labels ("Linear Dodge (Add)").
    m_gradientBlendModeCombo->setFixedWidth(140);
    lay->addWidget(m_gradientBlendModeCombo);

    lay->addWidget(new ToolBarSeparator(this));

    m_gradientOpacityInput = new ScrubbableValueInput(tr("Opacity"), 0, 100, 100, tr("%"), 1, this);
    lay->addWidget(m_gradientOpacityInput);

    lay->addWidget(new ToolBarSeparator(this));

    m_gradientReverseCb = new AppCheckBox(tr("Reverse"), this);
    m_gradientDitherCb = new AppCheckBox(tr("Dither"), this);
    m_gradientTransparencyCb = new AppCheckBox(tr("Transparency"), this);
    lay->addWidget(m_gradientReverseCb);
    lay->addWidget(m_gradientDitherCb);
    lay->addWidget(m_gradientTransparencyCb);

    lay->addWidget(new ToolBarSeparator(this));

    lay->addWidget(new QLabel(tr("Method:")));
    m_gradientMethodCombo = new QComboBox(this);
    m_gradientMethodCombo->addItem(gradientInterpolationName(GradientInterpolationMethod::Perceptual),
                                   static_cast<int>(GradientInterpolationMethod::Perceptual));
    m_gradientMethodCombo->addItem(gradientInterpolationName(GradientInterpolationMethod::Linear),
                                   static_cast<int>(GradientInterpolationMethod::Linear));
    m_gradientMethodCombo->addItem(gradientInterpolationName(GradientInterpolationMethod::Classic),
                                   static_cast<int>(GradientInterpolationMethod::Classic));
    m_gradientMethodCombo->setFixedWidth(112);
    lay->addWidget(m_gradientMethodCombo);
    lay->addStretch();

    connect(m_gradientPreviewBtn, &QToolButton::clicked,
            this, &ToolOptionsBar::openGradientEditor);
    connect(m_gradientKindGroup, &QButtonGroup::idClicked, this, [this](int id) {
        m_gradientDefinition.kind = static_cast<GradientKind>(id);
        refreshGradientPreview();
        emit gradientDefinitionChanged(m_gradientDefinition);
    });
    connect(m_gradientBlendModeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        const QVariant mode = m_gradientBlendModeCombo->itemData(index);
        if (mode.isValid()) emit gradientBlendModeChanged(mode.toInt());
    });
    connect(m_gradientOpacityInput, &ScrubbableValueInput::valueChanged, this, [this](double value) {
        emit gradientOpacityChanged(scrubInt(value));
    });
    connect(m_gradientReverseCb, &QCheckBox::toggled, this, [this](bool checked) {
        m_gradientDefinition.reverse = checked;
        refreshGradientPreview();
        emit gradientDefinitionChanged(m_gradientDefinition);
    });
    connect(m_gradientDitherCb, &QCheckBox::toggled, this, [this](bool checked) {
        m_gradientDefinition.dither = checked;
        emit gradientDefinitionChanged(m_gradientDefinition);
    });
    connect(m_gradientTransparencyCb, &QCheckBox::toggled, this, [this](bool checked) {
        m_gradientDefinition.transparency = checked;
        refreshGradientPreview();
        emit gradientDefinitionChanged(m_gradientDefinition);
    });
    connect(m_gradientMethodCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        m_gradientDefinition.interpolation = static_cast<GradientInterpolationMethod>(
            m_gradientMethodCombo->currentData().toInt());
        refreshGradientPreview();
        emit gradientDefinitionChanged(m_gradientDefinition);
    });
    if (m_gradientPresetManager) {
        connect(m_gradientPresetManager, &GradientPresetManager::presetsChanged,
                this, &ToolOptionsBar::refreshGradientPresetMenu);
        connect(m_gradientPresetManager, &GradientPresetManager::currentGradientChanged,
                this, &ToolOptionsBar::setGradientDefinition);
    }

    setGradientDefinition(m_gradientDefinition);
    return w;
}

bool ToolOptionsBar::moveAutoSelect() const
{
    return true;
}

int ToolOptionsBar::moveAutoSelectTarget() const
{
    return m_moveAutoSelectTarget ? m_moveAutoSelectTarget->currentIndex() : 0;
}

bool ToolOptionsBar::showTransformControls() const
{
    return true;
}

bool ToolOptionsBar::transformProportionsLocked() const
{
    return m_transformFields && m_transformFields->proportionsLocked();
}

bool ToolOptionsBar::shapeTransformProportionsLocked() const
{
    return m_shapeTransformFields && m_shapeTransformFields->proportionsLocked();
}

void ToolOptionsBar::showTransformOptions(bool show)
{
    if (!m_stack) return;
    if (show)
        m_stack->setCurrentIndex(12);
}

void ToolOptionsBar::setTransformValues(double widthMm, double heightMm,
                                        double posX, double posY,
                                        double rotationDeg)
{
    if (m_transformFields)
        m_transformFields->setTransformValues(widthMm, heightMm, posX, posY, rotationDeg);
}

void ToolOptionsBar::setTransformFieldsEnabled(bool enabled)
{
    if (m_transformFields)
        m_transformFields->setFieldsEnabled(enabled);
    if (m_transformCancelBtn)
        m_transformCancelBtn->setEnabled(enabled);
    if (m_transformApplyBtn)
        m_transformApplyBtn->setEnabled(enabled);
}

void ToolOptionsBar::setMoveAutoSelect(bool enabled)
{
    if (!m_moveAutoSelect) return;
    m_moveAutoSelect->blockSignals(true);
    m_moveAutoSelect->setChecked(true);
    m_moveAutoSelectTarget->setEnabled(true);
    m_moveAutoSelect->blockSignals(false);
    Q_UNUSED(enabled);
}

void ToolOptionsBar::setMoveAutoSelectTarget(int target)
{
    if (!m_moveAutoSelectTarget) return;
    m_moveAutoSelectTarget->blockSignals(true);
    m_moveAutoSelectTarget->setCurrentIndex(target);
    m_moveAutoSelectTarget->blockSignals(false);
}

void ToolOptionsBar::setShowTransformControls(bool show)
{
    if (!m_moveShowTransformControls) return;
    m_moveShowTransformControls->blockSignals(true);
    m_moveShowTransformControls->setChecked(true);
    m_moveShowTransformControls->blockSignals(false);
    Q_UNUSED(show);
}

void ToolOptionsBar::pickColor()
{
    if (m_foregroundColorDlg) {
        m_foregroundColorDlg->raise();
        m_foregroundColorDlg->activateWindow();
        return;
    }
    auto* dlg = new ColorPickerDialog(m_foreground, ColorPickerMode::Foreground, this);
    m_foregroundColorDlg = dlg;
    connect(dlg, &ColorPickerDialog::colorAccepted, this, [this](const QColor& c) {
        emit foregroundColorChanged(c);
    });
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->showModeless();
}

QWidget* ToolOptionsBar::createEyedropperPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    // Sample Mode combo
    lay->addWidget(new QLabel(tr("Sample:")));
    auto* modeCombo = new QComboBox(this);
    modeCombo->addItem(tr("All Layers"), 0);     // Composite
    modeCombo->addItem(tr("Current Layer"), 1);  // CurrentLayer
    modeCombo->setCurrentIndex(0);
    modeCombo->setFixedWidth(120);
    lay->addWidget(modeCombo);

    lay->addWidget(new ToolBarSeparator(this));

    // Sample Size combo
    lay->addWidget(new QLabel(tr("Size:")));
    auto* sizeCombo = new QComboBox(this);
    sizeCombo->addItem(tr("Point Sample"), 0);
    sizeCombo->addItem(tr("3×3 Average"), 1);
    sizeCombo->addItem(tr("5×5 Average"), 2);
    sizeCombo->addItem(tr("11×11 Average"), 3);
    sizeCombo->setCurrentIndex(0);
    sizeCombo->setFixedWidth(130);
    lay->addWidget(sizeCombo);


    lay->addStretch();

    connect(modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ToolOptionsBar::eyedropperSampleModeChanged);
    connect(sizeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ToolOptionsBar::eyedropperSampleSizeChanged);

    return w;
}

void ToolOptionsBar::setForegroundColor(const QColor& color)
{
    m_foreground = color;
    // if (m_colorBtn) m_colorBtn->setStyleSheet(colorBtnStyle(color));
    m_textColor = color;
    if (m_textColorBtn) m_textColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_fillColorBtn) m_fillColorBtn->setStyleSheet(colorBtnStyle(color));
    m_shapeFillColor = color;
    if (m_shapeFillColorBtn) m_shapeFillColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_penFillColorBtn) m_penFillColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_gradientPresetManager)
        m_gradientPresetManager->setSessionColors(m_foreground, m_background);
}

void ToolOptionsBar::setBackgroundColor(const QColor& color)
{
    m_background = color;
    m_shapeStrokeColor = color;
    if (m_shapeStrokeColorBtn) m_shapeStrokeColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_penStrokeColorBtn) m_penStrokeColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_gradientPresetManager)
        m_gradientPresetManager->setSessionColors(m_foreground, m_background);
}

void ToolOptionsBar::setShapeType(int type)
{
    if (m_shapeTypeGroup) {
        QSignalBlocker blocker(m_shapeTypeGroup);
        if (auto* btn = m_shapeTypeGroup->button(type))
            btn->setChecked(true);
    }
    const bool isRect = (type == 0);
    const bool isPoly = (type == 3);
    const bool isStar = (type == 5);
    if (m_shapeCornerRadiusSlider)
        m_shapeCornerRadiusSlider->setVisible(isRect);
    if (m_shapeSidesInput)
        m_shapeSidesInput->setVisible(isPoly || isStar);
}

void ToolOptionsBar::setShapeFillColor(const QColor& color)
{
    m_shapeFillColor = color;
    if (m_shapeFillColorBtn)
        m_shapeFillColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_penFillColorBtn)
        m_penFillColorBtn->setStyleSheet(colorBtnStyle(color));
}

void ToolOptionsBar::setShapeFillEnabled(bool enabled)
{
    if (!m_shapeFillCb)
        return;
    QSignalBlocker blocker(m_shapeFillCb);
    m_shapeFillCb->setChecked(enabled);
    if (m_shapeFillColorBtn)
        m_shapeFillColorBtn->setEnabled(enabled);
    if (m_penFillCb) {
        QSignalBlocker penBlocker(m_penFillCb);
        m_penFillCb->setChecked(enabled);
    }
    if (m_penFillColorBtn)
        m_penFillColorBtn->setEnabled(enabled);
}

void ToolOptionsBar::setShapeStrokeColor(const QColor& color)
{
    m_shapeStrokeColor = color;
    if (m_shapeStrokeColorBtn)
        m_shapeStrokeColorBtn->setStyleSheet(colorBtnStyle(color));
    if (m_penStrokeColorBtn)
        m_penStrokeColorBtn->setStyleSheet(colorBtnStyle(color));
}

void ToolOptionsBar::setShapeStrokeEnabled(bool enabled)
{
    if (!m_shapeStrokeCb)
        return;
    QSignalBlocker blocker(m_shapeStrokeCb);
    m_shapeStrokeCb->setChecked(enabled);
    if (m_shapeStrokeColorBtn)
        m_shapeStrokeColorBtn->setEnabled(enabled);
    if (m_penStrokeCb) {
        QSignalBlocker penBlocker(m_penStrokeCb);
        m_penStrokeCb->setChecked(enabled);
    }
    if (m_penStrokeColorBtn)
        m_penStrokeColorBtn->setEnabled(enabled);
}

void ToolOptionsBar::setShapeStrokeWidth(int width)
{
    // The Shape context bar has no border-width field of its own anymore;
    // this only mirrors onto the Pen tool's stroke-width slider.
    if (!m_penStrokeWidthSlider)
        return;
    QSignalBlocker blocker(m_penStrokeWidthSlider);
    m_penStrokeWidthSlider->setValue(width);
}

void ToolOptionsBar::setShapeTransformValues(double widthMm, double heightMm,
                                             double posX, double posY,
                                             double rotationDeg)
{
    if (m_shapeTransformFields)
        m_shapeTransformFields->setTransformValues(widthMm, heightMm, posX,
                                                    posY, rotationDeg);
}

void ToolOptionsBar::setShapeTransformFieldsEnabled(bool enabled)
{
    if (m_shapeTransformFields)
        m_shapeTransformFields->setFieldsEnabled(enabled);
}

void ToolOptionsBar::setShapeCornerRadius(int radius)
{
    if (!m_shapeCornerRadiusSlider)
        return;
    QSignalBlocker blocker(m_shapeCornerRadiusSlider);
    m_shapeCornerRadiusSlider->setValue(radius);
}

void ToolOptionsBar::setShapeSides(int sides)
{
    if (!m_shapeSidesInput)
        return;
    QSignalBlocker blocker(m_shapeSidesInput);
    m_shapeSidesInput->setValue(sides);
}

GradientDefinition ToolOptionsBar::gradientDefinition() const
{
    return m_gradientDefinition;
}

void ToolOptionsBar::setGradientDefinition(const GradientDefinition& definition)
{
    m_gradientDefinition = definition;
    m_gradientDefinition.normalize();

    if (m_gradientKindGroup) {
        QSignalBlocker blocker(m_gradientKindGroup);
        if (auto* btn = m_gradientKindGroup->button(static_cast<int>(m_gradientDefinition.kind)))
            btn->setChecked(true);
    }
    if (m_gradientReverseCb) {
        QSignalBlocker blocker(m_gradientReverseCb);
        m_gradientReverseCb->setChecked(m_gradientDefinition.reverse);
    }
    if (m_gradientDitherCb) {
        QSignalBlocker blocker(m_gradientDitherCb);
        m_gradientDitherCb->setChecked(m_gradientDefinition.dither);
    }
    if (m_gradientTransparencyCb) {
        QSignalBlocker blocker(m_gradientTransparencyCb);
        m_gradientTransparencyCb->setChecked(m_gradientDefinition.transparency);
    }
    if (m_gradientMethodCombo) {
        QSignalBlocker blocker(m_gradientMethodCombo);
        const int idx = m_gradientMethodCombo->findData(static_cast<int>(m_gradientDefinition.interpolation));
        m_gradientMethodCombo->setCurrentIndex(std::max(0, idx));
    }

    refreshGradientPreview();
    refreshGradientPresetMenu();
    emit gradientDefinitionChanged(m_gradientDefinition);
}

void ToolOptionsBar::refreshGradientPreview()
{
    if (!m_gradientPreviewBtn)
        return;

    const QImage preview = GradientRenderer::generateThumbnail(m_gradientDefinition, QSize(126, 18));
    m_gradientPreviewBtn->setIcon(QIcon(QPixmap::fromImage(preview)));
    m_gradientPreviewBtn->setToolTip(m_gradientDefinition.name.isEmpty()
        ? tr("Edit Gradient")
        : m_gradientDefinition.name);
}

void ToolOptionsBar::refreshGradientPresetMenu()
{
    if (!m_gradientPreviewBtn || !m_gradientPreviewBtn->menu() || !m_gradientPresetManager)
        return;

    auto* menu = m_gradientPreviewBtn->menu();
    menu->clear();
    for (const auto& preset : m_gradientPresetManager->presets()) {
        auto* action = menu->addAction(
            QIcon(QPixmap::fromImage(GradientRenderer::generateThumbnail(preset, QSize(96, 24)))),
            preset.name);
        connect(action, &QAction::triggered, this, [this, preset]() {
            if (m_gradientPresetManager)
                m_gradientPresetManager->setCurrentGradient(preset);
            else
                setGradientDefinition(preset);
        });
    }
}

void ToolOptionsBar::openGradientEditor()
{
    if (!m_gradientPresetManager)
        return;

    if (m_gradientEditorDlg) {
        m_gradientEditorDlg->raise();
        m_gradientEditorDlg->activateWindow();
        return;
    }

    auto* dialog = new GradientEditorDialog(m_gradientPresetManager,
                                            m_gradientDefinition, this);
    m_gradientEditorDlg = dialog;
    connect(dialog, &QDialog::accepted, this, [this, dialog]() {
        setGradientDefinition(dialog->gradient());
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowFlags(dialog->windowFlags() | Qt::Tool);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

QWidget* ToolOptionsBar::createShapePage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    // Shape Type buttons
    lay->addWidget(new QLabel(tr("Shape:")));
    m_shapeTypeGroup = new QButtonGroup(this);
    m_shapeTypeGroup->setExclusive(true);

    struct ShapeDef { QString icon; QString tip; int id; };
    const std::vector<ShapeDef> shapes = {
        {":/icons/shape-rect.png",    tr("Rectangle"), 0},
        {":/icons/shape-ellipse.png", tr("Ellipse"),   1},
        {":/icons/shape-line.png",    tr("Line"),      2},
        {":/icons/shape-polygon.png", tr("Polygon"),   3},
        {":/icons/shape-star.png", tr("Star"),      5},
        {":/icons/shape.png",         tr("Custom Shapes"), 6},
    };
    for (auto& s : shapes) {
        auto* btn = new QPushButton(this);
        btn->setIcon(makeIcon(s.icon));
        btn->setIconSize(QSize(24, 24));
        btn->setFixedSize(26, 26);
        btn->setCheckable(true);
        btn->setToolTip(s.tip);
        if (s.id == 6)
            m_customShapesBtn = btn;
        m_shapeTypeGroup->addButton(btn, s.id);
        lay->addWidget(btn);
    }
    m_shapeTypeGroup->button(0)->setChecked(true);

    lay->addWidget(new ToolBarSeparator(this));

    // Fill color
    m_shapeFillCb = new AppCheckBox(tr("Fill"), this);
    m_shapeFillCb->setChecked(true);
    lay->addWidget(m_shapeFillCb);
    m_shapeFillColorBtn = new QPushButton(this);
    m_shapeFillColorBtn->setFixedSize(24, 24);
    m_shapeFillColorBtn->setStyleSheet(colorBtnStyle(m_shapeFillColor));
    lay->addWidget(m_shapeFillColorBtn);

    lay->addWidget(new ToolBarSeparator(this));

    // Stroke color
    m_shapeStrokeCb = new AppCheckBox(tr("Stroke"), this);
    m_shapeStrokeCb->setChecked(true);
    lay->addWidget(m_shapeStrokeCb);
    m_shapeStrokeColorBtn = new QPushButton(this);
    m_shapeStrokeColorBtn->setFixedSize(24, 24);
    m_shapeStrokeColorBtn->setStyleSheet(colorBtnStyle(m_shapeStrokeColor));
    lay->addWidget(m_shapeStrokeColorBtn);

    lay->addWidget(new ToolBarSeparator(this));

    // Geometry: width/height/position/rotation of the active shape layer —
    // the same fields and semantics as the Properties panel's Transform
    // section (TransformFieldsWidget forwards into the same
    // applyPropertiesTransformEdit path via transformFieldEdited).
    m_shapeTransformFields = new TransformFieldsWidget(TransformFieldsMode::OptionsBar, this);
    lay->addWidget(m_shapeTransformFields);

    lay->addWidget(new ToolBarSeparator(this));

    // Corner radius (Rectangle only)
    m_shapeCornerRadiusSlider = new ScrubbableValueInput(tr("Radius"), 0, 500, 0, tr("px"), 1, this);
    lay->addWidget(m_shapeCornerRadiusSlider);

    lay->addWidget(new ToolBarSeparator(this));

    // Sides (Polygon/Star only)
    m_shapeSidesInput = new ScrubbableValueInput(tr("Sides"), 3, 64, 6, QString(), 1, this);
    lay->addWidget(m_shapeSidesInput);

    lay->addStretch();

    // Initial visibility
    m_shapeCornerRadiusSlider->setVisible(true);
    m_shapeSidesInput->setVisible(false);

    // Signals
    connect(m_shapeTypeGroup, QOverload<int>::of(&QButtonGroup::idClicked),
            this, [this](int idx) {
        bool isRect = (idx == 0);
        bool isPoly = (idx == 3);
        bool isStar = (idx == 5);
        m_shapeCornerRadiusSlider->setVisible(isRect);
        m_shapeSidesInput->setVisible(isPoly || isStar);
        emit shapeTypeChanged(idx);
        if (idx == 6)
            emit openCustomShapesPanelRequested();
    });

    connect(m_shapeFillColorBtn, &QPushButton::clicked, this, [this]() {
        if (m_shapeFillCb && !m_shapeFillCb->isChecked()) return;
        if (m_shapeFillDlg) { m_shapeFillDlg->raise(); m_shapeFillDlg->activateWindow(); return; }
        auto* dlg = new ColorPickerDialog(m_shapeFillColor, ColorPickerMode::Foreground, this);
        m_shapeFillDlg = dlg;
        // A selected shape layer follows the dialog while it is open; Cancel
        // re-emits the original colour through the same signal, and the `keep`
        // verdict turns the whole session into one undo step.
        connect(dlg, &ColorPickerDialog::colorPreviewChanged, this, [this](const QColor& c) {
            if (m_shapeFillCb && !m_shapeFillCb->isChecked()) return;
            m_shapeFillColor = c;
            m_shapeFillColorBtn->setStyleSheet(colorBtnStyle(c));
            if (m_penFillColorBtn) m_penFillColorBtn->setStyleSheet(colorBtnStyle(c));
            emit shapeFillColorPreviewChanged(c);
        });
        connect(dlg, &ColorPickerDialog::colorAccepted, this, [this](const QColor& c) {
            if (m_shapeFillCb && !m_shapeFillCb->isChecked()) return;
            m_shapeFillColor = c;
            m_shapeFillColorBtn->setStyleSheet(colorBtnStyle(c));
            if (m_penFillColorBtn) m_penFillColorBtn->setStyleSheet(colorBtnStyle(c));
            emit shapeFillColorChanged(c);
        });
        connect(dlg, &QDialog::finished, this, [this](int result) {
            emit shapeColorPreviewFinished(result == QDialog::Accepted);
        });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showModeless();
    });

    connect(m_shapeStrokeColorBtn, &QPushButton::clicked, this, [this]() {
        if (m_shapeStrokeCb && !m_shapeStrokeCb->isChecked()) return;
        if (m_shapeStrokeDlg) { m_shapeStrokeDlg->raise(); m_shapeStrokeDlg->activateWindow(); return; }
        auto* dlg = new ColorPickerDialog(m_shapeStrokeColor, ColorPickerMode::Foreground, this);
        m_shapeStrokeDlg = dlg;
        connect(dlg, &ColorPickerDialog::colorPreviewChanged, this, [this](const QColor& c) {
            if (m_shapeStrokeCb && !m_shapeStrokeCb->isChecked()) return;
            m_shapeStrokeColor = c;
            m_shapeStrokeColorBtn->setStyleSheet(colorBtnStyle(c));
            if (m_penStrokeColorBtn) m_penStrokeColorBtn->setStyleSheet(colorBtnStyle(c));
            emit shapeStrokeColorPreviewChanged(c);
        });
        connect(dlg, &ColorPickerDialog::colorAccepted, this, [this](const QColor& c) {
            if (m_shapeStrokeCb && !m_shapeStrokeCb->isChecked()) return;
            m_shapeStrokeColor = c;
            m_shapeStrokeColorBtn->setStyleSheet(colorBtnStyle(c));
            if (m_penStrokeColorBtn) m_penStrokeColorBtn->setStyleSheet(colorBtnStyle(c));
            emit shapeStrokeColorChanged(c);
        });
        connect(dlg, &QDialog::finished, this, [this](int result) {
            emit shapeColorPreviewFinished(result == QDialog::Accepted);
        });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showModeless();
    });

    connect(m_shapeFillCb, &QCheckBox::toggled, this, [this](bool checked) {
        setShapeFillEnabled(checked);
        emit shapeFillEnabledChanged(checked);
    });
    connect(m_shapeStrokeCb, &QCheckBox::toggled, this, [this](bool checked) {
        setShapeStrokeEnabled(checked);
        emit shapeStrokeEnabledChanged(checked);
    });
    connect(m_shapeTransformFields, &TransformFieldsWidget::fieldEdited,
            this, [this](int field, double value) {
        emit transformFieldEdited(field, value, shapeTransformProportionsLocked());
    });
    connect(m_shapeCornerRadiusSlider, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit shapeCornerRadiusChanged(scrubInt(v));
    });
    connect(m_shapeSidesInput, &ScrubbableValueInput::valueChanged, this, [this](double v) {
        emit shapeSidesChanged(scrubInt(v));
    });

    return w;
}

QWidget* ToolOptionsBar::createPenPage()
{
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, ThemeManager::instance()->current());

    auto makeButton = [this, lay](const QString& icon, const QString& tip,
                                  bool checkable = false) {
        auto* button = new QPushButton(this);
        button->setIcon(makeIcon(icon));
        button->setIconSize(QSize(24, 24));
        button->setFixedSize(26, 26);
        button->setCheckable(checkable);
        button->setToolTip(tip);
        lay->addWidget(button);
        return button;
    };

    lay->addWidget(new QLabel(tr("Mode:")));
    m_penModeGroup = new QButtonGroup(this);
    m_penModeGroup->setExclusive(true);
    auto* bezier = makeButton(QStringLiteral(":/icons/path-pen.svg"), tr("Bezier: click for lines, drag for curves"), true);
    auto* polyline = makeButton(QStringLiteral(":/icons/path-segment-line.svg"), tr("Polyline"), true);
    m_penModeGroup->addButton(bezier, 0);
    m_penModeGroup->addButton(polyline, 1);
    bezier->setChecked(true);
    connect(m_penModeGroup, QOverload<int>::of(&QButtonGroup::idClicked),
            this, &ToolOptionsBar::penModeChanged);

    lay->addWidget(new ToolBarSeparator(this));
    m_penFinishBtn = makeButton(QStringLiteral(":/icons/path-finish.svg"), tr("Finish open path"));
    m_penCloseBtn = makeButton(QStringLiteral(":/icons/path-close.svg"), tr("Close path"));
    connect(m_penFinishBtn, &QPushButton::clicked, this, &ToolOptionsBar::penFinishClicked);
    connect(m_penCloseBtn, &QPushButton::clicked, this, &ToolOptionsBar::penCloseClicked);

    lay->addWidget(new ToolBarSeparator(this));
    m_penFillCb = new AppCheckBox(tr("Fill"), this);
    m_penFillCb->setChecked(true);
    lay->addWidget(m_penFillCb);
    m_penFillColorBtn = new QPushButton(this);
    m_penFillColorBtn->setFixedSize(24, 24);
    m_penFillColorBtn->setStyleSheet(colorBtnStyle(m_shapeFillColor));
    lay->addWidget(m_penFillColorBtn);

    lay->addWidget(new ToolBarSeparator(this));
    m_penStrokeCb = new AppCheckBox(tr("Stroke"), this);
    m_penStrokeCb->setChecked(true);
    lay->addWidget(m_penStrokeCb);
    m_penStrokeColorBtn = new QPushButton(this);
    m_penStrokeColorBtn->setFixedSize(24, 24);
    m_penStrokeColorBtn->setStyleSheet(colorBtnStyle(m_shapeStrokeColor));
    lay->addWidget(m_penStrokeColorBtn);
    m_penStrokeWidthSlider = new ScrubbableValueInput(tr("Width"), 0, 100, 1, tr("px"), 1, this);
    lay->addWidget(m_penStrokeWidthSlider);

    connect(m_penFillCb, &QCheckBox::toggled, this, [this](bool checked) {
        setShapeFillEnabled(checked);
        emit shapeFillEnabledChanged(checked);
    });
    connect(m_penStrokeCb, &QCheckBox::toggled, this, [this](bool checked) {
        setShapeStrokeEnabled(checked);
        emit shapeStrokeEnabledChanged(checked);
    });
    connect(m_penFillColorBtn, &QPushButton::clicked, this, [this]() {
        if (m_shapeFillColorBtn) m_shapeFillColorBtn->click();
    });
    connect(m_penStrokeColorBtn, &QPushButton::clicked, this, [this]() {
        if (m_shapeStrokeColorBtn) m_shapeStrokeColorBtn->click();
    });
    connect(m_penStrokeWidthSlider, &ScrubbableValueInput::valueChanged, this, [this](double value) {
        const int width = scrubInt(value);
        setShapeStrokeWidth(width);
        emit shapeStrokeWidthChanged(width);
    });

    lay->addStretch();
    return w;
}

QWidget* ToolOptionsBar::createMeasurePage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t->colorTextBright.name()));
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    lay->addWidget(new QLabel(tr("Units:")));
    m_measureUnitCombo = new QComboBox();
    // The userData IS the enum, so reordering or translating the list cannot
    // silently change which unit an index means.
    m_measureUnitCombo->addItem(tr("mm"), static_cast<int>(measure::Unit::Millimeter));
    m_measureUnitCombo->addItem(tr("cm"), static_cast<int>(measure::Unit::Centimeter));
    m_measureUnitCombo->addItem(tr("in"), static_cast<int>(measure::Unit::Inch));
    m_measureUnitCombo->addItem(tr("px"), static_cast<int>(measure::Unit::Pixel));
    m_measureUnitCombo->setFixedWidth(64);
    lay->addWidget(m_measureUnitCombo);

    lay->addWidget(new QLabel(tr("Decimals:")));
    m_measurePrecisionSpin = new QSpinBox();
    m_measurePrecisionSpin->setRange(0, 4);
    m_measurePrecisionSpin->setValue(measure::Options{}.precision);
    m_measurePrecisionSpin->setFixedWidth(48);
    lay->addWidget(m_measurePrecisionSpin);

    lay->addWidget(new ToolBarSeparator(this));

    const measure::Options defaults;
    m_measureBetweenCb = new AppCheckBox(tr("Between crossings"), this);
    m_measureBetweenCb->setToolTip(
        tr("Label the gap between each pair of consecutive crossings, not only "
           "the span from the first to the last"));
    m_measureBetweenCb->setChecked(defaults.showBetween);
    lay->addWidget(m_measureBetweenCb);

    m_measureEndpointsCb = new AppCheckBox(tr("Endpoints"), this);
    m_measureEndpointsCb->setToolTip(
        tr("Count where the measurement starts and ends as crossings, so the "
           "distance from the cursor to the first edge is measured too"));
    m_measureEndpointsCb->setChecked(defaults.includeEndpoints);
    lay->addWidget(m_measureEndpointsCb);

    m_measureDeltasCb = new AppCheckBox(tr("dX / dY"), this);
    m_measureDeltasCb->setChecked(defaults.showDeltas);
    lay->addWidget(m_measureDeltasCb);

    m_measureAngleCb = new AppCheckBox(tr("Angle"), this);
    m_measureAngleCb->setChecked(defaults.showAngle);
    lay->addWidget(m_measureAngleCb);

    lay->addStretch();

    connect(m_measureUnitCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { emitMeasureOptions(); });
    connect(m_measurePrecisionSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { emitMeasureOptions(); });
    for (AppCheckBox* box : {m_measureBetweenCb, m_measureEndpointsCb,
                             m_measureDeltasCb, m_measureAngleCb}) {
        connect(box, &QCheckBox::toggled, this, [this](bool) { emitMeasureOptions(); });
    }

    return w;
}

// No options, by design: the tool takes one click and the move it makes is
// the machine's own rapid. What the page carries instead is the sentence that
// says what the click DOES, because this is the one canvas tool that acts on
// hardware rather than on the document -- the live machine state behind it
// (connected, idle, on the bed) is on the reticle, where the operator is
// already looking.
QWidget* ToolOptionsBar::createGoToPositionPage()
{
    auto* t = ThemeManager::instance()->current();
    auto* w = new QWidget(this);
    w->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t->colorTextBright.name()));
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, t);

    lay->addWidget(new QLabel(
        tr("Click the workspace to send the laser head there — beam off, at the "
           "Machine panel's jog speed")));
    lay->addStretch();
    return w;
}

void ToolOptionsBar::emitMeasureOptions()
{
    if (!m_measureUnitCombo || !m_measurePrecisionSpin)
        return;

    measure::Options options;
    options.unit = static_cast<measure::Unit>(
        m_measureUnitCombo->currentData().toInt());
    options.precision = m_measurePrecisionSpin->value();
    options.showBetween = m_measureBetweenCb && m_measureBetweenCb->isChecked();
    options.includeEndpoints = m_measureEndpointsCb && m_measureEndpointsCb->isChecked();
    options.showDeltas = m_measureDeltasCb && m_measureDeltasCb->isChecked();
    options.showAngle = m_measureAngleCb && m_measureAngleCb->isChecked();
    emit measureOptionsChanged(options);
}

QWidget* ToolOptionsBar::createNodePage()
{
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);
    configureOptionsLayout(lay, ThemeManager::instance()->current());

    auto makeButton = [this, lay](const QString& icon, const QString& tip) {
        auto* button = new QPushButton(this);
        button->setIcon(makeIcon(icon));
        button->setIconSize(QSize(24, 24));
        button->setFixedSize(26, 26);
        button->setToolTip(tip);
        lay->addWidget(button);
        return button;
    };

    m_pathInsertBtn = makeButton(QStringLiteral(":/icons/ui-add.png"), tr("Insert node in selected segment"));
    m_pathRemoveBtn = makeButton(QStringLiteral(":/icons/ui-delete.png"), tr("Remove selected nodes"));
    connect(m_pathInsertBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathInsertNodeClicked);
    connect(m_pathRemoveBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathRemoveNodeClicked);

    lay->addWidget(new ToolBarSeparator(this));
    const struct { const char* icon; const char* tip; int type; } nodeTypes[] = {
        {":/icons/path-node-corner.svg", QT_TR_NOOP("Corner / cusp"), 0},
        {":/icons/path-node-smooth.svg", QT_TR_NOOP("Smooth"), 1},
        {":/icons/path-node-symmetric.svg", QT_TR_NOOP("Symmetric"), 2},
        {":/icons/path-node-auto.svg", QT_TR_NOOP("Auto smooth"), 3},
    };
    for (const auto& def : nodeTypes) {
        auto* button = makeButton(QString::fromLatin1(def.icon), tr(def.tip));
        m_pathNodeTypeButtons.push_back(button);
        connect(button, &QPushButton::clicked, this, [this, type = def.type]() {
            emit pathNodeTypeClicked(type);
        });
    }

    lay->addWidget(new ToolBarSeparator(this));
    m_pathLineBtn = makeButton(QStringLiteral(":/icons/path-segment-line.svg"), tr("Convert segment to line"));
    m_pathCurveBtn = makeButton(QStringLiteral(":/icons/path-segment-curve.svg"), tr("Convert segment to curve"));
    connect(m_pathLineBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathSegmentLineClicked);
    connect(m_pathCurveBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathSegmentCurveClicked);

    lay->addWidget(new ToolBarSeparator(this));
    m_pathToggleClosedBtn = makeButton(QStringLiteral(":/icons/path-open-close.svg"), tr("Open or close path"));
    m_pathSplitBtn = makeButton(QStringLiteral(":/icons/path-split.svg"), tr("Split path at selected node"));
    m_pathJoinBtn = makeButton(QStringLiteral(":/icons/path-join.svg"), tr("Join selected endpoints"));
    m_pathReverseBtn = makeButton(QStringLiteral(":/icons/path-reverse.svg"), tr("Reverse path direction"));
    connect(m_pathToggleClosedBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathToggleClosedClicked);
    connect(m_pathSplitBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathSplitClicked);
    connect(m_pathJoinBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathJoinClicked);
    connect(m_pathReverseBtn, &QPushButton::clicked, this, &ToolOptionsBar::pathReverseClicked);

    setPathContext(false, false, false, false, false, false);
    lay->addStretch();
    return w;
}

void ToolOptionsBar::setPathContext(bool hasEditablePath, bool hasSelectedNodes,
                                    bool hasSelectedSegment, bool canJoin,
                                    bool penActive, bool canClose)
{
    if (m_penFinishBtn) m_penFinishBtn->setEnabled(penActive);
    if (m_penCloseBtn) m_penCloseBtn->setEnabled(canClose);
    if (m_pathInsertBtn) m_pathInsertBtn->setEnabled(hasEditablePath && hasSelectedSegment);
    if (m_pathRemoveBtn) m_pathRemoveBtn->setEnabled(hasEditablePath && hasSelectedNodes);
    for (auto* button : m_pathNodeTypeButtons)
        if (button) button->setEnabled(hasEditablePath && hasSelectedNodes);
    if (m_pathLineBtn) m_pathLineBtn->setEnabled(hasEditablePath && hasSelectedSegment);
    if (m_pathCurveBtn) m_pathCurveBtn->setEnabled(hasEditablePath && hasSelectedSegment);
    if (m_pathToggleClosedBtn) m_pathToggleClosedBtn->setEnabled(hasEditablePath);
    if (m_pathSplitBtn) m_pathSplitBtn->setEnabled(hasEditablePath && hasSelectedNodes);
    if (m_pathJoinBtn) m_pathJoinBtn->setEnabled(hasEditablePath && canJoin);
    if (m_pathReverseBtn) m_pathReverseBtn->setEnabled(hasEditablePath);
}
