// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"
#include "mainwindow.h"
#include "terminalsession.h"

#include <QDir>
#include <QFileInfo>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>

using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using dirhatch::MainWindow;
using dirhatch::TerminalSession;
using namespace std::chrono_literals;

namespace {

QString canonical(const QString &path)
{
    return QFileInfo(path).canonicalFilePath();
}

} // namespace

class TestMainWindow : public QObject
{
    Q_OBJECT

private slots:
    void terminalFollowsTheActivePanel()
    {
#ifdef Q_OS_WIN
        QSKIP("Panel sync supports zsh and bash");
#endif
        QTemporaryDir root;
        const QDir base(canonical(root.path()));
        const QString left = base.filePath(QStringLiteral("left"));
        const QString right = base.filePath(QStringLiteral("right"));
        QVERIFY(base.mkpath(left) && base.mkpath(right));

        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        core.start();
        TerminalSession *session = window.terminalSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        window.leftPanel()->view()->setFocus();

        // A folder opened in the active (left) panel.
        window.leftPanel()->model()->open(left);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), left, 15s);

        // The inactive panel does not move the terminal...
        window.rightPanel()->model()->open(right);
        QTRY_COMPARE_WITH_TIMEOUT(window.rightPanel()->model()->state(),
                                  DirectoryModel::State::Loaded, 15s);
        QCOMPARE(canonical(session->directory()), left);

        // ...until it becomes the active one.
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        window.rightPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), right, 15s);

        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        window.leftPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), left, 15s);
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
