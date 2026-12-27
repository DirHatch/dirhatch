// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QString>
#include <QStringList>

class QFont;
class QPalette;
class ScintillaEditBase;

namespace dirhatch {

// Syntax colors for the built-in viewer and editor (ADR-0015), with the
// lexers of Lexilla.

// The language of a file, from its name or else from its first line (a
// "#!" line). Empty for plain text.
QString languageForFile(const QString &fileName, const QByteArray &firstLine = {});

// Names of all languages, for a menu.
QStringList languages();

// What starts a line comment in a language ("//", "#", ...), or "" if it
// has none.
QString lineComment(const QString &language);

// Sets the font, the colors of the app theme, and the lexer and colors of
// a language ("" for plain text). Call it again when the palette changes.
void applySyntax(ScintillaEditBase *editor, const QString &language, const QPalette &palette,
                 const QFont &font);

} // namespace dirhatch
