// SPDX-License-Identifier: MPL-2.0

#include "terminalscreen.h"

#include <vterm.h>

#include <QUrl>

#include <algorithm>
#include <deque>
#include <utility>
#include <vector>

namespace dirhatch {

namespace {

// libvterm marks the right half of a wide character with this value.
constexpr uint32_t WideContinuation = uint32_t(-1);

VTermModifier toVTerm(TerminalScreen::Modifiers modifiers)
{
    int mod = VTERM_MOD_NONE;
    if (modifiers & TerminalScreen::Shift)
        mod |= VTERM_MOD_SHIFT;
    if (modifiers & TerminalScreen::Alt)
        mod |= VTERM_MOD_ALT;
    if (modifiers & TerminalScreen::Control)
        mod |= VTERM_MOD_CTRL;
    return VTermModifier(mod);
}

VTermKey keyFor(int key)
{
    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return VTERM_KEY_ENTER;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        return VTERM_KEY_TAB;
    case Qt::Key_Backspace:
        return VTERM_KEY_BACKSPACE;
    case Qt::Key_Escape:
        return VTERM_KEY_ESCAPE;
    case Qt::Key_Up:
        return VTERM_KEY_UP;
    case Qt::Key_Down:
        return VTERM_KEY_DOWN;
    case Qt::Key_Left:
        return VTERM_KEY_LEFT;
    case Qt::Key_Right:
        return VTERM_KEY_RIGHT;
    case Qt::Key_Insert:
        return VTERM_KEY_INS;
    case Qt::Key_Delete:
        return VTERM_KEY_DEL;
    case Qt::Key_Home:
        return VTERM_KEY_HOME;
    case Qt::Key_End:
        return VTERM_KEY_END;
    case Qt::Key_PageUp:
        return VTERM_KEY_PAGEUP;
    case Qt::Key_PageDown:
        return VTERM_KEY_PAGEDOWN;
    default:
        if (key >= Qt::Key_F1 && key <= Qt::Key_F35)
            return VTermKey(VTERM_KEY_FUNCTION(key - Qt::Key_F1 + 1));
        return VTERM_KEY_NONE;
    }
}

} // namespace

struct TerminalScreen::Private
{
    TerminalScreen *q = nullptr;
    VTerm *vt = nullptr;
    VTermScreen *screen = nullptr;

    std::deque<std::vector<VTermScreenCell>> scrollback; // front = newest
    qint64 pushedLines = 0; // lines ever moved into scrollback, minus popped
    VTermPos cursor{0, 0};
    bool cursorVisible = true;
    bool altScreen = false;
    QByteArray titleBuffer;
    QString title;
    QByteArray oscBuffer;
    bool writing = false;
    // Set while erasing lines: libvterm moves lines deleted from the top of
    // the screen into scrollback, but erased lines must disappear.
    bool discardPushedLines = false;
    qint64 eraseFrom = -1;
    qint64 eraseTo = -1;
    bool damaged = false;
    // While set, bytes libvterm wants to send are collected, not emitted.
    QByteArray *capture = nullptr;

