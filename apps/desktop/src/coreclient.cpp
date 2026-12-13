// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"

#include "buildinfo.h"

#include <QCoreApplication>
#include <QDir>
#include <QLoggingCategory>

#include <utility>

Q_LOGGING_CATEGORY(lcCore, "dirhatch.core")

namespace dirhatch {

using namespace std::chrono_literals;

namespace {

ipc::Response errorResponse(const QString &code, const QString &message)
{
    ipc::Error error;
    error.setCode(code);
    error.setMessage(message);
    ipc::Response response;
    response.setError(error);
    return response;
}

} // namespace

CoreCall::CoreCall(CoreClient *client, quint64 id)
    : QObject(client)
    , m_client(client)
    , m_id(id)
{}

void CoreCall::cancel()
{
    if (m_cancelled)
        return;
    m_cancelled = true;
    if (m_client && m_client->m_calls.contains(m_id))
        m_client->sendCancel(m_id);
}

CoreClient::CoreClient(QString program, QObject *parent)
    : QObject(parent)
    , m_program(std::move(program))
{
    m_heartbeatTimer.setInterval(5s);
    connect(&m_heartbeatTimer, &QTimer::timeout, this, &CoreClient::onHeartbeat);
}

CoreClient::~CoreClient()
{
    if (!m_process)
        return;
    m_process->disconnect(this);
    if (m_process->state() != QProcess::NotRunning) {
        // Closing stdin tells the core to exit by itself.
        m_process->closeWriteChannel();
        if (!m_process->waitForFinished(2000)) {
            m_process->kill();
            m_process->waitForFinished(1000);
        }
    }
}

QString CoreClient::defaultProgram()
{
#ifdef Q_OS_WIN
    const QString name = QStringLiteral("dirhatch-core.exe");
#else
    const QString name = QStringLiteral("dirhatch-core");
#endif
    return QDir(QCoreApplication::applicationDirPath()).filePath(name);
}

void CoreClient::start()
{
    discardProcess();
    m_decoder = FrameDecoder();
    m_stderrLine.clear();
    m_pendingPingId = 0;
    m_coreVersion.clear();
    m_errorString.clear();
    setState(State::Starting);
    abandonCalls(CodeCoreLost, tr("The core was restarted."));

    m_process = new QProcess(this);
    m_process->setProgram(m_program);
    m_process->setProcessEnvironment(m_environment);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &CoreClient::onStdout);
    connect(m_process, &QProcess::readyReadStandardError, this, &CoreClient::onStderr);
    connect(m_process, &QProcess::finished, this, &CoreClient::onFinished);
    connect(m_process, &QProcess::errorOccurred, this, &CoreClient::onErrorOccurred);
    m_process->start();

    // Written data is buffered until the process is running.
    ipc::HelloRequest hello;
    hello.setBuildId(QString::fromLatin1(buildinfo::BuildId));
    ipc::Request request;
    request.setHello(hello);
    m_helloId = send(request);
}

void CoreClient::restart()
{
    start();
}

qint64 CoreClient::processId() const
{
    return m_process ? m_process->processId() : 0;
}

void CoreClient::setHeartbeat(std::chrono::milliseconds interval, std::chrono::milliseconds timeout)
{
    m_heartbeatTimer.setInterval(interval);
    m_heartbeatTimeout = timeout;
}

CoreCall *CoreClient::call(const ipc::Request &request)
{
    if (m_state != State::Ready) {
        auto *call = new CoreCall(this, 0);
        QTimer::singleShot(0, call, [this, call] {
            finishCall(call, errorResponse(CodeNotReady, tr("The core is not ready.")));
        });
        return call;
    }
    const quint64 id = send(request);
    auto *call = new CoreCall(this, id);
    m_calls.insert(id, call);
    return call;
}

void CoreClient::finishCall(CoreCall *call, const ipc::Response &response)
{
    m_calls.remove(call->id());
    if (!call->m_cancelled)
        emit call->finished(response);
    call->deleteLater();
}

void CoreClient::abandonCalls(const QString &code, const QString &message)
{
    const auto calls = std::exchange(m_calls, {});
    for (CoreCall *call : calls) {
        if (!call->m_cancelled)
            emit call->finished(errorResponse(code, message));
        call->deleteLater();
    }
}

quint64 CoreClient::send(const ipc::Request &request)
{
    const quint64 id = m_nextId++;
    ipc::Envelope envelope;
    envelope.setId_proto(id);
    envelope.setRequest(request);
    if (m_process)
        m_process->write(encodeFrame(envelope.serialize(&m_serializer)));
    return id;
}

