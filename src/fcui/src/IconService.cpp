#include "fcui/IconService.h"

#include "fccore/NameUtils.h"
#include "fccore/PathUtils.h"
#include "fcwin/ShellIcons.h"

#include <QColor>
#include <QCoreApplication>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QFont>
#include <QFontMetrics>
#include <QList>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QPointer>
#include <QRunnable>
#include <QScreen>

#include <algorithm>
#include <cmath>

namespace fc {
namespace {

// Device pixel ratios are part of cache keys so 48px@1x and 24px@2x never
// share a pixmap (they have different logical sizes and ratios).
qreal normalizedDpr(qreal dpr)
{
    return std::isfinite(dpr) && dpr > 0.0 ? dpr : 1.0;
}

QString dprKey(qreal dpr)
{
    return QString::number(qRound64(normalizedDpr(dpr) * 1000.0));
}

// The identity is the logical icon source (directory, extension, file path or
// thumbnail). DPR, master pixel size and the cache generation are part of the
// key so entries of different displays or generations never mix.
QString cacheMasterKey(const QString& identity, qreal dpr, int masterPixelSize, quint64 generation)
{
    return identity + QStringLiteral("|dpr") + dprKey(dpr) + QStringLiteral("|px")
        + QString::number(masterPixelSize) + QStringLiteral("|g") + QString::number(generation);
}

QList<QPointer<IconService>>& liveIconServices()
{
    static QList<QPointer<IconService>> services;
    return services;
}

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

QColor categoryColor(const QString& extension)
{
    static const QHash<QString, QColor> colors = {
        {QStringLiteral("zip"), QColor("#8e6bc8")}, {QStringLiteral("rar"), QColor("#8e6bc8")},
        {QStringLiteral("7z"), QColor("#8e6bc8")},  {QStringLiteral("tar"), QColor("#8e6bc8")},
        {QStringLiteral("gz"), QColor("#8e6bc8")},  {QStringLiteral("bz2"), QColor("#8e6bc8")},
        {QStringLiteral("xz"), QColor("#8e6bc8")},  {QStringLiteral("iso"), QColor("#8e6bc8")},
        {QStringLiteral("jpg"), QColor("#5da944")}, {QStringLiteral("jpeg"), QColor("#5da944")},
        {QStringLiteral("png"), QColor("#5da944")}, {QStringLiteral("gif"), QColor("#5da944")},
        {QStringLiteral("bmp"), QColor("#5da944")}, {QStringLiteral("webp"), QColor("#5da944")},
        {QStringLiteral("tif"), QColor("#5da944")}, {QStringLiteral("tiff"), QColor("#5da944")},
        {QStringLiteral("svg"), QColor("#5da944")}, {QStringLiteral("ico"), QColor("#5da944")},
        {QStringLiteral("mp3"), QColor("#e08a3c")}, {QStringLiteral("wav"), QColor("#e08a3c")},
        {QStringLiteral("flac"), QColor("#e08a3c")}, {QStringLiteral("ogg"), QColor("#e08a3c")},
        {QStringLiteral("m4a"), QColor("#e08a3c")}, {QStringLiteral("aac"), QColor("#e08a3c")},
        {QStringLiteral("mp4"), QColor("#d84a78")}, {QStringLiteral("mkv"), QColor("#d84a78")},
        {QStringLiteral("avi"), QColor("#d84a78")}, {QStringLiteral("mov"), QColor("#d84a78")},
        {QStringLiteral("wmv"), QColor("#d84a78")}, {QStringLiteral("webm"), QColor("#d84a78")},
        {QStringLiteral("pdf"), QColor("#d84848")}, {QStringLiteral("doc"), QColor("#4f8fd0")},
        {QStringLiteral("docx"), QColor("#4f8fd0")}, {QStringLiteral("xls"), QColor("#4f8fd0")},
        {QStringLiteral("xlsx"), QColor("#4f8fd0")}, {QStringLiteral("ppt"), QColor("#4f8fd0")},
        {QStringLiteral("pptx"), QColor("#4f8fd0")}, {QStringLiteral("txt"), QColor("#4f8fd0")},
        {QStringLiteral("md"), QColor("#4f8fd0")},  {QStringLiteral("exe"), QColor("#b8860b")},
        {QStringLiteral("dll"), QColor("#7a8899")}, {QStringLiteral("msi"), QColor("#b8860b")},
        {QStringLiteral("lnk"), QColor("#3a7bd5")},
    };
    return colors.value(extension, QColor("#8a8f98"));
}

// Vector-drawn generic icon painted at master size (the result is cached
// and downscaled, so it stays crisp at every display size). Used when the
// shell provides no icon at all - every file type still gets an icon.
QImage generateFallbackIcon(IconRequestKind kind, const QString& payload, bool isDirectory, int size)
{
    const int s = std::max(16, size);
    QImage image(s, s, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);

    const bool isShortcut = payload.endsWith(QStringLiteral(".lnk"), Qt::CaseInsensitive);
    QString extension = kind == IconRequestKind::Extension ? payload
                                                           : QFileInfo(payload).suffix().toLower();
    if (kind == IconRequestKind::Extension)
    {
        extension = payload.toLower();
    }

    if (isDirectory || kind == IconRequestKind::Extension && payload.isEmpty() && isDirectory)
    {
        // Folder: tab + body in flat yellow.
        const QColor folderDark("#d9a521");
        const QColor folderLight("#f7c948");
        painter.setPen(QPen(folderDark, s / 42.0));
        painter.setBrush(folderLight);
        const QRectF back(s * 0.08, s * 0.30, s * 0.84, s * 0.58);
        const QRectF tab(s * 0.08, s * 0.22, s * 0.38, s * 0.16);
        QPainterPath folder;
        folder.addRoundedRect(back, s * 0.04, s * 0.04);
        folder.addRoundedRect(tab, s * 0.04, s * 0.04);
        painter.drawPath(folder);
        return image;
    }

    // Document page with a folded corner and a colored extension band.
    const QRectF page(s * 0.22, s * 0.06, s * 0.56, s * 0.88);
    const QColor band = categoryColor(extension);
    painter.setPen(QPen(QColor("#8a8f98"), s / 42.0));
    painter.setBrush(QColor("#f4f4f4"));
    painter.drawRoundedRect(page, s * 0.03, s * 0.03);
    const QPointF foldTop(page.right() - s * 0.16, page.top());
    const QPointF foldRight(page.right(), page.top() + s * 0.16);
    painter.setBrush(QColor("#cfd4da"));
    painter.setPen(Qt::NoPen);
    painter.drawPolygon(QPolygonF({foldTop, foldRight, {foldRight.x(), foldTop.y()}}));

    const QRectF bandRect(page.x(), page.bottom() - s * 0.24, page.width(), s * 0.24);
    painter.setBrush(band);
    painter.drawRect(bandRect);

    QString label = extension.toUpper();
    if (label.isEmpty())
    {
        label = QStringLiteral("FILE");
    }
    if (label.size() > 5)
    {
        label = label.left(5);
    }
    QFont font(QStringLiteral("Segoe UI"));
    font.setBold(true);
    font.setPixelSize(std::max(8, s / 11));
    painter.setFont(font);
    const QFontMetrics metrics(font);
    while (metrics.horizontalAdvance(label) > page.width() * 0.9 && font.pixelSize() > 8)
    {
        font.setPixelSize(font.pixelSize() - 2);
        painter.setFont(font);
    }
    painter.setPen(Qt::white);
    painter.drawText(bandRect, Qt::AlignCenter, label);

    if (isShortcut)
    {
        // Shortcut badge: white rounded square with a blue curved arrow,
        // overlapping the page's bottom-left corner (shell-style overlay).
        const QRectF badge(s * 0.06, s * 0.62, s * 0.34, s * 0.34);
        painter.setBrush(Qt::white);
        painter.setPen(QPen(QColor("#8a8f98"), s / 64.0));
        painter.drawRoundedRect(badge, s * 0.05, s * 0.05);
        painter.setPen(QPen(QColor("#3a7bd5"), s / 22.0));
        painter.setBrush(Qt::NoBrush);
        QPainterPath arrow;
        arrow.arcTo(QRectF(badge.center().x() - s * 0.09, badge.center().y() - s * 0.09, s * 0.18, s * 0.18),
                    35.0, 250.0);
        painter.drawPath(arrow);
        const QPointF head(badge.center().x() + s * 0.085, badge.center().y() - s * 0.055);
        painter.setBrush(QColor("#3a7bd5"));
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(QPolygonF({head,
                                        head + QPointF(-s * 0.055, -s * 0.01),
                                        head + QPointF(s * 0.01, s * 0.055)}));
    }
    return image;
}

class IconLoaderRunnable final : public QRunnable
{
public:
    IconLoaderRunnable(QPointer<IconService> service, QString key, QString payload, bool isDirectory,
                       IconRequestKind kind, int masterPixelSize, qreal devicePixelRatio)
        : m_service(std::move(service))
        , m_key(std::move(key))
        , m_payload(std::move(payload))
        , m_isDirectory(isDirectory)
        , m_kind(kind)
        , m_masterPixelSize(masterPixelSize)
        , m_devicePixelRatio(devicePixelRatio)
    {
    }

