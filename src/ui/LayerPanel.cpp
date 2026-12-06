#include "LayerPanel.hpp"
#include "LayerItemDelegate.hpp"
#include "ScrubbableValueInput.h"
#include "IconUtils.hpp"
#include "controller/ImageController.hpp"
#include "core/AdjustmentTypes.hpp"
#include "core/Document.hpp"
#include "core/Layer.hpp"
#include "core/LayerTreeNode.hpp"
#include "operations/OperationLabels.hpp"
#include "operations/OperationSemanticColors.hpp"
#include "smartobject/SmartObjectData.hpp"
#include "theme/Theme.hpp"
#include "theme/ThemeManager.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QPushButton>
#include <QComboBox>
#include <QButtonGroup>
#include <QLabel>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QMenu>
#include <QHeaderView>
#include <QDropEvent>
#include <QEvent>
#include <QInputDialog>
#include <QLineEdit>

#include <QSignalBlocker>
#include <QSet>
#include <QtConcurrent/QtConcurrent>
#include <QMouseEvent>
#include <QStyleOptionViewItem>
#include <QKeyEvent>
#include <QApplication>
#include <QWidget>
#include <QPersistentModelIndex>
#include <QItemSelectionModel>
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>
#include <vector>

namespace {
static constexpr int kDraggingRole = Qt::UserRole + 200;
// Identity of the node a row stands for. Stored on the row so refresh() can
// tell "same list, fresh data" from a real structural change without having to
// rebuild to find out.
static constexpr int kNodeRole = Qt::UserRole + 201;
class LayerTreeWidget : public QTreeWidget {
public:
    explicit LayerTreeWidget(QWidget* parent = nullptr)
        : QTreeWidget(parent)
    {}

    // Revealing the active layer is a deliberate gesture (LayerPanel::refresh()
    // enables it only when the active node actually changed), not something
    // every rebuild may do.
    void setRevealEnabled(bool enabled) { m_revealEnabled = enabled; }

    // QAbstractItemView::dropEvent is what normally clears DraggingState, the
    // drop indicator and the auto-scroll timer — and it never runs here:
    // LayerPanel::eventFilter handles the drop itself and consumes the event,
    // and this widget calls startDrag() straight from mouseMoveEvent instead of
    // going through the base implementation that resets the state afterwards.
    // Left set, that state made the view start a drag with no button held: the
    // DraggingState branch of QAbstractItemView::mouseMoveEvent never checks
    // event->buttons(), so just moving the pointer over the panel after a drop
    // grabbed whatever layer was under the cursor.
    void endDragState()
    {
        setState(NoState);
        stopAutoScroll();
        viewport()->update();
    }

    // clear() deletes every item, so a press being tracked across a rebuild
    // would leave a dangling pointer behind.
    void forgetPressedItem()
    {
        m_pressItem = nullptr;
        m_preserveSelectionOnPress = false;
    }

    // Two things QTreeView does on its own that the layer panel must not
    // inherit, both funnelled through scrollTo():
    //
    //  • it scrolls to the current row on every currentChanged — and refresh()
    //    re-sets the current item on every rebuild, which yanked the viewport
    //    back to the active layer while the user was scrolling or dragging;
    //  • to reach that row it force-expands every collapsed ancestor. That
    //    expansion never reached node->collapsed (refresh() rebuilds with
    //    signals blocked), so a layer inside a CLOSED group showed up while the
    //    group still drew its "collapsed" arrow, and vanished again on the next
    //    rebuild.
    //
    // Expansion is owned by node->collapsed; refresh() opens the ancestors in
    // the model first, so by the time a real reveal gets here the path is
    // already expanded and this only has to scroll.
    void scrollTo(const QModelIndex& index, ScrollHint hint = EnsureVisible) override
    {
        if (!m_revealEnabled)
            return;
        for (QModelIndex parent = index.parent(); parent.isValid(); parent = parent.parent()) {
            if (!isExpanded(parent))
                return;
        }
        QTreeWidget::scrollTo(index, hint);
    }

protected:
    static bool isItemInTree(const QTreeWidgetItem* item, const QTreeWidget* tree)
    {
        return item && tree && item->treeWidget() == tree;
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        m_pressItem = nullptr;
        m_preserveSelectionOnPress = false;
        if (event && event->button() == Qt::LeftButton) {
            m_pressPos = event->pos();
            m_pressItem = itemAt(event->pos());
            if (isItemInTree(m_pressItem, this)) {
                const bool plainClick = !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier));
                const bool preserveMultiSelection = plainClick
                    && m_pressItem->isSelected()
                    && selectedItems().size() > 1;
                if (preserveMultiSelection) {
                    m_preserveSelectionOnPress = true;
                    // Keep selection set intact while updating only current item.
                    setCurrentItem(m_pressItem, 0, QItemSelectionModel::NoUpdate);
                    return;
                }
                if (plainClick)
                    setCurrentItem(m_pressItem);
                // For plain clicks setCurrentItem clears selection; ExtendedSelection
                // handles Ctrl/Shift natively, so we skip to preserve multi-select.
            }
        }
        QTreeWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_preserveSelectionOnPress) {
            if (m_pressItem && event && (event->buttons() & Qt::LeftButton)) {
                const int dist = (event->pos() - m_pressPos).manhattanLength();
                if (dist >= QApplication::startDragDistance()) {
                    startDrag(Qt::MoveAction);
                    m_pressItem = nullptr;
                    m_preserveSelectionOnPress = false;
                }
            }
            return;
        }

        if (m_pressItem && event && (event->buttons() & Qt::LeftButton)) {
            const int dist = (event->pos() - m_pressPos).manhattanLength();
            if (dist >= QApplication::startDragDistance()) {
                startDrag(Qt::MoveAction);
                m_pressItem = nullptr;
                m_preserveSelectionOnPress = false;
                return;
            }
        }
        QTreeWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (m_preserveSelectionOnPress) {
            m_preserveSelectionOnPress = false;
            m_pressItem = nullptr;
            return;
        }
        m_pressItem = nullptr;
        QTreeWidget::mouseReleaseEvent(event);
    }


    void startDrag(Qt::DropActions supportedActions) override
    {
        QTreeWidgetItem* item = currentItem();
        const QPersistentModelIndex dragIndex(
            item ? QPersistentModelIndex(indexFromItem(item, 0))
                 : QPersistentModelIndex());
        if (dragIndex.isValid())
            model()->setData(dragIndex, true, kDraggingRole);
        viewport()->update();

        QTreeWidget::startDrag(supportedActions);
        endDragState();

        if (dragIndex.isValid())
            model()->setData(dragIndex, false, kDraggingRole);
        viewport()->update();
    }

private:
    QPoint m_pressPos;
    QTreeWidgetItem* m_pressItem = nullptr;
    bool m_preserveSelectionOnPress = false;
    bool m_revealEnabled = true;
};

quintptr nodeToken(const LayerTreeNode* node)
{
    return reinterpret_cast<quintptr>(node);
}

quintptr rowNodeToken(const QTreeWidgetItem* item)
{
    return item ? item->data(0, kNodeRole).value<quintptr>() : 0;
}

void collectRowsDepthFirst(QTreeWidgetItem* item, QVector<QTreeWidgetItem*>& out)
{
    out.append(item);
    for (int i = 0; i < item->childCount(); ++i)
        collectRowsDepthFirst(item->child(i), out);
}

// Everything on a row that can change while the structure does not: a rename,
// or a reorder elsewhere shifting this row's flat index. Qt's setters all
// short-circuit on an equal value, so a row that did not change emits no
// dataChanged and repaints nothing.
void applyRowData(QTreeWidgetItem* item, LayerTreeNode* node, int flatIndex)
{
    item->setData(0, Qt::UserRole, flatIndex);
    item->setData(0, Qt::UserRole + 1, static_cast<int>(node->type));
    item->setData(0, Qt::UserRole + 2, node->collapsed ? 1 : 0);
    item->setData(0, kNodeRole, QVariant::fromValue(nodeToken(node)));

    // Groups and layers hosting Single-Layer-Mode adjustments are expandable in
    // the tree. Use hasAdjustmentChildren() (not the visible-only variant) so a
    // hidden nested adjustment keeps its parent row expandable instead of
    // stranding it as an unreachable child.
    const bool expandable = node->type == LayerTreeNode::Type::Group
        || node->hasAdjustmentChildren();
    item->setChildIndicatorPolicy(expandable
        ? QTreeWidgetItem::ShowIndicator
        : QTreeWidgetItem::DontShowIndicatorWhenChildless);

    item->setText(0, node->name.isEmpty()
        ? QString("Layer %1").arg(flatIndex + 1) : node->name);
    item->setToolTip(0, node->name);
}
} // namespace

static QIcon operationSwatchIcon(const QColor& color)
{
    constexpr int kLogicalSize = 12;
    constexpr int kScale = 2;
    QPixmap pix(kLogicalSize * kScale, kLogicalSize * kScale);
    pix.setDevicePixelRatio(kScale);
    pix.fill(Qt::transparent);

    QPainter painter(&pix);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color.isValid()
        ? color
        : ThemeManager::instance()->current()->colorAccent);
    painter.drawRoundedRect(QRectF(1.0, 1.0, 10.0, 10.0), 2.0, 2.0);
    return QIcon(pix);
}

