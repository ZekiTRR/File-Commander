#include "fcui/MultiRenameEngine.h"

#include "fccore/NameUtils.h"

#include <QDate>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <expected>
#include <limits>
#include <utility>

namespace fc {
namespace {

using ExpectedString = std::expected<QString, QString>;

// Splits "name.ext" at the last dot, mirroring fccore::extensionOf (dotfiles
// such as ".gitignore" count as having no extension). The suffix keeps its dot.
void splitExtension(const QString& name, QString& stem, QString& suffix)
{
    const QStringView extension = extensionOf(name);
    if (extension.isEmpty())
    {
        stem = name;
        suffix.clear();
        return;
    }
    const qsizetype dot = name.size() - extension.size() - 1;
    stem = name.left(dot);
    suffix = name.mid(dot);
}

qint64 parseIntOr(const QString& text, qint64 fallback)
{
    bool ok = false;
    const qint64 value = text.trimmed().toLongLong(&ok);
    return ok ? value : fallback;
}

QString formatCounter(qint64 value, int padding)
{
    const bool negative = value < 0;
    QString digits = QString::number(negative ? -value : value);
    if (padding > 0)
    {
        digits = digits.rightJustified(padding, u'0');
    }
    return negative ? u'-' + digits : digits;
}

// DC sReplaceXX: "[N]" is handled by the caller (length 1 returns the whole
// original); here the token is longer than one character. Forms:
//   N<from>        single character at <from> (negative counts from the end)
//   N<from>,<len>  <len> characters starting at <from>
//   N<from>:<to>   characters <from>..<to>, swapped when to < from
//   N<from>-<to>   same, TC hyphen syntax ([N2-5], [N2-], [N2--5], ...)
// 1-based positions, clamped to the string bounds (DC's UTF8Copy semantics).
QString replaceRange(const QString& token, const QString& orig)
{
    const qsizetype length = orig.size();
    qint64 from = 1;
    qint64 to = length;

    const qsizetype colon = token.indexOf(u':', 1);
    if (colon >= 0)
    {
        from = parseIntOr(token.mid(1, colon - 1), 1);
        to = parseIntOr(token.mid(colon + 1), std::numeric_limits<qint64>::max());
        if (from < 0 || to < 0)
        {
            if (from < 0)
            {
                from = length + from + 1;
            }
            if (to < 0)
            {
                to = length + to + 1;
            }
        }
        if (to < from)
        {
            std::swap(from, to);
        }
    }
    else
    {
        const qsizetype comma = token.indexOf(u',', 1);
        if (comma >= 0)
        {
            from = parseIntOr(token.mid(1, comma - 1), 1);
            const qint64 len = std::llabs(parseIntOr(token.mid(comma + 1), std::numeric_limits<qint64>::max()));
            if (from >= 0)
            {
                to = from + len - 1;
            }
            else
            {
                to = length + from + 1;
                from = std::max(to - len + 1, qint64{1});
            }
        }
        else if (const qsizetype hyphen = token.indexOf(u'-', 2); hyphen > 0)
        {
            // TC hyphen range: [N2-5], [N2-] (to end), [N-8-5], [N2--5]
            from = parseIntOr(token.mid(1, hyphen - 1), 1);
            const QString right = token.mid(hyphen + 1);
            to = right.isEmpty() ? length : parseIntOr(right, std::numeric_limits<qint64>::max());
            if (from < 0 || to < 0)
            {
                if (from < 0)
                {
                    from = length + from + 1;
                }
                if (to < 0)
                {
                    to = length + to + 1;
                }
            }
            if (to < from)
            {
                std::swap(from, to);
            }
        }
        else
        {
            from = parseIntOr(token.mid(1), 1);
            if (from < 0)
            {
                from = length + from + 1;
            }
            to = from;
        }
    }

    // DC applies no further clamping (UTF8Copy semantics): a start below 1
    // or a non-positive length yields an empty string, an end past the
    // string end is truncated.
    if (length == 0 || from < 1 || to < from || from > length)
    {
        return {};
    }
    to = std::min(to, static_cast<qint64>(length));
    return orig.mid(static_cast<qsizetype>(from - 1), static_cast<qsizetype>(to - from + 1));
}

// DC sReplaceBadChars on Windows: these characters become the replacement
// character, which defaults to '.' in Double Commander.
QString replaceBadChars(const QString& path)
{
    QString result = path;
    static const QString invalid = QStringLiteral("<>:\"/\\|?*");
    for (QChar& ch : result)
    {
        if (ch.unicode() < 0x20 || invalid.contains(ch))
        {
            ch = u'.';
        }
    }
    return result;
}

// DC/TRegExpr substitution syntax: $0/$& whole match, $1..$nn capture
// groups (multi-digit, disambiguated with ${...}), ${name} named groups.
// A group number beyond the pattern's group count leaves the '$' literal.
// Backslash escapes the next character (\n \t \r are control characters,
// \$ \\ and any other \x yield x literally - there is no \1 backreference),
// and \l/\L/\u/\U switch case for the next character / the rest. We
// implement control escapes and case modes; \x hex escapes stay literal.
QString expandReplacement(const QString& replacement, const QRegularExpressionMatch& match,
                          const QString& pattern)
{
    QString result;
    result.reserve(replacement.size());
    int caseMode = 0; // 0 none, -1 lower rest, +1 upper rest
    int nextCase = 0; // -1/+1 for the next emitted character only
    const auto appendText = [&result, &caseMode, &nextCase](const QString& text) {
        for (const QChar ch : text)
        {
            QChar out = ch;
            if (nextCase < 0)
            {
                out = out.toLower();
                nextCase = 0;
            }
            else if (nextCase > 0)
            {
                out = out.toUpper();
                nextCase = 0;
            }
            if (caseMode < 0)
            {
                out = out.toLower();
            }
            else if (caseMode > 0)
            {
                out = out.toUpper();
            }
            result += out;
        }
    };
    const auto appendChar = [&appendText](QChar ch) { appendText(QString(ch)); };

    for (qsizetype i = 0; i < replacement.size(); ++i)
    {
        const QChar ch = replacement.at(i);
        if (ch == u'$' && i + 1 < replacement.size())
        {
            const QChar next = replacement.at(i + 1);
            if (next == u'&')
            {
                appendText(match.captured(0));
                ++i;
                continue;
            }
            if (next == u'{')
            {
                const qsizetype close = replacement.indexOf(u'}', i + 2);
                if (close >= 0)
                {
                    const QString inside = replacement.mid(i + 2, close - i - 2);
                    bool numericOk = false;
                    const int number = inside.toInt(&numericOk);
                    if (inside == u"&")
                    {
                        appendText(match.captured(0));
                    }
                    else if (numericOk)
                    {
                        if (number >= 0 && number <= match.lastCapturedIndex())
                        {
                            appendText(match.captured(number));
                        }
                        else
                        {
                            appendText(replacement.mid(i, close - i + 1));
                        }
                    }
                    else if (pattern.contains(QStringLiteral("(?<") + inside + u'>')
                             || pattern.contains(QStringLiteral("(?P<") + inside + u'>')
                             || pattern.contains(QStringLiteral("(?'") + inside + u'\''))
                    {
                        appendText(match.captured(QAnyStringView(inside)));
                    }
                    else
                    {
                        appendText(replacement.mid(i, close - i + 1));
                    }
                    i = close;
                    continue;
                }
            }
            if (next.isDigit())
            {
                qsizetype end = i + 1;
                while (end < replacement.size() && replacement.at(end).isDigit())
                {
                    ++end;
                }
                const int number = replacement.mid(i + 1, end - i - 1).toInt();
                if (number <= match.lastCapturedIndex())
                {
                    appendText(match.captured(number));
                }
                else
                {
                    appendChar(u'$'); // unknown group: '$' stays literal (DC)
                }
                i = end - 1;
                continue;
            }
            appendChar(ch);
            continue;
        }
        if (ch == u'\\' && i + 1 < replacement.size())
        {
            const QChar next = replacement.at(i + 1);
            ++i;
            switch (next.unicode())
            {
            case u'n':
                appendChar(u'\n');
                break;
            case u't':
                appendChar(u'\t');
                break;
            case u'r':
                appendChar(u'\r');
                break;
            case u'l':
                nextCase = -1;
                break;
            case u'L':
                caseMode = -1;
                break;
            case u'u':
                nextCase = 1;
                break;
            case u'U':
                caseMode = 1;
                break;
            default:
                appendChar(next);
                break;
            }
            continue;
        }
        appendChar(ch);
    }
    return result;
}

struct MaskSources
{
    QString baseName; // name without extension
    QString extension; // extension without dot
    QString parentPath; // native parent directory path (no trailing separator)
    qint64 counter = 1; // preset start + interval*index (used by the %c alias)
    qint64 counterStart = 1;
    qint64 counterOffset = 0; // interval*index
    int counterWidth = 0;
};

// DC FormatFileFunction units for GETFILESIZE{param}.
QString formatDcFileSize(std::uint64_t size, const QString& paramUpper)
{
    QString unit = paramUpper;
    if (unit.startsWith(QStringLiteral("PERS")))
    {
        unit = unit.mid(4);
    }
    const auto scaled = [](std::uint64_t size, double divisor) {
        return QString::number(static_cast<double>(size) / divisor, 'f', 2);
    };
    if (unit.isEmpty())
    {
        if (size < 1024ULL)
        {
            return QString::number(size) + QStringLiteral(" B");
        }
        double value = static_cast<double>(size);
        const std::array<const char*, 4> units{"KB", "MB", "GB", "TB"};
        int index = -1;
        while (value >= 1024.0 && index + 1 < static_cast<int>(units.size()))
        {
            value /= 1024.0;
            ++index;
        }
        return QString::number(value, 'f', 2) + u' ' + QLatin1String(units[static_cast<std::size_t>(index)]);
    }
    if (unit == QStringLiteral("BYTE"))
    {
        return QString::number(size);
    }
    if (unit == QStringLiteral("FLOAT"))
    {
        return QString::number(static_cast<double>(size), 'f', 2);
    }
    if (unit == QStringLiteral("KILO"))
    {
        return scaled(size, 1024.0);
    }
    if (unit == QStringLiteral("MEGA"))
    {
        return scaled(size, 1024.0 * 1024.0);
    }
    if (unit == QStringLiteral("GIGA"))
    {
        return scaled(size, 1024.0 * 1024.0 * 1024.0);
    }
    if (unit == QStringLiteral("TERA"))
    {
        return scaled(size, 1024.0 * 1024.0 * 1024.0 * 1024.0);
    }
    return {};
}

QString dcAttributesText(const MultiRenameItem& item, const QString& paramUpper)
{
    constexpr std::uint32_t attrDirectory = 0x00000010;
    constexpr std::uint32_t attrReadOnly = 0x00000001;
    constexpr std::uint32_t attrHidden = 0x00000002;
    constexpr std::uint32_t attrSystem = 0x00000004;
    constexpr std::uint32_t attrArchive = 0x00000020;
    constexpr std::uint32_t attrTemporary = 0x00000100;
    constexpr std::uint32_t attrReparsePoint = 0x00000400;
    constexpr std::uint32_t attrCompressed = 0x00000800;
    constexpr std::uint32_t attrOffline = 0x00001000;
    constexpr std::uint32_t attrEncrypted = 0x00004000;
    if (paramUpper == QStringLiteral("OCTAL"))
    {
        std::uint32_t mode = item.isDirectory ? 0040000u : 0100000u;
        mode |= (item.attributes & attrReadOnly) != 0 ? 0444u : 0666u;
        if (item.isDirectory)
        {
            mode |= 0111u;
        }
        return QString::number(mode, 8);
    }
    QString text;
    const auto appendFlag = [&text, &item](char16_t flag, std::uint32_t mask) {
        if ((item.attributes & mask) != 0)
        {
            text.append(QChar(flag));
        }
    };
    appendFlag(u'D', attrDirectory);
    appendFlag(u'R', attrReadOnly);
    appendFlag(u'H', attrHidden);
    appendFlag(u'S', attrSystem);
    appendFlag(u'A', attrArchive);
    appendFlag(u'T', attrTemporary);
    appendFlag(u'P', attrReparsePoint);
    appendFlag(u'C', attrCompressed);
    appendFlag(u'O', attrOffline);
    appendFlag(u'E', attrEncrypted);
    return text;
}

QString dcDateTimeValue(const QDateTime& dateTime, const QString& param)
{
    if (!dateTime.isValid())
    {
        return {};
    }
    return MultiRenameEngine::formatFileDateTime(
        dateTime, param.isEmpty() ? QStringLiteral("yyyy-MM-dd hh:mm:ss") : param);
}

// Splits a "[=...]" body into function name and {param} parameter (DC
// FormatFileFunction grammar). Returns {name, param-or-empty}.
std::pair<QString, QString> splitFunctionParam(const QString& rest)
{
    const qsizetype brace = rest.indexOf(u'{');
    if (brace < 0)
    {
        return {rest, {}};
    }
    const qsizetype close = rest.indexOf(u'}', brace + 1);
    const QString param = close >= 0 ? rest.mid(brace + 1, close - brace - 1) : rest.mid(brace + 1);
    return {rest.left(brace), param};
}

ExpectedString handleToken(const QString& token, const MultiRenameItem& item, const MaskSources& sources,
                           MultiRenameContext& context)
{
    if (token.isEmpty())
    {
        return QString{};
    }
    const QChar first = token.at(0);
    switch (first.unicode())
    {
    case u'[':
    case u']':
        return token; // escaped bracket, as in DC sHandleFormatString
    case u'N':
        return token.size() == 1 ? sources.baseName : replaceRange(token, sources.baseName);
    case u'E':
        return token.size() == 1 ? sources.extension : replaceRange(token, sources.extension);
    case u'A':
    {
        const QString fullPath = QDir::toNativeSeparators(item.path);
        return replaceBadChars(token.size() == 1 ? fullPath : replaceRange(token, fullPath));
    }
    case u'G':
        return u'{' + QUuid::createUuid().toString(QUuid::WithoutBraces).toUpper() + u'}';
    case u'V':
    {
        QString variableName =
            token.size() > 1 && token.at(1) == u':' ? token.mid(2) : QStringLiteral("Variable");
        if (variableName.isEmpty())
        {
            variableName = QStringLiteral("Variable");
        }
        if (const auto it = context.variables.constFind(variableName); it != context.variables.constEnd())
        {
            return it.value();
        }
        if (!context.promptVariable)
        {
            return QStringLiteral("[") + token + u']';
        }
        const std::optional<QString> value = context.promptVariable(variableName);
        if (!value)
        {
            return std::unexpected(QStringLiteral("Variable prompt cancelled"));
        }
        context.variables.insert(variableName, *value);
        return *value;
    }
    case u'C':
    {
        // [C] uses the preset start; [C12] overrides it inline (DC semantics).
        bool ok = false;
        const qint64 parsed = token.mid(1).trimmed().toLongLong(&ok);
        const qint64 start = ok ? parsed : sources.counterStart;
        return formatCounter(start + sources.counterOffset, sources.counterWidth);
    }
    case u'P':
    {
        const qint64 index = parseIntOr(token.mid(1), 0);
        const QString nativeDir = QDir::toNativeSeparators(sources.parentPath);
        // Mirror DC: split (path + separator) so a trailing empty component
        // exists; [P-1] is then the immediate parent folder name.
        QStringList dirs = (nativeDir + u'\\').split(u'\\', Qt::KeepEmptyParts);
        const qint64 high = static_cast<qint64>(dirs.size()) - 1;
        const qint64 resolved =
            index < 0 ? std::max<qint64>(0, high + index) : std::min(index, high);
        return dirs.at(static_cast<qsizetype>(resolved));
    }
    case u'=':
    {
        const QString expr = token.mid(1);
        const auto viaCallback = [&context, &item](const QString& callbackExpr) {
            return context.fileFunction ? context.fileFunction(item.path, callbackExpr) : QString{};
        };
        // DC().FUNC{param} — built-in DC functions, implemented here.
        if (expr.size() >= 4 && expr.left(4).compare(QStringLiteral("DC()"), Qt::CaseInsensitive) == 0)
        {
            QString rest = expr.mid(4);
            if (rest.startsWith(u'.'))
            {
                rest.removeFirst();
            }
            const auto [funcRaw, param] = splitFunctionParam(rest);
            const QString func = funcRaw.trimmed().toUpper();
            const QString paramUpper = param.trimmed().toUpper();
            QString value;
            if (func == QStringLiteral("GETFILENAME"))
            {
                value = item.name;
            }
            else if (func == QStringLiteral("GETFILENAMENOEXT"))
            {
                value = sources.baseName;
            }
            else if (func == QStringLiteral("GETFILEEXT"))
            {
                value = sources.extension;
            }
            else if (func == QStringLiteral("GETFILEPATH"))
            {
                value = sources.parentPath;
            }
            else if (func == QStringLiteral("GETFILESIZE"))
            {
                value = formatDcFileSize(item.size, paramUpper);
            }
            else if (func == QStringLiteral("GETFILECOMPRESSEDSIZE"))
            {
                value = formatDcFileSize(item.size, paramUpper);
            }
            else if (func == QStringLiteral("GETFILEATTR"))
            {
                value = dcAttributesText(item, paramUpper);
            }
            else if (func == QStringLiteral("GETFILETIME"))
            {
                value = dcDateTimeValue(item.modified, param);
            }
            else if (func == QStringLiteral("GETFILECREATIONTIME"))
            {
                value = dcDateTimeValue(item.creation, param);
            }
            else if (func == QStringLiteral("GETFILELASTACCESSTIME"))
            {
                value = dcDateTimeValue(item.lastAccess, param);
            }
            else if (func == QStringLiteral("GETFILECHANGETIME"))
            {
                value = dcDateTimeValue(item.modified, param);
            }
            else if (func == QStringLiteral("GETFILEOWNER"))
            {
                value = viaCallback(QStringLiteral("dc.owner"));
            }
            else if (func == QStringLiteral("GETFILETYPE"))
            {
                value = item.isDirectory
                            ? QStringLiteral("Folder")
                            : (sources.extension.isEmpty()
                                   ? QStringLiteral("File")
                                   : sources.extension.toUpper() + QStringLiteral(" File"));
            }
            else if (func == QStringLiteral("GETFILELINKTO"))
            {
                value = QFileInfo(item.path).symLinkTarget();
            }
            // GETFILEGROUP and unknown functions yield an empty string (DC).
            return replaceBadChars(value);
        }
        // Plugin(name).Field{unit} — resolved by the caller's provider
        // registry (built-in Exif/AudioInfo-style providers in the dialog,
        // external wdx plugins later). Normalized to "plugin:<name>.<field>"
        // with an optional "{unit}" suffix when the parameter is non-empty.
        if (expr.size() > 7 && expr.left(7).compare(QStringLiteral("Plugin("), Qt::CaseInsensitive) == 0)
        {
            const qsizetype closeParen = expr.indexOf(u')', 7);
            if (closeParen > 7)
            {
                QString pluginName = expr.mid(7, closeParen - 7).trimmed();
                if (pluginName.startsWith(u'<') && pluginName.endsWith(u'>') && pluginName.size() >= 2)
                {
                    pluginName = pluginName.mid(1, pluginName.size() - 2).trimmed();
                }
                QString field = expr.mid(closeParen + 1);
                if (field.startsWith(u'.'))
                {
                    field.removeFirst();
                }
                const auto [fieldName, param] = splitFunctionParam(field);
                QString normalized =
                    u"plugin:" + pluginName.toLower() + u'.' + fieldName.trimmed();
                const QString unit = param.trimmed();
                if (!unit.isEmpty())
                {
                    normalized += u'{' + unit + u'}';
                }
                return replaceBadChars(viaCallback(normalized));
            }
        }
        // Legacy FileCommander provider syntax, e.g. [=exif.make].
        return replaceBadChars(viaCallback(expr));
    }
    default:
        return MultiRenameEngine::formatFileDateTime(item.modified, token);
    }
}

// Expands one DC mask ([...] tokens plus legacy % aliases) for one file.
ExpectedString expandMask(const QString& mask, const MultiRenameItem& item, const MaskSources& sources,
                          MultiRenameContext& context)
{
    QString result;
    result.reserve(mask.size());
    qsizetype i = 0;
    while (i < mask.size())
    {
        const QChar ch = mask.at(i);
        if (ch == u'[')
        {
            const qsizetype close = mask.indexOf(u']', i + 1);
            if (close < 0)
            {
                result += mask.mid(i);
                break;
            }
            const ExpectedString expanded =
                handleToken(mask.mid(i + 1, close - i - 1), item, sources, context);
            if (!expanded)
            {
                return expanded;
            }
            result += *expanded;
            i = close + 1;
        }
        else if (ch == u'%' && i + 1 < mask.size())
        {
            const QChar token = mask.at(i + 1);
            switch (token.unicode())
            {
            case u'%':
                result += u'%';
                break;
            case u'n':
                result += sources.baseName;
                break;
            case u'e':
                result += sources.extension;
                break;
            case u'c':
                result += formatCounter(sources.counter, sources.counterWidth);
                break;
            case u'd':
                result += QDate::currentDate().toString(Qt::ISODate);
                break;
            case u'p':
                result += QFileInfo(sources.parentPath).fileName();
                break;
            default:
                result += ch;
                result += token;
                break;
            }
            i += 2;
        }
        else
        {
            result += ch;
            ++i;
        }
    }
    return result;
}

// One plain find&replace pass (DC FreshText, non-regex branch).
QString plainReplace(const QString& text, const QString& find, const QString& replacement, bool caseSensitive,
                     bool onlyFirst)
{
    if (find.isEmpty())
    {
        return text;
    }
    const auto sensitivity = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    if (onlyFirst)
    {
        const qsizetype pos = text.indexOf(find, 0, sensitivity);
        if (pos < 0)
        {
            return text;
        }
        return text.left(pos) + replacement + text.mid(pos + find.size());
    }
    QString result;
    qsizetype from = 0;
    while (true)
    {
        const qsizetype pos = text.indexOf(find, from, sensitivity);
        if (pos < 0)
        {
            result += text.mid(from);
            break;
        }
        result += text.mid(from, pos - from);
        result += replacement;
        from = pos + find.size();
    }
    return result;
}

} // namespace

QString MultiRenameEngine::applyStyle(const QString& input, int style)
{
    switch (style)
    {
    case 1:
        return input.toUpper();
    case 2:
        return input.toLower();
    case 3:
    {
        QString result = input.toLower();
        for (QChar& ch : result)
        {
            if (ch.isLetter())
            {
                ch = ch.toUpper();
                break;
            }
        }
        return result;
    }
    case 4:
    {
        QString result = input.toLower();
        bool wordStart = true;
        for (QChar& ch : result)
        {
            if (ch.isLetter())
            {
                if (wordStart)
                {
                    ch = ch.toUpper();
                }
                wordStart = false;
            }
            else
            {
                wordStart = true;
            }
        }
        return result;
    }
    default:
        return input;
    }
}

QString MultiRenameEngine::formatFileDateTime(const QDateTime& dateTime, const QString& format)
{
    if (!dateTime.isValid())
    {
        return format;
    }
    // Scanner over Delphi tokens, longest match first. 'mm' means minutes
    // directly after an hour token (Delphi convention), otherwise month;
    // 'nn'/'n' are always minutes (FreePascal style used by DC users).
    enum class TokenKind { Year, Month, Day, Hour, Minute, Second, AmPm };
    struct Token
    {
        const char* delphi;
        const char* qt; // Qt format for the token's primary meaning
        const char* qtAfterHour; // Qt format directly after an hour token (month/minute ambiguity)
        TokenKind kind;
    };
    static constexpr Token tokens[] = {
        {"yyyy", "yyyy", nullptr, TokenKind::Year},  {"MMMM", "MMMM", nullptr, TokenKind::Month},
        {"DDDD", "dddd", nullptr, TokenKind::Day},   {"yy", "yy", nullptr, TokenKind::Year},
        {"MM", "MM", "mm", TokenKind::Month},        {"dd", "dd", nullptr, TokenKind::Day},
        {"hh", "hh", nullptr, TokenKind::Hour},      {"nn", "mm", nullptr, TokenKind::Minute},
        {"ss", "ss", nullptr, TokenKind::Second},    {"tt", "AP", nullptr, TokenKind::AmPm},
        {"MMM", "MMM", nullptr, TokenKind::Month},   {"DDD", "ddd", nullptr, TokenKind::Day},
        {"M", "M", "m", TokenKind::Month},           {"d", "d", nullptr, TokenKind::Day},
        {"h", "h", nullptr, TokenKind::Hour},        {"n", "m", nullptr, TokenKind::Minute},
        {"D", "d", nullptr, TokenKind::Day},         {"s", "s", nullptr, TokenKind::Second},
        {"Y", "yy", nullptr, TokenKind::Year},
    };

    QString qtFormat;
    bool afterHour = false;
    QString literal;
    const auto flushLiteral = [&qtFormat, &literal] {
        if (!literal.isEmpty())
        {
            qtFormat += u'\'' + literal.replace(u'\'', QStringLiteral("''")) + u'\'';
            literal.clear();
        }
    };

    const QStringView view(format);
    qsizetype i = 0;
    while (i < format.size())
    {
        bool matched = false;
        for (const Token& token : tokens)
        {
            const QLatin1String delphi(token.delphi);
            // FPC FormatDateTime token matching is case-insensitive.
            if (i + delphi.size() <= view.size()
                && view.mid(i, delphi.size()).compare(QString::fromLatin1(token.delphi), Qt::CaseInsensitive) == 0)
            {
                flushLiteral();
                const bool minute = token.kind == TokenKind::Minute
                                    || (afterHour && token.qtAfterHour != nullptr);
                qtFormat += QLatin1String(minute && token.qtAfterHour != nullptr ? token.qtAfterHour : token.qt);
                afterHour = token.kind == TokenKind::Hour;
                i += delphi.size();
                matched = true;
                break;
            }
        }
        if (!matched)
        {
            literal += format.at(i);
            afterHour = false;
            ++i;
        }
    }
    flushLiteral();
    return dateTime.toString(qtFormat);
}

QString MultiRenameEngine::validateName(const QString& name)
{
    if (name.isEmpty())
    {
        return QStringLiteral("Name is empty");
    }
    if (name == QLatin1String(".") || name == QLatin1String(".."))
    {
        return QStringLiteral("Name is reserved");
    }
    static const QString invalidCharacters = QStringLiteral("<>:\"/\\|?*");
    for (const QChar ch : name)
    {
        if (ch.unicode() < 0x20 || invalidCharacters.contains(ch))
        {
            return QStringLiteral("Name contains a character that Windows does not allow");
        }
    }
    if (name.endsWith(u'.') || name.endsWith(u' '))
    {
        return QStringLiteral("Name ends with a dot or a space");
    }
    static const QStringList reservedNames = {QStringLiteral("CON"),  QStringLiteral("PRN"),
                                              QStringLiteral("AUX"),  QStringLiteral("NUL"),
                                              QStringLiteral("COM1"), QStringLiteral("COM2"),
                                              QStringLiteral("COM3"), QStringLiteral("COM4"),
                                              QStringLiteral("COM5"), QStringLiteral("COM6"),
                                              QStringLiteral("COM7"), QStringLiteral("COM8"),
                                              QStringLiteral("COM9"), QStringLiteral("LPT1"),
                                              QStringLiteral("LPT2"), QStringLiteral("LPT3"),
                                              QStringLiteral("LPT4"), QStringLiteral("LPT5"),
                                              QStringLiteral("LPT6"), QStringLiteral("LPT7"),
                                              QStringLiteral("LPT8"), QStringLiteral("LPT9")};
    if (reservedNames.contains(name.section(u'.', 0, 0).trimmed().toUpper()))
    {
        return QStringLiteral("Name is reserved by Windows");
    }
    return {};
}

MultiRenameEngine::Result MultiRenameEngine::computeName(const MultiRenameItem& item, int index,
                                                        const MultiRenamePreset& preset,
                                                        MultiRenameContext& context)
{
    const QString extension = extensionOf(item.name).toString();
    MaskSources sources;
    sources.baseName = extension.isEmpty() ? item.name : item.name.left(item.name.size() - extension.size() - 1);
    sources.extension = extension;
    sources.parentPath = QDir::toNativeSeparators(QFileInfo(item.path).dir().path());
    sources.counterStart = preset.counterStart;
    sources.counterOffset = static_cast<qint64>(index) * preset.counterInterval;
    sources.counter = sources.counterStart + sources.counterOffset;
    sources.counterWidth = preset.counterWidth;

    const ExpectedString expandedName = expandMask(preset.nameMask, item, sources, context);
    if (!expandedName)
    {
        return {item.name, expandedName.error(), false};
    }
    const ExpectedString expandedExt = expandMask(preset.extMask, item, sources, context);
    if (!expandedExt)
    {
        return {item.name, expandedExt.error(), false};
    }

    QString extResult = *expandedExt;
    while (extResult.startsWith(u'.'))
    {
        extResult.removeFirst();
    }
    QString result = *expandedName;
    if (!extResult.isEmpty())
    {
        result += u'.';
        result += extResult;
    }

    // Find & replace (DC FreshText): plain pairs are split by '|'; the regex
    // branch uses the whole find field as one pattern.
    if (!preset.find.isEmpty())
    {
        QString stem;
        QString suffix;
        if (preset.replaceExtension)
        {
            stem = result;
        }
        else
        {
            splitExtension(result, stem, suffix);
        }

        if (preset.regExp)
        {
            QRegularExpression regex(preset.find,
                                     preset.caseSensitive ? QRegularExpression::NoPatternOption
                                                          : QRegularExpression::CaseInsensitiveOption);
            if (!regex.isValid())
            {
                return {item.name, QStringLiteral("Invalid regular expression: %1").arg(regex.errorString()), false};
            }
            QString replaced;
            qsizetype lastEnd = 0;
            QRegularExpressionMatchIterator iterator = regex.globalMatch(stem);
            bool first = true;
            while (iterator.hasNext())
            {
                const QRegularExpressionMatch match = iterator.next();
                if (preset.onlyFirst && !first)
                {
                    break;
                }
                first = false;
                replaced += stem.mid(lastEnd, match.capturedStart() - lastEnd);
                replaced += preset.useSubstitutions
                                ? expandReplacement(preset.replace, match, regex.pattern())
                                : preset.replace;
                lastEnd = match.capturedEnd();
            }
            replaced += stem.mid(lastEnd);
            stem = replaced;
        }
        else
        {
            const QStringList finds = preset.find.split(u'|');
            QStringList replacements = preset.replace.split(u'|');
            if (replacements.isEmpty())
            {
                replacements.append(QString{});
            }
            for (qsizetype pair = 0; pair < finds.size(); ++pair)
            {
                const QString& replacement =
                    replacements.at(std::min<qsizetype>(pair, replacements.size() - 1));
                stem = plainReplace(stem, finds.at(pair), replacement, preset.caseSensitive, preset.onlyFirst);
            }
        }
        result = stem + suffix;
    }

    // Case styles are applied separately to name and extension (DC FreshText).
    {
        QString stem;
        QString suffix;
        splitExtension(result, stem, suffix);
        stem = applyStyle(stem, preset.nameStyle);
        result = stem + suffix;
        if (!suffix.isEmpty())
        {
            result = stem + u'.' + applyStyle(suffix.mid(1), preset.extStyle);
        }
    }

    if (const QString problem = validateName(result); !problem.isEmpty())
    {
        return {item.name, problem, false};
    }
    return {result, {}, result != item.name};
}

QJsonObject MultiRenamePreset::toJson() const
{
    return {
        {QStringLiteral("name"), name},
        {QStringLiteral("nameMask"), nameMask},
        {QStringLiteral("extMask"), extMask},
        {QStringLiteral("nameStyle"), nameStyle},
        {QStringLiteral("extStyle"), extStyle},
        {QStringLiteral("find"), find},
        {QStringLiteral("replace"), replace},
        {QStringLiteral("replaceExtension"), replaceExtension},
        {QStringLiteral("regExp"), regExp},
        {QStringLiteral("useSubstitutions"), useSubstitutions},
        {QStringLiteral("caseSensitive"), caseSensitive},
        {QStringLiteral("onlyFirst"), onlyFirst},
        {QStringLiteral("counterStart"), counterStart},
        {QStringLiteral("counterInterval"), counterInterval},
        {QStringLiteral("counterWidth"), counterWidth},
        {QStringLiteral("logEnabled"), logEnabled},
        {QStringLiteral("logFile"), logFile},
        {QStringLiteral("logAppend"), logAppend},
    };
}

MultiRenamePreset MultiRenamePreset::fromJson(const QJsonObject& object)
{
    const auto stringValue = [&object](const char* key, const QString& fallback) {
        return object.value(QLatin1String(key)).toString(fallback);
    };
    const auto intValue = [&object](const char* key, int fallback) {
        return object.value(QLatin1String(key)).toInt(fallback);
    };
    const auto boolValue = [&object](const char* key, bool fallback) {
        return object.value(QLatin1String(key)).toBool(fallback);
    };
    const auto longValue = [&object](const char* key, qint64 fallback) {
        const QJsonValue value = object.value(QLatin1String(key));
        return value.isUndefined() ? fallback : value.toVariant().toLongLong();
    };

    MultiRenamePreset preset;
    preset.name = stringValue("name", {});
    preset.nameMask = stringValue("nameMask", QStringLiteral("[N]"));
    preset.extMask = stringValue("extMask", QStringLiteral("[E]"));
    preset.nameStyle = intValue("nameStyle", 0);
    preset.extStyle = intValue("extStyle", 0);
    preset.find = stringValue("find", {});
    preset.replace = stringValue("replace", {});
    preset.replaceExtension = boolValue("replaceExtension", true);
    preset.regExp = boolValue("regExp", false);
    preset.useSubstitutions = boolValue("useSubstitutions", true);
    preset.caseSensitive = boolValue("caseSensitive", false);
    preset.onlyFirst = boolValue("onlyFirst", false);
    preset.counterStart = longValue("counterStart", 1);
    preset.counterInterval = longValue("counterInterval", 1);
    preset.counterWidth = intValue("counterWidth", 0);
    preset.logEnabled = boolValue("logEnabled", false);
    preset.logFile = stringValue("logFile", {});
    preset.logAppend = boolValue("logAppend", false);
    return preset;
}

} // namespace fc
