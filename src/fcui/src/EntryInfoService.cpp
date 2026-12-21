#include "fcui/EntryInfoService.h"

#include "fcwin/DirectoryReader.h"
#include "fcwin/FileMetadata.h"
#include "fcwin/Hash.h"

#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QStringView>

namespace fc {
namespace {

EntryInfo computeEntryInfo(const QString& path)
{
    EntryInfo info;
    info.owner = win::fileOwner(path).value_or(QString{});
    if (const auto version = win::fileVersion(path))
    {
        info.version = version->version;
        info.manufacturer = version->company;
    }
    if (QFileInfo(path).isDir())
    {
        if (const auto result = win::readDirectory(path))
        {
            quint64 count = 0;
            for (const Entry& entry : (*result)->entries())
            {
                const QStringView name = (*result)->name(entry);
                if (name != QStringView(u"..") && name != QStringView(u"."))
                {
                    ++count;
                }
            }
            info.childCount = count;
            info.hasChildCount = true;
        }
    }
    return info;
}

class EntryInfoRunnable final : public QRunnable
{
public:
    EntryInfoRunnable(QPointer<EntryInfoService> service, QString path)
        : m_service(std::move(service))
        , m_path(std::move(path))
    {
    }

    void run() override
    {
        const EntryInfo info = computeEntryInfo(m_path);
        const QPointer<EntryInfoService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, path = m_path, info] {
                if (service != nullptr)
                {
                    service->onInfoReady(path, info);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<EntryInfoService> m_service;
    QString m_path;
};

class EntryHashRunnable final : public QRunnable
{
public:
    EntryHashRunnable(QPointer<EntryInfoService> service, QString path, QString algorithm)
        : m_service(std::move(service))
        , m_path(std::move(path))
        , m_algorithm(std::move(algorithm))
    {
    }

    void run() override
    {
        const QString hash = win::hashFile(m_path, m_algorithm).value_or(QString{});
        const QPointer<EntryInfoService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, path = m_path, hash, algorithm = m_algorithm] {
                if (service != nullptr)
                {
                    service->onHashReady(path, hash, algorithm);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<EntryInfoService> m_service;
    QString m_path;
    QString m_algorithm;
};

} // namespace

EntryInfoService::EntryInfoService(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(2);
    m_hashPool.setMaxThreadCount(1);
}

EntryInfoService::~EntryInfoService()
{
    m_pool.clear();
    m_hashPool.clear();
    m_pool.waitForDone();
    m_hashPool.waitForDone();
}

std::optional<EntryInfo> EntryInfoService::cachedInfo(const QString& path) const
{
    // object() also refreshes the entry's LRU position on a hit.
    if (const EntryInfo* cached = m_cache.object(path))
    {
        return *cached;
    }
    return std::nullopt;
}

void EntryInfoService::request(const QString& path)
{
    if (path.isEmpty() || m_cache.contains(path) || m_inFlight.contains(path))
    {
        return;
    }
    m_inFlight.insert(path);
    m_pool.start(new EntryInfoRunnable(this, path));
}

QStringList EntryInfoService::supportedHashAlgorithms()
{
    return {
        QStringLiteral("SHA256"),
        QStringLiteral("SHA1"),
        QStringLiteral("SHA512"),
        QStringLiteral("MD5"),
    };
}

void EntryInfoService::setHashAlgorithm(const QString& algorithm)
{
    QString normalized = QStringLiteral("SHA256");
    for (const QString& candidate : supportedHashAlgorithms())
    {
        if (candidate.compare(algorithm, Qt::CaseInsensitive) == 0)
        {
            normalized = candidate;
            break;
        }
    }
    if (normalized == m_hashAlgorithm)
    {
        return;
    }
    m_hashAlgorithm = normalized;
    // Cached digests belong to the previous algorithm; force recomputation.
    m_hashCache.clear();
}

QString EntryInfoService::hashAlgorithm() const
{
    return m_hashAlgorithm;
}

std::optional<QString> EntryInfoService::cachedHash(const QString& path) const
{
    if (const QString* cached = m_hashCache.object(path))
    {
        return *cached;
    }
    return std::nullopt;
}

void EntryInfoService::requestHash(const QString& path)
{
    if (path.isEmpty() || m_hashCache.contains(path) || m_hashInFlight.contains(path) ||
        !QFileInfo(path).isFile())
    {
        return;
    }
    m_hashInFlight.insert(path);
    m_hashPool.start(new EntryHashRunnable(this, path, m_hashAlgorithm));
}

void EntryInfoService::onInfoReady(const QString& path, const EntryInfo& info)
{
    m_inFlight.remove(path);
    const qsizetype chars =
        path.size() + info.owner.size() + info.version.size() + info.manufacturer.size();
    const qsizetype cost = kInfoEntryOverheadBytes + 2 * chars;
    // QCache takes ownership and deletes the entry on eviction.
    m_cache.insert(path, new EntryInfo(info), cost);
    emit infoReady(path);
}

void EntryInfoService::onHashReady(const QString& path, const QString& hash, const QString& algorithm)
{
    m_hashInFlight.remove(path);
    if (algorithm != m_hashAlgorithm)
    {
        // The algorithm changed while this hash was running; the digest is
        // stale and must not be cached under the new algorithm.
        return;
    }
    // An empty hash means hashing failed; caching it avoids re-hashing on
    // every repaint.
    const qsizetype cost = kHashEntryOverheadBytes + 2 * (path.size() + hash.size());
    m_hashCache.insert(path, new QString(hash), cost);
    emit hashReady(path);
}

} // namespace fc
