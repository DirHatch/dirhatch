// SPDX-License-Identifier: MPL-2.0

#include "thememanager.h"

#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleHints>

#include <algorithm>

namespace dirhatch {

namespace {

// A theme file has about 3 KB. Larger ones are something else.
constexpr qint64 MaxFileSize = 256 * 1024;

QString modeKey()
{
    return QStringLiteral("theme/mode");
}

QString themeKey(bool dark)
{
    return dark ? QStringLiteral("theme/dark") : QStringLiteral("theme/light");
}

QString userId(const QString &fileName)
{
    return QStringLiteral("user/") + fileName;
}

} // namespace

ThemeManager *ThemeManager::instance()
{
    static QPointer<ThemeManager> manager;
    if (!manager) {
        manager =
            new ThemeManager(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
                                 QStringLiteral("/DirHatch/themes"),
                             qApp);
    }
    return manager;
}

ThemeManager::ThemeManager(const QString &themesFolder, QObject *parent)
    : QObject(parent)
    , m_folder(QDir::cleanPath(themesFolder))
{
    const QSettings settings;
    const QString mode = settings.value(modeKey()).toString();
    if (mode == QLatin1String("light"))
        m_mode = Mode::Light;
    else if (mode == QLatin1String("dark"))
        m_mode = Mode::Dark;
    m_lightId = settings.value(themeKey(false), Theme::builtIn(false).id).toString();
    m_darkId = settings.value(themeKey(true), Theme::builtIn(true).id).toString();
    if (m_mode != Mode::MatchSystem)
        applyMode();

    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(150);
    connect(&m_reloadTimer, &QTimer::timeout, this, &ThemeManager::reload);
    const auto reloadSoon = [this] { m_reloadTimer.start(); };
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, reloadSoon);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, reloadSoon);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this,
            &ThemeManager::update);
    // For ApplicationPaletteChange: the theme "System Colors" follows it.
    qApp->installEventFilter(this);
    reload();
}

bool ThemeManager::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qApp && event->type() == QEvent::ApplicationPaletteChange)
        QMetaObject::invokeMethod(this, &ThemeManager::update, Qt::QueuedConnection);
    return QObject::eventFilter(watched, event);
}

bool ThemeManager::isDark() const
{
    if (m_mode != Mode::MatchSystem)
        return m_mode == Mode::Dark;
    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    if (scheme != Qt::ColorScheme::Unknown)
        return scheme == Qt::ColorScheme::Dark;
    return QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
}

void ThemeManager::applyMode()
{
    // Dialogs, menus, scroll bars, and the title bar.
    QGuiApplication::styleHints()->setColorScheme(m_mode == Mode::Light ? Qt::ColorScheme::Light
                                                  : m_mode == Mode::Dark
                                                      ? Qt::ColorScheme::Dark
                                                      : Qt::ColorScheme::Unknown);
}

void ThemeManager::setMode(Mode mode)
{
    if (m_mode == mode)
        return;
    m_mode = mode;
    QSettings().setValue(modeKey(), mode == Mode::Light  ? QStringLiteral("light")
                                    : mode == Mode::Dark ? QStringLiteral("dark")
                                                         : QStringLiteral("system"));
    applyMode();
    update();
}

