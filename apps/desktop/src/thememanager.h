// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "theme.h"

#include <QFileSystemWatcher>
#include <QList>
#include <QMap>
#include <QObject>
#include <QTimer>

namespace dirhatch {

// The theme in use, for all windows, and the themes the user can choose.
//
// The user picks one theme for light and one for dark, and whether the app
// is light, dark, or like the operating system. User themes are the *.json
// files in themesFolder(). When they change, the window changes at once. A
// file that cannot be read keeps its last good version while DirHatch runs.
class ThemeManager : public QObject
{
    Q_OBJECT

public:
    enum class Mode { MatchSystem, Light, Dark };

    // The one the windows use. Lives as long as the application.
    static ThemeManager *instance();

    explicit ThemeManager(const QString &themesFolder, QObject *parent = nullptr);

    const Theme &theme() const { return m_theme; }
    QColor color(ThemeColor c) const { return m_theme.color(c); }

    Mode mode() const { return m_mode; }
    void setMode(Mode mode);
    // The themes to choose from for light or dark.
    QList<Theme> themes(bool dark) const;
    // The id of the theme chosen for light or dark.
    QString chosen(bool dark) const { return dark ? m_darkId : m_lightId; }
    void choose(bool dark, const QString &id);

    QString themesFolder() const { return m_folder; }
    // Creates the folder for the user's themes. False if that fails.
    bool createThemesFolder();
    // Saves the theme in use as a new file in themesFolder() and chooses it.
    // Returns the file's name, or an empty string and sets error.
    QString duplicate(const QString &name, QString *error);
    // The same for a theme from another program. It is chosen for light or
    // dark, whichever it is made for.
    QString add(Theme theme, QString *error);

    // What is wrong with the user's theme files, one line each.
    QStringList problems() const { return m_problems; }

    // Reads the theme files again. Also happens when they change.
    void reload();

signals:
    // theme() has other colors now.
    void changed();
    void problemsChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    bool isDark() const;
    void applyMode();
    void update();
    void watch();

    QString m_folder;
    Mode m_mode = Mode::MatchSystem;
    QString m_lightId;
    QString m_darkId;
    Theme m_theme;
    // By file name.
    QMap<QString, Theme> m_userThemes;
    QStringList m_problems;
    QFileSystemWatcher m_watcher;
    // Editors write a file in several steps: read it once they are done.
    QTimer m_reloadTimer;
};

} // namespace dirhatch
