#include "fcui/ImageDecodeService.h"

#include "fcwin/ShellIcons.h"
#include "fcwin/WicImage.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>

namespace fc {
namespace {

constexpr qint64 maxWicInputBytes = 512LL * 1024 * 1024;
constexpr int shellThumbnailSize = 512;
constexpr int minCacheBudgetMb = 16;
constexpr int maxCacheBudgetMb = 2048;
// Adaptive budget target: enough decoded frames to keep the current image
// plus prefetched neighbours cached without pinning the whole configured cap.
constexpr double adaptiveBudgetFrames = 4.0;
constexpr double bytesPerDecodedPixel = 4.0; // QImage 32-bit ARGB

bool hasUsableSize(const QSize& size)
{
    // QSize().isValid() alone is not enough: the default QSize(0, 0) is
    // valid but empty, and here it means "full size, no hint".
    return size.isValid() && !size.isEmpty();
}

// Hint bucketing: the cache key (and the decode itself) uses the hint
// rounded to the nearest multiple of 256 px per dimension (minimum
// 256), or "full" when there is no usable hint. Bucketing keeps window
// resizes from exploding the cache with one entry per exact pixel size
// while still bounding memory; the returned image may be up to ~128 px
// per dimension larger or smaller than the exact hint, which callers
// scale to their exact target anyway.
QSize bucketedHint(const QSize& hint)
{
    if (!hasUsableSize(hint))
    {
        return {};
    }
    const auto bucketDimension = [](int value) {
        return std::max(256, qRound(value / 256.0) * 256);
    };
    return QSize(bucketDimension(hint.width()), bucketDimension(hint.height()));
}

QString cacheKeyFor(const QString& path, const QSize& hintBucket, int frameIndex)
{
    const QFileInfo info(path);
    const qint64 fileSize = info.exists() ? info.size() : -1;
    const QDateTime lastModified = info.lastModified();
    const qint64 modifiedTicks = lastModified.isValid() ? lastModified.toMSecsSinceEpoch() : 0;
    const QString bucketText = hasUsableSize(hintBucket)
                                   ? QStringLiteral("%1x%2").arg(hintBucket.width()).arg(hintBucket.height())
                                   : QStringLiteral("full");
    return QStringLiteral("%1|%2|%3|%4|%5")
        .arg(path)
        .arg(frameIndex)
        .arg(bucketText)
        .arg(fileSize)
        .arg(modifiedTicks);
}

// Worker pipeline; runs on a thread-pool thread and touches no service
// state. Order: QImageReader (scaled decode when the plugin supports
// it), WIC fallback (frame 0 only), shell thumbnail fallback.
ImageDecodeResult decodeImage(const QString& path, const QSize& scaledHint, int frameIndex)
{
    ImageDecodeResult result;
    result.frameIndex = std::max(0, frameIndex);

    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImageReader::setAllocationLimit(256); // API takes megabytes (256 MB)
    result.sourceSize = reader.size();
    result.format = QString::fromLatin1(reader.format()).toLower();
    result.frameCount = std::max(1, reader.imageCount());

    if (hasUsableSize(scaledHint) && hasUsableSize(result.sourceSize))
    {
        const QSize scaled = result.sourceSize.scaled(scaledHint, Qt::KeepAspectRatio);
        const bool smaller = scaled.width() <= result.sourceSize.width() &&
                             scaled.height() <= result.sourceSize.height();
        if (smaller && scaled != result.sourceSize && hasUsableSize(scaled) && reader.canRead())
        {
            reader.setScaledSize(scaled); // some plugins ignore this; fine
        }
    }

    if (frameIndex > 0 && !reader.jumpToImage(frameIndex))
    {
        result.frameIndex = 0;
        (void)reader.jumpToImage(0); // retry from the first frame
    }

    QImage image = reader.read();
    if (!image.isNull())
    {
        result.ok = true;
        result.image = image;
        return result;
    }
    const QString readerError = reader.errorString();

    // WIC fallback (frame 0 only): formats with no Qt plugin in this
    // build (WebP/TIFF/HEIF where the OS provides a codec). Capped so a
    // huge file is never buffered whole just to attempt a decode.
    const QFileInfo info(path);
    if (info.isFile() && info.size() >= 0 && info.size() <= maxWicInputBytes)
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly))
        {
            const QByteArray bytes = file.readAll();
            if (!bytes.isEmpty() && bytes.size() <= maxWicInputBytes)
            {
                image = win::decodeImageWithWic(bytes);
            }
        }
    }
    if (!image.isNull())
    {
        result.ok = true;
        result.image = image;
        result.format = QStringLiteral("wic");
        result.frameIndex = 0; // WIC delivered frame 0 even if another was asked for
        if (!hasUsableSize(result.sourceSize))
        {
            result.sourceSize = image.size();
        }
        return result;
    }

    image = win::shellThumbnailForPath(path, shellThumbnailSize);
    if (!image.isNull())
    {
        result.ok = true;
        result.image = image;
        result.format = QStringLiteral("shell-thumbnail");
        result.fromShellThumbnail = true;
        result.frameIndex = 0;
        result.sourceSize = image.size();
        return result;
    }

    result.ok = false;
    result.error = readerError.isEmpty() ? QStringLiteral("Image decode failed") : readerError;
    return result;
}

} // namespace

