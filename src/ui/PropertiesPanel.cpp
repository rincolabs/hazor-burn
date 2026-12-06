#include "PropertiesPanel.hpp"
#include "controller/ImageController.hpp"
#include "ui/AlignBar.hpp"
#include "ui/AppCheckBox.hpp"
#include "ui/AppComboBox.hpp"
#include "ui/ColorBalanceAdjustmentWidget.hpp"
#include "ui/CurvesEditorWidget.hpp"
#include "ui/HueSaturationAdjustmentWidget.hpp"
#include "ui/ToneAdjustmentWidget.hpp"
#include "ui/ScrubbableValueInput.h"
#include "ui/TransformFieldsWidget.hpp"
#include "core/GridTypes.hpp"
#include "core/GuideTypes.hpp"
#include "colorpicker/ColorPickerDialog.hpp"
#include "IconUtils.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QAbstractSpinBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QScrollArea>
#include <QSlider>
#include <QPushButton>
#include <QToolButton>
#include <QComboBox>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QPixmap>

#include <utility>

static QFrame* makeHorizontalDivider(QWidget* parent)
{
    auto* divider = new QFrame(parent);
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setStyleSheet(QStringLiteral("background: %1; border: none;")
                               .arg(ThemeManager::instance()->current()->colorBorder.name()));
    return divider;
}

// ── CollapsibleSection ───────────────────────────────────────────────────────
// Lightweight collapsible section: a clickable header with a disclosure
// arrow that collapses/expands its body. Kept local to the panel — it carries no
// app logic, only layout, and reuses the theme tokens for spacing/colours.
class CollapsibleSection : public QWidget {
public:
    explicit CollapsibleSection(const QString& title, QWidget* parent = nullptr)
        : QWidget(parent)
    {
        auto* t = ThemeManager::instance()->current();
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        m_header = new QToolButton(this);
        m_header->setText(title);
        m_header->setCheckable(true);
        m_header->setChecked(true);
        m_header->setArrowType(Qt::DownArrow);
        m_header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        m_header->setAutoRaise(true);
        m_header->setCursor(Qt::PointingHandCursor);
        m_header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_header->setStyleSheet(QStringLiteral(
            "QToolButton { border: none; padding: %1px %2px; color: %3; "
            "font-weight: bold; text-align: left; background: transparent; }"
            "QToolButton:hover { color: %4; }")
            .arg(t->spaceMD).arg(t->spaceMD)
            .arg(t->colorTextSecondary.name())
            .arg(t->colorTextBright.name()));
        root->addWidget(m_header);

        m_body = new QWidget(this);
        m_bodyLay = new QVBoxLayout(m_body);
        m_bodyLay->setContentsMargins(t->spaceMD, t->spaceSM,
                                     t->spaceMD, t->spaceLG);
        m_bodyLay->setSpacing(t->spaceSM);
        root->addWidget(m_body);
        root->addWidget(makeHorizontalDivider(this));

        connect(m_header, &QToolButton::toggled, this, [this](bool on) {
            m_body->setVisible(on);
            m_header->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
        });
    }

    QVBoxLayout* body() { return m_bodyLay; }

private:
    QToolButton* m_header = nullptr;
    QWidget* m_body = nullptr;
    QVBoxLayout* m_bodyLay = nullptr;
};

// Builds a 28×24 icon button matching the Align bar's affordances.
static QPushButton* makeIconButton(const QString& iconFile, const QString& tooltip,
                                   QWidget* parent)
{
    auto* btn = new QPushButton(parent);
    btn->setIcon(makeIcon(QStringLiteral(":/icons/%1").arg(iconFile)));
    btn->setIconSize(QSize(20, 20));
    btn->setFixedSize(28, 24);
    btn->setToolTip(tooltip);
    return btn;
}

// Builds a checkable icon tool-button whose :checked state reads as "active"
// (accent border + selected surface), used by the Document page's orientation
// buttons and ruler toggle.
static QToolButton* makeToggleButton(const QString& iconName, const QString& tooltip,
                                     QWidget* parent)
{
    auto* t = ThemeManager::instance()->current();
    auto* btn = new QToolButton(parent);
    btn->setIcon(makeIcon(QStringLiteral(":/icons/%1.png").arg(iconName)));
    btn->setIconSize(QSize(24, 24));
    btn->setFixedSize(28, 28);
    btn->setToolTip(tooltip);
    btn->setCheckable(true);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setStyleSheet(QStringLiteral(
        "QToolButton { border: 1px solid transparent; border-radius: 3px; "
        "background: transparent; }"
        "QToolButton:hover { background: %1; }"
        "QToolButton:checked { background: %2; border: 1px solid %3; }")
        .arg(t->colorSurfaceHover.name())
        .arg(t->colorSurfaceSelected.name())
        .arg(t->colorAccent.name()));
    return btn;
}

