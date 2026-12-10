#include "fccore/PathUtils.h"

#include <QDir>

namespace fc {
namespace {

constexpr qsizetype longPathThreshold = 248;

} // namespace

std::wstring_view wideView(const QString& text) noexcept
{
    static_assert(sizeof(wchar_t) == sizeof(char16_t), "wchar_t must be UTF-16 on Windows");
    return std::wstring_view(reinterpret_cast<const wchar_t*>(text.utf16()),
                             static_cast<std::size_t>(text.size()));
}

QString toWin32Path(const QString& path)
{
    QString native = QDir::toNativeSeparators(path);
    if (native.startsWith(QStringLiteral("\\\\?\\")))
    {
        return native;
    }

    if (native.startsWith(QStringLiteral("\\\\")))
    {
        const QString withoutPrefix = native.mid(2);
        if (withoutPrefix.size() + 6 > longPathThreshold)
        {
            return QStringLiteral("\\\\?\\UNC\\") + withoutPrefix;
        }
        return native;
    }

    if (native.size() > longPathThreshold)
    {
        return QStringLiteral("\\\\?\\") + native;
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
    const QString p = QDir::fromNativeSeparators(path);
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
    const QString p = QDir::cleanPath(QDir::fromNativeSeparators(path));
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
    QString p = QDir::fromNativeSeparators(path);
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

} // namespace fc
