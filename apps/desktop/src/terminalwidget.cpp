// SPDX-License-Identifier: MPL-2.0

#include "terminalwidget.h"

#include "keys.h"
#include "thememanager.h"

#include <QApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QScrollBar>

#include <algorithm>
#include <cmath>

namespace dirhatch {

namespace {

bool isWordChar(const QString &text)
{
    if (text.isEmpty())
        return false;
    const QChar c = text.front();
    return c.isLetterOrNumber() || QStringLiteral("_-.~/:@%+").contains(c);
}

// text, or black or white if text is hard to read on background.
QColor readable(const QColor &text, const QColor &background)
{
    static QRgb lastText = 0, lastBackground = 0;
    static QColor last;
    if (last.isValid() && text.rgb() == lastText && background.rgb() == lastBackground)
        return last;
    lastText = text.rgb();
    lastBackground = background.rgb();
    last = text;
    if (contrastRatio(text, background) < 3) {
        last = contrastRatio(Qt::white, background) >= contrastRatio(Qt::black, background)
                   ? Qt::white
                   : Qt::black;
    }
    return last;
}

} // namespace

TerminalWidget::TerminalWidget(QWidget *parent)
    : QAbstractScrollArea(parent)
    , m_screen(new TerminalScreen(24, 80, this))
{
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setFrameShape(QFrame::NoFrame);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setAutoFillBackground(false);
    setViewportMargins(10, 6, 2, 2);

    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#ifdef Q_OS_MACOS
    font.setPointSizeF(std::max(font.pointSizeF(), 12.0));
#endif
    font.setStyleHint(QFont::Monospace);
    font.setKerning(false);
    for (int i = 0; i < 4; ++i) {
        m_fonts[i] = font;
        m_fonts[i].setBold(i & 1);
        m_fonts[i].setItalic(i & 2);
    }
    const QFontMetricsF metrics(font);
    m_cellWidth = metrics.horizontalAdvance(u'M');
    m_cellHeight = int(std::ceil(metrics.lineSpacing()));
    m_ascent = int(std::round(metrics.ascent()));

    connect(m_screen, &TerminalScreen::changed, this, &TerminalWidget::onScreenChanged);
    connect(m_screen, &TerminalScreen::bell, this, [] { QApplication::beep(); });
    connect(m_screen, &TerminalScreen::promptStarted, this, [this] {
        const qint64 line = m_screen->cursorLine();
        if (m_promptLines.empty() || m_promptLines.back() < line) {
            m_promptLines.push_back(line);
        } else {
            // The screen was cleared, or lines erased: older marks are stale.
            while (!m_promptLines.empty() && m_promptLines.back() >= line)
                m_promptLines.pop_back();
            m_promptLines.push_back(line);
        }
        if (m_promptLines.size() > size_t(TerminalScreen::MaxScrollback))
            m_promptLines.erase(m_promptLines.begin());
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        m_follow = value >= verticalScrollBar()->maximum();
        m_viewTop = m_screen->firstLine() + value;
        viewport()->update();
    });
    updateScrollBar();
    applyTheme();
    connect(ThemeManager::instance(), &ThemeManager::changed, this, &TerminalWidget::applyTheme);
}

void TerminalWidget::applyTheme()
{
    std::array<QRgb, 16> colors;
    for (size_t i = 0; i < colors.size(); ++i) {
        colors[i] = ThemeManager::instance()
                        ->color(ThemeColor(size_t(ThemeColor::TerminalAnsiBlack) + i))
                        .rgb();
    }
    m_screen->setAnsiColors(colors);
    // The margins around the text.
    QPalette area = palette();
    area.setColor(QPalette::Window,
                  ThemeManager::instance()->color(ThemeColor::TerminalBackground));
    setPalette(area);
    setAutoFillBackground(true);
    viewport()->update();
}

QSize TerminalWidget::sizeHint() const
{
    return QSize(int(80 * m_cellWidth), 12 * m_cellHeight);
}

bool TerminalWidget::hasSelection() const
{
    return m_hasSelection && m_anchor != m_selectionEnd;
}

QString TerminalWidget::selectedText() const
{
    if (!hasSelection())
        return {};
    const auto [from, to] = std::minmax(m_anchor, m_selectionEnd);
    return m_screen->text(from.line, from.col, to.line, to.col);
}

void TerminalWidget::copy()
{
    if (hasSelection())
        QGuiApplication::clipboard()->setText(selectedText());
}

void TerminalWidget::paste(QClipboard::Mode mode)
{
    const QString text = QGuiApplication::clipboard()->text(mode);
    if (text.isEmpty())
        return;
    const qsizetype lines = text.count(u'\n') + (text.endsWith(u'\n') ? 0 : 1);
    if (lines > 1 && !m_screen->bracketedPaste()) {
        const auto answer = QMessageBox::question(
            this, tr("Paste several lines?"),
            tr("You are pasting %n line(s). The shell may run each line as a command.", nullptr,
               int(lines)),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
    }
    scrollToBottom();
    m_screen->paste(text);
}

void TerminalWidget::selectAll()
{
    const qint64 last = m_screen->screenTopLine() + m_screen->rows();
    setSelection(Position{m_screen->firstLine(), 0}, Position{last, 0});
    if (QGuiApplication::clipboard()->supportsSelection())
        QGuiApplication::clipboard()->setText(selectedText(), QClipboard::Selection);
}

void TerminalWidget::clear()
{
    clearSelection();
    m_promptLines.clear();
    m_screen->clear();
    m_follow = true;
    updateScrollBar();
    viewport()->update();
}

void TerminalWidget::scrollToTop()
{
    QScrollBar *bar = verticalScrollBar();
    bar->setValue(bar->minimum());
}

void TerminalWidget::scrollToLine(qint64 line)
{
    QScrollBar *bar = verticalScrollBar();
    bar->setValue(int(std::clamp<qint64>(line - m_screen->firstLine(), 0, bar->maximum())));
}

bool TerminalWidget::jumpToPrompt(bool previous)
{
    if (m_screen->altScreen())
        return false;
    const qint64 top = topLine();
    if (previous) {
        for (auto it = m_promptLines.rbegin(); it != m_promptLines.rend(); ++it) {
            if (*it < top && *it >= m_screen->firstLine()) {
                scrollToLine(*it);
                return true;
            }
        }
        return false;
    }
    for (const qint64 line : m_promptLines) {
        if (line > top) {
            // A prompt on the screen: the view ends at the bottom.
            if (line >= m_screen->screenTopLine())
                break;
            scrollToLine(line);
            return true;
        }
    }
    const bool scrolled = !m_follow;
    scrollToBottom();
    return scrolled;
}

void TerminalWidget::showNotice(const QString &text)
{
    // Dim text on its own line.
    m_screen->write("\r\n\x1b[2m" + text.toUtf8() + "\x1b[0m\r\n");
}

bool TerminalWidget::event(QEvent *event)
{
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (isWindowShortcut(key))
            return QAbstractScrollArea::event(event);
        // Everything else goes to the shell, even keys the app uses elsewhere.
        event->accept();
        return true;
    }
    return QAbstractScrollArea::event(event);
}

bool TerminalWidget::focusNextPrevChild(bool)
{
    // Tab belongs to the shell.
    return false;
}

void TerminalWidget::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateGridSize();
}