PropertiesPanel::PropertiesPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("propertiesPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    // Scrollable container: when the dock is shrunk below the active view's
    // minimum height, its controls overflow with a vertical scrollbar instead
    // of being clipped. Frameless; the wrapper itself is painted colorSurface
    // (see applyWrapperSurface) — scoped by objectName so child controls keep
    // their own theme and aren't force-styled.
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName(QStringLiteral("propertiesScroll"));
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    outer->addWidget(m_scroll);

    auto* content = new QWidget(m_scroll);
    content->setObjectName(QStringLiteral("propertiesScrollContent"));
    m_scroll->setWidget(content);

    applyWrapperSurface();
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &PropertiesPanel::applyWrapperSurface);

    auto* t = ThemeManager::instance()->current();
    auto* contentLay = new QVBoxLayout(content);
    // Symmetric gutter on top of each section's own inset, so controls never
    // sit flush against the viewport edge or the vertical scrollbar.
    contentLay->setContentsMargins(t->spaceXS, 0, t->spaceXS, 0);

    // The adjustment editors live alongside the default layer view; only one
    // view is visible at a time (showCurvesEditor / showColorBalanceEditor /
    // showHueSaturationEditor / showLayerProperties).
    m_curvesEditor = new CurvesEditorWidget(content);
    m_curvesEditor->layout()->setSpacing(t->spaceSM);
    m_curvesEditor->setVisible(false);
    contentLay->addWidget(m_curvesEditor);

    m_colorBalanceEditor = new ColorBalanceAdjustmentWidget(content);
    m_colorBalanceEditor->layout()->setSpacing(t->spaceSM);
    m_colorBalanceEditor->setVisible(false);
    contentLay->addWidget(m_colorBalanceEditor);

    m_hueSaturationEditor = new HueSaturationAdjustmentWidget(content);
    m_hueSaturationEditor->layout()->setSpacing(t->spaceSM);
    m_hueSaturationEditor->setVisible(false);
    contentLay->addWidget(m_hueSaturationEditor);

    m_toneEditor = new ToneAdjustmentWidget(content);
    m_toneEditor->layout()->setSpacing(t->spaceSM);
    m_toneEditor->setVisible(false);
    contentLay->addWidget(m_toneEditor);

    // Document/Canvas page — shown when no layer is selected.
    m_documentSection = new QWidget(content);
    m_documentSection->setVisible(false);
    contentLay->addWidget(m_documentSection);
    {
        auto* docLay = new QVBoxLayout(m_documentSection);
        docLay->setContentsMargins(0, 0, 0, 0);
        docLay->setSpacing(0);
        buildDocumentInterface(docLay);
    }

    m_layerSection = new QWidget(content);
    contentLay->addWidget(m_layerSection);

    auto* lay = new QVBoxLayout(m_layerSection);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    buildTransformInterface(lay);

    // ── Layer Mask section ──
    m_maskSection = new CollapsibleSection(tr("Layer Mask"), m_layerSection);
    m_maskSection->setVisible(false);
    auto* maskLay = m_maskSection->body();

    auto* densityRow = new QHBoxLayout();
    auto* densityTitle = new QLabel(tr("Density:"), m_maskSection);
    m_densitySlider = new QSlider(Qt::Horizontal, m_maskSection);
    m_densitySlider->setRange(0, 100);
    m_densitySlider->setValue(100);
    m_densityLabel = new QLabel("100%", m_maskSection);
    densityRow->addWidget(densityTitle);
    densityRow->addWidget(m_densitySlider, 1);
    densityRow->addWidget(m_densityLabel);
    maskLay->addLayout(densityRow);

    auto* featherRow = new QHBoxLayout();
    auto* featherTitle = new QLabel(tr("Feather:"), m_maskSection);
    m_featherSlider = new QSlider(Qt::Horizontal, m_maskSection);
    m_featherSlider->setRange(0, 250);
    m_featherSlider->setValue(0);
    m_featherLabel = new QLabel("0px", m_maskSection);
    featherRow->addWidget(featherTitle);
    featherRow->addWidget(m_featherSlider, 1);
    featherRow->addWidget(m_featherLabel);
    maskLay->addLayout(featherRow);

    m_invertButton = new QPushButton(tr("Invert Mask"), m_maskSection);
    maskLay->addWidget(m_invertButton);

    m_overlayCheck = new AppCheckBox(m_maskSection);
    m_overlayCheck->setText(tr("Show Overlay"));
    maskLay->addWidget(m_overlayCheck);

    m_overlayOpacityTitle = new QLabel(tr("Overlay Opacity"), m_maskSection);
    maskLay->addWidget(m_overlayOpacityTitle);
    m_overlayOpacity = new ScrubbableValueInput(QString(), 0.0, 100.0, 50.0,
                                                QStringLiteral("%"), 1.0, m_maskSection);
    maskLay->addWidget(m_overlayOpacity);

    lay->addWidget(m_maskSection);
    lay->addStretch();

    // Mask connections
    connect(m_invertButton, &QPushButton::clicked, this, [this]() {
        emit maskInvertRequested();
    });
    connect(m_overlayCheck, &QCheckBox::toggled, this, [this](bool checked) {
        emit maskOverlayToggled(checked);
    });
    connect(m_overlayOpacity, &ScrubbableValueInput::valueChanged, this, [this](double val) {
        emit maskOverlayOpacityChanged(static_cast<float>(val) / 100.0f);
    });
    connect(m_densitySlider, &QSlider::valueChanged, this, [this](int val) {
        m_densityLabel->setText(QString("%1%").arg(val));
        emit maskDensityChanged(static_cast<float>(val) / 100.0f);
    });
    connect(m_featherSlider, &QSlider::sliderPressed, this, [this]() {
        emit maskFeatherBegin();
    });
    connect(m_featherSlider, &QSlider::valueChanged, this, [this](int val) {
        m_featherLabel->setText(QString("%1px").arg(val));
        emit maskFeatherPreview(static_cast<float>(val));
    });
    connect(m_featherSlider, &QSlider::sliderReleased, this, [this]() {
        emit maskFeatherCommit(static_cast<float>(m_featherSlider->value()));
    });
}