LayerPanel::LayerPanel(QWidget* parent)
    : QWidget(parent)
{
    connect(&m_thumbWatcher,
            &QFutureWatcher<std::shared_ptr<ThumbBatch>>::finished,
            this, &LayerPanel::onThumbnailsReady);

    auto* t = ThemeManager::instance()->current();
    setObjectName(QStringLiteral("layerPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(this);
    // layout->setContentsMargins(t->spaceSM, t->spaceSM, t->spaceSM, t->spaceSM);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_topBar = new QWidget(this);
    auto* topLay = new QVBoxLayout(m_topBar);
    m_topBar->setObjectName("layerTopBar");
    // topBar->setStyleSheet(QStringLiteral(R"(
    //         #layerTopBar {
    //             border-bottom: 1px solid %1;
    //         }
    //     )").arg(t->colorBorder.name())
    // );

    topLay->setContentsMargins(0, 0, 0, 0);
    topLay->setSpacing(2);

    // Row 1: operation filter + layer type filter
    m_filterRow = new QWidget(m_topBar);
    m_filterRow->setObjectName("layerFilterRow");
    auto* row1 = new QHBoxLayout(m_filterRow);
    row1->setContentsMargins(t->spaceMD, t->spaceMD, t->spaceMD, t->spaceMD);
    row1->setSpacing(t->spaceMD);

    m_operationFilterCombo = new QComboBox(m_filterRow);
    m_operationFilterCombo->setIconSize(QSize(12, 12));
    m_operationFilterCombo->addItem(
        tr("All Operations"),
        QVariant::fromValue<qulonglong>(kInvalidOperationId));
    m_operationFilterCombo->setToolTip(tr("Filter layers by operation"));
    m_operationFilterCombo->setMinimumWidth(80);
    m_operationFilterCombo->setEnabled(false);
    row1->addWidget(m_operationFilterCombo, 1);

    m_layerTypeFilterCombo = new QComboBox(m_filterRow);
    m_layerTypeFilterCombo->addItem(tr("All Types"), static_cast<int>(LayerTypeFilter::All));
    m_layerTypeFilterCombo->addItem(tr("Text"),      static_cast<int>(LayerTypeFilter::Text));
    m_layerTypeFilterCombo->addItem(tr("Image"),     static_cast<int>(LayerTypeFilter::Image));
    m_layerTypeFilterCombo->addItem(tr("Shape"),     static_cast<int>(LayerTypeFilter::Shape));
    m_layerTypeFilterCombo->setToolTip(tr("Filter layers by type"));
    m_layerTypeFilterCombo->setMinimumWidth(80);
    m_layerTypeFilterCombo->setEnabled(false);
    row1->addWidget(m_layerTypeFilterCombo, 1);

    topLay->addWidget(m_filterRow);

    layout->addWidget(m_topBar);

    m_tree = new LayerTreeWidget(this);
    m_tree->setColumnCount(1);
    m_tree->setHeaderHidden(true);
    m_tree->setRootIsDecorated(false);
    m_tree->setAnimated(true);
    m_tree->setStyleSheet(t->layerPanelStyleSheet());
    m_tree->setIndentation(0);
    m_tree->setDragDropMode(QAbstractItemView::InternalMove);
    m_tree->setDefaultDropAction(Qt::MoveAction);
    m_tree->setDragEnabled(true);
    m_tree->setAcceptDrops(true);
    m_tree->setDropIndicatorShown(true);
    m_tree->setFocusPolicy(Qt::StrongFocus);
    m_tree->viewport()->installEventFilter(this);
    m_tree->installEventFilter(this);
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tree->setMouseTracking(true);
    m_tree->header()->setStretchLastSection(true);
    m_tree->header()->setSectionResizeMode(QHeaderView::Stretch);
    setFocusProxy(m_tree);
    layout->addWidget(m_tree, 1);

    m_actionBar = new QWidget(this);
    m_actionBar->setObjectName(QStringLiteral("layerActionBar"));
    auto* bottomLayout = new QHBoxLayout(m_actionBar);
    bottomLayout->setContentsMargins(4, 4, 4, 4);
    bottomLayout->setSpacing(4);
    auto makeIconBtn = [&](const QString& iconPath, const QString& tooltip) {
        auto* btn = new QPushButton(this);
        btn->setIcon(makeIcon(iconPath));
        btn->setIconSize(QSize(16, 16));
        btn->setFixedSize(24, 24);
        btn->setToolTip(tooltip);
        return btn;
    };
    m_groupBtn = makeIconBtn(":/icons/add-group.png", tr("Add Group"));
    m_removeBtn = makeIconBtn(":/icons/delete-layer.png", tr("Delete Layer"));
    m_dupBtn = makeIconBtn(":/icons/duplicate-layer.png", tr("Duplicate Layer"));
    m_maskBtn = makeIconBtn(":/icons/layer-mask.png",  tr("Add Layer Mask"));

    bottomLayout->addStretch();
    bottomLayout->addWidget(m_groupBtn);
    bottomLayout->addWidget(m_dupBtn);
    bottomLayout->addWidget(m_maskBtn);
    bottomLayout->addWidget(m_removeBtn);
    layout->addWidget(m_actionBar);

    connect(m_operationFilterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &LayerPanel::onOperationFilterChanged);
    connect(m_layerTypeFilterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &LayerPanel::onLayerTypeFilterChanged);

    connect(m_tree, &QTreeWidget::currentItemChanged,
            this, &LayerPanel::onCurrentItemChanged);
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this, [this]() {
        if (m_updating || !m_controller) return;
        QSignalBlocker blocker(m_tree);

        // Ensure at least one item stays selected when multi-selection loses everything
        if (m_tree->selectedItems().isEmpty() && m_tree->topLevelItemCount() > 0) {
            QTreeWidgetItem* fallback = m_tree->currentItem();
            if (!fallback || fallback->treeWidget() != m_tree || fallback->isHidden()) {
                const auto rows = visibleLayerRows();
                fallback = rows.isEmpty() ? nullptr : rows.first();
            }
            if (fallback && fallback->treeWidget() == m_tree) {
                m_tree->setCurrentItem(fallback);
                return;
            }
        }

        syncTreeSelectionToDocument();
    });

    connect(m_tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int col) {
        if (m_updating || !m_controller || col != 0) return;
        int flatIdx = item->data(0, Qt::UserRole).toInt();
        QString newName = item->text(0).trimmed();
        if (newName.isEmpty()) return;
        auto* node = m_controller->document()->nodeAt(flatIdx);
        if (!node) return;
        m_controller->renameNode(flatIdx, newName);
    });

    connect(m_tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        if (!m_controller) return;
        int idx = item->data(0, Qt::UserRole).toInt();
        auto* node = m_controller->document()->nodeAt(idx);
        if (!node) return;
        if (hasActiveFilter())
            m_filterCollapsedGroups.remove(nodeToken(node));
        node->collapsed = false;
    });

    connect(m_tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) {
        if (!m_controller) return;
        int idx = item->data(0, Qt::UserRole).toInt();
        auto* node = m_controller->document()->nodeAt(idx);
        if (!node) return;
        if (hasActiveFilter())
            m_filterCollapsedGroups.insert(nodeToken(node));
        node->collapsed = true;
    });

    connect(m_groupBtn, &QPushButton::clicked, this, [this]() {
        if (m_controller) m_controller->newGroup();
    });
    connect(m_removeBtn, &QPushButton::clicked, this, [this]() {
        if (m_controller) m_controller->removeSelectedNodes();
    });
    connect(m_dupBtn, &QPushButton::clicked, this, [this]() {
        if (!m_controller) return;
        auto* item = m_tree->currentItem();
        if (item) {
            int idx = item->data(0, Qt::UserRole).toInt();
            m_controller->duplicateNode(idx);
        }
    });
    connect(m_maskBtn, &QPushButton::clicked, this, [this]() {
        if (!m_controller) return;
        auto* item = m_tree->currentItem();
        if (!item) return;
        int idx = item->data(0, Qt::UserRole).toInt();
        // This button only ever *adds* a mask — it never removes one. The user sees
        // a single "Add Mask" action; the two variants below are transparent:
        //  • an active canvas selection builds the mask from that selection;
        //  • otherwise a fresh mask is added (Alt+Click = Hide-All / black).
        Document* doc = m_controller->document();
        const bool hasSelection = doc && doc->selection.active() && !doc->selection.isEmpty();
        if (hasSelection) {
            m_controller->createMaskFromSelection(idx);
        } else if (!m_controller->hasLayerMask(idx)) {
            const bool alt = QApplication::keyboardModifiers() & Qt::AltModifier;
            m_controller->addLayerMask(idx, /*revealAll=*/!alt);
        }
    });

    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        applyTheme();
    });
    applyTheme();

    connect(m_tree, &QTreeWidget::customContextMenuRequested,
            this, [this](const QPoint& pos) {
        QMenu menu(this);
        menu.setToolTipsVisible(true);

        QTreeWidgetItem* item = m_tree->itemAt(pos);
        int idx = item ? item->data(0, Qt::UserRole).toInt() : -1;

        if (idx >= 0) {
            // ── Organization ──────────────────────────────────────────────
            // The hierarchy commands come first: this panel IS the document's
            // structure, so grouping, reparenting and restacking are what a
            // right-click here is most often for. Each is enabled exactly when
            // the current selection can satisfy it.
            {
                auto* doc = m_controller ? m_controller->document() : nullptr;
                auto* node = doc ? doc->nodeAt(idx) : nullptr;

                auto* groupAction = menu.addAction(tr("Group"), [this]() {
                    if (m_controller) m_controller->groupSelectedNodes();
                });
                groupAction->setEnabled(m_controller && m_controller->canGroupSelection());

                auto* ungroupAction = menu.addAction(tr("Ungroup"), [this]() {
                    if (m_controller) m_controller->ungroupSelectedNodes();
                });
                ungroupAction->setEnabled(m_controller && m_controller->canUngroupSelection());

                auto* moveOutAction = menu.addAction(tr("Move Out of Group"), [this]() {
                    if (m_controller) m_controller->moveSelectedNodesOutOfGroup();
                });
                moveOutAction->setEnabled(m_controller
                                          && m_controller->canMoveSelectionOutOfGroup());

                // "Move to Group" needs a destination, which only a panel that
                // can see the whole tree is in a position to offer — this is
                // why the command lives here rather than in the Layer menu.
                auto* moveToMenu = menu.addMenu(tr("Move to Group"));
                int destinations = 0;
                if (doc) {
                    const auto flat = doc->flatten();
                    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
                        auto* candidate = flat[i];
                        if (!candidate || !candidate->isSelectionContainer()) continue;
                        // A container cannot receive the selection it is part
                        // of, nor anything it already belongs to: both make a
                        // cycle.
                        if (node && (candidate == node || candidate->isDescendantOf(node)))
                            continue;
                        moveToMenu->addAction(
                            candidate->name.isEmpty() ? tr("Group") : candidate->name,
                            [this, i]() {
                                if (m_controller) m_controller->moveSelectedNodesToParent(i);
                            });
                        ++destinations;
                    }
                    if (destinations > 0)
                        moveToMenu->addSeparator();
                    moveToMenu->addAction(tr("Document Root"), [this]() {
                        if (m_controller) m_controller->moveSelectedNodesToParent(-1);
                    });
                }

                auto* arrangeMenu = menu.addMenu(tr("Arrange"));
                using OrderCommand = ImageController::OrderCommand;
                const struct { const char* text; OrderCommand command; } kOrder[] = {
                    {QT_TR_NOOP("Bring to Front"), OrderCommand::BringToFront},
                    {QT_TR_NOOP("Bring Forward"),  OrderCommand::BringForward},
                    {QT_TR_NOOP("Send Backward"),  OrderCommand::SendBackward},
                    {QT_TR_NOOP("Send to Back"),   OrderCommand::SendToBack},
                };
                for (const auto& entry : kOrder) {
                    arrangeMenu->addAction(tr(entry.text), [this, cmd = entry.command]() {
                        if (m_controller) m_controller->reorderSelectedNodes(cmd);
                    });
                }
            }
            menu.addSeparator();

            menu.addAction(tr("Duplicate Layer"), [this, idx]() {
                if (m_controller) m_controller->duplicateNode(idx);
            });
            menu.addSeparator();
            bool hasMask = m_controller && m_controller->hasLayerMask(idx);
            menu.addAction(hasMask ? tr("Remove Layer Mask") : tr("Add Layer Mask"),
                           [this, idx]() {
                if (m_controller) m_controller->toggleLayerMask(idx);
            });
            if (hasMask) {
                menu.addAction(tr("Invert Mask"), [this, idx]() {
                    if (m_controller) m_controller->invertLayerMask(idx);
                });
                menu.addAction(tr("Clear Mask"), [this, idx]() {
                    if (m_controller) m_controller->clearLayerMask(idx);
                });
                menu.addAction(tr("Apply Mask"), [this, idx]() {
                    if (m_controller) m_controller->applyLayerMask(idx);
                });
                menu.addSeparator();
                menu.addAction(tr("Copy Mask"), [this, idx]() {
                    if (m_controller) m_controller->copyLayerMask(idx);
                });
            }
            if (m_controller && m_controller->hasCopiedMask()) {
                menu.addAction(tr("Paste Mask"), [this, idx]() {
                    if (m_controller) m_controller->pasteLayerMask(idx);
                });
            }

            // Clipping Mask. One entry, labelled as whichever of the two
            // commands applies (mirrors the Layer menu): Release on a clipped
            // layer or on the base a run is clipped to, Create otherwise.
            if (m_controller) {
                const bool clipped = m_controller->isClippingMask(idx);
                const bool isBase  = m_controller->isClippingMaskBase(idx);
                if (clipped || isBase || m_controller->canCreateClippingMask(idx)) {
                    menu.addSeparator();
                    menu.addAction((clipped || isBase) ? tr("Release Clipping Mask")
                                                       : tr("Create Clipping Mask"),
                                   [this, idx]() {
                        if (m_controller) m_controller->toggleClippingMask({idx});
                    });
                }
            }

            // ── Layer Style (effects) ──
            auto* node = m_controller ? m_controller->document()->nodeAt(idx) : nullptr;
            const bool hasEffects = node && !node->effects.empty();
            if (hasEffects || (m_controller && m_controller->hasCopiedEffects())) {
                menu.addSeparator();
                if (hasEffects) {
                    menu.addAction(tr("Copy Layer Style"), [this, idx]() {
                        if (m_controller) m_controller->copyLayerEffects(idx);
                    });
                }
                if (m_controller && m_controller->hasCopiedEffects()) {
                    menu.addAction(tr("Paste Layer Style"), [this]() {
                        if (m_controller) m_controller->pasteLayerEffects();
                    });
                }
                if (hasEffects) {
                    menu.addAction(tr("Enable/Disable Effects"), [this, idx]() {
                        if (m_controller) m_controller->toggleAllLayerEffects(idx);
                    });
                    menu.addAction(tr("Clear Layer Style"), [this, idx]() {
                        if (m_controller) m_controller->clearLayerEffects(idx);
                    });
                }
            }

            menu.addSeparator();
            menu.addAction(tr("Rename..."), [this, idx]() {
                if (!m_controller) return;
                auto* node = m_controller->document()->nodeAt(idx);
                if (!node) return;
                bool ok;
                QString newName = QInputDialog::getText(
                    this, tr("Rename"), tr("Name:"),
                    QLineEdit::Normal, node->name, &ok);
                if (ok)
                    m_controller->renameNode(idx, newName);
            });
            menu.addSeparator();
            menu.addAction(tr("Delete"), [this]() {
                if (m_controller) m_controller->removeSelectedNodes();
            });
        }
        menu.addSeparator();
        // "Layer" is the organizational container (GroupRole::Layer); the pixel
        // buffer is spelled "Raster Layer" so the two entries read apart.
        menu.addAction(tr("New Layer"), [this]() {
            if (m_controller) m_controller->newLayerContainer();
        });
        menu.addAction(tr("New Group"), [this]() {
            if (m_controller) m_controller->newGroup();
        });
        menu.addAction(tr("New Raster Layer"), [this]() {
            emit addLayerRequested();
        });

        menu.exec(m_tree->mapToGlobal(pos));
    });
}

