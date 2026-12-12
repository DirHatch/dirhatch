// SPDX-License-Identifier: MPL-2.0

// Measures how a file panel handles a very large folder, using the real core
// and a real (offscreen) view. Not run by ctest.
//
//   bench_listing [--count N] [--dir PATH]
//
// Without --dir, a folder with N empty files (default 100000) is created in
// the temp folder and kept for later runs.

#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTableView>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <vector>

using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using dirhatch::FilePanel;

namespace {

// Targets: rows within about one frame budget of a fast UI, no freeze a user
// would notice, and switching folders feels instant.
constexpr qint64 FirstRowsTargetMs = 100;
constexpr qint64 MaxStallTargetMs = 50;
constexpr qint64 SwitchTargetMs = 150;

void waitUntil(const std::function<bool()> &done, int timeoutMs = 60000)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    if (!done()) {
        std::fprintf(stderr, "timed out\n");
        std::exit(2);
    }
}

// Records the longest gap between ticks of a 1 ms timer: the longest time the
// event loop was busy, during which the window could not react.
class StallMeter : public QObject
{
public:
    StallMeter()
    {
        m_timer.setInterval(1);
        connect(&m_timer, &QTimer::timeout, this,
                [this] { m_max = std::max(m_max, m_since.restart()); });
    }
    void start()
    {
        m_max = 0;
        m_since.start();
        m_timer.start();
    }
    qint64 stop()
    {
        m_timer.stop();
        return std::max(m_max, m_since.elapsed());
    }

private:
    QTimer m_timer;
    QElapsedTimer m_since;
    qint64 m_max = 0;
};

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

    FilePanel panel(&core);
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

    const auto median = [](std::vector<qint64> v) {
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    };
    bool ok = true;
    const auto report = [&](const char *name, const std::vector<qint64> &v, qint64 target) {
        const qint64 m = median(v);
        const bool pass = target <= 0 || m <= target;
        ok = ok && pass;
        std::printf("%-28s median %5lld ms  runs", name, static_cast<long long>(m));
        for (qint64 x : v)
            std::printf(" %5lld", static_cast<long long>(x));
        if (target > 0)
            std::printf("   target <= %lld ms  %s", static_cast<long long>(target),
                        pass ? "PASS" : "FAIL");
        std::printf("\n");
    };

    std::printf("\nFolder: %s (%d entries)\n", qPrintable(big), bigCount);
    std::printf("Build: %s\n\n",
#ifdef NDEBUG
                "release"
#else
                "debug"
#endif
    );
    report("First rows visible", firstRows, FirstRowsTargetMs);
    report("Longest UI freeze", stalls, MaxStallTargetMs);
    report("Switch folder while loading", switches, SwitchTargetMs);
    report("Full folder loaded", total, 0);
    return ok ? 0 : 1;
}
