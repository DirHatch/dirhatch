// SPDX-License-Identifier: MPL-2.0

#include "themeimport.h"

#include <QFile>
#include <QRandomGenerator>
#include <QStringEncoder>
#include <QTest>

#include <functional>

using namespace dirhatch;

namespace {

// The colors below, as iTerm2 saves them: a binary property list.
constexpr char binaryPlist[] =
    "YnBsaXN0MDDfEBUBAgMEBQYHCAkKCwwNDg8QERITFBUWISUpLC0wMzc7P0JFR0lKTFBRUlNcQW5zaSAwIENvbG9y"
    "XEFuc2kgMSBDb2xvcl1BbnNpIDEwIENvbG9yXUFuc2kgMTEgQ29sb3JdQW5zaSAxMiBDb2xvcl1BbnNpIDEzIENv"
    "bG9yXUFuc2kgMTQgQ29sb3JdQW5zaSAxNSBDb2xvclxBbnNpIDIgQ29sb3JcQW5zaSAzIENvbG9yXEFuc2kgNCBD"
    "b2xvclxBbnNpIDUgQ29sb3JcQW5zaSA2IENvbG9yXEFuc2kgNyBDb2xvclxBbnNpIDggQ29sb3JcQW5zaSA5IENv"
    "bG9yXxAQQmFja2dyb3VuZCBDb2xvclxDdXJzb3IgQ29sb3JfEBBGb3JlZ3JvdW5kIENvbG9yXxATU2VsZWN0ZWQg"
    "VGV4dCBDb2xvcl8QD1NlbGVjdGlvbiBDb2xvctUXGBkaGxwdHh8gXxAPQWxwaGEgQ29tcG9uZW50XkJsdWUgQ29t"
    "cG9uZW50W0NvbG9yIFNwYWNlXxAPR3JlZW4gQ29tcG9uZW50XVJlZCBDb21wb25lbnQjP/AAAAAAAAAjP+4eHh4e"
    "Hh5Uc1JHQiM/2BgYGBgYGCM/0BAQEBAQENUXGBkaGxwiHiMkIz/tHR0dHR0dIz/ZGRkZGRkZIz/SEhISEhIS1RcY"
    "GRobHCYeJygjP+QUFBQUFBQjP+EREREREREjP+ISEhISEhLVFxgZGhscKh4rKiM/4xMTExMTEyM/4ZGRkZGRktUX"
    "GBkaGxwoHigm1RcYGRobHCceLi8jP+KSkpKSkpMjP+UVFRUVFRXVFxgZGhscMR4qMiM/4BAQEBAQECM/5hYWFhYW"
    "FtUXGBkaGxw0HjU2Iz/eHh4eHh4eIz/jk5OTk5OUIz/nFxcXFxcX1RcYGRobHDgeOTojP+wcHBwcHBwjP9oaGhoa"
    "GhojP9QUFBQUFBTVFxgZGhscPB49PiM/6xsbGxsbGyM/2xsbGxsbGyM/1hYWFhYWFtUXGBkaGxxAHkEfIz/qGhoa"
    "GhoaIz/cHBwcHBwc1RcYGRobHEMeRDkjP+kZGRkZGRkjP90dHR0dHR3VFxgZGhscRh40QSM/6BgYGBgYGNUXGBka"
    "Gxw2Hkg0Iz/fHx8fHx8f1RcYGRobHDIeMTHVFxgZGhscLx5LJyM/4JCQkJCQkdUXGBkaGxxNHk5PIz/AEBAQEBAQ"
    "Iz+4GBgYGBgYIz+wEBAQEBAQ1RcYGRobHCAeJhzVFxgZGhscHR44QNUXGBkaGxwcHhwc1RcYGRobHDoeIFQjP8gY"
    "GBgYGBgACAA1AEIATwBdAGsAeQCHAJUAowCwAL0AygDXAOQA8QD+AQsBHgErAT4BVAFmAXEBgwGSAZ4BsAG+AccB"
    "0AHVAd4B5wHyAfsCBAINAhgCIQIqAjMCPgJHAlACWwJmAm8CeAKDAowClQKgAqkCsgK7AsYCzwLYAuEC7AL1Av4D"
    "BwMSAxsDJAMvAzgDQQNMA1UDYANpA3QDfwOIA5MDnAOlA64DuQPEA88D2gAAAAAAAAIBAAAAAAAAAFUAAAAAAAAA"
    "AAAAAAAAAAPj";

constexpr QRgb Background = 0x101820;
constexpr QRgb Text = 0xD0E0F0;
constexpr QRgb Cursor = 0xFFA040;
constexpr QRgb Selection = 0x304050;

QColor ansi(int i)
{
    return QColor(0x40 + i * 8, 0x60 + i * 4, 0xF0 - i * 8);
}

QByteArray hex(const QColor &color, const char *prefix = "#")
{
    return prefix + color.name(QColor::HexRgb).mid(1).toLatin1();
}

QByteArray decimal(const QColor &color)
{
    return QByteArray::number(color.red()) + ',' + QByteArray::number(color.green()) + ',' +
           QByteArray::number(color.blue());
}

// Blue, green, red in one number.
QByteArray windows(QRgb rgb)
{
    const QColor c(rgb);
    return QByteArray::number(c.red() | c.green() << 8 | c.blue() << 16);
}

QByteArray lines(const std::function<QByteArray(int)> &line, int count = 16)
{
    QByteArray text;
    for (int i = 0; i < count; ++i)
        text += line(i) + '\n';
    return text;
}

QByteArray windowsTerminalScheme()
{
    static constexpr const char *names[] = {
        "black",      "red",          "green",       "yellow",     "blue",        "purple",
        "cyan",       "white",        "brightBlack", "brightRed",  "brightGreen", "brightYellow",
        "brightBlue", "brightPurple", "brightCyan",  "brightWhite"};
    return "{ \"name\": \"Mine\",\n" + lines([](int i) {
               return QByteArray("\"") + names[i] + "\": \"" + hex(ansi(i)) + "\",";
           }) +
           "\"background\": \"#101820\", \"foreground\": \"#D0E0F0\", "
           "\"cursorColor\": \"#FFA040\", \"selectionBackground\": \"#304050\" }";
}

QByteArray alacritty(bool inlineTables)
{
    static constexpr const char *names[] = {"black", "red",     "green", "yellow",
                                            "blue",  "magenta", "cyan",  "white"};
    QByteArray text = "# A comment\n[window]\nopacity = 0.9\n\n";
    if (inlineTables) {
        text += "[colors]\nprimary = { background = \"#101820\", foreground = '#D0E0F0' }\n"
                "cursor.cursor = \"#FFA040\" # another\nselection = { background = '#304050' }\n";
        for (const int first : {0, 8}) {
            text += first ? "bright = { " : "normal = { ";
            for (int i = 0; i < 8; ++i)
                text += QByteArray(i ? ", " : "") + names[i] + " = '" + hex(ansi(first + i)) + "'";
            text += " }\n";
        }
        return text;
    }
    text += "[colors.primary]\nbackground = '0x101820'\nforeground = '#D0E0F0'\n"
            "[colors.cursor]\ncursor = '#FFA040'\n[colors.selection]\nbackground = '#304050'\n";
    for (const int first : {0, 8}) {
        text += first ? "[colors.bright]\n" : "[colors.normal]\n";
        text += lines([&](int i) { return names[i] + (" = '" + hex(ansi(first + i)) + "'"); }, 8);
    }
    return text;
}

QByteArray utf16(const QByteArray &text)
{
    QStringEncoder encoder(QStringConverter::Utf16LE, QStringConverter::Flag::WriteBom);
    return encoder(QString::fromUtf8(text));
}

} // namespace

