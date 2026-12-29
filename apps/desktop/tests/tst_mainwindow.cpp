// SPDX-License-Identifier: MPL-2.0

#include "commandline.h"
#include "copydialogs.h"
#include "copyjob.h"
#include "coreclient.h"
#include "directorymodel.h"
#include "editorview.h"
#include "fileclipboard.h"
#include "filepanel.h"
#include "keys.h"
#include "mainwindow.h"
#include "propertiesdialog.h"
#include "shellquote.h"
#include "syntax.h"
#include "terminalsession.h"
#include "terminalwidget.h"
#include "themedwidgets.h"
#include "themeimport.h"
#include "thememanager.h"
#include "workspace.h"

#include "testkeys.h"

#include <Scintilla.h>
#include <ScintillaEditBase.h>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QUrl>

#include <memory>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

using dirhatch::CommandLine;
using dirhatch::CopyJob;
using dirhatch::CoreClient;
using dirhatch::DirectoryModel;
using dirhatch::EditorView;
using dirhatch::FilePanel;
using dirhatch::MainWindow;
using dirhatch::PropertiesDialog;
using dirhatch::TerminalSession;
using dirhatch::TerminalWidget;
using dirhatch::Theme;
using dirhatch::ThemeColor;
using dirhatch::ThemeManager;
using dirhatch::ThemeSource;
using dirhatch::ThemeSourceInfo;
using dirhatch::themeSources;
using dirhatch::Workspace;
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

// Types text into the input dialog that opens next.
void answerInput(QObject *context, const QString &text)
{
    QTimer::singleShot(200, context, [text] {
        if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
            dialog->setTextValue(text);
            dialog->accept();
        }
    });
}

// The open windows other than except.
QList<MainWindow *> otherWindows(const MainWindow *except)
{
    QList<MainWindow *> windows;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        auto *window = qobject_cast<MainWindow *>(widget);
        if (window && window != except && window->isVisible())
            windows.append(window);
    }
    return windows;
}

} // namespace

class TestMainWindow : public QObject
{
    Q_OBJECT

    // A shown window with the core running; the left panel has read m_dir
    // and has the focus. Where shells have panel sync (not on Windows), the
    // local shell is in m_dir and at its prompt.
    void openWindow(MainWindow &window, CoreClient &core)
    {
        Workspace *tab = window.currentWorkspace();
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        core.start();
        // Opened before that, the panel would be reloaded where it was.
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 15s);
#ifndef Q_OS_WIN
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->syncState(),
                                  TerminalSession::SyncState::Ready, 15s);
#endif
        tab->leftPanel()->view()->setFocus();
        tab->leftPanel()->model()->open(m_dir);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(tab->leftPanel()->model()->path()), m_dir, 15s);
        // The rows show before the listing ends; some commands wait for its end.
        QTRY_COMPARE_WITH_TIMEOUT(tab->leftPanel()->model()->state(), DirectoryModel::State::Loaded,
                                  15s);
#ifndef Q_OS_WIN
        QTRY_COMPARE_WITH_TIMEOUT(canonical(tab->terminalSession()->directory()), m_dir, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->syncState(),
                                  TerminalSession::SyncState::Ready, 15s);
#endif
    }

    // Answers the question that closing a tab or window shows next, after a
    // moment: Enter closes, Esc keeps. m_closeQuestion gets its text.
    void answerClose(bool close, bool dontAsk = false)
    {
        m_closeQuestion.clear();
        QTimer::singleShot(200, this, [this, close, dontAsk] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            // Not the title: message boxes on macOS have none.
            if (!box || !box->text().startsWith(QLatin1String("Close")))
                return;
            m_closeQuestion = box->text() + u' ' + box->informativeText();
            if (dontAsk)
                box->checkBox()->setChecked(true);
            QTest::keyClick(box, close ? Qt::Key_Return : Qt::Key_Escape);
        });
    }

    QTemporaryDir m_root;
    QString m_dir;
    int m_count = 0;
    QString m_closeQuestion;

private slots:
    void initTestCase()
    {
        // Keep the user's DirHatch settings out of the tests. Without an
        // organization name, QSettings cannot write on Windows.
        QCoreApplication::setOrganizationName(QStringLiteral("DirHatch-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_mainwindow"));
        // And the user's themes.
        QStandardPaths::setTestModeEnabled(true);
    }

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
        // With text, the line keeps keys that are shortcuts elsewhere:
        // Shift+Enter runs it rather than opening the file under the cursor.
        const auto takes = [&](int k, Qt::KeyboardModifiers mods, const QString &text = {}) {
            QKeyEvent event(QEvent::ShortcutOverride, k, mods, text);
            return line.takesKey(&event);
        };
        QVERIFY(takes(Qt::Key_Return, Qt::ShiftModifier, QStringLiteral("\r")));
        // Alt+Enter is Properties, also then.
        QVERIFY(!takes(Qt::Key_Return, Qt::AltModifier, QStringLiteral("\r")));
        // And Alt+Shift+Enter counts folder sizes.
        QVERIFY(!takes(Qt::Key_Return, Qt::AltModifier | Qt::ShiftModifier, QStringLiteral("\r")));
        QVERIFY(takes(Qt::Key_Plus, Qt::ShiftModifier, QStringLiteral("+")));
        QVERIFY(takes(Qt::Key_Delete, {}));
        QVERIFY(takes(Qt::Key_A, dirhatch::PhysicalControl));
        QVERIFY(!takes(Qt::Key_V, Qt::ControlModifier, QStringLiteral("v")));
        QVERIFY(!takes(Qt::Key_F5, {}));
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
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        QCOMPARE(tab->mode(), Workspace::Mode::Panels);
        QVERIFY(!tab->terminalArea()->isVisible());
        QVERIFY(tab->commandLine()->isVisible());
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s); // .. and 6 entries

        // Text goes to the command line; arrows still move in the panel.
        QTest::keyClicks(view, QStringLiteral("cd gamx"));
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("cd gamx"));
        const int row = view->currentIndex().row();
        press(view, Qt::Key_Down);
        QCOMPARE(view->currentIndex().row(), row + 1);
        press(view, Qt::Key_Backspace);
        press(view, Qt::Key_A);
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("cd gama"));
        press(view, Qt::Key_Escape);
        QVERIFY(tab->commandLine()->text().isEmpty());

        // Enter runs it in the hidden shell, and the panel follows `cd`.
        QTest::keyClicks(view, QStringLiteral("cd gamma && touch made-here"));
        press(view, Qt::Key_Return);
        QVERIFY(tab->commandLine()->text().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(canonical(panel->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/gamma/made-here")));
        QCOMPARE(tab->mode(), Workspace::Mode::Panels);
        QVERIFY(!tab->terminalArea()->isVisible());

        // With an empty line, Backspace does nothing; Home and Enter work in
        // the panel.
        QTRY_COMPARE_WITH_TIMEOUT(tab->terminalSession()->syncState(),
                                  TerminalSession::SyncState::Ready, 15s);
        press(view, Qt::Key_Backspace);
        QTest::qWait(200);
        QCOMPARE(canonical(panel->model()->path()), m_dir + QStringLiteral("/gamma"));
        press(view, Qt::Key_Home);
        press(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(panel->model()->path()), m_dir, 15s);
        QTRY_VERIFY_WITH_TIMEOUT(currentName(panel) == QStringLiteral("gamma"), 15s);

        // Ctrl+Enter adds the name under the cursor, quoted if needed.
        QTest::keyClicks(view, QStringLiteral("ls "));
        press(view, Qt::Key_Return, dirhatch::PhysicalControl);
        press(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(panel->searchField(), QStringLiteral("two"));
        QTest::keyClick(panel->searchField(), Qt::Key_Return);
        press(view, Qt::Key_Return, dirhatch::PhysicalControl);
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("ls gamma 'two words' "));
        press(view, Qt::Key_Escape);

        // A command right after the panel changed the shell's folder waits
        // for that change instead of running in the old folder.
        TerminalSession *session = tab->terminalSession();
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
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        QTableView *view = tab->leftPanel()->view();
        QTest::keyClicks(view, QStringLiteral("sleep 2"));
        press(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(tab->mode(), Workspace::Mode::Terminal, 5s);
        QVERIFY(tab->isTerminalFull());
        QVERIFY(tab->terminal()->hasFocus());
        QTRY_COMPARE_WITH_TIMEOUT(tab->mode(), Workspace::Mode::Panels, 10s);
        QVERIFY(view->hasFocus());

        // A quick command keeps the terminal hidden.
        QTest::keyClicks(view, QStringLiteral("true"));
        press(view, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!tab->terminalSession()->isCommandRunning(), 5s);
        QTest::qWait(1200);
        QCOMPARE(tab->mode(), Workspace::Mode::Panels);
    }

    void controlOSwitchesModes()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        QTableView *view = tab->leftPanel()->view();

        press(view, Qt::Key_O, dirhatch::PhysicalControl);
        QCOMPARE(tab->mode(), Workspace::Mode::Terminal);
        QVERIFY(tab->terminalArea()->isVisible());
        QVERIFY(!tab->commandLine()->isVisible());
        QVERIFY(tab->isTerminalFull());
        QVERIFY(!tab->leftPanel()->isVisible());
        QVERIFY(tab->terminal()->hasFocus());

        // Ctrl+` to the panels shows them above the terminal.
        press(tab->terminal(), Qt::Key_QuoteLeft, dirhatch::PhysicalControl);
        QVERIFY(!tab->isTerminalFull());
        QVERIFY(tab->leftPanel()->isVisible());
        QVERIFY(view->hasFocus());
        press(view, Qt::Key_QuoteLeft, dirhatch::PhysicalControl);
        QVERIFY(tab->terminal()->hasFocus());
        tab->setTerminalFull(true);
        QVERIFY(!tab->leftPanel()->isVisible());

        // Ctrl+O in the terminal goes back to panels mode.
        press(tab->terminal(), Qt::Key_O, dirhatch::PhysicalControl);
        QCOMPARE(tab->mode(), Workspace::Mode::Panels);
        QVERIFY(!tab->terminalArea()->isVisible());
        QVERIFY(tab->leftPanel()->isVisible());
        QVERIFY(view->hasFocus());
    }

    void homeAndEndGoToTheFirstAndLastEntry()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        for (const Workspace::Mode mode : {Workspace::Mode::Panels, Workspace::Mode::Terminal}) {
            tab->setMode(mode);
            view->setFocus();
            press(view, Qt::Key_End);
            QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
            press(view, Qt::Key_Home);
            QCOMPARE(view->currentIndex().row(), 0); // ".."
        }

        // In panels mode, with text on the command line, they edit the line.
        tab->setMode(Workspace::Mode::Panels);
        press(view, Qt::Key_Down);
        QTest::keyClicks(view, QStringLiteral("ls"));
        press(view, Qt::Key_Home);
        QCOMPARE(tab->commandLine()->cursorPosition(), 0);
        QCOMPARE(view->currentIndex().row(), 1);
        press(view, Qt::Key_End);
        QCOMPARE(tab->commandLine()->cursorPosition(), 2);
        QCOMPARE(view->currentIndex().row(), 1);
        press(view, Qt::Key_Escape);
    }

    void marksEntries()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        DirectoryModel *model = panel->model();
        QTRY_VERIFY_WITH_TIMEOUT(model->rowCount() == 7, 15s);
        // .., alpha, bet2, Beta, gamma, two words, notes.txt

        // Without marks, the entry under the cursor; ".." is never marked.
        press(view, Qt::Key_Home);
        QVERIFY(panel->selectedNames().isEmpty());
        press(view, Qt::Key_Insert);
        QCOMPARE(model->markedCount(), 0);
        QCOMPARE(view->currentIndex().row(), 1);
        QCOMPARE(panel->selectedNames(), QStringList{"alpha"});

        // Insert and Space mark and move down; Shift+arrows too.
        press(view, Qt::Key_Insert);
        press(view, Qt::Key_Space);
        QCOMPARE(view->currentIndex().row(), 3);
        QVERIFY(tab->commandLine()->text().isEmpty());
        press(view, Qt::Key_End);
        press(view, Qt::Key_Up, Qt::ShiftModifier);
        QCOMPARE(view->currentIndex().row(), 5);
        QCOMPARE(panel->selectedNames(), (QStringList{"alpha", "bet2", "notes.txt"}));
        QVERIFY(model->data(model->index(6, 0), DirectoryModel::MarkedRole).toBool());

        // Again unmarks.
        press(view, Qt::Key_Down);
        press(view, Qt::Key_Down, Qt::ShiftModifier);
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
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        const QString target = m_dir + QStringLiteral("/target");
        QVERIFY(QDir().mkpath(target));
        QFile old(target + QStringLiteral("/notes.txt"));
        QVERIFY(old.open(QIODevice::WriteOnly) && old.write("old") == 3);
        old.close();
        FilePanel *left = tab->leftPanel();
        FilePanel *right = tab->rightPanel();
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
        press(view, Qt::Key_End);
        press(view, Qt::Key_F5);
        QCOMPARE(QDir::fromNativeSeparators(suggested), target);
        QVERIFY(!directShown);
        QVERIFY(tab->copyJobs().isEmpty());

        // Copy two marked entries; notes.txt exists there.
        QList<dirhatch::ipc::CopyQuestion> asked;
        tab->setCopyQuestionHandler([&](CopyJob *job, const dirhatch::ipc::CopyQuestion &q) {
            asked.append(q);
            job->answer(q.questionId(), CopyJob::Action::Overwrite);
        });
        press(view, Qt::Key_Insert, {}, 50);
        press(view, Qt::Key_Home);
        press(view, Qt::Key_Down);
        press(view, Qt::Key_Insert);
        CopyJob *job = tab->copy(false, QDir::toNativeSeparators(target));
        QVERIFY(job);
        // Local copies show no method.
        QVERIFY(dirhatch::CopyProgressDialog::method(job).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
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
        press(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(left->searchField(), QStringLiteral("gam"));
        QTest::keyClick(left->searchField(), Qt::Key_Return);
        QVERIFY(tab->copy(true, QStringLiteral("target")));
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QVERIFY(QFileInfo(target + QStringLiteral("/gamma")).isDir());
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/gamma")));
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->rowCount(), 4, 15s);
        QTRY_VERIFY_WITH_TIMEOUT(left->model()->rowCount() == 7, 15s);

        // Errors are reported: copying a folder into itself.
        press(view, Qt::Key_S, dirhatch::PhysicalControl);
        QTest::keyClicks(left->searchField(), QStringLiteral("target"));
        QTest::keyClick(left->searchField(), Qt::Key_Return);
        job = tab->copy(false, QStringLiteral("target/inside"));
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
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        // F7: nested folders; the cursor lands on the new one.
        QTimer::singleShot(200, this, [] {
            if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                dialog->setTextValue(QStringLiteral("made/inner"));
                dialog->accept();
            }
        });
        press(view, Qt::Key_F7);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(m_dir + QStringLiteral("/made/inner")).isDir(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("made"), 15s);

        // An existing name is reported.
        tab->makeDir(QStringLiteral("made"));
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
        press(view, Qt::Key_F8);
        QVERIFY2(asked.contains(QStringLiteral("Trash")) ||
                     asked.contains(QStringLiteral("Recycle")),
                 qPrintable(asked));
        QCOMPARE(format, Qt::PlainText);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/made")));

        // Shift+F8 deletes marked entries for good, folders included.
        press(view, Qt::Key_Insert); // made
        press(view, Qt::Key_End);
        press(view, Qt::Key_Insert); // notes.txt
        answer(true, &asked);
        press(view, Qt::Key_F8, Qt::ShiftModifier);
        QVERIFY2(asked.contains(QStringLiteral("cannot be undone")), qPrintable(asked));
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(m_dir + QStringLiteral("/made")), 15s);
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/notes.txt")));
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 6, 15s);