void PropertiesPanel::buildTransformInterface(QVBoxLayout* parentLayout)
{
    auto* t = ThemeManager::instance()->current();

    // ── Header: layer-type icon + name ──
    m_headerRow = new QWidget(m_layerSection);
    auto* headerLay = new QHBoxLayout(m_headerRow);
    headerLay->setContentsMargins(t->spaceMD, t->spaceSM, t->spaceMD, t->spaceSM);
    headerLay->setSpacing(t->spaceSM);
    m_headerIcon = new QLabel(m_headerRow);
    m_headerIcon->setFixedSize(18, 18);
    m_headerIcon->setScaledContents(true);
    m_headerLabel = new QLabel(tr("Layer"), m_headerRow);
    m_headerLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; font-weight: bold; }")
                                     .arg(t->colorTextBright.name()));
    headerLay->addWidget(m_headerIcon);
    headerLay->addWidget(m_headerLabel, 1);
    parentLayout->addWidget(m_headerRow);
    parentLayout->addWidget(makeHorizontalDivider(m_layerSection));

    // ── Transform section ──
    m_transformSection = new CollapsibleSection(tr("Transform"), m_layerSection);
    {
        m_transformFields = new TransformFieldsWidget(
            TransformFieldsMode::PropertiesPanel, m_transformSection);
        m_transformSection->body()->addWidget(m_transformFields, 0, Qt::AlignLeft);

        m_flipHButton = makeIconButton(QStringLiteral("flip-horizontal.png"),
                                       tr("Flip horizontal"), m_transformFields);
        m_flipVButton = makeIconButton(QStringLiteral("flip-vertical.png"),
                                       tr("Flip vertical"), m_transformFields);
        m_transformFields->setRotationActions(m_flipHButton, m_flipVButton);

        // ── Reference point ──
        // Nine small squares in a 3x3 grid, drawn rather than iconified: the
        // control IS a picture of the bounding box, so nine separate icons
        // would say less than the grid itself does.
        auto* anchorRow = new QWidget(m_transformSection);
        auto* anchorLay = new QHBoxLayout(anchorRow);
        anchorLay->setContentsMargins(t->spaceMD, 0, t->spaceMD, t->spaceSM);
        anchorLay->setSpacing(t->spaceSM);

        auto* anchorLabel = new QLabel(tr("Reference point"), anchorRow);
        anchorLabel->setStyleSheet(
            QStringLiteral("QLabel { color: %1; }").arg(t->colorTextSecondary.name()));
        anchorLay->addWidget(anchorLabel);
        anchorLay->addStretch();

        m_anchorGrid = new QWidget(anchorRow);
        auto* grid = new QGridLayout(m_anchorGrid);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setSpacing(2);
        static const char* kAnchorTips[9] = {
            QT_TR_NOOP("Top left"),    QT_TR_NOOP("Top center"),    QT_TR_NOOP("Top right"),
            QT_TR_NOOP("Middle left"), QT_TR_NOOP("Center"),        QT_TR_NOOP("Middle right"),
            QT_TR_NOOP("Bottom left"), QT_TR_NOOP("Bottom center"), QT_TR_NOOP("Bottom right"),
        };
        for (int i = 0; i < 9; ++i) {
            auto* button = new QToolButton(m_anchorGrid);
            button->setCheckable(true);
            button->setFixedSize(13, 13);
            button->setToolTip(tr(kAnchorTips[i]));
            button->setFocusPolicy(Qt::NoFocus);
            grid->addWidget(button, i / 3, i % 3);
            m_anchorButtons[i] = button;
            connect(button, &QToolButton::clicked, this, [this, i]() {
                m_transformAnchor = static_cast<TransformAnchor>(i);
                refreshAnchorButtons();
                emit transformAnchorChanged(i);
            });
        }
        anchorLay->addWidget(m_anchorGrid);
        m_transformSection->body()->addWidget(anchorRow);
        refreshAnchorButtons();
    }
    parentLayout->addWidget(m_transformSection);

    connect(m_transformFields, &TransformFieldsWidget::fieldEdited,
            this, &PropertiesPanel::transformFieldEdited);
    connect(m_flipHButton, &QPushButton::clicked, this, [this]() {
        emit flipHorizontalRequested();
    });
    connect(m_flipVButton, &QPushButton::clicked, this, [this]() {
        emit flipVerticalRequested();
    });

    // ── Align and Distribute section ──
    m_alignSection = new CollapsibleSection(tr("Align and Distribute"), m_layerSection);
    {
        m_alignBar = new AlignBar(tr("Align"), m_alignSection);
        m_alignSection->body()->addWidget(m_alignBar);

        connect(m_alignBar, &AlignBar::alignLeftClicked, this, [this]() {
            emit alignRequested(0);
        });
        connect(m_alignBar, &AlignBar::alignCenterHClicked, this, [this]() {
            emit alignRequested(1);
        });
        connect(m_alignBar, &AlignBar::alignRightClicked, this, [this]() {
            emit alignRequested(2);
        });
        connect(m_alignBar, &AlignBar::alignTopClicked, this, [this]() {
            emit alignRequested(3);
        });
        connect(m_alignBar, &AlignBar::alignMiddleVClicked, this, [this]() {
            emit alignRequested(4);
        });
        connect(m_alignBar, &AlignBar::alignBottomClicked, this, [this]() {
            emit alignRequested(5);
        });
        connect(m_alignBar, &AlignBar::alignCenterClicked, this, [this]() {
            emit alignRequested(1);
            emit alignRequested(4);
        });
        connect(m_alignBar, &AlignBar::alignTargetChanged,
                this, &PropertiesPanel::alignTargetChanged);
        connect(m_alignBar, &AlignBar::resetTransformClicked,
                this, &PropertiesPanel::resetTransformRequested);

        // ── Distribute ──
        // The section was already called "Align and Distribute" but only ever
        // aligned. Centers equalises centre-to-centre distance; Spacing
        // equalises the empty gap between edges, which is the one that looks
        // right when the objects differ in size. Needs three objects: the
        // outer two hold the extent, so with two there is nothing to space.
        auto* distRow = new QWidget(m_alignSection);
        auto* distLay = new QHBoxLayout(distRow);
        distLay->setContentsMargins(t->spaceMD, 0, t->spaceMD, t->spaceSM);
        distLay->setSpacing(t->spaceSM);
        static const struct { const char* icon; const char* tip; } kDistribute[4] = {
            {"distribute-h-centers.svg", QT_TR_NOOP("Distribute horizontal centers")},
            {"distribute-v-centers.svg", QT_TR_NOOP("Distribute vertical centers")},
            {"distribute-h-gaps.svg",    QT_TR_NOOP("Distribute horizontal spacing")},
            {"distribute-v-gaps.svg",    QT_TR_NOOP("Distribute vertical spacing")},
        };
        for (int i = 0; i < 4; ++i) {
            auto* button = makeIconButton(QString::fromLatin1(kDistribute[i].icon),
                                          tr(kDistribute[i].tip), distRow);
            button->setIconSize(QSize(24, 24));
            button->setFixedSize(32, 28);
            m_distributeButtons[i] = button;
            distLay->addWidget(button);
            connect(button, &QPushButton::clicked, this, [this, i]() {
                emit distributeRequested(i);
            });
        }
        distLay->addStretch();
        m_alignSection->body()->addWidget(distRow);
    }
    parentLayout->addWidget(m_alignSection);

    // ── Quick Actions section (Pixel only) ──
    m_quickSection = new CollapsibleSection(tr("Quick Actions"), m_layerSection);
    {
        m_removeBgButton = new QPushButton(tr("Remove Background"), m_quickSection);
        m_selectSubjectButton = new QPushButton(tr("Select Subject"), m_quickSection);
        m_quickSection->body()->addWidget(m_removeBgButton);
        m_quickSection->body()->addWidget(m_selectSubjectButton);
    }
    parentLayout->addWidget(m_quickSection);

    connect(m_removeBgButton, &QPushButton::clicked, this, [this]() {
        emit removeBackgroundRequested();
    });
    connect(m_selectSubjectButton, &QPushButton::clicked, this, [this]() {
        emit selectSubjectRequested();
    });

    // Hidden until a supported layer is selected.
    m_headerRow->setVisible(false);
    m_transformSection->setVisible(false);
    m_alignSection->setVisible(false);
    m_quickSection->setVisible(false);
}

