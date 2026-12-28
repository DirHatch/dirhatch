// SPDX-License-Identifier: MPL-2.0

#include "commandline.h"

#include "keys.h"
#include "thememanager.h"

#include <QFontDatabase>
#include <QKeyEvent>
#include <QPainter>

namespace dirhatch {

namespace {

bool isPrintable(const QString &text)
{
    if (text.isEmpty())
        return false;
    for (const QChar c : text) {
        if (!c.isPrint())
            return false;
    }
    return true;
}

// Cmd+Backspace on macOS deletes to the start of the line, as in Mac text
// fields.
bool isCommandBackspace([[maybe_unused]] const QKeyEvent *event)
{
#ifdef Q_OS_MACOS
    const auto mods = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier |
                                            Qt::AltModifier | Qt::MetaModifier);
    return event->key() == Qt::Key_Backspace && mods == Command;
#else
    return false;
#endif
}

} // namespace

CommandLine::CommandLine(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::IBeamCursor);
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setStyleHint(QFont::Monospace);
    setFont(font);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(ThemeManager::instance(), &ThemeManager::changed, this, qOverload<>(&QWidget::update));
}

void CommandLine::setPrompt(const QString &prompt)
{
    if (m_prompt == prompt)
        return;
    m_prompt = prompt;
    update();
}

void CommandLine::insert(const QString &text)
{
    // Other control characters would work as keys in the shell.
    QString line = text;
    line.replace(u'\n', u' ').replace(u'\t', u' ');
    line.removeIf([](QChar c) { return c.category() == QChar::Other_Control; });
    m_text.insert(m_cursor, line);
    m_cursor += int(line.size());
    update();
}

void CommandLine::clear()
{
    m_text.clear();
    m_cursor = 0;
    update();
}

bool CommandLine::handleKey(const QKeyEvent *event)
{
    const auto mods = event->modifiers() & ~(Qt::KeypadModifier | Qt::GroupSwitchModifier);
    if (isControlKey(event, Qt::Key_A) && !m_text.isEmpty()) {
        m_cursor = 0;
    } else if (isControlKey(event, Qt::Key_E) && !m_text.isEmpty()) {
        m_cursor = int(m_text.size());
    } else if ((isControlKey(event, Qt::Key_U) || isCommandBackspace(event)) && !m_text.isEmpty()) {
        m_text.remove(0, m_cursor);
        m_cursor = 0;
    } else if (mods & (Qt::ControlModifier | Qt::MetaModifier)) {
        // Shortcuts. Shift and Alt (Option on macOS types characters) pass.
        return false;
    } else if (m_text.isEmpty() &&
               (event->key() == Qt::Key_Backspace || event->key() == Qt::Key_Delete ||
                event->key() == Qt::Key_Home || event->key() == Qt::Key_End ||
                event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
        return false;
    } else {
        switch (event->key()) {
        case Qt::Key_Backspace:
            if (m_cursor > 0)
                m_text.remove(--m_cursor, 1);
            break;
        case Qt::Key_Delete:
            m_text.remove(m_cursor, 1);
            break;
        case Qt::Key_Left:
            m_cursor = std::max(0, m_cursor - 1);
            break;
        case Qt::Key_Right:
            m_cursor = std::min(int(m_text.size()), m_cursor + 1);
            break;
        case Qt::Key_Home:
            m_cursor = 0;
            break;
        case Qt::Key_End:
            m_cursor = int(m_text.size());
            break;
        default:
            // Space on an empty line belongs to the panel, like other keys
            // that type nothing useful there.
            if (!isPrintable(event->text()) || (m_text.isEmpty() && event->text() == u" "))
                return false;
            insert(event->text());
            return true;
        }
    }
    update();
    return true;
}

bool CommandLine::takesKey(const QKeyEvent *event) const
{
    if (m_text.isEmpty())
        return false;
    if (isControlKey(event, Qt::Key_A) || isControlKey(event, Qt::Key_E) ||
        isControlKey(event, Qt::Key_U) || isCommandBackspace(event))
        return true;
    if (event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier))
        return false;
    // Enter runs the line, also with Shift still held. Alt+Enter does not:
    // it is Properties.
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
        return !(event->modifiers() & Qt::AltModifier);
    switch (event->key()) {
    case Qt::Key_Backspace:
    case Qt::Key_Delete:
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Home:
    case Qt::Key_End:
        return true;
    default:
        return isPrintable(event->text());
    }
}

QSize CommandLine::sizeHint() const
{
    return {200, fontMetrics().height() + 14};
}

void CommandLine::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const ThemeManager *themes = ThemeManager::instance();
    painter.fillRect(rect(), themes->color(ThemeColor::TerminalBackground));
    painter.fillRect(0, 0, width(), 1, themes->color(ThemeColor::WindowBorder));
    const QFontMetrics metrics = fontMetrics();
    const int baseline = (height() + metrics.ascent() - metrics.descent()) / 2;
    int x = 12;
    painter.setPen(themes->color(ThemeColor::PanelMutedText));
    painter.drawText(x, baseline, m_prompt);
    x += metrics.horizontalAdvance(m_prompt);

    // Keep the cursor visible when the line is longer than the widget.
    const int before = metrics.horizontalAdvance(m_text.left(m_cursor));
    const int room = width() - x - 8;
    const int shift = std::max(0, before - room);
    painter.setClipRect(x, 0, width() - x, height());
    painter.setPen(themes->color(ThemeColor::TerminalText));
    painter.drawText(x - shift, baseline, m_text);

    const int cursorX = x - shift + before;
    painter.fillRect(cursorX, (height() - metrics.height()) / 2, 2, metrics.height(),
                     themes->color(ThemeColor::WindowAccent));
}

} // namespace dirhatch
