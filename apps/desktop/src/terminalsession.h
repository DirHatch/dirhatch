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
// empty prompt, after a prompt mark with the terminal's token (text that a
// program prints can look like a prompt mark).
//
// Root mode (ADR-0014): the hooks also report who runs the shell, and keep
// working in shells started by sudo -s, sudo -i, or su. A root shell lends
// its rights to the panels of this terminal's location: the session opens
// the lend in the core and sets it in the ConnectionManager, and ends it
// when that shell exits.
class TerminalSession : public QObject
{
    Q_OBJECT

public:
    enum class SyncState {
        Off,     // no shell, or one without DirHatch's hooks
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
    // in another folder. Returns true if it did. While the shell is still
    // starting, it changes to path at its first prompt instead (returns
    // true), and the folder it started in is not reported: it is older than
    // path.
    bool followPanel(const QString &path);
    // Types the command that loads integrationScript() into the shell.
    void enableSyncInShell();

    enum class RunResult {
        Started,   // commandFinished() follows when the prompt is back
        Untracked, // sent, but this shell does not mark its prompt
        Busy,      // not sent: a program runs or the line has typed text
    };
    // Runs a command line typed outside the terminal (the panels' command
    // line). While the shell is starting, the command waits for its first
    // prompt.
    RunResult runCommand(const QString &command);
    bool isCommandRunning() const { return m_runningCommand; }

    // Who runs the innermost shell: its user name and whether it is root.
    // Empty until the first prompt.
    QString user() const;
    bool isRoot() const;
    // The innermost shell runs as another user than the shell DirHatch
    // started (after sudo -s or su).
    bool isOtherUser() const;
    // The user of the shell DirHatch started.
    QString baseUser() const;
    // A root shell in this terminal lends its rights to the panels.
    bool hasLend() const { return m_lend != 0; }

signals:
    void runningChanged(bool running);
    void commandFinished();
    // The shell exited by itself (exit, Ctrl+D), not because the connection
    // was lost or the terminal closed.
    void shellExited();
    // `ssh destination` in the local shell asks DirHatch to open the server.
    void serverRequested(const QString &destination);
    void directoryChanged(const QString &path);
    void syncStateChanged();
    void userChanged();
    // Something to tell the user about root mode (for the status bar).
    void lendMessage(const QString &message);

private:
    void onInput(const QByteArray &data);
    void onSizeChanged(int rows, int cols);
    void onEvent(const ipc::Event &event);
    void onFinished(const ipc::Response &response);
    void onPromptReady(const QString &options);
    bool fromHooks(const QString &options) const;
    void finishCommand();
    void sendInput(const QByteArray &data);
    void onDirectoryReported(const QString &host, const QString &path);
    void onPromptStarted(const QString &options);
    void openShell(const QString &folder, quint64 connection);
    void releaseConnection();
    bool isOwnHost(const QString &host);
    bool isSameFolder(const QString &a, const QString &b) const;
    // The folder start() was given (home if empty, on this computer).
    QString startFolder() const;
    void setAtPrompt(bool atPrompt);
    void onUserReported(uint uid, const QString &name, qint64 pid);
    void onLendOffered(const QString &dir, const QString &token);
    void onLendFailed(const QString &reason);
    void endLend();
    void resetShells();
    bool hasShell(qint64 pid) const;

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
    // A command from runCommand() runs, or waits in m_queuedCommand for the
    // first prompt.
    bool m_runningCommand = false;
    // followPanel() changed the folder; the prompt is about to come back.
    bool m_followPending = false;
    // followPanel() before the first prompt: the folder to change to there.
    QString m_followAtPrompt;
    // The shell has shown a prompt since it started.
    bool m_promptSeen = false;
    QByteArray m_queuedCommand;
    QString m_directory;
    QString m_integrationScript;
    QString m_sshToken; // what the local shell's hooks send to open a server
    // In the prompt marks of DirHatch's hooks: marks without it were printed
    // by a program or a server, and nothing is typed because of them.
    QString m_token;

    struct Shell
    {
        qint64 pid = 0;
        uint uid = 0;
        QString name;
    };
    QList<Shell> m_shells; // the shell DirHatch started first, innermost last
    quint64 m_lend = 0;    // lent by the shell m_lendPid
    qint64 m_lendPid = 0;
    QPointer<CoreCall> m_lendCall;
    qint64 m_lendCallPid = 0;
};

} // namespace dirhatch
