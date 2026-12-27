// SPDX-License-Identifier: MPL-2.0

#include "themeimport.h"

#include <QColorSpace>
#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QUrl>
#include <QVariant>
#include <QXmlStreamReader>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <bit>
#include <optional>

namespace dirhatch {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("ThemeImport", text);
}

// The colors of one theme in another program. Those it does not have are
// invalid.
struct Imported
{
    QString name;
    QColor background;
    QColor text;
    QColor cursor;
    QColor selectionBackground;
    QColor selectionText;
    std::array<QColor, 16> ansi;
    // Only file managers have these.
    QColor rowBackground;
    QColor rowText;
    QColor inactiveRowBackground;
    QColor markedText;
    QColor markedRowText;
    QColor pathBackground;
    QColor pathText;
    QColor activePathBackground;
    QColor activePathText;

    bool isEmpty() const
    {
        return !background.isValid() && !text.isValid() && !rowBackground.isValid() &&
               std::none_of(ansi.begin(), ansi.end(), [](const QColor &c) { return c.isValid(); });
    }
};

// ---------------------------------------------------------------- Colors

// The 16 colors of a PC's text screen, for programs that only number them.
constexpr std::array<QRgb, 16> pcColors = {
    0x000000, 0xAA0000, 0x00AA00, 0xAA5500, 0x0000AA, 0xAA00AA, 0x00AAAA, 0xAAAAAA,
    0x555555, 0xFF5555, 0x55FF55, 0xFFFF55, 0x5555FF, 0xFF55FF, 0x55FFFF, 0xFFFFFF};

// One of the 256 colors of terminals: 16 named ones, a cube, and grays.
QColor indexedColor(int index)
{
    if (index < 0 || index > 255)
        return {};
    if (index < 16)
        return QColor(pcColors[size_t(index)]);
    if (index >= 232) {
        const int gray = 8 + 10 * (index - 232);
        return QColor(gray, gray, gray);
    }
    const auto level = [](int n) { return n ? 55 + 40 * n : 0; };
    index -= 16;
    return QColor(level(index / 36), level(index / 6 % 6), level(index % 6));
}

// Windows programs store blue, green, red. Numbers outside 24 bits mean a
// color of the system.
QColor windowsColor(qint64 value)
{
    if (value < 0 || value > 0xFFFFFF)
        return {};
    return QColor(int(value & 0xFF), int(value >> 8 & 0xFF), int(value >> 16 & 0xFF));
}

QColor windowsColor(const QString &text)
{
    bool ok = false;
    const qint64 value = text.trimmed().toLongLong(&ok);
    return ok ? windowsColor(value) : QColor();
}

// "#1E1E2E", "1e1e2e", "0x1e1e2e", "#abc", "30,30,46", "rgb(30,30,46)",
// "rgb:1e/1e/2e", or a name such as "white".
QColor parseColor(const QString &input)
{
    QString text = input.trimmed();
    static const QRegularExpression hex(QStringLiteral("^(?:#|0[xX])?([0-9A-Fa-f]{6})\\z"));
    if (const auto match = hex.match(text); match.hasMatch())
        return QColor(QRgb(match.captured(1).toUInt(nullptr, 16)));
    static const QRegularExpression decimal(QStringLiteral(
        "^(?:rgb\\()?\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})\\s*,\\s*(\\d{1,3})\\s*\\)?\\z"));
    if (const auto match = decimal.match(text); match.hasMatch()) {
        const int r = match.captured(1).toInt();
        const int g = match.captured(2).toInt();
        const int b = match.captured(3).toInt();
        return r < 256 && g < 256 && b < 256 ? QColor(r, g, b) : QColor();
    }
    static const QRegularExpression x11(
        QStringLiteral("^rgb:([0-9A-Fa-f]{2})[0-9A-Fa-f]{0,2}/([0-9A-Fa-f]{2})[0-9A-Fa-f]{0,2}/"
                       "([0-9A-Fa-f]{2})[0-9A-Fa-f]{0,2}\\z"));
    if (const auto match = x11.match(text); match.hasMatch())
        text = u'#' + match.captured(1) + match.captured(2) + match.captured(3);
    const QColor color = QColor::fromString(text);
    // "transparent" is a name too.
    return color.isValid() && color.alpha() == 255 ? color.toRgb() : QColor();
}

// ----------------------------------------------------------------- Files

QString decoded(const QByteArray &data)
{
    // Exports of the Windows registry are UTF-16.
    const auto encoding = QStringConverter::encodingForData(data);
    return QStringDecoder(encoding.value_or(QStringConverter::Utf8)).decode(data);
}

// The sections of an INI file and similar formats, in the file's order.
struct Section
{
    QString name;
    QMap<QString, QString> values;

    QString value(const char *key) const { return values.value(QLatin1String(key)); }
    QColor color(const char *key) const { return parseColor(value(key)); }
};

QList<Section> readIni(const QString &text)
{
    QList<Section> sections{{}};
    for (const QString &raw : text.split(u'\n')) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(u'#') || line.startsWith(u';'))
            continue;
        if (line.startsWith(u'[') && line.endsWith(u']')) {
            sections.append({line.mid(1, line.size() - 2), {}});
            continue;
        }
        const qsizetype equals = line.indexOf(u'=');
        if (equals > 0)
            sections.last().values.insert(line.first(equals).trimmed(),
                                          line.mid(equals + 1).trimmed());
    }
    return sections;
}

Section findSection(const QList<Section> &sections, const char *name)
{
    for (const Section &section : sections) {
        if (section.name.compare(QLatin1String(name), Qt::CaseInsensitive) == 0)
            return section;
    }
    return {};
}

// Reads the part of TOML that color themes use. Names of tables and keys are
// joined with dots, and the values of an array get numbers:
// "colors.ansi.0". Values are text.
class TomlReader
{
public:
    explicit TomlReader(const QString &text)
        : m_text(text)
    {
        QString table;
        while (skip(true)) {
            if (m_text[m_at] == u'[') {
                while (m_at < m_text.size() && m_text[m_at] == u'[')
                    ++m_at;
                table = key();
                nextLine();
            } else if (!pair(table, 0)) {
                nextLine();
            }
        }
    }

