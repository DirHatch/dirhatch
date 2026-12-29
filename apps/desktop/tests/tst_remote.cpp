// SPDX-License-Identifier: MPL-2.0

#include "connectionmanager.h"
#include "copydialogs.h"
#include "copyjob.h"
#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"
#include "ipc.qpb.h"
#include "mainwindow.h"
#include "propertiesdialog.h"
#include "terminalsession.h"
#include "terminalwidget.h"
#include "workspace.h"

#include "testkeys.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using dirhatch::ConnectionManager;
using dirhatch::CopyJob;
using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using dirhatch::FilePanel;
using dirhatch::MainWindow;
using dirhatch::PromptHandler;
using dirhatch::TerminalScreen;
using dirhatch::TerminalSession;
using dirhatch::TerminalWidget;
using dirhatch::Workspace;
using namespace std::chrono_literals;

namespace {

// Answers prompts from a list; an empty list cancels.
class ScriptedPrompts : public PromptHandler
{
public:
    QList<dirhatch::ipc::ConnectPrompt::Kind> asked;
    QHash<dirhatch::ipc::ConnectPrompt::Kind, QStringList> answers;

    void ask(const dirhatch::ipc::ConnectPrompt &prompt,
             std::function<void(std::optional<QString>)> reply) override
    {
        asked.append(prompt.kind());
        QStringList &list = answers[prompt.kind()];
        if (list.isEmpty())
            reply(std::nullopt);
        else
            reply(list.takeFirst());
    }
};

QStringList names(const DirectoryModel &model)
{
    QStringList result;
    for (int row = 0; row < model.rowCount(); ++row)
        result.append(model.index(row, 0).data(DirectoryModel::NameRole).toString());
    return result;
}

void writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(data);
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString screenText(const TerminalScreen &screen)
{
    QStringList lines;
    const qint64 end = screen.screenTopLine() + screen.rows();
    for (qint64 line = screen.firstLine(); line < end; ++line)
        lines.append(screen.text(line, 0, line, screen.cols()));
    return lines.join(u'\n');
}

void type(TerminalScreen &screen, const QString &text)
{
    screen.sendKey(0, {}, text);
    screen.sendKey(Qt::Key_Return, {}, {});
}

} // namespace

class TestRemote : public QObject
{
    Q_OBJECT

    // Reads the folder again, now. The panel does that itself after a copy,
    // and refresh() does nothing while it still reads.
    static void refresh(FilePanel *panel)
    {
        const auto loaded = [panel] {
            return panel->model()->state() == DirectoryModel::State::Loaded;
        };
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 15s);
        panel->refresh();
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 15s);
    }