void LayerPanel::applyTheme()
{
    auto* t = ThemeManager::instance()->current();
    setStyleSheet(QStringLiteral(
        "LayerPanel { background: %1; color: %2; }"
        "#layerTopBar, #layerActionBar { background: %1; }")
        .arg(t->colorSurface.name(), t->colorTextPrimary.name()));

    if (m_filterRow) {
        m_filterRow->setStyleSheet(QStringLiteral(R"(
            #layerFilterRow {
                background: %1;
                border-bottom: 1px solid %2;
                border-top: 1px solid %2;
                padding: 0px;
                margin: 0px;
            }
        )").arg(t->colorSurface.name(), t->colorBorder.name()));
    }

    if (m_lockRow) {
        m_lockRow->setStyleSheet(QStringLiteral(R"(
            #layerLock {
                background: %1;
                border-bottom: 0px solid %2;
                padding: 0px;
                margin: 0px;
            }
        )").arg(t->colorSurface.name(), t->colorBorder.name()));
    }

    if (m_actionBar)
        m_actionBar->setStyleSheet(QStringLiteral("#layerActionBar { background: %1; }")
            .arg(t->colorSurface.name()));

    if (m_tree)
        m_tree->setStyleSheet(t->layerPanelStyleSheet());
}

void LayerPanel::setController(ImageController* ctrl)
{
    if (m_controller) {
        disconnect(m_controller, nullptr, this, nullptr);
    }
    m_controller = ctrl;
    // Reset per-document view filters when switching tabs.
    m_operationFilterId = kInvalidOperationId;
    m_filterCamGeneration = ~0ull;
    m_layerTypeFilter = LayerTypeFilter::All;
    m_filterCollapsedGroups.clear();
    if (m_layerTypeFilterCombo) {
        const QSignalBlocker blocker(m_layerTypeFilterCombo);
        m_layerTypeFilterCombo->setCurrentIndex(0);
    }

    if (m_delegate)
        m_delegate->deleteLater();
    m_delegate = new LayerItemDelegate(ctrl, this);
    m_tree->setItemDelegate(m_delegate);

    connect(m_delegate, &LayerItemDelegate::visibilityToggled,
            this, &LayerPanel::onVisibilityToggled);
    connect(m_delegate, &LayerItemDelegate::visibilitySoloRequested,
            this, [this](int flatIndex) {
        if (m_controller)
            m_controller->toggleSoloVisibility(flatIndex);
    });
    connect(m_delegate, &LayerItemDelegate::lockToggled,
            this, &LayerPanel::onLockToggled);
    connect(m_delegate, &LayerItemDelegate::layerStylesRequested,
            this, &LayerPanel::layerStylesRequested);
    connect(m_delegate, &LayerItemDelegate::smartObjectThumbDoubleClicked,
            this, &LayerPanel::smartObjectEditRequested);

    connect(m_delegate, &LayerItemDelegate::maskToggled,
            this, [this](int flatIndex, Qt::KeyboardModifiers mods) {
        if (!m_controller) return;
        const bool ctrl  = mods & Qt::ControlModifier;
        const bool shift = mods & Qt::ShiftModifier;
        const bool alt   = mods & Qt::AltModifier;
        if (ctrl) {
            // Ctrl loads the mask into the selection; Shift/Alt pick the combine
            // rule (conventional): Ctrl=Replace, +Shift=Add, +Alt=Subtract,
            // +Shift+Alt=Intersect.
            SelectMode mode = SelectMode::Replace;
            if (shift && alt) mode = SelectMode::Intersect;
            else if (alt)     mode = SelectMode::Subtract;
            else if (shift)   mode = SelectMode::Add;
            m_controller->combineMaskToSelection(flatIndex, mode);
        } else if (shift) {
            bool enabled = m_controller->isLayerMaskEnabled(flatIndex);
            m_controller->setLayerMaskEnabled(flatIndex, !enabled);
        } else if (alt) {
            emit grayscaleViewRequested(true);
        } else {
            // Plain click on the mask thumbnail: make this layer active and
            // target its mask. setActiveNode resets the target to pixels first
            // (activeLayerChanged), so re-enable mask right after. Returning to
            // pixels is done by clicking the pixel thumbnail or another row.
            m_controller->setActiveNode(flatIndex);
            m_controller->setEditingMask(true);
        }
    });

    if (ctrl) {
        connect(ctrl, &ImageController::layerChanged, this, [this](int) { refresh(); });
        connect(ctrl, &ImageController::activeLayerChanged, this, [this](int) { refresh(); });
        connect(ctrl, &ImageController::selectionChanged, this, [this]() { refresh(); });
        connect(ctrl, &ImageController::imageChanged, this, [this]() {
            // Hold the panel during an adjustment drag: a Single-Layer-Mode layer
            // thumbnail recomputes computeEffectedImage() (full-res CPU bake) on
            // every imageChanged, which on the shared GUI thread keeps the canvas
            // drag from being fluid. Nothing structural changes mid-drag; the
            // commit (live edit -> false) issues one refresh() with the result.
            if (m_adjustmentLiveEdit)
                return;
            refresh();
        });
        connect(ctrl, &ImageController::adjustmentLiveEditChanged, this,
                [this](bool active) {
            m_adjustmentLiveEdit = active;
            if (!active)
                refresh();
        });
        connect(ctrl, &ImageController::maskEditingChanged, this, [this](bool) {
            if (m_tree) m_tree->viewport()->update();
        });
        connect(ctrl, &ImageController::operationsChanged,
                this, &LayerPanel::onOperationsChanged);
        // Undo/redo emits documentChanged rather than operationsChanged; gate
        // on camGeneration so non-CAM document edits stay free.
        connect(ctrl, &ImageController::documentChanged, this, [this]() {
            if (!m_controller || !m_controller->document())
                return;
            if (m_controller->document()->camGeneration != m_filterCamGeneration)
                onOperationsChanged();
        });
    }
    refresh();
}

