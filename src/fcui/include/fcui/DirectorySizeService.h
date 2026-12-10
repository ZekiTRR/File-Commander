#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QThreadPool>

#include <cstdint>
#include <optional>

namespace fc {

// Computes directory sizes recursively on a small worker pool and caches the
// results. Requests are deduplicated; the UI never waits for a result.
class DirectorySizeService final : public QObject
{
    Q_OBJECT

public:
    explicit DirectorySizeService(QObject* parent = nullptr);
    ~DirectorySizeService() override;

    DirectorySizeService(const DirectorySizeService&) = delete;
    DirectorySizeService& operator=(const DirectorySizeService&) = delete;

    [[nodiscard]] std::optional<std::uint64_t> cachedSize(const QString& path) const;
    void request(const QString& path);

    // Internal callback from workers; runs on the GUI thread.
    void onSizeReady(const QString& path, quint64 size);

signals:
    void sizeReady(const QString& path, quint64 size);

private:
    QThreadPool m_pool;
    QHash<QString, std::uint64_t> m_cache;
    QSet<QString> m_inFlight;
    QSet<QString> m_failed;
};

} // namespace fc
