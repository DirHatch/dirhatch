// SPDX-License-Identifier: MPL-2.0

#include "commandline.h"
#include "copydialogs.h"
#include "copyjob.h"
#include "coreclient.h"
#include "directorymodel.h"
#include "editorview.h"
#include "filepanel.h"
#include "keys.h"
#include "mainwindow.h"
#include "shellquote.h"
#include "syntax.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <Scintilla.h>
#include <ScintillaEditBase.h>

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using dirhatch::CommandLine;
using dirhatch::CopyJob;
using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using dirhatch::EditorView;
using dirhatch::FilePanel;
using dirhatch::MainWindow;
using dirhatch::TerminalSession;
using namespace std::chrono_literals;

namespace {

QString canonical(const QString &path)
{
    return QFileInfo(path).canonicalFilePath();
}

QString currentName(const FilePanel *panel)
{
    return panel->currentName();
}

void touch(const QString &path)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
}

void writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(data);
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Clicks the button with this text in the message box the editor shows.
void answer(EditorView *editor, const QString &button)
{
    QMessageBox *box = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((box = editor->findChild<QMessageBox *>()) != nullptr, 15s);
    for (QAbstractButton *b : box->buttons()) {
        if (b->text() == button) {
            b->click();
            return;
        }
    }
    QFAIL(qPrintable(QStringLiteral("no button ") + button));
}

} // namespace

class TestMainWindow : public QObject
{
    Q_OBJECT

    // A shown window with the core running; the left panel shows m_dir and
    // has the focus. Where shells have panel sync (not on Windows), the
    // local shell is in m_dir and at its prompt.
    void openWindow(MainWindow &window, CoreClient &core)
    {
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        core.start();
        // Opened before that, the panel would be reloaded where it was.
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 15s);
#ifndef Q_OS_WIN
        QTRY_COMPARE_WITH_TIMEOUT(window.terminalSession()->syncState(),
                                  TerminalSession::SyncState::Ready, 15s);
#endif
        window.leftPanel()->view()->setFocus();
        window.leftPanel()->model()->open(m_dir);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(window.leftPanel()->model()->path()), m_dir, 15s);
#ifndef Q_OS_WIN
        QTRY_COMPARE_WITH_TIMEOUT(canonical(window.terminalSession()->directory()), m_dir, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(window.terminalSession()->syncState(),
                                  TerminalSession::SyncState::Ready, 15s);
#endif
    }

    QTemporaryDir m_root;
    QString m_dir;
    int m_count = 0;

