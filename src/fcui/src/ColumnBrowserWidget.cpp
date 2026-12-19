#include "fcui/ColumnBrowserWidget.h"

#include "fccore/CancelToken.h"
#include "fccore/DirectorySnapshot.h"
#include "fccore/NaturalCompare.h"
#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcui/IconService.h"
#include "fcui/UiStyle.h"
#include "fcwin/DirectoryReader.h"

#include <QColor>
#include <QDir>
#include <QFileIconProvider>
#include <QFont>
#include <QFrame>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QListWidget>
#include <QMetaObject>
#include <QPixmap>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QSize>
#include <QSizePolicy>
#include <QStringList>
#include <QStringView>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <expected>
#include <memory>
#include <utility>

namespace fc {
namespace {

constexpr int kColumnWidth = 220;
constexpr int kIconSize = 16;
constexpr int kIconRefreshDelayMs = 30;
constexpr int kMinColumnHeight = 72;
constexpr qsizetype kMaxFolders = 2000;
constexpr int kMaxChainDepth = 512;
constexpr int kZoomStep = 10;
constexpr int kMinZoom = 50;
constexpr int kMaxZoom = 250;
constexpr int kWheelStep = 120;
constexpr std::uint32_t kAttributeHidden = 0x00000002u;
constexpr char kColumnZoomSettingsKey[] = "view/columnBrowserZoomV1";

int columnIconSize(int zoomPercent)
{
    return std::clamp(qRound(kIconSize * zoomPercent / 100.0), 12, 64);
}

struct FolderEntry
{
    QString name;
    QString path;
};

struct LoadResult
{
    quint64 requestId = 0;
    bool ok = false;
    bool cancelled = false;
    bool truncated = false;
    QString error;
    QList<FolderEntry> folders;
};

// Only local drive paths ("C:\...", "C:/...", "C:") are built into a column
// chain. Scheme URLs (archive://, wfx://, recyclebin://, ...), virtual folders
// and UNC shares fall back to a placeholder: no blocking attribute queries on
// unreachable network paths.
bool isChainablePath(const QString& path)
{
    if (path.isEmpty() || path.contains(QStringLiteral("://")))
    {
        return false;
    }
    const QString native = QDir::toNativeSeparators(path);
    if (native.size() < 2 || native.at(1) != u':')
    {
        return false;
    }
    const QChar drive = native.at(0);
    const bool asciiDrive = (drive >= u'A' && drive <= u'Z') || (drive >= u'a' && drive <= u'z');
    if (!asciiDrive)
    {
        return false;
    }
    return native.size() == 2 || native.at(2) == u'\\' || native.at(2) == u'/';
}

QString normalizePath(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

bool samePath(const QString& lhs, const QString& rhs)
{
    return lhs.compare(rhs, Qt::CaseInsensitive) == 0;
}

bool showHiddenEnabled()
{
    return Settings::instance().value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool();
}

// Directories from the drive root down to `normalized` (inclusive), e.g.
// "C:/a/b" -> {"C:/", "C:/a", "C:/a/b"}.
QStringList buildChain(const QString& normalized)
{
    QStringList chain;
    QString current = normalized;
    for (int depth = 0; depth < kMaxChainDepth && !current.isEmpty(); ++depth)
    {
        chain.prepend(current);
        if (isRootPath(current))
        {
            break;
        }
        const QString parent = parentDirectory(current);
        if (parent.isEmpty() || samePath(parent, current))
        {
            break;
        }
        current = parent;
    }
    return chain;
}

// Worker-thread function: reads `directory`, keeps directories only, filters
// hidden entries unless `showHidden`, sorts naturally and caps the result.
LoadResult readFolders(const QString& directory, bool showHidden, CancelToken token, quint64 requestId)
{
    LoadResult result;
    result.requestId = requestId;

    const auto read = win::readDirectoryWithCancel(directory, token);
    if (!read)
    {
        if (token.isCancelled())
        {
            result.cancelled = true;
        }
        else
        {
            result.error = read.error().message.trimmed();
        }
        return result;
    }

    const DirectorySnapshotPtr& snapshotPtr = *read;
    const DirectorySnapshot& snapshot = *snapshotPtr;

    QList<FolderEntry> folders;
    for (const Entry& entry : snapshot.entries())
    {
        if (!entry.isDirectory())
        {
            continue;
        }
        if (!showHidden && (entry.attributes & kAttributeHidden) != 0)
        {
            continue;
        }
        const QStringView rawName = snapshot.name(entry);
        if (rawName.isEmpty() || (rawName.size() == 1 && rawName.at(0) == u'.')
            || (rawName.size() == 2 && rawName.at(0) == u'.' && rawName.at(1) == u'.'))
        {
            continue;
        }
        const QString name = rawName.toString();
        folders.append(FolderEntry{name, joinPath(directory, name)});
    }

    std::sort(folders.begin(), folders.end(), [](const FolderEntry& lhs, const FolderEntry& rhs) {
        const int compared = naturalCompare(QStringView(lhs.name), QStringView(rhs.name));
        if (compared != 0)
        {
            return compared < 0;
        }
        return lhs.name < rhs.name;
    });

    if (folders.size() > kMaxFolders)
    {
        folders.resize(kMaxFolders);
        result.truncated = true;
    }

    result.folders = std::move(folders);
    result.ok = true;
    return result;
}

} // namespace

struct ColumnBrowserWidget::Private
{
    struct Column
    {
        QString directory;
        QString selectedPath;
        QListWidget* view = nullptr;
        QList<FolderEntry> folders;
        CancelSource cancel;
        QFutureWatcher<LoadResult>* watcher = nullptr;
        QMetaObject::Connection connection;
        quint64 requestId = 0;
        int zoomPercent = 100;
        bool loading = false;
        bool loaded = false;
        bool truncated = false;
        QString error;
    };

