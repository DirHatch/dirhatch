// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "framing.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProtobufSerializer>
#include <QTimer>

#include <chrono>

namespace dirhatch::ipc {
class Envelope;
class Request;
} // namespace dirhatch::ipc

namespace dirhatch {

// Runs the Go core as a child process and talks to it over its stdin and
// stdout. Nothing here waits for the core on the UI thread: every answer
// arrives as a signal.
class CoreClient : public QObject
{
    Q_OBJECT

public:
    enum class State {
        Stopped,
        Starting, // process started, waiting for the hello answer
        Ready,
        Unresponsive, // heartbeat not answered in time
        Failed,       // could not start, crashed, or refused the connection
    };
    Q_ENUM(State)

    explicit CoreClient(QString program, QObject *parent = nullptr);
    ~CoreClient() override;

    // The core binary that ships next to the app executable.
    static QString defaultProgram();

    void start();
    // Kills the current core (even a hung one) and starts a new one.
    void restart();

    State state() const { return m_state; }
    QString coreVersion() const { return m_coreVersion; }
    QString errorString() const { return m_errorString; }
    qint64 processId() const;

    void setHeartbeat(std::chrono::milliseconds interval, std::chrono::milliseconds timeout);

signals:
    void stateChanged(dirhatch::CoreClient::State state);

private:
    void onStdout();
    void onStderr();
    void onFinished(int exitCode, QProcess::ExitStatus status);
    void onErrorOccurred(QProcess::ProcessError error);
    void onHeartbeat();

    quint64 send(const ipc::Request &request);
    void handleEnvelope(const ipc::Envelope &envelope);
    void setState(State state);
    void fail(const QString &message);
    void discardProcess();

    QString m_program;
    QPointer<QProcess> m_process;
    QProtobufSerializer m_serializer;
    FrameDecoder m_decoder;
    QByteArray m_stderrLine;

    QTimer m_heartbeatTimer;
    std::chrono::milliseconds m_heartbeatTimeout{15000};
    QElapsedTimer m_pingSent;
    quint64 m_pendingPingId = 0;

    quint64 m_helloId = 0;
    quint64 m_nextId = 1;
    State m_state = State::Stopped;
    QString m_coreVersion;
    QString m_errorString;
};

} // namespace dirhatch