void PropertiesPanel::buildDocumentInterface(QVBoxLayout* parentLayout)
{
    auto* t = ThemeManager::instance()->current();

    auto secondaryLabel = [&](const QString& text, QWidget* parent) {
        auto* l = new QLabel(text, parent);
        l->setStyleSheet(QStringLiteral("QLabel { color: %1; }")
                             .arg(t->colorTextSecondary.name()));
        return l;
    };

    // ── Header: document icon + "Document" ──
    auto* header = new QWidget(m_documentSection);
    auto* headerLay = new QHBoxLayout(header);
    headerLay->setContentsMargins(t->spaceMD, t->spaceSM, t->spaceMD, t->spaceSM);
    headerLay->setSpacing(t->spaceSM);
    auto* docIcon = new QLabel(header);
    docIcon->setFixedSize(18, 18);
    docIcon->setScaledContents(true);
    docIcon->setPixmap(QPixmap(QStringLiteral(":/icons/prop-document.png")));
    auto* docLabel = new QLabel(tr("Document"), header);
    docLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; font-weight: bold; }")
                                .arg(t->colorTextBright.name()));
    headerLay->addWidget(docIcon);
    headerLay->addWidget(docLabel, 1);
    parentLayout->addWidget(header);
    parentLayout->addWidget(makeHorizontalDivider(m_documentSection));

    // ── Canvas section ──
    auto* canvasSection = new CollapsibleSection(tr("Canvas"), m_documentSection);
    {
        auto makeField = [&](const QString& label, double mn, double mx, int decimals,
                             const QString& suffix) {
            auto* l = secondaryLabel(label + QStringLiteral(":"), canvasSection);
            auto* input = new QDoubleSpinBox(canvasSection);
            input->setRange(mn, mx);
            input->setDecimals(decimals);
            input->setSingleStep(1.0);
            input->setSuffix(suffix);
            input->setButtonSymbols(QAbstractSpinBox::NoButtons);
            input->setKeyboardTracking(false);
            input->setAlignment(Qt::AlignRight);
            input->setFixedHeight(24);
            return std::pair<QLabel*, QDoubleSpinBox*>(l, input);
        };

        auto [wLabel, wInput] = makeField(tr("W"), 0.01, 100000.0, 2, tr(" mm"));
        auto [hLabel, hInput] = makeField(tr("H"), 0.01, 100000.0, 2, tr(" mm"));
        auto [xLabel, xInput] = makeField(tr("X"), -100000.0, 100000.0, 2, tr(" mm"));
        auto [yLabel, yInput] = makeField(tr("Y"), -100000.0, 100000.0, 2, tr(" mm"));
        m_canvasWInput = wInput;
        m_canvasHInput = hInput;
        m_canvasXInput = xInput;
        m_canvasYInput = yInput;
        // Keep the same sizing policy as the layer Transform fields so both
        // W/H/X/Y grids respond identically when the dock width changes.
        for (auto* input : { m_canvasWInput, m_canvasHInput, m_canvasXInput, m_canvasYInput }) {
            input->setMaximumWidth(100);
            input->setMinimumWidth(52);
        }

        m_canvasLinkButton = makeIconButton(QStringLiteral("constrain-proportions.svg"),
                                            tr("Link width and height (constrain proportions)"),
                                            canvasSection);
        m_canvasLinkButton->setIconSize(QSize(18, 18));
        m_canvasLinkButton->setCheckable(true);

        auto* canvasGridWrap = new QWidget(canvasSection);
        canvasGridWrap->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        auto* grid = new QGridLayout(canvasGridWrap);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(t->spaceSM);
        grid->setVerticalSpacing(t->spaceSM);
        grid->addWidget(m_canvasLinkButton, 0, 0, 2, 1);
        grid->addWidget(wLabel, 0, 1);
        grid->addWidget(m_canvasWInput, 0, 2, Qt::AlignLeft);
        grid->addWidget(xLabel, 0, 3);
        grid->addWidget(m_canvasXInput, 0, 4, Qt::AlignLeft);
        grid->addWidget(hLabel, 1, 1);
        grid->addWidget(m_canvasHInput, 1, 2, Qt::AlignLeft);
        grid->addWidget(yLabel, 1, 3);
        grid->addWidget(m_canvasYInput, 1, 4, Qt::AlignLeft);
        canvasSection->body()->addWidget(canvasGridWrap, 0, Qt::AlignLeft);

        auto* backgroundRow = new QGridLayout();
        backgroundRow->setHorizontalSpacing(t->spaceSM);
        backgroundRow->setColumnStretch(1, 1);
        m_canvasBackgroundColorButton = new QPushButton(canvasSection);
        m_canvasBackgroundColorButton->setFixedSize(46, 22);
        backgroundRow->addWidget(secondaryLabel(tr("Background"), canvasSection), 0, 0);
        backgroundRow->addWidget(m_canvasBackgroundColorButton, 0, 1, Qt::AlignLeft);
        canvasSection->body()->addLayout(backgroundRow);

        // Canvas dimensions and origin are informative only here.
        m_canvasWInput->setEnabled(false);
        m_canvasHInput->setEnabled(false);
        m_canvasXInput->setEnabled(false);
        m_canvasYInput->setEnabled(false);
        m_canvasLinkButton->setEnabled(false);

    }
    parentLayout->addWidget(canvasSection);

    connect(m_canvasWInput, &QDoubleSpinBox::editingFinished, this, [this]() {
        emit canvasSizeEdited(FieldWidth, m_canvasWInput->value());
    });
    connect(m_canvasHInput, &QDoubleSpinBox::editingFinished, this, [this]() {
        emit canvasSizeEdited(FieldHeight, m_canvasHInput->value());
    });
    connect(m_canvasBackgroundColorButton, &QPushButton::clicked, this, [this]() {
        const QColor before = m_canvasBackgroundColor;
        const QColor pickerInitial = before.isValid() && before.alpha() > 0
            ? before : QColor(Qt::white);
        auto* dlg = new ColorPickerDialog(pickerInitial, ColorPickerMode::Background, this);
        connect(dlg, &ColorPickerDialog::colorPreviewChanged, this, [this](const QColor& c) {
            m_canvasBackgroundColor = c;
            refreshCanvasBackgroundColorButton(c);
            emit canvasBackgroundColorPreviewed(c);
        });
        connect(dlg, &ColorPickerDialog::colorAccepted, this,
                [this, before](const QColor& c) {
            m_canvasBackgroundColor = c;
            refreshCanvasBackgroundColorButton(c);
            emit canvasBackgroundColorChanged(before, c);
        });
        // Invalid/transparent document backdrops use white as the picker's
        // visible starting point. Cancel must still restore that exact state.
        connect(dlg, &QDialog::rejected, this, [this, before]() {
            m_canvasBackgroundColor = before;
            refreshCanvasBackgroundColorButton(before);
            emit canvasBackgroundColorPreviewed(before);
        });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showModeless();
    });

    // ── Rulers & Grids section ──
    auto* rulersSection = new CollapsibleSection(tr("Rulers && Grids"), m_documentSection);
    {
        auto* row = new QHBoxLayout();
        row->setSpacing(t->spaceXS);
        m_rulersToggle = makeToggleButton(QStringLiteral("ui-rulers"),
                                          tr("Show rulers"), rulersSection);
        row->addWidget(m_rulersToggle);
        row->addStretch();
        rulersSection->body()->addLayout(row);

        auto* unitRow = new QGridLayout();
        unitRow->setHorizontalSpacing(t->spaceSM);
        unitRow->setColumnStretch(1, 1);
        m_unitCombo = new AppComboBox(rulersSection);
        m_unitCombo->setMinimumWidth(64);
        // Order matches the RulerUnit enum (Pixels, Percent, Inches, Centimeters,
        // Millimeters) so the combo index maps directly onto the enum value.
        m_unitCombo->addItem(tr("Pixels"));
        m_unitCombo->addItem(tr("Percent"));
        m_unitCombo->addItem(tr("Inches"));
        m_unitCombo->addItem(tr("Centimeters"));
        m_unitCombo->addItem(tr("Millimeters"));
        unitRow->addWidget(secondaryLabel(tr("Units"), rulersSection), 0, 0);
        unitRow->addWidget(m_unitCombo, 0, 1);
        rulersSection->body()->addLayout(unitRow);
    }
    parentLayout->addWidget(rulersSection);

    // ── Grid section ──
    // A fixed reference grid over the canvas, independent of guides/rulers —
    // meant to read as a machine bed (laser cutting surface), not an alignment aid.
    auto* gridSection = new CollapsibleSection(tr("Grid"), m_documentSection);
    {
        auto* row = new QHBoxLayout();
        row->setSpacing(t->spaceXS);
        m_gridToggle = makeToggleButton(QStringLiteral("prop-grid"),
                                        tr("Show grid"), gridSection);
        row->addWidget(m_gridToggle);
        row->addStretch();
        gridSection->body()->addLayout(row);

        auto* fieldsRow = new QGridLayout();
        fieldsRow->setHorizontalSpacing(t->spaceSM);
        fieldsRow->setColumnStretch(1, 1);

        m_gridSpacingInput = new QDoubleSpinBox(gridSection);
        m_gridSpacingInput->setRange(GridSettings::kMinSpacingMm, GridSettings::kMaxSpacingMm);
        m_gridSpacingInput->setDecimals(2);
        m_gridSpacingInput->setSingleStep(1.0);
        m_gridSpacingInput->setSuffix(tr(" mm"));
        m_gridSpacingInput->setToolTip(tr("Uniform grid spacing. Set X and Y separately in "
                                          "Settings ▸ Interface ▸ Grid."));
        m_gridSpacingInput->setButtonSymbols(QAbstractSpinBox::NoButtons);
        m_gridSpacingInput->setKeyboardTracking(false);
        m_gridSpacingInput->setAlignment(Qt::AlignRight);
        m_gridSpacingInput->setFixedHeight(24);
        m_gridSpacingInput->setMaximumWidth(100);
        fieldsRow->addWidget(secondaryLabel(tr("Size"), gridSection), 0, 0);
        fieldsRow->addWidget(m_gridSpacingInput, 0, 1, Qt::AlignLeft);

        m_gridColorButton = new QPushButton(gridSection);
        m_gridColorButton->setFixedSize(46, 22);
        fieldsRow->addWidget(secondaryLabel(tr("Color"), gridSection), 1, 0);
        fieldsRow->addWidget(m_gridColorButton, 1, 1, Qt::AlignLeft);

        gridSection->body()->addLayout(fieldsRow);
    }
    parentLayout->addWidget(gridSection);
    parentLayout->addStretch();

    connect(m_rulersToggle, &QToolButton::toggled, this, [this](bool on) {
        emit rulersToggled(on);
    });
    connect(m_unitCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
        emit rulerUnitChanged(idx);
    });

    connect(m_gridToggle, &QToolButton::toggled, this, [this](bool on) {
        emit gridToggled(on);
    });
    connect(m_gridSpacingInput, &QDoubleSpinBox::editingFinished, this, [this]() {
        emit gridSpacingChanged(m_gridSpacingInput->value());
    });
    connect(m_gridColorButton, &QPushButton::clicked, this, [this]() {
        auto* dlg = new ColorPickerDialog(m_gridColor, ColorPickerMode::Foreground, this);
        // Live-update the overlay as the user drags inside the still-open
        // picker, same as the Layer Styles colour rows.
        connect(dlg, &ColorPickerDialog::colorPreviewChanged, this, [this](const QColor& c) {
            m_gridColor = c;
            refreshGridColorButton(c);
            emit gridColorChanged(c);
        });
        connect(dlg, &ColorPickerDialog::colorAccepted, this, [this](const QColor& c) {
            m_gridColor = c;
            refreshGridColorButton(c);
            emit gridColorChanged(c);
        });
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showModeless();
    });
}

