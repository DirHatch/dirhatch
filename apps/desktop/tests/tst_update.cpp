// SPDX-License-Identifier: MPL-2.0

// The update check without the core and without GitHub: the tests give the
// answers.

#include "coreclient.h"
#include "mainwindow.h"
#include "updatechecker.h"
#include "updatedialog.h"

#include <QAction>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTest>
#include <QTextBrowser>

using namespace dirhatch;

class TestUpdate : public QObject
{
    Q_OBJECT

    static Update update(const QString &version)
    {
        return {version,
                QStringLiteral("https://github.com/DirHatch/dirhatch/releases/tag/v") + version,
                QStringLiteral("## New\n\n- **Fast** [guide](https://example.org/)\n\n"
                               "<b>html</b> ![picture](file:///etc/hosts)")};
    }

    // The next checks get this answer.
    void answer(const UpdateChecker::Result &result)
    {
        UpdateChecker::instance()->setFetch([this, result](const UpdateChecker::Done &done) {
            ++m_checks;
            done(result);
        });
    }

    // The next checks wait, and the test answers them: m_pending holds one
    // Done for each request.
    void answerLater()
    {
        m_pending.clear();
        UpdateChecker::instance()->setFetch(
            [this](const UpdateChecker::Done &done) { m_pending.append(done); });
    }

    static QPointer<UpdateDialog> dialog()
    {
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            auto *found = qobject_cast<UpdateDialog *>(widget);
            if (found && found->isVisible())
                return found;
        }
        return nullptr;
    }

    static void click(QWidget *parent, const QString &text)
    {
        for (QPushButton *button : parent->findChildren<QPushButton *>()) {
            if (button->text() == text) {
                button->click();
                return;
            }
        }
        QFAIL(qPrintable(QStringLiteral("no button ") + text));
    }

    static QAction *action(const MainWindow &window, const QString &text)
    {
        for (QAction *candidate : window.findChildren<QAction *>()) {
            if (candidate->text() == text)
                return candidate;
        }
        return nullptr;
    }

    int m_checks = 0;
    QList<QUrl> m_opened;
    QList<UpdateChecker::Done> m_pending;

public slots:
    void openUrl(const QUrl &url) { m_opened.append(url); }