// Reuses the existing rows whenever the tree still mirrors the document, and
// rebuilds from scratch only when the structure really changed. Returns true if
// it rebuilt.
//
// refresh() runs on imageChanged, i.e. on every frame of a canvas drag, and
// clearing the tree there threw away the scroll position, replayed the
// expand animation of every group, cancelled an in-place rename and left the
// view holding deleted items.
bool LayerPanel::syncRows(const std::vector<LayerTreeNode*>& flat,
                          QHash<LayerTreeNode*, QTreeWidgetItem*>& itemMap)
{
    const int count = static_cast<int>(flat.size());

    QVector<QTreeWidgetItem*> rows;
    rows.reserve(count);
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        collectRowsDepthFirst(m_tree->topLevelItem(i), rows);

    // Rows are built in the pre-order Document::flatten() produces, so the two
    // line up one to one. Comparing the parent as well as the node tells apart
    // the arrangements that share a sequence — "B nested in A" vs "A then B".
    bool reusable = rows.size() == count;
    for (int i = 0; reusable && i < count; ++i) {
        reusable = rowNodeToken(rows[i]) == nodeToken(flat[i])
            && rowNodeToken(rows[i]->parent()) == nodeToken(flat[i]->parent);
    }

    if (reusable) {
        for (int i = 0; i < count; ++i) {
            applyRowData(rows[i], flat[i], i);
            itemMap.insert(flat[i], rows[i]);
        }
        return false;
    }

    static_cast<LayerTreeWidget*>(m_tree)->forgetPressedItem();
    m_tree->clear();

    for (int i = 0; i < count; ++i) {
        auto* node = flat[i];
        auto* item = new QTreeWidgetItem();
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        applyRowData(item, node, i);

        if (node->parent && itemMap.contains(node->parent))
            itemMap[node->parent]->addChild(item);
        else
            m_tree->addTopLevelItem(item);

        itemMap.insert(node, item);
    }
    return true;
}

void LayerPanel::repaintRows()
{
    if (m_tree && m_tree->viewport())
        m_tree->viewport()->update();
}

void LayerPanel::refresh()
{
    if (!m_controller || !m_controller->document()) {
        m_updating = true;
        m_tree->blockSignals(true);
        static_cast<LayerTreeWidget*>(m_tree)->forgetPressedItem();
        m_tree->clear();
        m_tree->blockSignals(false);
        m_updating = false;
        m_lastActiveNode = 0;
        m_operationFilterId = kInvalidOperationId;
        m_filterCamGeneration = ~0ull;
        m_layerTypeFilter = LayerTypeFilter::All;
        m_filterCollapsedGroups.clear();
        syncOperationFilterCombo();
        if (m_operationFilterCombo)
            m_operationFilterCombo->setEnabled(false);
        if (m_layerTypeFilterCombo) {
            const QSignalBlocker blocker(m_layerTypeFilterCombo);
            m_layerTypeFilterCombo->setCurrentIndex(0);
            m_layerTypeFilterCombo->setEnabled(false);
        }
        updateTopBarFromActiveLayer();
        return;
    }

    auto* doc = m_controller->document();
    auto flat = doc->flatten();

    m_updating = true;
    m_tree->blockSignals(true);

    // Animation belongs to the user's own gestures (the group arrow, Left and
    // Right keys). Every setExpanded() below is state synchronisation, and
    // animating those replayed the expand animation on each refresh — with
    // imageChanged firing per frame, that meant continuously while dragging on
    // the canvas.
    const bool animated = m_tree->isAnimated();
    m_tree->setAnimated(false);

    QHash<LayerTreeNode*, QTreeWidgetItem*> itemMap;
    const bool rebuilt = syncRows(flat, itemMap);

    const int activeIdx = doc->activeFlatIndex;
    LayerTreeNode* activeNode =
        (activeIdx >= 0 && activeIdx < static_cast<int>(flat.size()))
            ? flat[activeIdx] : nullptr;

    // Reveal the active layer, but only when it genuinely changed. The
    // controller re-emits activeLayerChanged on plenty of no-op paths
    // (setSelectedIndices fires it for the same node, so does toggling another
    // row's eye), and reacting to the signal itself would pop a group open
    // again right after the user closed it. Identity is the node pointer — the
    // flat index shifts on every reorder — kept as an opaque token that is
    // compared and never dereferenced, since the node it named may be gone.
    const auto activeToken = reinterpret_cast<quintptr>(activeNode);
    const bool activeNodeChanged = activeToken != m_lastActiveNode;
    m_lastActiveNode = activeToken;

    // Opening the ancestors is written into the MODEL, not just into the view:
    // the group's arrow then matches what the list shows, and the group stays
    // open afterwards. Closing it by hand sticks — only the next active-layer
    // change reveals again.
    if (activeNodeChanged && activeNode) {
        for (auto* ancestor = activeNode->parent; ancestor; ancestor = ancestor->parent) {
            ancestor->collapsed = false;
            m_filterCollapsedGroups.remove(nodeToken(ancestor));
        }
    }

    // node->collapsed is the only source of truth for expansion. Assert both
    // states (not just "expand the open ones") so a row that the view opened
    // behind the panel's back is closed again instead of lingering.
    for (auto it = itemMap.begin(); it != itemMap.end(); ++it) {
        const bool expandable = it.key()->type == LayerTreeNode::Type::Group
            || it.key()->hasAdjustmentChildren();
        it.value()->setExpanded(expandable && !it.key()->collapsed);
    }

    m_filterCamGeneration = doc->camGeneration;
    if (m_operationFilterCombo)
        m_operationFilterCombo->setEnabled(true);
    if (m_layerTypeFilterCombo)
        m_layerTypeFilterCombo->setEnabled(true);
    syncOperationFilterCombo();
    applyFilters();

    QTreeWidgetItem* activeItem = activeNode ? itemMap.value(activeNode) : nullptr;
    if (activeItem) {
        // setCurrentItem() scrolls to the row through scrollTo(); the gate
        // keeps a plain rebuild from dragging the viewport along with it.
        // NoUpdate because the selection is synced from the document right
        // below — the default command clears and re-selects, which on a
        // multi-selection undid itself on every refresh.
        auto* tree = static_cast<LayerTreeWidget*>(m_tree);
        tree->setRevealEnabled(activeNodeChanged && !activeItem->isHidden());
        m_tree->setCurrentItem(activeItem, 0, QItemSelectionModel::NoUpdate);
        tree->setRevealEnabled(true);
    }

    // Sync multi-selection from Document to tree, but only when it differs:
    // clearSelection() plus re-selecting repaints every row, and on a reused
    // tree the selection is usually already right.
    QSet<QTreeWidgetItem*> wanted;
    for (int selIdx : doc->selectedFlatIndices) {
        if (selIdx >= 0 && selIdx < static_cast<int>(flat.size())) {
            if (auto* selItem = itemMap.value(flat[selIdx]))
                wanted.insert(selItem);
        }
    }
    // The active row stays selected even when the document's selection set is
    // empty — the ClearAndSelect that setCurrentItem() used to perform
    // guaranteed that much.
    if (wanted.isEmpty() && activeItem)
        wanted.insert(activeItem);

    const auto selected = m_tree->selectedItems();
    bool selectionMatches = selected.size() == wanted.size();
    for (auto* item : selected) {
        if (!wanted.contains(item)) {
            selectionMatches = false;
            break;
        }
    }
    if (!selectionMatches) {
        m_tree->clearSelection();
        for (auto* item : wanted)
            item->setSelected(true);
    }

    m_tree->setAnimated(animated);
    m_tree->blockSignals(false);
    m_updating = false;

    // The delegate reads visibility, locks, opacity and thumbnails straight off
    // the node, so a reused tree has to be told to repaint — none of that goes
    // through the item model.
    if (!rebuilt)
        m_tree->viewport()->update();

    updateTopBarFromActiveLayer();
    updateActiveTargetFromCurrent();

    // Bake any dirty effected/clipped-adjustment thumbnails off the UI thread.
    scheduleThumbnailBuild();
}

