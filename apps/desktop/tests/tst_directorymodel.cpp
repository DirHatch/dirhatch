// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"
#include "directorymodel.h"

#include <QDir>
#include <QFile>
#include <QPersistentModelIndex>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using namespace std::chrono_literals;

namespace {

void touch(const QString &path)
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
}

QStringList names(const DirectoryModel &model)
{
    QStringList result;
    for (int row = 0; row < model.rowCount(); ++row)
        result.append(model.index(row, 0).data(DirectoryModel::NameRole).toString());
    return result;
}

} // namespace

class TestDirectoryModel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY(m_root.isValid());
        const QDir root(m_root.path());
        QVERIFY(root.mkpath(QStringLiteral("small/adir")));
        QVERIFY(root.mkpath(QStringLiteral("small/Zdir")));
        for (const char *name : {"b", "A", "c.txt"})
            touch(root.filePath(QStringLiteral("small/") + QLatin1String(name)));
#ifdef Q_OS_UNIX
        QVERIFY(QFile::link(QStringLiteral("adir"), root.filePath(QStringLiteral("small/link"))));
#endif
        QVERIFY(root.mkpath(QStringLiteral("big")));
        for (int i = 0; i < BigCount; ++i)
            touch(root.filePath(QStringLiteral("big/file-%1").arg(i)));

        m_core.start();
        QTRY_COMPARE_WITH_TIMEOUT(m_core.state(), CoreClient::State::Ready, 10s);
    }

    void listsFoldersFirstSortedByName()
    {
        DirectoryModel model(&m_core);
        model.open(m_root.filePath(QStringLiteral("small")));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);

        QStringList expected{"..", "adir"};
#ifdef Q_OS_UNIX
        expected << "link"; // a link to a folder counts as a folder
#endif
        expected << "Zdir" << "A" << "b" << "c.txt";
        QCOMPARE(names(model), expected);
        QCOMPARE(QDir(model.path()), QDir(m_root.filePath(QStringLiteral("small"))));
        QVERIFY(model.index(0, 0).data(DirectoryModel::IsParentRole).toBool());
        QVERIFY(model.index(1, 0).data(DirectoryModel::IsDirectoryRole).toBool());
        QVERIFY(
            !model.index(expected.size() - 1, 0).data(DirectoryModel::IsDirectoryRole).toBool());
    }

    void loadsManyEntriesAcrossPagesKeepingCurrentRow()
    {
        DirectoryModel model(&m_core);
        QSignalSpy inserted(&model, &DirectoryModel::rowsInserted);
        model.open(m_root.filePath(QStringLiteral("big")));
        QTRY_VERIFY_WITH_TIMEOUT(model.entryCount() > 0, 10s);

        // A row picked while loading must still hold the same entry afterwards.
        const QPersistentModelIndex picked = model.index(model.rowCount() - 1, 0);
        const QString pickedName = picked.data(DirectoryModel::NameRole).toString();

        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(model.entryCount(), BigCount);
        QVERIFY2(inserted.count() > 1, "entries should arrive in several pages");
        QCOMPARE(picked.data(DirectoryModel::NameRole).toString(), pickedName);

        const QStringList all = names(model);
        for (qsizetype i = 2; i < all.size(); ++i)
            QVERIFY2(all[i - 1].compare(all[i], Qt::CaseInsensitive) < 0,
                     qPrintable(all[i - 1] + " before " + all[i]));
    }

    void opensChildAndSelectsItAfterGoingBack()
    {
        DirectoryModel model(&m_core);
        model.open(m_root.filePath(QStringLiteral("small")));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);

        model.openChild(QStringLiteral("adir"));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(QDir(model.path()), QDir(m_root.filePath(QStringLiteral("small/adir"))));
        QCOMPARE(names(model), QStringList{".."});

        QSignalSpy current(&model, &DirectoryModel::currentNameLoaded);
        model.openParent();
        QTRY_COMPARE_WITH_TIMEOUT(current.count(), 1, 10s);
        const int row = current.first().first().toInt();
        QCOMPARE(model.index(row, 0).data(DirectoryModel::NameRole).toString(), "adir");
    }

    void failedOpenKeepsCurrentFolder()
    {
        DirectoryModel model(&m_core);
        model.open(m_root.filePath(QStringLiteral("small")));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        const QString path = model.path();
        const QStringList before = names(model);

        model.openChild(QStringLiteral("does-not-exist"));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Failed, 10s);
        QVERIFY(!model.errorString().isEmpty());
        QCOMPARE(model.path(), path);
        QCOMPARE(names(model), before);
    }

    void newOpenReplacesRunningOne()
    {
        DirectoryModel model(&m_core);
        model.open(m_root.filePath(QStringLiteral("big")));
        model.open(m_root.filePath(QStringLiteral("small")));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(QDir(model.path()), QDir(m_root.filePath(QStringLiteral("small"))));
        QVERIFY(model.entryCount() < 10);
    }

    void restartMarksListingInterrupted()
    {
        DirectoryModel model(&m_core);
        model.open(m_root.filePath(QStringLiteral("big")));
        m_core.restart();
        QCOMPARE(model.state(), DirectoryModel::State::Failed);
        QTRY_COMPARE_WITH_TIMEOUT(m_core.state(), CoreClient::State::Ready, 10s);
    }

private:
    static constexpr int BigCount = 5000;
    QTemporaryDir m_root;
    CoreClient m_core{QStringLiteral(DIRHATCH_CORE_PROGRAM)};
};

QTEST_MAIN(TestDirectoryModel)
#include "tst_directorymodel.moc"
