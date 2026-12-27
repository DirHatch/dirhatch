// SPDX-License-Identifier: MPL-2.0

#include "theme.h"

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace dirhatch {

namespace {

constexpr const char *colorKeys[] = {
#define X(id, key) key,
    DIRHATCH_THEME_COLORS(X)
#undef X
};

QString tr(const char *text)
{
    return QCoreApplication::translate("Theme", text);
}

// top drawn over bottom with the given share, or with top's own alpha.
QColor mix(const QColor &top, const QColor &bottom, double share = 1)
{
    const double a = share * top.alphaF();
    const auto channel = [a](int t, int b) { return int(std::lround(t * a + b * (1 - a))); };
    return QColor(channel(top.red(), bottom.red()), channel(top.green(), bottom.green()),
                  channel(top.blue(), bottom.blue()));
}

// Work as root must stay visible in every theme: colors nobody could read
// are replaced.
void keepRootVisible(Theme *theme, const Theme &fallback, QStringList *warnings)
{
    constexpr double Readable = 3;
    const auto set = [theme](ThemeColor c, const QColor &value) {
        theme->colors[size_t(c)] = value;
    };
    const auto fits = [theme](const QColor &text) {
        return contrastRatio(text, theme->color(ThemeColor::WindowBackground)) >= Readable &&
               contrastRatio(text, theme->color(ThemeColor::PanelBackground)) >= Readable &&
               contrastRatio(text, theme->color(ThemeColor::PathBarBackground)) >= Readable &&
               contrastRatio(text, theme->color(ThemeColor::RootPathBarBackground)) >= Readable;
    };
    bool changed = false;
    if (contrastRatio(theme->color(ThemeColor::RootBackground),
                      theme->color(ThemeColor::RootBadgeText)) < Readable) {
        set(ThemeColor::RootBackground, fallback.color(ThemeColor::RootBackground));
        set(ThemeColor::RootBadgeText, fallback.color(ThemeColor::RootBadgeText));
        changed = true;
    }
    if (!fits(theme->color(ThemeColor::RootText))) {
        // The panel's own background under the path fits what is readable there.
        const QColor text = theme->color(ThemeColor::PanelText);
        set(ThemeColor::RootText, fallback.color(ThemeColor::RootText));
        if (!fits(theme->color(ThemeColor::RootText))) {
            set(ThemeColor::RootPathBarBackground, theme->color(ThemeColor::PanelBackground));
            if (!fits(theme->color(ThemeColor::RootText)))
                set(ThemeColor::RootText, text);
        }
        changed = true;
    }
    if (changed && warnings)
        warnings->append(tr("The root colors are too hard to read, so DirHatch changed them."));
}

Theme loadBuiltIn(const QString &id)
{
    QFile file(QStringLiteral(":/themes/%1.json").arg(id));
    Theme theme;
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        const QJsonObject colors = root.value(QLatin1String("colors")).toObject();
        theme.name = root.value(QLatin1String("name")).toString();
        theme.dark = root.value(QLatin1String("appearance")).toString() == QLatin1String("dark");
        for (size_t i = 0; i < theme.colors.size(); ++i)
            theme.colors[i] = QColor(colors.value(QLatin1String(colorKeys[i])).toString());
    }
    theme.id = id;
    return theme;
}

} // namespace

double contrastRatio(const QColor &a, const QColor &b)
{
    const auto luminance = [](const QColor &color) {
        const auto linear = [](double c) {
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) +
               0.0722 * linear(color.blueF());
    };
    const auto [low, high] = std::minmax({luminance(a), luminance(b)});
    return (high + 0.05) / (low + 0.05);
}

QPalette Theme::palette() const
{
    const QColor &window = color(ThemeColor::WindowBackground);
    const QColor &text = color(ThemeColor::WindowText);
    const QColor &muted = color(ThemeColor::WindowMutedText);
    const QColor &border = color(ThemeColor::WindowBorder);
    QPalette p;
    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, color(ThemeColor::PanelBackground));
    p.setColor(QPalette::AlternateBase, window);
    p.setColor(QPalette::Text, color(ThemeColor::PanelText));
    p.setColor(QPalette::PlaceholderText, color(ThemeColor::PanelMutedText));
    p.setColor(QPalette::Button, mix(text, window, 0.08));
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::BrightText, color(ThemeColor::ErrorText));
    p.setColor(QPalette::Light, mix(text, window, 0.15));
    p.setColor(QPalette::Midlight, mix(text, window, 0.1));
    p.setColor(QPalette::Mid, border);
    p.setColor(QPalette::Dark, border);
    p.setColor(QPalette::Highlight, color(ThemeColor::PanelCursorBackground));
    p.setColor(QPalette::HighlightedText, color(ThemeColor::PanelCursorText));
    p.setColor(QPalette::Accent, color(ThemeColor::WindowAccent));
    p.setColor(QPalette::Link, color(ThemeColor::WindowAccent));
    for (const QPalette::ColorRole role :
         {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, mix(muted, window, 0.6));
    return p;
}

