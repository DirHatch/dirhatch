// SPDX-License-Identifier: MPL-2.0

#include "theme.h"
#include "thememanager.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace dirhatch;

class TestTheme : public QObject
{
    Q_OBJECT

    static QByteArray themeFile(const QByteArray &colors, const QByteArray &name = "Mine",
                                const QByteArray &appearance = "dark")
    {
        return "{\"formatVersion\": 1, \"name\": \"" + name + "\", \"appearance\": \"" +
               appearance + "\", \"colors\": {" + colors + "}}";
    }

    static void write(const QString &path, const QByteArray &content)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(content), content.size());
    }

    static QString builtInId(bool dark) { return Theme::builtIn(dark).id; }

private slots:
    void initTestCase()
    {
        // Keep the user's DirHatch settings out of the tests.
        QCoreApplication::setOrganizationName(QStringLiteral("DirHatch-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_theme"));
    }

    void init() { QSettings().clear(); }
    void cleanupTestCase() { QSettings().clear(); }

    void builtInThemesAreComplete()
    {
        QCOMPARE(Theme::builtIn(true).id, QStringLiteral("dirhatch-dark"));
        QCOMPARE(Theme::builtIn(false).id, QStringLiteral("dirhatch-light"));
        QVERIFY(Theme::builtIn(true).dark);
        QVERIFY(!Theme::builtIn(false).dark);
        QSet<QString> ids;
        for (const Theme &theme : Theme::builtIns()) {
            QVERIFY2(!ids.contains(theme.id), qPrintable(theme.id));
            ids.insert(theme.id);
            QVERIFY(!theme.name.isEmpty());
            for (const QColor &color : theme.colors)
                QVERIFY(color.isValid());
            // The file itself has no mistakes.
            QFile file(QStringLiteral(":/themes/%1.json").arg(theme.id));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArray json = file.readAll();
            QString error;
            QStringList warnings;
            const auto read = Theme::fromJson(json, &error, &warnings);
            QVERIFY2(read, qPrintable(error));
            QCOMPARE(warnings, QStringList());
            QCOMPARE(read->dark, theme.dark);
            QCOMPARE(read->colors, theme.colors);
            QCOMPARE(QJsonDocument::fromJson(json)[QLatin1String("colors")].toObject().size(),
                     qsizetype(ThemeColor::Count));
        }
    }

    void builtInThemesAreReadable()
    {
        using C = ThemeColor;
        QList<std::pair<C, C>> pairs = {
            {C::WindowText, C::WindowBackground},
            {C::WindowMutedText, C::WindowBackground},
            {C::WindowAccent, C::WindowBackground},
            {C::PanelText, C::PanelBackground},
            {C::PanelMutedText, C::PanelBackground},
            {C::PanelCursorText, C::PanelCursorBackground},
            {C::PanelText, C::PanelCursorInactiveBackground},
            {C::PanelMarkedText, C::PanelBackground},
            {C::PanelMarkedText, C::PanelCursorInactiveBackground},
            {C::PanelMarkedText, C::PathBarActiveBackground},
            {C::PathBarText, C::PathBarBackground},
            {C::PathBarHost, C::PathBarBackground},
            {C::PathBarActiveText, C::PathBarActiveBackground},
            {C::PathBarActiveHost, C::PathBarActiveBackground},
            {C::PathBarActiveText, C::RootPathBarBackground},
            {C::RootBadgeText, C::RootBackground},
            {C::RootText, C::RootPathBarBackground},
            {C::RootText, C::PathBarBackground},
            {C::RootText, C::WindowBackground},
            {C::ErrorText, C::PanelBackground},
            {C::ErrorText, C::WindowBackground},
            {C::TerminalText, C::TerminalBackground},
            {C::TerminalSelectionText, C::TerminalSelectionBackground},
            {C::EditorText, C::EditorBackground},
            {C::EditorText, C::EditorCurrentLine},
            {C::EditorText, C::EditorSelection},
            {C::EditorLineNumberText, C::EditorLineNumberBackground},
        };
        // Black text is dark in a dark theme on purpose.
        for (size_t i = size_t(C::TerminalAnsiRed); i <= size_t(C::TerminalAnsiBrightWhite); ++i)
            pairs.append({C(i), C::TerminalBackground});
        for (size_t i = size_t(C::SyntaxComment); i <= size_t(C::SyntaxRegex); ++i)
            pairs.append({C(i), C::EditorBackground});
        for (const Theme &theme : Theme::builtIns()) {
            for (const auto &[text, background] : std::as_const(pairs)) {
                const double contrast = contrastRatio(theme.color(text), theme.color(background));
                QVERIFY2(contrast >= 4.5, qPrintable(QStringLiteral("%1: color %2 on %3: %4")
                                                         .arg(theme.name)
                                                         .arg(int(text))
                                                         .arg(int(background))
                                                         .arg(contrast)));
            }
        }
    }

    void readsThemeFiles()
    {
        QString error;
        QStringList warnings;
        const auto theme = Theme::fromJson(
            themeFile("\"panel.background\": \"#102030\", \"syntax.keyword\": \"#aabbcc\""), &error,
            &warnings);
        QVERIFY2(theme, qPrintable(error));
        QCOMPARE(warnings, QStringList());
        QCOMPARE(theme->name, QStringLiteral("Mine"));
        QVERIFY(theme->dark);
        QCOMPARE(theme->color(ThemeColor::PanelBackground), QColor(0x10, 0x20, 0x30));
        QCOMPARE(theme->color(ThemeColor::SyntaxKeyword), QColor(0xaa, 0xbb, 0xcc));
        // The rest comes from the built-in theme.
        QCOMPARE(theme->color(ThemeColor::PanelText),
                 Theme::builtIn(true).color(ThemeColor::PanelText));

        // What DirHatch writes, it reads.
        Theme copy = *theme;
        copy.name = QStringLiteral("A \"quoted\\\" name");
        const auto again = Theme::fromJson(copy.toJson(), &error, &warnings);
        QVERIFY2(again, qPrintable(error));
        QCOMPARE(again->name, copy.name);
        QCOMPARE(again->colors, copy.colors);
        // With a byte order mark, as some Windows editors write it.
        QVERIFY(Theme::fromJson("\xEF\xBB\xBF" + copy.toJson(), &error, &warnings));
        QCOMPARE(warnings, QStringList());
    }

    void mistakesInColorsOnlyWarn()
    {
        QString error;
        QStringList warnings;
        const auto theme =
            Theme::fromJson(themeFile("\"panel.backgroud\": \"#102030\", \"panel.text\": \"red\", "
                                      "\"error.text\": \"#12345678\", \"window.text\": 5, "
                                      "\"window.accent\": \"#010203\""),
                            &error, &warnings);
        QVERIFY(theme);
        QCOMPARE(warnings.size(), 4);
        QVERIFY(warnings.join(u' ').contains(QLatin1String("panel.backgroud")));
        QCOMPARE(theme->color(ThemeColor::PanelText),
                 Theme::builtIn(true).color(ThemeColor::PanelText));
        QCOMPARE(theme->color(ThemeColor::WindowAccent), QColor(1, 2, 3));
    }

    void rejectsBrokenFiles_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("message");
        QTest::newRow("empty") << QByteArray() << QStringLiteral("Line 1");
        QTest::newRow("syntax") << QByteArray("{\n  \"formatVersion\": 1,\n  oops\n}")
                                << QStringLiteral("Line 3");
        QTest::newRow("array") << QByteArray("[]") << QStringLiteral("object");
        QTest::newRow("no version")
            << QByteArray("{\"appearance\": \"dark\"}") << QStringLiteral("formatVersion");
        QTest::newRow("newer") << QByteArray("{\"formatVersion\": 2, \"appearance\": \"dark\"}")
                               << QStringLiteral("newer version");
        QTest::newRow("appearance") << themeFile({}, "x", "blue") << QStringLiteral("appearance");
        QTest::newRow("colors")
            << QByteArray("{\"formatVersion\": 1, \"appearance\": \"dark\", \"colors\": []}")
            << QStringLiteral("colors");
    }

    void rejectsBrokenFiles()
    {
        QFETCH(QByteArray, json);
        QFETCH(QString, message);
        QString error;
        QStringList warnings;
        QVERIFY(!Theme::fromJson(json, &error, &warnings));
        QVERIFY2(error.contains(message), qPrintable(error));
    }

    void rootStaysVisible_data()
    {
        QTest::addColumn<QByteArray>("colors");
        QTest::newRow("badge") << QByteArray(
            "\"root.background\": \"#202020\", \"root.badgeText\": \"#222222\"");
        QTest::newRow("text") << QByteArray(
            "\"root.text\": \"#0E1A2A\", \"root.pathBar.background\": \"#0E1A2A\"");
        // The built-in red does not fit this window either.
        QTest::newRow("window") << QByteArray(
            "\"window.background\": \"#FF8A85\", \"panel.background\": \"#FF8A85\", "
            "\"pathBar.background\": \"#FF8A85\", \"panel.text\": \"#000000\"");
    }

    void rootStaysVisible()
    {
        QFETCH(QByteArray, colors);
        QString error;
        QStringList warnings;
        const auto theme = Theme::fromJson(themeFile(colors), &error, &warnings);
        QVERIFY(theme);
        QCOMPARE(warnings.size(), 1);
        const auto contrast = [&](ThemeColor a, ThemeColor b) {
            return contrastRatio(theme->color(a), theme->color(b));
        };
        QVERIFY(contrast(ThemeColor::RootBadgeText, ThemeColor::RootBackground) >= 3);
        for (const ThemeColor background :
             {ThemeColor::WindowBackground, ThemeColor::PanelBackground,
              ThemeColor::PathBarBackground, ThemeColor::RootPathBarBackground})
            QVERIFY(contrast(ThemeColor::RootText, background) >= 3);
    }

    void remembersTheChoice()
    {
        QTemporaryDir dir;
        write(dir.filePath(QStringLiteral("mine.json")),
              themeFile("\"panel.background\": \"#102030\""));
        {
            ThemeManager manager(dir.path());
            QCOMPARE(manager.mode(), ThemeManager::Mode::MatchSystem);
            QSignalSpy changed(&manager, &ThemeManager::changed);
            manager.setMode(ThemeManager::Mode::Light);
            QCOMPARE(manager.theme().id, builtInId(false));
            changed.clear();
            manager.setMode(ThemeManager::Mode::Dark);
            QCOMPARE(manager.theme().id, builtInId(true));
            QCOMPARE(changed.size(), 1);

            // Built-in, system, and the user's; only those that are dark.
            const QList<Theme> dark = manager.themes(true);
            QCOMPARE(dark.size(), 5);
            QCOMPARE(dark.first().id, builtInId(true));
            QCOMPARE(manager.themes(false).size(), 2);
            for (const QString &id : {QStringLiteral("matrix"), QStringLiteral("swordfish")}) {
                manager.choose(true, id);
                QCOMPARE(manager.theme().id, id);
                QVERIFY(manager.theme().colors != Theme::builtIn(true).colors);
            }
            // A dark theme is never the theme for light.
            manager.choose(false, QStringLiteral("matrix"));
            manager.setMode(ThemeManager::Mode::Light);
            QCOMPARE(manager.theme().id, builtInId(false));
            manager.setMode(ThemeManager::Mode::Dark);
            manager.choose(false, builtInId(false));
            manager.choose(true, manager.themes(true).last().id);
            QCOMPARE(manager.theme().name, QStringLiteral("Mine"));
            QCOMPARE(manager.color(ThemeColor::PanelBackground), QColor(0x10, 0x20, 0x30));
            // The theme for light is another choice.
            changed.clear();
            manager.choose(false, QStringLiteral("system"));
            QCOMPARE(changed.size(), 0);
        }
        ThemeManager manager(dir.path());
        QCOMPARE(manager.mode(), ThemeManager::Mode::Dark);
        QCOMPARE(manager.theme().name, QStringLiteral("Mine"));
        QCOMPARE(manager.chosen(false), QStringLiteral("system"));
    }

    void followsChangesInFiles()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("mine.json"));
        write(path, themeFile("\"panel.background\": \"#101010\""));
        ThemeManager manager(dir.path());
        manager.setMode(ThemeManager::Mode::Dark);
        manager.choose(true, QStringLiteral("user/mine.json"));
        QCOMPARE(manager.color(ThemeColor::PanelBackground), QColor(0x10, 0x10, 0x10));

        write(path, themeFile("\"panel.background\": \"#202020\""));
        QTRY_COMPARE(manager.color(ThemeColor::PanelBackground), QColor(0x20, 0x20, 0x20));

        // A mistake while editing: the last good colors stay.
        write(path, "{ \"formatVersion\": 1,");
        QTRY_COMPARE(manager.problems().size(), 1);
        QVERIFY(manager.problems().first().startsWith(QLatin1String("mine.json: Line 1")));
        QCOMPARE(manager.color(ThemeColor::PanelBackground), QColor(0x20, 0x20, 0x20));

        // Many editors write a new file and rename it.
        const QString other = dir.filePath(QStringLiteral("mine.json.tmp"));
        write(other, themeFile("\"panel.background\": \"#303030\""));
        QVERIFY(QFile::remove(path) && QFile::rename(other, path));
        QTRY_COMPARE(manager.color(ThemeColor::PanelBackground), QColor(0x30, 0x30, 0x30));
        QCOMPARE(manager.problems(), QStringList());

        // Deleted: the built-in theme, until the file comes back.
        QVERIFY(QFile::remove(path));
        QTRY_COMPARE(manager.theme().id, builtInId(true));
        write(path, themeFile("\"panel.background\": \"#404040\""));
        QTRY_COMPARE(manager.color(ThemeColor::PanelBackground), QColor(0x40, 0x40, 0x40));
    }

    void duplicatesTheTheme()
    {
        QTemporaryDir dir;
        // The folder does not exist yet.
        ThemeManager manager(dir.filePath(QStringLiteral("a/themes")));
        manager.setMode(ThemeManager::Mode::Light);
        QString error;
        QCOMPARE(manager.duplicate(QStringLiteral("  My / Théme: 1 "), &error),
                 QStringLiteral("my-théme-1.json"));
        QCOMPARE(manager.theme().name, QStringLiteral("My / Théme: 1"));
        QCOMPARE(manager.theme().colors, Theme::builtIn(false).colors);
        QCOMPARE(manager.chosen(false), QStringLiteral("user/my-théme-1.json"));
        // Never over another file, and never outside the folder.
        QCOMPARE(manager.duplicate(QStringLiteral("My théme 1"), &error),
                 QStringLiteral("my-théme-1-2.json"));
        QCOMPARE(manager.duplicate(QStringLiteral("../.."), &error), QStringLiteral("theme.json"));
        QCOMPARE(QDir(manager.themesFolder()).entryList(QDir::Files).size(), 3);
        QCOMPARE(manager.problems(), QStringList());
    }

    void systemColorsFollowThePalette()
    {
        QPalette palette;
        palette.setColor(QPalette::Base, QColor(0x11, 0x22, 0x33));
        palette.setColor(QPalette::Text, Qt::white);
        const Theme theme = Theme::system(palette);
        QCOMPARE(theme.color(ThemeColor::PanelBackground), QColor(0x11, 0x22, 0x33));
        QVERIFY(theme.dark);
        QVERIFY(theme.systemIcons);
        for (const QColor &color : theme.colors)
            QCOMPARE(color.alpha(), 255);
    }
};

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"