void LayerPanel::scheduleThumbnailBuild()
{
    if (!m_controller || !m_controller->document())
        return;
    auto* doc = m_controller->document();

    // Collect EVERY dirty pixel/shape layer thumbnail. All thumbnail baking runs
    // off the UI thread — the delegate never scales an image itself, so even a
    // huge merged layer can't freeze the panel. Text/adjustment nodes draw an
    // icon (no image bake) and are skipped.
    std::vector<int> indices;
    auto flat = doc->flatten();
    for (int i = 0; i < static_cast<int>(flat.size()); ++i) {
        auto* n = flat[i];
        if (n && n->type == LayerTreeNode::Type::Layer && n->layer
            && !n->layer->isTextLayer()
            && (n->thumbnailDirty || n->cachedThumb.isNull()))
            indices.push_back(i);
    }
    if (indices.empty())
        return;

    // One build at a time; if the tree changed while busy, rebuild once it lands.
    if (m_thumbWatcher.isRunning()) {
        m_thumbRescheduleNeeded = true;
        return;
    }

    // COW snapshot of the tree — pixel buffers are shared, safe to read on the
    // worker (a concurrent UI write detaches the original, not the snapshot).
    auto snapshot = std::make_shared<std::vector<std::unique_ptr<LayerTreeNode>>>();
    snapshot->reserve(doc->roots.size());
    for (const auto& root : doc->roots)
        snapshot->push_back(root->shallowClone());

    const quint64 token = ++m_thumbToken;
    constexpr int kThumbBakeMaxDim = 64;

    auto future = QtConcurrent::run(
        [snapshot, indices, token]() -> std::shared_ptr<ThumbBatch> {
            auto batch = std::make_shared<ThumbBatch>();
            batch->token = token;
            for (int idx : indices) {
                LayerTreeNode* n = LayerTreeNode::findByFlatIndex(*snapshot, idx);
                if (!n) continue;
                QImage thumb = n->computeEffectedThumbnail(kThumbBakeMaxDim);
                if (thumb.isNull()) {
                    // A layer with no pixels bakes to nothing, and that is the
                    // final answer rather than a failed attempt: a blank sparse
                    // layer owns no buffer at all (ImageController::newLayer).
                    // Dropping the null left thumbnailDirty set, so the same
                    // layer was re-queued on every panel refresh for a result
                    // that could never arrive. A 1×1 transparent stand-in
                    // retires it and draws as the empty cell it has always had.
                    thumb = QImage(1, 1, QImage::Format_RGBA8888);
                    thumb.fill(Qt::transparent);
                }
                batch->thumbs.insert(idx, thumb);
            }
            return batch;
        });
    m_thumbWatcher.setFuture(future);
}

void LayerPanel::onThumbnailsReady()
{
    auto batch = m_thumbWatcher.result();
    if (batch && batch->token == m_thumbToken
        && m_controller && m_controller->document()) {
        auto* doc = m_controller->document();
        auto flat = doc->flatten();
        bool any = false;
        for (auto it = batch->thumbs.constBegin(); it != batch->thumbs.constEnd(); ++it) {
            const int idx = it.key();
            if (idx < 0 || idx >= static_cast<int>(flat.size()))
                continue;
            auto* n = flat[idx];
            // Re-validate against the live tree: apply only if the node at this
            // index is still a pixel/shape layer (stale structural changes bumped
            // m_thumbToken and were discarded above).
            if (!n || n->type != LayerTreeNode::Type::Layer || !n->layer
                || n->layer->isTextLayer())
                continue;
            n->cachedThumb = it.value();
            n->thumbnailDirty = false;
            any = true;
        }
        if (any && m_tree && m_tree->viewport())
            m_tree->viewport()->update();
    }

    if (m_thumbRescheduleNeeded) {
        m_thumbRescheduleNeeded = false;
        scheduleThumbnailBuild();
    }
}

void LayerPanel::onCurrentItemChanged(QTreeWidgetItem* current, QTreeWidgetItem* previous)
{
    Q_UNUSED(previous)
    if (!m_controller) return;
    if (!current) {
        if (previous && previous->treeWidget() == m_tree && !previous->isHidden()) {
            QSignalBlocker blocker(m_tree);
            m_tree->setCurrentItem(previous);
            current = previous;
        } else {
            const auto rows = visibleLayerRows();
            if (!rows.isEmpty()) {
                QTreeWidgetItem* first = rows.first();
                QSignalBlocker blocker(m_tree);
                m_tree->setCurrentItem(first);
                current = first;
            }
        }
    }

    if (current) {
        int idx = current->data(0, Qt::UserRole).toInt();
        if (idx >= 0) {
            // Selection synced via itemSelectionChanged → setSelectedIndices
        }
    }
    updateTopBarFromActiveLayer();
    updateActiveTargetFromCurrent();
}

void LayerPanel::onVisibilityToggled(int flatIndex)
{
    if (!m_controller) return;
    auto* node = m_controller->document()->nodeAt(flatIndex);
    if (!node) return;
    m_controller->setNodeVisibility(flatIndex, !node->visible);
}

void LayerPanel::onLockToggled(int flatIndex, int)
{
    if (!m_controller) return;
    auto* node = m_controller->document()->nodeAt(flatIndex);
    if (!node) return;
    // Tree-row lock icon: master toggle. If anything is locked, clear all locks;
    // otherwise engage Lock All. Routed through the controller for one undo step.
    int newFlags = (node->lockFlags == LockNone) ? LockAll : LockNone;
    m_controller->setNodeLockFlags(flatIndex, newFlags);
    updateTopBarFromActiveLayer();
}

bool LayerPanel::hasActiveFilter() const
{
    return m_operationFilterId != kInvalidOperationId
        || m_layerTypeFilter != LayerTypeFilter::All;
}

void LayerPanel::onOperationFilterChanged(int index)
{
    if (!m_operationFilterCombo)
        return;
    const QVariant data = m_operationFilterCombo->itemData(index);
    const OperationId nextId = data.isValid()
        ? static_cast<OperationId>(data.toULongLong())
        : kInvalidOperationId;
    if (nextId == m_operationFilterId)
        return;
    m_operationFilterId = nextId;
    m_filterCollapsedGroups.clear();
    applyFilters();
}

void LayerPanel::onLayerTypeFilterChanged(int index)
{
    if (!m_layerTypeFilterCombo)
        return;
    const QVariant data = m_layerTypeFilterCombo->itemData(index);
    const LayerTypeFilter nextType = data.isValid()
        ? static_cast<LayerTypeFilter>(data.toInt())
        : LayerTypeFilter::All;
    if (nextType == m_layerTypeFilter)
        return;
    m_layerTypeFilter = nextType;
    m_filterCollapsedGroups.clear();
    applyFilters();
}

void LayerPanel::onOperationsChanged()
{
    if (!m_controller || !m_controller->document())
        return;

    const auto* doc = m_controller->document();
    m_filterCamGeneration = doc->camGeneration;

    const bool wasOpFiltered = m_operationFilterId != kInvalidOperationId;
    syncOperationFilterCombo();
    if (wasOpFiltered || m_operationFilterId != kInvalidOperationId)
        applyFilters();
    repaintRows();
}