class TestThemeImport : public QObject
{
    Q_OBJECT

    static Theme one(ThemeSource source, const QByteArray &data)
    {
        QString error;
        const QList<Theme> themes = importThemes(source, data, QStringLiteral("file"), &error);
        if (themes.size() != 1) {
            QTest::qFail(qPrintable(QStringLiteral("%1 themes: %2").arg(themes.size()).arg(error)),
                         __FILE__, __LINE__);
            return Theme::builtIn(true);
        }
        return themes.first();
    }

private slots:
    void terminals_data()
    {
        QTest::addColumn<ThemeSource>("source");
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("hasCursor");
        QTest::addColumn<bool>("hasSelection");
        const QString mine = QStringLiteral("Mine");
        const QString file = QStringLiteral("file");

        QTest::newRow("iTerm2 binary")
            << ThemeSource::ITerm2 << QByteArray::fromBase64(binaryPlist) << file << true << true;
        const auto component = [](const QColor &c) {
            return "<dict><key>Blue Component</key><real>" + QByteArray::number(c.blueF(), 'f', 9) +
                   "</real><key>Green Component</key><real>" +
                   QByteArray::number(c.greenF(), 'f', 9) +
                   "</real><key>Red Component</key><real>" + QByteArray::number(c.redF(), 'f', 9) +
                   "</real></dict>\n";
        };
        QTest::newRow("iTerm2 XML")
            << ThemeSource::ITerm2
            << QByteArray(
                   "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>\n" + lines([&](int i) {
                       return "<key>Ansi " + QByteArray::number(i) + " Color</key>" +
                              component(ansi(i));
                   }) +
                   "<key>Background Color</key>" + component(QColor(Background)) +
                   "<key>Foreground Color</key>" + component(QColor(Text)) +
                   "<key>Cursor Color</key>" + component(QColor(Cursor)) +
                   "<key>Selection Color</key>" + component(QColor(Selection)) + "</dict></plist>")
            << file << true << true;
        QTest::newRow("Windows Terminal scheme")
            << ThemeSource::WindowsTerminal << windowsTerminalScheme() << mine << true << true;
        QTest::newRow("Windows Terminal settings")
            << ThemeSource::WindowsTerminal
            << QByteArray(
                   "// https://example.org \"\n{ \"path\": \"C:\\\\\", /* { */\n\"schemes\": [ " +
                   windowsTerminalScheme() + ",\n ],\n}")
            << mine << true << true;
        const QByteArray putty =
            "Windows Registry Editor Version 5.00\r\n\r\n"
            "[HKEY_CURRENT_USER\\Software\\SimonTatham\\PuTTY\\Sessions\\Mine]\r\n"
            "\"HostName\"=\"example.org\"\r\n\"Colour0\"=\"208,224,240\"\r\n"
            "\"Colour2\"=\"16,24,32\"\r\n\"Colour5\"=\"255,160,64\"\r\n" +
            lines(
                [](int i) {
                    return "\"Colour" + QByteArray::number(6 + 2 * i) + "\"=\"" + decimal(ansi(i)) +
                           "\"\r\n\"Colour" + QByteArray::number(7 + 2 * i) + "\"=\"" +
                           decimal(ansi(i + 8)) + "\"\r";
                },
                8);
        QTest::newRow("PuTTY") << ThemeSource::Putty << putty << mine << true << false;
        QTest::newRow("PuTTY UTF-16")
            << ThemeSource::Putty << utf16(putty) << mine << true << false;
        QByteArray palette;
        for (int i = 0; i < 16; ++i)
            palette += QByteArray(i ? ", " : "") + "'rgb(" + decimal(ansi(i)) + ")'";
        QTest::newRow("GNOME Terminal")
            << ThemeSource::GnomeTerminal
            << QByteArray("[/]\ndefault='b1dcc9dd'\n\n[:b1dcc9dd]\nvisible-name='Mine'\n"
                          "background-color='#101820'\nforeground-color='rgb(208,224,240)'\n"
                          "cursor-colors-set=true\ncursor-background-color='#FFA040'\n"
                          "highlight-colors-set=true\nhighlight-background-color='#304050'\n"
                          "palette=[" +
                          palette + "]\n")
            << mine << true << true;
        QTest::newRow("Konsole")
            << ThemeSource::Konsole
            << QByteArray("[General]\nDescription=Mine\n[Background]\nColor=16,24,32\n"
                          "[Foreground]\nColor=208,224,240\n" +
                          lines(
                              [](int i) {
                                  return "[Color" + QByteArray::number(i) +
                                         "]\nColor=" + decimal(ansi(i)) + "\n[Color" +
                                         QByteArray::number(i) +
                                         "Intense]\nColor=" + hex(ansi(i + 8));
                              },
                              8))
            << mine << false << false;
        palette.clear();
        for (int i = 0; i < 16; ++i)
            palette += QByteArray(i ? ";" : "") + hex(ansi(i));
        QTest::newRow("Xfce Terminal")
            << ThemeSource::XfceTerminal
            << QByteArray("[Scheme]\nName=Mine\nColorBackground=#101820\nColorForeground=#D0E0F0\n"
                          "ColorCursor=#FFA040\nColorSelectionBackground=#304050\nColorPalette=" +
                          palette)
            << mine << true << true;
        QTest::newRow("Alacritty")
            << ThemeSource::Alacritty << alacritty(false) << file << true << true;
        QTest::newRow("Alacritty inline")
            << ThemeSource::Alacritty << alacritty(true) << file << true << true;
        const QByteArray kitty =
            "# vim:ft=kitty\n## name: Mine\nbackground #101820\nforeground   #D0E0F0\n"
            "cursor #FFA040\nselection_background #304050\ninclude other.conf\n" +
            lines([](int i) { return "color" + QByteArray::number(i) + " " + hex(ansi(i)); });
        QTest::newRow("Kitty") << ThemeSource::Kitty << kitty << mine << true << true;
        QTest::newRow("Ghostty")
            << ThemeSource::Ghostty
            << QByteArray("background = 101820\nforeground = #D0E0F0\ncursor-color = #FFA040\n"
                          "selection-background = #304050\npalette = 200=#000000\n" +
                          lines([](int i) {
                              return "palette = " + QByteArray::number(i) + "=" + hex(ansi(i));
                          }))
            << file << true << true;
        const auto array = [](int first) {
            QByteArray text;
            for (int i = 0; i < 8; ++i)
                text += "  '" + hex(ansi(first + i)) + "', # " + QByteArray::number(i) + "\n";
            return "[\n" + text + "]\n";
        };
        QTest::newRow("WezTerm")
            << ThemeSource::WezTerm
            << QByteArray("[colors]\nansi = " + array(0) + "brights = " + array(8) +
                          "background = '#101820'\nforeground = '#D0E0F0'\ncursor_bg = '#FFA040'\n"
                          "selection_bg = '#304050'\n[colors.indexed]\n136 = '#000000'\n"
                          "[metadata]\nname = 'Mine'\n")
            << mine << true << true;
        QTest::newRow("X resources")
            << ThemeSource::XResources
            << QByteArray("! *.background: #ffffff\n#define base #101820\n*.background: base\n"
                          "URxvt*foreground:\trgb:d0/e0/f0\nXTerm*cursorColor: #FFA040\n"
                          "*highlightColor: #304050\n" +
                          lines([](int i) {
                              return "*.color" + QByteArray::number(i) + ": " + hex(ansi(i));
                          }))
            << file << true << true;
    }

