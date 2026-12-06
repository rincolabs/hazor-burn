#include "QuickOperationsPanel.hpp"

#include "core/Document.hpp"
#include "core/LayerTreeNode.hpp"
#include "core/ObjectOperationIndex.hpp"
#include "operations/OperationLabels.hpp"
#include "operations/OperationStore.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"
#include "ui/IconUtils.hpp"
#include "ui/OperationColorCheckBox.hpp"
#include "ui/OperationRouteIcon.hpp"

#include <QAction>
#include <QFrame>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QMenu>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QString layerGlyph(const LayerTreeNode* node)
{
    if (!node)
        return QString();
    if (node->layer && node->layer->isTextLayer())
        return QStringLiteral("T");
    switch (node->type) {
        case LayerTreeNode::Type::Group:      return QStringLiteral("G");
        case LayerTreeNode::Type::Adjustment: return QStringLiteral("A");
        case LayerTreeNode::Type::Effect:     return QStringLiteral("fx");
        case LayerTreeNode::Type::Layer:      return QStringLiteral("L");
    }
    return QStringLiteral("L");
}

} // namespace

QuickOperationsPanel::QuickOperationsPanel(Document* document, QWidget* parent)
    : QWidget(parent)
    , m_document(document)
{
    setObjectName(QStringLiteral("quickOperationsPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedWidth(90);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);

    setupUi();
    connect(ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &QuickOperationsPanel::applyTheme);
    applyTheme();
    refresh();
}

void QuickOperationsPanel::setupUi()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("quickOperationsHeader"));
    header->setFixedHeight(36);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->addStretch();
    auto* routeIcon = new OperationRouteIcon(header);
    routeIcon->setToolTip(tr("Quick Operations"));
    routeIcon->setAccessibleName(tr("Quick Operations"));
    headerLayout->addWidget(routeIcon);
    headerLayout->addStretch();
    root->addWidget(header);

    auto* badgeHost = new QWidget(this);
    badgeHost->setFixedHeight(40);
    auto* badgeHostLayout = new QHBoxLayout(badgeHost);
    badgeHostLayout->setContentsMargins(0, 8, 0, 4);
    badgeHostLayout->addStretch();

    m_layerBadge = new QWidget(badgeHost);
    m_layerBadge->setObjectName(QStringLiteral("quickOperationsLayerBadge"));
    m_layerBadge->setFixedSize(34, 28);

    m_layerGlyph = new QLabel(m_layerBadge);
    m_layerGlyph->setObjectName(QStringLiteral("quickOperationsLayerGlyph"));
    m_layerGlyph->setAlignment(Qt::AlignCenter);
    m_layerGlyph->setGeometry(0, 0, 22, 22);

    m_assignmentCount = new QLabel(m_layerBadge);
    m_assignmentCount->setObjectName(QStringLiteral("quickOperationsAssignmentCount"));
    m_assignmentCount->setAlignment(Qt::AlignCenter);
    m_assignmentCount->setGeometry(16, 14, 18, 14);

    badgeHostLayout->addWidget(m_layerBadge);
    badgeHostLayout->addStretch();
    root->addWidget(badgeHost);

    auto* dividerHost = new QWidget(this);
    dividerHost->setFixedHeight(9);
    auto* dividerLayout = new QHBoxLayout(dividerHost);
    dividerLayout->setContentsMargins(0, 4, 0, 4);
    dividerLayout->addStretch();
    m_divider = new QWidget(dividerHost);
    m_divider->setObjectName(QStringLiteral("quickOperationsDivider"));
    m_divider->setFixedSize(48, 1);
    dividerLayout->addWidget(m_divider);
    dividerLayout->addStretch();
    root->addWidget(dividerHost);

    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setObjectName(QStringLiteral("quickOperationsScroll"));
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_scrollArea->setAlignment(Qt::AlignHCenter | Qt::AlignTop);

    m_listContent = new QWidget(m_scrollArea);
    m_listContent->setObjectName(QStringLiteral("quickOperationsList"));
    m_listContent->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::MinimumExpanding);
    m_listLayout = new QVBoxLayout(m_listContent);
    m_listLayout->setContentsMargins(2, 2, 2, 6);
    m_listLayout->setSpacing(2);
    m_listLayout->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    m_scrollArea->setWidget(m_listContent);
    root->addWidget(m_scrollArea, 1);

    m_addButton = new QToolButton(m_listContent);
    m_addButton->setObjectName(QStringLiteral("quickOperationsAddButton"));
    m_addButton->setIcon(makeIcon(QStringLiteral(":/icons/ui-add.png")));
    m_addButton->setIconSize(QSize(16, 16));
    m_addButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_addButton->setFixedSize(72, 28);
    m_addButton->setCursor(Qt::PointingHandCursor);
    m_addButton->setPopupMode(QToolButton::InstantPopup);
    syncAddMenu(/*allowVector=*/true, /*allowImage=*/true);
    m_addButton->setToolTip(tr("Add operation"));
    m_addButton->setAccessibleName(tr("Add operation"));
    m_listLayout->addWidget(m_addButton);
}

