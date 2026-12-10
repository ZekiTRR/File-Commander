#pragma once

#include <QCache>
#include <QImage>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QString>
#include <QStringView>
#include <QThreadPool>

namespace fc {

// Asynchronous shell icon cache.
//
// Workers load icons as QImage (thread-safe) through SHGetFileInfoW /
// IShellItemImageFactory; the GUI thread converts them to QPixmap and caches
// them by (kind, value, pixel size). Requests are deduplicated while in
// flight, and only rows that are actually painted ever request an icon,
// which naturally limits loading to the visible range.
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

    // Returns the cached pixmap or an empty pixmap and schedules a load.
    // Must be called on the GUI thread.
    [[nodiscard]] QPixmap
    iconFor(const QString& directory, QStringView name, bool isDirectory, int logicalSize, qreal devicePixelRatio);

    // Shell thumbnail for a file (falls back to an empty pixmap when the
    // system has no thumbnail provider for it).
    [[nodiscard]] QPixmap thumbnailFor(const QString& directory, QStringView name, int logicalSize, qreal devicePixelRatio);

    // Internal callback from loader workers; always runs on the GUI thread.
    void onIconLoaded(const QString& key, const QImage& image, qreal devicePixelRatio);

signals:
    void iconReady();

private:
    QThreadPool m_pool;
    QCache<QString, QPixmap> m_cache{2048};
    QSet<QString> m_inFlight;
    QSet<QString> m_failed;
};

} // namespace fc
