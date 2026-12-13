// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <QDir>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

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
