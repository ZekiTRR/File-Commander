#pragma once

#include <QCache>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>

#include <functional>

namespace fc {

// Outcome of one image decode. "image" is the decoded (possibly
// scaled-to-hint) frame; callers must check "ok" before using it.
struct ImageDecodeResult
{
    bool ok = false;
    QImage image;            // decoded (scaled to hint when smaller and supported)
    QSize sourceSize;        // original pixel size from reader (before scaled decode)
    QString format;          // reader format lower-case, or "wic", or "shell-thumbnail"
    int frameCount = 1;
    int frameIndex = 0;
    bool fromShellThumbnail = false;
    QString error;
};

// Asynchronous image decoder with a sized-result cache.
//
// Decoding (Qt reader, then WIC, then shell thumbnail - see the .cpp)
// runs on the global thread pool via QtConcurrent, so callers on the GUI
// thread never block on file I/O or codec work. Only the most recent
// load() delivers its callback; superseded loads are dropped on
// delivery (generation check) but may still populate the cache.
// Cache hits may invoke the callback synchronously from load().
class ImageDecodeService final : public QObject
{
    Q_OBJECT

public:
    explicit ImageDecodeService(QObject* parent = nullptr);
    ~ImageDecodeService() override;

    using Callback = std::function<void(const ImageDecodeResult&)>;

    // Loads path (optionally scaled to fit hint when hint is valid and smaller;
    // hint QSize() = full size). frameIndex for multi-frame formats.
    // Only the most recent load() delivers its callback; superseded loads are
    // dropped on delivery (generation check) but may still populate the cache.
    // Cache hits may invoke the callback synchronously.
    void load(const QString& path, const QSize& scaledHint, int frameIndex, Callback callback);

    // Fire-and-forget background decode into the same cache (no callback, does not supersede load()).
    void prefetch(const QString& path, const QSize& scaledHint, int frameIndex = 0);

    void setCacheBudgetMb(int megabytes); // clamp 16..2048, default 256; upper bound for the adaptive budget
    // Adapts the effective cache budget to a few decoded frames of the image
    // currently shown (QImage 32-bit ARGB = w*h*4 bytes per frame), clamped
    // between 16 MiB and the configured viewer/cacheMb limit. imageSize is in
    // pixels; dpr scales logical sizes on high-DPI screens. An invalid/empty
    // size (or non-positive dpr) falls back to the configured limit.
    void setAdaptiveBudgetForImage(const QSize& imageSize, qreal dpr = 1.0);
    [[nodiscard]] int configuredCacheBudgetMb() const noexcept { return m_configuredBudgetMb; }
    [[nodiscard]] int effectiveCacheBudgetMb() const noexcept { return m_effectiveBudgetMb; }
    void clearCache();

private:
    // Cache value: the decoded image plus the metadata a hit needs to
    // reconstruct an ImageDecodeResult without re-reading the file.
    struct CacheEntry
    {
        QImage image;
        QSize sourceSize;
        QString format;
        int frameCount = 1;
        bool fromShell = false;
    };

    // Shared load()/prefetch() path. generation == 0 is the prefetch
    // sentinel: always cache the result, never invoke a callback.
    void startDecode(const QString& path, const QSize& scaledHint, int frameIndex, quint64 generation,
                     Callback callback);
    void storeInCache(const QString& cacheKey, const ImageDecodeResult& result);
    void applyEffectiveBudget();

    QCache<QString, CacheEntry> m_cache{256 * 1024}; // cost = image KiB, budget default 256 MiB
    quint64 m_generation = 0;                        // incremented by load() only; 0 never matches a load
    int m_configuredBudgetMb = 256;                  // viewer/cacheMb setting, clamped 16..2048
    int m_effectiveBudgetMb = 256;                   // configured, or adaptive when an image size is set
    QSize m_adaptiveImageSize;                       // empty = use configured limit as-is
    qreal m_adaptiveDpr = 1.0;
};

} // namespace fc
