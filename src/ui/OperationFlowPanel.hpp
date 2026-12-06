#pragma once

#include "operations/Operation.hpp"

#include <QWidget>
#include <cstdint>
#include <limits>
#include <vector>

class QLabel;
class QHBoxLayout;
class QMenu;
class QScrollArea;
class QTimer;
class QToolButton;
class OperationCard;

class OperationFlowPanel : public QWidget {
    Q_OBJECT

public:
    explicit OperationFlowPanel(QWidget* parent = nullptr);

    void refresh(const std::vector<Operation>& operations, std::uint64_t camGeneration);
    void setSelectedMaterial(std::uint64_t materialId);
    std::uint64_t selectedMaterialId() const { return m_materialId; }
    void setActionAvailability(bool frameEnabled, bool burnEnabled);
    QSize sizeHint() const override;

signals:
    void selectMaterialRequested();
    void createOperationRequested(OperationProcess process, OperationMode mode);
    void deleteOperationRequested(OperationId id);
    void moveOperationRequested(int fromIndex, int toIndex);
    void assignSelectedObjectsRequested(OperationId id);
    void enabledToggled(OperationId id, bool enabled);
    void paramsChanged(OperationId id, const OperationParams& params);
    void modeChanged(OperationId id, OperationMode mode);
    void prepareImageRequested(OperationId id);
    void settingsRequested(OperationId id);
    // "Add Operation -> From preset...": create a brand-new Operation from a
    // picked OperationPreset. Never touches an existing one -- there is no
    // "apply a preset onto this card" behaviour; feat-preset-manager.md §5
    // only ever has a preset selection create something.
    void createOperationFromPresetRequested();
    // "Add Operation -> From flow preset...": instantiate every step of a
    // picked OperationFlowPreset as new Operations, in order.
    void applyFlowPresetRequested();
    // "Save as Flow Preset...": the current chain, as it stands now, saved
    // as a reusable OperationFlowPreset for this machine.
    void saveFlowAsPresetRequested();
    void frameRequested();
    void previewRequested();
    void burnRequested();
    void closeRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void setupUi();
    QMenu* buildOperationMenu(QWidget* parent);
    void rebuildCards();
    // Same cards, new sequence: the strip is re-laid-out from the existing
    // widgets instead of destroying and rebuilding them, so a reorder keeps
    // every card's own state (and costs one layout pass).
    void reorderCards();
    void updateSelection();
    void updateMaterialSelector();
    void applyTheme();

    // ── Card reorder drag (the card order IS the execution order) ──
    int cardIndexOf(OperationId id) const;
    // The insertion gap the cursor is over, 0..cardCount, left to right.
    int dropGapAt(int stripX) const;
    void updateDropFeedback(const QPoint& stripPosition);
    void hideDropIndicator();
    void updateAutoScroll(const QPoint& stripPosition);

    std::vector<Operation> m_operations;
    std::vector<OperationCard*> m_cards;
    std::uint64_t m_camGeneration = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t m_materialId = 0;
    OperationId m_selectedId = kInvalidOperationId;

    QLabel* m_summaryLabel = nullptr;
    QWidget* m_materialSwatch = nullptr;
    QLabel* m_materialNameLabel = nullptr;
    QToolButton* m_materialSelectButton = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_stripContent = nullptr;
    QHBoxLayout* m_stripLayout = nullptr;
    QWidget* m_dropIndicator = nullptr;
    QTimer* m_autoScrollTimer = nullptr;
    int m_autoScrollStep = 0;
    OperationId m_draggedId = kInvalidOperationId;
    QToolButton* m_addButton = nullptr;
    QToolButton* m_deleteButton = nullptr;
    QToolButton* m_frameButton = nullptr;
    QToolButton* m_burnButton = nullptr;
};