void TerminalWidget::updateGridSize()
{
    const int cols = std::max(2, int(viewport()->width() / m_cellWidth));
    const int rows = std::max(1, viewport()->height() / m_cellHeight);
    if (rows == m_screen->rows() && cols == m_screen->cols())
        return;
    m_screen->resize(rows, cols);
    updateScrollBar();
    emit sizeChanged(rows, cols);
}

void TerminalWidget::onScreenChanged()
{
    updateScrollBar();
    viewport()->update();
}

void TerminalWidget::updateScrollBar()
{
    QScrollBar *bar = verticalScrollBar();
    const QSignalBlocker blocker(bar);
    // Full-screen programs (vim, less) manage their own scrolling.
    const int maximum = m_screen->altScreen() ? 0 : m_screen->scrollbackLines();
    bar->setRange(0, maximum);
    bar->setPageStep(m_screen->rows());
    bar->setSingleStep(1);
    if (m_follow || maximum == 0) {
        m_follow = true;
        bar->setValue(maximum);
    } else {
        m_viewTop = std::clamp(m_viewTop, m_screen->firstLine(), m_screen->screenTopLine());
        bar->setValue(int(m_viewTop - m_screen->firstLine()));
    }
}

void TerminalWidget::scrollToBottom()
{
    if (m_follow)
        return;
    m_follow = true;
    updateScrollBar();
    viewport()->update();
}