    TerminalCell convert(VTermScreenCell c) const
    {
        TerminalCell cell;
        if (c.chars[0] == WideContinuation) {
            cell.width = 0;
        } else {
            cell.width = c.width;
            for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && c.chars[i]; ++i)
                cell.text.append(
                    QString::fromUcs4(reinterpret_cast<const char32_t *>(&c.chars[i]), 1));
        }
        cell.defaultFg = VTERM_COLOR_IS_DEFAULT_FG(&c.fg);
        cell.defaultBg = VTERM_COLOR_IS_DEFAULT_BG(&c.bg);
        if (!cell.defaultFg) {
            cell.ansiFg = VTERM_COLOR_IS_INDEXED(&c.fg) && c.fg.indexed.idx < 16;
            vterm_screen_convert_color_to_rgb(screen, &c.fg);
            cell.fg = qRgb(c.fg.rgb.red, c.fg.rgb.green, c.fg.rgb.blue);
        }
        if (!cell.defaultBg) {
            vterm_screen_convert_color_to_rgb(screen, &c.bg);
            cell.bg = qRgb(c.bg.rgb.red, c.bg.rgb.green, c.bg.rgb.blue);
        }
        cell.bold = c.attrs.bold;
        cell.italic = c.attrs.italic;
        cell.underline = c.attrs.underline != VTERM_UNDERLINE_OFF;
        cell.strike = c.attrs.strike;
        cell.reverse = c.attrs.reverse;
        cell.conceal = c.attrs.conceal;
        return cell;
    }

    VTermScreenCell rawCell(qint64 line, int col) const
    {
        VTermScreenCell c{};
        const qint64 top = pushedLines;
        if (line >= top) {
            vterm_screen_get_cell(screen, VTermPos{int(line - top), col}, &c);
            return c;
        }
        const qint64 index = top - 1 - line; // 0 = newest scrollback line
        if (index < 0 || index >= qint64(scrollback.size()))
            return blankCell();
        const auto &row = scrollback[size_t(index)];
        return col < int(row.size()) ? row[size_t(col)] : blankCell();
    }

    VTermScreenCell blankCell() const
    {
        VTermScreenCell c{};
        c.width = 1;
        vterm_state_get_default_colors(vterm_obtain_state(vt), &c.fg, &c.bg);
        return c;
    }

    static int onDamage(VTermRect, void *user)
    {
        static_cast<Private *>(user)->damaged = true;
        return 1;
    }

    static int onMoveCursor(VTermPos pos, VTermPos, int visible, void *user)
    {
        auto *d = static_cast<Private *>(user);
        d->cursor = pos;
        d->cursorVisible = visible;
        d->damaged = true;
        return 1;
    }

    static int onSetTermProp(VTermProp prop, VTermValue *value, void *user)
    {
        auto *d = static_cast<Private *>(user);
        switch (prop) {
        case VTERM_PROP_CURSORVISIBLE:
            d->cursorVisible = value->boolean;
            d->damaged = true;
            return 1;
        case VTERM_PROP_ALTSCREEN:
            d->altScreen = value->boolean;
            d->damaged = true;
            return 1;
        case VTERM_PROP_TITLE:
            if (value->string.initial)
                d->titleBuffer.clear();
            d->titleBuffer.append(value->string.str, qsizetype(value->string.len));
            if (value->string.final) {
                d->title = QString::fromUtf8(d->titleBuffer);
                emit d->q->titleChanged(d->title);
            }
            return 1;
        default:
            return 0;
        }
    }

    static int onBell(void *user)
    {
        emit static_cast<Private *>(user)->q->bell();
        return 1;
    }

    static int onPushLine(int cols, const VTermScreenCell *cells, void *user)
    {
        auto *d = static_cast<Private *>(user);
        if (d->discardPushedLines)
            return 1;
        // Keep only up to the last non-blank cell.
        int used = cols;
        while (used > 0 && cells[used - 1].chars[0] == 0)
            --used;
        d->scrollback.emplace_front(cells, cells + used);
        if (d->scrollback.size() > size_t(MaxScrollback))
            d->scrollback.pop_back();
        ++d->pushedLines;
        d->damaged = true;
        return 1;
    }

    static int onPopLine(int cols, VTermScreenCell *cells, void *user)
    {
        auto *d = static_cast<Private *>(user);
        if (d->scrollback.empty())
            return 0;
        const auto &row = d->scrollback.front();
        for (int col = 0; col < cols; ++col)
            cells[col] = col < int(row.size()) ? row[size_t(col)] : d->blankCell();
        d->scrollback.pop_front();
        --d->pushedLines;
        d->damaged = true;
        return 1;
    }

    static int onClearScrollback(void *user)
    {
        auto *d = static_cast<Private *>(user);
        d->scrollback.clear();
        d->damaged = true;
        return 1;
    }

    // OSC sequences libvterm does not handle itself: 7 (current folder), 133
    // (prompt marks), and 6973 (DirHatch's own, from its shell hooks).
    static int onOsc(int command, VTermStringFragment frag, void *user)
    {
        if (command != 7 && command != 133 && command != 6973)
            return 0;
        auto *d = static_cast<Private *>(user);
        if (frag.initial)
            d->oscBuffer.clear();
        if (d->oscBuffer.size() < 4096)
            d->oscBuffer.append(frag.str, qsizetype(frag.len));
        if (!frag.final)
            return 1;

        if (command == 7) {
            const QUrl url(QString::fromUtf8(d->oscBuffer), QUrl::StrictMode);
            if (url.isValid() && url.scheme() == QLatin1String("file") && !url.path().isEmpty())
                emit d->q->directoryReported(url.host(), url.path(QUrl::FullyDecoded));
        } else if (command == 6973) {
            const QList<QByteArray> parts = d->oscBuffer.split(';');
            if (parts.size() == 3 && parts[0] == "ssh" && !parts[2].isEmpty()) {
                emit d->q->serverRequested(QUrl::fromPercentEncoding(parts[2]).trimmed(),
                                           QString::fromLatin1(parts[1]));
            } else if (parts.size() == 4 && parts[0] == "user") {
                bool uidOk = false;
                bool pidOk = false;
                const uint uid = parts[1].toUInt(&uidOk);
                const qint64 pid = parts[3].toLongLong(&pidOk);
                if (uidOk && pidOk)
                    emit d->q->userReported(uid, QUrl::fromPercentEncoding(parts[2]), pid);
            } else if (parts.size() == 3 && parts[0] == "lend") {
                emit d->q->lendOffered(QString::fromLatin1(parts[1]),
                                       QString::fromLatin1(parts[2]));
            } else if (parts.size() == 2 && parts[0] == "lend-failed") {
                emit d->q->lendFailed(QString::fromLatin1(parts[1]));
            }
        } else if (d->oscBuffer.startsWith('A')) {
            emit d->q->promptStarted(QString::fromUtf8(d->oscBuffer.mid(2)));
        } else if (d->oscBuffer.startsWith('B')) {
            emit d->q->promptReady(QString::fromUtf8(d->oscBuffer.mid(2)));
        }
        return 1;
    }

    static void onOutput(const char *bytes, size_t len, void *user)
    {
        auto *d = static_cast<Private *>(user);
        if (d->capture)
            d->capture->append(bytes, qsizetype(len));
        else
            emit d->q->output(QByteArray(bytes, qsizetype(len)));
    }

    void flushChanged()
    {
        vterm_screen_flush_damage(screen);
        if (damaged) {
            damaged = false;
            emit q->changed();
        }
    }
};

