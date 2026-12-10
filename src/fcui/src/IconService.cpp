#include "fcui/IconService.h"

#include "fccore/NameUtils.h"
#include "fccore/PathUtils.h"
#include "fcwin/ShellIcons.h"

#include <QMetaObject>
#include <QPointer>
#include <QRunnable>

namespace fc {
namespace {

// Icons that differ per file even with the same extension.
bool needsPerFileIcon(const QString& extension)
{
    return extension == QStringLiteral("exe") || extension == QStringLiteral("dll") ||
           extension == QStringLiteral("ico") || extension == QStringLiteral("lnk");
}

enum class IconRequestKind
{
    Extension,
    FilePath,
    Thumbnail,
};

class IconLoaderRunnable final : public QRunnable
{
public:
    IconLoaderRunnable(QPointer<IconService> service,
                       QString key,
                       QString payload,
                       bool isDirectory,
                       IconRequestKind kind,
                       int pixelSize,
                       qreal devicePixelRatio)
        : m_service(std::move(service))
        , m_key(std::move(key))
        , m_payload(std::move(payload))
        , m_isDirectory(isDirectory)
        , m_kind(kind)
        , m_pixelSize(pixelSize)
        , m_devicePixelRatio(devicePixelRatio)
    {
    }

    void run() override
    {
        QImage image;
        switch (m_kind)
        {
        case IconRequestKind::Extension:
            image = win::shellIconForExtension(m_payload, m_isDirectory, m_pixelSize);
            break;
        case IconRequestKind::FilePath:
            image = win::shellIconForPath(m_payload, m_pixelSize);
            break;
        case IconRequestKind::Thumbnail:
            image = win::shellThumbnailForPath(m_payload, m_pixelSize);
            break;
        }

        const QPointer<IconService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, key = m_key, image, devicePixelRatio = m_devicePixelRatio] {
                if (service != nullptr)
                {
                    service->onIconLoaded(key, image, devicePixelRatio);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<IconService> m_service;
    QString m_key;
    QString m_payload;
    bool m_isDirectory = false;
    IconRequestKind m_kind = IconRequestKind::Extension;
    int m_pixelSize = 16;
    qreal m_devicePixelRatio = 1.0;
};

} // namespace

IconService::IconService(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(2);
}

IconService::~IconService()
{
    m_pool.clear();
    m_pool.waitForDone();
}

QPixmap IconService::iconFor(const QString& directory,
                             QStringView name,
                             bool isDirectory,
                             int logicalSize,
                             qreal devicePixelRatio)
{
    if (logicalSize <= 0 || devicePixelRatio <= 0.0)
    {
        return {};
    }
    const int pixelSize = qRound(static_cast<qreal>(logicalSize) * devicePixelRatio);
    const QString extension = fc::extensionOf(name).toString().toLower();

    IconRequestKind kind = IconRequestKind::Extension;
    QString payload;
    QString key;
    if (isDirectory)
    {
        key = QStringLiteral("dir");
    }
    else if (needsPerFileIcon(extension))
    {
        kind = IconRequestKind::FilePath;
        payload = joinPath(directory, name.toString());
        key = QStringLiteral("file:") + payload;
    }
    else
    {
        payload = extension;
        key = QStringLiteral("ext:") + extension;
    }
    key += u'@' + QString::number(pixelSize);

    if (const QPixmap* cached = m_cache.object(key))
    {
        return *cached;
    }
    if (m_failed.contains(key) || m_inFlight.contains(key))
    {
        return {};
    }

    m_inFlight.insert(key);
    m_pool.start(new IconLoaderRunnable(this, key, payload, isDirectory, kind, pixelSize, devicePixelRatio));
    return {};
}

QPixmap IconService::thumbnailFor(const QString& directory,
                                  QStringView name,
                                  int logicalSize,
                                  qreal devicePixelRatio)
{
    if (logicalSize <= 0 || devicePixelRatio <= 0.0)
    {
        return {};
    }
    const int pixelSize = qRound(static_cast<qreal>(logicalSize) * devicePixelRatio);
    const QString path = joinPath(directory, name.toString());
    const QString key = QStringLiteral("thumb:") + path + u'@' + QString::number(pixelSize);

    if (const QPixmap* cached = m_cache.object(key))
    {
        return *cached;
    }
    if (m_failed.contains(key) || m_inFlight.contains(key))
    {
        return {};
    }

    m_inFlight.insert(key);
    m_pool.start(
        new IconLoaderRunnable(this, key, path, false, IconRequestKind::Thumbnail, pixelSize, devicePixelRatio));
    return {};
}

void IconService::onIconLoaded(const QString& key, const QImage& image, qreal devicePixelRatio)
{
    m_inFlight.remove(key);
    if (image.isNull())
    {
        m_failed.insert(key); // do not hammer the shell for an icon that does not exist
        return;
    }

    auto* pixmap = new QPixmap(QPixmap::fromImage(image));
    pixmap->setDevicePixelRatio(devicePixelRatio);
    m_cache.insert(key, pixmap); // QCache takes ownership
    emit iconReady();
}

} // namespace fc