void CoreClient::sendCancel(quint64 id)
{
    ipc::Envelope envelope;
    envelope.setId_proto(id);
    envelope.setCancel(ipc::Cancel());
    if (m_process)
        m_process->write(encodeFrame(envelope.serialize(&m_serializer)));
}

void CoreClient::onStdout()
{
    if (!m_process)
        return;
    m_decoder.append(m_process->readAllStandardOutput());
    processFrames();
}

void CoreClient::processFrames()
{
    // Handle messages for a few milliseconds at most, then let the event loop
    // paint and handle input before continuing. A flood of terminal output
    // must not freeze the window.
    constexpr auto Budget = 8ms;
    QElapsedTimer timer;
    timer.start();
    QPointer<QProcess> process = m_process;
    while (const auto frame = m_decoder.next()) {
        ipc::Envelope envelope;
        if (!envelope.deserialize(&m_serializer, *frame)) {
            fail(tr("The core sent a message that could not be read."));
            return;
        }
        handleEnvelope(envelope);
        if (!m_process || m_process != process)
            return;
        if (timer.durationElapsed() > Budget) {
            if (!m_processScheduled) {
                m_processScheduled = true;
                QTimer::singleShot(0, this, [this] {
                    m_processScheduled = false;
                    processFrames();
                });
            }
            return;
        }
    }
    if (m_decoder.hasError())
        fail(tr("The core sent a message that is too large."));
}

void CoreClient::onStderr()
{
    if (!m_process)
        return;
    m_stderrLine.append(m_process->readAllStandardError());
    qsizetype end;
    while ((end = m_stderrLine.indexOf('\n')) >= 0) {
        qCInfo(lcCore).noquote() << QString::fromUtf8(m_stderrLine.first(end));
        m_stderrLine.remove(0, end + 1);
    }
}

void CoreClient::handleEnvelope(const ipc::Envelope &envelope)
{
    const quint64 id = envelope.id_proto();
    if (envelope.hasEvent()) {
        CoreCall *call = m_calls.value(id);
        if (call && !call->m_cancelled)
            emit call->eventReceived(envelope.event());
        return;
    }
    if (!envelope.hasResponse())
        return;
    const ipc::Response &response = envelope.response();

    if (CoreCall *call = m_calls.value(id)) {
        finishCall(call, response);
        return;
    }

    if (id == m_helloId) {
        if (response.hasHello()) {
            m_coreVersion = response.hello().version();
            setState(State::Ready);
            m_heartbeatTimer.start();
        } else if (response.hasError()) {
            fail(tr("The core refused the connection: %1").arg(response.error().message()));
        } else {
            fail(tr("The core sent an unexpected answer to hello."));
        }
        return;
    }

    if (id == m_pendingPingId) {
        m_pendingPingId = 0;
        if (m_state == State::Unresponsive) {
            m_errorString.clear();
            setState(State::Ready);
        }
    }
}

void CoreClient::onHeartbeat()
{
    if (m_state != State::Ready && m_state != State::Unresponsive)
        return;
    if (m_pendingPingId != 0) {
        if (m_state == State::Ready && m_pingSent.durationElapsed() > m_heartbeatTimeout) {
            m_errorString = tr("The core does not respond.");
            setState(State::Unresponsive);
        }
        return;
    }
    ipc::Request request;
    request.setPing(ipc::PingRequest());
    m_pendingPingId = send(request);
    m_pingSent.start();
}

void CoreClient::onFinished(int exitCode, QProcess::ExitStatus status)
{
    if (status == QProcess::CrashExit)
        fail(tr("The core crashed."));
    else
        fail(tr("The core stopped unexpectedly (exit code %1).").arg(exitCode));
}

void CoreClient::onErrorOccurred(QProcess::ProcessError error)
{
    // Crashes are reported by onFinished().
    if (error == QProcess::FailedToStart)
        fail(tr("Could not start the core: %1")
                 .arg(m_process ? m_process->errorString() : QString()));
}

void CoreClient::fail(const QString &message)
{
    qCWarning(lcCore).noquote() << message;
    discardProcess();
    m_errorString = message;
    setState(State::Failed);
    abandonCalls(CodeCoreLost, message);
}

void CoreClient::discardProcess()
{
    m_heartbeatTimer.stop();
    if (!m_process)
        return;
    QProcess *process = m_process;
    m_process = nullptr;
    process->disconnect(this);
    // May run inside one of the process's own signals, so never delete it
    // directly and never wait for it here.
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
    } else {
        connect(process, &QProcess::finished, process, &QObject::deleteLater);
        process->kill();
    }
}

void CoreClient::setState(State state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged(state);
}

} // namespace dirhatch