void PropertiesPanel::applyWrapperSurface()
{
    if (!m_scroll)
        return;
    const QString surface = ThemeManager::instance()->current()->colorSurface.name();
    // Object-name selectors match only the scroll wrapper and its content
    // backdrop — never the editor children or their themed controls — so the
    // surface colour is applied to the wrapper alone and nothing is force-styled.
    m_scroll->setStyleSheet(QStringLiteral(
        "QScrollArea#propertiesScroll { background: %1; border: none; }"
        "QWidget#propertiesScrollContent { background: %1; }").arg(surface));
}

void PropertiesPanel::setController(ImageController* ctrl)
{
    m_controller = ctrl;
    if (m_curvesEditor)
        m_curvesEditor->setController(ctrl);
    if (m_colorBalanceEditor)
        m_colorBalanceEditor->setController(ctrl);
    if (m_hueSaturationEditor)
        m_hueSaturationEditor->setController(ctrl);
    if (m_toneEditor)
        m_toneEditor->setController(ctrl);
}

void PropertiesPanel::showCurvesEditor(int flatIndex)
{
    m_documentSection->setVisible(false);
    m_layerSection->setVisible(false);
    m_colorBalanceEditor->setVisible(false);
    m_hueSaturationEditor->setVisible(false);
    m_toneEditor->setVisible(false);
    m_curvesEditor->setVisible(true);
    m_curvesEditor->showNode(flatIndex);
}

