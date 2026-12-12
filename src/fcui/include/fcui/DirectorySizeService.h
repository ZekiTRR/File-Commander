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

    // When disabled, no sizes are computed and cached values are dropped
    // (sizesCleared is emitted so views can repaint with placeholders).
    void setEnabled(bool enabled);
    [[nodiscard]] bool isEnabled() const noexcept { return m_enabled; }

    // Internal callback from workers; runs on the GUI thread.
    void onSizeReady(const QString& path, quint64 size);

signals:
    void sizeReady(const QString& path, quint64 size);
    void sizesCleared();

private:
    QThreadPool m_pool;
    QHash<QString, std::uint64_t> m_cache;
    QSet<QString> m_inFlight;
    QSet<QString> m_failed;
    bool m_enabled = true;
};

} // namespace fc