    const QMap<QString, QString> &values() const { return m_values; }

private:
    // Skips spaces and comments. False at the end of the text.
    bool skip(bool lines)
    {
        while (m_at < m_text.size()) {
            const QChar c = m_text[m_at];
            if (c == u'#')
                m_at = lineEnd();
            else if (c.isSpace() && (lines || c != u'\n'))
                ++m_at;
            else
                return true;
        }
        return false;
    }
    qsizetype lineEnd() const
    {
        const qsizetype end = m_text.indexOf(u'\n', m_at);
        return end < 0 ? m_text.size() : end;
    }
    void nextLine() { m_at = std::min(lineEnd() + 1, m_text.size()); }
    bool at(QChar c) const { return m_at < m_text.size() && m_text[m_at] == c; }

    QString quoted()
    {
        const QChar quote = m_text[m_at++];
        const qsizetype start = m_at;
        while (m_at < m_text.size() && m_text[m_at] != quote && m_text[m_at] != u'\n')
            ++m_at;
        const QString text = m_text.sliced(start, m_at - start);
        if (at(quote))
            ++m_at;
        return text;
    }

    QString key()
    {
        QString name;
        while (skip(false)) {
            const QChar c = m_text[m_at];
            if (c == u'"' || c == u'\'') {
                name += quoted();
            } else if (c.isLetterOrNumber() || c == u'_' || c == u'-' || c == u'.') {
                name += c;
                ++m_at;
            } else {
                break;
            }
        }
        return name;
    }

    bool pair(const QString &prefix, int depth)
    {
        const QString name = key();
        if (name.isEmpty() || !skip(false) || !at(u'='))
            return false;
        ++m_at;
        return value(prefix.isEmpty() ? name : prefix + u'.' + name, depth);
    }

    bool value(const QString &name, int depth)
    {
        if (depth > 8 || !skip(false))
            return false;
        const QChar c = m_text[m_at];
        if (c == u'"' || c == u'\'') {
            m_values.insert(name, quoted());
            return true;
        }
        if (c == u'[' || c == u'{') {
            const QChar end = c == u'[' ? u']' : u'}';
            ++m_at;
            for (int i = 0; skip(true); ++i) {
                if (at(end)) {
                    ++m_at;
                    return true;
                }
                if (!(c == u'[' ? value(name + u'.' + QString::number(i), depth + 1)
                                : pair(name, depth + 1)))
                    return false;
                if (skip(true) && at(u','))
                    ++m_at;
            }
            return false;
        }
        const qsizetype start = m_at;
        while (m_at < m_text.size() && !QStringLiteral(",]}#\n").contains(m_text[m_at]))
            ++m_at;
        m_values.insert(name, m_text.sliced(start, m_at - start).trimmed());
        return m_at > start;
    }

    QString m_text;
    qsizetype m_at = 0;
    QMap<QString, QString> m_values;
};

// Windows Terminal allows comments and a comma after the last value.
QByteArray plainJson(const QByteArray &data)
{
    QByteArray json;
    json.reserve(data.size());
    for (qsizetype i = data.startsWith("\xEF\xBB\xBF") ? 3 : 0; i < data.size(); ++i) {
        const char c = data[i];
        const char next = i + 1 < data.size() ? data[i + 1] : '\0';
        if (c == '"') {
            const qsizetype start = i++;
            while (i < data.size() && data[i] != '"')
                i += data[i] == '\\' ? 2 : 1;
            json += data.mid(start, i - start + 1);
        } else if (c == '/' && next == '/') {
            while (i + 1 < data.size() && data[i + 1] != '\n')
                ++i;
        } else if (c == '/' && next == '*') {
            const qsizetype end = data.indexOf("*/", i + 2);
            i = end < 0 ? data.size() : end + 1;
        } else {
            if (c == ']' || c == '}') {
                qsizetype last = json.size() - 1;
                while (last >= 0 && QByteArrayView(" \t\r\n").contains(json[last]))
                    --last;
                if (last >= 0 && json[last] == ',')
                    json.remove(last, 1);
            }
            json += c;
        }
    }
    return json;
}

// Apple's binary property lists. Only what a color theme has: dictionaries,
// arrays, texts, and numbers. The file comes from anywhere, so every offset
// is checked.
class BinaryPlist
{
public:
    explicit BinaryPlist(const QByteArray &data)
        : m_data(data)
    {}

    QVariant read()
    {
        // "bplist00" and the trailer at the end.
        if (m_data.size() < 40)
            return {};
        const qsizetype trailer = m_data.size() - 32;
        m_offsetSize = quint8(m_data[trailer + 6]);
        m_refSize = quint8(m_data[trailer + 7]);
        m_count = number(trailer + 8, 8);
        const quint64 top = number(trailer + 16, 8);
        m_table = number(trailer + 24, 8);
        const quint64 size = quint64(trailer);
        if (m_offsetSize < 1 || m_offsetSize > 8 || m_refSize < 1 || m_refSize > 8 ||
            m_count > size || m_table > size || m_count * m_offsetSize > size - m_table)
            return {};
        return object(top, 0);
    }

private:
    quint64 number(qsizetype at, int size) const
    {
        if (at < 0 || size > m_data.size() || at > m_data.size() - size)
            return 0;
        quint64 value = 0;
        for (int i = 0; i < size; ++i)
            value = value << 8 | quint8(m_data[at + i]);
        return value;
    }

