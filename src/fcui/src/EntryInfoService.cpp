#include "fcui/EntryInfoService.h"

#include "fcwin/DirectoryReader.h"
#include "fcwin/FileMetadata.h"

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
    EntryHashRunnable(QPointer<EntryInfoService> service, QString path)
        : m_service(std::move(service))
        , m_path(std::move(path))
    {
    }

    void run() override
    {
        const QString hash = win::fileSha256(m_path).value_or(QString{});
        const QPointer<EntryInfoService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, path = m_path, hash] {
                if (service != nullptr)
                {
                    service->onHashReady(path, hash);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<EntryInfoService> m_service;
    QString m_path;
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
    const auto it = m_cache.constFind(path);
    if (it == m_cache.constEnd())
    {
        return std::nullopt;
    }
    return *it;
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

std::optional<QString> EntryInfoService::cachedHash(const QString& path) const
{
    const auto it = m_hashCache.constFind(path);
    if (it == m_hashCache.constEnd())
    {
        return std::nullopt;
    }
    return *it;
}

void EntryInfoService::requestHash(const QString& path)
{
    if (path.isEmpty() || m_hashCache.contains(path) || m_hashInFlight.contains(path) ||
        !QFileInfo(path).isFile())
    {
        return;
    }
    m_hashInFlight.insert(path);
    m_hashPool.start(new EntryHashRunnable(this, path));
}

void EntryInfoService::onInfoReady(const QString& path, const EntryInfo& info)
{
    m_inFlight.remove(path);
    m_cache.insert(path, info);
    emit infoReady(path);
}

void EntryInfoService::onHashReady(const QString& path, const QString& hash)
{
    m_hashInFlight.remove(path);
    // An empty hash means fileSha256 failed; caching it avoids re-hashing on
    // every repaint.
    m_hashCache.insert(path, hash);
    emit hashReady(path);
}

} // namespace fc