private slots:
    void initTestCase()
    {
        // Keep the user's DirHatch settings and themes out of the tests.
        QCoreApplication::setOrganizationName(QStringLiteral("DirHatch-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_update"));
        QCoreApplication::setApplicationVersion(QStringLiteral("0.3.0"));
        QStandardPaths::setTestModeEnabled(true);
        QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "openUrl");
    }

    void init()
    {
        QSettings().clear();
        m_checks = 0;
        m_opened.clear();
        // Forget the last test's update.
        answer({});
        UpdateChecker::instance()->checkNow([](const UpdateChecker::Result &) {});
        m_checks = 0;
        QSettings().clear();
    }

    void cleanupTestCase()
    {
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
        QSettings().clear();
    }

    void checksOnceADay()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        const QString lastCheck = QStringLiteral("updates/lastCheck");
        const QDateTime now = QDateTime::currentDateTimeUtc();

        checker->checkIfDue();
        QCOMPARE(m_checks, 1);
        checker->checkIfDue();
        QCOMPARE(m_checks, 1);
        QSettings().setValue(lastCheck, now.addSecs(-23 * 3600));
        checker->checkIfDue();
        QCOMPARE(m_checks, 1);
        QSettings().setValue(lastCheck, now.addSecs(-25 * 3600));
        checker->checkIfDue();
        QCOMPARE(m_checks, 2);
        // The clock was wrong during the last check.
        QSettings().setValue(lastCheck, now.addDays(400));
        checker->checkIfDue();
        QCOMPARE(m_checks, 3);
    }

    void triesAgainAfterAFailure()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        QSignalSpy found(checker, &UpdateChecker::found);
        answer({QStringLiteral("no network"), {}});
        checker->checkIfDue();
        checker->checkIfDue();
        QCOMPARE(m_checks, 2);
        QCOMPARE(found.size(), 0);
    }

    void automaticChecksCanBeOff()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        QVERIFY(UpdateChecker::checksAutomatically());
        checker->setChecksAutomatically(false);
        checker->checkIfDue();
        QCOMPARE(m_checks, 0);
        // The user can still ask.
        answer({{}, update(QStringLiteral("0.4.0"))});
        checker->checkNow([](const UpdateChecker::Result &) {});
        QCOMPARE(m_checks, 1);
        QVERIFY(checker->available());
    }

    void skipsAVersion()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        QSignalSpy found(checker, &UpdateChecker::found);
        const auto nextDay = [&] {
            QSettings().remove(QStringLiteral("updates/lastCheck"));
            checker->checkIfDue();
        };
        answer({{}, update(QStringLiteral("0.4.0"))});
        nextDay();
        QCOMPARE(found.size(), 1);
        checker->skip(QStringLiteral("0.4.0"));
        QVERIFY(!checker->available());
        nextDay();
        QCOMPARE(found.size(), 1);
        QVERIFY(!checker->available());
        answer({{}, update(QStringLiteral("0.5.0"))});
        nextDay();
        QCOMPARE(found.size(), 2);
        QCOMPARE(checker->available()->version, QStringLiteral("0.5.0"));
    }

    void sharesARunningCheck()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        CoreClient core(QStringLiteral("not started"));
        MainWindow window(&core);
        window.show();
        connect(checker, &UpdateChecker::found, &window, &MainWindow::announceUpdate);
        QSignalSpy found(checker, &UpdateChecker::found);
        const UpdateChecker::Result newer{{}, update(QStringLiteral("0.4.0"))};
        // The user asks during an automatic check, for a version they skipped.
        checker->skip(QStringLiteral("0.4.0"));
        answerLater();
        checker->checkIfDue();
        window.checkForUpdates();
        QCOMPARE(m_pending.size(), 1);
        m_pending.first()(newer);
        QPointer<UpdateDialog> shown = dialog();
        QVERIFY(shown);
        QVERIFY(!shown->testAttribute(Qt::WA_ShowWithoutActivating));
        QVERIFY(checker->available());
        // Dismissed: nothing opens it again.
        click(shown, QStringLiteral("Remind Me Later"));
        QTRY_VERIFY(!shown);
        checker->checkIfDue();
        QCOMPARE(m_pending.size(), 1);
        QCOMPARE(found.size(), 0);
        QVERIFY(!dialog());

        // The other way round: an automatic check falls due during the user's.
        QSettings().clear();
        answerLater();
        int answers = 0;
        const auto count = [&answers](const UpdateChecker::Result &) { ++answers; };
        checker->checkNow(count);
        checker->checkIfDue();
        checker->checkNow(count);
        QCOMPARE(m_pending.size(), 1);
        m_pending.first()(newer);
        QCOMPARE(answers, 2);
        QCOMPARE(found.size(), 0);

        // A failure reaches the user too, and the next check asks again.
        answerLater();
        checker->checkNow(count);
        m_pending.first()({QStringLiteral("no network"), {}});
        QCOMPARE(answers, 3);
        checker->checkNow(count);
        QCOMPARE(m_pending.size(), 2);
        m_pending.last()({});
        QCOMPARE(answers, 4);
    }

    void automaticSwitchesAgree()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        CoreClient core(QStringLiteral("not started"));
        MainWindow first(&core);
        MainWindow second(&core);
        const QString text = QStringLiteral("Check for Updates &Automatically");
        QAction *inFirst = action(first, text);
        QAction *inSecond = action(second, text);
        QVERIFY(inFirst && inSecond);
        QPointer<UpdateDialog> shown =
            UpdateDialog::present(update(QStringLiteral("0.4.0")), &first, true);
        auto *inDialog = shown->findChild<QCheckBox *>();
        QSignalSpy changes(checker, &UpdateChecker::checksAutomaticallyChanged);

        inFirst->trigger();
        QVERIFY(!UpdateChecker::checksAutomatically());
        QVERIFY(!inFirst->isChecked() && !inSecond->isChecked() && !inDialog->isChecked());
        inDialog->click();
        QVERIFY(UpdateChecker::checksAutomatically());
        QVERIFY(inFirst->isChecked() && inSecond->isChecked() && inDialog->isChecked());
        QCOMPARE(changes.size(), 2);
    }

    void keepsOtherMessages()
    {
        CoreClient core(QStringLiteral("not started"));
        MainWindow window(&core);
        QStatusBar *bar = window.currentWorkspace()->statusBar();
        answerLater();
        window.checkForUpdates();
        QVERIFY(!bar->currentMessage().isEmpty());
        m_pending.first()({});
        QCOMPARE(bar->currentMessage(), QString());

        window.checkForUpdates();
        QCOMPARE(m_pending.size(), 2);
        const QString error = QStringLiteral("Could not copy a.txt");
        bar->showMessage(error);
        m_pending.last()({});
        QCOMPARE(bar->currentMessage(), error);
    }

    void announcesInTheWindow()
    {
        UpdateChecker *checker = UpdateChecker::instance();
        CoreClient core(QStringLiteral("not started"));
        MainWindow window(&core);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        auto *button = window.findChild<QPushButton *>(QStringLiteral("updateButton"));
        QVERIFY(button);
        QVERIFY(!button->isVisible());
        connect(checker, &UpdateChecker::found, &window, &MainWindow::announceUpdate);

        answer({{}, update(QStringLiteral("0.4.0"))});
        checker->checkIfDue();
        QPointer<UpdateDialog> shown = dialog();
        QVERIFY(shown);
        // Keys that the user is typing do not go to the dialog.
        QVERIFY(shown->testAttribute(Qt::WA_ShowWithoutActivating));
        const QString text = shown->findChild<QLabel *>(QStringLiteral("updateText"))->text();
        QVERIFY2(text.contains(QLatin1String("0.4.0")) && text.contains(QLatin1String("0.3.0")),
                 qPrintable(text));
        const QString notes =
            shown->findChild<QTextBrowser *>(QStringLiteral("updateNotes"))->toPlainText();
        QVERIFY2(notes.contains(QLatin1String("Fast guide")), qPrintable(notes));

        // The notes start at the top.
        QCOMPARE(shown->findChild<QTextBrowser *>()->textCursor().position(), 0);

        // Later: the status bar still tells, in new tabs too.
        click(shown, QStringLiteral("Remind Me Later"));
        QTRY_VERIFY(!shown);
        QVERIFY(button->isVisible());
        QVERIFY(button->text().contains(QLatin1String("0.4.0")));
        QVERIFY(
            !window.newTab()->findChild<QPushButton *>(QStringLiteral("updateButton"))->isHidden());

        // The button opens it again; only one is open at a time.
        button->click();
        shown = dialog();
        QVERIFY(shown);
        button->click();
        QCOMPARE(dialog(), shown);
        click(shown, QStringLiteral("Download Update"));
        QCOMPARE(m_opened, {QUrl(update(QStringLiteral("0.4.0")).url)});
        QTRY_VERIFY(!shown);

        button->click();
        shown = dialog();
        QVERIFY(shown);
        shown->findChild<QCheckBox *>()->setChecked(false);
        QVERIFY(!UpdateChecker::checksAutomatically());
        click(shown, QStringLiteral("Skip This Version"));
        QTRY_VERIFY(!shown);
        QVERIFY(button->isHidden());
    }

    void helpMenuChecks()
    {
        CoreClient core(QStringLiteral("not started"));
        MainWindow window(&core);
        window.show();
        QAction *check = action(window, QStringLiteral("Check for &Updates…"));
        QAction *automatic = action(window, QStringLiteral("Check for Updates &Automatically"));
        QVERIFY(check && automatic);
        const auto message = [&] {
            check->trigger();
            QString text;
            for (QMessageBox *box : window.findChildren<QMessageBox *>()) {
                text += box->text() + u' ' + box->informativeText();
                delete box;
            }
            return text;
        };

        QCOMPARE(message(), QStringLiteral("You have the latest version of DirHatch. "
                                           "Version 0.3.0"));
        answer({QStringLiteral("no network"), {}});
        QCOMPARE(message(), QStringLiteral("Could not check for updates. no network"));
        // The user asked, so a skipped version shows too.
        UpdateChecker::instance()->skip(QStringLiteral("0.4.0"));
        answer({{}, update(QStringLiteral("0.4.0"))});
        QCOMPARE(message(), QString());
        QVERIFY(dialog());

        QVERIFY(automatic->isChecked());
        automatic->trigger();
        QVERIFY(!UpdateChecker::checksAutomatically());
        automatic->trigger();
        QVERIFY(UpdateChecker::checksAutomatically());
    }

    void windowClosesDuringACheck()
    {
        UpdateChecker::Done done;
        UpdateChecker::instance()->setFetch(
            [&done](const UpdateChecker::Done &answer) { done = answer; });
        CoreClient core(QStringLiteral("not started"));
        {
            MainWindow window(&core);
            window.checkForUpdates();
        }
        QVERIFY(done);
        done({{}, update(QStringLiteral("0.4.0"))});
        QVERIFY(!dialog());
    }
};

QTEST_MAIN(TestUpdate)
#include "tst_update.moc"
