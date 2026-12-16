#include "fcui/IconResolver.h"

#include "fcui/ActionIcons.h"
#include "fcwin/IconLibrary.h"

#include <QCoreApplication>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPixmapCache>
#include <QPointF>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QRectF>
#include <QSize>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#endif

namespace fc {
namespace {

int boundedLogicalSize(int size)
{
    return std::clamp(size, 1, 512);
}

qreal boundedDpr(qreal dpr)
{
    return std::isfinite(dpr) && dpr > 0.0 ? std::clamp(dpr, 0.5, 8.0) : 1.0;
}

QString dprKey(qreal dpr)
{
    return QString::number(qRound64(boundedDpr(dpr) * 1000.0));
}

QString expandEnvironmentVariables(QString path)
{
    const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    static const QRegularExpression variable(QStringLiteral("%([^%]+)%"));
    QRegularExpressionMatchIterator matches = variable.globalMatch(path);
    QList<QRegularExpressionMatch> replacements;
    while (matches.hasNext())
    {
        replacements.append(matches.next());
    }
    for (auto it = replacements.crbegin(); it != replacements.crend(); ++it)
    {
        const QRegularExpressionMatch& match = *it;
        const QString name = match.captured(1);
        QString value;
        bool found = environment.contains(name);
        if (found)
        {
            value = environment.value(name);
        }
#ifdef Q_OS_WIN
        else
        {
            // Windows environment names are case-insensitive; QProcessEnvironment
            // lookup follows the native platform's convention, but this also
            // covers callers that supplied a differently-cased name.
            for (const QString& key : environment.keys())
            {
                if (key.compare(name, Qt::CaseInsensitive) == 0)
                {
                    value = environment.value(key);
                    found = true;
                    break;
                }
            }
        }
#endif
        if (found)
        {
            path.replace(match.capturedStart(), match.capturedLength(), value);
        }
    }
    return path;
}

QString normalizedPath(const QString& rawPath)
{
    QFileInfo info(rawPath);
    QString path = info.exists() ? info.canonicalFilePath() : info.absoluteFilePath();
    if (path.isEmpty())
    {
        path = rawPath;
    }
    path = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    path = path.toCaseFolded();
#endif
    return path;
}

QString pathCacheIdentity(const QString& path)
{
    const QFileInfo info(path);
    const QString modified = info.exists() ? QString::number(info.lastModified().toMSecsSinceEpoch())
                                           : QStringLiteral("missing");
    const QString size = info.exists() ? QString::number(info.size()) : QStringLiteral("0");
    return normalizedPath(path) + QStringLiteral(":") + modified + QStringLiteral(":") + size;
}

QString iconCacheKey(const QString& identity, int index, int logicalSize, qreal dpr)
{
    return QStringLiteral("icon:%1:%2:%3:%4").arg(identity).arg(index).arg(logicalSize).arg(dprKey(dpr));
}

bool canUsePixmapCache()
{
    const QGuiApplication* app = qobject_cast<const QGuiApplication*>(QCoreApplication::instance());
    return app != nullptr && QThread::currentThread() == app->thread();
}

QPixmap renderPixmap(const QIcon& icon, int logicalSize, qreal dpr)
{
    if (icon.isNull())
    {
        return {};
    }
    const int size = boundedLogicalSize(logicalSize);
    const qreal ratio = boundedDpr(dpr);
    const QSize physicalSize(qMax(1, qRound(size * ratio)), qMax(1, qRound(size * ratio)));
    QPixmap pixmap = icon.pixmap(QSize(size, size), ratio);
    if (pixmap.isNull())
    {
        return {};
    }
    if (pixmap.size() != physicalSize)
    {
        pixmap = pixmap.scaled(physicalSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    pixmap.setDevicePixelRatio(ratio);
    return pixmap;
}

QIcon cachedIcon(const QString& identity,
                 int index,
                 int logicalSize,
                 qreal dpr,
                 const QIcon& source)
{
    if (source.isNull())
    {
        return {};
    }
    const int size = boundedLogicalSize(logicalSize);
    const qreal ratio = boundedDpr(dpr);
    const QString key = iconCacheKey(identity, index, size, ratio);
    QPixmap pixmap;
    const bool canUseCache = canUsePixmapCache();
    if (canUseCache && QPixmapCache::find(key, &pixmap))
    {
        return QIcon(pixmap);
    }
    pixmap = renderPixmap(source, size, ratio);
    if (pixmap.isNull())
    {
        return {};
    }
    if (canUseCache)
    {
        QPixmapCache::insert(key, pixmap);
    }
    return QIcon(pixmap);
}

QIcon loadExplicitIcon(const QString& path, int index, const QString& baseDirectory)
{
    const QString trimmed = path.trimmed();
    if (trimmed.startsWith(QStringLiteral("builtin:"), Qt::CaseInsensitive))
    {
        const QString id = trimmed.mid(QStringLiteral("builtin:").size()).trimmed();
        return id.isEmpty() ? QIcon{} : actionIcons::iconForActionId(id);
    }
    const QString resolved = IconResolver::resolvePath(trimmed, baseDirectory);
    if (resolved.isEmpty() || index < 0)
    {
        return {};
    }
    return win::loadLibraryIcon(resolved, index, 0);
}

#ifdef Q_OS_WIN

class ComApartment final
{
public:
    ComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))
    {
    }

    ~ComApartment()
    {
        if (SUCCEEDED(m_result))
        {
            CoUninitialize();
        }
    }

    [[nodiscard]] bool usable() const noexcept
    {
        return SUCCEEDED(m_result) || m_result == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT m_result;
};

struct IconHandle final
{
    HICON value = nullptr;
    ~IconHandle()
    {
        if (value != nullptr)
        {
            DestroyIcon(value);
        }
    }
};

QIcon iconFromHIcon(HICON icon)
{
    if (icon == nullptr)
    {
        return {};
    }
    const QImage image = QImage::fromHICON(icon);
    return image.isNull() ? QIcon{} : QIcon(QPixmap::fromImage(image));
}

QIcon extractResourceIcon(const QString& path, int index)
{
    if (path.isEmpty())
    {
        return {};
    }
    IconHandle large;
    IconHandle smallIcon;
    const UINT count =
        ExtractIconExW(reinterpret_cast<LPCWSTR>(path.utf16()), index, &large.value, &smallIcon.value, 1);
    if (count == 0)
    {
        return {};
    }
    return iconFromHIcon(large.value != nullptr ? large.value : smallIcon.value);
}

QIcon associatedIcon(const QString& extension)
{
    if (extension.isEmpty())
    {
        return {};
    }
    const QString suffix = extension.startsWith(u'.') ? extension : QStringLiteral(".") + extension;
    const QString sampleName = QStringLiteral("fc-icon-probe") + suffix;
    SHFILEINFOW info{};
    const DWORD flags = SHGFI_ICON | SHGFI_USEFILEATTRIBUTES | SHGFI_LARGEICON;
    if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(sampleName.utf16()), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info), flags)
            == 0
        || info.hIcon == nullptr)
    {
        return {};
    }
    IconHandle handle{info.hIcon};
    return iconFromHIcon(handle.value);
}