bool LayerPanel::syncOperationFilterCombo()
{
    if (!m_operationFilterCombo)
        return false;

    std::vector<OperationFilterEntry> next;
    if (m_controller && m_controller->document()) {
        const auto& ops = m_controller->document()->operations;
        next.reserve(ops.size());
        for (const Operation& op : ops) {
            const QString identity = operations::identityLabel(op.process, op.mode);
            const QString label = op.name.isEmpty() ? identity : op.name;
            const QString tip = (label == identity)
                ? label
                : QStringLiteral("%1 (%2)").arg(label, identity);
            const QColor color = op.color.isValid()
                ? op.color
                : operationSemanticPalette(op.process, op.mode)[0];
            next.push_back(OperationFilterEntry{op.id, label, tip, color});
        }
    }

    const bool listChanged = (next != m_operationFilterEntries);
    if (listChanged) {
        m_operationFilterEntries = std::move(next);
        const QSignalBlocker blocker(m_operationFilterCombo);
        m_operationFilterCombo->clear();
        m_operationFilterCombo->addItem(
            tr("All Operations"),
            QVariant::fromValue<qulonglong>(kInvalidOperationId));
        for (const OperationFilterEntry& entry : m_operationFilterEntries) {
            const int row = m_operationFilterCombo->count();
            m_operationFilterCombo->addItem(
                operationSwatchIcon(entry.color),
                entry.label,
                QVariant::fromValue<qulonglong>(entry.id));
            m_operationFilterCombo->setItemData(row, entry.toolTip, Qt::ToolTipRole);
        }
    }

    // Re-select by OperationId so reordering or deleting another operation
    // keeps the same filter active; fall back to "All Operations" if the
    // filtered operation no longer exists.
    int targetIdx = 0;
    if (m_operationFilterId != kInvalidOperationId) {
        const int found = m_operationFilterCombo->findData(
            QVariant::fromValue<qulonglong>(m_operationFilterId));
        if (found >= 0) {
            targetIdx = found;
        } else {
            m_operationFilterId = kInvalidOperationId;
            m_filterCollapsedGroups.clear();
        }
    }
    if (m_operationFilterCombo->currentIndex() != targetIdx) {
        const QSignalBlocker blocker(m_operationFilterCombo);
        m_operationFilterCombo->setCurrentIndex(targetIdx);
    }

    return listChanged;
}

void LayerPanel::applyFilters()
{
    if (!m_tree)
        return;

    const bool animated = m_tree->isAnimated();
    m_tree->setAnimated(false);
    const QSignalBlocker blocker(m_tree);

    const Document* doc = m_controller ? m_controller->document() : nullptr;
    int filterOpIndex = -1;
    if (doc && m_operationFilterId != kInvalidOperationId) {
        const auto& ops = doc->operations;
        for (int i = 0; i < static_cast<int>(ops.size()); ++i) {
            if (ops[i].id == m_operationFilterId) {
                filterOpIndex = i;
                break;
            }
        }
    }

    const bool filterByOperation = filterOpIndex >= 0;
    const bool filterByType = m_layerTypeFilter != LayerTypeFilter::All;

    if (!doc || (!filterByOperation && !filterByType)) {
        const auto flat = doc ? doc->flatten() : std::vector<LayerTreeNode*>{};
        QTreeWidgetItemIterator it(m_tree);
        while (*it) {
            QTreeWidgetItem* item = *it;
            if (item->isHidden())
                item->setHidden(false);
            if (doc) {
                const int idx = item->data(0, Qt::UserRole).toInt();
                if (idx >= 0 && idx < static_cast<int>(flat.size())) {
                    const LayerTreeNode* node = flat[idx];
                    const bool expandable = node->type == LayerTreeNode::Type::Group
                        || node->hasAdjustmentChildren();
                    item->setExpanded(expandable && !node->collapsed);
                }
            }
            ++it;
        }
        m_tree->setAnimated(animated);
        return;
    }

    if (filterByOperation)
        m_objectOperations.sync(doc->operations, doc->camGeneration);
    const auto flat = doc->flatten();

    auto matchesOperation = [&](const LayerTreeNode* node) -> bool {
        if (!filterByOperation)
            return true;
        if (!node)
            return false;
        if (node->type == LayerTreeNode::Type::Adjustment
            || node->type == LayerTreeNode::Type::Effect)
            return false;
        const auto& nodeOps = m_objectOperations.operationsFor(*node);
        return std::find(nodeOps.begin(), nodeOps.end(), filterOpIndex) != nodeOps.end();
    };

    auto matchesLayerType = [&](const LayerTreeNode* node) -> bool {
        if (!filterByType)
            return true;
        if (!node || node->type != LayerTreeNode::Type::Layer || !node->layer)
            return false;
        switch (m_layerTypeFilter) {
        case LayerTypeFilter::All:
            return true;
        case LayerTypeFilter::Text:
            return node->layer->isTextLayer();
        case LayerTypeFilter::Image:
            return !node->layer->isTextLayer() && !node->layer->isShapeLayer();
        case LayerTypeFilter::Shape:
            return node->layer->isShapeLayer();
        }
        return false;
    };

    auto nodeMatches = [&](const LayerTreeNode* node) -> bool {
        if (!node)
            return false;
        if (node->type == LayerTreeNode::Type::Adjustment
            || node->type == LayerTreeNode::Type::Effect) {
            // Keep Single-Layer-Mode adjustment children reachable under a
            // matching host layer while hiding document-level adjustments.
            if (node->parent && node->parent->type == LayerTreeNode::Type::Layer) {
                return matchesOperation(node->parent) && matchesLayerType(node->parent);
            }
            return false;
        }
        return matchesOperation(node) && matchesLayerType(node);
    };

    // Post-order walk: keep a row visible when it satisfies every active filter
    // OR when any descendant matches, so matching layers inside a group remain
    // reachable.
    std::function<bool(QTreeWidgetItem*)> filterSubtree = [&](QTreeWidgetItem* item) -> bool {
        if (!item)
            return false;
        const int idx = item->data(0, Qt::UserRole).toInt();
        const LayerTreeNode* node =
            (idx >= 0 && idx < static_cast<int>(flat.size())) ? flat[idx] : nullptr;

        const bool selfMatches = nodeMatches(node);
        bool anyChildVisible = false;
        for (int i = 0; i < item->childCount(); ++i) {
            if (filterSubtree(item->child(i)))
                anyChildVisible = true;
        }

        const bool visible = selfMatches || anyChildVisible;
        item->setHidden(!visible);

        // Visually open ancestor groups that hold matching layers without
        // writing node->collapsed, unless the user explicitly collapsed them
        // while this filter was active.
        if (anyChildVisible && node && node->type == LayerTreeNode::Type::Group
            && !m_filterCollapsedGroups.contains(nodeToken(node))) {
            item->setExpanded(true);
        }
        return visible;
    };

    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        filterSubtree(m_tree->topLevelItem(i));

    m_tree->setAnimated(animated);
}

void LayerPanel::onLockButtonClicked(int id)
{
    if (!m_controller || !m_lockGroup) return;
    auto* doc = m_controller->document();
    if (!doc) return;
    auto* btn = m_lockGroup->button(id);
    if (!btn) return;

    // Apply the toggle to every selected layer (fallback: the active one), as a
    // single undoable step. `id` is the LockFlag bit; btn->isChecked() already
    // reflects the post-click state.
    std::vector<int> indices = doc->selectedList();
    if (indices.empty() && doc->activeFlatIndex >= 0
        && doc->activeFlatIndex < doc->flatCount())
        indices.push_back(doc->activeFlatIndex);
    if (!indices.empty())
        m_controller->setNodesLockBit(indices, id, btn->isChecked());

    updateTopBarFromActiveLayer();
}

void LayerPanel::focusLayerList()
{
    if (!m_tree)
        return;
    m_tree->setFocus(Qt::ShortcutFocusReason);
    if (!m_tree->currentItem()) {
        const auto rows = visibleLayerRows();
        if (!rows.isEmpty())
            setCurrentVisibleRow(0, false);
    }
}

QVector<QTreeWidgetItem*> LayerPanel::visibleLayerRows() const
{
    QVector<QTreeWidgetItem*> rows;
    if (!m_tree)
        return rows;

    std::function<void(QTreeWidgetItem*)> visit = [&](QTreeWidgetItem* item) {
        if (!item || item->isHidden())
            return;
        rows.append(item);
        if (!item->isExpanded())
            return;
        for (int i = 0; i < item->childCount(); ++i)
            visit(item->child(i));
    };

    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        visit(m_tree->topLevelItem(i));
    return rows;
}

int LayerPanel::currentVisibleRow(const QVector<QTreeWidgetItem*>& rows) const
{
    if (!m_tree)
        return -1;
    auto* current = m_tree->currentItem();
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i] == current)
            return i;
    }
    return -1;
}

bool LayerPanel::setCurrentVisibleRow(int row, bool extendSelection)
{
    const auto rows = visibleLayerRows();
    if (rows.isEmpty())
        return false;

    const int lastRow = static_cast<int>(rows.size()) - 1;
    row = std::clamp(row, 0, lastRow);
    auto* target = rows[row];
    if (!target)
        return false;

    const int previousRow = currentVisibleRow(rows);
    m_updating = true;
    m_tree->clearSelection();
    if (extendSelection && previousRow >= 0) {
        const int first = std::min(previousRow, row);
        const int last = std::max(previousRow, row);
        for (int i = first; i <= last; ++i)
            rows[i]->setSelected(true);
    } else {
        target->setSelected(true);
    }
    m_tree->setCurrentItem(target);
    m_tree->scrollToItem(target);
    m_updating = false;

    syncTreeSelectionToDocument();
    updateActiveTargetFromCurrent();
    return true;
}

bool LayerPanel::moveCurrentVisibleRow(int delta, bool extendSelection)
{
    const auto rows = visibleLayerRows();
    if (rows.isEmpty())
        return false;

    int row = currentVisibleRow(rows);
    if (row < 0)
        row = 0;
    return setCurrentVisibleRow(row + delta, extendSelection);
}

