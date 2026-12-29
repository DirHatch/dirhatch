// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QWidget>

#include "copyjob.h"

#include <memory>
#include <optional>

class QKeyEvent;
class QSplitter;
class QStatusBar;
class QThread;
class QStackedWidget;
class QTimer;
class QToolButton;

class QLabel;
class QPushButton;

namespace dirhatch {

class CommandLine;
class CoreClient;
class ConnectionManager;
class DialogPromptHandler;
class EditorView;
class FilePanel;
class TerminalSession;
class TerminalWidget;

// One tab of a window (see MainWindow): two file panels, their terminals,
// the command line, and a status bar. Workspaces are independent: each has
// its own SSH connections, shells, copies, and root mode. The window's menus
// run the commands below on the current tab; their keys are in MainWindow.
//
// A workspace has two modes; toggleMode() (Ctrl+O, Control+O on macOS)
// switches between them.
//
// Panels mode: the terminal is hidden and a command line sits under the
// panels. Arrows, Tab, and Enter on an empty line work in the panels (Home
// and End too, while the line is empty); Backspace only edits the line;
// typed text goes to the command line, and Enter runs it in the hidden shell of
// the active panel's location. If the command still runs after a second
// (an editor, a password prompt), the terminal opens until it is done.
// While the line has text, the keys that edit it (letters, + and -, Delete,
// Ctrl+A, Ctrl+U, ...) go to the line, not to the menus' commands. On an
// empty line, +, -, and * mark files by a mask, unmark them, and invert the
// marks, as in Midnight Commander.
//
// Terminal mode: the terminal is shown under the panels or, with the button
// in its corner or setTerminalFull(), in the whole window.
// toggleTerminalFocus() (Ctrl+`) moves between the panels and the terminal.
//
// The viewer and editor (ADR-0015) cover the panels until closed. Each copy
// has a progress window; its Background button hides it, and a button in
// the status bar shows it again.
//
// A plain `ssh host` in the local shell opens the server in the active
// panel, and the terminal shows DirHatch's shell there. `exit` in a
// server's shell takes the active panel back to the local disk.
class Workspace : public QWidget
{
    Q_OBJECT

public:
    enum class Mode { Panels, Terminal };

    // The folders of both panels and which one is active.
    struct Locations
    {
        // Empty for the local disk.
        QString leftDestination;
        // Empty for the home folder.
        QString leftPath;
        QString rightDestination;
        QString rightPath;
        bool rightActive = false;
    };

    // Once the core is ready, the panels open the folders in start ({}: the
    // home folder in both).
    Workspace(CoreClient *core, const Locations &start, QWidget *parent = nullptr);
    ~Workspace() override;

    // Where the panels are now, to open the same folders in a new tab.
    Locations locations() const;
    // A short name for the tab, like a shell prompt: user@host:folder for
    // the active panel. The host is "local" for this computer. The user is
    // the terminal's after sudo -s or su there, else the one DirHatch logs
    // in as.
    QString title() const;
    // The user in title() is root.
    bool runsAsRoot() const;
    // Both panels' locations, as their path bars show them.
    QString description() const;

    FilePanel *leftPanel() const { return m_left; }
    FilePanel *rightPanel() const { return m_right; }
    FilePanel *activePanel() const { return m_lastPanel; }
    QStatusBar *statusBar() const { return m_statusBar; }
    // The terminal shown now: the one for the active panel's location.
    TerminalWidget *terminal() const;
    TerminalSession *terminalSession() const { return m_terminalSession; }
    ConnectionManager *connections() const { return m_connections; }
    CommandLine *commandLine() const { return m_commandLine; }

    Mode mode() const { return m_mode; }
    void setMode(Mode mode);
    void toggleMode();
    // Moves the keyboard between the terminal and the active panel; in
    // panels mode, shows the terminal first.
    void toggleTerminalFocus();
    // Terminal mode: true if the terminal fills the window.
    bool isTerminalFull() const { return m_terminalFull || m_autoShown; }
    void setTerminalFull(bool full);
    QWidget *terminalArea() const { return m_terminalArea; }

