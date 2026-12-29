// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "directorymodel.h"

#include <QList>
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
class FileRowDelegate;
class PathEdit;

// One file panel: the current path, the folder's entries, and a status line.
//
// Keys here: Enter opens the current folder, Backspace goes to the parent
// folder (in terminal mode; see Workspace), Home and End go to the first and
// last entry, Tab moves to the other panel, and Esc stops counting folder
// sizes. The window's menus have the other commands and their keys (see
// MainWindow).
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
//
// Each panel keeps a history of the folders it showed, for goBack() and
// goForward(). Clicking a column header sorts by it (see sortBy()).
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

    // Whether this is the panel that commands and the terminal use. Its path
    // bar stands out, also while the keyboard is in the terminal.
    void setCurrent(bool current);

    void startQuickSearch();

    // The folder before (or after) this one in the panel's history.
    void goBack();
    void goForward();
    bool canGoBack() const { return m_historyIndex > 0; }
    bool canGoForward() const { return m_historyIndex + 1 < m_history.size(); }
    void goToParent();

    // Sorts by key; the same key again reverses the order.
    void sortBy(DirectoryModel::SortKey key);
    // Shows or hides names that start with "." and reads the folder again.
    void setShowHidden(bool show);
    QLineEdit *searchField() const { return m_searchEdit; }

    // Splits what the user typed into a server (empty for the local disk)
    // and a path on it (empty means the home folder).
    static bool parseLocation(const QString &text, QString *destination, QString *path);

signals:
    void switchPanelRequested();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void activateCurrent();
    // Whether the keyboard is in the list or the search field.
    void setFocused(bool focused);
    void applyTheme();
    void updatePathColors();
    void updateSearchColors();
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
    void recordHistory();
    void updateSortIndicator();

    // A folder in the history, and the entry that was under the cursor.
    struct Place
    {
        QString destination;
        QString path;
        QString current;
    };

    DirectoryModel *m_model;
    PathEdit *m_pathEdit;
    // "root" while a root shell lends its rights to this panel's location.
    QLabel *m_userBadge;
    QTableView *m_view;
    FileRowDelegate *m_delegate;
    QLineEdit *m_searchEdit;
    QLabel *m_statusLabel;
    QPointer<QMessageBox> m_errorBox;
    QList<Place> m_history;
    qsizetype m_historyIndex = -1;
    // The history entry being opened by goBack() or goForward().
    qsizetype m_historyTarget = -1;
    bool m_current = false;
    // Whether the search field's text matches a name.
    bool m_searchFound = true;
};

} // namespace dirhatch
