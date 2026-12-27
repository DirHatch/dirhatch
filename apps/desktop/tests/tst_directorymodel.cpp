// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"
#include "directorymodel.h"

#include <QDateTime>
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

void touch(const QString &path, const QByteArray &data = {})
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    file.write(data);
}

QStringList markedNames(const DirectoryModel &model)
{
    QStringList result;
    for (int row = 0; row < model.rowCount(); ++row) {
        if (model.isMarked(row))
            result.append(model.index(row, 0).data(DirectoryModel::NameRole).toString());
    }
    return result;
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

    void sortsHidesAndMarks()
    {
        using SortKey = DirectoryModel::SortKey;
        const QDir dir(m_root.filePath(QStringLiteral("sorting")));
        QVERIFY(dir.mkpath(QStringLiteral("sub")));
        // Name, size, and age in hours.
        const struct
        {
            const char *name;
            int size;
            int age;
        } files[] = {{"b.txt", 3, 3}, {"a.LOG", 10, 4}, {"c", 1, 1}, {".hidden", 0, 2}};
        const QDateTime now = QDateTime::currentDateTime();
        for (const auto &f : files) {
            const QString path = dir.filePath(QLatin1String(f.name));
            touch(path, QByteArray(f.size, 'x'));
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(
                file.setFileTime(now.addSecs(-3600 * f.age), QFileDevice::FileModificationTime));
        }
        DirectoryModel model(&m_core);
        model.open(dir.path());
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(names(model), QStringList({"..", "sub", ".hidden", "a.LOG", "b.txt", "c"}));

        // Folders stay first.
        model.setSort(SortKey::Extension, false);
        QCOMPARE(names(model), QStringList({"..", "sub", ".hidden", "c", "a.LOG", "b.txt"}));
        model.setSort(SortKey::Size, true);
        QCOMPARE(names(model), QStringList({"..", "sub", "a.LOG", "b.txt", "c", ".hidden"}));
        model.setSort(SortKey::Modified, true);
        QCOMPARE(names(model), QStringList({"..", "sub", "c", ".hidden", "b.txt", "a.LOG"}));
        model.setSort(SortKey::Name, true);
        QCOMPARE(names(model), QStringList({"..", "sub", "c", "b.txt", "a.LOG", ".hidden"}));

        // Masks ignore case; folders only when asked.
        model.setSort(SortKey::Name, false);
        QCOMPARE(model.markMatching(QStringLiteral("*.log, *.txt s*"), true), 2);
        QCOMPARE(markedNames(model), QStringList({"a.LOG", "b.txt"}));
        QCOMPARE(model.markMatching(QStringLiteral("s*"), true, true), 1);
        QCOMPARE(markedNames(model), QStringList({"sub", "a.LOG", "b.txt"}));
        model.invertMarks();
        QCOMPARE(markedNames(model), QStringList({"sub", ".hidden", "c"}));
        model.invertMarks(true);
        QCOMPARE(markedNames(model), QStringList({"a.LOG", "b.txt"}));
        model.markAll();
        QCOMPARE(markedNames(model), QStringList({"sub", ".hidden", "a.LOG", "b.txt", "c"}));
        QCOMPARE(model.markMatching(QStringLiteral("s* .*"), false), 1);
        QCOMPARE(model.markMatching(QStringLiteral("s* .*"), false, true), 1);
        QCOMPARE(model.markedCount(), 3);

        // Hidden names go with the next listing.
        model.setShowHidden(false);
        model.reload();
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(names(model), QStringList({"..", "sub", "a.LOG", "b.txt", "c"}));
        QCOMPARE(model.entryCount(), 4);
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