    QVariant object(quint64 index, int depth)
    {
        // Objects can point at each other: limit the depth and the number.
        if (index >= m_count || depth > 8 || ++m_read > 20000)
            return {};
        const quint64 offset =
            number(qsizetype(m_table + index * quint64(m_offsetSize)), m_offsetSize);
        if (offset >= quint64(m_data.size()))
            return {};
        qsizetype at = qsizetype(offset);
        const int type = quint8(m_data[at]) >> 4;
        const int info = quint8(m_data[at]) & 0xF;
        ++at;
        if (type == 0)
            return info == 9;
        if (type == 1 && info <= 3)
            return qlonglong(number(at, 1 << info));
        if (type == 2 && info == 2)
            return double(std::bit_cast<float>(quint32(number(at, 4))));
        if (type == 2 && info == 3)
            return std::bit_cast<double>(number(at, 8));

        // The rest has a length, in a number of its own if it is long.
        quint64 length = quint64(info);
        if (info == 0xF) {
            if (at >= m_data.size() || quint8(m_data[at]) >> 4 != 1)
                return {};
            const int bytes = 1 << std::min(quint8(m_data[at]) & 0xF, 3);
            length = number(at + 1, bytes);
            at += 1 + bytes;
        }
        const quint64 left = quint64(std::max<qsizetype>(m_data.size() - at, 0));
        if (length > left)
            return {};
        if (type == 5)
            return QString::fromLatin1(m_data.sliced(at, qsizetype(length)));
        if (type == 6 && length * 2 <= left) {
            QString text;
            for (quint64 i = 0; i < length; ++i)
                text += QChar(char16_t(number(at + qsizetype(i * 2), 2)));
            return text;
        }
        const quint64 refs = length * quint64(m_refSize);
        const auto ref = [&](quint64 i) {
            return number(at + qsizetype(i * quint64(m_refSize)), m_refSize);
        };
        if (type == 0xA && refs <= left) {
            QVariantList list;
            for (quint64 i = 0; i < length; ++i)
                list.append(object(ref(i), depth + 1));
            return list;
        }
        if (type == 0xD && refs * 2 <= left) {
            QVariantMap map;
            for (quint64 i = 0; i < length; ++i)
                map.insert(object(ref(i), depth + 1).toString(),
                           object(ref(length + i), depth + 1));
            return map;
        }
        return {};
    }

    QByteArray m_data;
    int m_offsetSize = 0;
    int m_refSize = 0;
    quint64 m_count = 0;
    quint64 m_table = 0;
    int m_read = 0;
};

QVariant readXmlPlist(QXmlStreamReader &xml, int depth)
{
    // At the start of a value.
    if (depth > 8) {
        xml.raiseError(QStringLiteral("too deep"));
        return {};
    }
    if (xml.name() == u"dict") {
        QVariantMap map;
        QString key;
        while (xml.readNextStartElement()) {
            if (xml.name() == u"key")
                key = xml.readElementText();
            else
                map.insert(key, readXmlPlist(xml, depth + 1));
        }
        return map;
    }
    if (xml.name() == u"real" || xml.name() == u"integer")
        return xml.readElementText().toDouble();
    if (xml.name() == u"string")
        return xml.readElementText();
    const QVariant value = xml.name() == u"true";
    xml.skipCurrentElement();
    return value;
}

// -------------------------------------------------------------- Programs

QList<Imported> readITerm2(const QByteArray &data)
{
    QVariantMap root;
    if (data.startsWith("bplist")) {
        root = BinaryPlist(data).read().toMap();
    } else {
        QXmlStreamReader xml(data);
        if (xml.readNextStartElement() && xml.name() == u"plist" && xml.readNextStartElement())
            root = readXmlPlist(xml, 0).toMap();
    }
    const auto color = [&root](const QString &key) -> QColor {
        const QVariantMap parts = root.value(key).toMap();
        if (parts.isEmpty())
            return {};
        const auto part = [&parts](const char *name) {
            // Colors outside sRGB have parts below 0 or above 1.
            return float(std::clamp(parts.value(QLatin1String(name)).toDouble(), 0.0, 1.0));
        };
        const QColor value = QColor::fromRgbF(part("Red Component"), part("Green Component"),
                                              part("Blue Component"));
        if (parts.value(QStringLiteral("Color Space")).toString() != QLatin1String("P3"))
            return value.toRgb();
        static const QColorTransform toSRgb =
            QColorSpace(QColorSpace::DisplayP3).transformationToColorSpace(QColorSpace::SRgb);
        return QColor(toSRgb.map(value).rgb());
    };
    // Newer versions can have colors for light and for dark in one file.
    QList<Imported> themes;
    const bool both = root.contains(QStringLiteral("Background Color (Dark)"));
    for (const QString &suffix :
         both ? QStringList{QStringLiteral(" (Light)"), QStringLiteral(" (Dark)")}
              : QStringList{QString()}) {
        Imported theme;
        theme.background = color(QStringLiteral("Background Color") + suffix);
        theme.text = color(QStringLiteral("Foreground Color") + suffix);
        theme.cursor = color(QStringLiteral("Cursor Color") + suffix);
        theme.selectionBackground = color(QStringLiteral("Selection Color") + suffix);
        theme.selectionText = color(QStringLiteral("Selected Text Color") + suffix);
        for (size_t i = 0; i < 16; ++i)
            theme.ansi[i] = color(QStringLiteral("Ansi %1 Color").arg(i) + suffix);
        themes.append(theme);
    }
    return themes;
}

QList<Imported> readWindowsTerminal(const QByteArray &data)
{
    // A single color scheme, or the settings with all of them.
    const QJsonDocument document = QJsonDocument::fromJson(plainJson(data));
    QJsonArray schemes = document.object().value(QLatin1String("schemes")).toArray();
    if (schemes.isEmpty())
        schemes = document.isArray() ? document.array() : QJsonArray{document.object()};
    static constexpr const char *names[] = {
        "black",      "red",          "green",       "yellow",     "blue",        "purple",
        "cyan",       "white",        "brightBlack", "brightRed",  "brightGreen", "brightYellow",
        "brightBlue", "brightPurple", "brightCyan",  "brightWhite"};
    QList<Imported> themes;
    for (const QJsonValue &value : std::as_const(schemes)) {
        const QJsonObject scheme = value.toObject();
        const auto color = [&scheme](const char *key) {
            return parseColor(scheme.value(QLatin1String(key)).toString());
        };
        Imported theme;
        theme.name = scheme.value(QLatin1String("name")).toString();
        theme.background = color("background");
        theme.text = color("foreground");
        theme.cursor = color("cursorColor");
        theme.selectionBackground = color("selectionBackground");
        for (size_t i = 0; i < 16; ++i)
            theme.ansi[i] = color(names[i]);
        themes.append(theme);
    }
    return themes;
}