    // Copies (or moves) the active panel's selection to dest, as typed in
    // the copy dialog: a folder, user@host:/path, or a new name. Returns
    // nullptr if dest is not valid.
    // With direct, both sides must be servers: see CopyJob::Spec::direct.
    CopyJob *copy(bool move, const QString &dest, bool direct = false);
    const QList<CopyJob *> &copyJobs() const { return m_jobs; }
    // Creates a folder in the active panel: a name, a/b/c, or a full path.
    void makeDir(const QString &name);
    // Copies (or renames) the entry under the cursor of the active panel to
    // newName in the same folder. Returns nullptr if newName is not a plain
    // new name (empty, a path, "." or "..", or the same name).
    CopyJob *copyInPlace(bool move, const QString &newName);
    // Opens panel's folder in the other panel, or with underCursor the
    // folder under panel's cursor (a file: panel's folder).
    void openInOtherPanel(FilePanel *panel, bool underCursor);
    // Opens the file under the active panel's cursor in the viewer (or the
    // editor). Does nothing for a folder or "..".
    void openEditor(bool edit);
    // Opens name in the active panel's folder in the editor. A missing file
    // opens empty and is created when saved. Returns false if name is not a
    // plain name (empty, a path, "." or "..").
    bool editNewFile(const QString &name);
    // The open viewer or editor, or nullptr.
    EditorView *editorView() const { return m_editorView; }
    // Answers copy questions instead of the dialogs (for tests).
    void setCopyQuestionHandler(CopyJob::QuestionHandler handler)
    {
        m_copyQuestions = std::move(handler);
    }

    // Asks for a server and opens it in the active panel.
    void showConnectDialog();

    // Commands on the active panel's selection: the marked entries, or else
    // the entry under the cursor. They ask first where needed.
    // F5 (move false) or F6 (move true): to the other panel.
    void startCopy(bool move);
    // Shift+F5 (move false) or Shift+F6 (move true): a new name in the same
    // folder.
    void startCopyInPlace(bool move);
    void startMakeDir();
    // Shift+F4: asks for a name and edits that file.
    void startNewFile();
    // Shows the size, owner, and permissions of the entries (on "..", of
    // the panel's folder), and changes them.
    void startProperties();
    // Counts what is in the marked folders, or in all if none is marked.
    void countFolderSizes();
    // Counts what is in the folder under the cursor, marked or not.
    void countCurrentFolder();
    // F8: local entries go to the Trash; permanent (Shift+F8) deletes them
    // for good. Servers have no trash.
    void startDelete(bool permanent);
    // Puts the entries on the clipboard. cut: pasting moves them.
    void copyFilesToClipboard(bool cut);
    // Pastes files from the clipboard into the active panel's folder (move:
    // moves them, as after cut). Without files on the clipboard, or while
    // the command line has text, the text goes to the command line (panels
    // mode only).
    void paste(bool move);
    // Copies the full paths as text: user@host:/path for servers.
    void copyFullPath();
    // Types the name under the cursor (or with fullPath its full path),
    // quoted for the shell, into the command line, or in terminal mode into
    // the terminal.
    void insertCurrentName(bool fullPath);
    // Opens the entry under the cursor with the system's app. A file on a
    // server is copied to a temporary folder first.
    void openWithSystemApp();
    // Shows the entry under the cursor in Finder, Explorer, or the desktop's
    // file manager. Local entries only.
    void revealInFileManager();

    // Marking in the active panel. Mark by mask asks for the mask, and
    // whether folders are marked too (marksFolders()); invert follows that
    // choice.
    void startMarkByMask(bool mark);
    void invertMarks();
    // A setting for all panels, off by default: only files are marked, as in
    // Midnight Commander.
    static bool marksFolders();
    static void setMarksFolders(bool folders);
    void markAll(bool mark);
    // Marks the files that are missing in the other panel or newer there
    // than in it, in both panels (folders only by name).
    void compareFolders();
    // Each panel opens the other one's folder; the keyboard goes with the
    // active panel's folder.
    void swapPanels();
    void setShowHidden(bool show);
    // A setting for all panels, on by default.
    static bool showsHiddenFiles();
    static void setShowsHiddenFiles(bool show);
    // The viewer shows the next (step 1) or previous (-1) file of the
    // active panel's folder.
    void viewSiblingFile(int step);
    // Gives the keyboard focus to the widget that had it last here, or else
    // to the editor, the terminal, or the active panel.
    void restoreFocus();