bool LayerPanel::syncTreeSelectionToDocument()
{
    if (!m_controller || !m_controller->document() || !m_tree)
        return false;

    std::set<int> indices;
    for (auto* item : m_tree->selectedItems()) {
        if (!item)
            continue;
        int idx = item->data(0, Qt::UserRole).toInt();
        if (idx >= 0)
            indices.insert(idx);
    }

    if (indices.empty() && m_tree->currentItem()) {
        const int idx = m_tree->currentItem()->data(0, Qt::UserRole).toInt();
        if (idx >= 0)
            indices.insert(idx);
    }

    m_updating = true;
    m_controller->setSelectedIndices(indices);
    m_updating = false;
    // The document may have narrowed what the tree asked for: a range dragged
    // across a group holds the group AND its children, and the selection
    // invariant (Document::normalizeSelection) keeps only the group. Nothing
    // on the selectionChanged path rebuilds this panel, so without pushing the
    // result back the rows would stay highlighted for objects that are no
    // longer selected.
    if (auto* doc = m_controller->document()) {
        if (doc->selectedFlatIndices != indices)
            refresh();
    }
    updateTopBarFromActiveLayer();
    updateActiveTargetFromCurrent();
    return true;
}

void LayerPanel::updateActiveTargetFromCurrent()
{
    m_activeTarget = ActiveTarget::None;
    if (!m_controller || !m_controller->document() || !m_tree)
        return;
    auto* item = m_tree->currentItem();
    if (!item)
        return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    auto* node = m_controller->document()->nodeAt(idx);
    if (!node)
        return;
    if (node->type == LayerTreeNode::Type::Adjustment) {
        m_activeTarget = ActiveTarget::Adjustment;
    } else if (node->layer) {
        m_activeTarget = ActiveTarget::Pixels;
    }
}

bool LayerPanel::eventFilter(QObject* obj, QEvent* event)
{
    if ((obj == m_tree || obj == m_tree->viewport()) && event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        const bool shift = keyEvent->modifiers() & Qt::ShiftModifier;
        const bool plain = !(keyEvent->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
        if (plain) {
            switch (keyEvent->key()) {
            case Qt::Key_Up:
                return moveCurrentVisibleRow(-1, shift);
            case Qt::Key_Down:
                return moveCurrentVisibleRow(1, shift);
            case Qt::Key_Home:
                return setCurrentVisibleRow(0, shift);
            case Qt::Key_End: {
                const auto rows = visibleLayerRows();
                return !rows.isEmpty() && setCurrentVisibleRow(rows.size() - 1, shift);
            }
            case Qt::Key_PageUp: {
                const auto rows = visibleLayerRows();
                if (rows.isEmpty())
                    return false;
                const int current = std::max(0, currentVisibleRow(rows));
                const QRect rect = m_tree->visualItemRect(rows[current]);
                const int rowHeight = std::max(1, rect.height());
                const int pageRows = std::max(1, m_tree->viewport()->height() / rowHeight - 1);
                return setCurrentVisibleRow(current - pageRows, shift);
            }
            case Qt::Key_PageDown: {
                const auto rows = visibleLayerRows();
                if (rows.isEmpty())
                    return false;
                const int current = std::max(0, currentVisibleRow(rows));
                const QRect rect = m_tree->visualItemRect(rows[current]);
                const int rowHeight = std::max(1, rect.height());
                const int pageRows = std::max(1, m_tree->viewport()->height() / rowHeight - 1);
                return setCurrentVisibleRow(current + pageRows, shift);
            }
            case Qt::Key_Left: {
                auto* item = m_tree->currentItem();
                if (item && item->isExpanded()) {
                    item->setExpanded(false);
                    return true;
                }
                if (item && item->parent()) {
                    const auto rows = visibleLayerRows();
                    const int parentRow = rows.indexOf(item->parent());
                    return parentRow >= 0 && setCurrentVisibleRow(parentRow, false);
                }
                break;
            }
            case Qt::Key_Right: {
                auto* item = m_tree->currentItem();
                if (item && item->childCount() > 0 && !item->isExpanded()) {
                    item->setExpanded(true);
                    return true;
                }
                break;
            }
            case Qt::Key_F2:
            case Qt::Key_Return:
            case Qt::Key_Enter:
                if (auto* item = m_tree->currentItem()) {
                    m_tree->editItem(item, 0);
                    return true;
                }
                break;
            default:
                break;
            }
        }
        if (keyEvent->key() == Qt::Key_Delete || keyEvent->key() == Qt::Key_Backspace) {
            if (m_controller)
                m_controller->removeSelectedNodes();
            return true;
        }
    }
    if (obj == m_tree->viewport() && event->type() == QEvent::MouseButtonPress) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            if (auto* item = m_tree->itemAt(mouseEvent->pos())) {
                const int index = item->data(0, Qt::UserRole).toInt();
                if (index >= 0)
                    emit layerClicked(index);
            }
        }
        // Alt+click on the line BETWEEN two rows creates or releases the
        // clipping mask of the upper one — the gesture this kind of editor
        // established. The band covers both sides of the line so it does not
        // need pixel-hunting, and it is only a few pixels tall: every other hit
        // area in the row (eye, thumbnail, lock, fx) is vertically centred and
        // well clear of it, so an Alt+click on those still reaches the delegate
        // (solo visibility) untouched.
        static constexpr int kClipBoundaryBand = 4;
        if (m_controller && mouseEvent->button() == Qt::LeftButton
            && (mouseEvent->modifiers() & Qt::AltModifier)) {
            const QPoint pos = mouseEvent->pos();
            QTreeWidgetItem* upper = nullptr;
            if (auto* item = m_tree->itemAt(pos)) {
                const QRect rect = m_tree->visualItemRect(item);
                if (pos.y() >= rect.bottom() - kClipBoundaryBand) {
                    upper = item;                        // the line below this row
                } else if (pos.y() <= rect.top() + kClipBoundaryBand) {
                    // The line above it, but only when the row there is a
                    // SIBLING: across a container boundary (a group's last child
                    // above a root-level layer) "the layer below" is in another
                    // container, so the gesture has no unambiguous meaning.
                    auto* above = m_tree->itemAbove(item);
                    if (above && above->parent() == item->parent())
                        upper = above;
                }
            }
            if (upper) {
                // layerChanged/imageChanged from the controller refresh the panel
                // and the canvas, so there is nothing to do here but consume the
                // click (it would otherwise also re-select a row).
                m_controller->toggleClippingMask(
                    {upper->data(0, Qt::UserRole).toInt()});
                return true;
            }
        }
    }
    if (obj == m_tree->viewport() && event->type() == QEvent::MouseButtonDblClick) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        const QModelIndex index = m_tree->indexAt(mouseEvent->pos());
        if (!index.isValid())
            return false;

        auto* delegate = qobject_cast<LayerItemDelegate*>(m_tree->itemDelegate());
        if (!delegate)
            return false;

        QStyleOptionViewItem option;
        option.rect = m_tree->visualRect(index);
        option.widget = m_tree->viewport();

        // Double-click on a Smart Object's thumbnail opens its contents
        // (emits smartObjectThumbDoubleClicked → smartObjectEditRequested).
        // Same reason this is handled here as the two cases above.
        if (delegate->handleSmartObjectThumbDoubleClick(option, index, mouseEvent->pos()) >= 0)
            return true;

        // A row double click is the explicit transition from selection to
        // content editing for vector objects. Consume it before QTreeWidget's
        // default label editor opens; F2 remains the unambiguous rename gesture.
        const int flatIndex = index.data(Qt::UserRole).toInt();
        auto* node = m_controller && m_controller->document()
            ? m_controller->document()->nodeAt(flatIndex) : nullptr;
        if (node && node->layer
            && delegate->isContentEditHit(option, index, mouseEvent->pos())) {
            if (node->layer->isTextLayer() || node->layer->isShapeLayer()) {
                emit objectEditRequested(flatIndex);
                return true;
            }
            // For an image the same gesture means "prepare this for
            // engraving": it is the editing surface a raster object has.
            if (node->layer->hasDirectlyEditablePixels()
                && !node->baseRenderImageSize().isEmpty()) {
                emit imagePrepareRequested(flatIndex);
                return true;
            }
        }

        if (!delegate->labelRect(option, index).contains(mouseEvent->pos()))
            return true;
    }
    if (obj == m_tree->viewport() && event->type() == QEvent::Drop) {
        // Consuming the drop keeps QAbstractItemView::dropEvent from running,
        // and with it the state reset it performs — see endDragState(). Do it
        // first so every exit below is covered. The event is consumed on all of
        // them too: the native InternalMove would reshuffle rows behind the
        // document's back, and the next refresh() would silently undo it.
        auto* tree = static_cast<LayerTreeWidget*>(m_tree);
        tree->endDragState();

        if (!m_controller || !m_controller->document()) return true;

        auto* srcItem = m_tree->currentItem();
        if (!srcItem) return true;

        int srcIdx = srcItem->data(0, Qt::UserRole).toInt();
        auto* doc = m_controller->document();
        if (!doc) return true;

        auto* dropEvent = static_cast<QDropEvent*>(event);
        auto* targetItem = m_tree->itemAt(dropEvent->position().toPoint());

        auto isAncestor = [](LayerTreeNode* maybeAncestor,
                             LayerTreeNode* child) -> bool {
            for (auto* p = child; p; p = p->parent) {
                if (p == maybeAncestor)
                    return true;
            }
            return false;
        };

        auto findFlatIndex = [doc](LayerTreeNode* target) -> int {
            if (!doc || !target) return -1;
            auto now = doc->flatten();
            for (int i = 0; i < static_cast<int>(now.size()); ++i) {
                if (now[i] == target)
                    return i;
            }
            return -1;
        };

        // Build dragged set from selection if source item belongs to it,
        // otherwise drag only the current source item.
        std::vector<LayerTreeNode*> draggedNodes;
        {
            const bool srcSelected = srcItem->isSelected();
            auto flat = doc->flatten();
            std::set<LayerTreeNode*> uniq;

            if (srcSelected) {
                for (auto* selectedItem : m_tree->selectedItems()) {
                    if (!selectedItem) continue;
                    const int idx = selectedItem->data(0, Qt::UserRole).toInt();
                    if (idx < 0 || idx >= static_cast<int>(flat.size())) continue;
                    auto* candidate = flat[idx];
                    if (candidate)
                        uniq.insert(candidate);
                }
            } else {
                if (srcIdx >= 0 && srcIdx < static_cast<int>(flat.size()))
                    uniq.insert(flat[srcIdx]);
            }

            // Normalize: if parent is selected, skip selected descendants.
            for (auto* n : uniq) {
                bool descendantOfSelected = false;
                for (auto* p = n ? n->parent : nullptr; p; p = p->parent) {
                    if (uniq.count(p) > 0) {
                        descendantOfSelected = true;
                        break;
                    }
                }
                if (!descendantOfSelected)
                    draggedNodes.push_back(n);
            }
        }

        auto sortByFlat = [&]() {
            std::sort(draggedNodes.begin(), draggedNodes.end(),
                      [&](LayerTreeNode* a, LayerTreeNode* b) {
                          return findFlatIndex(a) < findFlatIndex(b);
                      });
        };
        sortByFlat();

        // Dragging more than one object is ONE action, so it has to be one
        // history entry: reorderNode()/moveNodeIntoGroup() each push their own,
        // which would make undoing a four-object drag four Ctrl+Z through
        // documents the user never saw. The multi-node controller entry points
        // do the whole move inside a single LayerTreeStateCommand.
        //
        // Adjustments stay on the per-node path: where an adjustment lands
        // decides its MODE (document stack vs nested under a layer) and its
        // mask space with it, and reorderNode() is what rebinds that.
        const bool dragHasAdjustment = std::any_of(
            draggedNodes.begin(), draggedNodes.end(),
            [](LayerTreeNode* n) { return n && n->isAdjustmentLayer(); });
        const bool batchDrag = draggedNodes.size() > 1 && !dragHasAdjustment;

        auto reorderMany = [&](int targetIndex) {
            if (draggedNodes.empty()) return;
            targetIndex = std::clamp(targetIndex, 0, doc->flatCount());
            if (batchDrag) {
                m_controller->reorderSelectedNodesTo(targetIndex);
                return;
            }
            for (auto* movingNode : draggedNodes) {
                const int movingIdx = findFlatIndex(movingNode);
                if (movingIdx < 0) continue;

                // Pass the raw target to reorderNode — it applies its own
                // internal adjustment for removal (toFlat-1 when moving down).
                // Do NOT pre-adjust here or the two corrections would compound.
                int insertAt = std::clamp(targetIndex, 0, doc->flatCount());

                m_controller->reorderNode(movingIdx, insertAt);
                targetIndex = insertAt + 1;
            }
        };

        // A single dragged adjustment is special-cased: dropping it ON a
        // compatible leaf layer engages Single Layer Mode; dropping it onto a
        // stack gap or a group returns it to Normal Mode.
        LayerTreeNode* draggedAdjustment =
            (draggedNodes.size() == 1 && draggedNodes.front()
             && draggedNodes.front()->isAdjustmentLayer())
                ? draggedNodes.front() : nullptr;

        if (targetItem) {
            QRect itemRect = m_tree->visualItemRect(targetItem);
            QPoint pt = dropEvent->position().toPoint();
            int relY = pt.y() - itemRect.top();
            int itemH = std::max(1, itemRect.height());
            bool topZone = relY < itemH / 4;
            bool onItem = (relY >= itemH / 4 && relY <= itemH * 3 / 4);
            bool bottomZone = relY > itemH * 3 / 4;

            int dstIdx = targetItem->data(0, Qt::UserRole).toInt();
            auto* dstNode = doc->nodeAt(dstIdx);

            auto isCompatibleAdjTarget = [](const LayerTreeNode* n) {
                return n && n->type == LayerTreeNode::Type::Layer && n->layer;
            };

            if (draggedAdjustment && onItem && isCompatibleAdjTarget(dstNode)
                && dstNode != draggedAdjustment) {
                // Single Layer Mode: nest under the compatible layer.
                const int adjIdx = findFlatIndex(draggedAdjustment);
                const int tgtIdx = findFlatIndex(dstNode);
                if (adjIdx >= 0 && tgtIdx >= 0)
                    m_controller->moveAdjustmentToLayer(adjIdx, tgtIdx);
            } else if (draggedAdjustment
                       && draggedAdjustment->parent
                       && draggedAdjustment->parent->type == LayerTreeNode::Type::Layer) {
                // Currently nested; a drop into a stack gap returns it to the
                // Normal-Mode stack.
                int targetIndex = dstIdx;
                if (bottomZone)
                    targetIndex = dstIdx + 1;
                const int adjIdx = findFlatIndex(draggedAdjustment);
                if (adjIdx >= 0)
                    m_controller->moveAdjustmentToStack(adjIdx, targetIndex);
            } else if (onItem && dstNode && dstNode->type == LayerTreeNode::Type::Group) {
                if (batchDrag) {
                    // Rejects the cycles and the locked destination itself,
                    // and keeps the moved objects selected afterwards.
                    m_controller->moveSelectedNodesToParent(findFlatIndex(dstNode));
                } else {
                    for (auto* movingNode : draggedNodes) {
                        if (!movingNode || movingNode == dstNode) continue;
                        if (isAncestor(movingNode, dstNode)) continue;
                        const int movingIdx = findFlatIndex(movingNode);
                        const int groupIdx = findFlatIndex(dstNode);
                        if (movingIdx < 0 || groupIdx < 0 || movingIdx == groupIdx)
                            continue;
                        m_controller->moveNodeIntoGroup(movingIdx, groupIdx);
                    }
                }
            } else {
                int targetIndex = dstIdx;
                if (bottomZone)
                    targetIndex = dstIdx + 1;
                else if (topZone)
                    targetIndex = dstIdx;
                reorderMany(targetIndex);
            }
        } else {
            reorderMany(doc->flatCount());
        }

        refresh();
        return true;
    }
    return QWidget::eventFilter(obj, event);
}

