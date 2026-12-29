// SPDX-License-Identifier: MPL-2.0

#include "coreclient.h"
#include "directorymodel.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QPersistentModelIndex>
#include <QScopeGuard>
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

    void countsFolderSizes()
    {
        using SortKey = DirectoryModel::SortKey;
        const QDir dir(m_root.filePath(QStringLiteral("counting")));
        for (const char *name : {"big/sub", "empty", "locked/inside", "mid", "part/locked"})
            QVERIFY(dir.mkpath(QLatin1String(name)));
        touch(dir.filePath(QStringLiteral("big/sub/x")), QByteArray(3000, 'x'));
        touch(dir.filePath(QStringLiteral("big/y")), QByteArray(1000, 'x'));
        touch(dir.filePath(QStringLiteral("mid/x")), QByteArray(500, 'x'));
        touch(dir.filePath(QStringLiteral("part/x")), QByteArray(10, 'x'));
        touch(dir.filePath(QStringLiteral("file")), QByteArray(7, 'x'));
#ifdef Q_OS_UNIX
        QVERIFY(QFile::link(QStringLiteral("big"), dir.filePath(QStringLiteral("link"))));
#endif
        DirectoryModel model(&m_core);
        const auto row = [&model](const char *name) {
            return int(names(model).indexOf(QLatin1String(name)));
        };
        const auto size = [&](const char *name) {
            return model.index(row(name), DirectoryModel::SizeColumn).data().toString();
        };
        const auto bytes = [](qint64 n) { return QLocale().formattedDataSize(n); };
        QVERIFY(!model.countFolderSizes()); // nothing is open
        model.open(dir.path());
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(size("big"), QString());

        // Only the marked folders, if there are any. The marked size has them.
        model.markNames({QStringLiteral("mid"), QStringLiteral("file")});
        QCOMPARE(model.markedSize(), quint64(7));
        QVERIFY(model.countFolderSizes());
        QVERIFY(model.isCounting());
        QCOMPARE(model.foldersToCount(), 1);
        QCOMPARE(size("mid"), QStringLiteral("…"));
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
        QCOMPARE(size("mid"), bytes(500));
        QCOMPARE(size("big"), QString());
        QCOMPARE(model.markedSize(), quint64(507));

        // One folder, whatever is marked; not files or "..".
        QVERIFY(!model.countFolderSize(0));
        QVERIFY(!model.countFolderSize(row("file")));
        QVERIFY(!model.countFolderSize(-1));
        QVERIFY(!model.countFolderSize(model.rowCount()));
#ifdef Q_OS_UNIX
        QVERIFY(!model.countFolderSize(row("link")));
#endif
        QVERIFY(!model.isCounting());
        QVERIFY(model.countFolderSize(row("part")));
        QCOMPARE(model.foldersToCount(), 1);
        // The same one again changes nothing; another one is added.
        QVERIFY(model.countFolderSize(row("part")));
        QCOMPARE(model.foldersToCount(), 1);
        QVERIFY(model.countFolderSize(row("big")));
        QCOMPARE(model.foldersToCount(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
        QCOMPARE(size("part"), bytes(10));
        QCOMPARE(size("big"), bytes(4000));
        QCOMPARE(size("empty"), QString());

        // Else all of them, also with a marked file; not links. Sorted by
        // size, they move when all are done, and the current row with them.
        model.setMarked(row("mid"), false);
        model.setSort(SortKey::Size, true);
        const QPersistentModelIndex current(model.index(row("big"), 0));
        QVERIFY(model.countFolderSizes());
        QCOMPARE(model.foldersToCount(), 5);
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
        QCOMPARE(size("big"), bytes(4000));
        QCOMPARE(size("empty"), bytes(0));
        QCOMPARE(size("file"), bytes(7));
        QCOMPARE(names(model).mid(0, 4), QStringList({"..", "big", "mid", "part"}));
        QCOMPARE(current.row(), 1);
        QCOMPARE(names(model).last(), QStringLiteral("file"));
#ifdef Q_OS_UNIX
        QCOMPARE(size("link"), QString());
        QCOMPARE(row("link"), 6); // after the counted folders

        // Folders that cannot be read, as a whole or in part (root can).
        const QStringList locked{dir.filePath(QStringLiteral("locked")),
                                 dir.filePath(QStringLiteral("part/locked"))};
        for (const QString &path : locked)
            QVERIFY(QFile::setPermissions(path, {}));
        const auto unlock = qScopeGuard([&locked] {
            for (const QString &path : locked)
                QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        });
        if (!QFileInfo(locked.first()).isReadable()) {
            QVERIFY(model.countFolderSizes());
            QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
            QCOMPARE(size("locked"), QStringLiteral("?"));
            QCOMPARE(size("part"), QStringLiteral("≥ ") + bytes(10));
        }
#endif

        // Reading the folder again forgets the sizes.
        model.reload();
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(size("big"), QString());
    }

    void stopsCountingFolderSizes()
    {
        const QDir dir(m_root.filePath(QStringLiteral("many")));
        constexpr int Folders = 40;
        for (int i = 0; i < Folders; ++i)
            QVERIFY(dir.mkpath(QStringLiteral("d%1/sub").arg(i)));
        DirectoryModel model(&m_core);
        model.open(dir.path());
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        const auto count = [&model](const auto &matches) {
            int n = 0;
            for (int row = 0; row < model.rowCount(); ++row)
                n += matches(model.index(row, DirectoryModel::SizeColumn).data().toString());
            return n;
        };
        const auto waiting = [](const QString &text) { return text == QStringLiteral("…"); };
        const auto done = [&](const QString &text) { return !text.isEmpty() && !waiting(text); };

        // Stopped after the first few: those keep their size.
        const auto stop = connect(&model, &DirectoryModel::countingChanged, &model, [&model] {
            if (model.countedFolders() == 3)
                model.stopCounting();
        });
        QVERIFY(model.countFolderSizes());
        QCOMPARE(count(waiting), Folders);
        // While it counts, asking again changes nothing: all are in the queue.
        QVERIFY(model.countFolderSizes());
        QCOMPARE(model.foldersToCount(), Folders);
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
        QCOMPARE(count(waiting), 0);
        QCOMPARE(count(done), 3);
        disconnect(stop);

        // Counting one folder does not keep the others from being added.
        int finished = 1;
        while (!done(model.index(finished, DirectoryModel::SizeColumn).data().toString()))
            ++finished;
        QVERIFY(model.countFolderSize(finished));
        QVERIFY(model.countFolderSizes());
        QCOMPARE(model.foldersToCount(), Folders - 2); // without the other two that are done
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
        QCOMPARE(count(done), Folders);

        // Sorting meanwhile does not mix up the folders.
        touch(dir.filePath(QStringLiteral("d0/x")), QByteArray(100, 'x'));
        QVERIFY(model.countFolderSizes());
        model.setSort(DirectoryModel::SortKey::Name, true);
        QTRY_VERIFY_WITH_TIMEOUT(!model.isCounting(), 10s);
        QCOMPARE(count(done), Folders);
        const int d0 = int(names(model).indexOf(QStringLiteral("d0")));
        QCOMPARE(model.index(d0, DirectoryModel::SizeColumn).data().toString(),
                 QLocale().formattedDataSize(100));

        // Opening a folder stops it, and so does closing the panel.
        QVERIFY(model.countFolderSizes());
        model.open(m_root.filePath(QStringLiteral("small")));
        QVERIFY(!model.isCounting());
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QCOMPARE(count(done), 3); // the files
        QVERIFY(model.countFolderSizes());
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

    void restartStopsCounting()
    {
        DirectoryModel model(&m_core);
        model.open(m_root.filePath(QStringLiteral("small")));
        QTRY_COMPARE_WITH_TIMEOUT(model.state(), DirectoryModel::State::Loaded, 10s);
        QSignalSpy failed(&model, &DirectoryModel::countingFailed);
        QVERIFY(model.countFolderSizes());
        m_core.restart();
        QVERIFY(!model.isCounting());
        QCOMPARE(failed.count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(m_core.state(), CoreClient::State::Ready, 10s);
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