void PropertiesPanel::showColorBalanceEditor(int flatIndex)
{
    m_documentSection->setVisible(false);
    m_layerSection->setVisible(false);
    m_curvesEditor->setVisible(false);
    m_hueSaturationEditor->setVisible(false);
    m_toneEditor->setVisible(false);
    m_colorBalanceEditor->setVisible(true);
    m_colorBalanceEditor->showNode(flatIndex);
}

void PropertiesPanel::showHueSaturationEditor(int flatIndex)
{
    m_documentSection->setVisible(false);
    m_layerSection->setVisible(false);
    m_curvesEditor->setVisible(false);
    m_colorBalanceEditor->setVisible(false);
    m_toneEditor->setVisible(false);
    m_hueSaturationEditor->setVisible(true);
    m_hueSaturationEditor->showNode(flatIndex);
}

void PropertiesPanel::showToneEditor(int flatIndex)
{
    m_documentSection->setVisible(false);
    m_layerSection->setVisible(false);
    m_curvesEditor->setVisible(false);
    m_colorBalanceEditor->setVisible(false);
    m_hueSaturationEditor->setVisible(false);
    m_toneEditor->setVisible(true);
    m_toneEditor->showNode(flatIndex);
}

void PropertiesPanel::setSmartObjectInfo(const SmartObjectInfo& info)
{
    if (!m_smartObjectSection)
        return;
    m_smartObjectSection->setVisible(info.valid);
    if (!info.valid)
        return;

    m_smartObjectNameLabel->setText(info.documentName);
    QString storage = info.linked ? tr("Linked") : tr("Embedded");
    if (info.linkBroken)
        storage += tr(" — file not found");
    m_smartObjectModeLabel->setText(storage);

    // The file row is meaningless for embedded content, which has no file of
    // its own — it lives in the project.
    m_smartObjectPathLabel->setText(info.linked ? info.path : tr("—"));
    m_smartObjectSizeLabel->setText(
        tr("%1 × %2 px at %3 DPI")
            .arg(info.sourceSize.width())
            .arg(info.sourceSize.height())
            .arg(info.sourceDpi, 0, 'f', 0));
    m_smartObjectInstancesLabel->setText(QString::number(info.instanceCount));

    // Update/Relink are Linked-only: embedded content is never out of date and
    // has nothing to re-point at.
    m_smartObjectUpdateButton->setEnabled(info.linked);
    m_smartObjectRelinkButton->setEnabled(info.linked);
}

