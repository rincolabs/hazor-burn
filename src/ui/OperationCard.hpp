#pragma once

#include "operations/Operation.hpp"

#include <QFrame>
#include <QPoint>

class AppComboBox;
class QAbstractButton;
class QLabel;
class QMimeData;
class QToolButton;
class ScrubbableValueInput;
class ToggleSwitch;

class OperationCard : public QFrame {
    Q_OBJECT

public:
    explicit OperationCard(QWidget* parent = nullptr);

    void setOperation(const Operation& operation);
    OperationId operationId() const { return m_operation.id; }
    void setSelected(bool selected);
    void setOrderActionAvailability(bool canMoveEarlier, bool canMoveLater);

    // The payload of a card reorder drag: the dragged OperationId, as
    // decimal text. OperationFlowPanel is the matching drop target.
    static QString dragMimeType();
    static OperationId draggedOperationId(const QMimeData* mime);

signals:
    void selected(OperationId id);
    void assignSelectedObjectsRequested(OperationId id);
    void moveEarlierRequested(OperationId id);
    void moveLaterRequested(OperationId id);
    void deleteRequested(OperationId id);
    void enabledToggled(OperationId id, bool enabled);
    void paramsChanged(OperationId id, const OperationParams& params);
    // The Mode field. Separate from paramsChanged because the mode is the
    // operation's identity, not one of its numbers: it re-picks the identity
    // colour and changes which generator runs.
    void modeChanged(OperationId id, OperationMode mode);
    // Open Prepare Image for Engraving for this operation's image objects.
    // The preparation belongs to the OBJECT (D1), so the card only asks.
    void prepareImageRequested(OperationId id);
    // Open the full Operation Settings dialog for this operation.
    void settingsRequested(OperationId id);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void setupUi();
    void applyTheme();
    void emitEditedParams();
    void showContextMenu(const QPoint& globalPosition);
    void armDrag(const QPoint& cardPosition);
    bool dragThresholdPassed(const QPoint& cardPosition) const;
    void beginReorderDrag();

    Operation m_operation;
    bool m_selected = false;
    bool m_updating = false;
    bool m_canMoveEarlier = false;
    bool m_canMoveLater = false;
    // Where the press that may become a reorder drag landed, in card
    // coordinates, so the drag pixmap keeps the grab point under the cursor.
    QPoint m_pressPosition;
    bool m_dragArmed = false;

    QFrame* m_swatch = nullptr;
    QToolButton* m_nameButton = nullptr;
    QAbstractButton* m_settingsButton = nullptr;
    ToggleSwitch* m_enabledToggle = nullptr;
    QLabel* m_typeLabel = nullptr;
    QLabel* m_objectsLabel = nullptr;
    AppComboBox* m_modeCombo = nullptr;
    AppComboBox* m_scanCombo = nullptr;
    QWidget* m_scanField = nullptr;
    ScrubbableValueInput* m_overscanInput = nullptr;
    QWidget* m_overscanField = nullptr;
    ScrubbableValueInput* m_maxPowerInput = nullptr;
    ScrubbableValueInput* m_minPowerInput = nullptr;
    QWidget* m_minPowerField = nullptr;
    ScrubbableValueInput* m_speedInput = nullptr;
    ScrubbableValueInput* m_passesInput = nullptr;
    ScrubbableValueInput* m_intervalInput = nullptr;
    QWidget* m_intervalField = nullptr;
    QWidget* m_airAssistIcon = nullptr;
    QLabel* m_airAssistLabel = nullptr;
    ToggleSwitch* m_airAssistToggle = nullptr;
};