struct ShortcutInfo
{
    QString target;
    QString iconPath;
    int iconIndex = 0;
};

ShortcutInfo readShortcut(const QString& linkPath, const QString& baseDirectory)
{
    ShortcutInfo result;
    ComApartment apartment;
    if (!apartment.usable())
    {
        return result;
    }

    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link)
    {
        return result;
    }
    Microsoft::WRL::ComPtr<IPersistFile> persistFile;
    if (FAILED(link.As(&persistFile))
        || FAILED(persistFile->Load(reinterpret_cast<LPCWSTR>(linkPath.utf16()), STGM_READ)))
    {
        return result;
    }

    std::vector<wchar_t> buffer(32768, L'\0');
    WIN32_FIND_DATAW findData{};
    if (SUCCEEDED(link->GetPath(buffer.data(), static_cast<int>(buffer.size()), &findData, SLGP_UNCPRIORITY))
        && buffer.front() != L'\0')
    {
        result.target = IconResolver::resolvePath(QString::fromWCharArray(buffer.data()), QFileInfo(linkPath).absolutePath());
        if (result.target.isEmpty())
        {
            result.target = IconResolver::resolvePath(QString::fromWCharArray(buffer.data()), baseDirectory);
        }
    }

    std::fill(buffer.begin(), buffer.end(), L'\0');
    if (SUCCEEDED(link->GetIconLocation(buffer.data(), static_cast<int>(buffer.size()), &result.iconIndex))
        && buffer.front() != L'\0')
    {
        const QString iconLocation = QString::fromWCharArray(buffer.data());
        result.iconPath = IconResolver::resolvePath(iconLocation, QFileInfo(linkPath).absolutePath());
    }
    return result;
}

