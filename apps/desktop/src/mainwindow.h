// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QHash>
#include <QMainWindow>
#include <QSet>

#include <memory>

class QStackedWidget;
class QTimer;

class QLabel;
class QPushButton;

namespace dirhatch {

class CoreClient;
class ConnectionManager;
class DialogPromptHandler;
class FilePanel;
class TerminalSession;
class TerminalWidget;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(CoreClient *core, QWidget *parent = nullptr);
    ~MainWindow() override;

    FilePanel *leftPanel() const { return m_left; }
    FilePanel *rightPanel() const { return m_right; }
    // The terminal shown now: the one for the active panel's location.
    TerminalWidget *terminal() const;
    TerminalSession *terminalSession() const { return m_terminalSession; }
    ConnectionManager *connections() const { return m_connections; }

private:
    void updateCoreStatus();
    void toggleTerminalFocus();
    void followTerminal(TerminalSession *session, const QString &path);
    TerminalSession *sessionFor(const QString &destination);
    void showTerminalFor(FilePanel *panel);
    void onPanelFolderOpened(FilePanel *panel);
    void updateSyncStatus();
    void createMenus();
    void showConnectDialog();

    CoreClient *m_core;
    ConnectionManager *m_connections;
    std::unique_ptr<DialogPromptHandler> m_promptHandler;
    FilePanel *m_left;
    FilePanel *m_right;
    // One terminal per location (key: destination, empty for the local
    // disk). Each keeps its shell running while another is shown.
    QStackedWidget *m_terminals;
    QHash<QString, TerminalSession *> m_sessions;
    QSet<TerminalSession *> m_startedSessions;
    TerminalSession *m_terminalSession = nullptr; // the one shown
    FilePanel *m_lastPanel;
    QLabel *m_coreStatus;
    QPushButton *m_restartCore;
    QLabel *m_syncStatus;
    QPushButton *m_enableSync;
    QTimer *m_syncWaitTimer;
    // Folder a panel is opening because the terminal changed to it.
    QString m_followingTerminalTo;
};

} // namespace dirhatch
