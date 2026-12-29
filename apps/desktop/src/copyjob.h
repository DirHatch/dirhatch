// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QStringList>

#include <deque>
#include <functional>

namespace dirhatch::ipc {
class CopyQuestion;
class Event;
class Request;
class Response;
} // namespace dirhatch::ipc

namespace dirhatch {

class ConnectionManager;
class CoreCall;
class CoreClient;

// See ipc::ChangeAttributesRequest.
struct AttributeChanges
{
    quint32 modeMask = 0;
    quint32 mode = 0;
    QString user;
    QString group;
    bool recursive = false;
    bool executeIfAny = false;
};

// One copy, move, permanent delete, or change of permissions and owners, run
// by the core. It connects to the servers involved
// (sharing open connections), keeps them open while it runs, and reports
// progress. Questions (an existing destination, a failed entry) go to the
// question handler, which answers them with answer().
class CopyJob : public QObject
{
    Q_OBJECT

public:
    enum class Kind {
        Copy,
        Move,
        // Delete names in srcDir for good.
        Delete,
        // Change the permissions, owner, or group of names in srcDir.
        Attributes,
    };

    struct Spec
    {
        QString srcDestination; // "" for the local disk
        QString srcDir;
        QStringList names;
        // Copy and Move only.
        QString dstDestination;
        // Folder to copy into, or the new name for one entry.
        QString dest;
        Kind kind = Kind::Copy;
        // Run rsync or scp on the source server, sending straight to the
        // destination server.
        bool direct = false;
        AttributeChanges attributes = {};

        // It only changes the source: there is no destination.
        bool inPlace() const { return kind == Kind::Delete || kind == Kind::Attributes; }
    };

    struct Progress
    {
        bool scanning = true;
        qint64 filesTotal = 0;
        qint64 bytesTotal = 0;
        qint64 filesDone = 0;
        qint64 bytesDone = 0;
        QString current;
        bool direct = false;   // cannot be paused
        QString method;        // direct copies: "rsync" or "scp"
        bool onServer = false; // one server copies the data itself
    };

    enum class State { Connecting, Running, Finished, Failed, Cancelled };
    enum class Action { Skip, Overwrite, OverwriteIfNewer, Rename, Retry, Cancel, Continue };

    using QuestionHandler = std::function<void(CopyJob *job, const ipc::CopyQuestion &question)>;

    CopyJob(CoreClient *core, ConnectionManager *connections, Spec spec, QObject *parent = nullptr);
    ~CopyJob() override;

    void setQuestionHandler(QuestionHandler handler) { m_questions = std::move(handler); }
    void start();

    const Spec &spec() const { return m_spec; }
    State state() const { return m_state; }
    bool isDone() const { return m_state != State::Connecting && m_state != State::Running; }
    const Progress &progress() const { return m_progress; }

    void setPaused(bool paused);
    bool isPaused() const { return m_paused; }
    void cancel();
    void answer(quint32 questionId, Action action, const QString &newName = {}, bool all = false);

    // Bytes per second over the last seconds, or -1 if not known yet.
    double speed() const;
    // Estimated seconds left, or -1.
    qint64 secondsLeft() const;

    // After finishing.
    qint64 filesDone() const { return m_files; }
    qint64 skipped() const { return m_skipped; }
    qint64 errors() const { return m_errors; }
    QString errorString() const { return m_errorString; }

signals:
    void progressChanged();
    void pausedChanged();
    void finished();

private:
    void connectNext();
    void sendRequest();
    void run(const ipc::Request &request);
    void onEvent(const ipc::Event &event);
    void onFinished(const ipc::Response &response);
    void finish(State state, const QString &error = {});
    void releaseConnections();

    CoreClient *m_core;
    ConnectionManager *m_connections;
    Spec m_spec;
    QuestionHandler m_questions;
    State m_state = State::Connecting;
    QPointer<CoreCall> m_call;
    quint64 m_copyId = 0;
    quint64 m_srcConnection = 0;
    quint64 m_dstConnection = 0;
    QList<quint64> m_retained;
    bool m_paused = false;

    Progress m_progress;
    QElapsedTimer m_clock;
    struct Sample
    {
        qint64 ms;
        qint64 bytes;
    };
    std::deque<Sample> m_samples;

    qint64 m_files = 0;
    qint64 m_skipped = 0;
    qint64 m_errors = 0;
    QString m_errorString;
};

} // namespace dirhatch