#endif // Q_OS_WIN

QIcon automaticTargetIcon(const QString& rawTarget,
                          const QString& baseDirectory,
                          int logicalSize,
                          qreal dpr,
                          int shortcutDepth = 0)
{
    const QString target = IconResolver::resolvePath(rawTarget, baseDirectory);
    if (target.isEmpty())
    {
        return {};
    }
    const QString suffix = QFileInfo(target).suffix().toLower();

    if (suffix == QStringLiteral("lnk"))
    {
#ifdef Q_OS_WIN
        if (shortcutDepth >= 8)
        {
            return associatedIcon(QStringLiteral(".lnk"));
        }
        const ShortcutInfo shortcut = readShortcut(target, baseDirectory);
        if (!shortcut.iconPath.isEmpty())
        {
            QIcon custom = extractResourceIcon(shortcut.iconPath, shortcut.iconIndex);
            if (custom.isNull())
            {
                custom = win::loadLibraryIcon(shortcut.iconPath, shortcut.iconIndex, qRound(logicalSize * boundedDpr(dpr)));
            }
            if (!custom.isNull())
            {
                return custom;
            }
        }
        if (!shortcut.target.isEmpty())
        {
            QIcon targetIcon = automaticTargetIcon(shortcut.target, {}, logicalSize, dpr, shortcutDepth + 1);
            if (!targetIcon.isNull())
            {
                return targetIcon;
            }
        }
        return associatedIcon(QStringLiteral(".lnk"));
#else
        return {};
#endif
    }

    if (suffix == QStringLiteral("exe"))
    {
#ifdef Q_OS_WIN
        if (QIcon icon = extractResourceIcon(target, 0); !icon.isNull())
        {
            return icon;
        }
#endif
        return win::loadLibraryIcon(target, 0, qRound(logicalSize * boundedDpr(dpr)));
    }

    if (suffix == QStringLiteral("lua") || suffix == QStringLiteral("py") || suffix == QStringLiteral("ps1")
        || suffix == QStringLiteral("bat") || suffix == QStringLiteral("cmd"))
    {
#ifdef Q_OS_WIN
        return associatedIcon(QStringLiteral(".") + suffix);
#else
        return {};
#endif
    }
    return {};
}

QString targetCacheIdentity(const QString& targetPath, const QString& baseDirectory)
{
    const QString target = IconResolver::resolvePath(targetPath, baseDirectory);
    return target.isEmpty() ? QString{} : pathCacheIdentity(target);
}

} // namespace

QString IconResolver::resolvePath(const QString& path, const QString& baseDirectory)
{
    const QString expanded = expandEnvironmentVariables(path.trimmed());
    if (expanded.isEmpty() || expanded.startsWith(QStringLiteral("builtin:"), Qt::CaseInsensitive))
    {
        return expanded;
    }

    const QString native = QDir::fromNativeSeparators(expanded);
    const QFileInfo info(native);
    if (info.isAbsolute())
    {
        return QDir::cleanPath(info.absoluteFilePath());
    }

    const QString base = expandEnvironmentVariables(baseDirectory.trimmed());
    const QString directory = base.isEmpty() ? QDir::currentPath() : base;
    const QString relativePath = QDir::cleanPath(QDir(directory).absoluteFilePath(native));
    const bool containsPathSeparator = native.contains(u'/') || native.contains(u'\\') || native.contains(u':');
    if (!containsPathSeparator && !QFileInfo::exists(relativePath))
    {
        const QString executable = QStandardPaths::findExecutable(native);
        if (!executable.isEmpty())
        {
            return QDir::cleanPath(executable);
        }
    }

    return relativePath;
}