void PropertiesPanel::showLayerProperties()
{
    if (m_curvesEditor->isVisible())
        m_curvesEditor->setVisible(false);
    if (m_colorBalanceEditor->isVisible())
        m_colorBalanceEditor->setVisible(false);
    if (m_hueSaturationEditor->isVisible())
        m_hueSaturationEditor->setVisible(false);
    if (m_toneEditor->isVisible())
        m_toneEditor->setVisible(false);
    if (m_documentSection->isVisible())
        m_documentSection->setVisible(false);
    m_layerSection->setVisible(true);
}

void PropertiesPanel::showDocumentProperties()
{
    if (m_curvesEditor->isVisible())
        m_curvesEditor->setVisible(false);
    if (m_colorBalanceEditor->isVisible())
        m_colorBalanceEditor->setVisible(false);
    if (m_hueSaturationEditor->isVisible())
        m_hueSaturationEditor->setVisible(false);
    if (m_toneEditor->isVisible())
        m_toneEditor->setVisible(false);
    if (m_layerSection->isVisible())
        m_layerSection->setVisible(false);
    m_documentSection->setVisible(true);
}

bool PropertiesPanel::proportionsLocked() const
{
    return m_transformFields && m_transformFields->proportionsLocked();
}

bool PropertiesPanel::canvasProportionsLocked() const
{
    return m_canvasLinkButton && m_canvasLinkButton->isChecked();
}

void PropertiesPanel::setDocumentInfo(double widthMm, double heightMm)
{
    m_canvasWInput->setValue(widthMm);
    m_canvasHInput->setValue(heightMm);
    m_canvasXInput->setValue(0.0);
    m_canvasYInput->setValue(0.0);
}

void PropertiesPanel::setRulerGuideState(bool rulersVisible, int unit)
{
    if (m_rulersToggle) {
        QSignalBlocker b(m_rulersToggle);
        m_rulersToggle->setChecked(rulersVisible);
    }
    if (m_unitCombo && unit >= 0 && unit < m_unitCombo->count()) {
        QSignalBlocker b(m_unitCombo);
        m_unitCombo->setCurrentIndex(unit);
    }
}

void PropertiesPanel::setCanvasBackgroundColor(const QColor& color)
{
    m_canvasBackgroundColor = color;
    refreshCanvasBackgroundColorButton(color);
}

void PropertiesPanel::setGridState(bool visible, double spacingMm, const QColor& color)
{
    if (m_gridToggle) {
        QSignalBlocker b(m_gridToggle);
        m_gridToggle->setChecked(visible);
    }
    if (m_gridSpacingInput) {
        QSignalBlocker b(m_gridSpacingInput);
        m_gridSpacingInput->setValue(spacingMm);
    }
    m_gridColor = color;
    refreshGridColorButton(color);
}

void PropertiesPanel::refreshCanvasBackgroundColorButton(const QColor& color)
{
    if (!m_canvasBackgroundColorButton)
        return;
    auto* t = ThemeManager::instance()->current();
    const QColor displayColor = color.isValid() ? color : QColor(Qt::transparent);
    m_canvasBackgroundColorButton->setStyleSheet(QStringLiteral(
        "QPushButton { background:%1; border:1px solid %2; }")
        .arg(displayColor.name(QColor::HexArgb), t->colorBorder.name()));
}

