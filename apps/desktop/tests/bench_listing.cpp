// SPDX-License-Identifier: MPL-2.0

// Measures how a file panel handles a very large folder, using the real core
// and a real (offscreen) view. Not run by ctest.
//
//   bench_listing [--count N] [--dir PATH]
//
// Without --dir, a folder with N empty files (default 100000) is created in
// the temp folder and kept for later runs.

#include "benchutil.h"
#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QTableView>

using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using dirhatch::FilePanel;
using dirhatch::bench::Report;
using dirhatch::bench::StallMeter;
using dirhatch::bench::waitUntil;

namespace {

// Targets: rows within about one frame budget of a fast UI, no freeze a user
// would notice, and switching folders feels instant.
constexpr qint64 FirstRowsTargetMs = 100;
constexpr qint64 MaxStallTargetMs = 50;
constexpr qint64 SwitchTargetMs = 150;

QString prepareFolder(int count)
{
    const QString path = QDir::temp().filePath(QStringLiteral("dirhatch-bench-%1").arg(count));
    QDir dir(path);
    if (dir.exists() && int(dir.count()) - 2 == count)
        return path;
    std::printf("Creating %d files in %s ...\n", count, qPrintable(path));
    dir.removeRecursively();
    QDir().mkpath(path);
    for (int i = 0; i < count; ++i) {
        QFile file(dir.filePath(QStringLiteral("file-%1.txt").arg(i, 6, 10, QLatin1Char('0'))));
        if (!file.open(QIODevice::WriteOnly)) {
            std::fprintf(stderr, "cannot create %s\n", qPrintable(file.fileName()));
            std::exit(2);
        }
    }
    return path;
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({QStringLiteral("count"), QStringLiteral("Number of files."),
                      QStringLiteral("N"), QStringLiteral("100000")});
    parser.addOption({QStringLiteral("dir"), QStringLiteral("Existing folder to list."),
                      QStringLiteral("PATH")});
    parser.process(app);

    const QString big = parser.isSet(QStringLiteral("dir"))
                            ? parser.value(QStringLiteral("dir"))
                            : prepareFolder(parser.value(QStringLiteral("count")).toInt());
    const QString small = QDir::tempPath();

    CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
    core.start();
    waitUntil([&] { return core.state() == CoreClient::State::Ready; });

    FilePanel panel(&core, nullptr);
    panel.resize(900, 700);
    panel.show();
    DirectoryModel *model = panel.model();
    StallMeter stall;

    std::vector<qint64> firstRows, total, stalls, switches;
    int bigCount = 0;
    for (int run = 0; run < 3; ++run) {
        // Start from a small folder so every run opens the big one fresh.
        model->open(small);
        waitUntil([&] { return model->state() == DirectoryModel::State::Loaded; });

        QElapsedTimer timer;
        qint64 firstRowsMs = -1;
        auto conn = QObject::connect(model, &DirectoryModel::rowsInserted, [&] {
            if (firstRowsMs < 0)
                firstRowsMs = timer.elapsed();
        });
        stall.start();
        timer.start();
        model->open(big);
        waitUntil([&] { return model->state() == DirectoryModel::State::Loaded; });
        total.push_back(timer.elapsed());
        stalls.push_back(stall.stop());
        bigCount = model->entryCount();
        firstRows.push_back(firstRowsMs);
        QObject::disconnect(conn);

        // Switch away while the big folder is still loading.
        model->open(big);
        waitUntil([&] { return model->entryCount() > 0 && model->path() != small; });
        timer.start();
        model->open(small);
        waitUntil([&] {
            return model->state() == DirectoryModel::State::Loaded &&
                   QDir(model->path()) == QDir(small);
        });
        switches.push_back(timer.elapsed());
    }

    std::printf("\nFolder: %s (%d entries)\nBuild: %s\n\n", qPrintable(big), bigCount,
                Report::buildType());
    Report report;
    report.add("First rows visible", firstRows, FirstRowsTargetMs);
    report.add("Longest UI freeze", stalls, MaxStallTargetMs);
    report.add("Switch folder while loading", switches, SwitchTargetMs);
    report.add("Full folder loaded", total, 0);
    return report.ok() ? 0 : 1;
}