#ifdef Q_OS_LINUX
        // F8 moves to the Trash (here a Trash in the test folder). The data
        // folder must exist: otherwise Qt cannot tell that it is on the same
        // disk and tries a Trash at the top of the disk instead.
        QVERIFY(QDir().mkpath(m_dir + QStringLiteral("/data")));
        qputenv("XDG_DATA_HOME", (m_dir + QStringLiteral("/data")).toLocal8Bit());
        // Qt's test mode does not read XDG_DATA_HOME.
        QStandardPaths::setTestModeEnabled(false);
        const auto restore = qScopeGuard([] {
            qunsetenv("XDG_DATA_HOME");
            QStandardPaths::setTestModeEnabled(true);
        });
        press(view, Qt::Key_Home);
        press(view, Qt::Key_Down); // alpha
        QSignalSpy trashed(tab, &Workspace::trashFinished);
        answer(true, &asked);
        press(view, Qt::Key_F8);
        QTRY_COMPARE_WITH_TIMEOUT(trashed.count(), 1, 15s);
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/alpha")));
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/data/Trash/files/alpha")));
#endif
    }

    void writesPermissionsLikeChmod()
    {
        using dirhatch::symbolicMode;
        QCOMPARE(symbolicMode(0777, 0755, false), QStringLiteral("u+rwx,go+rx-w"));
        QCOMPARE(symbolicMode(0777, 0755, true), QStringLiteral("u+rwX,go+rX-w"));
        QCOMPARE(symbolicMode(0022, 0, false), QStringLiteral("go-w"));
        QCOMPARE(symbolicMode(0111, 0, true), QStringLiteral("ugo-x"));
        QCOMPARE(symbolicMode(07000, 05000, false), QStringLiteral("u+s,g-s,+t"));
        QVERIFY(symbolicMode(0, 0777, false).isEmpty());
    }

    void showsAndChangesProperties()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        const QString notes = m_dir + QStringLiteral("/notes.txt");
        const QString inner = m_dir + QStringLiteral("/alpha/inner.txt");
        writeFile(notes, QByteArray(2000, 'n'));
        writeFile(inner, QByteArray(500, 'i'));
        const QFile::Permissions rw = QFile::ReadOwner | QFile::WriteOwner;
        QVERIFY(QFile::setPermissions(notes, rw));
        QVERIFY(QFile::setPermissions(inner, rw | QFile::ReadGroup));
        QVERIFY(QFile::setPermissions(m_dir + QStringLiteral("/alpha"), rw | QFile::ExeOwner));
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        // Opens the dialog with its key and waits until it has read all.
        const auto open = [&]() -> PropertiesDialog * {
#ifdef Q_OS_MACOS
            press(view, Qt::Key_I, Qt::ControlModifier);
#else
            press(view, Qt::Key_Return, Qt::AltModifier);
#endif
            auto *dialog = tab->findChild<PropertiesDialog *>();
            if (!dialog)
                return nullptr;
            const auto ready = [dialog] {
                auto *size = dialog->findChild<QLabel *>(QStringLiteral("size"));
                return size && !size->text().contains(QStringLiteral("Counting"));
            };
            return QTest::qWaitFor(ready, 15s) ? dialog : nullptr;
        };
        const auto size = [](PropertiesDialog *dialog) {
            return dialog->findChild<QLabel *>(QStringLiteral("size"))->text();
        };
        const auto closed = [tab] { return !tab->findChild<PropertiesDialog *>(); };

        // On "..": the folder itself, with everything in it. It opens with
        // text in the command line too, and does not run it.
        press(view, Qt::Key_Home);
        QTest::keyClicks(view, QStringLiteral("xyz"));
        PropertiesDialog *dialog = open();
        QVERIFY(dialog);
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("xyz"));
        QVERIFY2(size(dialog).contains(QLocale().toString(2500)), qPrintable(size(dialog)));
        QTest::keyClick(dialog, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(closed(), 5s);
        press(view, Qt::Key_Escape);

        press(view, Qt::Key_End); // notes.txt
        // While the panel reads its folder again, there is a moment without
        // entries. That does not mean the folder.
        bool wasEmpty = false;
        connect(
            panel->model(), &DirectoryModel::modelReset, tab,
            [&] {
                wasEmpty = panel->selectedNames().isEmpty();
                tab->startProperties();
            },
            Qt::SingleShotConnection);
        panel->refresh();
        QTRY_VERIFY_WITH_TIMEOUT(wasEmpty, 15s);
        QVERIFY(closed());
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("notes.txt"), 15s);
        dialog = open();
        QVERIFY(dialog);
        QVERIFY2(size(dialog).contains(QLocale().toString(2000)), qPrintable(size(dialog)));
        const auto box = [&dialog](const char *name) {
            return dialog->findChild<QCheckBox *>(QLatin1String(name));
        };
        auto *octal = dialog->findChild<QLineEdit *>(QStringLiteral("octal"));
        auto *apply = dialog->findChild<QPushButton *>(QStringLiteral("apply"));
