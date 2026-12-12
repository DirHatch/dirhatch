// SPDX-License-Identifier: MPL-2.0

// Measures the built-in terminal with very large output, using the real core,
// the user's shell, and a real (offscreen) widget. Not run by ctest.
//
//   bench_terminal [--megabytes N]
//
// Runs `cat` on a file of N MB (default 100, created in the temp folder and
// kept for later runs), then checks how fast Ctrl+C stops a program that
// prints without end. macOS and Linux only.

#include "benchutil.h"
#include "coreclient.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>

using dirhatch::CoreClient;
using dirhatch::TerminalScreen;
using dirhatch::TerminalSession;
using dirhatch::TerminalWidget;
using dirhatch::bench::Report;
using dirhatch::bench::StallMeter;
using dirhatch::bench::waitUntil;

namespace {

constexpr qint64 MaxStallTargetMs = 50;
constexpr qint64 InterruptTargetMs = 500;

QString prepareFile(int megabytes)
{
    const QString path =
        QDir::temp().filePath(QStringLiteral("dirhatch-bench-%1mb.txt").arg(megabytes));
    const qint64 size = qint64(megabytes) * 1024 * 1024;
    if (QFileInfo(path).size() == size)
        return path;
    std::printf("Creating %s ...\n", qPrintable(path));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        std::fprintf(stderr, "cannot create %s\n", qPrintable(path));
        std::exit(2);
    }
    // 100-byte lines with some color, like real build or log output.
    QByteArray line = "\x1b[32mINFO\x1b[0m 2026-12-12 12:00:00 worker-07 processed item";
    line += QByteArray(99 - line.size(), '.') + '\n';
    QByteArray block;
    for (int i = 0; i < 10000; ++i)
        block += line;
    for (qint64 written = 0; written < size; written += block.size())
        file.write(block.constData(), std::min<qint64>(block.size(), size - written));
    return path;
}

bool screenHasLine(const TerminalScreen &screen, const QString &text)
{
    for (int row = 0; row < screen.rows(); ++row) {
        const qint64 line = screen.screenTopLine() + row;
        if (screen.text(line, 0, line, screen.cols()).trimmed() == text)
            return true;
    }
    return false;
}

void type(TerminalScreen &screen, const QString &text)
{
    screen.sendKey(0, {}, text);
    screen.sendKey(Qt::Key_Return, {}, {});
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({QStringLiteral("megabytes"), QStringLiteral("Size of the file to cat."),
                      QStringLiteral("N"), QStringLiteral("100")});
    parser.addOption({QStringLiteral("engine-only"),
                      QStringLiteral("Only measure the terminal engine, without core or shell.")});
    parser.process(app);
    const int megabytes = parser.value(QStringLiteral("megabytes")).toInt();
    const QString file = prepareFile(megabytes);

    if (parser.isSet(QStringLiteral("engine-only"))) {
        QFile input(file);
        if (!input.open(QIODevice::ReadOnly)) {
            std::fprintf(stderr, "cannot read %s\n", qPrintable(file));
            return 2;
        }
        const QByteArray data = input.readAll();
        TerminalScreen engine(36, 124);
        QElapsedTimer timer;
        timer.start();
        for (qsizetype i = 0; i < data.size(); i += 64 * 1024)
            engine.write(data.mid(i, 64 * 1024));
        std::printf("Engine only: %lld ms for %d MB\n", static_cast<long long>(timer.elapsed()),
                    megabytes);
        return 0;
    }

    CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
    core.start();
    waitUntil([&] { return core.state() == CoreClient::State::Ready; });

    TerminalWidget widget;
    widget.resize(1200, 700);
    widget.show();
    TerminalScreen &screen = *widget.screen();
    TerminalSession session(&core, &widget);
    session.start(QDir::tempPath());
    type(screen, QStringLiteral("echo ready"));
    waitUntil([&] { return screenHasLine(screen, QStringLiteral("ready")); });

    StallMeter stall;
    std::vector<qint64> catTimes, catStalls, interruptTimes, interruptStalls;
    for (int run = 0; run < 3; ++run) {
        const QString done = QStringLiteral("cat-done-%1").arg(run);
        QElapsedTimer timer;
        stall.start();
        timer.start();
        type(screen, QStringLiteral("cat '%1'; echo %2").arg(file, done));
        waitUntil([&] { return screenHasLine(screen, done); });
        catTimes.push_back(timer.elapsed());
        catStalls.push_back(stall.stop());

        // A program that prints without end, stopped with Ctrl+C.
        const QString stopped = QStringLiteral("stopped-%1").arg(run);
        type(screen, QStringLiteral("yes 'endless output endless output endless output'"));
        QElapsedTimer spin;
        spin.start();
        waitUntil([&] { return spin.elapsed() > 1000; });
        stall.start();
        timer.start();
        screen.sendKey(Qt::Key_C, TerminalScreen::Control, {});
        type(screen, QStringLiteral("echo %1").arg(stopped));
        waitUntil([&] { return screenHasLine(screen, stopped); });
        interruptTimes.push_back(timer.elapsed());
        interruptStalls.push_back(stall.stop());
    }

    std::printf("\nOutput: %d MB of colored text, terminal %dx%d\nBuild: %s\n\n", megabytes,
                screen.cols(), screen.rows(), Report::buildType());
    Report report;
    report.add("cat: longest UI freeze", catStalls, MaxStallTargetMs);
    report.add("cat: time to finish", catTimes, 0);
    report.add("Ctrl+C: back at the prompt", interruptTimes, InterruptTargetMs);
    report.add("Ctrl+C: longest UI freeze", interruptStalls, MaxStallTargetMs);
    return report.ok() ? 0 : 1;
}