private slots:
    void initTestCase()
    {
        // Keep the user's DirHatch settings out of the tests.
        QCoreApplication::setOrganizationName(QStringLiteral("DirHatch-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_remote"));
        QVERIFY(m_home.isValid() && m_root.isValid());
        const QDir root(m_root.path());
        QVERIFY(root.mkpath(QStringLiteral("sub")));
        writeFile(root.filePath(QStringLiteral("hello.txt")), "hi");

        m_sshd.setProgram(QStringLiteral(DIRHATCH_TEST_SSHD));
        m_sshd.setArguments({QStringLiteral("-user"), QStringLiteral("alice"),
                             QStringLiteral("-password"), QStringLiteral("secret"),
                             QStringLiteral("-root"), m_root.path()});
        m_sshd.start();
        QVERIFY(m_sshd.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(m_sshd.canReadLine(), 10s);
        const QByteArray line = m_sshd.readLine().trimmed();
        QVERIFY2(line.startsWith("PORT "), line.constData());
        m_port = line.mid(5).toInt();

        const QDir ssh(m_home.filePath(QStringLiteral(".ssh")));
        QVERIFY(QDir().mkpath(ssh.path()));
        writeFile(ssh.filePath(QStringLiteral("config")),
                  QStringLiteral("Host test\n  HostName 127.0.0.1\n  Port %1\n  User alice\n"
                                 "  IdentityAgent none\n  IdentitiesOnly yes\n"
                                 "  GlobalKnownHostsFile ~/.ssh/global_known_hosts\n")
                      .arg(m_port)
                      .toUtf8());

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("HOME"), m_home.path());
        env.insert(QStringLiteral("USERPROFILE"), m_home.path());
        env.remove(QStringLiteral("SSH_AUTH_SOCK"));
        m_core.setEnvironment(env);
        m_core.start();
        QTRY_COMPARE_WITH_TIMEOUT(m_core.state(), CoreClient::State::Ready, 10s);
    }

    void cleanupTestCase()
    {
        m_sshd.closeWriteChannel();
        m_sshd.waitForFinished(5000);
    }

    void parsesLocations()
    {
        const auto parse = [](const QString &text) {
            QString destination, path;
            const bool ok = FilePanel::parseLocation(text, &destination, &path);
            return QStringList{ok ? QStringLiteral("ok") : QStringLiteral("bad"), destination,
                               path};
        };
        QCOMPARE(parse("deploy@web:/var/www"), (QStringList{"ok", "deploy@web", "/var/www"}));
        QCOMPARE(parse("web:"), (QStringList{"ok", "web", ""}));
        QCOMPARE(parse("ssh://deploy@web:2222/srv"),
                 (QStringList{"ok", "deploy@web:2222", "/srv"}));
        QCOMPARE(parse("/usr/local"), (QStringList{"ok", "", "/usr/local"}));
        QCOMPARE(parse("C:\\Users"),
                 (QStringList{"ok", "", QDir::fromNativeSeparators("C:\\Users")}));
        QCOMPARE(parse("~/src"), (QStringList{"ok", "", QDir::homePath() + "/src"}));
        QCOMPARE(parse("  "), (QStringList{"bad", "", ""}));
    }

    void browsesServerWithOneSharedConnection()
    {
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);

        DirectoryModel first(&m_core, &connections);
        first.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(first.state(), DirectoryModel::State::Loaded, 15s);
        QVERIFY(!first.isLocal());
        QCOMPARE(names(first).mid(1), (QStringList{"sub", "hello.txt"}));
        QVERIFY2(first.displayPath().startsWith(QStringLiteral("ssh://alice@test:%1/").arg(m_port)),
                 qPrintable(first.displayPath()));
        QCOMPARE(prompts.asked.size(), 2);
        QFile knownHosts(m_home.filePath(QStringLiteral(".ssh/known_hosts")));
        QVERIFY(knownHosts.open(QIODevice::ReadOnly));
        QVERIFY(
            knownHosts.readAll().contains(QStringLiteral("[127.0.0.1]:%1").arg(m_port).toUtf8()));

        // The second panel uses the same connection: no new questions.
        DirectoryModel second(&m_core, &connections);
        second.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(second.state(), DirectoryModel::State::Loaded, 15s);
        QCOMPARE(prompts.asked.size(), 2);

        second.openChild(QStringLiteral("sub"));
        QTRY_COMPARE_WITH_TIMEOUT(second.state(), DirectoryModel::State::Loaded, 15s);
        QVERIFY(second.path().endsWith(QStringLiteral("/sub")));
        QSignalSpy current(&second, &DirectoryModel::currentNameLoaded);
        second.openParent();
        QTRY_COMPARE_WITH_TIMEOUT(current.count(), 1, 15s);

        second.openChild(QStringLiteral("missing"));
        QTRY_COMPARE_WITH_TIMEOUT(second.state(), DirectoryModel::State::Failed, 15s);
        QCOMPARE(second.path(), first.path());

        // Back to the local disk: the connection closes with its last user.
        second.openAt({}, m_root.path());
        QTRY_COMPARE_WITH_TIMEOUT(second.state(), DirectoryModel::State::Loaded, 15s);
        QVERIFY(second.isLocal());
        QVERIFY(connections.openConnection(QStringLiteral("test")) != 0);
        first.openAt({}, m_root.path());
        QTRY_COMPARE_WITH_TIMEOUT(first.state(), DirectoryModel::State::Loaded, 15s);
        QCOMPARE(connections.openConnection(QStringLiteral("test")), quint64(0));
    }

    void reportsWrongPasswordAndCancel()
    {
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"a", "b", "c"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);
        DirectoryModel model(&m_core, &connections);
        model.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Failed, 15s);
        QVERIFY2(model.errorString().contains(QStringLiteral("sign in")),
                 qPrintable(model.errorString()));

        // No answers: the first question is cancelled.
        prompts.answers.clear();
        model.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Failed, 15s);
        QVERIFY2(model.errorString().contains(QStringLiteral("cancelled")),
                 qPrintable(model.errorString()));
    }

    void asksAboutChangedHostKey()
    {
        const QString path = m_home.filePath(QStringLiteral(".ssh/known_hosts"));
        const QByteArray saved = readFile(path);
        // Another (valid) ed25519 key for the same server.
        const QByteArray fakeKey =
            "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
        const QString host = QStringLiteral("[127.0.0.1]:%1").arg(m_port);
        const QByteArray changed = host.toUtf8() + " ssh-ed25519 " + fakeKey + "\n";
        writeFile(path, changed);
        const auto restore = qScopeGuard([&] { writeFile(path, saved); });

        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);
        FilePanel panel(&m_core, &connections);
        const QSize hint = panel.sizeHint();
        const QSize minimum = panel.minimumSizeHint();
        DirectoryModel &model = *panel.model();
        model.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Failed, 15s);
        QCOMPARE(readFile(path), changed);
        QVERIFY2(model.errorString().contains(QStringLiteral("ssh-keygen -R")),
                 qPrintable(model.errorString()));
        QCOMPARE(prompts.asked, QList{dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY_CHANGED});
        // The long error is shown in a box and does not make the panel wider.
        QCOMPARE(panel.sizeHint().width(), hint.width());
        QCOMPARE(panel.minimumSizeHint().width(), minimum.width());
        auto *box = panel.findChild<QMessageBox *>();
        QVERIFY(box);
        QCOMPARE(box->informativeText(), model.errorString());
        box->close();

        // Replacing the key removes the old one and connects.
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY_CHANGED] = {"yes"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        model.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 15s);
        QCOMPARE(readFile(path + QStringLiteral(".old")), changed);
        const QByteArray replaced = readFile(path);
        QVERIFY2(!replaced.contains(fakeKey) && replaced.contains(host.toUtf8()),
                 replaced.constData());
    }

    void runsTerminalOnServer()
    {
#ifdef Q_OS_WIN
        QSKIP("The test server runs POSIX shells");
#endif
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);
        const QString root = QDir(m_root.path()).canonicalPath();
        const QString sub = root + QStringLiteral("/sub");

        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&m_core, &widget, &connections, QStringLiteral("test"));
        session.start(root);
        QVERIFY(session.isRunning());
        type(*widget.screen(), QStringLiteral("echo on-server-$((40+2))"));
        QTRY_VERIFY2_WITH_TIMEOUT(screenText(*widget.screen()).contains("on-server-42"),
                                  qPrintable(screenText(*widget.screen()).trimmed()), 15s);
        // The terminal keeps the connection open on its own.
        QVERIFY(connections.openConnection(QStringLiteral("test")) != 0);

        if (session.syncState() != TerminalSession::SyncState::Off) {
            QTRY_COMPARE_WITH_TIMEOUT(session.directory(), root, 15s);
            QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
            QVERIFY(session.followPanel(sub));
            QTRY_COMPARE_WITH_TIMEOUT(session.directory(), sub, 15s);
            QSignalSpy changed(&session, &TerminalSession::directoryChanged);
            QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
            type(*widget.screen(), QStringLiteral("cd .."));
            QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, 15s);
            QCOMPARE(changed.first().first().toString(), root);
        }

        type(*widget.screen(), QStringLiteral("exit 4"));
        QTRY_VERIFY_WITH_TIMEOUT(!session.isRunning(), 15s);
        QVERIFY(screenText(*widget.screen()).contains("code 4"));
        QCOMPARE(connections.openConnection(QStringLiteral("test")), quint64(0));
    }

    void terminalFollowsTheActivePanelLocation()
    {
#ifdef Q_OS_WIN
        QSKIP("The test server runs POSIX shells");
#endif
        MainWindow window(&m_core);
        Workspace *tab = window.currentWorkspace();
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        tab->connections()->setPromptHandler(&prompts);
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        const QString root = QDir(m_root.path()).canonicalPath();

        tab->leftPanel()->model()->openAt({}, root);
        tab->rightPanel()->model()->openAt(QStringLiteral("test"), root);
        QTRY_COMPARE_WITH_TIMEOUT(tab->rightPanel()->model()->state(),
                                  DirectoryModel::State::Loaded, 15s);

        tab->rightPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->destination(), QStringLiteral("test"),
                                  15s);
        // The tab names the server's user and host, without the port.
        QCOMPARE(tab->title(), QStringLiteral("alice@test:") + QFileInfo(root).fileName());
        TerminalSession *remote = tab->terminalSession();
        QTRY_VERIFY_WITH_TIMEOUT(screenText(*remote->widget()->screen()).contains(u'$') ||
                                     screenText(*remote->widget()->screen()).contains(u'%') ||
                                     screenText(*remote->widget()->screen()).contains(u'#'),
                                 15s);

        tab->leftPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->destination(), QString(), 15s);
        // The server's shell keeps running in the background.
        QVERIFY(remote->isRunning());
        QVERIFY(tab->terminal() != remote->widget());
    }

    void terminalGoesBackWhenThePanelGoesLocal()
    {
#ifdef Q_OS_WIN
        QSKIP("The test server runs POSIX shells");
#endif
        MainWindow window(&m_core);
        Workspace *tab = window.currentWorkspace();
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        tab->connections()->setPromptHandler(&prompts);
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        const QString root = QDir(m_root.path()).canonicalPath();
        FilePanel *panel = tab->leftPanel();
        panel->view()->setFocus();
        panel->model()->openAt({}, root);
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);

        // Like Cmd+K: the active panel connects; the terminal follows.
        panel->model()->openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->destination(), QStringLiteral("test"),
                                  15s);
        TerminalSession *remote = tab->terminalSession();
        if (remote->syncState() != TerminalSession::SyncState::Off) {
            QTRY_COMPARE_WITH_TIMEOUT(remote->syncState(), TerminalSession::SyncState::Ready, 15s);
            // cd in the server's terminal moves the panel.
            tab->setMode(Workspace::Mode::Terminal);
            type(*remote->widget()->screen(), QStringLiteral("cd sub"));
            // The test server is this computer: /var and /private/var on macOS
            // are the same folder.
            QTRY_COMPARE_WITH_TIMEOUT(QDir(panel->model()->path()).canonicalPath(),
                                      root + QStringLiteral("/sub"), 15s);
            QTRY_COMPARE_WITH_TIMEOUT(remote->syncState(), TerminalSession::SyncState::Ready, 15s);
        }

        // Back to the local disk: the terminal shows the local shell again.
        panel->goToLocalDisk();
        panel->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->destination(), QString(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->destination(), QString(), 15s);
        QVERIFY(tab->terminal() != remote->widget());
    }

    void sshInTheTerminalOpensTheServer()
    {
#ifdef Q_OS_WIN
        QSKIP("Uses the zsh and bash hooks");
#endif
        MainWindow window(&m_core);
        Workspace *tab = window.currentWorkspace();
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret", "secret"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        tab->connections()->setPromptHandler(&prompts);
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        const QString root = QDir(m_root.path()).canonicalPath();
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        view->setFocus();
        panel->model()->openAt({}, root);
        TerminalSession *local = tab->terminalSession();
        QTRY_COMPARE_WITH_TIMEOUT(local->syncState(), TerminalSession::SyncState::Ready, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(local->directory(), root, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(local->syncState(), TerminalSession::SyncState::Ready, 15s);

        for (int round = 0; round < 2; ++round) {
            // A plain ssh opens the server in the panel and the terminal.
            QTest::keyClicks(view, QStringLiteral("ssh test"));
            press(view, Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(panel->model()->destination(), QStringLiteral("test"), 15s);
            QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->destination(), QStringLiteral("test"),
                                      15s);
            TerminalSession *remote = tab->terminalSession();
            QTRY_VERIFY_WITH_TIMEOUT(remote->syncState() == TerminalSession::SyncState::Ready ||
                                         screenText(*remote->widget()->screen()).contains(u'$'),
                                     15s);

            // exit there brings both back to the local disk.
            QTest::keyClicks(view, QStringLiteral("exit"));
            press(view, Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(panel->model()->destination(), QString(), 15s);
            QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession(), local, 15s);
            QCOMPARE(panel->model()->path(), root);
            QVERIFY(!remote->isRunning());
            QTRY_COMPARE_WITH_TIMEOUT(local->syncState(), TerminalSession::SyncState::Ready, 15s);
        }
        QCOMPARE(tab->mode(), Workspace::Mode::Panels);
    }

    void copiesToAndFromTheServer()
    {
#ifdef Q_OS_WIN
        QSKIP("Server paths are this computer's paths in the test");
#endif
        MainWindow window(&m_core);
        Workspace *tab = window.currentWorkspace();
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret", "secret"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        tab->connections()->setPromptHandler(&prompts);
        tab->setCopyQuestionHandler([](CopyJob *job, const dirhatch::ipc::CopyQuestion &q) {
            job->answer(q.questionId(), CopyJob::Action::Cancel);
        });
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        const QString root = QDir(m_root.path()).canonicalPath();
        const QString local = root + QStringLiteral("/local-side");
        const QString server = root + QStringLiteral("/server-side");
        QVERIFY(QDir().mkpath(local) && QDir().mkpath(server));
        writeFile(local + QStringLiteral("/up.txt"), QByteArray(300000, 'u'));

        FilePanel *left = tab->leftPanel();
        FilePanel *right = tab->rightPanel();
        left->view()->setFocus();
        left->model()->openAt({}, local);
        right->model()->openAt(QStringLiteral("test"), server);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->state(), DirectoryModel::State::Loaded, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(left->model()->rowCount(), 2, 15s);
        const int logins = prompts.asked.size();

        // Upload to the server panel's folder, as shown in its path bar.
        press(left->view(), Qt::Key_End);
        QVERIFY(tab->copy(false, right->model()->displayPath()));
        // The method is shown: here SFTP.
        auto *progress = window.findChild<dirhatch::CopyProgressDialog *>();
        QVERIFY(progress);
        QVERIFY2(progress->windowTitle().endsWith(QStringLiteral("SFTP")),
                 qPrintable(progress->windowTitle()));
        QVERIFY(dirhatch::CopyProgressDialog::summary(tab->copyJobs().first())
                    .endsWith(QStringLiteral("(SFTP)")));
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QCOMPARE(readFile(server + QStringLiteral("/up.txt")), QByteArray(300000, 'u'));
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 2, 15s);
        // The panel's connection was used: no new login.
        QCOMPARE(prompts.asked.size(), logins);

        // The keyboard is back in the panel.
        QTRY_VERIFY_WITH_TIMEOUT(left->view()->hasFocus(), 5s);

        // Move it back from the server under a new name.
        right->view()->setFocus();
        QTRY_VERIFY_WITH_TIMEOUT(right->view()->hasFocus(), 5s);
        press(right->view(), Qt::Key_End);
        QVERIFY(tab->copy(true, local + QStringLiteral("/down.txt")));
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QCOMPARE(readFile(local + QStringLiteral("/down.txt")), QByteArray(300000, 'u'));
        QVERIFY(!QFileInfo::exists(server + QStringLiteral("/up.txt")));
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 1, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(left->model()->rowCount(), 3, 15s);

        // A copy on one server: the server copies the data itself.
        writeFile(server + QStringLiteral("/same.txt"), QByteArray(300000, 's'));
        refresh(right);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 2, 15s);
        press(right->view(), Qt::Key_End);
        CopyJob *same =
            tab->copy(false, right->model()->displayPath() + QStringLiteral("/same (2).txt"));
        QVERIFY(same);
        bool onServer = false;
        connect(same, &CopyJob::progressChanged, this,
                [&onServer, same] { onServer = onServer || same->progress().onServer; });
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QVERIFY(onServer);
        QCOMPARE(readFile(server + QStringLiteral("/same (2).txt")), QByteArray(300000, 's'));
        QVERIFY(QFile::remove(server + QStringLiteral("/same.txt")) &&
                QFile::remove(server + QStringLiteral("/same (2).txt")));
        refresh(right);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 1, 15s);

        // "Copy directly" is offered only for another server.
        press(right->view(), Qt::Key_Home);
        QStringList shown;
        const auto checkDialog = [&](const QStringList &texts) {
            QTimer::singleShot(200, this, [&, texts] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog)
                    return;
                auto *edit = dialog->findChild<QLineEdit *>();
                auto *box = dialog->findChild<QCheckBox *>();
                for (const QString &text : texts) {
                    edit->setText(text);
                    shown.append(box->isVisible() ? QStringLiteral("yes") : QStringLiteral("no"));
                }
                dialog->reject();
            });
        };
        writeFile(server + QStringLiteral("/direct.txt"), "d");
        refresh(right);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 2, 15s);
        press(right->view(), Qt::Key_End);
        const QString other = QStringLiteral("ssh://alice@127.0.0.1:%1%2").arg(m_port).arg(local);
        checkDialog({local, right->model()->displayPath(), other});
        press(right->view(), Qt::Key_F5);
        QCOMPARE(shown, (QStringList{"no", "no", "yes"}));

        // Ticked in the dialog: the copy is direct, and the choice is kept.
        QSettings().remove(QStringLiteral("copy/direct"));
        QTimer::singleShot(200, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            dialog->findChild<QLineEdit *>()->setText(other);
            dialog->findChild<QCheckBox *>()->setChecked(true);
            dialog->accept();
        });
        press(right->view(), Qt::Key_F5);
        QCOMPARE(tab->copyJobs().size(), 1);
        CopyJob *job = tab->copyJobs().first();
        QVERIFY(job->spec().direct);
        QVERIFY(QSettings().value(QStringLiteral("copy/direct")).toBool());
        QSettings().remove(QStringLiteral("copy/direct"));

        // It cannot log in (the test server only takes passwords): it fails
        // with an explanation; nothing goes through this computer.
        CopyJob::State state = CopyJob::State::Running;
        QString error;
        connect(job, &CopyJob::finished, this, [&, job] {
            state = job->state();
            error = job->errorString();
        });
        QTRY_VERIFY_WITH_TIMEOUT(state != CopyJob::State::Running, 30s);
        QCOMPARE(state, CopyJob::State::Failed);
        QVERIFY2(
            error.contains(QStringLiteral("agent")) || error.contains(QStringLiteral("log in")) ||
                error.contains(QStringLiteral("rsync")) || error.contains(QStringLiteral("scp")),
            qPrintable(error));
        QVERIFY(!QFileInfo::exists(local + QStringLiteral("/direct.txt")));
        QFile::remove(server + QStringLiteral("/direct.txt"));
        refresh(right);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 1, 15s);

        // New folder and delete on the server: no trash there.
        tab->makeDir(QStringLiteral("on/server"));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(server + QStringLiteral("/on/server")).isDir(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 2, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(right->currentName(), QStringLiteral("on"), 15s);
        QString asked;
        QTimer::singleShot(200, this, [&asked] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                asked = box->informativeText();
                box->defaultButton()->click();
            }
        });
        press(right->view(), Qt::Key_F8);
        QVERIFY2(asked.contains(QStringLiteral("no trash")), qPrintable(asked));
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QVERIFY(!QFileInfo::exists(server + QStringLiteral("/on")));
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 1, 15s);
    }

    void changesPermissionsOnTheServer()
    {
#ifdef Q_OS_WIN
        QSKIP("The test server has no Unix permissions here");
#endif
        MainWindow window(&m_core);
        Workspace *tab = window.currentWorkspace();
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        tab->connections()->setPromptHandler(&prompts);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        const QString folder = QDir(m_root.path()).canonicalPath() + QStringLiteral("/modes");
        QVERIFY(QDir().mkpath(folder));
        const QString file = folder + QStringLiteral("/f.txt");
        writeFile(file, "12345");
        QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));

        FilePanel *panel = tab->leftPanel();
        // The home folder opens first.
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);
        panel->view()->setFocus();
        panel->model()->openAt(QStringLiteral("test"), folder);
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 2, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);
        press(panel->view(), Qt::Key_End);
        tab->startProperties();
        auto *dialog = tab->findChild<dirhatch::PropertiesDialog *>();
        QVERIFY(dialog);
        auto *octal = dialog->findChild<QLineEdit *>(QStringLiteral("octal"));
        QTRY_COMPARE_WITH_TIMEOUT(octal->text(), QStringLiteral("600"), 15s);
        octal->selectAll();
        QTest::keyClicks(octal, QStringLiteral("640"));
        QTest::keyClick(octal, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::permissions(file) & QFile::ReadGroup, 15s);
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        // The panel's connection was used.
        QCOMPARE(prompts.asked.count(dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD), 1);
    }

    void countsFolderSizesOnTheServer()
    {
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);
        const QString folder = m_root.filePath(QStringLiteral("sizes"));
        for (int i = 0; i < 10; ++i) {
            const QString sub = folder + QStringLiteral("/d%1/sub").arg(i);
            QVERIFY(QDir().mkpath(sub));
            writeFile(sub + QStringLiteral("/f"), QByteArray(100 * i, 'x'));
        }
        DirectoryModel model(&m_core, &connections);
        // In the home folder: on Windows, server paths differ from local ones.
        model.openAt(QStringLiteral("test"), {}, QStringLiteral("sizes"));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 15s);
        QVERIFY(model.countFolderSizes());
        QCOMPARE(model.foldersToCount(), 10);
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 15s);
        for (int i = 0; i < 10; ++i)
            QCOMPARE(model.index(i + 1, DirectoryModel::SizeColumn).data().toString(),
                     QLocale().formattedDataSize(100 * i));
    }

    void remembersTheForwardAgentAnswer()
    {
#ifdef Q_OS_WIN
        QSKIP("Starts ssh-agent on a Unix socket");
#endif
        const QString sshAgent = QStandardPaths::findExecutable(QStringLiteral("ssh-agent"));
        if (sshAgent.isEmpty())
            QSKIP("needs ssh-agent");
        // A running agent (no keys needed): only then is there a question.
        QTemporaryDir socketDir(QDir::tempPath() + QStringLiteral("/dha-XXXXXX"));
        const QString socket = socketDir.filePath(QStringLiteral("a"));
        QProcess agent;
        agent.start(sshAgent, {QStringLiteral("-D"), QStringLiteral("-a"), socket});
        QVERIFY(agent.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(socket), 10s);
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("HOME"), m_home.path());
        env.insert(QStringLiteral("SSH_AUTH_SOCK"), socket);
        core.setEnvironment(env);
        core.start();
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 10s);

        // Not in ~/.ssh/config: asked after logging in.
        const QString destination = QStringLiteral("ssh://alice@127.0.0.1:%1").arg(m_port);
        ConnectionManager::forgetForwardAgentAnswers();
        using Kind = dirhatch::ipc::ConnectPrompt::Kind;
        const auto connectOnce = [&](const QString &answer) {
            ScriptedPrompts prompts;
            prompts.answers[Kind::KIND_PASSWORD] = {"secret"};
            prompts.answers[Kind::KIND_HOST_KEY] = {"yes"};
            if (!answer.isEmpty())
                prompts.answers[Kind::KIND_FORWARD_AGENT] = {answer};
            ConnectionManager connections(&core);
            connections.setPromptHandler(&prompts);
            quint64 id = 0;
            connections.connect(destination, this, [&](quint64 got, const QString &) { id = got; });
            [&] { QTRY_VERIFY_WITH_TIMEOUT(id != 0, 15s); }();
            return prompts.asked.count(Kind::KIND_FORWARD_AGENT);
        };
        QCOMPARE(connectOnce(QStringLiteral("yes;remember")), 1);
        QCOMPARE(QSettings().value(ConnectionManager::forwardAgentKey(destination)),
                 QVariant(true));
        // Remembered: not asked again.
        QCOMPARE(connectOnce({}), 0);
        // Forgotten: asked again; without "remember" nothing is kept.
        ConnectionManager::forgetForwardAgentAnswers();
        QCOMPARE(connectOnce(QStringLiteral("no")), 1);
        QVERIFY(!QSettings().contains(ConnectionManager::forwardAgentKey(destination)));
        agent.kill();
        agent.waitForFinished();
    }

    void forwardingTheAgentIsNotTheDefault()
    {
        QWidget parent;
        dirhatch::DialogPromptHandler handler(&parent);
        dirhatch::ipc::ConnectPrompt prompt;
        prompt.setKind(dirhatch::ipc::ConnectPrompt::Kind::KIND_FORWARD_AGENT);
        prompt.setMessage(QStringLiteral("Forward?"));
        std::optional<QString> answer;
        handler.ask(prompt, [&](std::optional<QString> reply) { answer = reply; });
        QTimer::singleShot(200, this, [] {
            if (QWidget *dialog = QApplication::activeModalWidget())
                QTest::keyClick(dialog, Qt::Key_Return);
        });
        QTRY_VERIFY_WITH_TIMEOUT(answer.has_value(), 5s);
        QCOMPARE(*answer, QStringLiteral("no;remember"));
    }

    void rootLendSwitchesThePanels()
    {
#ifdef Q_OS_WIN
        QSKIP("Lends on this computer are for macOS and Linux; the stand-in below reads local "
              "paths over SFTP");
#endif
        // A lend is a connection ID to the UI. Tests cannot make folders
        // that root owns, so a connection to the test server stands in for
        // a lend on this computer (it serves the same files).
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_HOST_KEY] = {"yes"};
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);
        DirectoryModel server(&m_core, &connections);
        server.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(server.state(), DirectoryModel::State::Loaded, 15s);
        const quint64 standIn = server.connectionId();

        QTemporaryDir local;
        writeFile(QDir(local.path()).filePath(QStringLiteral("mine.txt")), "x");
        FilePanel panel(&m_core, &connections);
        panel.model()->openAt({}, local.path());
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->state(), DirectoryModel::State::Loaded, 15s);
        auto *badge = panel.findChild<QLabel *>(QStringLiteral("userBadge"));
        QVERIFY(badge);
        QVERIFY(!panel.model()->isLend());
        QVERIFY(!badge->isVisibleTo(&panel));

        QSignalSpy changed(&connections, &ConnectionManager::lendChanged);
        connections.setLend({}, standIn, QStringLiteral("root@here"));
        QCOMPARE(changed.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(panel.model()->isLend(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->state(), DirectoryModel::State::Loaded, 15s);
        QCOMPARE(panel.model()->connectionId(), standIn);
        QVERIFY(panel.model()->isLocal());
        QVERIFY(names(*panel.model()).contains(QStringLiteral("mine.txt")));
        QVERIFY(badge->isVisibleTo(&panel));

        // The lend ends (the root shell exited): back to the user.
        connections.clearLend({});
        QTRY_VERIFY_WITH_TIMEOUT(!panel.model()->isLend(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->state(), DirectoryModel::State::Loaded, 15s);
        QCOMPARE(panel.model()->connectionId(), 0u);
        QVERIFY(!badge->isVisibleTo(&panel));
    }

    void reportsLostConnection()
    {
        ScriptedPrompts prompts;
        prompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        ConnectionManager connections(&m_core);
        connections.setPromptHandler(&prompts);
        DirectoryModel model(&m_core, &connections);
        model.openAt(QStringLiteral("test"), {});
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 15s);
#ifndef Q_OS_WIN
        TerminalWidget widget;
        TerminalSession terminal(&m_core, &widget, &connections, QStringLiteral("test"));
        terminal.start({});
        type(*widget.screen(), QStringLiteral("echo ready-$((1+1))"));
        QTRY_VERIFY2_WITH_TIMEOUT(screenText(*widget.screen()).contains("ready-2"),
                                  qPrintable(screenText(*widget.screen()).trimmed()), 15s);
#endif

        // Another connection, whose panel counts folder sizes when it is lost.
        ScriptedPrompts countingPrompts;
        countingPrompts.answers[dirhatch::ipc::ConnectPrompt::Kind::KIND_PASSWORD] = {"secret"};
        ConnectionManager countingConnections(&m_core);
        countingConnections.setPromptHandler(&countingPrompts);
        DirectoryModel counting(&m_core, &countingConnections);
        const QString folder = m_root.filePath(QStringLiteral("lost-counting"));
        for (int i = 0; i < 10; ++i)
            QVERIFY(QDir().mkpath(folder + QStringLiteral("/d%1").arg(i)));
        counting.openAt(QStringLiteral("test"), {}, QStringLiteral("lost-counting"));
        QTRY_COMPARE_WITH_TIMEOUT(counting.rowCount(), 11, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(counting.state(), DirectoryModel::State::Loaded, 15s);

        // The server goes away (this ends the test server).
        m_sshd.closeWriteChannel();
        QVERIFY(m_sshd.waitForFinished(5000));
        model.reload();
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Failed, 15s);
        QVERIFY2(model.errorString().contains(QStringLiteral("lost")),
                 qPrintable(model.errorString()));
#ifndef Q_OS_WIN
        QTRY_VERIFY_WITH_TIMEOUT(!terminal.isRunning(), 15s);
        QVERIFY2(screenText(*widget.screen()).contains("connection to the server was lost"),
                 qPrintable(screenText(*widget.screen())));
#endif

        // Counting folder sizes stops, and says so once.
        QSignalSpy countingFailed(&counting, &DirectoryModel::countingFailed);
        QVERIFY(counting.countFolderSizes());
        QTRY_VERIFY_WITH_TIMEOUT(!counting.isCounting(), 15s);
        QCOMPARE(countingFailed.count(), 1);
        QVERIFY2(countingFailed.first().first().toString().contains(QStringLiteral("lost")),
                 qPrintable(countingFailed.first().first().toString()));

        // Reloading again tries to reconnect.
        model.reload();
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Connecting, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Failed, 15s);
        QVERIFY2(model.errorString().contains(QStringLiteral("connect")),
                 qPrintable(model.errorString()));
    }

private:
    QTemporaryDir m_home;
    QTemporaryDir m_root;
    QProcess m_sshd;
    int m_port = 0;
    CoreClient m_core{QStringLiteral(DIRHATCH_CORE_PROGRAM)};
};

QTEST_MAIN(TestRemote)
#include "tst_remote.moc"