QList<Imported> readPutty(const QByteArray &data)
{
    QList<Imported> themes;
    for (const Section &section : readIni(decoded(data))) {
        if (!section.name.contains(QLatin1String("\\Sessions\\"), Qt::CaseInsensitive))
            continue;
        const auto color = [&section](int number) {
            QString value = section.values.value(QStringLiteral("\"Colour%1\"").arg(number));
            return parseColor(value.remove(u'"'));
        };
        Imported theme;
        theme.name = QUrl::fromPercentEncoding(
            section.name.sliced(section.name.lastIndexOf(u'\\') + 1).toUtf8());
        theme.text = color(0);
        theme.background = color(2);
        theme.cursor = color(5);
        // Each color is followed by its bold one.
        for (int i = 0; i < 8; ++i) {
            theme.ansi[size_t(i)] = color(6 + 2 * i);
            theme.ansi[size_t(i + 8)] = color(7 + 2 * i);
        }
        themes.append(theme);
    }
    return themes;
}

QList<Imported> readGnomeTerminal(const QByteArray &data)
{
    static const QRegularExpression quoted(QStringLiteral("'([^']*)'"));
    QList<Imported> themes;
    for (const Section &section : readIni(decoded(data))) {
        const auto text = [&section](const char *key) {
            return quoted.match(section.value(key)).captured(1);
        };
        Imported theme;
        theme.name = text("visible-name");
        theme.background = parseColor(text("background-color"));
        theme.text = parseColor(text("foreground-color"));
        if (section.value("cursor-colors-set") == QLatin1String("true"))
            theme.cursor = parseColor(text("cursor-background-color"));
        if (section.value("highlight-colors-set") == QLatin1String("true")) {
            theme.selectionBackground = parseColor(text("highlight-background-color"));
            theme.selectionText = parseColor(text("highlight-foreground-color"));
        }
        auto palette = quoted.globalMatch(section.value("palette"));
        for (size_t i = 0; i < 16 && palette.hasNext(); ++i)
            theme.ansi[i] = parseColor(palette.next().captured(1));
        themes.append(theme);
    }
    return themes;
}

QList<Imported> readKonsole(const QByteArray &data)
{
    const QList<Section> sections = readIni(decoded(data));
    const auto color = [&sections](const QString &name) {
        return findSection(sections, name.toLatin1().constData()).color("Color");
    };
    Imported theme;
    theme.name = findSection(sections, "General").value("Description");
    theme.background = color(QStringLiteral("Background"));
    theme.text = color(QStringLiteral("Foreground"));
    for (size_t i = 0; i < 8; ++i) {
        theme.ansi[i] = color(QStringLiteral("Color%1").arg(i));
        theme.ansi[i + 8] = color(QStringLiteral("Color%1Intense").arg(i));
    }
    return {theme};
}

QList<Imported> readXfceTerminal(const QByteArray &data)
{
    const QList<Section> sections = readIni(decoded(data));
    // A color scheme, or the settings of older versions.
    Section scheme = findSection(sections, "Scheme");
    if (scheme.values.isEmpty())
        scheme = findSection(sections, "Configuration");
    Imported theme;
    theme.name = scheme.value("Name");
    theme.background = scheme.color("ColorBackground");
    theme.text = scheme.color("ColorForeground");
    theme.cursor = scheme.color("ColorCursor");
    theme.selectionBackground = scheme.color("ColorSelectionBackground");
    theme.selectionText = scheme.color("ColorSelection");
    const QStringList palette = scheme.value("ColorPalette").split(u';');
    for (size_t i = 0; i < 16 && qsizetype(i) < palette.size(); ++i)
        theme.ansi[i] = parseColor(palette[qsizetype(i)]);
    return {theme};
}

QList<Imported> readAlacritty(const QByteArray &data)
{
    const TomlReader toml(decoded(data));
    const auto color = [&toml](const char *key) {
        return parseColor(toml.values().value(QStringLiteral("colors.") + QLatin1String(key)));
    };
    static constexpr const char *names[] = {"black", "red",     "green", "yellow",
                                            "blue",  "magenta", "cyan",  "white"};
    Imported theme;
    theme.background = color("primary.background");
    theme.text = color("primary.foreground");
    theme.cursor = color("cursor.cursor");
    theme.selectionBackground = color("selection.background");
    theme.selectionText = color("selection.text");
    for (size_t i = 0; i < 8; ++i) {
        theme.ansi[i] = color(QByteArray("normal.").append(names[i]).constData());
        theme.ansi[i + 8] = color(QByteArray("bright.").append(names[i]).constData());
    }
    return {theme};
}

QList<Imported> readWezTerm(const QByteArray &data)
{
    const TomlReader toml(decoded(data));
    const auto color = [&toml](const QString &key) {
        return parseColor(toml.values().value(QStringLiteral("colors.") + key));
    };
    Imported theme;
    theme.name = toml.values().value(QStringLiteral("metadata.name"));
    theme.background = color(QStringLiteral("background"));
    theme.text = color(QStringLiteral("foreground"));
    theme.cursor = color(QStringLiteral("cursor_bg"));
    theme.selectionBackground = color(QStringLiteral("selection_bg"));
    theme.selectionText = color(QStringLiteral("selection_fg"));
    for (size_t i = 0; i < 8; ++i) {
        theme.ansi[i] = color(QStringLiteral("ansi.%1").arg(i));
        theme.ansi[i + 8] = color(QStringLiteral("brights.%1").arg(i));
    }
    return {theme};
}

QList<Imported> readKitty(const QByteArray &data)
{
    QHash<QString, QString> values;
    static const QRegularExpression pair(QStringLiteral("^(\\w+)\\s+(\\S+)"));
    for (const QString &line : decoded(data).split(u'\n')) {
        if (const auto match = pair.match(line.trimmed()); match.hasMatch())
            values.insert(match.captured(1), match.captured(2));
    }
    const auto color = [&values](const QString &key) { return parseColor(values.value(key)); };
    Imported theme;
    // Kitty's own themes have their name in a comment.
    static const QRegularExpression name(QStringLiteral("^##\\s*name:\\s*(.+?)\\s*$"),
                                         QRegularExpression::MultilineOption);
    theme.name = name.match(decoded(data)).captured(1);
    theme.background = color(QStringLiteral("background"));
    theme.text = color(QStringLiteral("foreground"));
    theme.cursor = color(QStringLiteral("cursor"));
    theme.selectionBackground = color(QStringLiteral("selection_background"));
    theme.selectionText = color(QStringLiteral("selection_foreground"));
    for (size_t i = 0; i < 16; ++i)
        theme.ansi[i] = color(QStringLiteral("color%1").arg(i));
    return {theme};
}