    explicit Private(ColumnBrowserWidget* owner);
    ~Private();

    QListWidget* createView();
    void navigateTo(const QString& folderPath);
    void syncToPath(const QString& rawPath, bool forceReload);
    void startLoad(qsizetype index);
    void cancelColumn(Column& column);
    void removeColumnAt(qsizetype index);
    void cancelAllColumns();
    void appendPlaceholderColumn(const QString& text);
    void rebuildColumnItems(Column& column);
    void applySelection(Column& column);
    void addMessageItem(QListWidget* view, const QString& text);
    void onWatcherFinished(QFutureWatcher<LoadResult>* watcher);
    void scrollToEnd();
    void refreshIcons();
    QIcon iconFor(const QString& directory, const QString& name, qreal dpr, int iconPx);
    void applyColumnZoom(Column& column);
    void zoomColumnAt(qsizetype index, int steps);
    void handleWheelZoom(qsizetype index, QWheelEvent* wheel);
    void loadZoomMap();
    void persistZoomMap();
    void rememberColumnZoom(const QString& directory, int percent);
    [[nodiscard]] QString zoomKeyForDirectory(const QString& directory) const;
    [[nodiscard]] bool isBrowserChrome(const QWidget* widget) const;
    [[nodiscard]] qsizetype activeColumnIndex() const;
    [[nodiscard]] qsizetype columnIndexForWidget(const QWidget* widget) const;