QList<Theme> ThemeManager::themes(bool dark) const
{
    QList<Theme> list;
    for (const Theme &theme : Theme::builtIns()) {
        if (theme.dark == dark)
            list.append(theme);
    }
    list.append(Theme::system(QGuiApplication::palette()));
    QList<Theme> user;
    for (const Theme &theme : m_userThemes) {
        if (theme.dark == dark)
            user.append(theme);
    }
    std::stable_sort(user.begin(), user.end(), [](const Theme &a, const Theme &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    return list + user;
}

void ThemeManager::choose(bool dark, const QString &id)
{
    QString &chosen = dark ? m_darkId : m_lightId;
    if (chosen == id)
        return;
    chosen = id;
    QSettings().setValue(themeKey(dark), id);
    update();
}

void ThemeManager::update()
{
    const bool dark = isDark();
    const QString id = chosen(dark);
    // Also if the chosen theme's file is gone. The choice stays: the file
    // may come back.
    Theme theme = Theme::builtIn(dark);
    if (id == QLatin1String("system")) {
        theme = Theme::system(QGuiApplication::palette());
    } else {
        for (const Theme &builtIn : Theme::builtIns()) {
            if (builtIn.id == id && builtIn.dark == dark)
                theme = builtIn;
        }
        for (const Theme &user : std::as_const(m_userThemes)) {
            if (user.id == id && user.dark == dark)
                theme = user;
        }
    }
    const bool same = theme.id == m_theme.id && theme.colors == m_theme.colors;
    m_theme = theme;
    if (!same)
        emit changed();
}

void ThemeManager::reload()
{
    QMap<QString, Theme> themes;
    QStringList problems;
    const QFileInfoList files =
        QDir(m_folder).entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QFileInfo &info : files) {
        const QString fileName = info.fileName();
        QString error;
        QStringList warnings;
        std::optional<Theme> theme;
        QFile file(info.filePath());
        if (info.size() > MaxFileSize)
            error = tr("The file is too large for a theme.");
        else if (!file.open(QIODevice::ReadOnly))
            error = file.errorString();
        else
            theme = Theme::fromJson(file.read(MaxFileSize), &error, &warnings);

        if (theme) {
            theme->id = userId(fileName);
            if (theme->name.isEmpty())
                theme->name = info.completeBaseName();
        } else if (const auto last = m_userThemes.constFind(fileName);
                   last != m_userThemes.cend()) {
            theme = *last;
        }
        if (theme)
            themes.insert(fileName, *theme);
        if (!error.isEmpty())
            warnings = {error};
        for (const QString &warning : std::as_const(warnings))
            problems.append(fileName + QStringLiteral(": ") + warning);
    }
    m_userThemes = themes;
    watch();
    update();
    if (problems != m_problems) {
        m_problems = problems;
        emit problemsChanged();
    }
}

void ThemeManager::watch()
{
    // Editors often replace a file, which ends watching the old one.
    QStringList paths;
    if (QFileInfo(m_folder).isDir()) {
        paths.append(m_folder);
        const QFileInfoList files =
            QDir(m_folder).entryInfoList({QStringLiteral("*.json")}, QDir::Files);
        for (const QFileInfo &info : files)
            paths.append(info.filePath());
    }
    const QStringList watched = m_watcher.files() + m_watcher.directories();
    for (const QString &path : watched) {
        if (!paths.contains(path))
            m_watcher.removePath(path);
    }
    for (const QString &path : std::as_const(paths)) {
        if (!watched.contains(path))
            m_watcher.addPath(path);
    }
}

bool ThemeManager::createThemesFolder()
{
    if (!QDir().mkpath(m_folder))
        return false;
    watch();
    return true;
}

QString ThemeManager::duplicate(const QString &name, QString *error)
{
    Theme copy = m_theme;
    copy.name = name;
    return add(copy, error);
}

QString ThemeManager::add(Theme theme, QString *error)
{
    theme.name = theme.name.simplified().left(80);
    QString base;
    for (const QChar c : theme.name.toLower()) {
        if (c.isLetterOrNumber())
            base += c;
        else if (!base.isEmpty() && !base.endsWith(u'-'))
            base += u'-';
    }
    while (base.endsWith(u'-'))
        base.chop(1);
    if (base.isEmpty())
        base = QStringLiteral("theme");
    if (!createThemesFolder()) {
        *error = tr("Could not create the folder %1.").arg(QDir::toNativeSeparators(m_folder));
        return {};
    }
    const QDir folder(m_folder);
    QString fileName = base + QStringLiteral(".json");
    for (int i = 2; folder.exists(fileName); ++i)
        fileName = QStringLiteral("%1-%2.json").arg(base).arg(i);
    QSaveFile file(folder.filePath(fileName));
    if (!file.open(QIODevice::WriteOnly) || file.write(theme.toJson()) < 0 || !file.commit()) {
        *error = file.errorString();
        return {};
    }
    reload();
    choose(theme.dark, userId(fileName));
    return fileName;
}

} // namespace dirhatch
