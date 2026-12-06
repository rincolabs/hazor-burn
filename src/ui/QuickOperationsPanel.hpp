#pragma once

#include "operations/Operation.hpp"

#include <QWidget>

#include <optional>
#include <utility>

class Document;
class QLabel;
class QMenu;
class QScrollArea;
class QToolButton;
class QVBoxLayout;

class QuickOperationsPanel final : public QWidget {
    Q_OBJECT

public:
    explicit QuickOperationsPanel(Document* document, QWidget* parent = nullptr);

    void refresh();

signals:
    void assignmentToggled(OperationId operationId, bool assigned);
    // Same three ways to add an operation the Operation Flow panel's own Add
    // button offers (OperationFlowPanel::buildOperationMenu) -- so a new
    // operation can be started without first opening that panel.
    void createOperationRequested(OperationProcess process, OperationMode mode);
    void createOperationFromPresetRequested();
    void applyFlowPresetRequested();

private:
    void setupUi();
    void clearOperations();
    void applyTheme();
    QMenu* buildAddMenu(QWidget* parent, bool allowVector, bool allowImage);
    void syncAddMenu(bool allowVector, bool allowImage);

    Document* m_document = nullptr;
    QWidget* m_layerBadge = nullptr;
    QLabel* m_layerGlyph = nullptr;
    QLabel* m_assignmentCount = nullptr;
    QWidget* m_divider = nullptr;
    QScrollArea* m_scrollArea = nullptr;
    QWidget* m_listContent = nullptr;
    QVBoxLayout* m_listLayout = nullptr;
    // Kept at the end of the list, but only while something is selected
    // (see refresh()) -- creating an operation with nothing to assign it to
    // would leave it listed nowhere in this panel, which reads as broken.
    QToolButton* m_addButton = nullptr;
    std::optional<std::pair<bool, bool>> m_addMenuProfile;
};
