#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QString>
#include <QStringView>
#include <QThreadPool>

namespace fc {

// Asynchronous high-resolution shell icon cache.
//
// Icons are loaded once per kind/value at a master size (256px, best
// embedded resource via the shell) on worker threads, then downscaled per
// requested size with smooth filtering and cached as QPixmaps. Painting
// therefore only ever hits the sized-pixmap cache (or schedules a master
// load), which keeps even fast scrolling cheap, while large icon modes and
// high-DPI displays stay crisp instead of upscaling a 32px shell icon.
// When the shell cannot provide an icon at all (some .dll/.lnk files), a
// vector-drawn generic icon is generated at master size in the worker, so
// every file type always has a non-blank icon.
//
// Requests are deduplicated while in flight, and only rows that are
// actually painted ever request an icon, which naturally limits loading to
// the visible range.
class IconService final : public QObject
{
    Q_OBJECT

public:
    explicit IconService(QObject* parent = nullptr);
    ~IconService() override;

    IconService(const IconService&) = delete;
    IconService& operator=(const IconService&) = delete;
    IconService(IconService&&) = delete;
    IconService& operator=(IconService&&) = delete;

    // Returns the cached pixmap for the requested logical size (downscaled
    // from the master image) or an empty pixmap and schedules a master load.
    // Must be called on the GUI thread.
    [[nodiscard]] QPixmap
    iconFor(const QString& directory, QStringView name, bool isDirectory, int logicalSize, qreal devicePixelRatio);

    // Shell thumbnail for a file (falls back to an empty pixmap when the
    // system has no thumbnail provider for it). Same master/downscale
    // caching as iconFor.
    [[nodiscard]] QPixmap thumbnailFor(const QString& directory, QStringView name, int logicalSize, qreal devicePixelRatio);

    // Internal callbacks from loader workers; always run on the GUI thread.
    void onIconLoaded(const QString& masterKey, const QImage& image, qreal devicePixelRatio);

signals:
    void iconReady();

private:
    [[nodiscard]] QPixmap pixmapForSize(const QString& masterKey, int pixelSize, qreal devicePixelRatio);
    void scheduleMasterLoad(const QString& masterKey, const QString& payload, bool isDirectory, int kind,
                            int masterPixelSize, qreal devicePixelRatio);

    QThreadPool m_pool;
    QCache<QString, QPixmap> m_cache{4096}; // sized pixmaps, cost 1 each
    QCache<QString, QImage> m_masters{64 * 1024}; // master images, cost = KiB
    QSet<QString> m_inFlight; // master keys currently loading
    QSet<QString> m_failed; // master keys whose load produced no image
};

} // namespace fc