QList<Imported> readGhostty(const QByteArray &data)
{
    Imported theme;
    for (const QString &line : decoded(data).split(u'\n')) {
        const qsizetype equals = line.indexOf(u'=');
        if (equals < 0)
            continue;
        const QString key = line.first(equals).trimmed();
        const QString value = line.mid(equals + 1).trimmed();
        if (key == QLatin1String("background"))
            theme.background = parseColor(value);
        else if (key == QLatin1String("foreground"))
            theme.text = parseColor(value);
        else if (key == QLatin1String("cursor-color"))
            theme.cursor = parseColor(value);
        else if (key == QLatin1String("selection-background"))
            theme.selectionBackground = parseColor(value);
        else if (key == QLatin1String("selection-foreground"))
            theme.selectionText = parseColor(value);
        else if (key == QLatin1String("palette")) {
            // "palette = 4=#89b4fa"
            const qsizetype split = value.indexOf(u'=');
            bool ok = false;
            const uint index = value.first(std::max<qsizetype>(split, 0)).trimmed().toUInt(&ok);
            if (ok && index < 16)
                theme.ansi[index] = parseColor(value.mid(split + 1));
        }
    }
    return {theme};
}

QList<Imported> readXResources(const QByteArray &data)
{
    // "*.color4: #89b4fa", "URxvt*background: black", and names defined with
    // "#define blue #89b4fa".
    QHash<QString, QString> values;
    QHash<QString, QString> defines;
    static const QRegularExpression define(QStringLiteral("^#define\\s+(\\S+)\\s+(\\S+)"));
    static const QRegularExpression resource(QStringLiteral("^[^!#:]*?(\\w+)\\s*:\\s*(\\S+)"));
    for (const QString &line : decoded(data).split(u'\n')) {
        if (const auto match = define.match(line.trimmed()); match.hasMatch())
            defines.insert(match.captured(1), match.captured(2));
        else if (const auto entry = resource.match(line.trimmed()); entry.hasMatch())
            values.insert(entry.captured(1).toLower(), entry.captured(2));
    }
    const auto color = [&](const QString &key) {
        const QString value = values.value(key);
        return parseColor(defines.value(value, value));
    };
    Imported theme;
    theme.background = color(QStringLiteral("background"));
    theme.text = color(QStringLiteral("foreground"));
    theme.cursor = color(QStringLiteral("cursorcolor"));
    theme.selectionBackground = color(QStringLiteral("highlightcolor"));
    theme.selectionText = color(QStringLiteral("highlighttextcolor"));
    for (size_t i = 0; i < 16; ++i)
        theme.ansi[i] = color(QStringLiteral("color%1").arg(i));
    return {theme};
}

// Colors that a program for Windows takes from the system.
void addSystemColors(Imported *theme, bool dark)
{
    if (theme->isEmpty())
        return;
    const Theme &builtIn = Theme::builtIn(dark);
    if (!theme->background.isValid())
        theme->background = dark ? builtIn.color(ThemeColor::PanelBackground) : QColor(Qt::white);
    if (!theme->text.isValid())
        theme->text = dark ? builtIn.color(ThemeColor::PanelText) : QColor(Qt::black);
}

QList<Imported> readTotalCommander(const QByteArray &data)
{
    const QList<Section> sections = readIni(decoded(data));
    QList<Imported> themes;
    for (const bool dark : {false, true}) {
        const Section section = findSection(sections, dark ? "ColorsDark" : "Colors");
        const auto color = [&section](const char *key) { return windowsColor(section.value(key)); };
        Imported theme;
        theme.name = dark ? tr("Total Commander Dark") : tr("Total Commander");
        theme.background = color("BackColor");
        theme.text = color("ForeColor");
        theme.markedText = color("MarkColor");
        theme.rowBackground = color("CursorColor");
        theme.rowText = color("CursorText");
        addSystemColors(&theme, dark);
        themes.append(theme);
    }
    return themes;
}

QList<Imported> readDoubleCommander(const QByteArray &data)
{
    QList<Imported> themes;
    const QJsonArray styles =
        QJsonDocument::fromJson(data).object().value(QLatin1String("Styles")).toArray();
    for (const QJsonValue &style : styles) {
        const auto color = [&style](const char *group, const char *key) -> QColor {
            const QJsonValue value = style[QLatin1String(group)][QLatin1String(key)];
            return value.isDouble() ? windowsColor(value.toInteger(-1)) : QColor();
        };
        const bool dark = style[QLatin1String("Name")].toString() == QLatin1String("Dark");
        Imported theme;
        theme.name = dark ? tr("Double Commander Dark") : tr("Double Commander Light");
        theme.background = color("FilePanel", "BackColor");
        theme.text = color("FilePanel", "ForeColor");
        theme.markedText = color("FilePanel", "MarkColor");
        theme.rowBackground = color("FilePanel", "CursorColor");
        theme.rowText = color("FilePanel", "CursorText");
        theme.inactiveRowBackground = color("FilePanel", "InactiveCursorColor");
        theme.activePathBackground = color("Path", "ActiveColor");
        theme.activePathText = color("Path", "ActiveFontColor");
        theme.pathBackground = color("Path", "InactiveColor");
        theme.pathText = color("Path", "InactiveFontColor");
        addSystemColors(&theme, dark);
        themes.append(theme);
    }
    return themes;
}

