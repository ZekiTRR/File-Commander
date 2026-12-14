#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>

#include <cstdint>
#include <optional>

namespace fc {

// Cheap per-entry metadata for file-list columns; childCount is only set for
// directories (hasChildCount is false otherwise, or when the read failed).
struct EntryInfo
{
    QString owner;
    QString version;        // FileVersion string
    QString manufacturer;   // CompanyName
    quint64 childCount = 0; // immediate children for directories
    bool hasChildCount = false;
};

// Computes owner/version/manufacturer/child-count and file hashes on small
// worker pools and caches the results. Requests are deduplicated; the UI
// never waits for a result.
class EntryInfoService final : public QObject
{
    Q_OBJECT

public:
    explicit EntryInfoService(QObject* parent = nullptr);
    ~EntryInfoService() override;

    EntryInfoService(const EntryInfoService&) = delete;
    EntryInfoService& operator=(const EntryInfoService&) = delete;

    // Owner/version/manufacturer/child-count (cheap metadata, one worker task per path)
    [[nodiscard]] std::optional<EntryInfo> cachedInfo(const QString& path) const;
    void request(const QString& path);

    // File hashing (potentially slow, separate single-thread pool). The
    // algorithm names are the ones accepted by win::hashFile(); the first
    // entry is the default.
    [[nodiscard]] static QStringList supportedHashAlgorithms();

    // Selects the hash algorithm by name (case-insensitive); an unsupported
    // name falls back to "SHA256". Changing the algorithm clears the cached
    // digests so they are recomputed with the new one. Default: "SHA256".
    void setHashAlgorithm(const QString& algorithm);
    [[nodiscard]] QString hashAlgorithm() const;

    [[nodiscard]] std::optional<QString> cachedHash(const QString& path) const;
    void requestHash(const QString& path);

    // Internal callbacks from workers; run on the GUI thread.
    void onInfoReady(const QString& path, const EntryInfo& info);
    void onHashReady(const QString& path, const QString& hash, const QString& algorithm);

signals:
    void infoReady(const QString& path);
    void hashReady(const QString& path);

private:
    QThreadPool m_pool;        // max 2 threads, info tasks
    QThreadPool m_hashPool;    // max 1 thread, hash tasks
    QHash<QString, EntryInfo> m_cache;
    QHash<QString, QString> m_hashCache;
    QSet<QString> m_inFlight;
    QSet<QString> m_hashInFlight;
    QString m_hashAlgorithm = QStringLiteral("SHA256");
};

} // namespace fc
