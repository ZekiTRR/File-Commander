// WIN32_LEAN_AND_MEAN / NOMINMAX must be set before windows.h (included
// below, Windows only) so its macros cannot clash with the Qt and STL headers.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "fcui/DirectorySizeService.h"

#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QDebug>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QSet>

#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace fc {
namespace {

// FILE_ATTRIBUTE_REPARSE_POINT (0x400); named here because the rest of this
// file deals in Entry attributes from DirectoryReader snapshots.
constexpr std::uint32_t kReparsePointAttribute = 0x00000400U;

// Identity key for cycle protection: the directory's FILE_ID (volume serial
// + file index) via a handle opened without FILE_FLAG_OPEN_REPARSE_POINT, so
// a junction and its target share one key. Falls back to the canonical path
// when no usable FILE_ID exists. Empty when neither is available.
QString directoryIdentity(const QString& path)
{
#ifdef Q_OS_WIN
    const QString win32Path = toWin32Path(path);
    HANDLE raw = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                             0,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr,
                             OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS,
                             nullptr);
    if (raw != INVALID_HANDLE_VALUE)
    {
        BY_HANDLE_FILE_INFORMATION info{};
        const BOOL ok = GetFileInformationByHandle(raw, &info);
        CloseHandle(raw);
        if (ok != FALSE && (info.nFileIndexHigh != 0 || info.nFileIndexLow != 0))
        {
            return QStringLiteral("id:%1:%2:%3")
                .arg(info.dwVolumeSerialNumber)
                .arg(info.nFileIndexHigh)
                .arg(info.nFileIndexLow);
        }
    }
#endif
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QString{} : QStringLiteral("path:") + canonical.toLower();
}

struct DirectorySizeResult
{
    std::uint64_t size = 0;
    // True when a limit (depth or entries) stopped the walk early; `size`
    // is then a partial sum and must not be presented as exact.
    bool truncated = false;
};

struct PendingDirectory
{
    QString path;
    std::size_t depth = 0; // 0 for the requested root
};

DirectorySizeResult computeDirectorySize(const QString& path, bool followReparsePoints, std::size_t maxDepth,
                                         std::size_t maxEntries)
{
    DirectorySizeResult result;
    std::vector<PendingDirectory> pending{{path, 0}};
    QSet<QString> visited;
    std::size_t entriesSeen = 0;

    while (!pending.empty() && !result.truncated)
    {
        PendingDirectory current = std::move(pending.back());
        pending.pop_back();

        if (maxEntries > 0 && entriesSeen >= maxEntries)
        {
            result.truncated = true;
            break;
        }
        const QString identity = directoryIdentity(current.path);
        if (!identity.isEmpty())
        {
            if (visited.contains(identity))
            {
                continue; // already walked (reparse cycle or repeated target)
            }
            visited.insert(identity);
        }

        const auto listing = win::readDirectory(current.path);
        if (!listing)
        {
            continue;
        }
        for (const Entry& entry : (*listing)->entries())
        {
            if (maxEntries > 0 && entriesSeen >= maxEntries)
            {
                result.truncated = true;
                break;
            }
            ++entriesSeen;

            if (entry.kind == EntryKind::Directory)
            {
                const bool isReparsePoint = (entry.attributes & kReparsePointAttribute) != 0;
                if (isReparsePoint && !followReparsePoints)
                {
                    continue; // policy: never enter reparse-point directories
                }
                if (current.depth + 1 > maxDepth)
                {
                    result.truncated = true;
                    break;
                }
                pending.push_back(
                    PendingDirectory{joinPath(current.path, (*listing)->name(entry).toString()), current.depth + 1});
            }
            else if (entry.kind == EntryKind::File)
            {
                result.size = entry.size > std::numeric_limits<std::uint64_t>::max() - result.size
                                  ? std::numeric_limits<std::uint64_t>::max()
                                  : result.size + entry.size;
            }
        }
    }
    return result;
}

class DirectorySizeRunnable final : public QRunnable
{
public:
    DirectorySizeRunnable(QPointer<DirectorySizeService> service, QString path, bool followReparsePoints,
                          std::size_t maxDepth, std::size_t maxEntries)
        : m_service(std::move(service))
        , m_path(std::move(path))
        , m_followReparsePoints(followReparsePoints)
        , m_maxDepth(maxDepth)
        , m_maxEntries(maxEntries)
    {
    }

    void run() override
    {
        const DirectorySizeResult result =
            computeDirectorySize(m_path, m_followReparsePoints, m_maxDepth, m_maxEntries);
        const QPointer<DirectorySizeService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, path = m_path, size = result.size, truncated = result.truncated] {
                if (service != nullptr)
                {
                    service->onSizeComputed(path, static_cast<quint64>(size), truncated);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<DirectorySizeService> m_service;
    QString m_path;
    bool m_followReparsePoints;
    std::size_t m_maxDepth;
    std::size_t m_maxEntries;
};

} // namespace

DirectorySizeService::DirectorySizeService(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(2);
}

DirectorySizeService::~DirectorySizeService()
{
    m_pool.clear();
    m_pool.waitForDone();
}

void DirectorySizeService::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
    {
        return;
    }
    m_enabled = enabled;
    if (!enabled)
    {
        m_cache.clear();
        m_inFlight.clear();
        m_failed.clear();
        m_pool.clear();
        emit sizesCleared();
    }
}

std::optional<std::uint64_t> DirectorySizeService::cachedSize(const QString& path) const
{
    if (!m_enabled)
    {
        return std::nullopt;
    }
    // object() also refreshes the entry's LRU position on a hit.
    if (const std::uint64_t* cached = m_cache.object(path))
    {
        return *cached;
    }
    return std::nullopt;
}

void DirectorySizeService::request(const QString& path)
{
    if (!m_enabled || path.isEmpty() || m_cache.contains(path) || m_inFlight.contains(path) || m_failed.contains(path))
    {
        return;
    }
    m_inFlight.insert(path);
    m_pool.start(new DirectorySizeRunnable(this, path, m_followReparsePoints, m_maxDepth, m_maxEntries));
}

void DirectorySizeService::onSizeReady(const QString& path, quint64 size)
{
    onSizeComputed(path, size, false);
}

void DirectorySizeService::onSizeComputed(const QString& path, quint64 size, bool truncated)
{
    m_inFlight.remove(path);
    if (!m_enabled)
    {
        return; // computed while enabled, but sizes are off now: drop it
    }
    if (truncated)
    {
        // A limit stopped the walk: keep the partial sum out of the cache
        // and remember the failure so repeated requests do not re-walk
        // the same oversized tree for every repaint. Bounded LRU set.
        m_failed.insert(path, new char(1));
        qWarning() << "DirectorySizeService: size computation truncated for" << path;
        emit sizeUnavailable(path);
        return;
    }
    const qsizetype cost = kSizeEntryOverheadBytes + 2 * path.size();
    m_cache.insert(path, new std::uint64_t(static_cast<std::uint64_t>(size)), cost);
    emit sizeReady(path, size);
}

} // namespace fc