// One entry per PROCESS, Engrave's modes in a submenu -- the same shape as
// OperationFlowPanel::buildOperationMenu, read from the same
// selectableOperationModes(), filtered to the modes compatible with the
// currently selected targets so Quick Operations never creates an operation
// it would immediately refuse to assign to the selection.
QMenu* QuickOperationsPanel::buildAddMenu(QWidget* parent, bool allowVector, bool allowImage)
{
    auto* menu = new QMenu(parent);
    for (OperationProcess process : allOperationProcesses()) {
        const std::vector<OperationMode>& allModes = selectableOperationModes(process);
        std::vector<OperationMode> compatibleModes;
        compatibleModes.reserve(allModes.size());
        for (OperationMode mode : allModes) {
            const bool compatible = objops::isImageRasterOperation(process, mode)
                ? allowImage
                : (mode != OperationMode::ImageRaster && allowVector);
            if (compatible)
                compatibleModes.push_back(mode);
        }
        if (compatibleModes.empty())
            continue;
        if (compatibleModes.size() == 1) {
            const OperationMode mode = compatibleModes.front();
            const QString label = allModes.size() == 1
                ? operations::processLabel(process)
                : operations::identityLabel(process, mode);
            QAction* action = menu->addAction(label);
            connect(action, &QAction::triggered, this, [this, process, mode]() {
                emit createOperationRequested(process, mode);
            });
            continue;
        }
        QMenu* submenu = menu->addMenu(operations::processLabel(process));
        for (OperationMode mode : compatibleModes) {
            QAction* action = submenu->addAction(operations::modeLabel(mode));
            connect(action, &QAction::triggered, this, [this, process, mode]() {
                emit createOperationRequested(process, mode);
            });
        }
    }
    menu->addSeparator();
    QAction* presetAction = menu->addAction(tr("From Preset\xE2\x80\xA6"));
    connect(presetAction, &QAction::triggered, this, &QuickOperationsPanel::createOperationFromPresetRequested);
    QAction* flowAction = menu->addAction(tr("From Flow Preset\xE2\x80\xA6"));
    connect(flowAction, &QAction::triggered, this, &QuickOperationsPanel::applyFlowPresetRequested);
    return menu;
}

void QuickOperationsPanel::syncAddMenu(bool allowVector, bool allowImage)
{
    const std::pair<bool, bool> profile{allowVector, allowImage};
    if (m_addMenuProfile && *m_addMenuProfile == profile)
        return;
    m_addMenuProfile = profile;
    QMenu* previousMenu = m_addButton->menu();
    m_addButton->setMenu(buildAddMenu(m_addButton, allowVector, allowImage));
    if (previousMenu)
        previousMenu->deleteLater();
}

