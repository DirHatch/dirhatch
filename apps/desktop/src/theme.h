// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QByteArray>
#include <QColor>
#include <QList>
#include <QPalette>
#include <QString>
#include <QStringList>

#include <array>
#include <optional>

namespace dirhatch {

// Every color of a theme: its name in the code and in theme files. The list
// is described for users in docs/themes.md.
// clang-format off
#define DIRHATCH_THEME_COLORS(X) \
    X(WindowBackground, "window.background") \
    X(WindowText, "window.text") \
    X(WindowMutedText, "window.mutedText") \
    X(WindowBorder, "window.border") \
    X(WindowAccent, "window.accent") \
    X(PanelBackground, "panel.background") \
    X(PanelText, "panel.text") \
    X(PanelMutedText, "panel.mutedText") \
    X(PanelFolderIcon, "panel.folderIcon") \
    X(PanelFileIcon, "panel.fileIcon") \
    X(PanelCursorBackground, "panel.cursor.background") \
    X(PanelCursorText, "panel.cursor.text") \
    X(PanelCursorInactiveBackground, "panel.cursor.inactiveBackground") \
    X(PanelMarkedText, "panel.marked.text") \
    X(PanelMarkedCursorStripe, "panel.marked.cursorStripe") \
    X(PathBarBackground, "pathBar.background") \
    X(PathBarText, "pathBar.text") \
    X(PathBarHost, "pathBar.host") \
    X(PathBarActiveBackground, "pathBar.active.background") \
    X(PathBarActiveText, "pathBar.active.text") \
    X(PathBarActiveHost, "pathBar.active.host") \
    X(RootBackground, "root.background") \
    X(RootBadgeText, "root.badgeText") \
    X(RootText, "root.text") \
    X(RootPathBarBackground, "root.pathBar.background") \
    X(ErrorText, "error.text") \
    X(TerminalBackground, "terminal.background") \
    X(TerminalText, "terminal.text") \
    X(TerminalCursor, "terminal.cursor") \
    X(TerminalSelectionBackground, "terminal.selection.background") \
    X(TerminalSelectionText, "terminal.selection.text") \
    X(TerminalAnsiBlack, "terminal.ansi.black") \
    X(TerminalAnsiRed, "terminal.ansi.red") \
    X(TerminalAnsiGreen, "terminal.ansi.green") \
    X(TerminalAnsiYellow, "terminal.ansi.yellow") \
    X(TerminalAnsiBlue, "terminal.ansi.blue") \
    X(TerminalAnsiMagenta, "terminal.ansi.magenta") \
    X(TerminalAnsiCyan, "terminal.ansi.cyan") \
    X(TerminalAnsiWhite, "terminal.ansi.white") \
    X(TerminalAnsiBrightBlack, "terminal.ansi.brightBlack") \
    X(TerminalAnsiBrightRed, "terminal.ansi.brightRed") \
    X(TerminalAnsiBrightGreen, "terminal.ansi.brightGreen") \
    X(TerminalAnsiBrightYellow, "terminal.ansi.brightYellow") \
    X(TerminalAnsiBrightBlue, "terminal.ansi.brightBlue") \
    X(TerminalAnsiBrightMagenta, "terminal.ansi.brightMagenta") \
    X(TerminalAnsiBrightCyan, "terminal.ansi.brightCyan") \
    X(TerminalAnsiBrightWhite, "terminal.ansi.brightWhite") \
    X(EditorBackground, "editor.background") \
    X(EditorText, "editor.text") \
    X(EditorLineNumberBackground, "editor.lineNumber.background") \
    X(EditorLineNumberText, "editor.lineNumber.text") \
    X(EditorCurrentLine, "editor.currentLine") \
    X(EditorSelection, "editor.selection") \
    X(SyntaxComment, "syntax.comment") \
    X(SyntaxString, "syntax.string") \
    X(SyntaxNumber, "syntax.number") \
    X(SyntaxKeyword, "syntax.keyword") \
    X(SyntaxType, "syntax.type") \
    X(SyntaxPreprocessor, "syntax.preprocessor") \
    X(SyntaxError, "syntax.error") \
    X(SyntaxTag, "syntax.tag") \
    X(SyntaxAttribute, "syntax.attribute") \
    X(SyntaxHeading, "syntax.heading") \
    X(SyntaxAdded, "syntax.added") \
    X(SyntaxDeleted, "syntax.deleted") \
    X(SyntaxVariable, "syntax.variable") \
    X(SyntaxRegex, "syntax.regex")
// clang-format on

enum class ThemeColor {
#define X(id, key) id,
    DIRHATCH_THEME_COLORS(X)
#undef X
        Count
};

// The colors of the main window (ADR-0021). Dialogs and menus keep the look
// of the operating system and only follow light or dark.
//
// A theme file is JSON:
//
//   { "formatVersion": 1, "name": "My Theme", "appearance": "dark",
//     "colors": { "panel.background": "#0E1A2A" } }
//
// Colors that are not in the file come from the built-in DirHatch theme with
// the same appearance.
struct Theme
{
    static constexpr int FormatVersion = 1;

    // Identifies the theme in the settings: a built-in id, or "user/" and
    // the file name.
    QString id;
    QString name;
    bool dark = false;
    // Folders and files with the operating system's icons.
    bool systemIcons = false;
    std::array<QColor, size_t(ThemeColor::Count)> colors;

    const QColor &color(ThemeColor c) const { return colors[size_t(c)]; }
    // For standard widgets in the main window.
    QPalette palette() const;
    // A complete theme file.
    QByteArray toJson() const;

    // Reads a theme file. Returns nullopt and sets error if it cannot be
    // used. Mistakes in single colors only add a line to warnings: the
    // built-in theme's color is used for them.
    static std::optional<Theme> fromJson(const QByteArray &json, QString *error,
                                         QStringList *warnings);
    // The default theme for light or dark.
    static const Theme &builtIn(bool dark);
    // All themes that come with DirHatch, the default ones first.
    static const QList<Theme> &builtIns();
    // The operating system's colors and icons.
    static Theme system(const QPalette &palette);
};

// top drawn over bottom with the given share, or with top's own alpha.
QColor mix(const QColor &top, const QColor &bottom, double share = 1);

// WCAG contrast ratio of two opaque colors, from 1 to 21.
double contrastRatio(const QColor &a, const QColor &b);

} // namespace dirhatch