    void terminals()
    {
        QFETCH(ThemeSource, source);
        QFETCH(QByteArray, data);
        const Theme theme = one(source, data);
        QTEST(theme.name, "name");
        QVERIFY(theme.dark);
        // The terminal looks as in the other program.
        QCOMPARE(theme.color(ThemeColor::TerminalBackground), QColor(Background));
        QCOMPARE(theme.color(ThemeColor::TerminalText), QColor(Text));
        for (int i = 0; i < 16; ++i)
            QCOMPARE(theme.colors[size_t(ThemeColor::TerminalAnsiBlack) + size_t(i)], ansi(i));
        QFETCH(bool, hasCursor);
        QCOMPARE(theme.color(ThemeColor::TerminalCursor), QColor(hasCursor ? Cursor : Text));
        QFETCH(bool, hasSelection);
        if (hasSelection)
            QCOMPARE(theme.color(ThemeColor::TerminalSelectionBackground), QColor(Selection));
        // So does the rest of the window.
        QCOMPARE(theme.color(ThemeColor::PanelBackground), QColor(Background));
        QCOMPARE(theme.color(ThemeColor::EditorBackground), QColor(Background));
    }

    void iTerm2ConvertsDisplayP3()
    {
        const auto color = [](const char *key, const char *r, const char *g, const char *b) {
            return QByteArray("<key>") + key +
                   "</key><dict><key>Color Space</key><string>P3</string><key>Red Component</key>"
                   "<real>" +
                   r + "</real><key>Green Component</key><real>" + g +
                   "</real><key>Blue Component</key><real>" + b + "</real></dict>";
        };
        const Theme theme =
            one(ThemeSource::ITerm2, "<plist><dict>" + color("Background Color", "0", "0", "0") +
                                         color("Foreground Color", "0.447", "0.961", "0.290") +
                                         "</dict></plist>");
        // This green has less red in sRGB: none.
        const QColor text = theme.color(ThemeColor::TerminalText);
        QVERIFY2(text.red() <= 8 && text.green() >= 0xF6 && text.blue() <= 8,
                 qPrintable(text.name()));
    }