    ColumnBrowserWidget* m_q = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_container = nullptr;
    QHBoxLayout* m_columnLayout = nullptr;
    QList<Column> m_columns;
    QPointer<IconService> m_icons;
    QMetaObject::Connection m_iconsConnection;
    QTimer* m_iconRefreshTimer = nullptr;
    QFileIconProvider m_fileIconProvider;
    QIcon m_fallbackFolderIcon;
    QFont m_baseFont;
    QString m_currentPath;
    QHash<QString, int> m_zoomByDirectory;
    quint64 m_nextRequestId = 0;
    int m_activeColumn = -1;
    int m_wheelZoomAccum = 0;
    bool m_applyingStyle = false;
};

ColumnBrowserWidget::Private::Private(ColumnBrowserWidget* owner)
    : m_q(owner)
{
    m_baseFont = m_q->font();

    m_q->setProperty("fcManualFont", true);

    m_scroll = new QScrollArea(m_q);
    m_scroll->setObjectName(QStringLiteral("fcColumnScroll"));
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    if (QWidget* viewport = m_scroll->viewport())
    {
        viewport->setObjectName(QStringLiteral("fcColumnScrollViewport"));
        viewport->setAttribute(Qt::WA_StyledBackground, true);
    }

    m_container = new QWidget(m_scroll);
    m_container->setObjectName(QStringLiteral("fcColumnContainer"));
    m_container->setAttribute(Qt::WA_StyledBackground, true);
    m_columnLayout = new QHBoxLayout(m_container);
    m_columnLayout->setContentsMargins(0, 0, 0, 0);
    m_columnLayout->setSpacing(0);
    // Trailing stretch keeps the fixed-width columns packed to the left
    // instead of spreading them with gaps across the viewport.
    m_columnLayout->addStretch(1);
    m_scroll->setWidget(m_container);

    auto* outer = new QVBoxLayout(m_q);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(m_scroll);

    m_fallbackFolderIcon = m_fileIconProvider.icon(QFileIconProvider::Folder);

    m_iconRefreshTimer = new QTimer(m_q);
    m_iconRefreshTimer->setSingleShot(true);
    m_iconRefreshTimer->setInterval(kIconRefreshDelayMs);
    QObject::connect(m_iconRefreshTimer, &QTimer::timeout, m_q, [q = m_q] {
        if (q->m_private != nullptr)
        {
            q->m_private->refreshIcons();
        }
    });
}

ColumnBrowserWidget::Private::~Private()
{
    for (Column& column : m_columns)
    {
        if (column.connection)
        {
            QObject::disconnect(column.connection);
            column.connection = QMetaObject::Connection();
        }
        column.cancel.cancel();
        if (column.watcher != nullptr)
        {
            column.watcher->cancel();
            column.watcher = nullptr;
        }
    }
}

QListWidget* ColumnBrowserWidget::Private::createView()
{
    auto* view = new QListWidget(m_container);
    view->setProperty("fcColumnBrowser", true);
    view->setFixedWidth(kColumnWidth);
    view->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setUniformItemSizes(true);
    view->setSpacing(0);
    view->setTextElideMode(Qt::ElideRight);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setIconSize(QSize(kIconSize, kIconSize));
    view->setFrameShape(QFrame::NoFrame);
    view->setMinimumHeight(kMinColumnHeight);
    view->installEventFilter(m_q);
    if (QWidget* viewport = view->viewport())
    {
        viewport->installEventFilter(m_q);
    }

    QObject::connect(view, &QListWidget::itemClicked, m_q, [q = m_q](QListWidgetItem* item) {
        if (item == nullptr)
        {
            return;
        }
        const QString path = item->data(Qt::UserRole).toString();
        if (!path.isEmpty())
        {
            q->m_private->navigateTo(path);
        }
    });
    QObject::connect(view, &QListWidget::itemActivated, m_q, [q = m_q](QListWidgetItem* item) {
        if (item == nullptr)
        {
            return;
        }
        const QString path = item->data(Qt::UserRole).toString();
        if (!path.isEmpty())
        {
            emit q->directoryActivated(path);
        }
    });
    return view;
}

void ColumnBrowserWidget::Private::navigateTo(const QString& folderPath)
{
    if (!isChainablePath(folderPath))
    {
        return;
    }
    const QString normalized = normalizePath(folderPath);
    if (samePath(normalized, m_currentPath))
    {
        return;
    }
    syncToPath(normalized, false);
    emit m_q->pathChanged(m_currentPath);
}

void ColumnBrowserWidget::Private::syncToPath(const QString& rawPath, bool forceReload)
{
    if (!isChainablePath(rawPath))
    {
        cancelAllColumns();
        m_currentPath = rawPath;
        appendPlaceholderColumn(rawPath.isEmpty()
                                    ? ColumnBrowserWidget::tr("No folder selected")
                                    : ColumnBrowserWidget::tr("Column view is not available for this location"));
        return;
    }

    m_currentPath = normalizePath(rawPath);
    const QStringList chain = buildChain(m_currentPath);

    // Keep the already loaded columns of the common prefix so navigating by a
    // single click does not re-read the ancestor levels.
    qsizetype keep = 0;
    if (!forceReload)
    {
        while (keep < m_columns.size() && keep < chain.size()
               && samePath(m_columns.at(keep).directory, chain.at(keep)))
        {
            ++keep;
        }
    }
    while (m_columns.size() > keep)
    {
        removeColumnAt(m_columns.size() - 1);
    }
    for (qsizetype i = keep; i < chain.size(); ++i)
    {
        Column column;
        column.directory = chain.at(i);
        column.zoomPercent = std::clamp(m_zoomByDirectory.value(zoomKeyForDirectory(column.directory), 100),
                                        kMinZoom, kMaxZoom);
        column.view = createView();
        // Keep the trailing stretch item last (insert before it).
        m_columnLayout->insertWidget(std::max(0, m_columnLayout->count() - 1), column.view);
        m_columns.append(std::move(column));
        applyColumnZoom(m_columns.last());
    }

    for (qsizetype i = 0; i < m_columns.size(); ++i)
    {
        m_columns[i].selectedPath = (i + 1 < chain.size()) ? chain.at(i + 1) : QString();
    }
    for (qsizetype i = 0; i < m_columns.size(); ++i)
    {
        Column& column = m_columns[i];
        if (!column.loaded && !column.loading)
        {
            startLoad(i);
        }
        else
        {
            applySelection(column);
        }
    }
    scrollToEnd();
}

void ColumnBrowserWidget::Private::startLoad(qsizetype index)
{
    if (index < 0 || index >= m_columns.size())
    {
        return;
    }
    Column& column = m_columns[index];
    cancelColumn(column);

    column.loading = true;
    column.loaded = false;
    column.truncated = false;
    column.folders.clear();
    column.error.clear();
    column.cancel = CancelSource{};
    const CancelToken token = column.cancel.token();
    const quint64 requestId = ++m_nextRequestId;
    column.requestId = requestId;
    rebuildColumnItems(column);

    auto* watcher = new QFutureWatcher<LoadResult>(m_q);
    column.watcher = watcher;
    column.connection =
        QObject::connect(watcher, &QFutureWatcherBase::finished, m_q, [q = m_q, watcher] {
            q->m_private->onWatcherFinished(watcher);
        });

    const QString directory = column.directory;
    const bool showHidden = showHiddenEnabled();
    watcher->setFuture(QtConcurrent::run([directory, showHidden, token, requestId] {
        return readFolders(directory, showHidden, token, requestId);
    }));
}

void ColumnBrowserWidget::Private::cancelColumn(Column& column)
{
    column.cancel.cancel();
    column.cancel = CancelSource{};
    column.requestId = 0;
    column.loading = false;
    if (column.watcher != nullptr)
    {
        QFutureWatcher<LoadResult>* watcher = column.watcher;
        column.watcher = nullptr;
        if (column.connection)
        {
            QObject::disconnect(column.connection);
            column.connection = QMetaObject::Connection();
        }
        watcher->cancel();
        watcher->deleteLater();
    }
}

void ColumnBrowserWidget::Private::removeColumnAt(qsizetype index)
{
    if (index < 0 || index >= m_columns.size())
    {
        return;
    }
    cancelColumn(m_columns[index]);
    if (m_columns[index].view != nullptr)
    {
        QListWidget* view = m_columns[index].view;
        m_columns[index].view = nullptr;
        m_columnLayout->removeWidget(view);
        view->hide();
        view->deleteLater();
    }
    m_columns.removeAt(index);
}

void ColumnBrowserWidget::Private::cancelAllColumns()
{
    while (!m_columns.isEmpty())
    {
        removeColumnAt(m_columns.size() - 1);
    }
}

void ColumnBrowserWidget::Private::appendPlaceholderColumn(const QString& text)
{
    Column column;
    column.view = createView();
    column.error = text;
    m_columnLayout->insertWidget(std::max(0, m_columnLayout->count() - 1), column.view);
    m_columns.append(std::move(column));
    applyColumnZoom(m_columns.last());
    rebuildColumnItems(m_columns.last());
    scrollToEnd();
}

void ColumnBrowserWidget::Private::addMessageItem(QListWidget* view, const QString& text)
{
    auto* item = new QListWidgetItem(text, view);
    item->setFlags(Qt::NoItemFlags);
    item->setToolTip(text);
}

void ColumnBrowserWidget::Private::rebuildColumnItems(Column& column)
{
    QListWidget* view = column.view;
    if (view == nullptr)
    {
        return;
    }
    view->clear();
    if (column.loading)
    {
        addMessageItem(view, ColumnBrowserWidget::tr("Loading..."));
        return;
    }
    if (!column.error.isEmpty())
    {
        addMessageItem(view, column.error);
        return;
    }
    if (!column.loaded)
    {
        return;
    }
    if (column.folders.isEmpty())
    {
        addMessageItem(view, ColumnBrowserWidget::tr("No folders"));
        return;
    }

    const qreal dpr = view->devicePixelRatioF();
    const int iconPx = columnIconSize(column.zoomPercent);
    view->setUpdatesEnabled(false);
    for (const FolderEntry& folder : column.folders)
    {
        auto* item = new QListWidgetItem(folder.name, view);
        item->setData(Qt::UserRole, folder.path);
        item->setToolTip(folder.path);
        const QIcon icon = iconFor(column.directory, folder.name, dpr, iconPx);
        if (!icon.isNull())
        {
            item->setIcon(icon);
        }
    }
    if (column.truncated)
    {
        addMessageItem(view, ColumnBrowserWidget::tr("... more folders not shown"));
    }
    view->setUpdatesEnabled(true);
}

void ColumnBrowserWidget::Private::applySelection(Column& column)
{
    QListWidget* view = column.view;
    if (view == nullptr)
    {
        return;
    }
    if (column.selectedPath.isEmpty())
    {
        view->setCurrentItem(nullptr);
        view->clearSelection();
        return;
    }
    for (int row = 0; row < view->count(); ++row)
    {
        QListWidgetItem* item = view->item(row);
        if (item == nullptr)
        {
            continue;
        }
        const QString itemPath = item->data(Qt::UserRole).toString();
        if (!itemPath.isEmpty() && samePath(itemPath, column.selectedPath))
        {
            view->setCurrentItem(item);
            item->setSelected(true);
            view->scrollToItem(item, QAbstractItemView::PositionAtCenter);
            return;
        }
    }
    view->setCurrentItem(nullptr);
    view->clearSelection();
}

void ColumnBrowserWidget::Private::onWatcherFinished(QFutureWatcher<LoadResult>* watcher)
{
    Column* target = nullptr;
    for (Column& column : m_columns)
    {
        if (column.watcher == watcher)
        {
            target = &column;
            break;
        }
    }
    if (target == nullptr)
    {
        // The column was removed/replaced while the read was in flight.
        watcher->deleteLater();
        return;
    }

    if (target->connection)
    {
        QObject::disconnect(target->connection);
        target->connection = QMetaObject::Connection();
    }
    target->watcher = nullptr;
    const quint64 expectedId = target->requestId;
    watcher->deleteLater();

    if (watcher->isCanceled())
    {
        target->loading = false;
        target->loaded = false;
        target->requestId = 0;
        target->folders.clear();
        target->truncated = false;
        target->error = ColumnBrowserWidget::tr("Folder read was cancelled");
        rebuildColumnItems(*target);
        return;
    }

    const LoadResult result = watcher->result();
    target->loading = false;
    target->requestId = 0;
    if (result.requestId != expectedId)
    {
        // Defensive: identity was matched above, so this cannot normally happen.
        rebuildColumnItems(*target);
        return;
    }
    if (result.cancelled)
    {
        target->loaded = false;
        target->folders.clear();
        target->truncated = false;
        target->error = ColumnBrowserWidget::tr("Folder read was cancelled");
    }
    else if (!result.ok)
    {
        target->loaded = false;
        target->folders.clear();
        target->truncated = false;
        target->error = result.error.isEmpty() ? ColumnBrowserWidget::tr("Cannot read folder")
                                               : result.error;
    }
    else
    {
        target->loaded = true;
        target->folders = result.folders;
        target->truncated = result.truncated;
        target->error.clear();
    }
    rebuildColumnItems(*target);
    applySelection(*target);
}

void ColumnBrowserWidget::Private::scrollToEnd()
{
    QTimer::singleShot(0, m_q, [q = m_q] {
        if (q->m_private == nullptr || q->m_private->m_scroll == nullptr)
        {
            return;
        }
        QScrollBar* bar = q->m_private->m_scroll->horizontalScrollBar();
        if (bar != nullptr)
        {
            bar->setValue(bar->maximum());
        }
    });
}

void ColumnBrowserWidget::Private::refreshIcons()
{
    for (Column& column : m_columns)
    {
        if (column.view == nullptr || column.directory.isEmpty())
        {
            continue;
        }
        const qreal dpr = column.view->devicePixelRatioF();
        const int iconPx = columnIconSize(column.zoomPercent);
        for (int row = 0; row < column.view->count(); ++row)
        {
            QListWidgetItem* item = column.view->item(row);
            if (item == nullptr || item->data(Qt::UserRole).toString().isEmpty())
            {
                continue;
            }
            const QIcon icon = iconFor(column.directory, item->text(), dpr, iconPx);
            if (!icon.isNull())
            {
                item->setIcon(icon);
            }
        }
    }
}

QIcon ColumnBrowserWidget::Private::iconFor(const QString& directory, const QString& name, qreal dpr, int iconPx)
{
    if (!m_icons.isNull() && !directory.isEmpty())
    {
        const QPixmap pixmap = m_icons->iconFor(directory, QStringView(name), true, iconPx, dpr);
        if (!pixmap.isNull())
        {
            return QIcon(pixmap);
        }
    }
    return m_fallbackFolderIcon;
}

QString ColumnBrowserWidget::Private::zoomKeyForDirectory(const QString& directory) const
{
    if (directory.isEmpty())
    {
        return {};
    }
    return normalizePath(directory).toLower();
}

void ColumnBrowserWidget::Private::loadZoomMap()
{
    m_zoomByDirectory.clear();
    const QVariant stored = Settings::instance().value(QLatin1String(kColumnZoomSettingsKey));
    if (!stored.isValid())
    {
        return;
    }
    const QByteArray json = stored.toString().trimmed().toUtf8();
    if (json.isEmpty())
    {
        return;
    }
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isObject())
    {
        return;
    }
    const QJsonObject object = document.object();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
    {
        if (!it.value().isDouble())
        {
            continue;
        }
        const int percent = std::clamp(it.value().toInt(100), kMinZoom, kMaxZoom);
        if (percent == 100)
        {
            continue;
        }
        const QString key = it.key().toLower();
        if (!key.isEmpty())
        {
            m_zoomByDirectory.insert(key, percent);
        }
    }
}

void ColumnBrowserWidget::Private::persistZoomMap()
{
    Settings& settings = Settings::instance();
    QJsonObject object;
    for (auto it = m_zoomByDirectory.constBegin(); it != m_zoomByDirectory.constEnd(); ++it)
    {
        if (it.value() != 100 && !it.key().isEmpty())
        {
            object.insert(it.key(), it.value());
        }
    }
    if (object.isEmpty())
    {
        settings.remove(QLatin1String(kColumnZoomSettingsKey));
        return;
    }
    settings.setValue(QLatin1String(kColumnZoomSettingsKey),
                      QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
}

void ColumnBrowserWidget::Private::rememberColumnZoom(const QString& directory, int percent)
{
    const QString key = zoomKeyForDirectory(directory);
    if (key.isEmpty())
    {
        // Placeholder columns have no directory; their zoom is never stored.
        return;
    }
    const int clamped = std::clamp(percent, kMinZoom, kMaxZoom);
    if (clamped == 100)
    {
        if (m_zoomByDirectory.remove(key) == 0)
        {
            return;
        }
    }
    else
    {
        if (m_zoomByDirectory.value(key, 100) == clamped)
        {
            return;
        }
        m_zoomByDirectory.insert(key, clamped);
    }
    persistZoomMap();
}

void ColumnBrowserWidget::Private::applyColumnZoom(Column& column)
{
    QListWidget* view = column.view;
    if (view == nullptr)
    {
        return;
    }
    const int percent = std::clamp(column.zoomPercent, kMinZoom, kMaxZoom);
    QFont font = m_baseFont;
    if (font.pixelSize() > 0)
    {
        font.setPixelSize(std::max(1, qRound(font.pixelSize() * percent / 100.0)));
    }
    else if (font.pointSizeF() > 0)
    {
        font.setPointSizeF(std::max(6.0, font.pointSizeF() * percent / 100.0));
    }
    // Mark the view and its viewport as manually scaled so the appearance
    // runtime never overwrites the per-column zoom with the window zoom.
    view->setProperty("fcManualFont", true);
    view->setFont(font);
    if (QWidget* viewport = view->viewport())
    {
        viewport->setProperty("fcManualFont", true);
        viewport->setFont(font);
        viewport->update();
    }
    const int iconPx = columnIconSize(percent);
    view->setIconSize(QSize(iconPx, iconPx));
    view->update();
}

void ColumnBrowserWidget::Private::handleWheelZoom(qsizetype index, QWheelEvent* wheel)
{
    if (wheel == nullptr || index < 0 || index >= m_columns.size())
    {
        return;
    }
    m_activeColumn = static_cast<int>(index);
    m_wheelZoomAccum += wheel->angleDelta().y();
    if (std::abs(m_wheelZoomAccum) >= kWheelStep)
    {
        const int direction = m_wheelZoomAccum > 0 ? 1 : -1;
        m_wheelZoomAccum = 0;
        zoomColumnAt(index, direction);
    }
}

void ColumnBrowserWidget::Private::zoomColumnAt(qsizetype index, int steps)
{
    if (index < 0 || index >= m_columns.size())
    {
        return;
    }
    Column& column = m_columns[index];
    const int next = std::clamp(column.zoomPercent + steps * kZoomStep, kMinZoom, kMaxZoom);
    if (next == column.zoomPercent)
    {
        return;
    }
    column.zoomPercent = next;
    applyColumnZoom(column);
    rememberColumnZoom(column.directory, next);
    refreshIcons();
}

qsizetype ColumnBrowserWidget::Private::activeColumnIndex() const
{
    if (m_columns.isEmpty())
    {
        return -1;
    }
    if (m_activeColumn >= 0 && static_cast<qsizetype>(m_activeColumn) < m_columns.size())
    {
        return m_activeColumn;
    }
    return m_columns.size() - 1;
}

qsizetype ColumnBrowserWidget::Private::columnIndexForWidget(const QWidget* widget) const
{
    if (widget == nullptr)
    {
        return -1;
    }
    for (qsizetype i = 0; i < m_columns.size(); ++i)
    {
        const QListWidget* view = m_columns.at(i).view;
        if (view == nullptr)
        {
            continue;
        }
        if (view == widget
            || (view->viewport() != nullptr && view->viewport() == widget))
        {
            return i;
        }
    }
    return -1;
}

bool ColumnBrowserWidget::Private::isBrowserChrome(const QWidget* widget) const
{
    if (widget == nullptr)
    {
        return false;
    }
    if (widget == m_q || widget == m_scroll || widget == m_container)
    {
        return true;
    }
    return m_scroll != nullptr && widget == m_scroll->viewport();
}

ColumnBrowserWidget::ColumnBrowserWidget(QWidget* parent)
    : QWidget(parent)
    , m_private(std::make_unique<Private>(this))
{
    refreshStyle();
    // Install the browser-chrome wheel filters only after m_private is alive:
    // installing them inside Private's constructor made QObject::ChildAdded /
    // reparenting events reach eventFilter() while m_private was still null.
    m_private->m_scroll->installEventFilter(this);
    if (QWidget* viewport = m_private->m_scroll->viewport())
    {
        viewport->installEventFilter(this);
    }
    if (m_private->m_container != nullptr)
    {
        m_private->m_container->installEventFilter(this);
    }
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(settingsKey::behaviorShowHidden))
        {
            refresh();
        }
    });
    m_private->loadZoomMap();
    m_private->syncToPath(QString(), false);
}

