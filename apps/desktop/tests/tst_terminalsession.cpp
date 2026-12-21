// SPDX-License-Identifier: MPL-2.0

#include "connectionmanager.h"
#include "coreclient.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <QDir>
#include <QFileInfo>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

using dirhatch::CoreClient;
using dirhatch::TerminalScreen;
using dirhatch::TerminalSession;
using dirhatch::TerminalWidget;
using namespace std::chrono_literals;

namespace {

QStringList allLines(const TerminalScreen &screen)
{
    QStringList lines;
    const qint64 end = screen.screenTopLine() + screen.rows();
    for (qint64 line = screen.firstLine(); line < end; ++line)
        lines.append(screen.text(line, 0, line, screen.cols()).trimmed());
    return lines;
}

void type(TerminalScreen &screen, const QString &text)
{
    for (const QChar c : text) {
        if (c == u'\r')
            screen.sendKey(Qt::Key_Return, {}, {});
        else
            screen.sendKey(0, {}, QString(c));
    }
}

QString canonical(const QString &path)
{
    return QFileInfo(path).canonicalFilePath();
}

} // namespace

class TestTerminalSession : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        m_core.start();
        QTRY_COMPARE_WITH_TIMEOUT(m_core.state(), CoreClient::State::Ready, 10s);
    }

    void runsCommandsAndRestartsAfterExit()
    {
        QTemporaryDir folder;
        TerminalWidget widget;
        widget.resize(800, 400);
        widget.show();
        TerminalSession session(&m_core, &widget);
        QSignalSpy running(&session, &TerminalSession::runningChanged);

        session.start(folder.path());
        QVERIFY(session.isRunning());
        // Typed before the shell is ready: must not be lost.
        type(*widget.screen(), "echo dirhatch-ok\r");
        QTRY_VERIFY_WITH_TIMEOUT(allLines(*widget.screen()).contains("dirhatch-ok"), 15s);

        type(*widget.screen(), "exit 3\r");
        QTRY_VERIFY_WITH_TIMEOUT(!session.isRunning(), 15s);
        QVERIFY(allLines(*widget.screen()).join(u'\n').contains("code 3"));

        type(*widget.screen(), "\r");
        QVERIFY(session.isRunning());
        type(*widget.screen(), "exit\r");
        QTRY_VERIFY_WITH_TIMEOUT(!session.isRunning(), 15s);
        QCOMPARE(running.count(), 4);
    }

    void commandWaitsForTheFirstPrompt()
    {
#ifdef Q_OS_WIN
        QSKIP("Prompt marks need zsh or bash");
#endif
        QTemporaryDir folder;
        const QString base = canonical(folder.path());
        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&m_core, &widget);
        // Run it the moment the shell has started, before its first prompt.
        bool sent = false;
        TerminalSession::RunResult result = TerminalSession::RunResult::Busy;
        connect(&session, &TerminalSession::syncStateChanged, &session, [&] {
            if (!sent && session.syncState() == TerminalSession::SyncState::Waiting) {
                sent = true;
                result = session.runCommand(QStringLiteral("touch made-at-start"));
            }
        });
        session.start(base);
        QTRY_VERIFY_WITH_TIMEOUT(sent, 15s);
        QCOMPARE(result, TerminalSession::RunResult::Started);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(base + QStringLiteral("/made-at-start")), 15s);
        QTRY_VERIFY_WITH_TIMEOUT(!session.isCommandRunning(), 15s);
    }

    void followsThePanelFromTheFirstPrompt()
    {
#ifdef Q_OS_WIN
        QSKIP("Panel sync supports zsh and bash");
#endif
        QTemporaryDir root;
        const QString base = canonical(root.path());
        const QString sub = QDir(base).filePath(QStringLiteral("opened later"));
        QVERIFY(QDir().mkpath(sub));
        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&m_core, &widget);
        QSignalSpy changed(&session, &TerminalSession::directoryChanged);

        // The panel moves on while the shell starts: the shell goes there at
        // its first prompt.
        session.start(base);
        QVERIFY(session.followPanel(sub));
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session.directory()), sub, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
        // The folder it started in is not reported: the panel would go back.
        for (const QList<QVariant> &args : std::as_const(changed))
            QCOMPARE(canonical(args.first().toString()), sub);
    }

    void shellWithoutHooksStillMovesThePanel()
    {
#ifdef Q_OS_WIN
        QSKIP("Uses /bin/sh");
#endif
        // sh gets no hooks: no prompt marks, so nothing waits for them.
        const QByteArray shell = qgetenv("SHELL");
        qputenv("SHELL", "/bin/sh");
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        core.start();
        qputenv("SHELL", shell);
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 10s);
        QTemporaryDir root;
        const QString base = canonical(root.path());
        const QString sub = QDir(base).filePath(QStringLiteral("sub"));
        const QString other = QDir(base).filePath(QStringLiteral("other"));
        QVERIFY(QDir().mkpath(sub) && QDir().mkpath(other));
        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&core, &widget);
        QSignalSpy changed(&session, &TerminalSession::directoryChanged);

        // The panel moves while the shell starts; then the shell reports a
        // folder itself (OSC 7, as fish does).
        session.start(base);
        QVERIFY(session.followPanel(other));
        type(*widget.screen(), "cd sub; printf '\\033]7;file://localhost%s\\007' \"$PWD\"\r");
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, 15s);
        QCOMPARE(canonical(changed.first().first().toString()), sub);
    }

    void followsFoldersBothWays()
    {
#ifdef Q_OS_WIN
        QSKIP("Panel sync supports zsh and bash");
#endif
        QTemporaryDir root;
        const QString base = canonical(root.path());
        const QString sub = QDir(base).filePath(QStringLiteral("it's a folder"));
        QVERIFY(QDir().mkpath(sub));

        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&m_core, &widget);
        session.start(base);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session.directory()), base, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);

        // Panel -> terminal, with a quote in the folder name. No cd command
        // may stay on the screen (hidden on zsh, erased on bash).
        QVERIFY(session.followPanel(sub));
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session.directory()), sub, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
        QVERIFY2(!allLines(*widget.screen()).join(u'\n').contains("cd --"),
                 qPrintable(allLines(*widget.screen()).join(u'\n')));
        QVERIFY2(!session.followPanel(sub), "already there");

        // Terminal -> panel.
        QSignalSpy changed(&session, &TerminalSession::directoryChanged);
        type(*widget.screen(), "cd ..\r");
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, 15s);
        QCOMPARE(canonical(changed.first().first().toString()), base);

        // Never type into a running command.
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
        type(*widget.screen(), "sleep 1\r");
        QCOMPARE(session.syncState(), TerminalSession::SyncState::Waiting);
        QVERIFY(!session.followPanel(sub));
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);

        // Also not when the command prints prompt marks: they lack the
        // terminal's token.
        type(*widget.screen(),
             "printf '\\033]133;A\\007\\033]133;B\\007fake-%s\\n' marks; sleep 2\r");
        QTRY_VERIFY_WITH_TIMEOUT(allLines(*widget.screen()).contains("fake-marks"), 15s);
        QCOMPARE(session.syncState(), TerminalSession::SyncState::Waiting);
        QVERIFY(!session.followPanel(sub));
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
    }

    void folderNamesCannotRunCommands_data()
    {
        QTest::addColumn<QString>("shell");
        QTest::addColumn<QString>("name");
        const QList<QPair<const char *, QString>> names = {
            {"Ctrl+U", QStringLiteral("a\x15touch injected\r")},
            {"Ctrl+C", QStringLiteral("a\x03touch injected\n")},
            {"quote", QStringLiteral("a'\x01; touch injected;'!!\\")},
            {"Alt+#", QStringLiteral("a") + QChar(0xa3) + QStringLiteral("touch injected;#")},
        };
        for (const char *shell : {"bash", "zsh"}) {
            for (const auto &[key, name] : names)
                QTest::addRow("%s, %s", shell, key) << QString::fromLatin1(shell) << name;
        }
    }

    void folderNamesCannotRunCommands()
    {
#ifdef Q_OS_WIN
        QSKIP("Windows has no such names");
#endif
        QFETCH(QString, shell);
        QFETCH(QString, name);
        const QString program = QStandardPaths::findExecutable(shell);
        if (program.isEmpty())
            QSKIP("This shell is not installed");

        QTemporaryDir root;
        const QString base = canonical(root.path());
        const QString sub = base + u'/' + name;
        QVERIFY(QDir().mkpath(sub));

        // A core with this shell, no startup files, and no UTF-8 locale.
        const QList<QPair<const char *, QByteArray>> variables = {
            {"SHELL", program.toUtf8()}, {"HOME", base.toUtf8()}, {"LC_ALL", "C"}};
        QList<QPair<const char *, QByteArray>> before;
        for (const auto &[variable, value] : variables) {
            before.append({variable, qgetenv(variable)});
            qputenv(variable, value);
        }
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        core.start();
        for (const auto &[variable, value] : std::as_const(before))
            value.isNull() ? qunsetenv(variable) : qputenv(variable, value);
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 10s);

        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&core, &widget);
        session.start(base);
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
        QVERIFY(session.followPanel(sub));
        // The shell is in the folder, and nothing else has happened.
        QTRY_COMPARE_WITH_TIMEOUT(session.directory(), sub, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
        QCOMPARE(QDir(base).entryList({QStringLiteral("injected")}).size(), 0);
        QCOMPARE(QDir(sub).entryList({QStringLiteral("injected")}).size(), 0);
    }

    void onlyTheShellCanOpenServers()
    {
#ifdef Q_OS_WIN
        QSKIP("The hooks support zsh and bash");
#endif
        QTemporaryDir folder;
        TerminalWidget widget;
        widget.resize(800, 400);
        TerminalSession session(&m_core, &widget);
        QSignalSpy server(&session, &TerminalSession::serverRequested);
        session.start(canonical(folder.path()));
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);

        // Printed text, for example from a file or a server.
        widget.screen()->write("\x1b]6973;ssh;evil.example\x07\x1b]6973;ssh;;evil.example\x07"
                               "\x1b]6973;ssh;1;evil.example\x07");
        QCOMPARE(server.count(), 0);
        // The shell itself.
        type(*widget.screen(), "unset -f ssh; unset __dirhatch_hooked; . " +
                                   session.integrationScript() + "; ssh good.example\r");
        QTRY_COMPARE_WITH_TIMEOUT(server.count(), 1, 15s);
        QCOMPARE(server.first().first().toString(), QStringLiteral("good.example"));
    }

    void tracksShellsAndRefusesFakeLends()
    {
#ifdef Q_OS_WIN
        QSKIP("The hooks support zsh and bash");
#else
        if (getuid() == 0)
            QSKIP("Must run as a normal user");
        TerminalWidget widget;
        widget.resize(800, 400);
        dirhatch::ConnectionManager connections(&m_core);
        TerminalSession session(&m_core, &widget, &connections);
        session.start({});
        QTRY_COMPARE_WITH_TIMEOUT(session.syncState(), TerminalSession::SyncState::Ready, 15s);
        QVERIFY(!session.user().isEmpty());
        QVERIFY(!session.isRoot());
        QVERIFY(!session.isOtherUser());

        // Any program can print these codes: a "root shell" that is not one,
        // and a lend whose folder root does not own. The core refuses it.
        QSignalSpy users(&session, &TerminalSession::userChanged);
        QSignalSpy messages(&session, &TerminalSession::lendMessage);
        type(*widget.screen(), "printf '\\033]6973;user;0;root;999999\\007\\033]6973;lend;"
                               "/tmp/dirhatch-lend.fake1;0123456789abcdef0123456789abcdef"
                               "\\007'; sleep 3\r");
        QTRY_VERIFY_WITH_TIMEOUT(session.isRoot(), 15s);
        QVERIFY(session.isOtherUser());
        QTRY_COMPARE_WITH_TIMEOUT(messages.count(), 1, 15s);
        QVERIFY2(messages.first().first().toString().contains("/tmp/dirhatch-lend.fake1"),
                 qPrintable(messages.first().first().toString()));
        QCOMPARE(connections.lend({}), 0u);

        // The shell DirHatch started prints its prompt again: the other
        // shell has exited.
        QTRY_VERIFY_WITH_TIMEOUT(!session.isRoot(), 15s);
        QVERIFY(!session.isOtherUser());
        QVERIFY(users.count() >= 2);
#endif
    }

    void coreRestartClosesShell()
    {
        TerminalWidget widget;
        TerminalSession session(&m_core, &widget);
        session.start({});
        QVERIFY(session.isRunning());
        m_core.restart();
        QVERIFY(!session.isRunning());
        QVERIFY(allLines(*widget.screen()).join(u'\n').contains("core stopped"));
        QTRY_COMPARE_WITH_TIMEOUT(m_core.state(), CoreClient::State::Ready, 10s);
    }

private:
    CoreClient m_core{QStringLiteral(DIRHATCH_CORE_PROGRAM)};
};

QTEST_MAIN(TestTerminalSession)
#include "tst_terminalsession.moc"
