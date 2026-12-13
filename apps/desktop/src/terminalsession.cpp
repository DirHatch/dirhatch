// SPDX-License-Identifier: MPL-2.0

#include "terminalsession.h"

#include "coreclient.h"
#include "terminalwidget.h"

#include <QDir>
#include <QFileInfo>
#include <QSysInfo>
#include <QUrl>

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

QByteArray shellQuote(const QString &text)
{
    QString quoted = text;
    quoted.replace(u'\'', QLatin1String("'\\''"));
    return "'" + quoted.toUtf8() + "'";
}

} // namespace

TerminalSession::TerminalSession(CoreClient *core, TerminalWidget *widget, QObject *parent)
    : QObject(parent)
    , m_core(core)
    , m_widget(widget)
{
    connect(widget->screen(), &TerminalScreen::output, this, &TerminalSession::onInput);
    connect(widget, &TerminalWidget::sizeChanged, this, &TerminalSession::onSizeChanged);
    connect(widget->screen(), &TerminalScreen::userInput, this, [this] { setAtPrompt(false); });
    connect(widget->screen(), &TerminalScreen::promptReady, this, [this] {
        m_reportsSeen = true;
        setAtPrompt(true);
    });
    connect(widget->screen(), &TerminalScreen::directoryReported, this,
            &TerminalSession::onDirectoryReported);
    connect(widget->screen(), &TerminalScreen::promptStarted, this,
            &TerminalSession::onPromptStarted);
}

TerminalSession::~TerminalSession()
{
    // Closes the shell.
    if (m_call)
        m_call->cancel();
}

void TerminalSession::start(const QString &folder)
{
    if (m_call)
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

    ipc::TerminalOpenRequest open;
    open.setCwd(folder);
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
    if (m_call) {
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
        emit syncStateChanged();
        // The widget may have been resized while the shell was starting.
        onSizeChanged(m_widget->screen()->rows(), m_widget->screen()->cols());
        if (!m_pendingInput.isEmpty())
            sendInput(std::exchange(m_pendingInput, {}));
    }
}

void TerminalSession::onFinished(const ipc::Response &response)
{
    m_call = nullptr;
    m_started = false;
    m_atPrompt = false;
    if (response.hasTerminalExited()) {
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
    emit runningChanged(false);
    emit syncStateChanged();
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

void TerminalSession::onDirectoryReported(const QString &host, const QString &path)
{
    m_reportsSeen = true;
    if (!isLocalHost(host) || samePath(path, m_directory))
        return;
    m_directory = path;
    emit directoryChanged(path);
}

void TerminalSession::onPromptStarted(const QString &options)
{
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

bool TerminalSession::followPanel(const QString &path)
{
    if (!m_call || !m_started || !m_atPrompt || path.isEmpty() || samePath(path, m_directory))
        return false;
    if (m_hiddenCd) {
        // zsh: a hidden key; the shell changes folder and redraws its prompt.
        sendInput("\x1b[5001~" + QUrl::toPercentEncoding(path, "/") + "\a");
    } else {
        // bash: type the command (the leading space keeps it out of the
        // history), then erase it from the screen at the next prompt.
        m_eraseFrom = m_promptLine;
        sendInput(" cd -- " + shellQuote(path) + "\r");
    }
    setAtPrompt(false);
    return true;
}

void TerminalSession::enableSyncInShell()
{
    if (!m_call || !m_started || m_integrationScript.isEmpty())
        return;
    sendInput(" . " + shellQuote(m_integrationScript) + "\r");
    setAtPrompt(false);
}

} // namespace dirhatch