QList<Imported> readFarManager(const QByteArray &data)
{
    // Name of the object: background and text.
    QHash<QString, std::pair<QColor, QColor>> objects;
    QXmlStreamReader xml(data);
    while (!xml.atEnd()) {
        if (xml.readNext() != QXmlStreamReader::StartElement || xml.name() != u"object")
            continue;
        const QXmlStreamAttributes attributes = xml.attributes();
        const QStringView flags = attributes.value(QLatin1String("flags"));
        const auto color = [&](const char *key, const char *indexFlag, const char *oldFlag) {
            bool ok = false;
            const QString text = attributes.value(QLatin1String(key)).toString();
            const quint32 value = text.toUInt(&ok, 16);
            if (!ok)
                return QColor();
            if (!flags.contains(QLatin1String(indexFlag)) &&
                !flags.contains(QLatin1String(oldFlag)))
                return windowsColor(qint64(value & 0xFFFFFF));
            const int index = int(value & 0xFF);
            // Windows numbers the first 16 with red and blue swapped.
            return indexedColor(index < 16 ? (index & 10) | (index & 1) << 2 | (index & 4) >> 2
                                           : index);
        };
        const QColor background = color("background", "bgindex", "bg4bit");
        const QColor text = color("foreground", "fgindex", "fg4bit");
        objects.insert(attributes.value(QLatin1String("name")).toString(), {background, text});
    }
    const auto background = [&objects](const char *name) {
        return objects.value(QLatin1String(name)).first;
    };
    const auto text = [&objects](const char *name) {
        return objects.value(QLatin1String(name)).second;
    };
    Imported theme;
    theme.background = background("Panel.Text");
    theme.text = text("Panel.Text");
    theme.rowBackground = background("Panel.Cursor");
    theme.rowText = text("Panel.Cursor");
    theme.markedText = text("Panel.Text.Selected");
    theme.markedRowText = text("Panel.Cursor.Selected");
    theme.pathBackground = background("Panel.Title");
    theme.pathText = text("Panel.Title");
    theme.activePathBackground = background("Panel.Title.Selected");
    theme.activePathText = text("Panel.Title.Selected");
    return {theme};
}

QList<Imported> readMidnightCommander(const QByteArray &data)
{
    const QList<Section> sections = readIni(decoded(data));
    const Section core = findSection(sections, "core");
    const Section aliases = findSection(sections, "aliases");
    const auto color = [&aliases](QString name, bool background) -> QColor {
        // An alias can be the name of another one.
        for (int i = 0; i < 8 && aliases.values.contains(name); ++i)
            name = aliases.values.value(name);
        static const QStringList names = {
            QStringLiteral("black"),       QStringLiteral("red"),
            QStringLiteral("green"),       QStringLiteral("brown"),
            QStringLiteral("blue"),        QStringLiteral("magenta"),
            QStringLiteral("cyan"),        QStringLiteral("lightgray"),
            QStringLiteral("gray"),        QStringLiteral("brightred"),
            QStringLiteral("brightgreen"), QStringLiteral("yellow"),
            QStringLiteral("brightblue"),  QStringLiteral("brightmagenta"),
            QStringLiteral("brightcyan"),  QStringLiteral("white")};
        if (name == QLatin1String("default"))
            return indexedColor(background ? 0 : 7);
        if (const qsizetype index = names.indexOf(name); index >= 0)
            return indexedColor(int(index));
        static const QRegularExpression numbered(QStringLiteral("^(color|gray)(\\d{1,3})\\z"));
        if (const auto match = numbered.match(name); match.hasMatch()) {
            const int number = match.captured(2).toInt();
            if (match.captured(1) == QLatin1String("color"))
                return indexedColor(number);
            return number < 24 ? indexedColor(232 + number) : QColor();
        }
        static const QRegularExpression cube(QStringLiteral("^rgb([0-5])([0-5])([0-5])\\z"));
        if (const auto match = cube.match(name); match.hasMatch())
            return indexedColor(16 + 36 * match.captured(1).toInt() +
                                6 * match.captured(2).toInt() + match.captured(3).toInt());
        return name.startsWith(u'#') ? parseColor(name) : QColor();
    };
    // "text;background;attributes". Parts that are missing come from
    // _default_.
    const auto part = [&](const char *key, qsizetype index) {
        QString name = core.value(key).section(u';', index, index).trimmed();
        if (name.isEmpty())
            name = core.value("_default_").section(u';', index, index).trimmed();
        return color(name, index == 1);
    };
    Imported theme;
    theme.name = findSection(sections, "skin").value("description");
    // Some descriptions are a whole sentence.
    if (theme.name.size() > 40)
        theme.name.clear();
    theme.text = part("_default_", 0);
    theme.background = part("_default_", 1);
    theme.rowText = part("selected", 0);
    theme.rowBackground = part("selected", 1);
    theme.markedText = part("marked", 0);
    theme.markedRowText = part("markselect", 0);
    if (!theme.background.isValid())
        return {};
    return {theme};
}

// ------------------------------------------------------ A DirHatch theme

// color, moved toward black or white until it is readable on all backgrounds.
QColor readable(const QColor &color, std::initializer_list<QColor> backgrounds,
                double minimum = 4.5)
{
    const auto worst = [&backgrounds](const QColor &c) {
        double contrast = 21;
        for (const QColor &background : backgrounds)
            contrast = std::min(contrast, contrastRatio(c, background));
        return contrast;
    };
    const QColor target = worst(Qt::white) >= worst(Qt::black) ? Qt::white : Qt::black;
    for (int step = 0; step < 20; ++step) {
        const QColor candidate = mix(target, color, step / 20.0);
        if (worst(candidate) >= minimum)
            return candidate;
    }
    return target;
}

// top over bottom with the given share, or less if text would be hard to
// read on it.
QColor tint(const QColor &top, const QColor &bottom, double share, const QColor &text)
{
    for (; share > 0.02; share *= 0.85) {
        const QColor color = mix(top, bottom, share);
        if (contrastRatio(text, color) >= 4.5)
            return color;
    }
    return mix(top, bottom, share);
}

QColor either(const QColor &color, const QColor &otherwise)
{
    return color.isValid() ? color : otherwise;
}