#ifdef Q_OS_WIN
        // No Unix permissions here.
        QVERIFY(!octal->isVisible());
        QVERIFY(!apply->isVisible());
        QTest::keyClick(dialog, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(closed(), 5s);
#else
        QCOMPARE(octal->text(), QStringLiteral("600"));
        QVERIFY(apply->isVisible());
        QVERIFY(!apply->isEnabled());
        QVERIFY(!dialog->findChild<QCheckBox *>(QStringLiteral("recursive"))->isVisible());
        // The boxes and the number follow each other.
        box("mode0040")->click();
        QCOMPARE(octal->text(), QStringLiteral("640"));
        QCOMPARE(dialog->changes().modeMask, 0040u);
        octal->selectAll();
        QTest::keyClicks(octal, QStringLiteral("64"));
        QVERIFY(!apply->isEnabled());
        QTest::keyClicks(octal, QStringLiteral("4"));
        QVERIFY(box("mode0004")->isChecked());
        // Enter in an unfinished number does not apply the old one.
        for (int deleted = 1; deleted <= 3; ++deleted) {
            octal->end(false);
            for (int i = 0; i < deleted; ++i)
                QTest::keyClick(octal, Qt::Key_Backspace);
            QVERIFY(!apply->isEnabled());
            QTest::keyClick(octal, Qt::Key_Return);
            QVERIFY(dialog->isVisible());
            QCOMPARE(octal->text(), QStringLiteral("644"));
        }
        QVERIFY(apply->isEnabled());
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(closed() && tab->copyJobs().isEmpty(), 15s);
        QVERIFY(QFile::permissions(notes) & QFile::ReadOther);
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("notes.txt"), 15s);

        // Several: what differs stays, also inside the folder.
        panel->model()->markNames({QStringLiteral("alpha"), QStringLiteral("notes.txt")});
        dialog = open();
        QVERIFY(dialog);
        QVERIFY2(size(dialog).contains(QLocale().toString(2500)), qPrintable(size(dialog)));
        octal = dialog->findChild<QLineEdit *>(QStringLiteral("octal"));
        apply = dialog->findChild<QPushButton *>(QStringLiteral("apply"));
        QCOMPARE(box("mode0040")->checkState(), Qt::PartiallyChecked);
        QCOMPARE(box("mode0400")->checkState(), Qt::Checked);
        QVERIFY(octal->text().isEmpty());
        dialog->findChild<QCheckBox *>(QStringLiteral("recursive"))->click();
        box("mode0020")->click();
        box("mode0010")->click(); // only for the folder
        const dirhatch::AttributeChanges changes = dialog->changes();
        QCOMPARE(changes.modeMask, 0030u);
        QCOMPARE(changes.mode, 0030u);
        QVERIFY(changes.recursive && changes.executeIfAny);
        QVERIFY(changes.user.isEmpty() && changes.group.isEmpty());
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(closed() && tab->copyJobs().isEmpty(), 15s);
        const auto mode = [](const QString &path) {
            return QFile::permissions(path) &
                   (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther);
        };
        QCOMPARE(mode(inner), QFile::ReadGroup | QFile::WriteGroup);
        QCOMPARE(mode(m_dir + QStringLiteral("/alpha")), QFile::WriteGroup | QFile::ExeGroup);
        QCOMPARE(mode(notes), QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther);

        // A group that does not exist is reported.
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->state(), DirectoryModel::State::Loaded, 15s);
        press(view, Qt::Key_End);
        dialog = open();
        QVERIFY(dialog);
        auto *group = dialog->findChild<QLineEdit *>(QStringLiteral("group"));
        group->selectAll();
        QTest::keyClicks(group, QStringLiteral("no-such-group"));
        dialog->findChild<QPushButton *>(QStringLiteral("apply"))->click();
        QMessageBox *message = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((message = tab->findChild<QMessageBox *>()), 15s);
        QVERIFY2(message->text().contains(QStringLiteral("no-such-group")),
                 qPrintable(message->text()));
        message->close();
#endif
    }

    // A new owner takes setuid away, unless the user sets it again.
    void propertiesOfASetuidProgram()
    {
#ifdef Q_OS_WIN
        QSKIP("no Unix permissions here");
#else
        const QString program = m_dir + QStringLiteral("/program");
        writeFile(program, "x");
        QCOMPARE(::chmod(QFile::encodeName(program).constData(), 04755), 0);
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        core.start();
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 15s);
        PropertiesDialog::Target target;
        target.dir = m_dir;
        target.names = {QStringLiteral("program")};
        auto *dialog = new PropertiesDialog(&core, nullptr, target);
        const auto cleanup = qScopeGuard([dialog] { delete dialog; });
        dialog->show();
        auto *octal = dialog->findChild<QLineEdit *>(QStringLiteral("octal"));
        QTRY_COMPARE_WITH_TIMEOUT(octal->text(), QStringLiteral("4755"), 15s);
        auto *setuid = dialog->findChild<QCheckBox *>(QStringLiteral("mode4000"));
        auto *group = dialog->findChild<QLineEdit *>(QStringLiteral("group"));
        const auto warns = [dialog] {
            return dialog->findChild<QLabel *>(QStringLiteral("summary"))
                ->text()
                .contains(QStringLiteral("Set user ID"));
        };
        setuid->click();
        setuid->click();
        QCOMPARE(dialog->changes().modeMask, 0u);
        group->selectAll();
        QTest::keyClicks(group, QStringLiteral("other"));
        QCOMPARE(dialog->changes().modeMask, 04000u);
        QCOMPARE(dialog->changes().mode, 04000u);
        QVERIFY(!warns());

        auto *untouched = new PropertiesDialog(&core, nullptr, target);
        const auto cleanup2 = qScopeGuard([untouched] { delete untouched; });
        untouched->show();
        octal = untouched->findChild<QLineEdit *>(QStringLiteral("octal"));
        QTRY_COMPARE_WITH_TIMEOUT(octal->text(), QStringLiteral("4755"), 15s);
        group = untouched->findChild<QLineEdit *>(QStringLiteral("group"));
        auto *summary = untouched->findChild<QLabel *>(QStringLiteral("summary"));
        QVERIFY(!summary->text().contains(QStringLiteral("Set user ID")));
        group->selectAll();
        QTest::keyClicks(group, QStringLiteral("other"));
        QCOMPARE(untouched->changes().modeMask, 0u);
        QVERIFY2(summary->text().contains(QStringLiteral("Set user ID")),
                 qPrintable(summary->text()));
