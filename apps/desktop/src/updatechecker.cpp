// SPDX-License-Identifier: MPL-2.0

#include "updatechecker.h"

#include "coreclient.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QPointer>
#include <QSettings>

#include <chrono>
#include <utility>

using namespace std::chrono_literals;

namespace dirhatch {

namespace {

constexpr auto Interval = 24h;
// Not during the start: the window and the shells come first.
constexpr auto FirstLook = 10s;
// How often to see whether a day has passed. A timer of a day would stand
// still while the computer sleeps. A check that failed is tried again then.
constexpr auto NextLook = 1h;

QString automaticKey()
{
    return QStringLiteral("updates/automatic");
}

QString lastCheckKey()
{
    return QStringLiteral("updates/lastCheck");
}

QString skippedKey()
{
    return QStringLiteral("updates/skipped");
}

} // namespace

UpdateChecker *UpdateChecker::instance()
{
    static QPointer<UpdateChecker> checker;
    if (!checker)
        checker = new UpdateChecker(qApp);
    return checker;
}

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject(parent)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        m_timer.start(NextLook);
        checkIfDue();
    });
}

void UpdateChecker::setCore(CoreClient *core)
{
    m_fetch = [core = QPointer(core)](const Done &done) {
        if (!core) {
            done({tr("The DirHatch core is not running."), {}});
            return;
        }
        ipc::Request request;
        request.setCheckUpdate(ipc::CheckUpdateRequest());
        connect(core->call(request), &CoreCall::finished, core,
                [done](const ipc::Response &response) {
                    if (!response.hasCheckUpdate()) {
                        done({response.hasError() ? response.error().message()
                                                  : tr("The DirHatch core gave no answer."),
                              {}});
                        return;
                    }
                    const ipc::CheckUpdateResponse &found = response.checkUpdate();
                    if (found.version().isEmpty())
                        done({});
                    else
                        done({{}, Update{found.version(), found.url(), found.notes()}});
                });
    };
}

void UpdateChecker::start()
{
    m_timer.start(FirstLook);
}

void UpdateChecker::checkIfDue()
{
    if (m_checking || !checksAutomatically())
        return;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDateTime last = QSettings().value(lastCheckKey()).toDateTime();
    // A last check in the future: the clock was wrong.
    if (last.isValid() && last <= now && last.addDuration(Interval) > now)
        return;
    check();
}

void UpdateChecker::checkNow(const Done &done)
{
    m_waiting.append(done);
    check();
}

void UpdateChecker::check()
{
    if (m_checking)
        return;
    m_checking = true;
    const Done done = [self = QPointer(this)](const Result &result) {
        if (self)
            self->finish(result);
    };
    if (m_fetch)
        m_fetch(done);
    else
        done({tr("The DirHatch core is not running."), {}});
}

void UpdateChecker::finish(const Result &result)
{
    m_checking = false;
    const QList<Done> waiting = std::exchange(m_waiting, {});
    if (result.error.isEmpty()) {
        QSettings().setValue(lastCheckKey(), QDateTime::currentDateTimeUtc());
        if (!waiting.isEmpty()) {
            setAvailable(result.update);
        } else if (checksAutomatically()) { // else turned off meanwhile
            std::optional<Update> update = result.update;
            if (update && update->version == QSettings().value(skippedKey()).toString())
                update.reset();
            setAvailable(update);
            if (update)
                emit found();
        }
    }
    // A failed automatic check is not worth a message.
    for (const Done &done : waiting)
        done(result);
}

void UpdateChecker::skip(const QString &version)
{
    QSettings().setValue(skippedKey(), version);
    if (m_available && m_available->version == version)
        setAvailable({});
}

void UpdateChecker::setAvailable(const std::optional<Update> &update)
{
    if (update == m_available)
        return;
    m_available = update;
    emit changed();
}

bool UpdateChecker::checksAutomatically()
{
    return QSettings().value(automaticKey(), true).toBool();
}

void UpdateChecker::setChecksAutomatically(bool automatic)
{
    if (automatic == checksAutomatically())
        return;
    QSettings().setValue(automaticKey(), automatic);
    // Not at once: the user may only be trying the switch.
    if (automatic && m_timer.isActive())
        m_timer.start(FirstLook);
    emit checksAutomaticallyChanged(automatic);
}

} // namespace dirhatch
