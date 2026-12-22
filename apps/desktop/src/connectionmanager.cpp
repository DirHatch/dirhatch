// SPDX-License-Identifier: MPL-2.0

#include "connectionmanager.h"

#include "coreclient.h"

#include <QCheckBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QUrl>

namespace dirhatch {

namespace {

// QInputDialog::getText, but its label shows the text as it is: a server's
// login prompt can look like HTML, and a QLabel would show that as rich
// text, with links that open.
QString askText(QWidget *parent, const QString &title, const QString &label,
                QLineEdit::EchoMode echo, bool *ok)
{
    QInputDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setLabelText(label);
    dialog.setTextEchoMode(echo);
    for (QLabel *text : dialog.findChildren<QLabel *>())
        text->setTextFormat(Qt::PlainText);
    *ok = dialog.exec() == QDialog::Accepted;
    return *ok ? dialog.textValue() : QString();
}

} // namespace

DialogPromptHandler::DialogPromptHandler(QWidget *parent)
    : m_parent(parent)
{}

void DialogPromptHandler::ask(const ipc::ConnectPrompt &prompt,
                              std::function<void(std::optional<QString>)> reply)
{
    // Show the dialog from the event loop, not from inside the code that
    // reads messages from the core.
    QTimer::singleShot(0, m_parent, [parent = m_parent, prompt, reply = std::move(reply)] {
        if (prompt.kind() == ipc::ConnectPrompt::Kind::KIND_FORWARD_AGENT) {
            QMessageBox box(QMessageBox::Question, QObject::tr("Forward SSH Agent"),
                            prompt.message(), QMessageBox::NoButton, parent);
            box.setTextFormat(Qt::PlainText);
            box.setOptions(QMessageBox::Option::DontUseNativeDialog);
            QPushButton *yes = box.addButton(QObject::tr("Forward"), QMessageBox::AcceptRole);
            QPushButton *no = box.addButton(QObject::tr("Don't Forward"), QMessageBox::RejectRole);
            // The server's root user can use a forwarded agent: never by
            // accident.
            box.setDefaultButton(no);
            box.setEscapeButton(no);
            auto *remember = new QCheckBox(QObject::tr("Remember for this server"), &box);
            remember->setChecked(true);
            box.setCheckBox(remember);
            box.exec();
            QString answer =
                box.clickedButton() == yes ? QStringLiteral("yes") : QStringLiteral("no");
            if (remember->isChecked())
                answer += QStringLiteral(";remember");
            reply(answer);
            return;
        }
        if (prompt.kind() == ipc::ConnectPrompt::Kind::KIND_HOST_KEY) {
            QMessageBox box(
                QMessageBox::Question, QObject::tr("New server key"),
                QObject::tr("%1\n\nDirHatch has not connected to %2 before. Check that the key "
                            "fingerprint above is the server's before you trust it.\n\n"
                            "Trust this server and add its key to known_hosts?")
                    .arg(prompt.message(), prompt.host()),
                QMessageBox::Yes | QMessageBox::Cancel, parent);
            box.setTextFormat(Qt::PlainText);
            box.setDefaultButton(QMessageBox::Cancel);
            reply(box.exec() == QMessageBox::Yes ? std::optional<QString>(QStringLiteral("yes"))
                                                 : std::nullopt);
            return;
        }
        if (prompt.kind() == ipc::ConnectPrompt::Kind::KIND_HOST_KEY_CHANGED) {
            QMessageBox box(
                QMessageBox::Warning, QObject::tr("Server key changed"),
                QObject::tr("%1\n\nSomeone may be pretending to be %2, or the server was "
                            "reinstalled. Replace the key only if you know that the server got a "
                            "new key, and the new fingerprint above is the server's.\n\n"
                            "Remove the old key from known_hosts and trust the new key?")
                    .arg(prompt.message(), prompt.host()),
                QMessageBox::NoButton, parent);
            box.setTextFormat(Qt::PlainText);
            QPushButton *replace =
                box.addButton(QObject::tr("Replace Key"), QMessageBox::DestructiveRole);
            QPushButton *cancel = box.addButton(QMessageBox::Cancel);
            box.setDefaultButton(cancel);
            box.setEscapeButton(cancel);
            box.exec();
            reply(box.clickedButton() == replace ? std::optional<QString>(QStringLiteral("yes"))
                                                 : std::nullopt);
            return;
        }
        QString title;
        switch (prompt.kind()) {
        case ipc::ConnectPrompt::Kind::KIND_PASSWORD:
            title = QObject::tr("Password");
            break;
        case ipc::ConnectPrompt::Kind::KIND_PASSPHRASE:
            title = QObject::tr("Key passphrase");
            break;
        default:
            title = QObject::tr("Sign in to %1").arg(prompt.host());
            break;
        }
        bool ok = false;
        const QString text = askText(parent, title, prompt.message(),
                                     prompt.echo() ? QLineEdit::Normal : QLineEdit::Password, &ok);
        reply(ok ? std::optional<QString>(text) : std::nullopt);
    });
}

QString ConnectionManager::forwardAgentKey(const QString &destination)
{
    return QStringLiteral("forwardAgent/") +
           QString::fromLatin1(QUrl::toPercentEncoding(destination.toLower()));
}

void ConnectionManager::forgetForwardAgentAnswers()
{
    QSettings().remove(QStringLiteral("forwardAgent"));
}

ConnectionManager::ConnectionManager(CoreClient *core, QObject *parent)
    : QObject(parent)
    , m_core(core)
{
    // A new core knows nothing about the old one's connections.
    QObject::connect(core, &CoreClient::stateChanged, this, [this](CoreClient::State state) {
        if (state != CoreClient::State::Ready)
            forgetAll();
    });
}

ConnectionManager::~ConnectionManager()
{
    for (const QPointer<CoreCall> &call : std::as_const(m_connecting)) {
        if (call)
            call->cancel();
    }
}

quint64 ConnectionManager::openConnection(const QString &destination) const
{
    for (const Connection &c : m_connections) {
        if (c.destination == destination && !c.lost)
            return c.id;
    }
    return 0;
}

QString ConnectionManager::label(quint64 id) const
{
    for (const Lend &lend : m_lends) {
        if (lend.id == id)
            return lend.label;
    }
    return m_connections.value(id).label;
}

QString ConnectionManager::home(quint64 id) const
{
    return m_connections.value(id).home;
}

void ConnectionManager::connect(const QString &destination, QObject *context, Done done)
{
    if (const quint64 id = openConnection(destination)) {
        QTimer::singleShot(0, context, [done = std::move(done), id] { done(id, {}); });
        return;
    }
    m_waiting[destination].push_back(Waiter{context, std::move(done)});
    if (m_connecting.contains(destination))
        return;

    ipc::ConnectRequest connect;
    connect.setDestination(destination);
    const QVariant remembered = QSettings().value(forwardAgentKey(destination));
    if (remembered.isValid())
        connect.setForwardAgent(remembered.toBool()
                                    ? ipc::ConnectRequest::ForwardAgent::FORWARD_AGENT_YES
                                    : ipc::ConnectRequest::ForwardAgent::FORWARD_AGENT_NO);
    ipc::Request request;
    request.setConnect(connect);
    CoreCall *call = m_core->call(request);
    m_connecting.insert(destination, call);
    const quint64 connectId = call->id();

    QObject::connect(
        call, &CoreCall::eventReceived, this,
        [this, connectId, destination](const ipc::Event &event) {
            if (!event.hasConnectPrompt())
                return;
            const ipc::ConnectPrompt prompt = event.connectPrompt();
            const quint32 promptId = prompt.promptId();
            if (!m_prompts) {
                answer(connectId, promptId, std::nullopt);
                return;
            }
            const bool forwardAgent = prompt.kind() == ipc::ConnectPrompt::Kind::KIND_FORWARD_AGENT;
            m_prompts->ask(prompt, [self = QPointer(this), connectId, promptId, forwardAgent,
                                    destination](std::optional<QString> reply) {
                // "yes;remember" or "no;remember": keep the answer.
                if (forwardAgent && reply && reply->endsWith(u";remember")) {
                    reply->chop(int(qstrlen(";remember")));
                    QSettings().setValue(forwardAgentKey(destination),
                                         *reply == QLatin1String("yes"));
                }
                if (self)
                    self->answer(connectId, promptId, reply);
            });
        });
    QObject::connect(
        call, &CoreCall::finished, this, [this, destination](const ipc::Response &response) {
            m_connecting.remove(destination);
            if (response.hasConnect()) {
                const ipc::ConnectResponse &r = response.connect();
                const quint64 id = r.connectionId();
                m_connections.insert(id,
                                     Connection{id, destination, r.label(), r.home(), 0, false});
                finishConnect(destination, id, {});
            } else if (response.hasError()) {
                finishConnect(destination, 0,
                              errorText(response.error().code(), response.error().message()));
            } else {
                finishConnect(destination, 0, tr("Unexpected answer from the core."));
            }
        });
}

void ConnectionManager::answer(quint64 connectId, quint32 promptId,
                               const std::optional<QString> &answer)
{
    ipc::ConnectAnswerRequest reply;
    reply.setConnectId(connectId);
    reply.setPromptId(promptId);
    reply.setAnswer(answer.value_or(QString()));
    reply.setCancel(!answer.has_value());
    ipc::Request request;
    request.setConnectAnswer(reply);
    m_core->call(request);
}

void ConnectionManager::finishConnect(const QString &destination, quint64 id, const QString &error)
{
    const std::vector<Waiter> waiters = m_waiting.take(destination);
    for (const Waiter &w : waiters) {
        if (w.context)
            w.done(id, error);
    }
    // Nobody used the new connection.
    if (id && m_connections.value(id).users == 0)
        close(id);
}

void ConnectionManager::retain(quint64 id)
{
    if (m_connections.contains(id))
        ++m_connections[id].users;
}

void ConnectionManager::release(quint64 id)
{
    if (!m_connections.contains(id))
        return;
    if (--m_connections[id].users <= 0)
        close(id);
}

void ConnectionManager::markLost(quint64 id)
{
    if (m_connections.contains(id))
        m_connections[id].lost = true;
    // The root shell is gone (its supervisor stopped the server).
    for (auto it = m_lends.cbegin(); it != m_lends.cend(); ++it) {
        if (it.value().id == id) {
            clearLend(it.key());
            break;
        }
    }
}

void ConnectionManager::setLend(const QString &destination, quint64 id, const QString &label)
{
    if (m_lends.contains(destination))
        clearLend(destination);
    m_lends.insert(destination, Lend{id, label});
    emit lendChanged(destination);
}

void ConnectionManager::clearLend(const QString &destination)
{
    const auto it = m_lends.constFind(destination);
    if (it == m_lends.cend())
        return;
    const quint64 id = it.value().id;
    m_lends.erase(it);
    ipc::DisconnectRequest disconnect;
    disconnect.setConnectionId(id);
    ipc::Request request;
    request.setDisconnect(disconnect);
    m_core->call(request);
    emit lendChanged(destination);
}

quint64 ConnectionManager::lend(const QString &destination) const
{
    return m_lends.value(destination).id;
}

bool ConnectionManager::isLend(quint64 id) const
{
    if (!id)
        return false;
    for (const Lend &lend : m_lends) {
        if (lend.id == id)
            return true;
    }
    return false;
}

void ConnectionManager::close(quint64 id)
{
    m_connections.remove(id);
    ipc::DisconnectRequest disconnect;
    disconnect.setConnectionId(id);
    ipc::Request request;
    request.setDisconnect(disconnect);
    m_core->call(request);
}

void ConnectionManager::forgetAll()
{
    m_connections.clear();
    // The core that held the lends is gone.
    const QStringList destinations = m_lends.keys();
    m_lends.clear();
    for (const QString &destination : destinations)
        emit lendChanged(destination);
}

void ConnectionManager::listHosts(QObject *context, std::function<void(const QStringList &)> done)
{
    ipc::Request request;
    request.setListSshHosts(ipc::ListSshHostsRequest());
    CoreCall *call = m_core->call(request);
    QObject::connect(call, &CoreCall::finished, context,
                     [done = std::move(done)](const ipc::Response &response) {
                         done(response.hasListSshHosts() ? response.listSshHosts().hosts()
                                                         : QStringList());
                     });
}

QString ConnectionManager::errorText(const QString &code, const QString &message)
{
    if (code == QLatin1String("auth_failed"))
        return tr("Could not sign in: %1").arg(message);
    if (code == QLatin1String("host_key_changed"))
        return tr("The server's key has changed, so DirHatch did not connect: someone may be "
                  "pretending to be the server. If the server was reinstalled, connect again and "
                  "replace the key, or remove the old key with \"ssh-keygen -R <host>\". "
                  "Details: %1")
            .arg(message);
    if (code == QLatin1String("host_key_revoked"))
        return tr("The server's key is revoked, so DirHatch did not connect.");
    if (code == QLatin1String("host_key_unknown"))
        return tr("The server is not in known_hosts and StrictHostKeyChecking is on.");
    if (code == QLatin1String("host_key_rejected") || code == QLatin1String("cancelled"))
        return tr("Connecting was cancelled.");
    if (code == QLatin1String("connection_lost") || code == QLatin1String("not_connected"))
        return tr("The connection to the server was lost. Press Ctrl+R to reconnect.");
    if (code == CoreClient::CodeCoreLost)
        return tr("Connecting was interrupted.");
    if (code == CoreClient::CodeNotReady)
        return tr("The core is not ready.");
    // Root mode: the core checks what a root shell offers (ADR-0014).
    if (code == QLatin1String("lend_refused"))
        return tr("DirHatch did not trust the root shell's offer (%1).").arg(message);
    if (code == QLatin1String("lend_failed"))
        return tr("The root shell's SFTP server did not answer (%1).").arg(message);
    return tr("Could not connect: %1").arg(message);
}

} // namespace dirhatch
