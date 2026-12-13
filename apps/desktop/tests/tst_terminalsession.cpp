// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"
#include "terminalsession.h"
#include "terminalwidget.h"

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