    void iTerm2LightAndDark()
    {
        const auto color = [](const QByteArray &key, const char *value) {
            return "<key>" + key + "</key><dict><key>Red Component</key><real>" + value +
                   "</real><key>Green Component</key><real>" + value +
                   "</real><key>Blue Component</key><real>" + value + "</real></dict>";
        };
        QString error;
        const QList<Theme> themes = importThemes(
            ThemeSource::ITerm2,
            "<plist><dict>" + color("Background Color (Light)", "1") +
                color("Foreground Color (Light)", "0") + color("Background Color (Dark)", "0") +
                color("Foreground Color (Dark)", "1") + "</dict></plist>",
            QStringLiteral("Both"), &error);
        QCOMPARE(themes.size(), 2);
        QCOMPARE(themes[0].name, QStringLiteral("Both Light"));
        QVERIFY(!themes[0].dark);
        QCOMPARE(themes[1].name, QStringLiteral("Both Dark"));
        QVERIFY(themes[1].dark);
    }

    void severalThemesInOneFile()
    {
        QString error;
        const QList<Theme> themes = importThemes(ThemeSource::WindowsTerminal,
                                                 "{\"schemes\": [" + windowsTerminalScheme() + "," +
                                                     windowsTerminalScheme() + "]}",
                                                 QStringLiteral("settings"), &error);
        QCOMPARE(themes.size(), 2);
        QCOMPARE(themes[0].name, QStringLiteral("Mine"));
        QCOMPARE(themes[1].name, QStringLiteral("Mine 2"));
    }

