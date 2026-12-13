// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QWidget>

class QLabel;
class QLineEdit;
class QTableView;

namespace dirhatch {

class ConnectionManager;
class CoreClient;
class DirectoryModel;

// One file panel: the current path, the folder's entries, and a status line.
//
// Keys: Enter opens the current folder, Backspace goes to the parent folder
// (in terminal mode; see MainWindow), Home and End go to the first and last
// entry, Tab moves to the other panel, Ctrl+R (Cmd+R on macOS) reloads,
// Ctrl+S (Control+S on macOS) starts a quick search.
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

    void startQuickSearch();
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
    void setActive(bool active);
    void updatePath();
    void updateStatus();
    void ensureCurrentRow();
    void endQuickSearch();
    // Moves the cursor to the next entry from row start on (in direction
    // step, wrapping around) whose name starts with the search text.
    bool findMatch(int start, int step);

    DirectoryModel *m_model;
    QLineEdit *m_pathEdit;
    QTableView *m_view;
    QLineEdit *m_searchEdit;
    QLabel *m_statusLabel;
};

} // namespace dirhatch
