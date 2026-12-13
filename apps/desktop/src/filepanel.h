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
// Keys: Enter opens the current folder, Backspace goes to the parent folder,
// Tab moves to the other panel, Ctrl+R (Cmd+R on macOS) reloads.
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

    DirectoryModel *m_model;
    QLineEdit *m_pathEdit;
    QTableView *m_view;
    QLabel *m_statusLabel;
};

} // namespace dirhatch
