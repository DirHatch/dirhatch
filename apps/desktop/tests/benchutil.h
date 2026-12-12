// SPDX-License-Identifier: MPL-2.0

// Helpers for the benchmarks.

#pragma once

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

namespace dirhatch::bench {

inline void waitUntil(const std::function<bool()> &done, int timeoutMs = 120000)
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

// Prints the median of the runs and compares it with a target (0: no target).
class Report
{
public:
    void add(const char *name, std::vector<qint64> runs, qint64 targetMs)
    {
        std::sort(runs.begin(), runs.end());
        const qint64 median = runs[runs.size() / 2];
        const bool pass = targetMs <= 0 || median <= targetMs;
        m_ok = m_ok && pass;
        std::printf("%-30s median %6lld ms  runs", name, static_cast<long long>(median));
        for (qint64 x : runs)
            std::printf(" %6lld", static_cast<long long>(x));
        if (targetMs > 0)
            std::printf("   target <= %lld ms  %s", static_cast<long long>(targetMs),
                        pass ? "PASS" : "FAIL");
        std::printf("\n");
    }
    bool ok() const { return m_ok; }

    static const char *buildType()
    {
#ifdef NDEBUG
        return "release";
#else
        return "debug";
#endif
    }

private:
    bool m_ok = true;
};

} // namespace dirhatch::bench