ColumnBrowserWidget::~ColumnBrowserWidget() = default;

void ColumnBrowserWidget::refreshStyle()
{
    if (m_private == nullptr || m_private->m_applyingStyle)
    {
        return;
    }
    const uistyle::Tokens t = uistyle::tokens();
    const QString sunken = t.sunken.name(QColor::HexRgb);
    const QString text = t.text.name(QColor::HexRgb);
    const QString lineSoft = t.lineSoft.name(QColor::HexRgb);
    const QString raised = t.raised.name(QColor::HexRgb);
    const QString selection = t.selection.name(QColor::HexRgb);
    const QString selectionText = t.selectionText.name(QColor::HexRgb);
    const QString sheet = QStringLiteral(
        "QScrollArea#fcColumnScroll { background-color: %1; border: none; }\n"
        "QWidget#fcColumnScrollViewport, QWidget#fcColumnContainer { background-color: %1; border: none; }\n"
        "QListWidget[fcColumnBrowser=\"true\"] {\n"
        "    background-color: %1; color: %2;\n"
        "    border: none; border-right: 1px solid %3;\n"
        "    border-radius: 0px; padding: 0px; outline: none;\n"
        "}\n"
        "QListWidget[fcColumnBrowser=\"true\"]::item {\n"
        "    padding: 2px 4px; border-radius: 0px;\n"
        "}\n"
        "QListWidget[fcColumnBrowser=\"true\"]::item:hover { background-color: %4; }\n"
        "QListWidget[fcColumnBrowser=\"true\"]::item:selected {\n"
        "    background-color: %5; color: %6;\n"
        "}\n")
                               .arg(sunken)
                               .arg(text)
                               .arg(lineSoft)
                               .arg(raised)
                               .arg(selection)
                               .arg(selectionText);
    if (styleSheet() == sheet)
    {
        return;
    }
    m_private->m_applyingStyle = true;
    setStyleSheet(sheet);
    m_private->m_applyingStyle = false;
}

