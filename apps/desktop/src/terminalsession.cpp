// SPDX-License-Identifier: MPL-2.0

#include "terminalsession.h"

#include "coreclient.h"
#include "terminalwidget.h"

namespace dirhatch {

TerminalSession::TerminalSession(CoreClient *core, TerminalWidget *widget, QObject *parent)
    : QObject(parent)
    , m_core(core)
    , m_widget(widget)
{
    connect(widget->screen(), &TerminalScreen::output, this, &TerminalSession::onInput);
    connect(widget, &TerminalWidget::sizeChanged, this, &TerminalSession::onSizeChanged);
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
}

} // namespace dirhatch
