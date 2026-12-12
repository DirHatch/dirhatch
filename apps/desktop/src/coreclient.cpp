// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"

#include "buildinfo.h"
#include "ipc.qpb.h"

#include <QCoreApplication>
#include <QDir>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(lcCore, "dirhatch.core")

namespace dirhatch {

using namespace std::chrono_literals;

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

    m_process = new QProcess(this);
    m_process->setProgram(m_program);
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

void CoreClient::onStdout()
{
    if (!m_process)
        return;
    m_decoder.append(m_process->readAllStandardOutput());
    while (const auto frame = m_decoder.next()) {
        ipc::Envelope envelope;
        if (!envelope.deserialize(&m_serializer, *frame)) {
            fail(tr("The core sent a message that could not be read."));
            return;
        }
        handleEnvelope(envelope);
        if (!m_process)
            return;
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
    if (!envelope.hasResponse())
        return;
    const quint64 id = envelope.id_proto();
    const ipc::Response &response = envelope.response();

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