Theme makeTheme(const Imported &in)
{
    const bool dark = in.background.isValid() ? contrastRatio(in.background, Qt::white) >
                                                    contrastRatio(in.background, Qt::black)
                                              : !in.text.isValid() || in.text.lightness() >= 128;
    const Theme &builtIn = Theme::builtIn(dark);
    Theme theme = builtIn;
    theme.id.clear();
    theme.name = in.name.simplified().left(80);
    const auto set = [&theme](ThemeColor c, const QColor &color) {
        theme.colors[size_t(c)] = color;
    };

    const QColor background = either(in.background, dark ? Qt::black : Qt::white);
    const QColor text = either(in.text, readable(background, {background}, 12));
    std::array<QColor, 16> ansi;
    for (size_t i = 0; i < 16; ++i) {
        ansi[i] = in.ansi[i];
        // Black is not for text on a dark background.
        const QColor &other = builtIn.colors[size_t(ThemeColor::TerminalAnsiBlack) + i];
        if (!ansi[i].isValid())
            ansi[i] = i == 0 ? other : readable(other, {background});
        set(ThemeColor(size_t(ThemeColor::TerminalAnsiBlack) + i), ansi[i]);
    }

    // The color that stands out: the cursor's, unless it is a kind of gray.
    QColor accent = ansi[4];
    if (in.rowBackground.isValid() && in.rowBackground.hsvSaturation() > 60 &&
        contrastRatio(in.rowBackground, background) > 1.5)
        accent = in.rowBackground;
    else if (in.cursor.isValid() && in.cursor.hsvSaturation() > 60)
        accent = in.cursor;
    const QColor window =
        tint(Qt::black, background, dark ? 0.2 : 0.05, readable(text, {background}));
    const QColor panelText = readable(text, {background, window});
    const QColor muted = readable(mix(panelText, background, 0.65), {background, window});
    accent = readable(accent, {background, window});

    set(ThemeColor::WindowBackground, window);
    set(ThemeColor::WindowText, panelText);
    set(ThemeColor::WindowMutedText, muted);
    set(ThemeColor::WindowBorder, mix(panelText, background, 0.22));
    set(ThemeColor::WindowAccent, accent);

    const QColor row =
        either(in.rowBackground, dark ? tint(accent, background, 0.55, Qt::white) : accent);
    const QColor rowText = either(
        in.rowText, contrastRatio(Qt::white, row) >= 4.5 ? QColor(Qt::white) : QColor(Qt::black));
    const QColor inactiveRow =
        either(in.inactiveRowBackground, tint(panelText, background, 0.15, panelText));
    const QColor activePath =
        either(in.activePathBackground, tint(accent, background, dark ? 0.28 : 0.2, panelText));
    const QColor path = either(in.pathBackground, background);
    set(ThemeColor::PanelBackground, background);
    set(ThemeColor::PanelText, in.rowBackground.isValid() ? text : panelText);
    set(ThemeColor::PanelMutedText, muted);
    set(ThemeColor::PanelFolderIcon, accent);
    set(ThemeColor::PanelFileIcon, muted);
    set(ThemeColor::PanelCursorBackground, row);
    set(ThemeColor::PanelCursorText, rowText);
    set(ThemeColor::PanelCursorInactiveBackground, inactiveRow);
    set(ThemeColor::PanelMarkedText,
        either(in.markedText,
               readable(ansi[dark ? 11 : 3], {background, inactiveRow, activePath})));
    set(ThemeColor::PanelMarkedCursorStripe,
        either(in.markedRowText, readable(ansi[11], {row}, 3)));

    const QColor activePathText = either(in.activePathText, readable(panelText, {activePath}));
    const QColor pathText = either(in.pathText, readable(muted, {path}));
    set(ThemeColor::PathBarBackground, path);
    set(ThemeColor::PathBarText, pathText);
    set(ThemeColor::PathBarHost, pathText);
    set(ThemeColor::PathBarActiveBackground, activePath);
    set(ThemeColor::PathBarActiveText, activePathText);
    set(ThemeColor::PathBarActiveHost, readable(accent, {activePath}));
    set(ThemeColor::ErrorText, readable(ansi[dark ? 9 : 1], {background, window}));

    const QColor selection =
        either(in.selectionBackground, tint(accent, background, 0.35, panelText));
    set(ThemeColor::TerminalBackground, background);
    set(ThemeColor::TerminalText, text);
    set(ThemeColor::TerminalCursor, either(in.cursor, text));
    set(ThemeColor::TerminalSelectionBackground, selection);
    set(ThemeColor::TerminalSelectionText, either(in.selectionText, readable(text, {selection})));

    set(ThemeColor::EditorBackground, background);
    set(ThemeColor::EditorText, panelText);
    set(ThemeColor::EditorLineNumberBackground, window);
    set(ThemeColor::EditorLineNumberText, muted);
    set(ThemeColor::EditorCurrentLine, tint(panelText, background, 0.07, panelText));
    // The editor keeps the text's color in a selection.
    set(ThemeColor::EditorSelection, tint(selection, background, 1, panelText));
    const auto syntax = [&](ThemeColor c, const QColor &color) {
        set(c, readable(color, {background}));
    };
    const size_t bright = dark ? 8 : 0;
    syntax(ThemeColor::SyntaxComment, muted);
    syntax(ThemeColor::SyntaxString, ansi[2]);
    syntax(ThemeColor::SyntaxNumber, ansi[3]);
    syntax(ThemeColor::SyntaxKeyword, ansi[4]);
    syntax(ThemeColor::SyntaxType, ansi[6]);
    syntax(ThemeColor::SyntaxPreprocessor, ansi[5]);
    syntax(ThemeColor::SyntaxError, ansi[bright + 1]);
    syntax(ThemeColor::SyntaxTag, ansi[4]);
    syntax(ThemeColor::SyntaxAttribute, ansi[bright + 6]);
    syntax(ThemeColor::SyntaxHeading, accent);
    syntax(ThemeColor::SyntaxAdded, ansi[bright + 2]);
    syntax(ThemeColor::SyntaxDeleted, ansi[bright + 1]);
    syntax(ThemeColor::SyntaxVariable, ansi[bright + 4]);
    syntax(ThemeColor::SyntaxRegex, ansi[bright + 3]);

    // Reading it as a file keeps the root colors visible.
    const auto checked = Theme::fromJson(theme.toJson(), nullptr, nullptr);
    return checked.value_or(theme);
}

} // namespace

