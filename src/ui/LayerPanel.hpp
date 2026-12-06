#pragma once

#include "core/ObjectOperationIndex.hpp"

#include <QWidget>
#include <QColor>
#include <QVector>
#include <QStringList>
#include <QHash>
#include <QSet>
#include <QImage>
#include <QFutureWatcher>
#include <cstdint>
#include <memory>
#include <vector>

class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;
class QComboBox;
class QButtonGroup;

class ScrubbableValueInput;
class ImageController;
class LayerItemDelegate;
class LayerTreeNode;

// Smart Object commands offered by the layer context menu. The panel only
// reports WHICH one was chosen — running them needs file dialogs and tab
// management, which belong to MainWindow, and every one maps to the same action
// the Layer ▸ Smart Objects menu uses. At file scope (not nested) so MainWindow
// can forward-declare it rather than include this header.
enum class LayerSmartObjectCommand {
    Convert,
    ViaCopy,
    EditContents,
    ReplaceContents,
    RelinkToFile,
    UpdateModified,
    ConvertToLinked,
    EmbedLinked,
    Rasterize,
};

class LayerPanel : public QWidget {
    Q_OBJECT

public:
    explicit LayerPanel(QWidget* parent = nullptr);

    void setController(ImageController* ctrl);
    void refresh();
    // Repaints the rows without rebuilding them — what an operation edit needs,
    // since it changes a row's chips and nothing about the tree's structure.
    void repaintRows();
    void focusLayerList();

signals:
    void activeLayerChanged(int index);
    // Selection and content editing are deliberately separate gestures.
    void layerClicked(int index);
    void objectEditRequested(int index);
    // A pixel layer's row was double-clicked: the equivalent transition for an
    // image is opening Prepare Image for Engraving, not a geometry editor.
    void imagePrepareRequested(int index);
    void smartObjectCommandRequested(int index, LayerSmartObjectCommand command);
    void addLayerRequested();
    void removeLayerRequested(int index);
    void grayscaleViewRequested(bool enabled);
    void layerStylesRequested(int index);
    void aiUpscaleRequested(int index);
    // The thumbnail of a Smart Object was double-clicked. MainWindow opens (or
    // reactivates) the tab that edits the document it references.
    void smartObjectEditRequested(int index);

private slots:
    void onCurrentItemChanged(QTreeWidgetItem* current, QTreeWidgetItem* previous);
    void onVisibilityToggled(int layerIndex);
    void onLockToggled(int layerIndex, int lockFlag);
    void onOperationFilterChanged(int index);
    void onLayerTypeFilterChanged(int index);
    void onOperationsChanged();
    void onLockButtonClicked(int id);

private:
    enum class ActiveTarget {
        None,
        Pixels,
        Mask,
        Adjustment,
        Effects
    };

    enum class LayerTypeFilter {
        All = 0,
        Text,
        Image,
        Shape
    };

    struct OperationFilterEntry {
        OperationId id = kInvalidOperationId;
        QString label;
        QString toolTip;
        QColor color;
        bool operator==(const OperationFilterEntry& other) const = default;
    };

    void updateTopBarFromActiveLayer();
    bool hasActiveFilter() const;
    bool syncOperationFilterCombo();
    void applyFilters();
    void applyTheme();
    QVector<QTreeWidgetItem*> visibleLayerRows() const;
    int currentVisibleRow(const QVector<QTreeWidgetItem*>& rows) const;
    bool setCurrentVisibleRow(int row, bool extendSelection);
    bool moveCurrentVisibleRow(int delta, bool extendSelection);
    bool syncTreeSelectionToDocument();
    // Brings the rows in line with `flat`, reusing them in place when the tree
    // still mirrors the document and rebuilding only when the structure really
    // changed. Fills `itemMap` either way; returns true if it rebuilt.
    bool syncRows(const std::vector<LayerTreeNode*>& flat,
                  QHash<LayerTreeNode*, QTreeWidgetItem*>& itemMap);
    void updateActiveTargetFromCurrent();
    bool eventFilter(QObject* obj, QEvent* event) override;

    // Off-thread thumbnail baking. A Single-Layer-Mode (clipped-adjustment) or
    // styled layer thumbnail goes through computeEffectedImage() — a full-res CPU
    // bake. Doing it synchronously on settle froze the UI; instead LayerPanel
    // snapshots the tree (COW) and bakes the dirty effected thumbnails on a worker
    // thread, applying the results when ready. The delegate never bakes these.
    struct ThumbBatch {
        quint64 token = 0;
        QHash<int, QImage> thumbs; // flatIndex -> thumbnail
    };
    void scheduleThumbnailBuild();
    void onThumbnailsReady();

    ImageController* m_controller = nullptr;

    QComboBox* m_operationFilterCombo = nullptr;
    OperationId m_operationFilterId = kInvalidOperationId;
    std::vector<OperationFilterEntry> m_operationFilterEntries;
    std::uint64_t m_filterCamGeneration = ~0ull;
    QComboBox* m_layerTypeFilterCombo = nullptr;
    LayerTypeFilter m_layerTypeFilter = LayerTypeFilter::All;
    // Groups the user explicitly collapsed while a filter is active, so
    // subsequent refreshes respect that gesture until the filter changes.
    QSet<quintptr> m_filterCollapsedGroups;
    objops::Index m_objectOperations;
    // Fill Opacity — drives the node's own content instead of its finished
    // result (LayerTreeNode::fillOpacity): a layer's pixels, or an
    // adjustment's contribution to the composite. Disabled while a Group is
    // active: a group has no Fill of its own.
    ScrubbableValueInput* m_fillSlider = nullptr;
    QButtonGroup* m_lockGroup = nullptr;

    QWidget* m_topBar = nullptr;
    QWidget* m_filterRow = nullptr;
    QWidget* m_lockRow = nullptr;
    QWidget* m_actionBar = nullptr;
    QTreeWidget* m_tree = nullptr;
    LayerItemDelegate* m_delegate = nullptr;

    QPushButton* m_groupBtn = nullptr;
    QPushButton* m_adjustBtn = nullptr;
    QPushButton* m_removeBtn = nullptr;
    QPushButton* m_dupBtn = nullptr;
    QPushButton* m_maskBtn = nullptr;

    bool m_updating = false;
    // While an adjustment slider/curve is being dragged, skip the per-frame
    // refresh() (tree rebuild + thumbnail recompute). The layer thumbnail of a
    // Single-Layer-Mode layer goes through computeEffectedImage() — a full-res
    // CPU bake — and rebuilding it every live frame on the GUI thread stalls the
    // canvas drag. The structure can't change mid-drag, so the panel just holds
    // its last frame; one refresh() runs when the live edit ends.
    bool m_adjustmentLiveEdit = false;
    ActiveTarget m_activeTarget = ActiveTarget::None;
    // Identity of the node that was active on the last refresh(), so the panel
    // can tell a real active-layer change from the many redundant
    // activeLayerChanged emissions. Only a real change reveals the layer
    // (opens the groups hiding it) and scrolls to it. Opaque token: compared,
    // never dereferenced — the node it named may already be deleted.
    quintptr m_lastActiveNode = 0;

    QFutureWatcher<std::shared_ptr<ThumbBatch>> m_thumbWatcher;
    quint64 m_thumbToken = 0;
    bool m_thumbRescheduleNeeded = false;
};