qint64 TerminalWidget::topLine() const
{
    return m_follow || m_screen->altScreen() ? m_screen->screenTopLine() : m_viewTop;
}

int TerminalWidget::visibleRows() const
{
    return m_screen->rows();
}

void TerminalWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(viewport());
    const ThemeManager *themes = ThemeManager::instance();
    const QColor defaultBg = themes->color(ThemeColor::TerminalBackground);
    const QColor defaultFg = themes->color(ThemeColor::TerminalText);
    const QColor cursorColor = themes->color(ThemeColor::TerminalCursor);
    const QColor selectionBg = themes->color(ThemeColor::TerminalSelectionBackground);
    const QColor selectionFg = themes->color(ThemeColor::TerminalSelectionText);
    painter.fillRect(viewport()->rect(), defaultBg);

    const int cols = m_screen->cols();
    const qint64 top = topLine();
    const qint64 cursorLine = m_screen->screenTopLine() + m_screen->cursorRow();

    for (int row = 0; row < visibleRows(); ++row) {
        const qint64 line = top + row;
        const int y = row * m_cellHeight;
        QString run;
        qreal runX = 0;
        int runNextCol = -1;
        QColor runColor;
        int runFont = -1;
        bool runUnderline = false;
        bool runStrike = false;

        const auto flush = [&] {
            if (run.isEmpty())
                return;
            QFont font = m_fonts[runFont];
            font.setUnderline(runUnderline);
            font.setStrikeOut(runStrike);
            painter.setFont(font);
            painter.setPen(runColor);
            painter.drawText(QPointF(runX, y + m_ascent), run);
            run.clear();
        };

        for (int col = 0; col < cols; ++col) {
            const TerminalCell cell = m_screen->cell(line, col);
            if (cell.width == 0)
                continue;
            QColor fg = cell.defaultFg ? defaultFg : QColor(cell.fg);
            QColor bg = cell.defaultBg ? defaultBg : QColor(cell.bg);
            // The theme's colors are readable on its background. Programs also
            // put them on each other, like white on blue.
            // Text in its background's color stays: the program hides it.
            if (!cell.defaultBg && !cell.reverse && (cell.defaultFg || (cell.ansiFg && fg != bg)))
                fg = readable(fg, bg);
            if (cell.reverse)
                std::swap(fg, bg);
            if (isSelected(line, col)) {
                fg = selectionFg;
                bg = selectionBg;
            }
            const qreal x = col * m_cellWidth;
            const qreal w = cell.width * m_cellWidth;
            if (bg != defaultBg)
                painter.fillRect(QRectF(x, y, w, m_cellHeight), bg);
            if (cell.text.isEmpty() || cell.conceal || cell.text == QLatin1String(" ")) {
                flush();
                continue;
            }

            const int fontIndex = (cell.bold ? 1 : 0) | (cell.italic ? 2 : 0);
            // Plain ASCII is drawn in runs; other characters one cell at a
            // time so fallback fonts cannot shift the grid.
            const bool ascii =
                cell.width == 1 && cell.text.size() == 1 && cell.text.front().unicode() < 0x7f;
            if (!ascii || run.isEmpty() || col != runNextCol || fg != runColor ||
                fontIndex != runFont || cell.underline != runUnderline ||
                cell.strike != runStrike) {
                flush();
                runX = x;
                runColor = fg;
                runFont = fontIndex;
                runUnderline = cell.underline;
                runStrike = cell.strike;
            }
            run.append(cell.text);
            runNextCol = col + 1;
            if (!ascii)
                flush();
        }
        flush();

        if (line == cursorLine && m_screen->cursorVisible()) {
            const int col = m_screen->cursorCol();
            const TerminalCell cell = m_screen->cell(line, col);
            const QRectF cursor(col * m_cellWidth, y, std::max(cell.width, 1) * m_cellWidth,
                                m_cellHeight);
            if (hasFocus()) {
                // A block with the character in the background color.
                painter.fillRect(cursor, cursorColor);
                if (!cell.text.isEmpty() && !cell.conceal) {
                    painter.setFont(m_fonts[(cell.bold ? 1 : 0) | (cell.italic ? 2 : 0)]);
                    painter.setPen(defaultBg);
                    painter.drawText(QPointF(cursor.x(), y + m_ascent), cell.text);
                }
            } else {
                painter.setPen(cursorColor);
                painter.setBrush(Qt::NoBrush);
                painter.drawRect(cursor.adjusted(0.5, 0.5, -0.5, -0.5));
            }
        }
    }
}

