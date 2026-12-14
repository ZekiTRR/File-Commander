#include "fccore/PathUtils.h"

#include <QDir>

namespace fc {
namespace {

// Below MAX_PATH (260 including the terminator) with headroom for a
// component appended later; used for both drive and UNC paths.
constexpr qsizetype longPathThreshold = 248;

bool startsWithCi(const QString& text, const QString& prefix)
{
    return text.startsWith(prefix, Qt::CaseInsensitive);
}

// The helpers below take native-separator paths.
bool hasExtendedPrefixNative(const QString& native)
{
    return startsWithCi(native, QStringLiteral("\\\\?\\"));
}

bool isDevicePathNative(const QString& native)
{
    return native.startsWith(QStringLiteral("\\\\.\\"));
}

bool isNtPathNative(const QString& native)
{
    return startsWithCi(native, QStringLiteral("\\??\\"));
}

bool isUncNative(const QString& native)
{
    return native.startsWith(QStringLiteral("\\\\")) && !isDevicePathNative(native)
        && !hasExtendedPrefixNative(native);
}

bool isDriveAbsoluteNative(const QString& native)
{
    if (native.size() < 3 || native[1] != u':')
    {
        return false;
    }
    const QChar letter = native[0];
    const bool asciiLetter = (letter >= u'A' && letter <= u'Z') || (letter >= u'a' && letter <= u'z');
    return asciiLetter && native[2] == u'\\';
}

bool needsExtendedPrefixNative(const QString& native)
{
    if (native.isEmpty() || hasExtendedPrefixNative(native) || isDevicePathNative(native)
        || isNtPathNative(native))
    {
        return false;
    }
    if (!isDriveAbsoluteNative(native) && !isUncNative(native))
    {
        return false;
    }
    return native.size() > longPathThreshold;
}

QString toExtendedNative(const QString& native)
{
    if (native.isEmpty() || hasExtendedPrefixNative(native) || isDevicePathNative(native)
        || isNtPathNative(native))
    {
        return native;
    }
    if (isUncNative(native))
    {
        return QStringLiteral("\\\\?\\UNC\\") + native.mid(2);
    }
    if (isDriveAbsoluteNative(native))
    {
        return QStringLiteral("\\\\?\\") + native;
    }
    return native;
}

} // namespace

std::wstring_view wideView(const QString& text) noexcept
{
    static_assert(sizeof(wchar_t) == sizeof(char16_t), "wchar_t must be UTF-16 on Windows");
    return std::wstring_view(reinterpret_cast<const wchar_t*>(text.utf16()),
                             static_cast<std::size_t>(text.size()));
}

QString toWin32Path(const QString& path)
{
    const QString native = QDir::toNativeSeparators(path);
    if (needsExtendedPrefixNative(native))
    {
        return toExtendedNative(native);
    }
    return native;
}

QString toExtendedWin32Path(const QString& path)
{
    return toExtendedNative(QDir::toNativeSeparators(path));
}

bool needsWin32ExtendedPrefix(const QString& path)
{
    return needsExtendedPrefixNative(QDir::toNativeSeparators(path));
}

bool hasWin32ExtendedPrefix(const QString& path)
{
    return hasExtendedPrefixNative(QDir::toNativeSeparators(path));
}

QString stripWin32ExtendedPrefix(const QString& path)
{
    const QString native = QDir::toNativeSeparators(path);
    if (startsWithCi(native, QStringLiteral("\\\\?\\UNC\\")))
    {
        return QStringLiteral("\\\\") + native.mid(8);
    }
    if (hasExtendedPrefixNative(native))
    {
        return native.mid(4);
    }
    return native;
}

QString joinPath(const QString& directory, const QString& name)
{
    if (directory.isEmpty())
    {
        return name;
    }
    const QChar last = directory.back();
    if (last == u'/' || last == u'\\')
    {
        return directory + name;
    }
    return directory + u'/' + name;
}

bool isRootPath(const QString& path)
{
    const QString p = QDir::fromNativeSeparators(stripWin32ExtendedPrefix(path));
    if (p == QStringLiteral("/"))
    {
        return true;
    }
    if (p.size() == 2 && p[1] == u':')
    {
        return true;
    }
    if (p.size() == 3 && p[1] == u':' && p[2] == u'/')
    {
        return true;
    }
    if (p.startsWith(QStringLiteral("//")))
    {
        const qsizetype serverEnd = p.indexOf(u'/', 2);
        if (serverEnd < 0)
        {
            return true;
        }
        const qsizetype shareEnd = p.indexOf(u'/', serverEnd + 1);
        return shareEnd < 0;
    }
    return false;
}

QString rootPathOf(const QString& path)
{
    const QString p = QDir::cleanPath(QDir::fromNativeSeparators(stripWin32ExtendedPrefix(path)));
    if (p.size() >= 2 && p[1] == u':')
    {
        return p.left(2) + u'/';
    }
    if (p.startsWith(QStringLiteral("//")))
    {
        const qsizetype serverEnd = p.indexOf(u'/', 2);
        if (serverEnd > 0)
        {
            const qsizetype shareEnd = p.indexOf(u'/', serverEnd + 1);
            return shareEnd < 0 ? p : p.left(shareEnd);
        }
        return p;
    }
    return QStringLiteral("/");
}

QString parentDirectory(const QString& path)
{
    QString p = QDir::fromNativeSeparators(stripWin32ExtendedPrefix(path));
    if (p.isEmpty())
    {
        return {};
    }
    p = QDir::cleanPath(p);
    if (isRootPath(p))
    {
        return p;
    }

    const qsizetype slash = p.lastIndexOf(u'/');
    if (slash < 0)
    {
        return {};
    }
    if (slash == 0)
    {
        return QStringLiteral("/");
    }
    if (slash == 2 && p[1] == u':')
    {
        return p.left(3); // "C:/"
    }
    return p.left(slash);
}

namespace {

// Shared normalisation for containment checks: '/' separators, no \\?\
// prefix, no trailing separator (except a lone root), and QDir cleanup only
// for paths that are not scheme URLs.
QString containmentKey(const QString& path)
{
    QString result = QDir::fromNativeSeparators(stripWin32ExtendedPrefix(path));
    if (!result.contains(QStringLiteral("://")))
    {
        result = QDir::cleanPath(result);
    }
    while (result.size() > 1 && result.endsWith(u'/'))
    {
        result.chop(1);
    }
    return result;
}

} // namespace

bool isPathInsideOrEqual(const QString& path, const QString& directory)
{
    if (path.isEmpty() || directory.isEmpty())
    {
        return false;
    }
    const QString candidate = containmentKey(path);
    const QString base = containmentKey(directory);
    if (candidate.compare(base, Qt::CaseInsensitive) == 0)
    {
        return true;
    }
    // The separator boundary keeps "C:/foo2" from counting as inside "C:/foo".
    return candidate.size() > base.size() && candidate.startsWith(base, Qt::CaseInsensitive)
        && candidate.at(base.size()) == u'/';
}

bool isPathInside(const QString& path, const QString& directory)
{
    if (path.isEmpty() || directory.isEmpty())
    {
        return false;
    }
    const QString candidate = containmentKey(path);
    const QString base = containmentKey(directory);
    return candidate.compare(base, Qt::CaseInsensitive) != 0 && candidate.size() > base.size()
        && candidate.startsWith(base, Qt::CaseInsensitive) && candidate.at(base.size()) == u'/';
}

QString redactUrlPassword(const QString& path)
{
    const qsizetype schemeEnd = path.indexOf(QStringLiteral("://"));
    if (schemeEnd < 0)
    {
        return path;
    }
    const qsizetype authorityStart = schemeEnd + 3;
    qsizetype authorityEnd = path.indexOf(u'/', authorityStart);
    if (authorityEnd < 0)
    {
        authorityEnd = path.size();
    }
    const qsizetype at = path.lastIndexOf(u'@', authorityEnd - 1);
    if (at < authorityStart)
    {
        return path; // no userinfo
    }
    const qsizetype colon = path.indexOf(u':', authorityStart);
    if (colon < 0 || colon > at)
    {
        return path; // userinfo without a password (or just host:port)
    }
    return path.left(colon) + path.mid(at);
}

} // namespace fc