    // Returns true if the workspace can be deleted now. If the editor has
    // unsaved changes, it asks the user first and this returns false; then
    // readyToClose() or closeCancelled() follows.
    bool prepareClose();

signals:
    // Moving entries to the Trash (F8 on the local disk) has finished.
    void trashFinished();
    // title() or description() changed.
    void titleChanged();
    // The viewer or editor opened, closed, or the viewer started editing.
    void editorChanged();
    // The mode changed, or the terminal filled the window or stopped.
    void modeChanged();
    // After prepareClose(): the editor has closed.
    void readyToClose();
    // After prepareClose(): the user kept the editor open.
    void closeCancelled();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    // Whether the active panel has its folder; if not, says so.
    bool canCountFolders();
    void applyLayout();
    bool handleCommandLineKey(QKeyEvent *event);
    void runCommandLine();
    void updatePrompt();
    void openServer(const QString &destination);
    // Splits a location typed in a dialog like FilePanel::parseLocation, but
    // a panel's location as shown (user@host:port) gives that panel's
    // destination, so its connection is shared.
    bool parseTypedLocation(const QString &text, QString *destination, QString *path) const;
    // Opens name in the active panel's folder in the editor (or the viewer).
    void openFile(const QString &name, bool edit, bool create);
    // The full path of name in panel's folder ("" for the folder itself), as
    // the shell there sees it; with location, user@host:/path for servers.
    QString fullPath(const FilePanel *panel, const QString &name, bool location) const;
    void moveToTrash(FilePanel *panel, const QStringList &names);
    CopyJob *startJob(const CopyJob::Spec &spec);
    void onCopyFinished(CopyJob *job);
    void onShellExited(TerminalSession *session);
    void updateCoreStatus();
    void followTerminal(TerminalSession *session, const QString &path);
    TerminalSession *sessionFor(const QString &destination);
    void showTerminalFor(FilePanel *panel);
    void onPanelFolderOpened(FilePanel *panel);
    void onCoreReady();
    void updateSyncStatus();
    void showAvailableUpdate();
    void applyTheme();
    // Makes panel the active one.
    void setLastPanel(FilePanel *panel);
    void closeEditor();
    // The user for title(); root tells whether it is root.
    QString user(bool *root = nullptr) const;
    // Gives widget the keyboard focus now, or when this tab is shown.
    void giveFocus(QWidget *widget, Qt::FocusReason reason = Qt::OtherFocusReason);

    CoreClient *m_core;
    ConnectionManager *m_connections;
    // Page 0: panels, terminal, and command line. Page 1: the editor.
    QStackedWidget *m_pages;
    QStatusBar *m_statusBar;
    // Tells about a newer version of DirHatch; hidden without one.
    QPushButton *m_updateButton;
    EditorView *m_editorView = nullptr;
    // The workspace closes once the editor has closed.
    bool m_closeAfterEditor = false;
    // Where the panels open when the core is ready the first time.
    std::optional<Locations> m_start;
    // Gets the focus when this tab is shown (see giveFocus()).
    QPointer<QWidget> m_focusLater;
    std::unique_ptr<DialogPromptHandler> m_promptHandler;
    FilePanel *m_left;
    FilePanel *m_right;
    // One terminal per location (key: destination, empty for the local
    // disk). Each keeps its shell running while another is shown.
    QStackedWidget *m_terminals;
    QWidget *m_terminalArea;
    QToolButton *m_fullButton;
    QSplitter *m_panelsArea;
    CommandLine *m_commandLine;
    Mode m_mode = Mode::Panels;
    bool m_terminalFull = true;
    // Terminal mode because a command from the command line runs long; it
    // goes back to panels mode when the command is done.
    bool m_autoShown = false;
    QTimer *m_runTimer;
    QList<CopyJob *> m_jobs;
    QList<QThread *> m_trashThreads;
    CopyJob::QuestionHandler m_copyQuestions;
    // The panel opening a server for `ssh` in the terminal.
    FilePanel *m_serverPanel = nullptr;
    QHash<QString, TerminalSession *> m_sessions;
    QSet<TerminalSession *> m_startedSessions;
    TerminalSession *m_terminalSession = nullptr; // the one shown
    FilePanel *m_lastPanel;
    QLabel *m_coreStatus;
    QPushButton *m_restartCore;
    QLabel *m_syncStatus;
    // The user of the shown terminal's shell, after sudo -s or su.
    QLabel *m_shellUser = nullptr;
    QPushButton *m_enableSync;
    QTimer *m_syncWaitTimer;
    // Folder a panel is opening because the terminal changed to it.
    QString m_followingTerminalTo;
};

} // namespace dirhatch
