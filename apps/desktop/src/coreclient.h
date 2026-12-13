// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "framing.h"
#include "ipc.qpb.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProtobufSerializer>
#include <QTimer>

#include <chrono>

namespace dirhatch {

class CoreClient;

// One request to the core. It emits the request's events and then exactly one
// finished(), and deletes itself after that. If the core stops before
// answering, finished() carries an error with code CoreClient::CodeCoreLost.
class CoreCall : public QObject
{
    Q_OBJECT

public:
    quint64 id() const { return m_id; }

    // Asks the core to stop. No more signals are emitted after this.
    void cancel();

signals:
    void eventReceived(const dirhatch::ipc::Event &event);
    void finished(const dirhatch::ipc::Response &response);

private:
    friend class CoreClient;
    CoreCall(CoreClient *client, quint64 id);

    QPointer<CoreClient> m_client;
    quint64 m_id;
    bool m_cancelled = false;
};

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

    // Error code of calls that ended because the core stopped or restarted.
    // Their result is unknown.
    static inline const QString CodeCoreLost = QStringLiteral("core_lost");
    // Error code of calls made while the core is not ready.
    static inline const QString CodeNotReady = QStringLiteral("core_not_ready");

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
    // Environment for the core process (tests use another home folder).
    void setEnvironment(const QProcessEnvironment &environment) { m_environment = environment; }

    // Sends a request. The returned call is owned by the client.
    CoreCall *call(const ipc::Request &request);

signals:
    void stateChanged(dirhatch::CoreClient::State state);

private:
    friend class CoreCall;

    void onStdout();
    void processFrames();
    void onStderr();
    void onFinished(int exitCode, QProcess::ExitStatus status);
    void onErrorOccurred(QProcess::ProcessError error);
    void onHeartbeat();

    quint64 send(const ipc::Request &request);
    void sendCancel(quint64 id);
    void handleEnvelope(const ipc::Envelope &envelope);
    void finishCall(CoreCall *call, const ipc::Response &response);
    void abandonCalls(const QString &code, const QString &message);
    void setState(State state);
    void fail(const QString &message);
    void discardProcess();

    QString m_program;
    QProcessEnvironment m_environment = QProcessEnvironment::systemEnvironment();
    QPointer<QProcess> m_process;
    QProtobufSerializer m_serializer;
    FrameDecoder m_decoder;
    bool m_processScheduled = false;
    QByteArray m_stderrLine;

    QTimer m_heartbeatTimer;
    std::chrono::milliseconds m_heartbeatTimeout{15000};
    QElapsedTimer m_pingSent;
    quint64 m_pendingPingId = 0;

    QHash<quint64, CoreCall *> m_calls;
    quint64 m_helloId = 0;
    quint64 m_nextId = 1;
    State m_state = State::Stopped;
    QString m_coreVersion;
    QString m_errorString;
};

} // namespace dirhatch
