// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

class QWidget;

namespace dirhatch::ipc {
class ConnectPrompt;
} // namespace dirhatch::ipc

namespace dirhatch {

class CoreCall;
class CoreClient;

// Asks the user what an SSH connection needs: passwords, passphrases,
// one-time codes, and whether to trust a new host key. reply gets the
// answer, or nothing if the user cancelled. For a host key, answer "yes" to
// trust it.
class PromptHandler
{
public:
    virtual ~PromptHandler() = default;
    virtual void ask(const ipc::ConnectPrompt &prompt,
                     std::function<void(std::optional<QString>)> reply) = 0;
};

// Shows prompts as dialogs, one at a time.
class DialogPromptHandler : public PromptHandler
{
public:
    explicit DialogPromptHandler(QWidget *parent);
    void ask(const ipc::ConnectPrompt &prompt,
             std::function<void(std::optional<QString>)> reply) override;

private:
    QPointer<QWidget> m_parent;
};

// Keeps the SSH connections of the app. Panels that show the same server
// share one connection; it is closed when no panel uses it any more.
class ConnectionManager : public QObject
{
    Q_OBJECT

public:
    explicit ConnectionManager(CoreClient *core, QObject *parent = nullptr);
    ~ConnectionManager() override;

    void setPromptHandler(PromptHandler *handler) { m_prompts = handler; }

    // Result of connect(): the connection ID, or 0 and an error message.
    using Done = std::function<void(quint64 id, const QString &error)>;

    // Returns an open connection to destination at once (through done), or
    // connects. done is not called if context is destroyed first.
    void connect(const QString &destination, QObject *context, Done done);
    // ID of an open, working connection to destination, or 0.
    quint64 openConnection(const QString &destination) const;
    // user@host (with :port if not 22) and the server's home folder.
    QString label(quint64 id) const;
    QString home(quint64 id) const;

    // Users of a connection: it is closed when the last one releases it.
    void retain(quint64 id);
    void release(quint64 id);
    // The core reported the connection as lost: the next connect() reconnects.
    void markLost(quint64 id);

    // Host names from ~/.ssh/config.
    void listHosts(QObject *context, std::function<void(const QStringList &)> done);

    // Error message for an error code from the core.
    static QString errorText(const QString &code, const QString &message);

    // When a server's ForwardAgent is not set in ~/.ssh/config, the core
    // asks after logging in (KIND_FORWARD_AGENT). A prompt handler may
    // answer "yes;remember" or "no;remember": the answer is kept in the
    // settings under this key and sent with later connects.
    static QString forwardAgentKey(const QString &destination);
    static void forgetForwardAgentAnswers();

private:
    struct Connection
    {
        quint64 id = 0;
        QString destination;
        QString label;
        QString home;
        int users = 0;
        bool lost = false;
    };
    struct Waiter
    {
        QPointer<QObject> context;
        Done done;
    };

    void finishConnect(const QString &destination, quint64 id, const QString &error);
    void answer(quint64 connectId, quint32 promptId, const std::optional<QString> &answer);
    void forgetAll();
    void close(quint64 id);

    CoreClient *m_core;
    PromptHandler *m_prompts = nullptr;
    QHash<quint64, Connection> m_connections;
    QHash<QString, std::vector<Waiter>> m_waiting; // destination -> callers
    QHash<QString, QPointer<CoreCall>> m_connecting;
};

} // namespace dirhatch
