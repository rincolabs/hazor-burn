#pragma once

#include <QDialog>

class QListWidget;
class QStackedWidget;
class QPushButton;
class QFrame;
class GeneralSettingsPage;
class ColorSettingsPage;
class ShortcutSettingsPage;
class RulerGuideSettingsPage;
class OptimizationSettingsPage;
class AgentConfigWidget;
class McpSettingsPage;
class AgentPresetManager;
class LLMClient;

class AppSettingsDialog : public QDialog
{
    Q_OBJECT
public:
    // Values match the actual sidebar/page order built in setupUi().
    // Color Management, AI Agent, and MCP Server are implemented but currently
    // hidden from the sidebar, so they have no slot here until re-exposed.
    enum PageIndex {
        PageAIAgent = -1,
        PageMcpServer = -1,
        PageGeneral = 0,
        PageKeyboardShortcuts = 1,
        PageInterface = 2,
        PageOptimization = 3,
        PageCount
    };

    explicit AppSettingsDialog(int initialPage = PageGeneral,
                               AgentPresetManager* presetMgr = nullptr,
                               LLMClient* client = nullptr,
                               QWidget* parent = nullptr);

    int selectedPage() const;
    // Switches to `page` on an already-open dialog. Needed because Settings is
    // modeless now: a second "Snap Settings..." while it is open should land on
    // that page instead of just raising whatever was showing.
    void setCurrentPage(int page);
    void reject() override;

private slots:
    void onPageSelected(int row);
    void onAccept();
    void onCancel();

private:
    void setupUi();
    void applyStyleSheet();
    bool confirmAgentPendingChanges();

    QListWidget* m_sidebar = nullptr;
    QStackedWidget* m_pages = nullptr;
    QPushButton* m_acceptBtn = nullptr;
    QPushButton* m_cancelBtn = nullptr;
    QWidget* m_btnBar = nullptr;
    QFrame* m_separator = nullptr;

    GeneralSettingsPage* m_generalPage = nullptr;
    ColorSettingsPage* m_colorSettingsPage = nullptr;
    ShortcutSettingsPage* m_shortcutPage = nullptr;
    RulerGuideSettingsPage* m_rulerGuidePage = nullptr;
    OptimizationSettingsPage* m_optimizationPage = nullptr;
    AgentConfigWidget* m_agentConfigWidget = nullptr;
    McpSettingsPage* m_mcpPage = nullptr;
    AgentPresetManager* m_presetManager = nullptr;
    LLMClient* m_client = nullptr;
    int m_currentPage = -1;
    bool m_handlingPageChange = false;
};