    void totalCommander()
    {
        QString error;
        const QList<Theme> themes = importThemes(
            ThemeSource::TotalCommander,
            "[Configuration]\nBackColor=1\n[Colors]\nForeColor=-1\nBackColor=-1\nMarkColor=255\n"
            "CursorColor=" +
                windows(0x204080) +
                "\nCursorText=16777215\n[ColorsDark]\nBackColor=" + windows(Background) +
                "\nForeColor=" + windows(Text) + "\nMarkColor=" + windows(Cursor) + "\n",
            QStringLiteral("wincmd"), &error);
        QCOMPARE(themes.size(), 2);
        QVERIFY(!themes[0].dark);
        // -1: a color of Windows.
        QCOMPARE(themes[0].color(ThemeColor::PanelBackground), QColor(Qt::white));
        QCOMPARE(themes[0].color(ThemeColor::PanelMarkedText), QColor(Qt::red));
        QCOMPARE(themes[0].color(ThemeColor::PanelCursorBackground), QColor(QRgb(0x204080)));
        QVERIFY(themes[1].dark);
        QCOMPARE(themes[1].color(ThemeColor::PanelBackground), QColor(Background));
        QCOMPARE(themes[1].color(ThemeColor::PanelText), QColor(Text));
        QCOMPARE(themes[1].color(ThemeColor::PanelMarkedText), QColor(Cursor));
    }

    void doubleCommander()
    {
        QString error;
        // Light has only colors of the system.
        const QList<Theme> themes = importThemes(
            ThemeSource::DoubleCommander,
            "{\"Styles\": [{\"Name\": \"Light\", \"FilePanel\": {\"ForeColor\": -2147483640, "
            "\"BackColor\": 2147483653}}, {\"Name\": \"Dark\", \"FilePanel\": {\"ForeColor\": " +
                windows(Text) + ", \"BackColor\": " + windows(Background) +
                ", \"MarkColor\": 255, \"CursorColor\": " + windows(Selection) +
                ", \"CursorText\": 16777215, \"InactiveCursorColor\": 0}, \"Path\": "
                "{\"ActiveColor\": " +
                windows(Selection) + ", \"ActiveFontColor\": 16777215}}]}",
            QStringLiteral("colors"), &error);
        QCOMPARE(themes.size(), 1);
        const Theme &theme = themes.first();
        QCOMPARE(theme.name, QStringLiteral("Double Commander Dark"));
        QCOMPARE(theme.color(ThemeColor::PanelBackground), QColor(Background));
        QCOMPARE(theme.color(ThemeColor::PanelCursorBackground), QColor(Selection));
        QCOMPARE(theme.color(ThemeColor::PanelCursorInactiveBackground), QColor(Qt::black));
        QCOMPARE(theme.color(ThemeColor::PathBarActiveBackground), QColor(Selection));
    }

