// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QByteArray>
#include <QObject>
#include <QRgb>
#include <QString>

#include <array>
#include <memory>

namespace dirhatch {

// One character cell of the terminal, ready to draw.
struct TerminalCell
{
    QString text;  // empty for a blank cell
    int width = 1; // 2 for a wide character, 0 for the right half of one
    QRgb fg = 0;
    QRgb bg = 0;
    bool defaultFg = true; // use the theme's colors instead of fg / bg
    bool defaultBg = true;
    bool ansiFg = false; // fg is one of the 16 ANSI colors
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    bool reverse = false;
    bool conceal = false;
};

// The terminal's state: screen, scrollback, and cursor. It turns the shell's
// output into cells (using libvterm) and turns keys and pasted text into
// bytes for the shell.
//
// Lines have absolute numbers that do not change when output scrolls:
// screen row r is line screenTopLine() + r, and the oldest scrollback line
// still kept is firstLine().
class TerminalScreen : public QObject
{
    Q_OBJECT

public:
    enum Modifier { NoModifier = 0, Shift = 1, Alt = 2, Control = 4 };
    Q_DECLARE_FLAGS(Modifiers, Modifier)

    static constexpr int MaxScrollback = 10000;

    TerminalScreen(int rows, int cols, QObject *parent = nullptr);
    ~TerminalScreen() override;

    // Feeds output from the shell.
    void write(const QByteArray &data);
    void resize(int rows, int cols);
    // The 16 ANSI colors. Text already on the screen changes too.
    void setAnsiColors(const std::array<QRgb, 16> &colors);

    int rows() const;
    int cols() const;
    qint64 firstLine() const;
    qint64 screenTopLine() const;
    // Lines in scrollback, not counting the screen.
    int scrollbackLines() const;
    bool altScreen() const;

    TerminalCell cell(qint64 line, int col) const;
    // Text between two positions (start inclusive, end exclusive), with
    // trailing spaces removed from each line.
    QString text(qint64 startLine, int startCol, qint64 endLine, int endCol) const;

    int cursorRow() const;
    int cursorCol() const;
    // Absolute line of the cursor.
    qint64 cursorLine() const { return screenTopLine() + cursorRow(); }
    bool cursorVisible() const;
    QString title() const;

    // Sends a key press. key is a Qt::Key; text is the text the key produced.
    // Returns false if the key means nothing to the terminal.
    bool sendKey(int key, Modifiers modifiers, const QString &text);
    // Sends pasted text, wrapped in bracketed-paste markers if the shell
    // asked for them.
    void paste(const QString &text);
    // True if the running program asked for bracketed paste: then pasted
    // text with line breaks is not run by itself.
    bool bracketedPaste() const;

    // Removes the lines from (inclusive) to (exclusive) from the screen; the
    // lines below move up, and the cursor moves up with them. Lines already
    // in scrollback are not touched. Called while output is being processed,
    // it takes effect when the current write() ends.
    void eraseLines(qint64 from, qint64 to);
    // Drops the scrollback and the screen lines above the cursor's line, as
    // Cmd+K in Terminal.app does. Does nothing on the alternate screen.
    void clear();

signals:
    // Bytes to send to the shell.
    void output(const QByteArray &data);
    // The user typed or pasted something (not an automatic reply to a query
    // from the running program).
    void userInput();
    // The screen, scrollback, or cursor changed.
    void changed();
    void titleChanged(const QString &title);
    void bell();
    // The shell reported its current folder (OSC 7). host may be empty.
    void directoryReported(const QString &host, const QString &path);
    // The shell started drawing its prompt (OSC 133 A). options holds what
    // follows "A;", for example "dirhatch=zle;token=...". Anything printed
    // in the terminal can send these marks: the DirHatch hooks add the
    // terminal's token.
    void promptStarted(const QString &options);
    // The shell finished drawing its prompt and waits for input (OSC 133 B).
    // options holds what follows "B;".
    void promptReady(const QString &options);
    // The DirHatch hooks ask to open a server instead of running a plain
    // `ssh destination` (OSC 6973 "ssh;" token, percent-encoded destination).
    // Anything printed in the terminal can send this: only the shell knows
    // the right token.
    void serverRequested(const QString &destination, const QString &token);
    // Who runs the shell, before each prompt (OSC 6973 "user;" uid, name
    // percent-encoded, and pid). A new pid is a shell started inside the
    // terminal, for example by sudo -s.
    void userReported(uint uid, const QString &name, qint64 pid);
    // A root shell lends its rights to the file panels (OSC 6973 "lend;"
    // folder of the pipes and token; see ADR-0014). Anything printed in the
    // terminal can send this: the core checks the pipes before it trusts
    // them.
    void lendOffered(const QString &dir, const QString &token);
    // A root shell could not lend its rights (OSC 6973 "lend-failed;"
    // reason, for example "no-sftp-server").
    void lendFailed(const QString &reason);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace dirhatch

Q_DECLARE_OPERATORS_FOR_FLAGS(dirhatch::TerminalScreen::Modifiers)