QIcon IconResolver::resolve(const QString& explicitPath,
                            int iconIndex,
                            const QIcon& actionIcon,
                            const QString& targetPath,
                            const QString& baseDirectory,
                            int logicalSize,
                            qreal devicePixelRatio,
                            const QIcon& fallback)
{
    const int size = boundedLogicalSize(logicalSize);
    const qreal dpr = boundedDpr(devicePixelRatio);
    QPixmap pixmap;

    const QString trimmedExplicit = explicitPath.trimmed();
    if (!trimmedExplicit.isEmpty())
    {
        QString identity;
        QString resolvedExplicit;
        if (trimmedExplicit.startsWith(QStringLiteral("builtin:"), Qt::CaseInsensitive))
        {
            identity = QStringLiteral("builtin:") + trimmedExplicit.mid(QStringLiteral("builtin:").size());
        }
        else
        {
            resolvedExplicit = resolvePath(trimmedExplicit, baseDirectory);
            identity = pathCacheIdentity(resolvedExplicit);
        }
        const QString key = iconCacheKey(identity, iconIndex, size, dpr);
        if (canUsePixmapCache() && QPixmapCache::find(key, &pixmap))
        {
            return QIcon(pixmap);
        }
        QIcon explicitIcon = loadExplicitIcon(trimmedExplicit, iconIndex, baseDirectory);
        if (!explicitIcon.isNull())
        {
            return cachedIcon(identity, iconIndex, size, dpr, explicitIcon);
        }
    }

    if (!actionIcon.isNull())
    {
        return cachedIcon(QStringLiteral("action:%1").arg(actionIcon.cacheKey()), 0, size, dpr, actionIcon);
    }

    if (!targetPath.trimmed().isEmpty())
    {
        const QString identity = targetCacheIdentity(targetPath, baseDirectory);
        const QString key = iconCacheKey(identity, 0, size, dpr);
        const bool canUseCache = !identity.isEmpty() && canUsePixmapCache();
        if (canUseCache && QPixmapCache::find(key, &pixmap))
        {
            return QIcon(pixmap);
        }
        const QIcon automatic = automaticTargetIcon(targetPath, baseDirectory, size, dpr);
        if (!automatic.isNull())
        {
            const QIcon result = cachedIcon(identity, 0, size, dpr, automatic);
            if (canUseCache && !result.isNull())
            {
                pixmap = renderPixmap(result, size, dpr);
                if (!pixmap.isNull())
                {
                    QPixmapCache::insert(key, pixmap);
                }
            }
            return result;
        }
    }

    if (!fallback.isNull())
    {
        return cachedIcon(QStringLiteral("fallback:%1").arg(fallback.cacheKey()), 0, size, dpr, fallback);
    }
    return {};
}

QIcon IconResolver::withWarning(const QIcon& icon, int logicalSize, qreal devicePixelRatio)
{
    if (icon.isNull())
    {
        return {};
    }
    const int size = boundedLogicalSize(logicalSize);
    const qreal dpr = boundedDpr(devicePixelRatio);
    const QString key = QStringLiteral("icon:warning:%1:%2:%3").arg(icon.cacheKey()).arg(size).arg(dprKey(dpr));
    QPixmap pixmap;
    const bool canUseCache = canUsePixmapCache();
    if (canUseCache && QPixmapCache::find(key, &pixmap))
    {
        return QIcon(pixmap);
    }

    pixmap = renderPixmap(icon, size, dpr);
    if (pixmap.isNull())
    {
        return {};
    }
    QPainter painter(&pixmap);
    const qreal badgeSize = size * 0.42;
    const qreal margin = size * 0.025;
    const QRectF badgeRect(size - badgeSize - margin, size - badgeSize - margin, badgeSize, badgeSize);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setOpacity(0.78);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(205, 45, 45, 235));
    painter.drawEllipse(badgeRect);
    painter.setOpacity(1.0);
    QPen markPen{QColor(Qt::white)};
    markPen.setWidthF(qMax(1.0, size * 0.075));
    markPen.setCapStyle(Qt::RoundCap);
    painter.setPen(markPen);
    const qreal centerX = badgeRect.center().x();
    painter.drawLine(QPointF(centerX, badgeRect.top() + badgeSize * 0.26),
                     QPointF(centerX, badgeRect.top() + badgeSize * 0.57));
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::white);
    painter.drawEllipse(QPointF(centerX, badgeRect.top() + badgeSize * 0.75), qMax(0.65, size * 0.035),
                        qMax(0.65, size * 0.035));
    painter.end();
    pixmap.setDevicePixelRatio(dpr);
    if (canUseCache)
    {
        QPixmapCache::insert(key, pixmap);
    }
    return QIcon(pixmap);
}

} // namespace fc