QByteArray Theme::toJson() const
{
    // By hand: QJsonDocument sorts the keys, and the order here explains them.
    const auto quoted = [](const QString &text) {
        QString escaped;
        for (const QChar c : text) {
            if (c == u'"' || c == u'\\')
                escaped += u'\\';
            if (c.unicode() >= 0x20)
                escaped += c;
        }
        return QString(u'"' + escaped + u'"').toUtf8();
    };
    QByteArray json = "{\n  \"formatVersion\": " + QByteArray::number(FormatVersion) +
                      ",\n  \"name\": " + quoted(name) + ",\n  \"appearance\": \"" +
                      (dark ? "dark" : "light") + "\",\n  \"colors\": {\n";
    for (size_t i = 0; i < colors.size(); ++i) {
        json += QByteArray("    \"") + colorKeys[i] +
                "\": " + quoted(colors[i].name(QColor::HexRgb).toUpper()) +
                (i + 1 < colors.size() ? ",\n" : "\n");
    }
    return json + "  }\n}\n";
}

std::optional<Theme> Theme::fromJson(const QByteArray &input, QString *error, QStringList *warnings)
{
    const auto fail = [error](const QString &text) {
        if (error)
            *error = text;
        return std::nullopt;
    };
    // Some Windows editors start UTF-8 files with a byte order mark.
    const QByteArray json = input.startsWith("\xEF\xBB\xBF") ? input.mid(3) : input;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        const auto line =
            json.first(std::clamp<qsizetype>(parseError.offset, 0, json.size())).count('\n');
        return fail(tr("Line %1: %2").arg(line + 1).arg(parseError.errorString()));
    }
    if (!document.isObject())
        return fail(tr("The file must contain one JSON object."));
    const QJsonObject root = document.object();

    const int version = root.value(QLatin1String("formatVersion")).toInt();
    if (version > FormatVersion)
        return fail(tr("The theme needs a newer version of DirHatch."));
    if (version != FormatVersion)
        return fail(tr("\"formatVersion\" must be %1.").arg(FormatVersion));
    const QString appearance = root.value(QLatin1String("appearance")).toString();
    if (appearance != QLatin1String("dark") && appearance != QLatin1String("light"))
        return fail(tr("\"appearance\" must be \"dark\" or \"light\"."));
    const QJsonValue colorsValue = root.value(QLatin1String("colors"));
    if (!colorsValue.isObject() && !colorsValue.isUndefined())
        return fail(tr("\"colors\" must be a JSON object."));

    const Theme &fallback = builtIn(appearance == QLatin1String("dark"));
    Theme theme = fallback;
    theme.id.clear();
    theme.name = root.value(QLatin1String("name")).toString().simplified().left(80);

    static const QHash<QString, size_t> indexes = [] {
        QHash<QString, size_t> map;
        for (size_t i = 0; i < std::size(colorKeys); ++i)
            map.insert(QLatin1String(colorKeys[i]), i);
        return map;
    }();
    static const QRegularExpression hex(QStringLiteral("^#[0-9A-Fa-f]{6}\\z"));
    const QJsonObject colors = colorsValue.toObject();
    for (auto it = colors.begin(); it != colors.end(); ++it) {
        const auto index = indexes.constFind(it.key());
        if (index == indexes.cend()) {
            if (warnings)
                warnings->append(tr("There is no color named \"%1\".").arg(it.key().left(80)));
            continue;
        }
        const QString value = it.value().toString();
        if (!hex.match(value).hasMatch()) {
            if (warnings)
                warnings->append(tr("\"%1\" must be a color like \"#0E1A2A\".").arg(it.key()));
            continue;
        }
        theme.colors[*index] = QColor(value);
    }
    keepRootVisible(&theme, fallback, warnings);
    return theme;
}

const Theme &Theme::builtIn(bool dark)
{
    return builtIns().at(dark ? 0 : 1);
}

const QList<Theme> &Theme::builtIns()
{
    static const QList<Theme> themes = {
        loadBuiltIn(QStringLiteral("dirhatch-dark")),
        loadBuiltIn(QStringLiteral("dirhatch-light")),
        loadBuiltIn(QStringLiteral("matrix")),
        loadBuiltIn(QStringLiteral("swordfish")),
    };
    return themes;
}

