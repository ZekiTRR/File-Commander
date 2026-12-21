#pragma once

#include <QCache>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace fc {

// Computes directory sizes recursively on a small worker pool and caches the
// results. Requests are deduplicated; the UI never waits for a result.
//
// Traversal policy (defaults shown): junction/symlink directories below the
// requested root are not entered (setFollowReparsePoints(false)), every
// directory identity (FILE_ID, canonical path as fallback) is walked at most
// once per computation, and collection stops at maxDepth subdirectories
// below the root / maxEntries visited entries. A computation that stops at
// a limit is reported via sizeUnavailable() and is not cached as if it were
// exact. The explicitly requested root itself is always read, even when it
// is a reparse point. Policy setters apply to subsequent requests.
//
// Size results and failed (truncated) paths are kept in bounded LRU caches
// so navigating many directories cannot grow them without limit. All cache
// and request state is touched only on the service's thread (the GUI
// thread); workers only compute and post their results via queued calls.
class DirectorySizeService final : public QObject
{
    Q_OBJECT

public:
    static constexpr std::size_t kDefaultMaxDepth = 64;
    static constexpr std::size_t kDefaultMaxEntries = 250000;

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

    void setFollowReparsePoints(bool follow) { m_followReparsePoints = follow; }
    [[nodiscard]] bool followReparsePoints() const noexcept { return m_followReparsePoints; }

    // Subdirectories below the root that are still entered (0 = files of the
    // root directory only).
    void setMaxDepth(std::size_t maxDepth) { m_maxDepth = maxDepth; }
    [[nodiscard]] std::size_t maxDepth() const noexcept { return m_maxDepth; }

    // Cap on visited entries per computation (0 = no explicit cap).
    void setMaxEntries(std::size_t maxEntries) { m_maxEntries = maxEntries; }
    [[nodiscard]] std::size_t maxEntries() const noexcept { return m_maxEntries; }

    // Internal callbacks from workers; run on the GUI thread.
    void onSizeReady(const QString& path, quint64 size);
    void onSizeComputed(const QString& path, quint64 size, bool truncated);

signals:
    void sizeReady(const QString& path, quint64 size);
    // The computation for `path` hit a traversal limit; no (exact) size is
    // cached for it.
    void sizeUnavailable(const QString& path);
    void sizesCleared();

private:
    // Caches are bounded (OPT-M05): QCache evicts the least recently used
    // entry. The size cache cost is an estimated footprint (fixed overhead
    // plus 2 bytes per path character), which also caps its entry count.
    static constexpr qsizetype kSizeCacheBudgetBytes = 4 * 1024 * 1024; // 4 MiB
    static constexpr qsizetype kSizeEntryOverheadBytes = 512; // <= ~8192 size entries
    static constexpr qsizetype kMaxFailedEntries = 4096;

    QThreadPool m_pool;
    QCache<QString, std::uint64_t> m_cache{kSizeCacheBudgetBytes};
    QSet<QString> m_inFlight;
    QCache<QString, char> m_failed{kMaxFailedEntries};
    bool m_enabled = true;
    bool m_followReparsePoints = false;
    std::size_t m_maxDepth = kDefaultMaxDepth;
    std::size_t m_maxEntries = kDefaultMaxEntries;
};

} // namespace fc
