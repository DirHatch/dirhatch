// SPDX-License-Identifier: MPL-2.0

#include "buildinfo.h"
#include "coreclient.h"

#include <QTest>

#include <memory>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <csignal>
#endif

using dirhatch::CoreClient;
using namespace std::chrono_literals;

class TestCoreClient : public QObject
{
    Q_OBJECT

private slots:
    void connectsToCore()
    {
        CoreClient client(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        client.start();
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Ready, 10s);
        QCOMPARE(client.coreVersion(), QString::fromLatin1(dirhatch::buildinfo::Version));
    }

    void reportsMissingCore()
    {
        CoreClient client(QStringLiteral("does-not-exist/dirhatch-core"));
        client.start();
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Failed, 10s);
        QVERIFY(!client.errorString().isEmpty());
    }

#ifdef Q_OS_UNIX
    void coreExitsWhenClientIsDestroyed()
    {
        auto client = std::make_unique<CoreClient>(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        client->start();
        QTRY_COMPARE_WITH_TIMEOUT(client->state(), CoreClient::State::Ready, 10s);
        const pid_t pid = pid_t(client->processId());
        client.reset();
        QCOMPARE(::kill(pid, 0), -1);
        QCOMPARE(errno, ESRCH);
    }

    void reportsCrashedCore()
    {
        CoreClient client(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        client.start();
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Ready, 10s);
        ::kill(pid_t(client.processId()), SIGKILL);
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Failed, 10s);

        client.restart();
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Ready, 10s);
    }

    void detectsHungCoreAndRestarts()
    {
        CoreClient client(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        client.setHeartbeat(50ms, 300ms);
        client.start();
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Ready, 10s);

        // A stopped process keeps its pipes open, like a hung one.
        const pid_t pid = pid_t(client.processId());
        ::kill(pid, SIGSTOP);
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Unresponsive, 10s);
        ::kill(pid, SIGCONT);
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Ready, 10s);

        ::kill(pid, SIGSTOP);
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Unresponsive, 10s);
        client.restart();
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), CoreClient::State::Ready, 10s);
        QVERIFY(client.processId() != pid);
    }
#endif
};

QTEST_GUILESS_MAIN(TestCoreClient)
#include "tst_coreclient.moc"