void QuickOperationsPanel::refresh()
{
    // Detached before clearOperations() empties the layout item by item --
    // it is a permanent fixture of this panel, not one of the per-operation
    // checkboxes that only exist while something is selected, so it must
    // survive the clear and come back at the end regardless.
    m_listLayout->removeWidget(m_addButton);
    clearOperations();

    std::vector<LayerTreeNode*> selectedNodes;
    std::vector<LayerTreeNode*> targets;
    if (m_document) {
        selectedNodes.reserve(m_document->selectedFlatIndices.size());
        // What a checkbox acts on is not the selection but what assignment would
        // WRITE: a grouper holds no operation of its own, so a selected group
        // stands for the paths inside it (objops::isOperationTarget). Counting
        // over those targets is what makes a group whose paths are all assigned
        // read as checked -- and any one of those paths, selected on its own, read
        // as checked too.
        for (int flatIndex : m_document->selectedFlatIndices) {
            LayerTreeNode* node = m_document->nodeAt(flatIndex);
            if (!node)
                continue;
            selectedNodes.push_back(node);
            objops::collectOperationTargets(*node, targets);
        }
    }

    if (targets.empty()) {
        m_layerBadge->hide();
        m_divider->hide();
        // Nothing to assign a new operation to -- creating one here would
        // leave it listed nowhere (this panel only ever shows operations
        // relative to a selection), which reads as the button being broken.
        m_addButton->hide();
    } else {
        // One pass over the operations, then a lookup per target, rather than a
        // scan per target: a single selected group can stand for thousands of
        // paths, and this runs on every selection change. Splitting counts by
        // image vs. vector keeps filtering and mixed-selection checks O(N + M).
        const auto memberships = buildObjectToOperationsIndex(m_document->operations);
        int vectorTargetCount = 0;
        int imageTargetCount = 0;
        QHash<OperationId, int> vectorAssignedCounts;
        QHash<OperationId, int> imageAssignedCounts;
        for (const LayerTreeNode* node : targets) {
            const bool isImage = objops::isImageOperationTarget(*node);
            if (isImage)
                ++imageTargetCount;
            else
                ++vectorTargetCount;

            const auto it = memberships.find(node->id);
            if (it == memberships.end())
                continue;
            auto& bucket = isImage ? imageAssignedCounts : vectorAssignedCounts;
            for (OperationId id : it->second)
                ++bucket[id];
        }

        const int selectedCount = static_cast<int>(selectedNodes.size());
        const int targetCount = static_cast<int>(targets.size());
        int assignedOperationCount = 0;

        for (const Operation& operation : m_document->operations) {
            int compatibleCount = 0;
            int assignedCount = 0;
            if (objops::isImageRasterOperation(operation)) {
                compatibleCount = imageTargetCount;
                assignedCount = imageAssignedCounts.value(operation.id, 0);
            } else if (operation.mode != OperationMode::ImageRaster) {
                compatibleCount = vectorTargetCount;
                assignedCount = vectorAssignedCounts.value(operation.id, 0);
            }
            if (compatibleCount == 0)
                continue;

            if (assignedCount > 0)
                ++assignedOperationCount;

            auto* check = new OperationColorCheckBox(m_listContent);
            const QString operationName = operation.name.isEmpty()
                ? operations::identityLabel(operation.process, operation.mode)
                : operation.name;
            const bool allAssigned = (assignedCount == compatibleCount);
            const bool partiallyAssigned = (assignedCount > 0 && !allAssigned);

            check->setText(operationName);
            check->setOperationColor(operation.color);
            check->setOperationOutputEnabled(operation.enabled);
            check->setChecked(allAssigned);
            check->setPartiallyChecked(partiallyAssigned);
            check->setAccessibleName(operationName);
            QString tip;
            const bool mixedSelection = (compatibleCount < targetCount);
            if (mixedSelection) {
                if (allAssigned) {
                    tip = tr("Remove %n compatible object(s) from %1", nullptr, compatibleCount)
                        .arg(operationName);
                } else if (partiallyAssigned) {
                    tip = tr("Add all %1 compatible objects to %2 (%3 of %1 already assigned)")
                        .arg(compatibleCount).arg(operationName).arg(assignedCount);
                } else {
                    tip = tr("Add %n compatible object(s) to %1", nullptr, compatibleCount)
                        .arg(operationName);
                }
            } else if (selectedCount == 1) {
                tip = (allAssigned
                    ? tr("Remove %1 from %2")
                    : tr("Add %1 to %2"))
                    .arg(selectedNodes.front()->name, operationName);
            } else if (allAssigned) {
                tip = tr("Remove %1 selected objects from %2")
                    .arg(selectedCount).arg(operationName);
            } else if (partiallyAssigned) {
                // Counted in paths, not in selected rows: with a group selected
                // the two differ, and the number that explains a half-checked box
                // is the one assignment works in.
                tip = tr("Add all %1 selected objects to %2 (%3 of %4 paths already assigned)")
                    .arg(selectedCount).arg(operationName)
                    .arg(assignedCount).arg(compatibleCount);
            } else {
                tip = tr("Add %1 selected objects to %2")
                    .arg(selectedCount).arg(operationName);
            }
            check->setToolTip(tip
                + (operation.enabled ? QString() : tr(" (operation disabled)")));
            connect(check, &QAbstractButton::toggled, this,
                    [this, id = operation.id](bool checked) {
                emit assignmentToggled(id, checked);
            });
            m_listLayout->addWidget(check);
        }

        if (selectedCount == 1) {
            const LayerTreeNode* node = selectedNodes.front();
            m_layerGlyph->setText(layerGlyph(node));
            m_assignmentCount->setText(QString::number(assignedOperationCount));
            m_layerBadge->setToolTip(tr("Selected layer: %1 · %n operation(s)", nullptr,
                                        assignedOperationCount).arg(node->name));
        } else {
            m_layerGlyph->setText(QString::number(selectedCount));
            m_assignmentCount->setText(QString::number(assignedOperationCount));
            m_layerBadge->setToolTip(tr("%1 selected objects · %n operation(s)", nullptr,
                                        assignedOperationCount).arg(selectedCount));
        }
        m_layerBadge->show();
        m_divider->show();

        syncAddMenu(vectorTargetCount > 0, imageTargetCount > 0);
        m_listLayout->addWidget(m_addButton);
        m_addButton->show();
    }

    m_listLayout->addStretch();
}

