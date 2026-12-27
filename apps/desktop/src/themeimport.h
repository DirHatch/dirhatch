// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "theme.h"

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace dirhatch {

// Programs whose color themes DirHatch can import. The files are described
// for users in docs/themes.md.
enum class ThemeSource {
    ITerm2,
    WindowsTerminal,
    Putty,
    GnomeTerminal,
    Konsole,
    XfceTerminal,
    Alacritty,
    Kitty,
    Ghostty,
    WezTerm,
    XResources,
    TotalCommander,
    FarManager,
    DoubleCommander,
    MidnightCommander,
};

struct ThemeSourceInfo
{
    ThemeSource source;
    // The program's name.
    QString name;
    // For a file dialog, for example "*.toml". Empty for any file.
    QString pattern;
    bool fileManager = false;
    // Where the program keeps these files. They may not exist.
    QStringList folders;
};

// In the order of the menu.
const QList<ThemeSourceInfo> &themeSources();

// Reads another program's theme or settings file. A file can have several
// themes. Colors that the program does not have are made from those it has,
// and changed if they would be hard to read. The colors of the terminal and
// of the file list stay as they are in the file.
//
// name is for themes without a name of their own. Returns an empty list and
// sets error if the file has no colors.
QList<Theme> importThemes(ThemeSource source, const QByteArray &data, const QString &name,
                          QString *error);

} // namespace dirhatch
