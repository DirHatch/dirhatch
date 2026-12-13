// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>

namespace dirhatch::ipc {
class Event;
class Response;
} // namespace dirhatch::ipc

namespace dirhatch {

class ConnectionManager;
class CoreCall;
class CoreClient;
class TerminalWidget;

// Runs a shell in the core and connects it to a TerminalWidget.
//
// When the shell exits, the widget says so and Enter starts a new shell in
// the same folder. If the core stops, the shell is gone; start() it again
// once the core is ready.
//
// Panel sync: zsh and bash started by the core report their folder and mark
// their prompt. directoryChanged() follows `cd` in the shell, and
// followPanel() types `cd` into the shell, but only while it waits at an
// empty prompt.
class TerminalSession : public QObject
{
    Q_OBJECT

public:
    enum class SyncState {
        Off,     // no shell, or the shell does not report its folder
        Waiting, // a command is running or the user is typing
        Ready,   // at an empty prompt: the panel can change the folder
    };
    Q_ENUM(SyncState)

    // destination is a server (opened through connections), or empty for a
    // local shell.
    TerminalSession(CoreClient *core, TerminalWidget *widget,
                    ConnectionManager *connections = nullptr, const QString &destination = {},
                    QObject *parent = nullptr);
    ~TerminalSession() override;

    // Starts a shell in folder (empty means home), unless one is running.
    // For a server, connects first if needed.
    void start(const QString &folder);
    bool isRunning() const { return m_call != nullptr || m_connecting; }
    QString destination() const { return m_destination; }
    TerminalWidget *widget() const { return m_widget; }

    SyncState syncState() const;
    // Last folder the shell reported on this computer, or empty.
    QString directory() const { return m_directory; }
    // Script that turns on panel sync in a zsh or bash started inside the
    // terminal, for example with sudo -s. Empty if not available.
    QString integrationScript() const { return m_integrationScript; }

    // Types `cd` to path into the shell if it waits at an empty prompt and is
    // in another folder. Returns true if it did.
    bool followPanel(const QString &path);
    // Types the command that loads integrationScript() into the shell.
    void enableSyncInShell();

signals:
    void runningChanged(bool running);
    void directoryChanged(const QString &path);
    void syncStateChanged();

private:
    void onInput(const QByteArray &data);
    void onSizeChanged(int rows, int cols);
    void onEvent(const ipc::Event &event);
    void onFinished(const ipc::Response &response);
    void sendInput(const QByteArray &data);
    void onDirectoryReported(const QString &host, const QString &path);
    void onPromptStarted(const QString &options);
    void openShell(const QString &folder, quint64 connection);
    void releaseConnection();
    bool isOwnHost(const QString &host);
    void setAtPrompt(bool atPrompt);

    CoreClient *m_core;
    TerminalWidget *m_widget;
    ConnectionManager *m_connections;
    QString m_destination;
    quint64 m_connection = 0; // retained while the shell runs
    bool m_connecting = false;
    QString m_shellHost; // host name the shell on a server reports
    QPointer<CoreCall> m_call;
    quint64 m_terminalId = 0;
    bool m_started = false;
    bool m_restartOnEnter = false;
    QByteArray m_pendingInput; // typed before the shell was ready
    QString m_folder;

    bool m_atPrompt = false;
    // The shell can change folder through a hidden key (zsh hooks).
    bool m_hiddenCd = false;
    qint64 m_promptLine = -1;
    // Erase the typed cd and its prompt once the next prompt starts (bash).
    qint64 m_eraseFrom = -1;
    bool m_reportsSeen = false;
    QString m_directory;
    QString m_integrationScript;
};

} // namespace dirhatch