    void run() override
    {
        QImage image;
        switch (m_kind)
        {
        case IconRequestKind::Extension:
            image = win::shellIconForExtension(m_payload, m_isDirectory, m_masterPixelSize);
            break;
        case IconRequestKind::FilePath:
            image = win::shellIconForPath(m_payload, m_masterPixelSize);
            break;
        case IconRequestKind::Thumbnail:
            // Folder "thumbnails" from the shell factory are slow and often
            // empty; folders go straight to their icon.
            if (!QFileInfo(m_payload).isDir())
            {
                image = win::shellThumbnailForPath(m_payload, m_masterPixelSize);
            }
            if (image.isNull())
            {
                image = win::shellIconForPath(m_payload, m_masterPixelSize);
            }
            break;
        }
        if (image.isNull())
        {
            const bool effectiveDirectory =
                m_isDirectory || (m_kind == IconRequestKind::Thumbnail && QFileInfo(m_payload).isDir());
            image = generateFallbackIcon(m_kind, m_payload, effectiveDirectory, m_masterPixelSize);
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
    int m_masterPixelSize = 256;
    qreal m_devicePixelRatio = 1.0;
};

} // namespace

IconService::IconService(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(2);
    liveIconServices().append(this);

    // Display configuration changes (screen hot-plug, primary screen, DPI
    // changes) invalidate both the rendered-icon cache (IconResolver) and our
    // own caches. Correctness does not rely on this: all keys carry the DPR.
    auto* gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
    if (gui == nullptr)
        return;
    const auto invalidateDisplayCaches = [this] {
        QPixmapCache::clear();
        clear();
    };
    const auto watchScreen = [this, invalidateDisplayCaches](QScreen* screen) {
        if (screen == nullptr)
            return;
        connect(screen, &QScreen::logicalDotsPerInchChanged, this, [invalidateDisplayCaches](qreal) {
            invalidateDisplayCaches();
        });
        connect(screen, &QScreen::physicalDotsPerInchChanged, this, [invalidateDisplayCaches](qreal) {
            invalidateDisplayCaches();
        });
    };
    for (QScreen* screen : gui->screens())
        watchScreen(screen);
    connect(gui, &QGuiApplication::screenAdded, this, [watchScreen, invalidateDisplayCaches](QScreen* screen) {
        watchScreen(screen);
        invalidateDisplayCaches();
    });
    connect(gui, &QGuiApplication::screenRemoved, this,
            [invalidateDisplayCaches](QScreen*) { invalidateDisplayCaches(); });
    connect(gui, &QGuiApplication::primaryScreenChanged, this,
            [invalidateDisplayCaches](QScreen*) { invalidateDisplayCaches(); });
}

IconService::~IconService()
{
    liveIconServices().removeAll(QPointer<IconService>(this));
    m_pool.clear();
    m_pool.waitForDone();
}

QPixmap IconService::pixmapForSize(const QString& masterKey, int pixelSize, qreal devicePixelRatio)
{
    const qreal dpr = normalizedDpr(devicePixelRatio);
    const QString sizedKey = masterKey + u'@' + QString::number(pixelSize) + u'@' + dprKey(dpr);
    if (const QPixmap* cached = m_cache.object(sizedKey))
    {
        return *cached;
    }
    const QImage* master = m_masters.object(masterKey);
    if (master == nullptr)
    {
        return {};
    }
    const QImage scaled = (master->width() == pixelSize && master->height() == pixelSize)
                              ? *master
                              : master->scaled(pixelSize, pixelSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPixmap pixmap = QPixmap::fromImage(scaled);
    pixmap.setDevicePixelRatio(dpr);
    // QPixmap::width()/height() are already physical pixels (they include the
    // device pixel ratio): do not multiply by the DPR again when computing the
    // byte cost.
    const qsizetype costBytes =
        std::max<qsizetype>(1, static_cast<qsizetype>(pixmap.width()) * pixmap.height() * 4);
    // QCache takes ownership and deletes the object when its cost exceeds the
    // cache limit, so return the local value rather than dereferencing it.
    m_cache.insert(sizedKey, new QPixmap(pixmap), costBytes);
    return pixmap;
}

void IconService::rememberFailure(const QString& masterKey)
{
    // m_failed is a QCache with maxCost kMaxFailedEntries, so the least
    // recently inserted marker is evicted once the bound is reached.
    m_failed.insert(masterKey, new char(1));
}

void IconService::scheduleMasterLoad(const QString& masterKey, const QString& payload, bool isDirectory,
                                     int kind, int masterPixelSize, qreal devicePixelRatio)
{
    if (m_failed.contains(masterKey) || m_inFlight.contains(masterKey) || m_masters.object(masterKey) != nullptr)
    {
        return;
    }
    m_inFlight.insert(masterKey);
    m_pool.start(new IconLoaderRunnable(this, masterKey, payload, isDirectory,
                                        static_cast<IconRequestKind>(kind), masterPixelSize, devicePixelRatio));
}

QPixmap IconService::iconFor(const QString& directory, QStringView name, bool isDirectory, int logicalSize,
                             qreal devicePixelRatio)
{
    if (logicalSize <= 0 || devicePixelRatio <= 0.0)
    {
        return {};
    }
    const qreal dpr = normalizedDpr(devicePixelRatio);
    const int pixelSize = qRound(static_cast<qreal>(logicalSize) * dpr);
    const QString extension = fc::extensionOf(name).toString().toLower();

    IconRequestKind kind = IconRequestKind::Extension;
    QString payload;
    QString baseKey;
    if (isDirectory)
    {
        baseKey = QStringLiteral("dir");
    }
    else if (needsPerFileIcon(extension))
    {
        kind = IconRequestKind::FilePath;
        payload = joinPath(directory, name.toString());
        baseKey = QStringLiteral("file:") + payload;
    }
    else
    {
        payload = extension;
        baseKey = QStringLiteral("ext:") + extension;
    }
    constexpr int masterPixelSize = 256;
    const QString masterKey = cacheMasterKey(baseKey, dpr, masterPixelSize, m_generation);

    if (QPixmap pixmap = pixmapForSize(masterKey, pixelSize, dpr); !pixmap.isNull())
    {
        return pixmap;
    }
    scheduleMasterLoad(masterKey, payload, isDirectory, static_cast<int>(kind), masterPixelSize, dpr);
    return {};
}

QPixmap IconService::thumbnailFor(const QString& directory, QStringView name, int logicalSize,
                                  qreal devicePixelRatio)
{
    if (logicalSize <= 0 || devicePixelRatio <= 0.0)
    {
        return {};
    }
    const qreal dpr = normalizedDpr(devicePixelRatio);
    const int pixelSize = qRound(static_cast<qreal>(logicalSize) * dpr);
    const QString path = joinPath(directory, name.toString());
    const int masterSize = std::clamp(pixelSize, 256, 512);
    const QString masterKey = cacheMasterKey(QStringLiteral("thumb:") + path, dpr, masterSize, m_generation);

    if (QPixmap pixmap = pixmapForSize(masterKey, pixelSize, dpr); !pixmap.isNull())
    {
        return pixmap;
    }
    scheduleMasterLoad(masterKey, path, false, static_cast<int>(IconRequestKind::Thumbnail), masterSize, dpr);
    return {};
}

void IconService::onIconLoaded(const QString& masterKey, const QImage& image, qreal devicePixelRatio)
{
    (void)devicePixelRatio; // sized pixmaps carry their own ratio when generated
    if (!m_inFlight.remove(masterKey))
    {
        // A load that was in flight when clear() ran (or a duplicate callback):
        // its key belongs to an old generation, so it must not repopulate the
        // caches.
        return;
    }
    if (image.isNull())
    {
        rememberFailure(masterKey);
        return;
    }
    auto* master = new QImage(image);
    const qsizetype costKb = static_cast<qsizetype>(image.sizeInBytes() / 1024) + 1;
    m_masters.insert(masterKey, master, costKb);
    emit iconReady();
}

void IconService::clear()
{
    ++m_generation;
    m_cache.clear();
    m_masters.clear();
    m_inFlight.clear();
    m_failed.clear();
    // Views listen to iconReady() to repaint and request icons again.
    emit iconReady();
}

void IconService::clearAll()
{
    const QList<QPointer<IconService>> services = liveIconServices();
    for (const QPointer<IconService>& service : services)
    {
        if (service != nullptr)
        {
            service->clear();
        }
    }
}

} // namespace fc