void ColumnBrowserWidget::setBaseFont(const QFont& font)
{
    if (m_private->m_baseFont == font)
    {
        return;
    }
    m_private->m_baseFont = font;
    for (auto& column : m_private->m_columns)
    {
        m_private->applyColumnZoom(column);
    }
}

void ColumnBrowserWidget::zoomActiveColumn(int steps)
{
    const qsizetype index = m_private->activeColumnIndex();
    if (index < 0)
    {
        return;
    }
    m_private->m_activeColumn = static_cast<int>(index);
    m_private->zoomColumnAt(index, steps);
}

void ColumnBrowserWidget::resetActiveColumnZoom()
{
    const qsizetype index = m_private->activeColumnIndex();
    if (index < 0)
    {
        return;
    }
    m_private->m_activeColumn = static_cast<int>(index);
    auto& column = m_private->m_columns[index];
    if (column.zoomPercent == 100)
    {
        return;
    }
    column.zoomPercent = 100;
    m_private->applyColumnZoom(column);
    m_private->rememberColumnZoom(column.directory, 100);
    m_private->refreshIcons();
}

bool ColumnBrowserWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (m_private == nullptr)
    {
        return QWidget::eventFilter(watched, event);
    }
    auto* widget = qobject_cast<QWidget*>(watched);
    if (widget == nullptr)
    {
        return QWidget::eventFilter(watched, event);
    }
    const qsizetype index = m_private->columnIndexForWidget(widget);
    if (index < 0)
    {
        // Ctrl+wheel over the empty area/background of the browser still
        // zooms the active column instead of leaking to the window zoom.
        if (event->type() == QEvent::Wheel && m_private->isBrowserChrome(widget))
        {
            auto* wheel = static_cast<QWheelEvent*>(event);
            if ((wheel->modifiers() & Qt::ControlModifier) != 0)
            {
                const qsizetype active = m_private->activeColumnIndex();
                if (active >= 0)
                {
                    m_private->handleWheelZoom(active, wheel);
                }
                wheel->accept();
                return true;
            }
        }
        return QWidget::eventFilter(watched, event);
    }
    switch (event->type())
    {
    case QEvent::Enter:
    case QEvent::FocusIn:
    case QEvent::MouseButtonPress:
        m_private->m_activeColumn = static_cast<int>(index);
        break;
    case QEvent::Wheel:
    {
        auto* wheel = static_cast<QWheelEvent*>(event);
        if ((wheel->modifiers() & Qt::ControlModifier) != 0)
        {
            m_private->handleWheelZoom(index, wheel);
            wheel->accept();
            return true;
        }
        break;
    }
    default:
        break;
    }
    return QWidget::eventFilter(watched, event);
}