    void farManager()
    {
        // Numbers of colors: Windows has red and blue swapped.
        const Theme numbers = one(
            ThemeSource::FarManager,
            "<farconfig><colors><object name=\"Panel.Text\" background=\"FF000001\" "
            "foreground=\"FF00000B\" flags=\"fgindex bgindex inherit\"/><object "
            "name=\"Panel.Cursor\" background=\"FF000003\" foreground=\"FF000000\" "
            "flags=\"fg4bit bg4bit\"/><object name=\"Panel.Text.Selected\" background=\"FF000001\" "
            "foreground=\"FF00000E\" flags=\"fgindex bgindex\"/></colors></farconfig>");
        QCOMPARE(numbers.color(ThemeColor::PanelBackground), QColor(QRgb(0x0000AA)));
        QCOMPARE(numbers.color(ThemeColor::PanelText), QColor(QRgb(0x55FFFF)));
        QCOMPARE(numbers.color(ThemeColor::PanelCursorBackground), QColor(QRgb(0x00AAAA)));
        QCOMPARE(numbers.color(ThemeColor::PanelCursorText), QColor(Qt::black));
        QCOMPARE(numbers.color(ThemeColor::PanelMarkedText), QColor(QRgb(0xFFFF55)));
        // Blue, green, red.
        const Theme direct =
            one(ThemeSource::FarManager,
                "<farconfig><colors><object name=\"Panel.Text\" background=\"FF201810\" "
                "foreground=\"FFF0E0D0\" flags=\"inherit\"/></colors></farconfig>");
        QCOMPARE(direct.color(ThemeColor::PanelBackground), QColor(Background));
        QCOMPARE(direct.color(ThemeColor::PanelText), QColor(Text));
    }

    void midnightCommander()
    {
        const Theme classic =
            one(ThemeSource::MidnightCommander,
                "[skin]\n    description = Standard skin\n[core]\n    _default_ = lightgray;blue\n"
                "    selected = black;cyan\n    marked = yellow\n    markselect = yellow;cyan\n"
                "[dialog]\n    _default_ = black;lightgray\n");
        QCOMPARE(classic.name, QStringLiteral("Standard skin"));
        QCOMPARE(classic.color(ThemeColor::PanelBackground), QColor(QRgb(0x0000AA)));
        QCOMPARE(classic.color(ThemeColor::PanelText), QColor(QRgb(0xAAAAAA)));
        QCOMPARE(classic.color(ThemeColor::PanelCursorBackground), QColor(QRgb(0x00AAAA)));
        QCOMPARE(classic.color(ThemeColor::PanelMarkedText), QColor(QRgb(0xFFFF55)));

        const Theme many = one(ThemeSource::MidnightCommander,
                               "[aliases]\nmain = second\nsecond = color237\n[core]\n"
                               "_default_ = #D0E0F0;main\nselected = rgb520;gray3;bold\n");
        QCOMPARE(many.color(ThemeColor::PanelBackground), QColor(QRgb(0x3A3A3A)));
        QCOMPARE(many.color(ThemeColor::PanelText), QColor(Text));
        QCOMPARE(many.color(ThemeColor::PanelCursorText), QColor(QRgb(0xFF8700)));
        QCOMPARE(many.color(ThemeColor::PanelCursorBackground), QColor(QRgb(0x262626)));
    }