private slots:
    void init()
    {
        m_dir = canonical(m_root.path()) + QStringLiteral("/w") + QString::number(++m_count);
        QDir dir;
        for (const char *name : {"alpha", "Beta", "bet2", "gamma", "two words"})
            QVERIFY(dir.mkpath(m_dir + u'/' + QLatin1String(name)));
        touch(m_dir + QStringLiteral("/notes.txt"));
    }

    void commandLineEditing()
    {
        CommandLine line;
        line.setPrompt(QStringLiteral("~ $ "));
        const auto key = [&](int k, Qt::KeyboardModifiers mods = {}, const QString &text = {}) {
            QKeyEvent event(QEvent::KeyPress, k, mods, text);
            return line.handleKey(&event);
        };
        // An empty line leaves these keys to the panel.
        QVERIFY(!key(Qt::Key_Backspace));
        QVERIFY(!key(Qt::Key_Home));
        QVERIFY(!key(Qt::Key_Space, {}, QStringLiteral(" ")));
        QVERIFY(!key(Qt::Key_Down));
        QVERIFY(key(Qt::Key_L, {}, QStringLiteral("l")));
        QVERIFY(key(Qt::Key_S, Qt::ShiftModifier, QStringLiteral("S")));
        QVERIFY(key(Qt::Key_Home));
        QVERIFY(key(Qt::Key_Delete));
        QVERIFY(key(Qt::Key_End));
        QVERIFY(key(Qt::Key_E, Qt::AltModifier, QStringLiteral("é"))); // Option+e on a Mac
        QCOMPARE(line.text(), QStringLiteral("Sé"));
        QVERIFY(key(Qt::Key_Left));
        QVERIFY(key(Qt::Key_Backspace));
        QCOMPARE(line.text(), QStringLiteral("é"));
        QCOMPARE(line.cursorPosition(), 0);
        // Shortcuts are not typed.
        QVERIFY(!key(Qt::Key_S, dirhatch::PhysicalControl, QStringLiteral("\x13")));
        QVERIFY(!key(Qt::Key_C, Qt::ControlModifier, QStringLiteral("c")));
        QCOMPARE(line.text(), QStringLiteral("é"));
    }

    void commandLineDropsControlCharacters()
    {
        CommandLine line;
        line.insert(QStringLiteral("a\x15"
                                   "b\x1b[201~\r\tc\nd\x7f") +
                    QChar(0x9b));
        QCOMPARE(line.text(), QStringLiteral("ab[201~ c d"));
    }

    void quotesNamesForShells()
    {
        using dirhatch::bashTypedWord;
        using dirhatch::shellWord;
        const QString cafe = QString::fromUtf8("caf\xc3\xa9");

        QCOMPARE(bashTypedWord(QStringLiteral("/a b")), "'/a b'");
        QCOMPARE(bashTypedWord(QStringLiteral("it's $(x) !1")), "'it'\\''s $(x) !1'");
        QCOMPARE(bashTypedWord(QStringLiteral("a\x15it's\r\\!")),
                 "$'a\\025it\\047s\\015\\134\\041'");
        QCOMPARE(bashTypedWord(cafe), "$'caf\\303\\251'");

        QCOMPARE(shellWord(QStringLiteral("a.txt"), true), QStringLiteral("a.txt"));
        QCOMPARE(shellWord(cafe, true), QString(u'\'' + cafe + u'\''));
        // fish reads \' inside single quotes: this would end them there.
        QCOMPARE(shellWord(QStringLiteral("x\\';rm -rf ~;#"), true),
                 QStringLiteral("'x'\\\\''\\'';rm -rf ~;#'"));
        QCOMPARE(shellWord(cafe + QStringLiteral("\n"), true),
                 QString(QStringLiteral("$'") + cafe + QStringLiteral("\\012'")));
        QCOMPARE(shellWord(QStringLiteral("a\n"), true), QStringLiteral("$'a\\012'"));

        QCOMPARE(shellWord(QStringLiteral("a b"), false), QStringLiteral("\"a b\""));
        QCOMPARE(shellWord(QStringLiteral("$(x)`"), false), QStringLiteral("\"`$(x)``\""));
        QCOMPARE(shellWord(QString(QChar(0x201d)), false),
                 QString(QStringLiteral("\"`") + QChar(0x201d) + u'"'));
    }

    void commandLineRunsInTheHiddenShell()
    {
#ifdef Q_OS_WIN
        QSKIP("Uses a POSIX shell");
#endif
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        QCOMPARE(window.mode(), MainWindow::Mode::Panels);
        QVERIFY(!window.terminalArea()->isVisible());
        QVERIFY(window.commandLine()->isVisible());
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s); // .. and 6 entries

        // Text goes to the command line; arrows still move in the panel.
        QTest::keyClicks(view, QStringLiteral("cd gamx"));
        QCOMPARE(window.commandLine()->text(), QStringLiteral("cd gamx"));
        const int row = view->currentIndex().row();
        QTest::keyClick(view, Qt::Key_Down);
        QCOMPARE(view->currentIndex().row(), row + 1);
        QTest::keyClick(view, Qt::Key_Backspace);
        QTest::keyClick(view, Qt::Key_A);
        QCOMPARE(window.commandLine()->text(), QStringLiteral("cd gama"));
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(window.commandLine()->text().isEmpty());

        // Enter runs it in the hidden shell, and the panel follows `cd`.
        QTest::keyClicks(view, QStringLiteral("cd gamma && touch made-here"));
        QTest::keyClick(view, Qt::Key_Return);
        QVERIFY(window.commandLine()->text().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(canonical(panel->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/gamma/made-here")));
        QCOMPARE(window.mode(), MainWindow::Mode::Panels);
        QVERIFY(!window.terminalArea()->isVisible());

        // With an empty line, Backspace does nothing; Home and Enter work in
        // the panel.
        QTRY_COMPARE_WITH_TIMEOUT(window.terminalSession()->syncState(),
                                  TerminalSession::SyncState::Ready, 15s);
        QTest::keyClick(view, Qt::Key_Backspace);
        QTest::qWait(200);
        QCOMPARE(canonical(panel->model()->path()), m_dir + QStringLiteral("/gamma"));
        QTest::keyClick(view, Qt::Key_Home);
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(panel->model()->path()), m_dir, 15s);
        QTRY_VERIFY_WITH_TIMEOUT(currentName(panel) == QStringLiteral("gamma"), 15s);

        // Ctrl+Enter adds the name under the cursor, quoted if needed.
        QTest::keyClicks(view, QStringLiteral("ls "));
        QTest::keyClick(view, Qt::Key_Return, dirhatch::PhysicalControl);
        QTest::keyClick(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(panel->searchField(), QStringLiteral("two"));
        QTest::keyClick(panel->searchField(), Qt::Key_Return);
        QTest::keyClick(view, Qt::Key_Return, dirhatch::PhysicalControl);
        QCOMPARE(window.commandLine()->text(), QStringLiteral("ls gamma 'two words' "));
        QTest::keyClick(view, Qt::Key_Escape);

        // A command right after the panel changed the shell's folder waits
        // for that change instead of running in the old folder.
        TerminalSession *session = window.terminalSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        QVERIFY(session->followPanel(m_dir + QStringLiteral("/alpha")));
        QCOMPARE(session->runCommand(QStringLiteral("touch made-in-alpha")),
                 TerminalSession::RunResult::Started);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_dir + QStringLiteral("/alpha/made-in-alpha")),
                                 15s);
    }

    void longCommandShowsTheTerminalUntilDone()
    {
#ifdef Q_OS_WIN
        QSKIP("Uses a POSIX shell");
#endif
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        QTableView *view = window.leftPanel()->view();
        QTest::keyClicks(view, QStringLiteral("sleep 2"));
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(window.mode(), MainWindow::Mode::Terminal, 5s);
        QVERIFY(window.isTerminalFull());
        QVERIFY(window.terminal()->hasFocus());
        QTRY_COMPARE_WITH_TIMEOUT(window.mode(), MainWindow::Mode::Panels, 10s);
        QVERIFY(view->hasFocus());

        // A quick command keeps the terminal hidden.
        QTest::keyClicks(view, QStringLiteral("true"));
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!window.terminalSession()->isCommandRunning(), 5s);
        QTest::qWait(1200);
        QCOMPARE(window.mode(), MainWindow::Mode::Panels);
    }

    void controlOSwitchesModes()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        QTableView *view = window.leftPanel()->view();

        QTest::keyClick(view, Qt::Key_O, dirhatch::PhysicalControl);
        QCOMPARE(window.mode(), MainWindow::Mode::Terminal);
        QVERIFY(window.terminalArea()->isVisible());
        QVERIFY(!window.commandLine()->isVisible());
        QVERIFY(window.isTerminalFull());
        QVERIFY(!window.leftPanel()->isVisible());
        QVERIFY(window.terminal()->hasFocus());

        // Ctrl+` to the panels shows them above the terminal.
        QTest::keyClick(window.terminal(), Qt::Key_QuoteLeft, dirhatch::PhysicalControl);
        QVERIFY(!window.isTerminalFull());
        QVERIFY(window.leftPanel()->isVisible());
        QVERIFY(view->hasFocus());
        QTest::keyClick(view, Qt::Key_QuoteLeft, dirhatch::PhysicalControl);
        QVERIFY(window.terminal()->hasFocus());
        window.setTerminalFull(true);
        QVERIFY(!window.leftPanel()->isVisible());

        // Ctrl+O in the terminal goes back to panels mode.
        QTest::keyClick(window.terminal(), Qt::Key_O, dirhatch::PhysicalControl);
        QCOMPARE(window.mode(), MainWindow::Mode::Panels);
        QVERIFY(!window.terminalArea()->isVisible());
        QVERIFY(window.leftPanel()->isVisible());
        QVERIFY(view->hasFocus());
    }

    void homeAndEndGoToTheFirstAndLastEntry()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        for (const MainWindow::Mode mode : {MainWindow::Mode::Panels, MainWindow::Mode::Terminal}) {
            window.setMode(mode);
            view->setFocus();
            QTest::keyClick(view, Qt::Key_End);
            QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
            QTest::keyClick(view, Qt::Key_Home);
            QCOMPARE(view->currentIndex().row(), 0); // ".."
        }

        // In panels mode, with text on the command line, they edit the line.
        window.setMode(MainWindow::Mode::Panels);
        QTest::keyClick(view, Qt::Key_Down);
        QTest::keyClicks(view, QStringLiteral("ls"));
        QTest::keyClick(view, Qt::Key_Home);
        QCOMPARE(window.commandLine()->cursorPosition(), 0);
        QCOMPARE(view->currentIndex().row(), 1);
        QTest::keyClick(view, Qt::Key_End);
        QCOMPARE(window.commandLine()->cursorPosition(), 2);
        QCOMPARE(view->currentIndex().row(), 1);
        QTest::keyClick(view, Qt::Key_Escape);
    }

    void marksEntries()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        DirectoryModel *model = panel->model();
        QTRY_VERIFY_WITH_TIMEOUT(model->rowCount() == 7, 15s);
        // .., alpha, bet2, Beta, gamma, two words, notes.txt

        // Without marks, the entry under the cursor; ".." is never marked.
        QTest::keyClick(view, Qt::Key_Home);
        QVERIFY(panel->selectedNames().isEmpty());
        QTest::keyClick(view, Qt::Key_Insert);
        QCOMPARE(model->markedCount(), 0);
        QCOMPARE(view->currentIndex().row(), 1);
        QCOMPARE(panel->selectedNames(), QStringList{"alpha"});

        // Insert and Space mark and move down; Shift+arrows too.
        QTest::keyClick(view, Qt::Key_Insert);
        QTest::keyClick(view, Qt::Key_Space);
        QCOMPARE(view->currentIndex().row(), 3);
        QVERIFY(window.commandLine()->text().isEmpty());
        QTest::keyClick(view, Qt::Key_End);
        QTest::keyClick(view, Qt::Key_Up, Qt::ShiftModifier);
        QCOMPARE(view->currentIndex().row(), 5);
        QCOMPARE(panel->selectedNames(), (QStringList{"alpha", "bet2", "notes.txt"}));
        QVERIFY(model->data(model->index(6, 0), DirectoryModel::MarkedRole).toBool());

        // Again unmarks.
        QTest::keyClick(view, Qt::Key_Down);
        QTest::keyClick(view, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(model->markedCount(), 2);

        // The mouse: Ctrl/Cmd+click toggles one, Shift+click marks a range.
        const auto click = [&](int row, Qt::KeyboardModifiers mods) {
            QTest::mouseClick(view->viewport(), Qt::LeftButton, mods,
                              view->visualRect(model->index(row, 0)).center());
        };
        click(1, Qt::ControlModifier);
        QCOMPARE(panel->selectedNames(), QStringList{"bet2"});
        QCOMPARE(view->currentIndex().row(), 1);
        click(4, Qt::ShiftModifier);
        QCOMPARE(panel->selectedNames(), (QStringList{"alpha", "bet2", "Beta", "gamma"}));

        // Opening a folder clears the marks.
        model->reload();
        QTRY_COMPARE_WITH_TIMEOUT(model->state(), DirectoryModel::State::Loaded, 15s);
        QCOMPARE(model->markedCount(), 0);
    }

    void copiesAndMovesToTheOtherPanel()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        const QString target = m_dir + QStringLiteral("/target");
        QVERIFY(QDir().mkpath(target));
        QFile old(target + QStringLiteral("/notes.txt"));
        QVERIFY(old.open(QIODevice::WriteOnly) && old.write("old") == 3);
        old.close();
        FilePanel *left = window.leftPanel();
        FilePanel *right = window.rightPanel();
        right->model()->open(target);
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 2, 15s);
        left->refresh();
        QTRY_VERIFY_WITH_TIMEOUT(left->model()->rowCount() == 8, 15s);
        QTableView *view = left->view();
        view->setFocus();

        // F5 asks for the destination: the other panel's folder.
        QString suggested;
        bool directShown = true;
        QTimer::singleShot(200, this, [&] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                if (auto *edit = dialog->findChild<QLineEdit *>())
                    suggested = edit->text();
                // Only for copies between two servers.
                directShown = dialog->findChild<QCheckBox *>()->isVisible();
                dialog->reject();
            }
        });
        QTest::keyClick(view, Qt::Key_End);
        QTest::keyClick(view, Qt::Key_F5);
        QCOMPARE(QDir::fromNativeSeparators(suggested), target);
        QVERIFY(!directShown);
        QVERIFY(window.copyJobs().isEmpty());

        // Copy two marked entries; notes.txt exists there.
        QList<dirhatch::ipc::CopyQuestion> asked;
        window.setCopyQuestionHandler([&](CopyJob *job, const dirhatch::ipc::CopyQuestion &q) {
            asked.append(q);
            job->answer(q.questionId(), CopyJob::Action::Overwrite);
        });
        QTest::keyClick(view, Qt::Key_Insert, {}, 50);
        QTest::keyClick(view, Qt::Key_Home);
        QTest::keyClick(view, Qt::Key_Down);
        QTest::keyClick(view, Qt::Key_Insert);
        CopyJob *job = window.copy(false, QDir::toNativeSeparators(target));
        QVERIFY(job);
        // Local copies show no method.
        QVERIFY(dirhatch::CopyProgressDialog::method(job).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(window.copyJobs().isEmpty(), 15s);
        QCOMPARE(asked.size(), 1);
        QCOMPARE(QDir::fromNativeSeparators(asked.first().dst()),
                 target + QStringLiteral("/notes.txt"));
        QFile copied(target + QStringLiteral("/notes.txt"));
        QVERIFY(copied.open(QIODevice::ReadOnly));
        QCOMPARE(copied.readAll(), QByteArray());
        QVERIFY(QFileInfo(target + QStringLiteral("/alpha")).isDir());
        // The other panel shows the result; the source marks are gone.
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 3, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(left->model()->markedCount(), 0, 15s);

        // Move: renamed, gone from the source.
        QTest::keyClick(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(left->searchField(), QStringLiteral("gam"));
        QTest::keyClick(left->searchField(), Qt::Key_Return);
        QVERIFY(window.copy(true, QStringLiteral("target")));
        QTRY_VERIFY_WITH_TIMEOUT(window.copyJobs().isEmpty(), 15s);
        QVERIFY(QFileInfo(target + QStringLiteral("/gamma")).isDir());
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/gamma")));
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 4, 15s);
        QTRY_VERIFY_WITH_TIMEOUT(left->model()->rowCount() == 7, 15s);

        // Errors are reported: copying a folder into itself.
        QTest::keyClick(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(left->searchField(), QStringLiteral("target"));
        QTest::keyClick(left->searchField(), Qt::Key_Return);
        job = window.copy(false, QStringLiteral("target/inside"));
        QVERIFY(job);
        // The window deletes the job when it is done.
        CopyJob::State state = CopyJob::State::Running;
        QString error;
        connect(job, &CopyJob::finished, this, [&, job] {
            state = job->state();
            error = job->errorString();
        });
        QTRY_VERIFY_WITH_TIMEOUT(state != CopyJob::State::Running, 15s);
        QCOMPARE(state, CopyJob::State::Failed);
        QVERIFY2(error.contains(QStringLiteral("into itself")), qPrintable(error));
    }

    void makesFoldersAndDeletes()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        // F7: nested folders; the cursor lands on the new one.
        QTimer::singleShot(200, this, [] {
            if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                dialog->setTextValue(QStringLiteral("made/inner"));
                dialog->accept();
            }
        });
        QTest::keyClick(view, Qt::Key_F7);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(m_dir + QStringLiteral("/made/inner")).isDir(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("made"), 15s);

        // An existing name is reported.
        window.makeDir(QStringLiteral("made"));
        QMessageBox *box = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((box = window.findChild<QMessageBox *>()) && box->isVisible(),
                                 15s);
        QVERIFY2(box->text().contains(QStringLiteral("already exists")), qPrintable(box->text()));
        // Names and server errors are never read as rich text.
        QCOMPARE(box->textFormat(), Qt::PlainText);
        box->close();

        // F8 asks first; Esc cancels and keeps everything, Enter deletes.
        Qt::TextFormat format = Qt::AutoText;
        const auto answer = [this, &format](bool accept, QString *text) {
            QTimer::singleShot(200, this, [accept, text, &format] {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    *text = box->text() + u' ' + box->informativeText();
                    format = box->textFormat();
                    if (accept)
                        QTest::keyClick(box, Qt::Key_Return);
                    else
                        QTest::keyClick(box, Qt::Key_Escape);
                }
            });
        };
        QString asked;
        answer(false, &asked);
        QTest::keyClick(view, Qt::Key_F8);
        QVERIFY2(asked.contains(QStringLiteral("Trash")) ||
                     asked.contains(QStringLiteral("Recycle")),
                 qPrintable(asked));
        QCOMPARE(format, Qt::PlainText);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/made")));

        // Shift+F8 deletes marked entries for good, folders included.
        QTest::keyClick(view, Qt::Key_Insert); // made
        QTest::keyClick(view, Qt::Key_End);
        QTest::keyClick(view, Qt::Key_Insert); // notes.txt
        answer(true, &asked);
        QTest::keyClick(view, Qt::Key_F8, Qt::ShiftModifier);
        QVERIFY2(asked.contains(QStringLiteral("cannot be undone")), qPrintable(asked));
        QTRY_VERIFY_WITH_TIMEOUT(window.copyJobs().isEmpty(), 15s);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(m_dir + QStringLiteral("/made")), 15s);
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/notes.txt")));
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 6, 15s);

