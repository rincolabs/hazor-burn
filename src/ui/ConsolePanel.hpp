#pragma once

#include "machine/controller/IDeviceSession.hpp"
#include "machine/profile/MachineProfile.hpp"

#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <vector>

class ConsoleEntryDelegate;
class ConsoleLogModel;
class QButtonGroup;
class QEvent;
class QShowEvent;
class QLabel;
class QLineEdit;
class QListView;
class QMenu;
class QPoint;
class QPushButton;
class QStackedWidget;
class QToolButton;

class ConsolePanel final : public QWidget {
    Q_OBJECT

public:
    explicit ConsolePanel(QWidget* parent = nullptr);

    QSize sizeHint() const override;
    void setMachineInfo(const MachineProfile& profile, const FirmwareInfo& firmware,
                        ConnectionState state);
    void setCommandEnabled(bool enabled);
    // THE MODEL THIS PANEL PROJECTS. Not optional in practice -- without it
    // the console has nothing to show -- but settable late, because the
    // panel is built before the machine controller is wired up.
    void setConsoleLog(DeviceConsoleLog* log);
    // A notice from the application, written into the same log as the
    // device's own lines so the two stay in order. It appears on the next
    // pull like everything else.
    void appendMessage(DeviceConsoleMessageKind kind, const QString& text);

signals:
    void commandRequested(QString command);
    void closeRequested();
    void errorCountChanged(int count);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    // Nothing is drawn while the panel is off screen -- pullFromLog() does
    // not even read the events -- so the view is rebuilt from the log when
    // it comes back.
    void showEvent(QShowEvent* event) override;

private:
    enum class Filter { All, Sent, Responses, Errors };

    void setupUi();
    void applyTheme();
    void setFilter(Filter filter);
    bool isVisibleForFilter(DeviceConsoleMessageKind kind) const;
    void rebuildLog();
    // What the pull timer runs: take whatever the log gained since the last
    // tick and hand it to the model. O(new lines), and zero while the panel
    // is closed.
    void pullFromLog();
    void appendBatch(const std::vector<DeviceConsoleLog::Event>& events, quint64 lost);
    void updateLogPage();
    void clearLog();
    void copySelection() const;
    void showLogContextMenu(const QPoint& position);
    void sendCurrentCommand();
    void showHistoryEntry(int index);
    void rebuildHistoryMenu();
    QString connectionDescription(const MachineProfile& profile,
                                  const FirmwareInfo& firmware) const;

    QLabel* m_summaryLabel = nullptr;
    QButtonGroup* m_filterGroup = nullptr;
    QToolButton* m_timestampsButton = nullptr;
    QToolButton* m_autoScrollButton = nullptr;
    QStackedWidget* m_logStack = nullptr;
    // A VIRTUALIZED view, not a QTextEdit. See ConsoleLogModel (in the .cpp)
    // for what the rich-text document cost and why neither a filter change
    // nor showing the panel touches more than the rows on screen now.
    QListView* m_logView = nullptr;
    ConsoleLogModel* m_logModel = nullptr;
    ConsoleEntryDelegate* m_logDelegate = nullptr;
    QLabel* m_emptyLabel = nullptr;
    QLineEdit* m_commandEdit = nullptr;
    QToolButton* m_historyButton = nullptr;
    QPushButton* m_sendButton = nullptr;
    QMenu* m_historyMenu = nullptr;

    // The panel keeps NO copy of the log: the ring buffer is the model, and
    // a second copy is a second thing to keep in step with it. What the
    // model below holds is the FILTERED, decoded projection of it -- the
    // rows, not the history.
    DeviceConsoleLog* m_log = nullptr;
    quint64 m_cursor = 0;
    int m_lastErrorCount = 0;
    // The view's own clock, deliberately slower than the wire. 10 Hz is
    // past what anyone reads and far below what a raster emits.
    QTimer m_pullTimer;

    QStringList m_history;
    Filter m_filter = Filter::All;
    int m_historyIndex = -1;
    ConnectionState m_lastConnectionState = ConnectionState::Disconnected;
    bool m_seenConnectionState = false;
};