ImageDecodeService::ImageDecodeService(QObject* parent)
    : QObject(parent)
{
}

ImageDecodeService::~ImageDecodeService() = default;

void ImageDecodeService::load(const QString& path, const QSize& scaledHint, int frameIndex, Callback callback)
{
    const quint64 generation = ++m_generation; // only load() supersedes earlier loads
    startDecode(path, scaledHint, frameIndex, generation, std::move(callback));
}

void ImageDecodeService::prefetch(const QString& path, const QSize& scaledHint, int frameIndex)
{
    startDecode(path, scaledHint, frameIndex, 0, {}); // generation 0: cache only, never a callback
}

void ImageDecodeService::setCacheBudgetMb(int megabytes)
{
    m_configuredBudgetMb = std::clamp(megabytes, minCacheBudgetMb, maxCacheBudgetMb);
    applyEffectiveBudget();
}

void ImageDecodeService::setAdaptiveBudgetForImage(const QSize& imageSize, qreal dpr)
{
    if (imageSize.isValid() && !imageSize.isEmpty() && dpr > 0.0 && std::isfinite(dpr))
    {
        m_adaptiveImageSize = imageSize;
        m_adaptiveDpr = dpr;
    }
    else
    {
        m_adaptiveImageSize = QSize();
        m_adaptiveDpr = 1.0;
    }
    applyEffectiveBudget();
}

void ImageDecodeService::applyEffectiveBudget()
{
    int effective = m_configuredBudgetMb;
    if (m_adaptiveImageSize.isValid() && !m_adaptiveImageSize.isEmpty())
    {
        const double pixels = static_cast<double>(m_adaptiveImageSize.width()) *
                              static_cast<double>(m_adaptiveImageSize.height()) * m_adaptiveDpr *
                              m_adaptiveDpr;
        const double frameMb = pixels * bytesPerDecodedPixel / (1024.0 * 1024.0);
        const double adaptiveMb = std::ceil(frameMb * adaptiveBudgetFrames);
        // Clamp in double first so a pathological size cannot overflow int.
        effective = static_cast<int>(std::clamp(adaptiveMb, static_cast<double>(minCacheBudgetMb),
                                                static_cast<double>(m_configuredBudgetMb)));
    }
    m_effectiveBudgetMb = effective;
    m_cache.setMaxCost(m_effectiveBudgetMb * 1024); // QCache cost unit is KiB here
}

void ImageDecodeService::clearCache()
{
    m_cache.clear();
}

void ImageDecodeService::startDecode(const QString& path, const QSize& scaledHint, int frameIndex,
                                     quint64 generation, Callback callback)
{
    const int normalizedFrame = std::max(0, frameIndex);
    const QSize bucket = bucketedHint(scaledHint);
    const QString key = cacheKeyFor(path, bucket, normalizedFrame);

    if (const CacheEntry* entry = m_cache.object(key))
    {
        if (generation != 0 && callback)
        {
            ImageDecodeResult result;
            result.ok = true;
            result.image = entry->image;
            result.sourceSize = entry->sourceSize;
            result.format = entry->format;
            result.frameCount = entry->frameCount;
            result.frameIndex = normalizedFrame;
            result.fromShellThumbnail = entry->fromShell;
            callback(result); // cache hits deliver synchronously
        }
        return;
    }

    // Parented to this service; the finished lambda deleteLater()s it.
    // No watcher list is kept: destroying the service destroys any
    // watchers still outstanding, and the context connection below
    // guarantees the lambda (and cache/callback) is never touched
    // after that. The worker itself only returns a value by copy.
    auto* watcher = new QFutureWatcher<ImageDecodeResult>(this);
    connect(watcher, &QFutureWatcher<ImageDecodeResult>::finished, this,
            [this, watcher, key, generation, callback = std::move(callback)]() mutable {
                const ImageDecodeResult result = watcher->result();
                watcher->deleteLater();
                storeInCache(key, result); // superseded loads still populate the cache
                if (generation != 0 && generation == m_generation && callback)
                {
                    callback(result);
                }
            });
    watcher->setFuture(QtConcurrent::run(
        [path, bucket, normalizedFrame]() -> ImageDecodeResult {
            return decodeImage(path, bucket, normalizedFrame);
        }));
}

void ImageDecodeService::storeInCache(const QString& cacheKey, const ImageDecodeResult& result)
{
    if (!result.ok || result.image.isNull())
    {
        return;
    }
    const qsizetype costKiB = std::max<qsizetype>(1, result.image.sizeInBytes() / 1024);
    if (costKiB > m_cache.maxCost())
    {
        return; // single image larger than the whole budget: deliver but do not cache
    }
    auto* entry = new CacheEntry{result.image, result.sourceSize, result.format, result.frameCount,
                                 result.fromShellThumbnail};
    m_cache.insert(cacheKey, entry, static_cast<int>(costKiB));
}

} // namespace fc
