// SPDX-License-Identifier: MPL-2.0

#include "fileclipboard.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QUrl>
#include <QtEndian>

namespace dirhatch {

namespace {

const QString dirhatchFormat = QStringLiteral("application/x-dirhatch-files");
// Explorer: 2 (DROPEFFECT_MOVE) for cut, 5 (copy and link) for copy.
const QString windowsDropEffect =
    QStringLiteral("application/x-qt-windows-mime;value=\"Preferred DropEffect\"");
// GNOME and most GTK file managers: "cut" or "copy", then one URL per line.
const QString gnomeFormat = QStringLiteral("x-special/gnome-copied-files");
// KDE: "1" for cut.
const QString kdeCutFormat = QStringLiteral("application/x-kde-cutselection");

QString joinPath(const QString &dir, const QString &name, bool local)
{
    if (local)
        return QDir::toNativeSeparators(QDir(dir).filePath(name));
    return dir + (dir.endsWith(u'/') ? QString() : QStringLiteral("/")) + name;
}

bool isCutFromOtherApp(const QMimeData *data)
{
    if (data->hasFormat(windowsDropEffect)) {
        const QByteArray effect = data->data(windowsDropEffect);
        if (effect.size() >= 4) {
            const quint32 value = qFromLittleEndian<quint32>(effect.constData());
            return (value & 2) && !(value & 1);
        }
    }
    if (data->hasFormat(gnomeFormat))
        return data->data(gnomeFormat).startsWith("cut");
    return data->data(kdeCutFormat) == "1";
}

} // namespace

QMimeData *fileClipboardData(const ClipboardFiles &files, bool cut, const QString &location)
{
    auto *data = new QMimeData;
    QJsonObject object{{QStringLiteral("destination"), files.destination},
                       {QStringLiteral("dir"), files.dir},
                       {QStringLiteral("names"), QJsonArray::fromStringList(files.names)},
                       {QStringLiteral("cut"), cut}};
    data->setData(dirhatchFormat, QJsonDocument(object).toJson(QJsonDocument::Compact));

    const bool local = files.destination.isEmpty();
    QStringList paths;
    QList<QUrl> urls;
    for (const QString &name : files.names) {
        const QString path = joinPath(files.dir, name, local);
        paths.append(local ? path : location + path);
        if (local)
            urls.append(QUrl::fromLocalFile(path));
    }
    data->setText(paths.join(u'\n'));
    if (!local)
        return data;
    data->setUrls(urls);
#if defined(Q_OS_WIN)
    if (cut) {
        QByteArray effect(4, '\0');
        qToLittleEndian<quint32>(2, effect.data());
        data->setData(windowsDropEffect, effect);
    }
#elif !defined(Q_OS_MACOS)
    QByteArray gnome = cut ? "cut" : "copy";
    for (const QUrl &url : std::as_const(urls))
        gnome += '\n' + url.toEncoded();
    data->setData(gnomeFormat, gnome);
    if (cut)
        data->setData(kdeCutFormat, "1");
#endif
    return data;
}

FileClipboard readFileClipboard(const QMimeData *data)
{
    FileClipboard result;
    if (!data)
        return result;
    if (data->hasFormat(dirhatchFormat)) {
        const QJsonObject object = QJsonDocument::fromJson(data->data(dirhatchFormat)).object();
        ClipboardFiles files{object.value(QStringLiteral("destination")).toString(),
                             object.value(QStringLiteral("dir")).toString(),
                             {}};
        for (const QJsonValue &name : object.value(QStringLiteral("names")).toArray())
            files.names.append(name.toString());
        if (!files.dir.isEmpty() && !files.names.isEmpty()) {
            result.groups.append(files);
            result.cut = object.value(QStringLiteral("cut")).toBool();
        }
        return result;
    }
    // Local files from another app, grouped by folder.
    for (const QUrl &url : data->urls()) {
        if (!url.isLocalFile())
            continue;
        const QFileInfo info(QDir::cleanPath(url.toLocalFile()));
        if (info.fileName().isEmpty())
            continue;
        const QString dir = QDir::toNativeSeparators(info.absolutePath());
        if (result.groups.isEmpty() || result.groups.last().dir != dir)
            result.groups.append(ClipboardFiles{{}, dir, {}});
        result.groups.last().names.append(info.fileName());
    }
    if (!result.groups.isEmpty())
        result.cut = isCutFromOtherApp(data);
    return result;
}

} // namespace dirhatch
