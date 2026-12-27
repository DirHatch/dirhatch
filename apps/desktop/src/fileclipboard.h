// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

class QMimeData;

namespace dirhatch {

// Entries of one folder on the clipboard, on this computer or a server.
struct ClipboardFiles
{
    // Empty for this computer.
    QString destination;
    QString dir;
    QStringList names;
};

struct FileClipboard
{
    // One group per folder; empty if the clipboard has no files.
    QList<ClipboardFiles> groups;
    // Cut (Ctrl+X, or Cut in another file manager): paste moves the files.
    bool cut = false;
};

// Clipboard data for files. Other apps get local files as file URLs (and
// cut as Explorer, GNOME, and KDE mark it) and the paths as text; server
// files only as text: location + path, for example "user@host:/srv/a.txt".
QMimeData *fileClipboardData(const ClipboardFiles &files, bool cut, const QString &location);

// The files on the clipboard: from DirHatch (local or on a server), or local
// files copied in another app.
FileClipboard readFileClipboard(const QMimeData *data);

} // namespace dirhatch