TerminalScreen::TerminalScreen(int rows, int cols, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<Private>())
{
    d->q = this;
    d->vt = vterm_new(std::max(rows, 1), std::max(cols, 1));
    vterm_set_utf8(d->vt, 1);
    vterm_output_set_callback(d->vt, &Private::onOutput, d.get());

    VTermState *state = vterm_obtain_state(d->vt);
    vterm_state_set_bold_highbright(state, 1);

    d->screen = vterm_obtain_screen(d->vt);
    static const VTermScreenCallbacks callbacks = {
        &Private::onDamage,
        nullptr /* moverect: damage is enough */,
        &Private::onMoveCursor,
        &Private::onSetTermProp,
        &Private::onBell,
        nullptr /* resize */,
        &Private::onPushLine,
        &Private::onPopLine,
        &Private::onClearScrollback,
    };
    vterm_screen_set_callbacks(d->screen, &callbacks, d.get());
    static const VTermStateFallbacks fallbacks = {
        nullptr, nullptr, &Private::onOsc, nullptr, nullptr, nullptr, nullptr,
    };
    vterm_screen_set_unrecognised_fallbacks(d->screen, &fallbacks, d.get());
    vterm_screen_set_damage_merge(d->screen, VTERM_DAMAGE_SCROLL);
    vterm_screen_enable_altscreen(d->screen, 1);
    vterm_screen_reset(d->screen, 1);
}

TerminalScreen::~TerminalScreen()
{
    vterm_free(d->vt);
}

void TerminalScreen::write(const QByteArray &data)
{
    d->writing = true;
    vterm_input_write(d->vt, data.constData(), size_t(data.size()));
    d->writing = false;
    if (d->eraseFrom >= 0) {
        const qint64 from = std::exchange(d->eraseFrom, -1);
        eraseLines(from, std::exchange(d->eraseTo, -1));
    }
    d->flushChanged();
}

void TerminalScreen::eraseLines(qint64 from, qint64 to)
{
    if (d->writing) {
        // libvterm cannot take input from inside its own callbacks.
        d->eraseFrom = from;
        d->eraseTo = to;
        return;
    }
    const qint64 top = screenTopLine();
    from = std::max(from, top);
    const int count = int(to - from);
    if (count <= 0 || to > top + rows())
        return;
    // Delete the lines, then put the cursor back on the text it was on.
    const int fromRow = int(from - top);
    const int cursorRowAfter = cursorRow() >= int(to - top) ? cursorRow() - count : fromRow;
    const QByteArray sequence = "\x1b[" + QByteArray::number(fromRow + 1) + ";1H\x1b[" +
                                QByteArray::number(count) + "M\x1b[" +
                                QByteArray::number(cursorRowAfter + 1) + ";" +
                                QByteArray::number(cursorCol() + 1) + "H";
    d->discardPushedLines = true;
    vterm_input_write(d->vt, sequence.constData(), size_t(sequence.size()));
    d->discardPushedLines = false;
    d->damaged = true;
}

void TerminalScreen::clear()
{
    if (d->altScreen || d->writing)
        return;
    d->scrollback.clear();
    d->damaged = true;
    eraseLines(screenTopLine(), cursorLine());
    d->flushChanged();
}

void TerminalScreen::resize(int rows, int cols)
{
    rows = std::max(rows, 1);
    cols = std::max(cols, 1);
    if (rows == this->rows() && cols == this->cols())
        return;
    vterm_set_size(d->vt, rows, cols);
    d->damaged = true;
    d->flushChanged();
}

void TerminalScreen::setAnsiColors(const std::array<QRgb, 16> &colors)
{
    VTermState *state = vterm_obtain_state(d->vt);
    for (int i = 0; i < int(colors.size()); ++i) {
        VTermColor color;
        const QRgb rgb = colors[size_t(i)];
        vterm_color_rgb(&color, uint8_t(qRed(rgb)), uint8_t(qGreen(rgb)), uint8_t(qBlue(rgb)));
        vterm_state_set_palette_color(state, i, &color);
    }
    d->damaged = true;
    d->flushChanged();
}

