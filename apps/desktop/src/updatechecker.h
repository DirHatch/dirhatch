// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>
#include <optional>

namespace dirhatch {

class CoreClient;

// A version of DirHatch newer than this one.
struct Update
{
    QString version;
    QString url;   // its page on GitHub
    QString notes; // Markdown

    bool operator==(const Update &) const = default;
};

// Looks for a newer version once a day, for all windows. The core asks
// GitHub; this class decides when, and remembers what the user chose. It
// only tells: the user downloads and installs the new version.
//
// Settings: updates/automatic (true by default), updates/lastCheck (the last
// check that worked), and updates/skipped (a version not to tell about).
class UpdateChecker : public QObject
{
    Q_OBJECT

public:
    struct Result
    {
        // What went wrong; empty if the check worked.
        QString error;
        // Nothing if this is the newest version.
        std::optional<Update> update;
    };
    using Done = std::function<void(const Result &)>;
    using Fetch = std::function<void(const Done &)>;

    // The one the windows use. Lives as long as the application.
    static UpdateChecker *instance();

    explicit UpdateChecker(QObject *parent = nullptr);

    // Where answers come from: the core, or a function (tests).
    void setCore(CoreClient *core);
    void setFetch(Fetch fetch) { m_fetch = std::move(fetch); }

    // Starts the automatic checks: soon, then when a day has passed since
    // the last one. main() calls it, so tests never ask GitHub.
    void start();
    // Checks if it is time to.
    void checkIfDue();
    // Checks at once, because the user asked. A skipped version counts too.
    // If a check is already running, done gets its answer; an automatic check
    // then counts as the user's, and found() stays silent.
    void checkNow(const Done &done);

    // The newer version that the windows tell about.
    const std::optional<Update> &available() const { return m_available; }
    // Do not tell about this version again, only about a newer one.
    void skip(const QString &version);

    static bool checksAutomatically();
    void setChecksAutomatically(bool automatic);

signals:
    // available() changed.
    void changed();
    // An automatic check found a newer version.
    void found();
    // The setting changed, in the Help menu or the update dialog.
    void checksAutomaticallyChanged(bool automatic);

private:
    // Asks, unless an answer is on its way.
    void check();
    void finish(const Result &result);
    void setAvailable(const std::optional<Update> &update);

    Fetch m_fetch;
    QTimer m_timer;
    bool m_checking = false;
    // The user's checks that wait for the answer.
    QList<Done> m_waiting;
    std::optional<Update> m_available;
};

} // namespace dirhatch