const QList<ThemeSourceInfo> &themeSources()
{
    static const QList<ThemeSourceInfo> sources = [] {
        const QString home = QDir::homePath();
        const QString config =
            qEnvironmentVariable("XDG_CONFIG_HOME", home + QStringLiteral("/.config"));
        const QString data =
            qEnvironmentVariable("XDG_DATA_HOME", home + QStringLiteral("/.local/share"));
        // Empty on other systems.
        const QString roaming = QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA"));
        const QString local = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
        const auto in = [](const QString &folder, const char *path) {
            return folder.isEmpty() ? QString() : folder + QLatin1String(path);
        };
        using S = ThemeSource;
        QList<ThemeSourceInfo> list = {
            {S::ITerm2, QStringLiteral("iTerm2"), QStringLiteral("*.itermcolors"), false, {}},
            {S::WindowsTerminal,
             QStringLiteral("Windows Terminal"),
             QStringLiteral("*.json"),
             false,
             {in(local, "/Packages/Microsoft.WindowsTerminal_8wekyb3d8bbwe/LocalState"),
              in(local, "/Microsoft/Windows Terminal")}},
            {S::Putty, QStringLiteral("PuTTY"), QStringLiteral("*.reg"), false, {}},
            {S::GnomeTerminal, QStringLiteral("GNOME Terminal"), {}, false, {}},
            {S::Konsole,
             QStringLiteral("Konsole"),
             QStringLiteral("*.colorscheme"),
             false,
             {in(data, "/konsole"), QStringLiteral("/usr/share/konsole")}},
            {S::XfceTerminal,
             QStringLiteral("Xfce Terminal"),
             QStringLiteral("*.theme"),
             false,
             {in(data, "/xfce4/terminal/colorschemes"),
              QStringLiteral("/usr/share/xfce4/terminal/colorschemes")}},
            {S::Alacritty,
             QStringLiteral("Alacritty"),
             QStringLiteral("*.toml"),
             false,
             {in(config, "/alacritty"), in(roaming, "/alacritty")}},
            {S::Kitty,
             QStringLiteral("Kitty"),
             QStringLiteral("*.conf"),
             false,
             {in(config, "/kitty/themes"), in(config, "/kitty")}},
            {S::Ghostty,
             QStringLiteral("Ghostty"),
             {},
             false,
             {in(config, "/ghostty/themes"),
              QStringLiteral("/Applications/Ghostty.app/Contents/Resources/ghostty/themes"),
              QStringLiteral("/usr/share/ghostty/themes")}},
            {S::WezTerm,
             QStringLiteral("WezTerm"),
             QStringLiteral("*.toml"),
             false,
             {in(config, "/wezterm/colors")}},
            {S::XResources, tr("xterm (X Resources)"), {}, false, {home}},
            {S::TotalCommander,
             QStringLiteral("Total Commander"),
             QStringLiteral("*.ini"),
             true,
             {in(roaming, "/GHISLER")}},
            {S::FarManager,
             QStringLiteral("Far Manager"),
             QStringLiteral("*.farconfig"),
             true,
             {QStringLiteral("C:/Program Files/Far Manager/Addons/Colors")}},
            {S::DoubleCommander,
             QStringLiteral("Double Commander"),
             QStringLiteral("*.json"),
             true,
             {in(roaming, "/doublecmd"), in(config, "/doublecmd"),
              home + QStringLiteral("/Library/Preferences/doublecmd")}},
            {S::MidnightCommander,
             QStringLiteral("Midnight Commander"),
             QStringLiteral("*.ini"),
             true,
             {in(data, "/mc/skins"), QStringLiteral("/usr/share/mc/skins"),
              QStringLiteral("/opt/homebrew/share/mc/skins"),
              QStringLiteral("/usr/local/share/mc/skins")}},
        };
        for (ThemeSourceInfo &info : list)
            info.folders.removeAll(QString());
        return list;
    }();
    return sources;
}

QList<Theme> importThemes(ThemeSource source, const QByteArray &data, const QString &name,
                          QString *error)
{
    QList<Imported> found;
    switch (source) {
    case ThemeSource::ITerm2:
        found = readITerm2(data);
        break;
    case ThemeSource::WindowsTerminal:
        found = readWindowsTerminal(data);
        break;
    case ThemeSource::Putty:
        found = readPutty(data);
        break;
    case ThemeSource::GnomeTerminal:
        found = readGnomeTerminal(data);
        break;
    case ThemeSource::Konsole:
        found = readKonsole(data);
        break;
    case ThemeSource::XfceTerminal:
        found = readXfceTerminal(data);
        break;
    case ThemeSource::Alacritty:
        found = readAlacritty(data);
        break;
    case ThemeSource::Kitty:
        found = readKitty(data);
        break;
    case ThemeSource::Ghostty:
        found = readGhostty(data);
        break;
    case ThemeSource::WezTerm:
        found = readWezTerm(data);
        break;
    case ThemeSource::XResources:
        found = readXResources(data);
        break;
    case ThemeSource::TotalCommander:
        found = readTotalCommander(data);
        break;
    case ThemeSource::FarManager:
        found = readFarManager(data);
        break;
    case ThemeSource::DoubleCommander:
        found = readDoubleCommander(data);
        break;
    case ThemeSource::MidnightCommander:
        found = readMidnightCommander(data);
        break;
    }
    found.removeIf([](const Imported &theme) { return theme.isEmpty(); });
    QList<Theme> themes;
    for (Imported &theme : found) {
        const bool named = !theme.name.simplified().isEmpty();
        if (!named)
            theme.name = name;
        Theme made = makeTheme(theme);
        if (!named && found.size() > 1)
            made.name += made.dark ? tr(" Dark") : tr(" Light");
        // Different names, so that the user can choose one.
        const QString base = made.name;
        const auto taken = [&themes](const QString &other) {
            return std::any_of(themes.begin(), themes.end(),
                               [&other](const Theme &t) { return t.name == other; });
        };
        for (int i = 2; taken(made.name); ++i)
            made.name = QStringLiteral("%1 %2").arg(base).arg(i);
        themes.append(made);
    }
    if (themes.isEmpty() && error)
        *error = tr("There are no colors in this file.");
    return themes;
}

} // namespace dirhatch
