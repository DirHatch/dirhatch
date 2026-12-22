// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QPointer>
#include <QWidget>

class QLabel;
class QMouseEvent;
class QLineEdit;
class QMessageBox;
class QTableView;

namespace dirhatch {

class ConnectionManager;
class CoreClient;
class DirectoryModel;

// One file panel: the current path, the folder's entries, and a status line.
//
// Keys: Enter opens the current folder, Backspace goes to the parent folder
// (in terminal mode; see Workspace), Home and End go to the first and last
// entry, Tab moves to the other panel, Ctrl+R (Cmd+R on macOS) reloads,
// Ctrl+S (Control+S on macOS) starts a quick search, F3 views and F4
// edits the file under the cursor, Shift+F4 asks for a name and edits that
// file (a new one if it does not exist), F5 copies and F6
// moves to the other panel, Shift+F5 copies and Shift+F6 renames the entry
// under the cursor in the same folder, F7 creates a folder, F8 deletes
// (local files go to the Trash; Shift+F8 deletes them for good).
//
// Marking several entries: Insert or Space marks the entry under the
// cursor (or unmarks it) and moves down; Shift+Down and Shift+Up do the
// same, moving down or up. With the mouse: Ctrl+click (Cmd+click on macOS)
// marks one entry, Shift+click the entries from the cursor to the click.
//
// Quick search: a field at the bottom of the panel. The cursor jumps to the
// first name that starts with what is typed (ignoring case); Down and Up go
// to the next and previous match. Enter or Esc closes the field and leaves
// the cursor where it is.
//
// The path bar can be edited (click it, or editPath()): type a local path,
// user@host:/path, or ssh://user@host:port/path and press Enter.
class FilePanel : public QWidget
{
    Q_OBJECT

public:
    FilePanel(CoreClient *core, ConnectionManager *connections, QWidget *parent = nullptr);

    DirectoryModel *model() const { return m_model; }
    QTableView *view() const { return m_view; }

    // Moves the keyboard focus to the path bar.
    void editPath();
    // Opens a location typed by the user. Returns false if it is not valid.
    bool openLocation(const QString &text);
    // Goes back from a server to the last local folder.
    void goToLocalDisk();
    // The name of the entry under the cursor, or "" (also for "..").
    QString currentName() const;
    // What an operation applies to: the marked entries, or else the entry
    // under the cursor (none for "..").
    QStringList selectedNames() const;

    // Reads the folder again, keeping the cursor on the same entry.
    void refresh();

    void startQuickSearch();
    QLineEdit *searchField() const { return m_searchEdit; }

    // Splits what the user typed into a server (empty for the local disk)
    // and a path on it (empty means the home folder).
    static bool parseLocation(const QString &text, QString *destination, QString *path);

signals:
    void switchPanelRequested();
    // F3 (edit false) or F4 (edit true).
    void viewRequested(bool edit);
    // Shift+F4.
    void newFileRequested();
    // F5 (move false) or F6 (move true).
    void copyRequested(bool move);
    // Shift+F5 (move false) or Shift+F6 (move true): in the same folder.
    void copyInPlaceRequested(bool move);
    void makeDirRequested();
    // F8, or Shift+F8 (permanent).
    void deleteRequested(bool permanent);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void activateCurrent();
    void setActive(bool active);
    void updatePath();
    void updateStatus();
    void showError();
    void ensureCurrentRow();
    void endQuickSearch();
    // Toggles the mark of the current entry and moves the cursor by step.
    void toggleMarkAndMove(int step);
    bool handleMouse(QMouseEvent *event);
    // Moves the cursor to the next entry from row start on (in direction
    // step, wrapping around) whose name starts with the search text.
    bool findMatch(int start, int step);

    DirectoryModel *m_model;
    QLineEdit *m_pathEdit;
    // "root" while a root shell lends its rights to this panel's location.
    QLabel *m_userBadge;
    QTableView *m_view;
    QLineEdit *m_searchEdit;
    QLabel *m_statusLabel;
    QPointer<QMessageBox> m_errorBox;
};

} // namespace dirhatch