    void colorsOfOurOwnAreReadable_data()
    {
        QTest::addColumn<QByteArray>("data");
        const auto kitty = [](const char *background, const char *text, const char *all) {
            return QByteArray("background ") + background + "\nforeground " + text + "\n" +
                   lines([&](int i) { return "color" + QByteArray::number(i) + " " + all; });
        };
        QTest::newRow("dark blue on black") << kitty("#000000", "#00FF00", "#0000AA");
        QTest::newRow("yellow on white") << kitty("#FFFFFF", "#222222", "#FFFF00");
        QTest::newRow("low contrast") << kitty("#404040", "#707070", "#505050");
        QTest::newRow("middle gray") << kitty("#777777", "#000000", "#808080");
        QTest::newRow("only a background") << QByteArray("background #FDF6E3\n");
    }

    void colorsOfOurOwnAreReadable()
    {
        QFETCH(QByteArray, data);
        const Theme theme = one(ThemeSource::Kitty, data);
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
            {C::PathBarText, C::PathBarBackground},
            {C::PathBarActiveText, C::PathBarActiveBackground},
            {C::PathBarActiveHost, C::PathBarActiveBackground},
            {C::ErrorText, C::PanelBackground},
            {C::TerminalSelectionText, C::TerminalSelectionBackground},
            {C::EditorText, C::EditorBackground},
            {C::EditorText, C::EditorCurrentLine},
            {C::EditorText, C::EditorSelection},
            {C::EditorLineNumberText, C::EditorLineNumberBackground},
        };
        for (size_t i = size_t(C::SyntaxComment); i <= size_t(C::SyntaxRegex); ++i)
            pairs.append({C(i), C::EditorBackground});
        for (const auto &[text, background] : std::as_const(pairs)) {
            const double contrast = contrastRatio(theme.color(text), theme.color(background));
            QVERIFY2(contrast >= 4.5, qPrintable(QStringLiteral("color %1 %2 on %3 %4: %5")
                                                     .arg(int(text))
                                                     .arg(theme.color(text).name())
                                                     .arg(int(background))
                                                     .arg(theme.color(background).name())
                                                     .arg(contrast)));
        }
        QVERIFY(contrastRatio(theme.color(C::RootText), theme.color(C::WindowBackground)) >= 3);
    }

    void filesWithoutColors()
    {
        for (const ThemeSourceInfo &info : themeSources()) {
            for (const QByteArray &data :
                 {QByteArray(), QByteArray("hello"), QByteArray("{}"), QByteArray("[]\n[x]\na=b\n"),
                  QByteArray("<plist/>"), QByteArray("bplist00"), QByteArray(100, '\0')}) {
                QString error;
                QVERIFY2(importThemes(info.source, data, QStringLiteral("x"), &error).isEmpty(),
                         qPrintable(info.name));
                QVERIFY(!error.isEmpty());
            }
        }
    }

    // Files come from the web. Broken ones may give wrong colors, but no more.
    void brokenFiles()
    {
        QList<std::pair<ThemeSource, QByteArray>> files = {
            {ThemeSource::ITerm2, QByteArray::fromBase64(binaryPlist)},
            {ThemeSource::WindowsTerminal, windowsTerminalScheme()},
            {ThemeSource::Alacritty, alacritty(true)},
            {ThemeSource::Alacritty, alacritty(false)},
        };
        QRandomGenerator random(1);
        QString error;
        for (const auto &[source, data] : std::as_const(files)) {
            for (qsizetype size = 0; size < data.size(); size += 7)
                importThemes(source, data.first(size), QStringLiteral("x"), &error);
            for (int i = 0; i < 1500; ++i) {
                QByteArray broken = data;
                // Every second one in the end of the file, where a binary
                // property list has its table.
                const qsizetype from = i % 2 ? std::max<qsizetype>(data.size() - 200, 0) : 0;
                for (int n = 0; n < 3; ++n)
                    broken[from + random.bounded(int(data.size() - from))] =
                        char(random.bounded(256));
                importThemes(source, broken, QStringLiteral("x"), &error);
            }
        }
        // Arrays in arrays.
        importThemes(ThemeSource::WezTerm, "a = " + QByteArray(100000, '['), QStringLiteral("x"),
                     &error);
        importThemes(ThemeSource::ITerm2, "<plist>" + QByteArray("<dict>").repeated(50000),
                     QStringLiteral("x"), &error);
    }
};

QTEST_MAIN(TestThemeImport)
#include "tst_themeimport.moc"