void QuickOperationsPanel::clearOperations()
{
    while (QLayoutItem* item = m_listLayout->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            // assignmentToggled refreshes synchronously from the controller;
            // defer destruction so the checkbox may finish emitting toggled().
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
}

void QuickOperationsPanel::applyTheme()
{
    const Theme* theme = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral(
        "QWidget#quickOperationsPanel { background: %1; border-left: 1px solid %2; }"
        "QWidget#quickOperationsHeader { background: %1; border-bottom: 1px solid %2; }"
        "QWidget#quickOperationsLayerBadge { background: transparent; }"
        "QLabel#quickOperationsLayerGlyph { background: %3; color: %4; border: none;"
        " border-radius: %5px; font-size: %6px; font-weight: 700; }"
        "QLabel#quickOperationsAssignmentCount { background: %7; color: %8;"
        " border: 1px solid %1; border-radius: 7px; font-size: 9px; font-weight: 600; }"
        "QWidget#quickOperationsDivider { background: %9; border: none; }"
        "QScrollArea#quickOperationsScroll, QWidget#quickOperationsList,"
        " QScrollArea#quickOperationsScroll > QWidget > QWidget {"
        " background: transparent; border: none; }"
        "QToolButton#quickOperationsAddButton {"
        " background: transparent; border: 1px dashed %2; border-radius: %5px; }"
        "QToolButton#quickOperationsAddButton:hover { background: %9; border-color: %3; }"
        "QToolButton#quickOperationsAddButton:pressed { background: %7; }"
    )
        .arg(theme->colorSurfaceDark.name())
        .arg(theme->colorBorder.name())
        .arg(theme->colorTextBright.name())
        .arg(theme->colorTextInverted.name())
        .arg(theme->radiusMD)
        .arg(theme->fontSizeMD)
        .arg(theme->colorSurface.name())
        .arg(theme->colorTextPrimary.name())
        .arg(theme->colorOperationCardSurface.name()));
    update();
}