#ifdef Q_OS_LINUX
        // F8 moves to the Trash (here a Trash in the test folder). The data
        // folder must exist: otherwise Qt cannot tell that it is on the same
        // disk and tries a Trash at the top of the disk instead.
        QVERIFY(QDir().mkpath(m_dir + QStringLiteral("/data")));
        qputenv("XDG_DATA_HOME", (m_dir + QStringLiteral("/data")).toLocal8Bit());
        QTest::keyClick(view, Qt::Key_Home);
        QTest::keyClick(view, Qt::Key_Down); // alpha
        QSignalSpy trashed(&window, &MainWindow::trashFinished);
        answer(true, &asked);
        QTest::keyClick(view, Qt::Key_F8);
        QTRY_COMPARE_WITH_TIMEOUT(trashed.count(), 1, 15s);
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/alpha")));
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/data/Trash/files/alpha")));
        qunsetenv("XDG_DATA_HOME");
#endif
    }

    void copiesAndRenamesInTheSameFolder()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);
        const auto names = [panel] {
            QStringList list;
            for (int row = 0; row < panel->model()->rowCount(); ++row)
                list.append(
                    panel->model()->index(row, 0).data(DirectoryModel::NameRole).toString());
            return list;
        };
        const auto answer = [this](const QString &text, QString *shown, QString *selected) {
            QTimer::singleShot(200, this, [text, shown, selected] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                auto *edit = dialog ? dialog->findChild<QLineEdit *>() : nullptr;
                if (!edit)
                    return;
                *shown = edit->text();
                *selected = edit->selectedText();
                edit->setText(text);
                dialog->accept();
            });
        };

        // Shift+F5 on notes.txt: a copy with a free name; the extension is
        // not selected, and the cursor goes to the copy.
        QTest::keyClick(view, Qt::Key_End);
        QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
        QString shown, selected;
        answer(QStringLiteral("notes copy.txt"), &shown, &selected);
        QTest::keyClick(view, Qt::Key_F5, Qt::ShiftModifier);
        QCOMPARE(shown, QStringLiteral("notes (2).txt"));
        QCOMPARE(selected, QStringLiteral("notes (2)"));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("notes copy.txt"), 15s);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/notes.txt")));

        // Shift+F6 renames it.
        answer(QStringLiteral("renamed.txt"), &shown, &selected);
        QTest::keyClick(view, Qt::Key_F6, Qt::ShiftModifier);
        QCOMPARE(shown, QStringLiteral("notes copy.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("renamed.txt"), 15s);
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/notes copy.txt")));

        // Only the case of a folder's name: renamed, not moved into itself
        // on a disk that ignores case.
        view->setCurrentIndex(panel->model()->index(names().indexOf(QStringLiteral("alpha")), 0));
        QVERIFY(window.copyInPlace(true, QStringLiteral("ALPHA")));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("ALPHA"), 15s);
        QVERIFY(!names().contains(QStringLiteral("alpha")));
        QVERIFY(QDir(m_dir + QStringLiteral("/ALPHA")).isEmpty());

        // Not a new name in this folder.
        for (const char *bad : {"", "ALPHA", "..", ".", "a/b"})
            QVERIFY2(!window.copyInPlace(false, QLatin1String(bad)), bad);
    }

    void altOAndAltIOpenInTheOtherPanel()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *left = window.leftPanel();
        FilePanel *right = window.rightPanel();
        QTableView *view = left->view();
        QTRY_VERIFY_WITH_TIMEOUT(left->model()->rowCount() == 7, 15s);
        int gamma = -1;
        for (int row = 0; row < left->model()->rowCount(); ++row) {
            if (left->model()->index(row, 0).data(DirectoryModel::NameRole) == "gamma")
                gamma = row;
        }
        view->setCurrentIndex(left->model()->index(gamma, 0));

        // Alt+O: the folder under the cursor. The keyboard stays here, and
        // nothing is typed into the command line (Option+O types "ø").
        QTest::keyClick(view, Qt::Key_O, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QVERIFY(view->hasFocus());
        QVERIFY(window.commandLine()->text().isEmpty());

        // Alt+I: this panel's folder.
        QTest::keyClick(view, Qt::Key_I, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);

#ifdef Q_OS_MACOS
        // What macOS really sends for Option+O: "ø", with the O key's code.
        QKeyEvent optionO(QEvent::KeyPress, Qt::Key_Ooblique, Qt::AltModifier, 0, 0x1F, 0,
                          QStringLiteral("ø"));
        QApplication::sendEvent(view, &optionO);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QVERIFY(window.commandLine()->text().isEmpty());
        QTest::keyClick(view, Qt::Key_I, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);
#endif

        // Alt+O on a file works like Alt+I; on ".." it opens the parent.
        right->model()->open(m_dir + QStringLiteral("/gamma"));
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QTest::keyClick(view, Qt::Key_End);
        QTest::keyClick(view, Qt::Key_O, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);
        QTest::keyClick(view, Qt::Key_Home);
        QTest::keyClick(view, Qt::Key_O, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), canonical(m_root.path()), 15s);
    }

    void quickSearch()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        QTest::keyClick(view, Qt::Key_S, dirhatch::PhysicalControl);
        QLineEdit *search = panel->searchField();
        QVERIFY(search->isVisible());
        QVERIFY(search->hasFocus());
        QVERIFY(window.commandLine()->text().isEmpty());

        // The first name that starts with the text, ignoring case (names
        // sort as .., alpha, bet2, Beta, ...).
        QTest::keyClicks(search, QStringLiteral("BE"));
        QCOMPARE(currentName(panel), QStringLiteral("bet2"));
        QTest::keyClick(search, Qt::Key_Down);
        QCOMPARE(currentName(panel), QStringLiteral("Beta"));
        QTest::keyClick(search, Qt::Key_Down); // wraps around
        QCOMPARE(currentName(panel), QStringLiteral("bet2"));
        QTest::keyClick(search, Qt::Key_Up);
        QCOMPARE(currentName(panel), QStringLiteral("Beta"));
        QTest::keyClicks(search, QStringLiteral("x"));
        QCOMPARE(currentName(panel), QStringLiteral("Beta")); // no match: stays

        // Enter closes the field; the cursor stays on the found entry.
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(!search->isVisible());
        QVERIFY(view->hasFocus());
        QCOMPARE(currentName(panel), QStringLiteral("Beta"));

        QTest::keyClick(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(search, QStringLiteral("no"));
        QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
        QTest::keyClick(search, Qt::Key_Escape);
        QVERIFY(!search->isVisible());
        QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
    }

    void detectsLanguages()
    {
        QCOMPARE(dirhatch::languageForFile(QStringLiteral("main.CPP")), QStringLiteral("C/C++"));
        QCOMPARE(dirhatch::languageForFile(QStringLiteral("CMakeLists.txt")),
                 QStringLiteral("CMake"));
        QCOMPARE(dirhatch::languageForFile(QStringLiteral(".zshrc")), QStringLiteral("Shell"));
        QCOMPARE(
            dirhatch::languageForFile(QStringLiteral("run"), "#!/usr/bin/env -S python3.12 -u"),
            QStringLiteral("Python"));
        QCOMPARE(dirhatch::languageForFile(QStringLiteral("run"), "#!/bin/sh"),
                 QStringLiteral("Shell"));
        QVERIFY(dirhatch::languageForFile(QStringLiteral("notes.txt"), "plain").isEmpty());
    }

    void viewsAndEditsFiles()
    {
        const QString path = m_dir + QStringLiteral("/notes.txt");
        const QByteArray original = "Привіт\r\nworld\r\n";
        writeFile(path, original);
        writeFile(m_dir + QStringLiteral("/data.bin"), QByteArray("\x7f"
                                                                  "ELF\0\1",
                                                                  6));
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        openWindow(window, core);
        FilePanel *panel = window.leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 8, 15s);
        const auto select = [&](const QString &name) {
            QTest::keyClick(view, Qt::Key_S, dirhatch::PhysicalControl);
            QTest::keyClicks(panel->searchField(), name);
            QTest::keyClick(panel->searchField(), Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), name, 15s);
        };

        // F3 views: read-only, over the panels; F3 closes.
        select(QStringLiteral("notes.txt"));
        QTest::keyClick(view, Qt::Key_F3);
        EditorView *editor = window.editorView();
        QVERIFY(editor);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QCOMPARE(editor->text(), original);
        QCOMPARE(canonical(editor->path()), path);
        QVERIFY(!editor->isEditing());
        QVERIFY(!view->isVisible());
        QTest::keyClicks(editor->editor(), QStringLiteral("x"));
        QCOMPARE(editor->text(), original);
        QTest::keyClick(editor->editor(), Qt::Key_F3);
        QVERIFY(!window.editorView());
        QTRY_VERIFY(view->hasFocus());

        // F4 edits; F2 saves and keeps the CRLF line endings.
        QTest::keyClick(view, Qt::Key_F4);
        editor = window.editorView();
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QVERIFY(editor->isEditing());
        editor->editor()->send(SCI_DOCUMENTEND);
        QTest::keyClicks(editor->editor(), QStringLiteral("more"));
        QTest::keyClick(editor->editor(), Qt::Key_Return);
        QVERIFY(editor->isModified());
        QSignalSpy saved(editor, &EditorView::saved);
        QTest::keyClick(editor->editor(), Qt::Key_F2);
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 15s);
        QCOMPARE(readFile(path), original + "more\r\n");
        QVERIFY(!editor->isModified());

        // Changed by someone else: saving asks first.
        writeFile(path, "changed elsewhere");
        QTest::keyClicks(editor->editor(), QStringLiteral("!"));
        QTest::keyClick(editor->editor(), Qt::Key_F2);
        answer(editor, QStringLiteral("Overwrite"));
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 2, 15s);
        QCOMPARE(readFile(path), editor->text());

        // Closing the window or Esc with unsaved changes asks; the file
        // stays as saved.
        const QByteArray last = readFile(path);
        QTest::keyClicks(editor->editor(), QStringLiteral("?"));
        QVERIFY(!window.close());
        answer(editor, QStringLiteral("Cancel"));
        QVERIFY(window.isVisible());
        QCOMPARE(window.editorView(), editor);
        QTest::keyClick(editor->editor(), Qt::Key_Escape);
        answer(editor, QStringLiteral("Don't Save"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.editorView(), 15s);
        QCOMPARE(readFile(path), last);

        // F4 on a binary file asks first.
        select(QStringLiteral("data.bin"));
        QTest::keyClick(view, Qt::Key_F4);
        editor = window.editorView();
        answer(editor, QStringLiteral("Cancel"));
        QTRY_VERIFY_WITH_TIMEOUT(!window.editorView(), 15s);
    }

    void terminalFollowsTheActivePanel()
    {
#ifdef Q_OS_WIN
        QSKIP("Panel sync supports zsh and bash");
#endif
        QTemporaryDir root;
        const QDir base(canonical(root.path()));
        const QString left = base.filePath(QStringLiteral("left"));
        const QString right = base.filePath(QStringLiteral("right"));
        QVERIFY(base.mkpath(left) && base.mkpath(right));

        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        core.start();
        TerminalSession *session = window.terminalSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        window.leftPanel()->view()->setFocus();

        // A folder opened in the active (left) panel.
        window.leftPanel()->model()->open(left);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), left, 15s);

        // The inactive panel does not move the terminal...
        window.rightPanel()->model()->open(right);
        QTRY_COMPARE_WITH_TIMEOUT(window.rightPanel()->model()->state(),
                                  DirectoryModel::State::Loaded, 15s);
        QCOMPARE(canonical(session->directory()), left);

        // ...until it becomes the active one.
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        window.rightPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), right, 15s);

        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        window.leftPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), left, 15s);
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
