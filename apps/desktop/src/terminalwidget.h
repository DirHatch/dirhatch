// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "terminalscreen.h"

#include <QAbstractScrollArea>
#include <QClipboard>
#include <QFont>

namespace dirhatch {

// Draws a TerminalScreen and turns keyboard and mouse input into bytes for
// the shell.
//
// - Select text with the mouse (double-click selects a word). Copy with
//   Cmd+C on macOS, Ctrl+Shift+C elsewhere; paste with Cmd+V or
//   Ctrl+Shift+V / Shift+Insert. On Linux, selected text can be pasted with
//   the middle mouse button.
// - Pasting several lines asks first, unless the program uses bracketed
//   paste (then pasted text does not run by itself).
// - Shift+PageUp / Shift+PageDown and the mouse wheel scroll back.
// - Ctrl+` (the physical Control key on macOS too) asks to move focus to the
//   file panels.
class TerminalWidget : public QAbstractScrollArea
{
    Q_OBJECT

public:
    explicit TerminalWidget(QWidget *parent = nullptr);

    TerminalScreen *screen() const { return m_screen; }

    bool hasSelection() const;
    QString selectedText() const;
    void copy();
    void paste(QClipboard::Mode mode = QClipboard::Clipboard);

    // Shows a line of text from the app (not from the shell), for example
    // that the shell has exited.
    void showNotice(const QString &text);

    QSize sizeHint() const override;

signals:
    void sizeChanged(int rows, int cols);
    void focusToggleRequested();

protected:
    bool event(QEvent *event) override;
    bool focusNextPrevChild(bool next) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private:
    struct Position
    {
        qint64 line = 0;
        int col = 0;
        auto operator<=>(const Position &) const = default;
    };

    void onScreenChanged();
    void updateScrollBar();
    void updateGridSize();
    void scrollToBottom();
    qint64 topLine() const;
    int visibleRows() const;
    Position positionAt(const QPoint &point) const;
    bool isSelected(qint64 line, int col) const;
    void setSelection(Position anchor, Position end);
    void clearSelection();
    bool isToggleShortcut(const QKeyEvent *event) const;
    bool isCopyShortcut(const QKeyEvent *event) const;
    bool isPasteShortcut(const QKeyEvent *event) const;
    TerminalScreen::Modifiers terminalModifiers(const QKeyEvent *event) const;

    TerminalScreen *m_screen;
    QFont m_fonts[4]; // regular, bold, italic, bold italic
    qreal m_cellWidth = 8;
    int m_cellHeight = 16;
    int m_ascent = 12;

    bool m_follow = true; // keep the newest output in view
    qint64 m_viewTop = 0; // first visible line when not following

    bool m_selecting = false;
    bool m_hasSelection = false;
    Position m_anchor;
    Position m_selectionEnd;
};

} // namespace dirhatch