void PropertiesPanel::refreshGridColorButton(const QColor& color)
{
    if (!m_gridColorButton)
        return;
    auto* t = ThemeManager::instance()->current();
    m_gridColorButton->setStyleSheet(QStringLiteral(
        "QPushButton { background:%1; border:1px solid %2; }")
        .arg(color.name(QColor::HexRgb), t->colorBorder.name()));
}

void PropertiesPanel::setLayerTransformInfo(LayerKind kind,
                                            double widthMm, double heightMm,
                                            double posX, double posY,
                                            double rotationDeg,
                                            bool canTransform)
{
    const bool supported = (kind != LayerKind::None);
    m_headerRow->setVisible(supported);
    m_transformSection->setVisible(supported);
    m_alignSection->setVisible(supported);
    // Quick Actions only make sense for a Pixel layer (AI subject/background).
    m_quickSection->setVisible(kind == LayerKind::Pixel);

    if (!supported)
        return;

    // Header icon + label per type.
    QString iconName, typeName;
    switch (kind) {
    case LayerKind::Text:  iconName = QStringLiteral("text");  typeName = tr("Text Layer");  break;
    case LayerKind::Shape: iconName = QStringLiteral("shape"); typeName = tr("Shape Layer"); break;
    case LayerKind::Group:
        iconName = QStringLiteral("layer-group-folder-close");
        typeName = tr("Group");
        break;
    case LayerKind::Layer:
        // Shares the Group page: a Layer container is measured on the same
        // aggregate child box. What differs is that its fields arrive disabled
        // — LayerTreeNode::canTransform() is false for it — which is the whole
        // "transformable in the model, not offered in the UI" decision.
        iconName = QStringLiteral("layer-group-folder-open");
        typeName = tr("Layer");
        break;
    case LayerKind::Multiple:
        iconName = QStringLiteral("layer-group-folder-open");
        typeName = tr("Multiple Objects");
        break;
    case LayerKind::Pixel:
    default:               iconName = QStringLiteral("prop-pixel-layer"); typeName = tr("Pixel Layer"); break;
    }
    m_headerIcon->setPixmap(QPixmap(QStringLiteral(":/icons/%1.png").arg(iconName)));
    m_headerLabel->setText(typeName);

    // Sync values without re-triggering edits (setValue does not emit signals).
    m_transformFields->setTransformValues(widthMm, heightMm, posX, posY, rotationDeg);

    // A hard position lock disables editing/aligning but still shows the values.
    m_transformFields->setFieldsEnabled(canTransform);
    m_flipHButton->setEnabled(canTransform);
    m_flipVButton->setEnabled(canTransform);
    if (m_anchorGrid)
        m_anchorGrid->setEnabled(canTransform);
    if (m_alignBar)
        m_alignBar->updateButtons(canTransform);
    // Distribute needs at least three objects, which only a multi-selection
    // can offer; MainWindow re-asserts the exact count via
    // setDistributeEnabled().
    for (auto* button : m_distributeButtons) {
        if (button) button->setEnabled(canTransform && kind == LayerKind::Multiple);
    }
}

void PropertiesPanel::setDistributeEnabled(bool enabled)
{
    for (auto* button : m_distributeButtons) {
        if (button) button->setEnabled(enabled);
    }
}

void PropertiesPanel::setAlignTarget(int target)
{
    if (m_alignBar) m_alignBar->setAlignTarget(target);
}

void PropertiesPanel::refreshAnchorButtons()
{
    auto* t = ThemeManager::instance()->current();
    const int active = static_cast<int>(m_transformAnchor);
    for (int i = 0; i < 9; ++i) {
        auto* button = m_anchorButtons[i];
        if (!button) continue;
        QSignalBlocker block(button);
        button->setChecked(i == active);
        button->setStyleSheet(QStringLiteral(
            "QToolButton { border: 1px solid %1; background: %2; border-radius: 1px; }"
            "QToolButton:hover { border-color: %3; }")
            .arg(t->colorBorder.name(),
                 (i == active ? t->colorAccent.name() : t->colorSurface.name()),
                 t->colorAccent.name()));
    }
}

void PropertiesPanel::setMaskInfo(bool hasMask, float density, float feather)
{
    if (m_maskSection)
        m_maskSection->setVisible(hasMask);

    if (hasMask) {
        m_densitySlider->blockSignals(true);
        m_densitySlider->setValue(static_cast<int>(density * 100.0f));
        m_densitySlider->blockSignals(false);
        m_densityLabel->setText(QString("%1%").arg(static_cast<int>(density * 100.0f)));

        m_featherSlider->blockSignals(true);
        m_featherSlider->setValue(static_cast<int>(feather));
        m_featherSlider->blockSignals(false);
        m_featherLabel->setText(QString("%1px").arg(static_cast<int>(feather)));
    }
}

void PropertiesPanel::setMaskOverlayState(bool visible, float opacity)
{
    m_overlayCheck->blockSignals(true);
    m_overlayCheck->setChecked(visible);
    m_overlayCheck->blockSignals(false);

    m_overlayOpacity->blockSignals(true);
    m_overlayOpacity->setValue(static_cast<double>(opacity) * 100.0);
    m_overlayOpacity->blockSignals(false);
    // Opacity stays editable even when the overlay is off (per spec).
}

void PropertiesPanel::clear()
{
    // Empty state (no document at all): hide the Document page and fall back to
    // an empty layer view.
    showLayerProperties();
    setLayerTransformInfo(LayerKind::None, 0, 0, 0, 0, 0, false);
    setMaskInfo(false, 1.0f, 0.0f);
    setSmartObjectInfo(SmartObjectInfo{});
}
