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

class CoreCall;
class CoreClient;
class TerminalWidget;

// Runs a shell in the core and connects it to a TerminalWidget.
//
// When the shell exits, the widget says so and Enter starts a new shell in
// the same folder. If the core stops, the shell is gone; start() it again
// once the core is ready.
class TerminalSession : public QObject
{
    Q_OBJECT

public:
    TerminalSession(CoreClient *core, TerminalWidget *widget, QObject *parent = nullptr);
    ~TerminalSession() override;

    // Starts a shell in folder (empty means home), unless one is running.
    void start(const QString &folder);
    bool isRunning() const { return m_call != nullptr; }

signals:
    void runningChanged(bool running);

private:
    void onInput(const QByteArray &data);
    void onSizeChanged(int rows, int cols);
    void onEvent(const ipc::Event &event);
    void onFinished(const ipc::Response &response);
    void sendInput(const QByteArray &data);

    CoreClient *m_core;
    TerminalWidget *m_widget;
    QPointer<CoreCall> m_call;
    quint64 m_terminalId = 0;
    bool m_started = false;
    bool m_restartOnEnter = false;
    QByteArray m_pendingInput; // typed before the shell was ready
    QString m_folder;
};

} // namespace dirhatch