void ColumnBrowserWidget::wheelEvent(QWheelEvent* event)
{
    if (m_private == nullptr)
    {
        QWidget::wheelEvent(event);
        return;
    }
    if (event != nullptr && (event->modifiers() & Qt::ControlModifier) != 0)
    {
        const qsizetype active = m_private->activeColumnIndex();
        if (active >= 0)
        {
            m_private->handleWheelZoom(active, event);
        }
        event->accept();
        return;
    }
    QWidget::wheelEvent(event);
}

void ColumnBrowserWidget::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange
        || event->type() == QEvent::StyleChange)
    {
        refreshStyle();
    }
}

void ColumnBrowserWidget::setIconService(IconService* icons)
{
    Private& d = *m_private;
    if (d.m_iconsConnection)
    {
        QObject::disconnect(d.m_iconsConnection);
        d.m_iconsConnection = QMetaObject::Connection();
    }
    d.m_icons = icons;
    if (icons != nullptr)
    {
        d.m_iconsConnection = QObject::connect(icons, &IconService::iconReady, this, [this] {
            if (m_private->m_iconRefreshTimer != nullptr)
            {
                m_private->m_iconRefreshTimer->start();
            }
        });
    }
    d.refreshIcons();
}

QString ColumnBrowserWidget::currentPath() const
{
    return m_private->m_currentPath;
}

void ColumnBrowserWidget::setCurrentPath(const QString& path)
{
    m_private->syncToPath(path, false);
}

void ColumnBrowserWidget::refresh()
{
    m_private->syncToPath(m_private->m_currentPath, true);
}

int ColumnBrowserWidget::columnCount() const
{
    return static_cast<int>(m_private->m_columns.size());
}

int ColumnBrowserWidget::columnZoomPercent(int index) const
{
    if (index < 0 || index >= m_private->m_columns.size())
    {
        return 100;
    }
    return m_private->m_columns.at(index).zoomPercent;
}

} // namespace fc
