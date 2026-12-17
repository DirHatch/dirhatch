// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QByteArray>
#include <QString>

namespace dirhatch {

// File names come from anywhere: an archive, a shared folder, a server. These
// functions quote one for a shell's command line. Quotes alone are not enough
// for text that is typed into a shell: a control character in it still works
// as a key (Ctrl+U clears the line, Enter runs it), so those are written as
// escapes.

// Quotes name for bash, only with printable ASCII, so that no byte can be a
// key in any locale. For commands DirHatch types itself.
QByteArray bashTypedWord(const QString &name);

// Quotes name, if it needs it, for a command line the user sees and edits:
// for zsh and bash (posix), or for PowerShell and cmd. fish reads a posix
// word the same way, except one with control characters, which it refuses.
QString shellWord(const QString &name, bool posix);

} // namespace dirhatch