int TerminalScreen::rows() const
{
    int rows = 0, cols = 0;
    vterm_get_size(d->vt, &rows, &cols);
    return rows;
}

int TerminalScreen::cols() const
{
    int rows = 0, cols = 0;
    vterm_get_size(d->vt, &rows, &cols);
    return cols;
}

qint64 TerminalScreen::firstLine() const
{
    return d->pushedLines - qint64(d->scrollback.size());
}

qint64 TerminalScreen::screenTopLine() const
{
    return d->pushedLines;
}

int TerminalScreen::scrollbackLines() const
{
    return int(d->scrollback.size());
}

bool TerminalScreen::altScreen() const
{
    return d->altScreen;
}

TerminalCell TerminalScreen::cell(qint64 line, int col) const
{
    return d->convert(d->rawCell(line, col));
}

QString TerminalScreen::text(qint64 startLine, int startCol, qint64 endLine, int endCol) const
{
    QStringList lines;
    const int width = cols();
    for (qint64 line = startLine; line <= endLine; ++line) {
        const int from = line == startLine ? startCol : 0;
        const int to = line == endLine ? endCol : width;
        QString text;
        for (int col = from; col < to; ++col) {
            const VTermScreenCell c = d->rawCell(line, col);
            if (c.chars[0] == WideContinuation)
                continue;
            if (c.chars[0] == 0) {
                text.append(u' ');
                continue;
            }
            for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && c.chars[i]; ++i)
                text.append(QString::fromUcs4(reinterpret_cast<const char32_t *>(&c.chars[i]), 1));
        }
        while (text.endsWith(u' '))
            text.chop(1);
        lines.append(text);
    }
    return lines.join(u'\n');
}

int TerminalScreen::cursorRow() const
{
    return d->cursor.row;
}

int TerminalScreen::cursorCol() const
{
    return d->cursor.col;
}

bool TerminalScreen::cursorVisible() const
{
    return d->cursorVisible;
}

QString TerminalScreen::title() const
{
    return d->title;
}

bool TerminalScreen::sendKey(int key, Modifiers modifiers, const QString &text)
{
    if (key == Qt::Key_Backtab)
        modifiers |= Shift;
    if (const VTermKey vkey = keyFor(key); vkey != VTERM_KEY_NONE) {
        emit userInput();
        vterm_keyboard_key(d->vt, vkey, toVTerm(modifiers));
        return true;
    }

    // Control with a letter or one of @[\]^_ and space: send the control
    // character, whatever text the platform produced.
    if (modifiers & Control) {
        uint32_t c = 0;
        if (key >= Qt::Key_A && key <= Qt::Key_Z)
            c = uint32_t('a' + (key - Qt::Key_A));
        else if (key == Qt::Key_Space || key == Qt::Key_At || key == Qt::Key_BracketLeft ||
                 key == Qt::Key_Backslash || key == Qt::Key_BracketRight ||
                 key == Qt::Key_AsciiCircum || key == Qt::Key_Underscore)
            c = uint32_t(key);
        if (c) {
            emit userInput();
            vterm_keyboard_unichar(d->vt, c, toVTerm(modifiers & ~Shift));
            return true;
        }
    }

    if (text.isEmpty())
        return false;
    emit userInput();
    // The text already includes Shift; only Alt is passed on (as ESC prefix).
    const VTermModifier mod = toVTerm(modifiers & Alt);
    for (const char32_t c : text.toUcs4()) {
        if (c < 0x20 || c == 0x7f)
            continue;
        vterm_keyboard_unichar(d->vt, c, mod);
    }
    return true;
}

void TerminalScreen::paste(const QString &text)
{
    QString clean = text;
    clean.remove(QStringLiteral("\x1b[200~"));
    clean.remove(QStringLiteral("\x1b[201~"));
    clean.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    clean.replace(u'\n', u'\r');
    // Pasted text must not be able to end the bracketed paste early (also not
    // with a sequence that the lines above put together), or to press keys.
    clean.removeIf(
        [](QChar c) { return c.category() == QChar::Other_Control && c != u'\r' && c != u'\t'; });

    emit userInput();
    vterm_keyboard_start_paste(d->vt);
    emit output(clean.toUtf8());
    vterm_keyboard_end_paste(d->vt);
}

bool TerminalScreen::bracketedPaste() const
{
    QByteArray captured;
    d->capture = &captured;
    vterm_keyboard_start_paste(d->vt);
    vterm_keyboard_end_paste(d->vt);
    d->capture = nullptr;
    return !captured.isEmpty();
}

} // namespace dirhatch
