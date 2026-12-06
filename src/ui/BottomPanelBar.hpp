#pragma once

#include <QWidget>

class BottomPanelTabButton;

enum class BottomPanelType {
    None,
    OperationFlow,
    Machine,
    Console
};

class BottomPanelBar final : public QWidget {
    Q_OBJECT

public:
    explicit BottomPanelBar(QWidget* parent = nullptr);

    BottomPanelType activePanel() const { return m_activePanel; }
    void setActivePanel(BottomPanelType panel);
    void setOperationCount(int count);
    void setMachineConnected(bool connected);
    void setConsoleErrorCount(int count);

signals:
    void panelRequested(BottomPanelType panel);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void applyTheme();

    BottomPanelType m_activePanel = BottomPanelType::None;
    BottomPanelTabButton* m_operationFlowTab = nullptr;
    BottomPanelTabButton* m_machineTab = nullptr;
    BottomPanelTabButton* m_consoleTab = nullptr;
};
