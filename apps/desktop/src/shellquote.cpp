// SPDX-License-Identifier: MPL-2.0

#include "shellquote.h"

#include <QRegularExpression>

#include <algorithm>

namespace dirhatch {

namespace {

// C0, DEL, and C1.
bool isControl(char32_t c)
{
    return c < 0x20 || (c >= 0x7f && c < 0xa0);
}

// $'...' of bash and zsh, with escapes as three octal digits.
QString ansiQuote(const QList<uint> &text, bool asciiOnly)
{
    QString quoted = QStringLiteral("$'");
    for (const char32_t c : text) {
        // Older versions of bash look for "!" (history) and quotes without
        // knowing about $'...'.
        const bool escape =
            isControl(c) || c == U'\'' || c == U'\\' || c == U'!' || (asciiOnly && c > 0x7e);
        const QString character = QString::fromUcs4(&c, 1);
        if (!escape) {
            quoted += character;
            continue;
        }
        for (const char byte : character.toUtf8())
            quoted += QStringLiteral("\\%1").arg(uint(uchar(byte)), 3, 8, QLatin1Char('0'));
    }
    return quoted + u'\'';
}

// A quote or a backslash goes outside the quotes, so the word is the same in
// fish, which also reads \\ and \' inside single quotes.
QString singleQuote(const QString &text)
{
    QString quoted(u'\'');
    for (const QChar c : text) {
        if (c == u'\'')
            quoted += QLatin1String("'\\''");
        else if (c == u'\\')
            quoted += QLatin1String("'\\\\'");
        else
            quoted += c;
    }
    return quoted + u'\'';
}

} // namespace

QByteArray bashTypedWord(const QString &name)
{
    const QList<uint> text = name.toUcs4();
    const bool plain =
        std::all_of(text.cbegin(), text.cend(), [](char32_t c) { return c >= 0x20 && c <= 0x7e; });
    return (plain ? singleQuote(name) : ansiQuote(text, true)).toLatin1();
}

QString shellWord(const QString &name, bool posix)
{
    static const QRegularExpression plain(QStringLiteral("\\A[A-Za-z0-9._+,:@%/=-]+\\z"));
    if (plain.match(name).hasMatch())
        return name;
    if (!posix) {
        // PowerShell runs $(...) inside double quotes, takes curly quotes for
        // plain ones, and escapes with a backtick.
        static const QRegularExpression special(QStringLiteral("([`$\\x{201c}-\\x{201e}])"));
        QString quoted = name;
        quoted.replace(special, QStringLiteral("`\\1"));
        return u'"' + quoted + u'"';
    }
    const QList<uint> text = name.toUcs4();
    if (std::any_of(text.cbegin(), text.cend(), [](char32_t c) { return isControl(c); }))
        return ansiQuote(text, false);
    return singleQuote(name);
}

} // namespace dirhatch
