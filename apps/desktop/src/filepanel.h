// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QWidget>

class QLabel;
class QTableView;

namespace dirhatch {

class CoreClient;
class DirectoryModel;

// One file panel: the current path, the folder's entries, and a status line.
//
// Keys: Enter opens the current folder, Backspace goes to the parent folder,
// Tab moves to the other panel, Ctrl+R (Cmd+R on macOS) reloads.
class FilePanel : public QWidget
{
    Q_OBJECT

public:
    explicit FilePanel(CoreClient *core, QWidget *parent = nullptr);

    DirectoryModel *model() const { return m_model; }
    QTableView *view() const { return m_view; }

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
    QLabel *m_pathLabel;
    QTableView *m_view;
    QLabel *m_statusLabel;
};

} // namespace dirhatch