Theme Theme::system(const QPalette &p)
{
    const QColor window = mix(p.color(QPalette::Active, QPalette::Window), Qt::white);
    const QColor windowText = mix(p.color(QPalette::Active, QPalette::WindowText), window);
    const QColor base = mix(p.color(QPalette::Active, QPalette::Base), window);
    const QColor text = mix(p.color(QPalette::Active, QPalette::Text), base);
    const QColor highlight = mix(p.color(QPalette::Active, QPalette::Highlight), base);
    const QColor highlightedText =
        mix(p.color(QPalette::Active, QPalette::HighlightedText), highlight);
    const QColor muted = mix(text, base, 0.65);
    const bool dark = base.lightness() < 128;

    // The terminal's 16 colors and the root colors are the built-in theme's.
    Theme theme = builtIn(dark);
    theme.id = QStringLiteral("system");
    theme.name = tr("System Colors");
    theme.systemIcons = true;
    const auto set = [&theme](ThemeColor c, const QColor &value) {
        theme.colors[size_t(c)] = value;
    };
    set(ThemeColor::WindowBackground, window);
    set(ThemeColor::WindowText, windowText);
    set(ThemeColor::WindowMutedText, mix(windowText, window, 0.7));
    set(ThemeColor::WindowBorder, mix(windowText, window, 0.2));
    set(ThemeColor::WindowAccent, windowText);
    set(ThemeColor::PanelBackground, base);
    set(ThemeColor::PanelText, text);
    set(ThemeColor::PanelMutedText, muted);
    set(ThemeColor::PanelFolderIcon, muted);
    set(ThemeColor::PanelFileIcon, muted);
    set(ThemeColor::PanelCursorBackground, highlight);
    set(ThemeColor::PanelCursorText, highlightedText);
    set(ThemeColor::PanelCursorInactiveBackground, mix(text, base, 0.17));
    set(ThemeColor::PanelMarkedText, mix(p.color(QPalette::Active, QPalette::Link), base));
    set(ThemeColor::PanelMarkedCursorStripe, highlightedText);
    set(ThemeColor::PathBarBackground, window);
    set(ThemeColor::PathBarText, windowText);
    set(ThemeColor::PathBarHost, windowText);
    set(ThemeColor::PathBarActiveBackground, highlight);
    set(ThemeColor::PathBarActiveText, highlightedText);
    set(ThemeColor::PathBarActiveHost, highlightedText);
    set(ThemeColor::TerminalBackground, base);
    set(ThemeColor::TerminalText, text);
    set(ThemeColor::TerminalCursor, text);
    set(ThemeColor::TerminalSelectionBackground, highlight);
    set(ThemeColor::TerminalSelectionText, highlightedText);
    set(ThemeColor::EditorBackground, base);
    set(ThemeColor::EditorText, text);
    set(ThemeColor::EditorLineNumberBackground, window);
    set(ThemeColor::EditorLineNumberText, muted);
    set(ThemeColor::EditorCurrentLine, mix(text, base, dark ? 0.07 : 0.05));
    set(ThemeColor::EditorSelection, mix(highlight, base, 0.43));
    // Close to the default light and dark themes of common code editors.
    set(ThemeColor::SyntaxComment, dark ? 0x6A9955 : 0x008000);
    set(ThemeColor::SyntaxString, dark ? 0xCE9178 : 0xA31515);
    set(ThemeColor::SyntaxNumber, dark ? 0xB5CEA8 : 0x098658);
    set(ThemeColor::SyntaxKeyword, dark ? 0x569CD6 : 0x0000FF);
    set(ThemeColor::SyntaxType, dark ? 0x4EC9B0 : 0x267F99);
    set(ThemeColor::SyntaxPreprocessor, dark ? 0xC586C0 : 0xAF00DB);
    set(ThemeColor::SyntaxError, dark ? 0xF44747 : 0xCD3131);
    set(ThemeColor::SyntaxTag, dark ? 0x569CD6 : 0x800000);
    set(ThemeColor::SyntaxAttribute, dark ? 0x9CDCFE : 0xE50000);
    set(ThemeColor::SyntaxHeading, dark ? 0x569CD6 : 0x0451A5);
    set(ThemeColor::SyntaxAdded, dark ? 0x81B88B : 0x587C0C);
    set(ThemeColor::SyntaxDeleted, dark ? 0xF14C4C : 0xAD0707);
    set(ThemeColor::SyntaxVariable, dark ? 0x9CDCFE : 0x001080);
    set(ThemeColor::SyntaxRegex, dark ? 0xD7BA7D : 0x811F3F);
    keepRootVisible(&theme, builtIn(dark), nullptr);
    return theme;
}

} // namespace dirhatch