#endif
    }

    void propertiesOfAMissingFile()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        core.start();
        QTRY_COMPARE_WITH_TIMEOUT(core.state(), CoreClient::State::Ready, 15s);
        PropertiesDialog::Target target;
        target.dir = m_dir;
        target.names = {QStringLiteral("gone.txt")};
        auto *dialog = new PropertiesDialog(&core, nullptr, target);
        const auto cleanup = qScopeGuard([dialog] { delete dialog; });
        dialog->show();
        auto *hint = dialog->findChild<QLabel *>(QStringLiteral("hint"));
        QTRY_VERIFY_WITH_TIMEOUT(hint->isVisible(), 15s);
        QCOMPARE(hint->text(), QStringLiteral("This does not exist any more."));
    }

    void copiesAndRenamesInTheSameFolder()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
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
        press(view, Qt::Key_End);
        QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
        QString shown, selected;
        answer(QStringLiteral("notes copy.txt"), &shown, &selected);
        press(view, Qt::Key_F5, Qt::ShiftModifier);
        QCOMPARE(shown, QStringLiteral("notes (2).txt"));
        QCOMPARE(selected, QStringLiteral("notes (2)"));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("notes copy.txt"), 15s);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/notes.txt")));

        // Shift+F6 renames it.
        answer(QStringLiteral("renamed.txt"), &shown, &selected);
        press(view, Qt::Key_F6, Qt::ShiftModifier);
        QCOMPARE(shown, QStringLiteral("notes copy.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("renamed.txt"), 15s);
        QVERIFY(!QFileInfo::exists(m_dir + QStringLiteral("/notes copy.txt")));

        // Only the case of a folder's name: renamed, not moved into itself
        // on a disk that ignores case.
        view->setCurrentIndex(panel->model()->index(names().indexOf(QStringLiteral("alpha")), 0));
        QVERIFY(tab->copyInPlace(true, QStringLiteral("ALPHA")));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("ALPHA"), 15s);
        QVERIFY(!names().contains(QStringLiteral("alpha")));
        QVERIFY(QDir(m_dir + QStringLiteral("/ALPHA")).isEmpty());

        // Not a new name in this folder.
        for (const char *bad : {"", "ALPHA", "..", ".", "a/b"})
            QVERIFY2(!tab->copyInPlace(false, QLatin1String(bad)), bad);
    }

    void altOAndAltIOpenInTheOtherPanel()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *left = tab->leftPanel();
        FilePanel *right = tab->rightPanel();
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
        press(view, Qt::Key_O, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QVERIFY(view->hasFocus());
        QVERIFY(tab->commandLine()->text().isEmpty());

        // Alt+I: this panel's folder.
        press(view, Qt::Key_I, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);

#ifdef Q_OS_MACOS
        // What macOS really sends for Option+O: "ø", with the O key's code.
        QKeyEvent optionO(QEvent::KeyPress, Qt::Key_Ooblique, Qt::AltModifier, 0, 0x1F, 0,
                          QStringLiteral("ø"));
        QApplication::sendEvent(view, &optionO);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        QVERIFY(tab->commandLine()->text().isEmpty());
        press(view, Qt::Key_I, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);
#endif

        // Alt+O on a file works like Alt+I; on ".." it opens the parent.
        right->model()->open(m_dir + QStringLiteral("/gamma"));
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        press(view, Qt::Key_End);
        press(view, Qt::Key_O, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);
        press(view, Qt::Key_Home);
        press(view, Qt::Key_O, Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), canonical(m_root.path()), 15s);
    }

    void quickSearch()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);

        press(view, Qt::Key_S, dirhatch::PhysicalControl);
        QLineEdit *search = panel->searchField();
        QVERIFY(search->isVisible());
        QVERIFY(search->hasFocus());
        QVERIFY(tab->commandLine()->text().isEmpty());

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

        press(view, Qt::Key_S, dirhatch::PhysicalControl);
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
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 8, 15s);
        const auto select = [&](const QString &name) {
            press(view, Qt::Key_S, dirhatch::PhysicalControl);
            QTest::keyClicks(panel->searchField(), name);
            QTest::keyClick(panel->searchField(), Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), name, 15s);
        };

        // F3 views: read-only, over the panels; F3 closes.
        select(QStringLiteral("notes.txt"));
        press(view, Qt::Key_F3);
        EditorView *editor = tab->editorView();
        QVERIFY(editor);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QCOMPARE(editor->text(), original);
        QCOMPARE(canonical(editor->path()), path);
        QVERIFY(!editor->isEditing());
        QVERIFY(!view->isVisible());
        QTest::keyClicks(editor->editor(), QStringLiteral("x"));
        QCOMPARE(editor->text(), original);
        press(editor->editor(), Qt::Key_F3);
        QVERIFY(!tab->editorView());
        QTRY_VERIFY(view->hasFocus());

        // F4 edits; F2 saves and keeps the CRLF line endings.
        press(view, Qt::Key_F4);
        editor = tab->editorView();
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QVERIFY(editor->isEditing());
        editor->editor()->send(SCI_DOCUMENTEND);
        QTest::keyClicks(editor->editor(), QStringLiteral("more"));
        press(editor->editor(), Qt::Key_Return);
        QVERIFY(editor->isModified());
        QSignalSpy saved(editor, &EditorView::saved);
        press(editor->editor(), Qt::Key_F2);
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 15s);
        QCOMPARE(readFile(path), original + "more\r\n");
        QVERIFY(!editor->isModified());

        // Changed by someone else: saving asks first.
        writeFile(path, "changed elsewhere");
        QTest::keyClicks(editor->editor(), QStringLiteral("!"));
        press(editor->editor(), Qt::Key_F2);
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
        QCOMPARE(tab->editorView(), editor);
        press(editor->editor(), Qt::Key_Escape);
        answer(editor, QStringLiteral("Don't Save"));
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);
        QCOMPARE(readFile(path), last);

        // F4 on a binary file asks first.
        select(QStringLiteral("data.bin"));
        press(view, Qt::Key_F4);
        editor = tab->editorView();
        answer(editor, QStringLiteral("Cancel"));
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);
    }

    void shiftF4EditsNewFiles()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);
        const QString path = m_dir + QStringLiteral("/new.py");

        // Shift+F4 asks for a name; a missing file opens empty in the editor.
        // Closing it unchanged creates nothing.
        QTimer::singleShot(200, this, [] {
            if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                dialog->setTextValue(QStringLiteral("new.py"));
                dialog->accept();
            }
        });
        press(view, Qt::Key_F4, Qt::ShiftModifier);
        EditorView *editor = tab->editorView();
        QVERIFY(editor);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QVERIFY(editor->isNew() && editor->isEditing());
        QCOMPARE(editor->text(), QByteArray());
        QCOMPARE(editor->language(), QStringLiteral("Python"));
        press(editor->editor(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);
        QVERIFY(!QFileInfo::exists(path));

        // Saving creates it, and the cursor goes to it.
        QVERIFY(tab->editNewFile(QStringLiteral("new.py")));
        editor = tab->editorView();
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QTest::keyClicks(editor->editor(), QStringLiteral("print(1)"));
        QSignalSpy saved(editor, &EditorView::saved);
        press(editor->editor(), Qt::Key_F2);
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 15s);
        QCOMPARE(readFile(path), QByteArray("print(1)"));
        QVERIFY(!editor->isNew());
        press(editor->editor(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("new.py"), 15s);

        // An existing file opens as it is.
        QVERIFY(tab->editNewFile(QStringLiteral("new.py")));
        editor = tab->editorView();
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QVERIFY(!editor->isNew());
        QCOMPARE(editor->text(), QByteArray("print(1)"));
        press(editor->editor(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);

        // Created by someone else meanwhile: saving asks first.
        const QString other = m_dir + QStringLiteral("/other.txt");
        QVERIFY(tab->editNewFile(QStringLiteral("other.txt")));
        editor = tab->editorView();
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        writeFile(other, "theirs");
        QTest::keyClicks(editor->editor(), QStringLiteral("mine"));
        QSignalSpy savedOther(editor, &EditorView::saved);
        press(editor->editor(), Qt::Key_F2);
        answer(editor, QStringLiteral("Overwrite"));
        QTRY_COMPARE_WITH_TIMEOUT(savedOther.count(), 1, 15s);
        QCOMPARE(readFile(other), QByteArray("mine"));
        press(editor->editor(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);

        // Only plain names.
        for (const char *name : {"sub/x.txt", ".", ".."})
            QVERIFY(!tab->editNewFile(QLatin1String(name)));
        QVERIFY(!tab->editorView());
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
        Workspace *tab = window.currentWorkspace();
        window.resize(1000, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        core.start();
        TerminalSession *session = tab->terminalSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        tab->leftPanel()->view()->setFocus();

        // A folder opened in the active (left) panel.
        tab->leftPanel()->model()->open(left);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), left, 15s);

        // The inactive panel does not move the terminal...
        tab->rightPanel()->model()->open(right);
        QTRY_COMPARE_WITH_TIMEOUT(tab->rightPanel()->model()->state(),
                                  DirectoryModel::State::Loaded, 15s);
        QCOMPARE(canonical(session->directory()), left);

        // ...until it becomes the active one.
        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        tab->rightPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), right, 15s);

        QTRY_COMPARE_WITH_TIMEOUT(session->syncState(), TerminalSession::SyncState::Ready, 15s);
        tab->leftPanel()->view()->setFocus();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(session->directory()), left, 15s);
    }

    void fileClipboardFormats()
    {
        using dirhatch::FileClipboard;
        // DirHatch's own format, for server files too; other apps get text.
        const std::unique_ptr<QMimeData> server(
            dirhatch::fileClipboardData({QStringLiteral("user@host"),
                                         QStringLiteral("/srv"),
                                         {QStringLiteral("a b"), QStringLiteral("c")}},
                                        true, QStringLiteral("user@host:")));
        QCOMPARE(server->text(), QStringLiteral("user@host:/srv/a b\nuser@host:/srv/c"));
        QVERIFY(server->urls().isEmpty());
        FileClipboard read = dirhatch::readFileClipboard(server.get());
        QCOMPARE(read.groups.size(), 1);
        QCOMPARE(read.groups[0].destination, QStringLiteral("user@host"));
        QCOMPARE(read.groups[0].dir, QStringLiteral("/srv"));
        QCOMPARE(read.groups[0].names, QStringList({QStringLiteral("a b"), QStringLiteral("c")}));
        QVERIFY(read.cut);

        // Local files from another app, by folder; links to web pages are not files.
        QMimeData other;
        other.setUrls({QUrl::fromLocalFile(m_dir + QStringLiteral("/notes.txt")),
                       QUrl::fromLocalFile(m_dir + QStringLiteral("/alpha/")),
                       QUrl(QStringLiteral("https://example.com/x"))});
        read = dirhatch::readFileClipboard(&other);
        QCOMPARE(read.groups.size(), 1);
        QVERIFY(read.groups[0].destination.isEmpty());
        QCOMPARE(read.groups[0].dir, QDir::toNativeSeparators(m_dir));
        QCOMPARE(read.groups[0].names,
                 QStringList({QStringLiteral("notes.txt"), QStringLiteral("alpha")}));
        QVERIFY(!read.cut);
        // Cut in GNOME's file manager.
        other.setData(QStringLiteral("x-special/gnome-copied-files"), "cut\nfile:///x");
        QVERIFY(dirhatch::readFileClipboard(&other).cut);

        // Text is not files.
        QMimeData text;
        text.setText(QStringLiteral("ls -l"));
        QVERIFY(dirhatch::readFileClipboard(&text).groups.isEmpty());
    }

    void panelCommands()
    {
        touch(m_dir + QStringLiteral("/extra.log"));
        touch(m_dir + QStringLiteral("/.dot"));
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *left = tab->leftPanel();
        FilePanel *right = tab->rightPanel();
        QTableView *view = left->view();
        DirectoryModel *model = left->model();
        QTRY_VERIFY_WITH_TIMEOUT(model->rowCount() == 9, 15s);
        right->model()->open(m_dir + QStringLiteral("/alpha"));
        QTRY_COMPARE_WITH_TIMEOUT(right->model()->state(), DirectoryModel::State::Loaded, 15s);

        // Mark All and Unmark All (Cmd+A and Option+Cmd+A on macOS).
        press(view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(model->markedCount(), 8);
        press(view, Qt::Key_A,
              dirhatch::IsMac ? Qt::ControlModifier | Qt::AltModifier
                              : Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(model->markedCount(), 0);

        // + marks by a mask, * inverts the marks: files, and folders when
        // the dialog's check box says so (remembered for *).
        const auto answerMask = [this](const QString &mask, bool folders) {
            QTimer::singleShot(200, this, [mask, folders] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog)
                    return;
                dialog->findChild<QLineEdit *>()->setText(mask);
                dialog->findChild<QCheckBox *>()->setChecked(folders);
                dialog->accept();
            });
        };
        answerMask(QStringLiteral("*.TXT"), false);
        press(view, Qt::Key_Plus);
        QCOMPARE(model->markedNames(), QStringList({QStringLiteral("notes.txt")}));
        press(view, Qt::Key_Asterisk);
        QCOMPARE(model->markedNames(),
                 QStringList({QStringLiteral(".dot"), QStringLiteral("extra.log")}));
        model->clearMarks();
        answerMask(QStringLiteral("a*"), true);
        press(view, Qt::Key_Plus);
        QCOMPARE(model->markedNames(), QStringList({QStringLiteral("alpha")}));
        QVERIFY(Workspace::marksFolders());
        press(view, Qt::Key_Asterisk);
        QCOMPARE(model->markedCount(), 7);
        QVERIFY(!model->isMarked(1)); // alpha
        model->clearMarks();
        QSettings().remove(QStringLiteral("panels/markFolders"));

        // With text in the command line, the line takes these keys.
        QTest::keyClicks(view, QStringLiteral("ls"));
        press(view, Qt::Key_Plus);
        press(view, Qt::Key_Minus);
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("ls+-"));
#ifndef Q_OS_MACOS
        press(view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(tab->commandLine()->cursorPosition(), 0);
        QCOMPARE(model->markedCount(), 0);
        press(view, Qt::Key_U, Qt::ControlModifier); // clears to the cursor: nothing
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("ls+-"));
#endif
        press(view, Qt::Key_Escape);
        QVERIFY(tab->commandLine()->text().isEmpty());
        // Paste: text from the clipboard goes to the command line.
        QApplication::clipboard()->setText(QStringLiteral("echo hi"));
        press(view, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("echo hi"));
        press(view, Qt::Key_Escape);

        // Compare Folders (Shift+F2) marks what alpha (empty) lacks.
        press(view, Qt::Key_F2, Qt::ShiftModifier);
        QCOMPARE(model->markedCount(), 8);
        QCOMPARE(right->model()->markedCount(), 0);
        model->clearMarks();

        // Show Hidden Files (Cmd+Shift+. on macOS, Ctrl+H elsewhere).
        if (dirhatch::IsMac)
            press(view, Qt::Key_Period, Qt::ControlModifier | Qt::ShiftModifier);
        else
            press(view, Qt::Key_H, Qt::ControlModifier);
        QVERIFY(!Workspace::showsHiddenFiles());
        QTRY_VERIFY_WITH_TIMEOUT(model->rowCount() == 8, 15s);
        QSettings().remove(QStringLiteral("panels/showHidden"));

        // Copy and paste files: into the other panel, and a copy with a
        // free name in the same folder.
        press(view, Qt::Key_End);
        QCOMPARE(currentName(left), QStringLiteral("notes.txt"));
        press(view, Qt::Key_C, Qt::ControlModifier);
        press(view, Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_dir + QStringLiteral("/notes (2).txt")), 15s);
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        press(view, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), right->view());
        // Paste works while the folder is read again (as after a copy).
        right->refresh();
        QCOMPARE(right->model()->state(), DirectoryModel::State::Loading);
        press(right->view(), Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(m_dir + QStringLiteral("/alpha/notes.txt")),
                                 15s);
        QTRY_VERIFY_WITH_TIMEOUT(tab->copyJobs().isEmpty(), 15s);
        QVERIFY(QFileInfo::exists(m_dir + QStringLiteral("/notes.txt")));

        // Ctrl+Shift+N (Cmd+Shift+N) makes a folder, as in Finder and Explorer.
        press(right->view(), Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), view);
        answerInput(this, QStringLiteral("fresh"));
        press(view, Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(m_dir + QStringLiteral("/fresh")).isDir(), 15s);
        QCOMPARE(window.workspaceCount(), 1);
        QCOMPARE(otherWindows(&window).size(), 0);

        // Enter a folder, then Back, Forward, and Parent Folder.
        press(view, Qt::Key_Home);
        press(view, Qt::Key_Down); // alpha
        press(view, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(model->path()), m_dir + QStringLiteral("/alpha"), 15s);
        const auto back = [&](bool forward) {
            if (dirhatch::IsMac)
                press(view, forward ? Qt::Key_BracketRight : Qt::Key_BracketLeft,
                      Qt::ControlModifier);
            else
                press(view, forward ? Qt::Key_Right : Qt::Key_Left, Qt::AltModifier);
        };
        back(false);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(model->path()), m_dir, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(left), QStringLiteral("alpha"), 15s);
        back(true);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(model->path()), m_dir + QStringLiteral("/alpha"), 15s);
        press(view, dirhatch::IsMac ? Qt::Key_Up : Qt::Key_PageUp, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(model->path()), m_dir, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(currentName(left), QStringLiteral("alpha"), 15s);

        // Swap Panels (Control+U): the keyboard goes with the folder.
        right->model()->open(m_dir + QStringLiteral("/gamma"));
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()),
                                  m_dir + QStringLiteral("/gamma"), 15s);
        press(view, Qt::Key_U, dirhatch::PhysicalControl);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(model->path()), m_dir + QStringLiteral("/gamma"), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(right->model()->path()), m_dir, 15s);
        QTRY_COMPARE(QApplication::focusWidget(), right->view());
        // The path bars show which panel is active.
        const auto pathBar = [](const FilePanel *panel) {
            return panel->findChild<dirhatch::PathEdit *>()->palette().color(QPalette::Base);
        };
        const Theme &theme = ThemeManager::instance()->theme();
        QCOMPARE(pathBar(right), theme.color(ThemeColor::PathBarActiveBackground));
        QCOMPARE(pathBar(left), theme.color(ThemeColor::PathBarBackground));

        // Sort by size: Ctrl+F6, or Control+Option+Cmd+6 on macOS.
        if (dirhatch::IsMac)
            press(right->view(), Qt::Key_6,
                  Qt::MetaModifier | Qt::AltModifier | Qt::ControlModifier);
        else
            press(right->view(), Qt::Key_F6, Qt::ControlModifier);
        QCOMPARE(right->model()->sortKey(), DirectoryModel::SortKey::Size);
        QVERIFY(right->model()->isSortDescending());
    }

    void countsFolderSizes()
    {
        writeFile(m_dir + QStringLiteral("/alpha/x"), QByteArray(2000, 'x'));
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        QTableView *view = tab->leftPanel()->view();
        DirectoryModel *model = tab->leftPanel()->model();
        const auto statusShows = [&](const QString &text) {
            for (const QLabel *label : tab->leftPanel()->findChildren<QLabel *>()) {
                if (label->text().contains(text))
                    return true;
            }
            return false;
        };
        const auto size = [model] {
            return model->index(1, DirectoryModel::SizeColumn).data().toString(); // alpha
        };

        // Also with text in the command line, which stays.
        press(view, Qt::Key_Home);
        press(view, Qt::Key_Down);
        QTest::keyClicks(view, QStringLiteral("ls"));
        press(view, Qt::Key_Return, Qt::AltModifier | Qt::ShiftModifier);
        QVERIFY(model->isCounting());
        QVERIFY(statusShows(QStringLiteral("0 of 5")));
        QTRY_VERIFY_WITH_TIMEOUT(!model->isCounting(), 15s);
        QCOMPARE(size(), QLocale().formattedDataSize(2000));
        QVERIFY(!statusShows(QStringLiteral("Counting")));
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("ls"));
        QCOMPARE(canonical(model->path()), m_dir);

        // Esc clears the command line first, then stops counting.
        press(view, Qt::Key_Return, Qt::AltModifier | Qt::ShiftModifier);
        QVERIFY(model->isCounting());
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(tab->commandLine()->text().isEmpty());
        if (model->isCounting()) {
            QTest::keyClick(view, Qt::Key_Escape);
            QVERIFY(!model->isCounting());
        }

        // Ctrl+Space (Option+Enter on macOS): the folder under the cursor, which
        // stays there, also if others are marked.
        const auto countCurrent = [view] {
            if (dirhatch::IsMac)
                press(view, Qt::Key_Return, Qt::AltModifier);
            else
                press(view, Qt::Key_Space, Qt::ControlModifier);
        };
        model->reload();
        QTRY_COMPARE_WITH_TIMEOUT(model->state(), DirectoryModel::State::Loaded, 15s);
        press(view, Qt::Key_Home);
        countCurrent(); // ".."
        QVERIFY(!model->isCounting());
        QVERIFY(tab->statusBar()->currentMessage().contains(QStringLiteral("cursor")));
        press(view, Qt::Key_Down);
        model->markNames({QStringLiteral("gamma")});
        QTest::keyClicks(view, QStringLiteral("ls"));
        countCurrent();
        QCOMPARE(model->foldersToCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!model->isCounting(), 15s);
        QCOMPARE(size(), QLocale().formattedDataSize(2000));
        QCOMPARE(currentName(tab->leftPanel()), QStringLiteral("alpha"));
        QCOMPARE(model->markedNames(), QStringList{QStringLiteral("gamma")});
        QCOMPARE(tab->commandLine()->text(), QStringLiteral("ls"));
        QCOMPARE(canonical(model->path()), m_dir);
        press(view, Qt::Key_Escape);
        model->clearMarks();

        // With marked folders, only those.
        model->markNames({QStringLiteral("alpha"), QStringLiteral("notes.txt")});
        press(view, Qt::Key_Return, Qt::AltModifier | Qt::ShiftModifier);
        QCOMPARE(model->foldersToCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!model->isCounting(), 15s);
        QVERIFY(statusShows(QLocale().formattedDataSize(2000)));

        // Nothing to count.
        model->open(m_dir + QStringLiteral("/gamma"));
        QTRY_COMPARE_WITH_TIMEOUT(canonical(model->path()), m_dir + QStringLiteral("/gamma"), 15s);
        QTRY_COMPARE_WITH_TIMEOUT(model->state(), DirectoryModel::State::Loaded, 15s);
        press(view, Qt::Key_Return, Qt::AltModifier | Qt::ShiftModifier);
        QVERIFY(!model->isCounting());
        QVERIFY(tab->statusBar()->currentMessage().contains(QStringLiteral("no folders")));
    }

    void editorCommands()
    {
        writeFile(m_dir + QStringLiteral("/code.py"), "a = 1\nb = 2\nc = 3\n");
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        FilePanel *panel = tab->leftPanel();
        QTableView *view = panel->view();
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 8, 15s);
        press(view, Qt::Key_End);
        press(view, Qt::Key_Up);
        QCOMPARE(currentName(panel), QStringLiteral("code.py"));

        // The viewer: Next File, then q closes.
        press(view, Qt::Key_F3);
        EditorView *editor = tab->editorView();
        QVERIFY(editor);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        if (dirhatch::IsMac)
            press(editor->editor(), Qt::Key_Right, Qt::AltModifier | Qt::ControlModifier);
        else
            press(editor->editor(), Qt::Key_PageDown, Qt::ControlModifier);
        QCOMPARE(editor->file().name, QStringLiteral("notes.txt"));
        QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
        press(editor->editor(), Qt::Key_Q);
        QVERIFY(!tab->editorView());

        press(view, Qt::Key_Up);
        press(view, Qt::Key_F4);
        editor = tab->editorView();
        QVERIFY(editor);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        ScintillaEditBase *text = editor->editor();

        // Cmd+/ (Ctrl+/) comments the line, and again uncomments it.
        press(text, Qt::Key_Slash, Qt::ControlModifier);
        QCOMPARE(editor->text(), QByteArray("# a = 1\nb = 2\nc = 3\n"));
        press(text, Qt::Key_Slash, Qt::ControlModifier);
        QCOMPARE(editor->text(), QByteArray("a = 1\nb = 2\nc = 3\n"));

        // Select Line, then Duplicate Line and Delete Line.
        press(text, Qt::Key_L, Qt::ControlModifier);
        QCOMPARE(text->send(SCI_GETSELECTIONEND), 6);
        press(text, Qt::Key_L, Qt::ControlModifier);
        QCOMPARE(text->send(SCI_GETSELECTIONEND), 12);
        text->send(SCI_GOTOPOS, 0);
        press(text, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor->text(), QByteArray("a = 1\na = 1\nb = 2\nc = 3\n"));
        press(text, Qt::Key_K, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor->text(), QByteArray("a = 1\nb = 2\nc = 3\n"));

        // Move Line Down (Control+Cmd+Down on macOS).
        text->send(SCI_GOTOPOS, 0);
        press(text, Qt::Key_Down,
              dirhatch::IsMac ? Qt::MetaModifier | Qt::ControlModifier
                              : Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor->text(), QByteArray("b = 2\na = 1\nc = 3\n"));

        // Select Next Match adds the next "=" as a selection.
        text->send(SCI_SETSEL, 2, 3);
        press(text, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(text->send(SCI_GETSELECTIONS), 2);
        text->send(SCI_GOTOPOS, 0);

        // Replace All.
        editor->showFind(true);
        QVERIFY(editor->replaceField()->isVisible());
        editor->findField()->setText(QStringLiteral(" = "));
        editor->replaceField()->setText(QStringLiteral(" := "));
        QCOMPARE(editor->replaceAll(), 3);
        QCOMPARE(editor->text(), QByteArray("b := 2\na := 1\nc := 3\n"));
        // Esc in the find field closes the find bar, not the editor.
        press(editor->findField(), Qt::Key_Escape);
        QVERIFY(!editor->findField()->isVisible());
        QCOMPARE(tab->editorView(), editor);

#ifdef Q_OS_MACOS
        // Mac text keys: Cmd+Right to the line end, Option+Left a word back.
        text->send(SCI_GOTOPOS, 0);
        press(text, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(text->send(SCI_GETCURRENTPOS), 6);
        press(text, Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(text->send(SCI_GETCURRENTPOS), 5);
        press(text, Qt::Key_E, Qt::MetaModifier);
        QCOMPARE(text->send(SCI_GETCURRENTPOS), 6);
        press(text, Qt::Key_A, Qt::MetaModifier);
        QCOMPARE(text->send(SCI_GETCURRENTPOS), 0);
#endif

        // Cmd+W (Ctrl+W) closes the editor, not the tab.
        press(text, Qt::Key_W, Qt::ControlModifier);
        answer(editor, QStringLiteral("Don't Save"));
        QTRY_VERIFY_WITH_TIMEOUT(!tab->editorView(), 15s);
        QCOMPARE(window.workspaceCount(), 1);
        QVERIFY(window.isVisible());
    }

    void terminalCommands()
    {
        TerminalWidget terminal;
        terminal.resize(400, 200);
        terminal.show();
        QVERIFY(QTest::qWaitForWindowExposed(&terminal));
        dirhatch::TerminalScreen *screen = terminal.screen();
        QList<qint64> prompts;
        for (int i = 0; i < 3; ++i) {
            prompts.append(screen->cursorLine());
            screen->write("\x1b]133;A\x07$ command\r\n");
            for (int line = 0; line < 30; ++line)
                screen->write("output\r\n");
        }
        screen->write("\x1b]133;A\x07$ ");
        QScrollBar *bar = terminal.verticalScrollBar();
        QCOMPARE(bar->value(), bar->maximum());

        // Previous and Next Command scroll to the marked prompts.
        QVERIFY(terminal.jumpToPrompt(true));
        QCOMPARE(bar->value(), prompts[2] - screen->firstLine());
        QVERIFY(terminal.jumpToPrompt(true));
        QCOMPARE(bar->value(), prompts[1] - screen->firstLine());
        QVERIFY(terminal.jumpToPrompt(false));
        QCOMPARE(bar->value(), prompts[2] - screen->firstLine());
        QVERIFY(terminal.jumpToPrompt(false));
        QCOMPARE(bar->value(), bar->maximum());
        terminal.scrollToTop();
        QCOMPARE(bar->value(), 0);

        terminal.selectAll();
        QVERIFY(terminal.selectedText().startsWith(QStringLiteral("$ command\noutput")));

        // Clear keeps only the prompt's line.
        terminal.clear();
        QCOMPARE(screen->scrollbackLines(), 0);
        QCOMPARE(screen->cursorRow(), 0);
        QCOMPARE(screen->text(screen->cursorLine(), 0, screen->cursorLine() + 1, 0).trimmed(),
                 QStringLiteral("$"));
        QVERIFY(!terminal.hasSelection());
        QVERIFY(!terminal.jumpToPrompt(true));
    }

    void newTabsAndWindows()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        QTabBar *bar = window.tabs()->tabBar();
        const QString home = canonical(QDir::homePath());
        const QString alpha = m_dir + QStringLiteral("/alpha");
        QVERIFY(!bar->isVisible());

        // Ctrl+T (Cmd+T on macOS): the home folder in both panels, in a new
        // tab with its own shells and connections.
        press(tab->leftPanel()->view(), Qt::Key_T, Qt::ControlModifier);
        QCOMPARE(window.workspaceCount(), 2);
        Workspace *fresh = window.currentWorkspace();
        QVERIFY(fresh != tab);
        QVERIFY(bar->isVisible());
        QTRY_COMPARE(QApplication::focusWidget(), fresh->leftPanel()->view());
        QTRY_COMPARE_WITH_TIMEOUT(canonical(fresh->leftPanel()->model()->path()), home, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(fresh->rightPanel()->model()->path()), home, 15s);
        QCOMPARE(bar->tabText(1), fresh->title());
        QVERIFY(fresh->terminalSession() != tab->terminalSession());
        QVERIFY(fresh->connections() != tab->connections());
        // A disk's top folder has no name: the title shows "/" or "C:\".
        fresh->leftPanel()->model()->open(QDir::rootPath());
        QTRY_VERIFY2_WITH_TIMEOUT(
            fresh->title().endsWith(QStringLiteral("@local:") +
                                    QDir::toNativeSeparators(QDir::rootPath())),
            qPrintable(fresh->title()), 15s);

        // A tab that is not shown does not take the keyboard (here: it goes
        // to terminal mode, as for a long command); it gets it when shown.
        tab->setMode(Workspace::Mode::Terminal);
        QCOMPARE(QApplication::focusWidget(), fresh->leftPanel()->view());
        window.tabs()->setCurrentWidget(tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(tab->terminal()));
        tab->setMode(Workspace::Mode::Panels);

        // Ctrl+Shift+T: the same folders and active panel, in a new tab next
        // to this one. Its shell starts in the active panel's folder.
        tab->rightPanel()->model()->open(alpha);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(tab->rightPanel()->model()->path()), alpha, 15s);
        tab->rightPanel()->view()->setFocus();
        QTRY_VERIFY2(bar->tabText(0).endsWith(QLatin1String("@local:alpha")),
                     qPrintable(bar->tabText(0)));
        press(tab->rightPanel()->view(), Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(window.workspaceCount(), 3);
        QCOMPARE(window.tabs()->currentIndex(), 1);
        Workspace *copy = window.currentWorkspace();
        QCOMPARE(copy->activePanel(), copy->rightPanel());
        QTRY_COMPARE(QApplication::focusWidget(), copy->rightPanel()->view());
        QTRY_COMPARE_WITH_TIMEOUT(canonical(copy->leftPanel()->model()->path()), m_dir, 15s);
        QTRY_COMPARE_WITH_TIMEOUT(canonical(copy->rightPanel()->model()->path()), alpha, 15s);
#ifndef Q_OS_WIN
        QTRY_COMPARE_WITH_TIMEOUT(canonical(copy->terminalSession()->directory()), alpha, 15s);
#endif

        // New Window with Current Tabs (no key: Ctrl+Shift+N makes a folder):
        // this window's tabs again, in a new window.
        window.newWindowWithCurrentTabs();
        QList<MainWindow *> others = otherWindows(&window);
        QCOMPARE(others.size(), 1);
        QPointer<MainWindow> copied = others.first();
        QVERIFY(copied->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(copied->workspaceCount(), 3);
        QCOMPARE(copied->tabs()->currentIndex(), 1);
        QCOMPARE(copied->currentWorkspace()->activePanel(),
                 copied->currentWorkspace()->rightPanel());
        for (int i = 0; i < 3; ++i) {
            const Workspace::Locations want = window.workspace(i)->locations();
            const Workspace *got = copied->workspace(i);
            QTRY_COMPARE_WITH_TIMEOUT(canonical(got->leftPanel()->model()->path()),
                                      canonical(want.leftPath), 15s);
            QTRY_COMPARE_WITH_TIMEOUT(canonical(got->rightPanel()->model()->path()),
                                      canonical(want.rightPath), 15s);
        }

        // Ctrl+N (Cmd+N): a new window with the home folder.
        QVERIFY(QTest::qWaitForWindowActive(copied));
        press(copied->currentWorkspace()->rightPanel()->view(), Qt::Key_N, Qt::ControlModifier);
        others = otherWindows(&window);
        others.removeOne(copied);
        QCOMPARE(others.size(), 1);
        QPointer<MainWindow> other = others.first();
        QCOMPARE(other->workspaceCount(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(
            canonical(other->currentWorkspace()->leftPanel()->model()->path()), home, 15s);

        // close() from code asks nothing; the new windows delete themselves.
        other->close();
        copied->close();
        QTRY_VERIFY(!other && !copied);
    }

    void closingTabsAndWindowsAsksFirst()
    {
        MainWindow::setAsksBeforeClosing(true);
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        QTableView *view = window.newTab()->leftPanel()->view();
        QTRY_COMPARE(QApplication::focusWidget(), view);

        // Ctrl+W (Cmd+W on macOS) asks; Esc keeps the tab.
        answerClose(false);
        press(view, Qt::Key_W, Qt::ControlModifier);
        QVERIFY2(m_closeQuestion.startsWith(QLatin1String("Close the tab")),
                 qPrintable(m_closeQuestion));
        QCOMPARE(window.workspaceCount(), 2);
        // Shortcuts need the active window. The offscreen platform does not
        // activate it again after a dialog, as desktops do.
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));

        // Enter closes it. After "Don't ask again", tabs close at once.
        answerClose(true, true);
        press(view, Qt::Key_W, Qt::ControlModifier);
        QVERIFY(!m_closeQuestion.isEmpty());
        QCOMPARE(window.workspaceCount(), 1);
        QVERIFY(!MainWindow::asksBeforeClosing());
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QTRY_COMPARE(QApplication::focusWidget(), tab->leftPanel()->view());
        window.newTab();
        answerClose(false);
        window.closeTab(1);
        QCOMPARE(window.workspaceCount(), 1);
        QTest::qWait(300);
        QVERIFY(m_closeQuestion.isEmpty());

        // The File menu turns the question on again.
        QAction *ask = nullptr;
        for (QAction *action : window.findChildren<QAction *>()) {
            if (action->text() == QLatin1String("Ask Before Closing Tabs and Windows"))
                ask = action;
        }
        QVERIFY(ask);
        auto *file = qobject_cast<QMenu *>(ask->parent());
        QVERIFY(file);
        emit file->aboutToShow();
        QVERIFY(!ask->isChecked());
        ask->trigger();
        QVERIFY(MainWindow::asksBeforeClosing());

        // Ctrl+Shift+W asks about the window, and so does its close button
        // (a close event from the system).
        answerClose(false);
        press(tab->leftPanel()->view(), Qt::Key_W, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY2(m_closeQuestion.startsWith(QLatin1String("Close this window")),
                 qPrintable(m_closeQuestion));
        QVERIFY(window.isVisible());
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        answerClose(false);
        QCloseEvent fromTitleBar;
        QSpontaneKeyEvent::setSpontaneous(&fromTitleBar);
        QApplication::instance()->notify(&window, &fromTitleBar);
        QVERIFY(!m_closeQuestion.isEmpty());
        QVERIFY(!fromTitleBar.isAccepted());
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));

        // Closing the last tab closes the window, after one question.
        answerClose(true);
        press(tab->leftPanel()->view(), Qt::Key_W, Qt::ControlModifier);
        QVERIFY(m_closeQuestion.startsWith(QLatin1String("Close the tab")));
        QVERIFY(!window.isVisible());
        QSettings().remove(QStringLiteral("window/askBeforeClosing"));
    }

    void closingATabAsksTheEditorFirst()
    {
        MainWindow::setAsksBeforeClosing(false);
        // Else a close question would wait for an answer.
        QVERIFY(!MainWindow::asksBeforeClosing());
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *first = window.currentWorkspace();
        openWindow(window, core);
        Workspace *tab = window.newTabWithCurrentPanels();
        FilePanel *panel = tab->leftPanel();
        QTRY_COMPARE_WITH_TIMEOUT(canonical(panel->model()->path()), m_dir, 15s);
        QTRY_VERIFY_WITH_TIMEOUT(panel->model()->rowCount() == 7, 15s);
        QTRY_COMPARE(QApplication::focusWidget(), panel->view());
        press(panel->view(), Qt::Key_End);
        QCOMPARE(currentName(panel), QStringLiteral("notes.txt"));
        press(panel->view(), Qt::Key_F4);
        EditorView *editor = tab->editorView();
        QVERIFY(editor);
        QTRY_VERIFY_WITH_TIMEOUT(editor->isLoaded(), 15s);
        QTest::keyClicks(editor->editor(), QStringLiteral("unsaved"));

        // Unsaved changes: the editor asks first, and Cancel keeps the tab.
        window.closeTab(1);
        answer(editor, QStringLiteral("Cancel"));
        QTRY_VERIFY(!editor->findChild<QMessageBox *>());
        QCOMPARE(window.workspaceCount(), 2);
        QCOMPARE(tab->editorView(), editor);

        // Don't Save closes the tab; the window stays.
        window.closeTab(1);
        answer(editor, QStringLiteral("Don't Save"));
        QTRY_COMPARE(window.workspaceCount(), 1);
        QCOMPARE(window.currentWorkspace(), first);
        QVERIFY(window.isVisible());
        QVERIFY(readFile(m_dir + QStringLiteral("/notes.txt")).isEmpty());
        QSettings().remove(QStringLiteral("window/askBeforeClosing"));
    }

    void tabBarScrollsWithButtonsAtBothEnds()
    {
        // The core does not run: the tabs stay empty.
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        window.resize(600, 400);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTabBar *bar = window.tabs()->tabBar();
        auto *left = bar->findChild<QToolButton *>(QStringLiteral("ScrollLeftButton"));
        auto *right = bar->findChild<QToolButton *>(QStringLiteral("ScrollRightButton"));
        QVERIFY(left && right);
        window.newTab();
        QVERIFY(bar->isVisible());
        QVERIFY(!left->isVisible() && !right->isVisible());

        while (window.workspaceCount() < 20)
            window.newTab();
        QTRY_VERIFY(left->isVisible() && right->isVisible());
        // < at the left end, > at the right end, the tabs between them.
        QCOMPARE(left->x(), 0);
        QCOMPARE(right->geometry().right(), bar->width() - 1);
        QRect shown = bar->tabRect(bar->currentIndex());
        QVERIFY(shown.left() > left->geometry().right());
        QVERIFY(shown.right() < right->x());
        // The new tab is the last one: only < scrolls.
        QVERIFY(left->isEnabled());
        QVERIFY(!right->isEnabled());
        for (int i = 0; i < 40 && left->isEnabled(); ++i)
            left->click();
        QVERIFY(!left->isEnabled());
        QVERIFY(right->isEnabled());
        shown = bar->tabRect(0);
        QVERIFY(shown.left() > left->geometry().right());
    }

    void switchesTabsWithKeys()
    {
        // The core does not run: the tabs stay empty.
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        window.resize(800, 500);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        window.newTab();
        window.newTab();
        QCOMPARE(window.tabs()->currentIndex(), 2);
        const auto key = [](Qt::Key k, Qt::KeyboardModifiers modifiers) {
            press(QApplication::focusWidget(), k, modifiers);
        };

        // Cmd+Shift+] and [ (Ctrl+Shift on Windows and Linux) go round.
        key(Qt::Key_BracketRight, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(window.tabs()->currentIndex(), 0);
        key(Qt::Key_BracketLeft, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(window.tabs()->currentIndex(), 2);
        key(Qt::Key_BracketLeft, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(window.tabs()->currentIndex(), 1);
#ifndef Q_OS_MACOS
        key(Qt::Key_Tab, Qt::ControlModifier);
        QCOMPARE(window.tabs()->currentIndex(), 2);
        key(Qt::Key_Tab, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(window.tabs()->currentIndex(), 1);
#endif
        // Cmd+1…9 (Ctrl+1…9) show tab N; a missing tab does nothing.
        key(Qt::Key_1, Qt::ControlModifier);
        QCOMPARE(window.tabs()->currentIndex(), 0);
        key(Qt::Key_3, Qt::ControlModifier);
        QCOMPARE(window.tabs()->currentIndex(), 2);
        key(Qt::Key_9, Qt::ControlModifier);
        QCOMPARE(window.tabs()->currentIndex(), 2);
        QCOMPARE(QApplication::focusWidget(), window.currentWorkspace()->leftPanel()->view());
    }

    void movesTabsBetweenWindows()
    {
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        TerminalSession *session = tab->terminalSession();
        QAction *moveToNewWindow = nullptr;
        for (QAction *action : window.findChildren<QAction *>()) {
            if (action->text() == QLatin1String("&Move Tab to New Window"))
                moveToNewWindow = action;
        }
        QVERIFY(moveToNewWindow);
        QCOMPARE(qobject_cast<QMenu *>(moveToNewWindow->parent())->title(),
                 QStringLiteral("&Window"));
        QVERIFY(!moveToNewWindow->isEnabled());
        Workspace *home = window.newTab();
        QVERIFY(moveToNewWindow->isEnabled());

        // Move Tab to New Window: the same tab, with its folders and shell.
        window.tabs()->setCurrentWidget(tab);
        moveToNewWindow->trigger();
        QList<MainWindow *> others = otherWindows(&window);
        QCOMPARE(others.size(), 1);
        QPointer<MainWindow> other = others.first();
        QVERIFY(other->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(other->currentWorkspace(), tab);
        QCOMPARE(window.workspaceCount(), 1);
        QCOMPARE(window.currentWorkspace(), home);
        QVERIFY(!moveToNewWindow->isEnabled());
        QCOMPARE(tab->terminalSession(), session);
        QVERIFY(session->isRunning());
        QCOMPARE(canonical(tab->leftPanel()->model()->path()), m_dir);
        QCOMPARE(other->tabs()->tabText(0), tab->title());

        // Side by side on the offscreen screen (800x600).
        window.setGeometry(10, 40, 360, 300);
        other->setGeometry(420, 40, 360, 300);
        Workspace *third = other->newTab();
        QTabBar *bar = other->tabs()->tabBar();
        QVERIFY(bar->isVisible());
        const auto drag = [](QTabBar *from, int index, const QPoint &to, bool cancel = false) {
            QTest::mousePress(from, Qt::LeftButton, {}, from->tabRect(index).center());
            QTest::mouseMove(from, from->mapFromGlobal(to));
            if (cancel)
                press(from, Qt::Key_Escape);
            QTest::mouseRelease(from, Qt::LeftButton, {}, from->mapFromGlobal(to));
        };

        // Dragged out of the tab bar onto another window: it moves there.
        drag(bar, 0, window.mapToGlobal(window.rect().center()));
        QCOMPARE(window.workspaceCount(), 2);
        QCOMPARE(window.currentWorkspace(), tab);
        QCOMPARE(other->workspaceCount(), 1);
        QCOMPARE(other->currentWorkspace(), third);
        QCOMPARE(tab->terminalSession(), session);

        // Esc cancels the drag.
        bar = window.tabs()->tabBar();
        drag(bar, 1, QPoint(200, 500), true);
        QCOMPARE(window.workspaceCount(), 2);
        QVERIFY(otherWindows(&window).contains(other));
        QCOMPARE(otherWindows(&window).size(), 1);

        // During a drag shortcuts do nothing, and a window that takes the
        // focus (as a dialog does) cancels the drag.
        MainWindow::setAsksBeforeClosing(true);
        answerClose(false);
        QTest::mousePress(bar, Qt::LeftButton, {}, bar->tabRect(1).center());
        QTest::mouseMove(bar, bar->mapFromGlobal(QPoint(200, 500)));
        press(bar, Qt::Key_W, Qt::ControlModifier);
        QTest::qWait(300);
        QVERIFY2(m_closeQuestion.isEmpty(), qPrintable(m_closeQuestion));
        other->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(other));
        QTest::mouseRelease(bar, Qt::LeftButton, {}, bar->mapFromGlobal(QPoint(200, 500)));
        QCOMPARE(window.workspaceCount(), 2);
        QCOMPARE(otherWindows(&window).size(), 1);
        QSettings().remove(QStringLiteral("window/askBeforeClosing"));

        // Outside all windows: a new window there.
        drag(bar, 1, QPoint(200, 500));
        QCOMPARE(window.workspaceCount(), 1);
        others = otherWindows(&window);
        others.removeOne(other);
        QCOMPARE(others.size(), 1);
        QPointer<MainWindow> dropped = others.first();
        QCOMPARE(dropped->currentWorkspace(), tab);
        QVERIFY(dropped->frameGeometry().contains(QPoint(200, 500)));

        // The last tab of a window moves out: the window closes.
        dropped->moveTab(tab, other, 0);
        QCOMPARE(other->workspaceCount(), 2);
        QCOMPARE(other->workspace(0), tab);
        QTRY_VERIFY(!dropped);
        other->close();
        QTRY_VERIFY(!other);
    }

    void tabTitleShowsTheUser()
    {
#ifdef Q_OS_WIN
        QSKIP("The hooks support zsh and bash");
#endif
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        Workspace *tab = window.currentWorkspace();
        openWindow(window, core);
        if (tab->runsAsRoot())
            QSKIP("Must run as a normal user");
        QTabBar *bar = window.tabs()->tabBar();
        const QString hostAndFolder = QStringLiteral("@local:") + QFileInfo(m_dir).fileName();
        QVERIFY2(tab->title().endsWith(hostAndFolder), qPrintable(tab->title()));
        QVERIFY(!bar->tabTextColor(0).isValid());

        // A shell as root, as after sudo -s, reports its user through the
        // hooks (faked here: root mode needs a real root shell).
        QCOMPARE(tab->terminalSession()->runCommand(
                     QStringLiteral("printf '\\033]6973;user;0;root;999999\\007'; sleep 2")),
                 TerminalSession::RunResult::Started);
        QTRY_COMPARE_WITH_TIMEOUT(tab->title(), QStringLiteral("root") + hostAndFolder, 15s);
        QCOMPARE(bar->tabText(0), tab->title());
        QVERIFY(bar->tabTextColor(0).isValid());

        // Back at the first shell's prompt: the user DirHatch runs as.
        QTRY_VERIFY_WITH_TIMEOUT(!tab->runsAsRoot(), 15s);
        QVERIFY2(tab->title().endsWith(hostAndFolder), qPrintable(tab->title()));
        QVERIFY(!bar->tabTextColor(0).isValid());
    }

    void themeMenuChangesTheWindow()
    {
        ThemeManager *themes = ThemeManager::instance();
        const auto restore = qScopeGuard([themes] {
            themes->choose(true, Theme::builtIn(true).id);
            themes->setMode(ThemeManager::Mode::MatchSystem);
        });
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        QMenu *menu = nullptr;
        for (QMenu *candidate : window.findChildren<QMenu *>()) {
            if (candidate->title() == QLatin1String("&Theme"))
                menu = candidate;
        }
        QVERIFY(menu);
        // As a click in the menu, which fills the menu first.
        const auto choose = [&](const QString &text, const QString &submenu = {}) {
            emit menu->aboutToShow();
            const QMenu *where = menu;
            for (const QAction *action : menu->actions()) {
                if (!submenu.isEmpty() && action->text() == submenu)
                    where = action->menu();
            }
            for (QAction *action : where->actions()) {
                if (action->text() == text) {
                    action->trigger();
                    return true;
                }
            }
            return false;
        };
        const auto panelColor = [&] {
            return window.currentWorkspace()->leftPanel()->view()->palette().color(QPalette::Base);
        };

        QVERIFY(choose(QStringLiteral("&Light")));
        QCOMPARE(panelColor(), Theme::builtIn(false).color(ThemeColor::PanelBackground));
        QVERIFY(choose(QStringLiteral("&Dark")));
        QCOMPARE(panelColor(), Theme::builtIn(true).color(ThemeColor::PanelBackground));
        // A new tab has the theme too.
        QCOMPARE(window.newTab()->rightPanel()->view()->palette().color(QPalette::Base),
                 panelColor());
        QVERIFY(choose(QStringLiteral("System Colors"), QStringLiteral("Da&rk Theme")));
        QCOMPARE(themes->theme().id, QStringLiteral("system"));
        QCOMPARE(panelColor(), themes->color(ThemeColor::PanelBackground));
        QVERIFY(panelColor() != Theme::builtIn(true).color(ThemeColor::PanelBackground));
    }

    void importsThemesOfOtherPrograms()
    {
        ThemeManager *themes = ThemeManager::instance();
        const QString path = themes->themesFolder() + QStringLiteral("/window-import.json");
        QFile::remove(path);
        const auto restore = qScopeGuard([themes, path] {
            QFile::remove(path);
            themes->reload();
            themes->choose(true, Theme::builtIn(true).id);
            themes->setMode(ThemeManager::Mode::MatchSystem);
        });
        themes->setMode(ThemeManager::Mode::Dark);
        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);

        // Every program is in the menu.
        QStringList programs;
        for (const QMenu *menu : window.findChildren<QMenu *>()) {
            if (menu->title() != QLatin1String("&Import Theme"))
                continue;
            for (const QAction *action : menu->actions()) {
                if (!action->isSeparator())
                    programs.append(action->text());
            }
        }
        QCOMPARE(programs.size(), themeSources().size());
        QCOMPARE(programs.first(), QStringLiteral("iTerm2…"));

        const auto source = [](ThemeSource wanted) {
            for (const ThemeSourceInfo &info : themeSources()) {
                if (info.source == wanted)
                    return info;
            }
            return ThemeSourceInfo{};
        };
        QTemporaryDir dir;
        const QString kitty = dir.filePath(QStringLiteral("Window Import.conf"));
        writeFile(kitty, "background #102030\nforeground #ffffff\n");
        window.importTheme(source(ThemeSource::Kitty), kitty);
        QCOMPARE(themes->theme().name, QStringLiteral("Window Import"));
        QVERIFY(QFile::exists(path));
        QCOMPARE(themes->problems(), QStringList());
        QCOMPARE(window.currentWorkspace()->leftPanel()->view()->palette().color(QPalette::Base),
                 QColor(0x10, 0x20, 0x30));
        QCOMPARE(window.currentWorkspace()->statusBar()->currentMessage(),
                 QStringLiteral("Imported the theme Window Import."));

        // Not a theme: a message, and nothing changes.
        QString message;
        QTimer::singleShot(0, &window, [&] {
            auto *box = window.findChild<QMessageBox *>();
            QVERIFY(box);
            message = box->text();
            box->accept();
        });
        window.importTheme(source(ThemeSource::FarManager), kitty);
        QVERIFY2(message.contains(QLatin1String("no colors")), qPrintable(message));
        QCOMPARE(themes->theme().name, QStringLiteral("Window Import"));
    }

    void duplicatedThemeChangesWhenSaved()
    {
        ThemeManager *themes = ThemeManager::instance();
        const QString path = themes->themesFolder() + QStringLiteral("/window-test.json");
        QFile::remove(path);
        const auto restore = qScopeGuard([themes, path] {
            QFile::remove(path);
            themes->reload();
            themes->choose(true, Theme::builtIn(true).id);
            themes->setMode(ThemeManager::Mode::MatchSystem);
        });
        themes->setMode(ThemeManager::Mode::Dark);

        CoreClient core(QStringLiteral(DIRHATCH_CORE_PROGRAM));
        MainWindow window(&core);
        FilePanel *panel = window.currentWorkspace()->leftPanel();
        openWindow(window, core);
        const auto action = [&](const QString &text) -> QAction * {
            for (QMenu *menu : window.findChildren<QMenu *>()) {
                if (menu->title() != QLatin1String("&Theme"))
                    continue;
                emit menu->aboutToShow();
                for (QAction *candidate : menu->actions()) {
                    if (candidate->text() == text)
                        return candidate;
                }
                // Filling the menu deleted its old submenus, which are in
                // this loop's list.
                break;
            }
            return nullptr;
        };
        QVERIFY(!action(QStringLiteral("Theme &Problems…")));
        QAction *duplicate = action(QStringLiteral("D&uplicate Current Theme…"));
        QVERIFY(duplicate);
        QTimer::singleShot(0, &window, [&window] {
            auto *dialog = window.findChild<QInputDialog *>();
            QVERIFY(dialog);
            dialog->setTextValue(QStringLiteral("Window Test"));
            dialog->accept();
        });
        duplicate->trigger();

        // The panel shows the new file, ready for F4.
        QCOMPARE(themes->theme().name, QStringLiteral("Window Test"));
        QTRY_COMPARE_WITH_TIMEOUT(currentName(panel), QStringLiteral("window-test.json"), 15s);
        QCOMPARE(canonical(panel->model()->path()), canonical(themes->themesFolder()));

        QByteArray json = readFile(path);
        QVERIFY(json.contains("\"panel.background\": \"#0E1A2A\""));
        writeFile(path, json.replace("\"panel.background\": \"#0E1A2A\"",
                                     "\"panel.background\": \"#102030\""));
        QTRY_COMPARE(panel->view()->palette().color(QPalette::Base), QColor(0x10, 0x20, 0x30));

        // A mistake: a message, and the colors stay.
        writeFile(path, "{\n  oops\n}");
        QTRY_VERIFY(window.currentWorkspace()->statusBar()->currentMessage().startsWith(
            QLatin1String("window-test.json: Line 2")));
        QCOMPARE(panel->view()->palette().color(QPalette::Base), QColor(0x10, 0x20, 0x30));
        QVERIFY(action(QStringLiteral("Theme &Problems…")));
        writeFile(path, json);
        QTRY_COMPARE(window.currentWorkspace()->statusBar()->currentMessage(), QString());
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
