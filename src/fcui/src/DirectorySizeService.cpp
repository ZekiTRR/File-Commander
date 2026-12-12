#include "fcui/DirectorySizeService.h"

#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QMetaObject>
#include <QPointer>
#include <QRunnable>

#include <vector>

namespace fc {
namespace {

std::uint64_t computeDirectorySize(const QString& path)
{
    std::uint64_t total = 0;
    std::vector<QString> pending{path};
    while (!pending.empty())
    {
        const QString current = pending.back();
        pending.pop_back();
        const auto result = win::readDirectory(current);
        if (!result)
        {
            continue;
        }
        for (const Entry& entry : (*result)->entries())
        {
            // FILE_ATTRIBUTE_REPARSE_POINT (0x400): never descend into
            // junctions/symlinks (cycles would loop forever).
            if (entry.kind == EntryKind::Directory && (entry.attributes & 0x00000400U) == 0)
            {
                pending.push_back(joinPath(current, (*result)->name(entry).toString()));
            }
            else if (entry.kind == EntryKind::File)
            {
                total += entry.size;
            }
        }
    }
    return total;
}

class DirectorySizeRunnable final : public QRunnable
{
public:
    DirectorySizeRunnable(QPointer<DirectorySizeService> service, QString path)
        : m_service(std::move(service))
        , m_path(std::move(path))
    {
    }

    void run() override
    {
        const std::uint64_t size = computeDirectorySize(m_path);
        const QPointer<DirectorySizeService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, path = m_path, size] {
                if (service != nullptr)
                {
                    service->onSizeReady(path, static_cast<quint64>(size));
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<DirectorySizeService> m_service;
    QString m_path;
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
    const auto it = m_cache.constFind(path);
    if (it == m_cache.constEnd())
    {
        return std::nullopt;
    }
    return *it;
}

void DirectorySizeService::request(const QString& path)
{
    if (!m_enabled || path.isEmpty() || m_cache.contains(path) || m_inFlight.contains(path) || m_failed.contains(path))
    {
        return;
    }
    m_inFlight.insert(path);
    m_pool.start(new DirectorySizeRunnable(this, path));
}

void DirectorySizeService::onSizeReady(const QString& path, quint64 size)
{
    m_inFlight.remove(path);
    if (!m_enabled)
    {
        return; // computed while enabled, but sizes are off now: drop it
    }
    m_cache.insert(path, size);
    emit sizeReady(path, size);
}

} // namespace fc