void LayerPanel::updateTopBarFromActiveLayer()
{
    // Fill belongs to the node types that have content of their own to fade —
    // a Layer and an Adjustment (LayerTreeNode::hasFillOpacity) — so "no layer"
    // and "a group" both leave the control showing the neutral 100% and
    // unavailable, rather than a value nothing would read. setEnabled (not
    // setReadOnly) so the theme's disabled state shows it is unavailable
    // instead of silently ignoring the drag.
    auto showFill = [this](bool available, float value) {
        if (!m_fillSlider) return;
        m_fillSlider->blockSignals(true);
        m_fillSlider->setValue(available
            ? static_cast<int>(std::lround(value * 100.0f)) : 100);
        m_fillSlider->blockSignals(false);
        m_fillSlider->setEnabled(available);
    };

    if (!m_controller || !m_controller->document()) {
        showFill(false, 1.0f);
        return;
    }

    auto* doc = m_controller->document();
    int active = doc->activeFlatIndex;
    if (active < 0 || active >= doc->flatCount()) {
        showFill(false, 1.0f);
        return;
    }

    auto* node = doc->nodeAt(active);
    if (!node) return;

    showFill(node->hasFillOpacity(), node->fillOpacity);

    if (!m_lockGroup)
        return;

    // Lock buttons reflect the folded lock state of the selection. A partial
    // lock reads as checked whenever Lock All is set (it implies all three), and
    // the three partial buttons are disabled while the active layer is fully
    // locked so the master/partial relationship stays unambiguous. In a
    // multi-selection a button is checked only when *every* selected layer
    // satisfies it (mixed → unchecked).
    std::vector<int> sel = doc->selectedList();
    if (sel.empty()) sel.push_back(active);
    const bool activeFullyLocked = node->isFullyLocked();
    auto allSelected = [&](bool (LayerTreeNode::*pred)() const) {
        if (sel.empty()) return false;
        for (int idx : sel) {
            auto* n = doc->nodeAt(idx);
            if (!n || !(n->*pred)()) return false;
        }
        return true;
    };
    // A lock imposed by an enclosing group is NOT the node's own state, and
    // the toggle must not pretend otherwise: the predicates above fold in
    // ancestors (that is what makes a locked group actually protect its
    // contents), so a toggle whose bit comes from an ancestor reads as checked
    // but is disabled — clicking it would write a flag on the child that
    // changes nothing while the group stays locked.
    const int inheritedLocks = node->inheritedLockFlags();
    const bool inheritedAll = (inheritedLocks & LockAll) != 0;
    for (auto* btn : m_lockGroup->buttons()) {
        int flag = btn->property("lockFlag").toInt();
        bool checked = false;
        switch (flag) {
        case LockTransparent: checked = allSelected(&LayerTreeNode::isTransparencyLocked); break;
        case LockImage:       checked = allSelected(&LayerTreeNode::isPixelEditingLocked); break;
        case LockPosition:    checked = allSelected(&LayerTreeNode::isPositionLocked); break;
        case LockAll:         checked = allSelected(&LayerTreeNode::isFullyLocked); break;
        default: break;
        }
        const bool fromAncestor = inheritedAll || (inheritedLocks & flag) != 0;
        btn->blockSignals(true);
        btn->setChecked(checked);
        btn->setEnabled(!fromAncestor
                        && (flag == LockAll ? true : !activeFullyLocked));
        if (fromAncestor)
            btn->setToolTip(tr("Locked by a parent group"));
        else
            btn->setToolTip(QString());
        btn->blockSignals(false);
    }
}