bool TerminalWidget::isWindowShortcut(const QKeyEvent *event) const
{
    // Ctrl+` and Ctrl+O belong to the window.
    if (isToggleShortcut(event) || isControlKey(event, Qt::Key_O))
        return true;
    // Copy and paste are handled here.
    if (isCopyShortcut(event) || isPasteShortcut(event))
        return false;
#ifdef Q_OS_MACOS
    return event->modifiers() & Command;
#else
    const auto mods = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier |
                                            Qt::AltModifier | Qt::MetaModifier);
    const int key = event->key();
    // Scrolling and jumping between commands mean nothing to full-screen
    // programs (vim, nano): they get these keys.
    const bool scrollback = !m_screen->altScreen();
    if (mods == Qt::ControlModifier)
        return key == Qt::Key_Tab || (scrollback && (key == Qt::Key_Up || key == Qt::Key_Down)) ||
               (key >= Qt::Key_1 && key <= Qt::Key_9);
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier))
        return (key >= Qt::Key_A && key <= Qt::Key_Z) || key == Qt::Key_Tab ||
               key == Qt::Key_Backtab ||
               (scrollback && (key == Qt::Key_Home || key == Qt::Key_End)) ||
               key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_BracketLeft ||
               key == Qt::Key_BracketRight || key == Qt::Key_BraceLeft || key == Qt::Key_BraceRight;
    return false;
#endif
}

bool TerminalWidget::isToggleShortcut(const QKeyEvent *event) const
{
    return event->key() == Qt::Key_QuoteLeft && (event->modifiers() & PhysicalControl);
}

bool TerminalWidget::isCopyShortcut(const QKeyEvent *event) const
{
#ifdef Q_OS_MACOS
    return event->key() == Qt::Key_C && (event->modifiers() & Command);
#else
    return event->key() == Qt::Key_C &&
           (event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ==
               (Qt::ControlModifier | Qt::ShiftModifier);
#endif
}

bool TerminalWidget::isPasteShortcut(const QKeyEvent *event) const
{
#ifdef Q_OS_MACOS
    return event->key() == Qt::Key_V && (event->modifiers() & Command);
#else
    const auto mods = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    return (event->key() == Qt::Key_V && mods == (Qt::ControlModifier | Qt::ShiftModifier)) ||
           (event->key() == Qt::Key_Insert && mods == Qt::ShiftModifier);
#endif
}

TerminalScreen::Modifiers TerminalWidget::terminalModifiers(const QKeyEvent *event) const
{
    TerminalScreen::Modifiers mods;
    if (event->modifiers() & Qt::ShiftModifier)
        mods |= TerminalScreen::Shift;
    if (event->modifiers() & PhysicalControl)
        mods |= TerminalScreen::Control;
#ifdef Q_OS_MACOS
    // Option types special characters, like in Terminal.app. It acts as Alt
    // only for keys that produce no text.
    if ((event->modifiers() & Qt::AltModifier) && event->text().isEmpty())
        mods |= TerminalScreen::Alt;
#else
    if (event->modifiers() & Qt::AltModifier)
        mods |= TerminalScreen::Alt;
#endif
    return mods;
}

void TerminalWidget::keyPressEvent(QKeyEvent *event)
{
    if (isToggleShortcut(event)) {
        emit focusToggleRequested();
        return;
    }
    if (isCopyShortcut(event)) {
        copy();
        return;
    }
#ifdef Q_OS_WIN
    if (hasSelection() && isControlKey(event, Qt::Key_C)) {
        copy();
        clearSelection();
        return;
    }
#endif
    if (isPasteShortcut(event)) {
        paste();
        return;
    }
    if (event->modifiers() & Qt::ShiftModifier) {
        if (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown) {
            QScrollBar *bar = verticalScrollBar();
            bar->setValue(bar->value() +
                          (event->key() == Qt::Key_PageUp ? -1 : 1) * bar->pageStep());
            return;
        }
    }
#ifdef Q_OS_MACOS
    if (event->modifiers() & Command) {
        event->ignore();
        return;
    }
#endif
    if (m_screen->sendKey(event->key(), terminalModifiers(event), event->text())) {
        scrollToBottom();
        event->accept();
        return;
    }
    QAbstractScrollArea::keyPressEvent(event);
}

void TerminalWidget::inputMethodEvent(QInputMethodEvent *event)
{
    if (!event->commitString().isEmpty()) {
        m_screen->sendKey(0, {}, event->commitString());
        scrollToBottom();
    }
    event->accept();
}

QVariant TerminalWidget::inputMethodQuery(Qt::InputMethodQuery query) const
{
    if (query == Qt::ImCursorRectangle) {
        const qint64 row = m_screen->screenTopLine() + m_screen->cursorRow() - topLine();
        return QRect(int(m_screen->cursorCol() * m_cellWidth), int(row) * m_cellHeight,
                     int(m_cellWidth), m_cellHeight);
    }
    return QAbstractScrollArea::inputMethodQuery(query);
}

TerminalWidget::Position TerminalWidget::positionAt(const QPoint &point) const
{
    const int row = std::clamp(point.y() / m_cellHeight, 0, visibleRows() - 1);
    const int col = std::clamp(int(std::round(point.x() / m_cellWidth)), 0, m_screen->cols());
    return Position{topLine() + row, col};
}

bool TerminalWidget::isSelected(qint64 line, int col) const
{
    if (!hasSelection())
        return false;
    const auto [from, to] = std::minmax(m_anchor, m_selectionEnd);
    const Position p{line, col};
    return from <= p && p < to;
}

void TerminalWidget::setSelection(Position anchor, Position end)
{
    m_anchor = anchor;
    m_selectionEnd = end;
    m_hasSelection = true;
    viewport()->update();
}

void TerminalWidget::clearSelection()
{
    if (!m_hasSelection)
        return;
    m_hasSelection = false;
    viewport()->update();
}

void TerminalWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::LeftButton) {
        const Position p = positionAt(event->position().toPoint());
        if ((event->modifiers() & Qt::ShiftModifier) && m_hasSelection) {
            setSelection(m_anchor, p);
        } else {
            clearSelection();
            m_anchor = m_selectionEnd = p;
        }
        m_selecting = true;
        return;
    }
    if (event->button() == Qt::MiddleButton && QGuiApplication::clipboard()->supportsSelection()) {
        paste(QClipboard::Selection);
        return;
    }
    QAbstractScrollArea::mousePressEvent(event);
}

void TerminalWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_selecting)
        return;
    setSelection(m_anchor, positionAt(event->position().toPoint()));
}

void TerminalWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !m_selecting)
        return;
    m_selecting = false;
    if (hasSelection() && QGuiApplication::clipboard()->supportsSelection())
        QGuiApplication::clipboard()->setText(selectedText(), QClipboard::Selection);
}

void TerminalWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    const QPoint point = event->position().toPoint();
    const int row = std::clamp(point.y() / m_cellHeight, 0, visibleRows() - 1);
    const qint64 line = topLine() + row;
    const int clicked = std::clamp(int(point.x() / m_cellWidth), 0, m_screen->cols() - 1);
    if (!isWordChar(m_screen->cell(line, clicked).text))
        return;
    int from = clicked;
    int to = clicked + 1;
    while (from > 0 && isWordChar(m_screen->cell(line, from - 1).text))
        --from;
    while (to < m_screen->cols() && isWordChar(m_screen->cell(line, to).text))
        ++to;
    setSelection(Position{line, from}, Position{line, to});
    m_selecting = false;
    if (QGuiApplication::clipboard()->supportsSelection())
        QGuiApplication::clipboard()->setText(selectedText(), QClipboard::Selection);
}

void TerminalWidget::wheelEvent(QWheelEvent *event)
{
    if (m_screen->altScreen()) {
        // Full-screen programs scroll with the arrow keys.
        const int steps = event->angleDelta().y() / 40;
        for (int i = 0; i < std::abs(steps); ++i)
            m_screen->sendKey(steps > 0 ? Qt::Key_Up : Qt::Key_Down, {}, {});
        event->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(event);
}

void TerminalWidget::focusInEvent(QFocusEvent *event)
{
    QAbstractScrollArea::focusInEvent(event);
    viewport()->update();
}

void TerminalWidget::focusOutEvent(QFocusEvent *event)
{
    QAbstractScrollArea::focusOutEvent(event);
    viewport()->update();
}

} // namespace dirhatch
