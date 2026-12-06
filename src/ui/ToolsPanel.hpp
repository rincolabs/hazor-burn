#pragma once

#include <QWidget>
#include <QIcon>
#include <QString>
#include <QVector>

class QToolButton;
class ColorEngine;
class ColorSwapWidget;
class QButtonGroup;
class QMenu;

class ToolsPanel : public QWidget {
    Q_OBJECT

public:
    // Skew is a UI-only sub-tool of the Move button (flyout): it reuses the Move
    // canvas tool and only swaps the options-bar page to expose Distort/Perspective.
    // Cross-cast with CanvasView::Tool (MainWindow::onToolSelected casts one to
    // the other), so the two enums are ONE numbering and change together.
    enum ToolId { Move = 0, Select = 1, Zoom = 2, Hand = 3, Text = 4, Crop = 5, FillBucket = 6, Eyedropper = 7, Shape = 8, Gradient = 9, Skew = 10, Pen = 11, Node = 12, Measure = 13, GoToPosition = 14 };

    static constexpr int kPanelWidth = 46;

    explicit ToolsPanel(ColorEngine* colorEngine, QWidget* parent = nullptr);

    void setActiveTool(int tool);
    void setActiveShapeType(int shapeType);
    void setActiveSubTool(int tool, int subTool);
    int activeSubToolForTool(int tool) const;
    QVector<int> activeSubToolsForTool(int tool) const;

signals:
    void toolSelected(int tool);
    void shapeToolSelected(int shapeType);
    void toolGroupActivated(int tool, const QString& groupId, int activeSubTool, const QVector<int>& subTools);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct ToolDef {
        int id = -1;
        QString name;
        QString shortcut;
        QIcon icon;
        QString shortcutId;
    };

    struct ToolGroup {
        QString id;
        int hostTool = -1;
        int activeSubTool = -1;
        QVector<ToolDef> tools;
        QToolButton* button = nullptr;
        QMenu* menu = nullptr;
    };

    void activateToolButton(int buttonId);
    void activateToolGroup(int groupIndex);
    void selectSubTool(int groupIndex, int subTool);
    void showGroupMenu(int groupIndex);
    void applyTheme();
    void refreshToolGroupMenuStyles();
    void refreshGroupButton(int groupIndex);
    int groupIndexForTool(int tool) const;
    int groupIndexForSubTool(int tool, int subTool) const;
    QVector<int> subToolsForGroup(int groupIndex) const;

    QVector<QToolButton*> m_buttons;
    QVector<QToolButton*> m_shapeButtons;
    QVector<ToolGroup> m_toolGroups;
    QVector<int> m_activeGroupForTool;
    int m_activeShapeType = 0;
    QButtonGroup* m_group = nullptr;
    ColorSwapWidget* m_colorSwapWidget = nullptr;
};
