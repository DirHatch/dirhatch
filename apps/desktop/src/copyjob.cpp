// SPDX-License-Identifier: MPL-2.0

#include "copyjob.h"

#include "connectionmanager.h"
#include "coreclient.h"

namespace dirhatch {

namespace {

// How far back the speed looks.
constexpr qint64 SpeedWindowMs = 3000;

ipc::CopyAnswerRequest::Action toIpc(CopyJob::Action action)
{
    using A = ipc::CopyAnswerRequest::Action;
    switch (action) {
    case CopyJob::Action::Skip:
        return A::ACTION_SKIP;
    case CopyJob::Action::Overwrite:
        return A::ACTION_OVERWRITE;
    case CopyJob::Action::OverwriteIfNewer:
        return A::ACTION_OVERWRITE_IF_NEWER;
    case CopyJob::Action::Rename:
        return A::ACTION_RENAME;
    case CopyJob::Action::Retry:
        return A::ACTION_RETRY;
    case CopyJob::Action::Continue:
        return A::ACTION_CONTINUE;
    case CopyJob::Action::Cancel:
        break;
    }
    return A::ACTION_CANCEL;
}

} // namespace

CopyJob::CopyJob(CoreClient *core, ConnectionManager *connections, Spec spec, QObject *parent)
    : QObject(parent)
    , m_core(core)
    , m_connections(connections)
    , m_spec(std::move(spec))
{}

CopyJob::~CopyJob()
{
    if (m_call)
        m_call->cancel();
    releaseConnections();
}

void CopyJob::start()
{
    m_clock.start();
    // Where a root shell lends its rights (ADR-0014), copy through the lend.
    if (m_connections) {
        m_srcConnection = m_connections->lend(m_spec.srcDestination);
        m_dstConnection = m_connections->lend(m_spec.dstDestination);
    }
    connectNext();
}

// Connects the source, then the destination (each only if on a server).
void CopyJob::connectNext()
{
    const bool needSrc = !m_spec.srcDestination.isEmpty() && !m_srcConnection;
    const bool needDst = !m_spec.dstDestination.isEmpty() && !m_dstConnection;
    if (!needSrc && !needDst) {
        sendRequest();
        return;
    }
    if (!m_connections) {
        finish(State::Failed, tr("Servers are not available here."));
        return;
    }
    const QString destination = needSrc ? m_spec.srcDestination : m_spec.dstDestination;
    m_connections->connect(destination, this, [this, needSrc](quint64 id, const QString &error) {
        if (m_state != State::Connecting)
            return;
        if (!id) {
            finish(State::Failed, error);
            return;
        }
        m_connections->retain(id);
        m_retained.append(id);
        if (needSrc)
            m_srcConnection = id;
        if (!needSrc || m_spec.dstDestination == m_spec.srcDestination)
            m_dstConnection = id;
        connectNext();
    });
}

void CopyJob::sendRequest()
{
    if (m_spec.kind == Kind::Attributes) {
        ipc::ChangeAttributesRequest change;
        change.setConnectionId(m_srcConnection);
        change.setDir(m_spec.srcDir);
        change.setNames(m_spec.names);
        change.setModeMask(m_spec.attributes.modeMask);
        change.setMode(m_spec.attributes.mode);
        change.setUser(m_spec.attributes.user);
        change.setGroup(m_spec.attributes.group);
        change.setRecursive(m_spec.attributes.recursive);
        change.setExecuteIfAny(m_spec.attributes.executeIfAny);
        ipc::Request request;
        request.setChangeAttributes(change);
        run(request);
        return;
    }
    if (m_spec.kind == Kind::Delete) {
        ipc::DeleteRequest remove;
        remove.setConnectionId(m_srcConnection);
        remove.setDir(m_spec.srcDir);
        remove.setNames(m_spec.names);
        ipc::Request request;
        request.setDeleteFiles(remove);
        run(request);
        return;
    }
    ipc::CopyRequest copy;
    copy.setSrcConnectionId(m_srcConnection);
    copy.setSrcDir(m_spec.srcDir);
    copy.setNames(m_spec.names);
    copy.setDstConnectionId(m_dstConnection);
    copy.setDest(m_spec.dest);
    copy.setMove(m_spec.kind == Kind::Move);
    copy.setDirect(m_spec.direct);
    ipc::Request request;
    request.setCopy(copy);
    run(request);
}

void CopyJob::run(const ipc::Request &request)
{
    m_call = m_core->call(request);
    m_copyId = m_call->id();
    m_state = State::Running;
    connect(m_call, &CoreCall::eventReceived, this, &CopyJob::onEvent);
    connect(m_call, &CoreCall::finished, this, &CopyJob::onFinished);
    if (m_paused)
        setPaused(true);
    emit progressChanged();
}

void CopyJob::onEvent(const ipc::Event &event)
{
    if (event.hasCopyProgress()) {
        const ipc::CopyProgress &p = event.copyProgress();
        m_progress =
            Progress{p.scanning(), p.filesTotal(), p.bytesTotal(), p.filesDone(), p.bytesDone(),
                     p.current(),  p.direct(),     p.method(),     p.onServer()};
        const qint64 now = m_clock.elapsed();
        if (!m_paused)
            m_samples.push_back(Sample{now, m_progress.bytesDone});
        while (m_samples.size() > 2 && now - m_samples.front().ms > SpeedWindowMs)
            m_samples.pop_front();
        emit progressChanged();
        return;
    }
    if (event.hasCopyQuestion()) {
        // Time spent on the question does not count for the speed.
        m_samples.clear();
        if (m_questions)
            m_questions(this, event.copyQuestion());
        else
            answer(event.copyQuestion().questionId(), Action::Cancel);
    }
}

void CopyJob::answer(quint32 questionId, Action action, const QString &newName, bool all)
{
    if (!m_call)
        return;
    if (action == Action::Cancel) {
        cancel();
        return;
    }
    ipc::CopyAnswerRequest answer;
    answer.setCopyId(m_copyId);
    answer.setQuestionId(questionId);
    answer.setAction(toIpc(action));
    answer.setNewName(newName);
    answer.setAll(all);
    ipc::Request request;
    request.setCopyAnswer(answer);
    m_core->call(request);
}

void CopyJob::setPaused(bool paused)
{
    m_paused = paused;
    m_samples.clear();
    if (m_call) {
        ipc::CopyPauseRequest pause;
        pause.setCopyId(m_copyId);
        pause.setPaused(paused);
        ipc::Request request;
        request.setCopyPause(pause);
        m_core->call(request);
    }
    emit pausedChanged();
}

void CopyJob::cancel()
{
    if (isDone())
        return;
    if (m_call)
        m_call->cancel();
    m_call = nullptr;
    finish(State::Cancelled);
}

void CopyJob::onFinished(const ipc::Response &response)
{
    m_call = nullptr;
    if (response.hasCopy()) {
        m_files = response.copy().files();
        m_skipped = response.copy().skipped();
        m_errors = response.copy().errors();
        finish(State::Finished);
        return;
    }
    const QString code = response.hasError() ? response.error().code() : QString();
    if (code == QLatin1String("cancelled")) {
        finish(State::Cancelled);
        return;
    }
    if ((code == QLatin1String("connection_lost") || code == QLatin1String("not_connected")) &&
        m_connections) {
        for (quint64 id : std::as_const(m_retained))
            m_connections->markLost(id);
    }
    // Errors from the copy itself already say what went wrong.
    const bool own =
        code == QLatin1String("into_itself") || code == QLatin1String("same_file") ||
        code == QLatin1String("not_a_folder") || code == QLatin1String("transfer_failed") ||
        code == QLatin1String("invalid_name") || code == QLatin1String("direct_failed") ||
        code == QLatin1String("unknown_user") || code == QLatin1String("unknown_group");
    QString message = own ? response.error().message()
                          : ConnectionManager::errorText(code, response.error().message());
    if (!message.isEmpty())
        message[0] = message[0].toUpper();
    finish(State::Failed, message);
}

void CopyJob::finish(State state, const QString &error)
{
    if (isDone())
        return;
    m_state = state;
    m_errorString = error;
    releaseConnections();
    emit progressChanged();
    emit finished();
}

void CopyJob::releaseConnections()
{
    if (m_connections) {
        for (quint64 id : std::as_const(m_retained))
            m_connections->release(id);
    }
    m_retained.clear();
}

double CopyJob::speed() const
{
    if (m_samples.size() < 2)
        return -1;
    const Sample &first = m_samples.front();
    const Sample &last = m_samples.back();
    if (last.ms - first.ms < 300)
        return -1;
    return double(last.bytes - first.bytes) * 1000.0 / double(last.ms - first.ms);
}

qint64 CopyJob::secondsLeft() const
{
    const double bytesPerSecond = speed();
    if (bytesPerSecond <= 0 || m_progress.scanning)
        return -1;
    return qint64(double(m_progress.bytesTotal - m_progress.bytesDone) / bytesPerSecond);
}

} // namespace dirhatch
