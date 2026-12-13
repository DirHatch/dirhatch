// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QDialog>

class QLabel;
class QProgressBar;
class QPushButton;

namespace dirhatch::ipc {
class CopyQuestion;
}

namespace dirhatch {

class CopyJob;

// Asks where to copy (or move) names, with dest as the suggestion. Returns
// false if the user cancelled.
bool askCopyDestination(QWidget *parent, bool move, const QStringList &names, QString *dest);

// Asks what to do about an existing destination or a failed entry, and
// answers the job. Shown later from the event loop, never inside the
// caller.
void askCopyQuestion(QWidget *parent, CopyJob *job, const ipc::CopyQuestion &question);

// A free name next to name: "name (2).ext".
QString suggestedCopyName(const QString &name);

// Progress of one copy: current file, totals, speed, time left, with Pause,
// Background (hides it; the window's status bar keeps a button for it),
// and Cancel.
class CopyProgressDialog : public QDialog
{
    Q_OBJECT

public:
    CopyProgressDialog(CopyJob *job, QWidget *parent = nullptr);

    // A one-line summary for the status bar, like "Copying 42%".
    static QString summary(const CopyJob *job);

private:
    void update();

    CopyJob *m_job;
    QLabel *m_title;
    QLabel *m_current;
    QProgressBar *m_bar;
    QLabel *m_counts;
    QLabel *m_speed;
    QPushButton *m_pause;
};

} // namespace dirhatch
