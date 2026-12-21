// SPDX-License-Identifier: MPL-2.0

#include "terminalsession.h"

#include "connectionmanager.h"
#include "coreclient.h"
#include "shellquote.h"
#include "terminalwidget.h"

#include <QDir>
#include <QFileInfo>
#include <QSysInfo>
#include <QUrl>

#include <algorithm>

namespace dirhatch {

namespace {

// The shell reports its host name: a different one means the folder is on
// another computer (for example after ssh in the terminal).
bool isLocalHost(const QString &host)
{
    if (host.isEmpty() || host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0)
        return true;
    const auto shortName = [](const QString &name) { return name.section(u'.', 0, 0).toLower(); };
    return shortName(host) == shortName(QSysInfo::machineHostName());
}

bool samePath(const QString &a, const QString &b)
{
    if (QDir::cleanPath(a) == QDir::cleanPath(b))
        return true;
    // For example /var and /private/var on macOS.
    const QString ca = QFileInfo(a).canonicalFilePath();
    return !ca.isEmpty() && ca == QFileInfo(b).canonicalFilePath();
}

} // namespace

TerminalSession::TerminalSession(CoreClient *core, TerminalWidget *widget,
                                 ConnectionManager *connections, const QString &destination,
                                 QObject *parent)
    : QObject(parent)
    , m_core(core)
    , m_widget(widget)
    , m_connections(connections)
    , m_destination(destination)
{
    connect(widget->screen(), &TerminalScreen::output, this, &TerminalSession::onInput);
    connect(widget, &TerminalWidget::sizeChanged, this, &TerminalSession::onSizeChanged);
    connect(widget->screen(), &TerminalScreen::userInput, this, [this] { setAtPrompt(false); });
    connect(widget->screen(), &TerminalScreen::promptReady, this, &TerminalSession::onPromptReady);
    connect(widget->screen(), &TerminalScreen::serverRequested, this,
            [this](const QString &destination, const QString &token) {
                // Only DirHatch's local shell hands ssh over (on a server,
                // ssh goes on from the server), and only it has the token:
                // printed text must not make DirHatch connect anywhere.
                if (m_destination.isEmpty() && !m_sshToken.isEmpty() && token == m_sshToken)
                    emit serverRequested(destination);
            });
    connect(widget->screen(), &TerminalScreen::directoryReported, this,
            &TerminalSession::onDirectoryReported);
    connect(widget->screen(), &TerminalScreen::promptStarted, this,
            &TerminalSession::onPromptStarted);
    connect(widget->screen(), &TerminalScreen::userReported, this,
            &TerminalSession::onUserReported);
    connect(widget->screen(), &TerminalScreen::lendOffered, this, &TerminalSession::onLendOffered);
    connect(widget->screen(), &TerminalScreen::lendFailed, this, &TerminalSession::onLendFailed);
    if (connections) {
        // The lend can also end in the ConnectionManager (lost, core restart).
        connect(connections, &ConnectionManager::lendChanged, this,
                [this](const QString &destination) {
                    if (destination == m_destination && m_lend &&
                        m_connections->lend(m_destination) != m_lend) {
                        m_lend = 0;
                        m_lendPid = 0;
                        emit userChanged();
                    }
                });
    }
}

TerminalSession::~TerminalSession()
{
    // Closes the shell.
    if (m_call)
        m_call->cancel();
    if (m_lendCall)
        m_lendCall->cancel();
    endLend();
    releaseConnection();
}

void TerminalSession::start(const QString &folder)
{
    if (isRunning())
        return;
    m_folder = folder;
    m_started = false;
    m_restartOnEnter = false;
    m_pendingInput.clear();
    m_atPrompt = false;
    m_hiddenCd = false;
    m_promptLine = -1;
    m_eraseFrom = -1;
    m_reportsSeen = false;
    m_directory.clear();
    m_integrationScript.clear();
    m_sshToken.clear();
    m_token.clear();
    m_shellHost.clear();
    m_runningCommand = false;
    m_followPending = false;
    m_followAtPrompt.clear();
    m_promptSeen = false;
    m_queuedCommand.clear();
    resetShells();

    if (m_destination.isEmpty()) {
        openShell(folder, 0);
        return;
    }
    if (!m_connections) {
        m_widget->showNotice(tr("[Servers are not available here.]"));
        return;
    }
    m_connecting = true;
    emit runningChanged(true);
    m_connections->connect(m_destination, this, [this, folder](quint64 id, const QString &error) {
        m_connecting = false;
        if (!id) {
            m_pendingInput.clear();
            finishCommand();
            m_widget->showNotice(tr("[%1 Press Enter to try again.]").arg(error));
            m_restartOnEnter = true;
            emit runningChanged(false);
            return;
        }
        m_connections->retain(id);
        m_connection = id;
        openShell(folder, id);
    });
}

void TerminalSession::openShell(const QString &folder, quint64 connection)
{
    ipc::TerminalOpenRequest open;
    open.setCwd(folder);
    open.setConnectionId(connection);
    open.setCols(quint32(m_widget->screen()->cols()));
    open.setRows(quint32(m_widget->screen()->rows()));
    ipc::Request request;
    request.setTerminalOpen(open);
    m_call = m_core->call(request);
    m_terminalId = m_call->id();
    connect(m_call, &CoreCall::eventReceived, this, &TerminalSession::onEvent);
    connect(m_call, &CoreCall::finished, this, &TerminalSession::onFinished);
    emit runningChanged(true);
}

void TerminalSession::onInput(const QByteArray &data)
{
    if (m_call || m_connecting) {
        if (m_started)
            sendInput(data);
        else
            m_pendingInput += data;
        return;
    }
    if (m_restartOnEnter && data == "\r")
        start(m_folder);
}

void TerminalSession::sendInput(const QByteArray &data)
{
    ipc::TerminalInputRequest input;
    input.setTerminalId(m_terminalId);
    input.setData(data);
    ipc::Request request;
    request.setTerminalInput(input);
    m_core->call(request);
}

void TerminalSession::onSizeChanged(int rows, int cols)
{
    if (!m_call || !m_started)
        return;
    ipc::TerminalResizeRequest resize;
    resize.setTerminalId(m_terminalId);
    resize.setCols(quint32(cols));
    resize.setRows(quint32(rows));
    ipc::Request request;
    request.setTerminalResize(resize);
    m_core->call(request);
}

void TerminalSession::onEvent(const ipc::Event &event)
{
    if (event.hasTerminalOutput()) {
        m_widget->screen()->write(event.terminalOutput().data());
        return;
    }
    if (event.hasTerminalStarted()) {
        m_started = true;
        m_integrationScript = event.terminalStarted().integrationScript();
        m_sshToken = event.terminalStarted().sshToken();
        m_token = event.terminalStarted().token();
        emit syncStateChanged();
        // The widget may have been resized while the shell was starting.
        onSizeChanged(m_widget->screen()->rows(), m_widget->screen()->cols());
        if (!m_pendingInput.isEmpty())
            sendInput(std::exchange(m_pendingInput, {}));
        // Without hooks there will be no prompt mark to wait for.
        if (m_integrationScript.isEmpty()) {
            m_followAtPrompt.clear();
            if (!m_queuedCommand.isEmpty()) {
                sendInput(std::exchange(m_queuedCommand, {}));
                finishCommand();
            }
        }
    }
}

void TerminalSession::releaseConnection()
{
    if (m_connection && m_connections)
        m_connections->release(m_connection);
    m_connection = 0;
}

void TerminalSession::onFinished(const ipc::Response &response)
{
    m_call = nullptr;
    m_started = false;
    m_followPending = false;
    m_followAtPrompt.clear();
    m_atPrompt = false;
    const QString code = response.hasError() ? response.error().code() : QString();
    if (code == QLatin1String("connection_lost") || code == QLatin1String("not_connected")) {
        if (m_connections)
            m_connections->markLost(m_connection);
        m_widget->showNotice(
            tr("[The connection to the server was lost. Press Enter to reconnect.]"));
        m_restartOnEnter = true;
    } else if (response.hasTerminalExited()) {
        m_widget->showNotice(tr("[The shell exited with code %1. Press Enter to start a new one.]")
                                 .arg(int(response.terminalExited().exitCode())));
        m_restartOnEnter = true;
    } else if (response.hasError() && response.error().code() == CoreClient::CodeCoreLost) {
        m_widget->showNotice(tr("[The shell was closed because the core stopped.]"));
    } else if (response.hasError()) {
        m_widget->showNotice(tr("[Could not start the shell: %1 Press Enter to try again.]")
                                 .arg(response.error().message()));
        m_restartOnEnter = true;
    }
    resetShells();
    releaseConnection();
    finishCommand();
    emit runningChanged(false);
    emit syncStateChanged();
    if (response.hasTerminalExited() && code.isEmpty())
        emit shellExited();
}

bool TerminalSession::fromHooks(const QString &options) const
{
    return !m_token.isEmpty() && options.split(u';').contains(QStringLiteral("token=") + m_token);
}

void TerminalSession::onPromptReady(const QString &options)
{
    if (!fromHooks(options))
        return;
    m_reportsSeen = true;
    m_followPending = false;
    m_promptSeen = true;
    setAtPrompt(true);
    // A command queued meanwhile runs at the next prompt, in that folder.
    if (!m_followAtPrompt.isEmpty() && followPanel(std::exchange(m_followAtPrompt, {})))
        return;
    if (!m_queuedCommand.isEmpty()) {
        sendInput(std::exchange(m_queuedCommand, {}));
        setAtPrompt(false);
    } else if (m_runningCommand) {
        finishCommand();
    }
}

void TerminalSession::finishCommand()
{
    m_queuedCommand.clear();
    if (std::exchange(m_runningCommand, false))
        emit commandFinished();
}

TerminalSession::RunResult TerminalSession::runCommand(const QString &command)
{
    if (!isRunning() || m_runningCommand)
        return RunResult::Busy;
    const QByteArray line = command.toUtf8() + "\r";
    // Still starting: wait for the first prompt (a shell without hooks gets
    // the command when it has started).
    if (!m_started || (!m_promptSeen && !m_integrationScript.isEmpty())) {
        m_runningCommand = true;
        m_queuedCommand = line;
        return RunResult::Started;
    }
    if (syncState() == SyncState::Off) {
        sendInput(line);
        return RunResult::Untracked;
    }
    if (!m_atPrompt && !m_followPending)
        return RunResult::Busy;
    m_runningCommand = true;
    if (!m_atPrompt) {
        m_queuedCommand = line;
        return RunResult::Started;
    }
    sendInput(line);
    setAtPrompt(false);
    return RunResult::Started;
}

TerminalSession::SyncState TerminalSession::syncState() const
{
    if (!m_call || (!m_reportsSeen && m_integrationScript.isEmpty()))
        return SyncState::Off;
    return m_atPrompt ? SyncState::Ready : SyncState::Waiting;
}

void TerminalSession::setAtPrompt(bool atPrompt)
{
    if (m_atPrompt == atPrompt)
        return;
    m_atPrompt = atPrompt;
    emit syncStateChanged();
}

bool TerminalSession::isOwnHost(const QString &host)
{
    if (m_destination.isEmpty())
        return isLocalHost(host);
    // On a server, the shell DirHatch started reports first; a different
    // host later means ssh to another machine inside the terminal.
    if (m_shellHost.isEmpty())
        m_shellHost = host;
    return host.compare(m_shellHost, Qt::CaseInsensitive) == 0;
}

void TerminalSession::onDirectoryReported(const QString &host, const QString &path)
{
    if (!isOwnHost(host))
        return;
    const bool first = m_directory.isEmpty();
    if (isSameFolder(path, m_directory))
        return;
    m_directory = path;
    if (!m_followAtPrompt.isEmpty()) {
        // Where the shell starts: the panel has moved on since, and the
        // shell follows it at the first prompt.
        if (first)
            return;
        // The shell went somewhere else on its own: the panel follows it.
        m_followAtPrompt.clear();
    }
    emit directoryChanged(path);
}

void TerminalSession::onPromptStarted(const QString &options)
{
    if (!fromHooks(options))
        return;
    m_hiddenCd = options.split(u';').contains(QLatin1String("dirhatch=zle"));
    TerminalScreen *screen = m_widget->screen();
    if (m_eraseFrom >= 0) {
        // Remove the previous prompt and the cd typed into it.
        screen->eraseLines(m_eraseFrom, screen->cursorLine());
        m_promptLine = std::exchange(m_eraseFrom, -1);
    } else {
        m_promptLine = screen->cursorLine();
    }
}

bool TerminalSession::isSameFolder(const QString &a, const QString &b) const
{
    // Server paths are not on this computer: compare them as text.
    return m_destination.isEmpty() ? samePath(a, b) : QDir::cleanPath(a) == QDir::cleanPath(b);
}

QString TerminalSession::startFolder() const
{
    return m_folder.isEmpty() && m_destination.isEmpty() ? QDir::homePath() : m_folder;
}

bool TerminalSession::followPanel(const QString &path)
{
    if (!isRunning() || path.isEmpty())
        return false;
    // Still starting (a shell without hooks never has a prompt to wait for).
    if (!m_started || (!m_promptSeen && !m_integrationScript.isEmpty())) {
        if (isSameFolder(path, startFolder())) {
            m_followAtPrompt.clear();
            return false;
        }
        m_followAtPrompt = path;
        return true;
    }
    if (!m_call || !m_atPrompt || isSameFolder(path, m_directory))
        return false;
    if (m_hiddenCd) {
        // zsh: a hidden key; the shell changes folder and redraws its prompt.
        sendInput("\x1b[5001~" + QUrl::toPercentEncoding(path, "/") + "\a");
    } else {
        // bash: type the command (the leading space keeps it out of the
        // history), then erase it from the screen at the next prompt.
        m_eraseFrom = m_promptLine;
        sendInput(" cd -- " + bashTypedWord(path) + "\r");
    }
    setAtPrompt(false);
    m_followPending = true;
    return true;
}

QString TerminalSession::user() const
{
    return m_shells.isEmpty() ? QString() : m_shells.last().name;
}

bool TerminalSession::isRoot() const
{
    return !m_shells.isEmpty() && m_shells.last().uid == 0;
}

bool TerminalSession::isOtherUser() const
{
    return m_shells.size() > 1 && m_shells.last().uid != m_shells.first().uid;
}

QString TerminalSession::baseUser() const
{
    return m_shells.isEmpty() ? QString() : m_shells.first().name;
}

bool TerminalSession::hasShell(qint64 pid) const
{
    return std::any_of(m_shells.cbegin(), m_shells.cend(),
                       [pid](const Shell &shell) { return shell.pid == pid; });
}

void TerminalSession::onUserReported(uint uid, const QString &name, qint64 pid)
{
    const QString userBefore = user();
    const bool rootBefore = isRoot();
    const auto it = std::find_if(m_shells.begin(), m_shells.end(),
                                 [pid](const Shell &shell) { return shell.pid == pid; });
    if (it != m_shells.end()) {
        // An outer shell shows its prompt again: the inner ones have exited.
        m_shells.erase(it + 1, m_shells.end());
        m_shells.last().uid = uid;
        m_shells.last().name = name;
    } else {
        m_shells.append(Shell{pid, uid, name});
    }
    if (m_lendPid && !hasShell(m_lendPid))
        endLend();
    if (m_lendCall && !hasShell(m_lendCallPid))
        m_lendCall->cancel();
    if (user() != userBefore || isRoot() != rootBefore)
        emit userChanged();
}

void TerminalSession::onLendOffered(const QString &dir, const QString &token)
{
    // Only from a root shell inside the one DirHatch started as a normal
    // user. The core checks the pipes themselves.
    if (!m_connections || !m_call || m_lend || m_lendCall || m_shells.size() < 2 || !isRoot() ||
        m_shells.first().uid == 0)
        return;
    ipc::LendOpenRequest open;
    open.setConnectionId(m_connection);
    open.setDir(dir);
    open.setToken(token);
    open.setBaseUid(m_shells.first().uid);
    ipc::Request request;
    request.setLendOpen(open);
    const qint64 pid = m_shells.last().pid;
    m_lendCall = m_core->call(request);
    m_lendCallPid = pid;
    connect(m_lendCall, &CoreCall::finished, this, [this, pid](const ipc::Response &response) {
        m_lendCall = nullptr;
        if (response.hasError()) {
            if (response.error().code() != QLatin1String("cancelled"))
                emit lendMessage(
                    tr("The panels stay as %1: %2")
                        .arg(m_shells.isEmpty() ? QString() : m_shells.first().name,
                             ConnectionManager::errorText(response.error().code(),
                                                          response.error().message())));
            return;
        }
        if (!response.hasConnect())
            return;
        const quint64 id = response.connect().connectionId();
        if (!m_call || !hasShell(pid)) {
            // The root shell exited while the lend was opening.
            ipc::DisconnectRequest disconnect;
            disconnect.setConnectionId(id);
            ipc::Request close;
            close.setDisconnect(disconnect);
            m_core->call(close);
            return;
        }
        m_lend = id;
        m_lendPid = pid;
        m_connections->setLend(m_destination, id, response.connect().label());
        emit userChanged();
    });
}

void TerminalSession::onLendFailed(const QString &reason)
{
    if (reason == QLatin1String("no-sftp-server"))
        emit lendMessage(
            tr("The panels stay as your user: there is no sftp-server that only root can change."));
    else
        emit lendMessage(tr("The panels stay as your user: the root shell could not lend its "
                            "rights (%1).")
                             .arg(reason));
}

void TerminalSession::endLend()
{
    const quint64 lend = std::exchange(m_lend, 0);
    m_lendPid = 0;
    if (lend && m_connections && m_connections->lend(m_destination) == lend)
        m_connections->clearLend(m_destination);
    if (lend)
        emit userChanged();
}

void TerminalSession::resetShells()
{
    const bool hadShells = !m_shells.isEmpty();
    m_shells.clear();
    if (m_lendCall)
        m_lendCall->cancel();
    endLend();
    if (hadShells)
        emit userChanged();
}

void TerminalSession::enableSyncInShell()
{
    if (!m_call || !m_started || m_integrationScript.isEmpty())
        return;
    sendInput(" . " + bashTypedWord(m_integrationScript) + "\r");
    setAtPrompt(false);
}

} // namespace dirhatch
