// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QWidget>

class QKeyEvent;

namespace dirhatch {

// The one-line command line under the panels (panels mode). It never takes
// the keyboard focus: the panel keeps it, and Workspace passes the keys
// meant for the line to handleKey(). It draws its own cursor, so the cursor
// shows although the panel has the focus.
class CommandLine : public QWidget
{
    Q_OBJECT

public:
    explicit CommandLine(QWidget *parent = nullptr);

    QString text() const { return m_text; }
    int cursorPosition() const { return m_cursor; }
    void setPrompt(const QString &prompt);
    QString prompt() const { return m_prompt; }
    void insert(const QString &text);
    void clear();

    // Edits the line for an editing key. Returns false for keys it does
    // not use, or editing keys while the line is empty (the panel uses
    // Backspace, Home, and End then).
    bool handleKey(const QKeyEvent *event);
    // True if the line uses this key while it has text: handleKey() edits
    // the line, or Enter runs it. Then the key wins over the window's
    // shortcuts (for example Ctrl+A and Ctrl+U, Delete, Shift+Enter, or +
    // and -, which also work on files).
    bool takesKey(const QKeyEvent *event) const;

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_prompt;
    QString m_text;
    int m_cursor = 0;
};

} // namespace dirhatch
