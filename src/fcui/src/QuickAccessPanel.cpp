#include "fcui/QuickAccessPanel.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcui/FindDialog.h"
#include "fcui/IconService.h"
#include "fcui/NetworkConnectDialog.h"
#include "fcui/VirtualFolders.h"
#include "fcwin/MtpProvider.h"
#include "fcwin/VfsProvider.h"

#include <QAction>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QLocale>
#include <QMenu>
#include <QShowEvent>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QStyle>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace fc {
namespace {

constexpr int pathRole = Qt::UserRole;
constexpr int kindRole = Qt::UserRole + 1;

// Pinned files (absolute paths). Kept as a literal here: Settings.h is
// owned elsewhere and has no constant for this key yet.
constexpr const char* pinnedFilesKey = settingsKey::navigationPinned;

enum class ItemKind
{
    Group,
    Bookmark,
    Pinned,
    Drive,
    Recent,
    System,
    Remote,
    RemoteGroup,
    SmartGroup,
    CollectionGroup,
    SmartFolderItem,
    CollectionItem
};

QTreeWidgetItem* addGroup(QTreeWidget* tree, const QString& title, ItemKind kind = ItemKind::Group)
{
    auto* group = new QTreeWidgetItem(tree);
    group->setText(0, title);
    group->setData(0, kindRole, static_cast<int>(kind));
    QFont font = group->font(0);
    font.setBold(true);
    group->setFont(0, font);
    group->setFlags(Qt::ItemIsEnabled);
    group->setExpanded(true);
    return group;
}

QTreeWidgetItem* addPathItem(QTreeWidgetItem* group, const QString& path, const QString& label,
                             const QIcon& icon, ItemKind kind)
{
    auto* item = new QTreeWidgetItem(group);
    item->setText(0, label);
    item->setIcon(0, icon);
    item->setData(0, pathRole, path);
    item->setData(0, kindRole, static_cast<int>(kind));
    item->setToolTip(0, (win::isVfsPath(path) || isVirtualFolderPath(path))
                             ? path
                             : QDir::toNativeSeparators(path));
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    return item;
}

QString labelForPath(const QString& path)
{
    if (win::isVfsPath(path))
    {
        return path;
    }
    {
        VirtualFolderKind kind;
        QString name;
        if (parseVirtualFolderPath(path, kind, name))
        {
            return name;
        }
    }
    const QString name = QFileInfo(path).fileName();
    return name.isEmpty() ? QDir::toNativeSeparators(path) : name;
}

QStringList uniquePaths(const QStringList& paths)
{
    QStringList result;
    result.reserve(paths.size());
    for (const QString& path : paths)
    {
        if (!path.isEmpty() && !result.contains(path))
        {
            result.append(path);
        }
    }
    return result;
}

// Absolute, cleaned form used for pinned-file storage and comparisons
// (Windows paths compare case-insensitively).
QString normalizedFilePath(const QString& path)
{
    const QFileInfo info(path);
    const QString absolute = info.isAbsolute() ? path : info.absoluteFilePath();
    return QDir::cleanPath(absolute);
}

QStringList pinnedFiles()
{
    return Settings::instance()
        .value(QLatin1String(pinnedFilesKey))
        .toStringList();
}

bool pinnedContains(const QStringList& pinned, const QString& path)
{
    const QString wanted = normalizedFilePath(path);
    return std::any_of(pinned.cbegin(), pinned.cend(), [&wanted](const QString& candidate) {
        return normalizedFilePath(candidate).compare(wanted, Qt::CaseInsensitive) == 0;
    });
}

} // namespace

QuickAccessPanel::QuickAccessPanel(IconService* icons, QWidget* parent)
    : QWidget(parent)
    , m_icons(icons)
{
    setMinimumWidth(200);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto* header = new QHBoxLayout();
    header->setContentsMargins(6, 2, 2, 2);
    header->setSpacing(2);

    m_titleLabel = new QLabel(tr("Places"), this);
    QFont titleFont = m_titleLabel->font();
    titleFont.setBold(true);
    m_titleLabel->setFont(titleFont);
    header->addWidget(m_titleLabel);
    header->addStretch(1);

    auto* refreshButton = new QToolButton(this);
    refreshButton->setObjectName(QStringLiteral("quickAccessRefreshButton"));
    refreshButton->setAutoRaise(true);
    refreshButton->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
    refreshButton->setToolTip(tr("Refresh"));
    refreshButton->setAccessibleName(tr("Refresh"));
    header->addWidget(refreshButton);

    layout->addLayout(header);

    m_tree = new QTreeWidget(this);
    m_tree->setObjectName(QStringLiteral("quickAccessTree"));
    m_tree->setAccessibleName(tr("Quick Access"));
    m_tree->setHeaderHidden(true);
    m_tree->setRootIsDecorated(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setIndentation(12);
    m_tree->setIconSize(QSize(16, 16));
    m_tree->setFrameShape(QFrame::NoFrame);
    m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setTextElideMode(Qt::ElideMiddle);
    m_tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);

    QFont compactFont = m_tree->font();
    if (compactFont.pointSizeF() > 1.0)
    {
        compactFont.setPointSizeF(compactFont.pointSizeF() - 1.0);
    }
    else if (compactFont.pixelSize() > 1)
    {
        compactFont.setPixelSize(compactFont.pixelSize() - 1);
    }
    m_tree->setFont(compactFont);

    layout->addWidget(m_tree, 1);

    connect(refreshButton, &QToolButton::clicked, this, &QuickAccessPanel::refresh);
    connect(m_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        activateItem(item);
    });
    connect(m_tree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int) {
        activateItem(item);
    });
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this,
            &QuickAccessPanel::showContextMenu);
    if (m_icons != nullptr)
    {
        connect(m_icons, &IconService::iconReady, this, [this] { refreshIcons(); });
    }
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(settingsKey::navigationBookmarks)
            || key == QLatin1String(pinnedFilesKey)
            || key == QStringLiteral("virtual/smartFolders") || key == QStringLiteral("virtual/collections")
            || key == QStringLiteral("network/connections"))
        {
            refresh();
        }
    });

    refresh();
    setZoomPercent(Settings::instance()
                       .value(QStringLiteral("view/placesFontZoom"),
                              Settings::instance().value(QStringLiteral("view/fontZoom"), 100))
                       .toInt());
}

int QuickAccessPanel::iconPixelSize() const
{
    return std::clamp(qRound(16 * m_zoomPercent / 100.0), 16, 64);
}

void QuickAccessPanel::setZoomPercent(int percent)
{
    m_zoomPercent = std::clamp(percent, 50, 250);

    // Same compact base font as construction (app font minus 1pt), scaled.
    QFont base = QGuiApplication::font();
    if (base.pointSizeF() > 1.0)
    {
        base.setPointSizeF(base.pointSizeF() - 1.0);
    }
    QFont scaled = base;
    scaled.setPointSizeF(std::max(6.0, base.pointSizeF() * m_zoomPercent / 100.0));
    m_tree->setFont(scaled);
    if (m_titleLabel != nullptr)
    {
        QFont titleFont = scaled;
        titleFont.setBold(true);
        m_titleLabel->setFont(titleFont);
    }
    const int px = iconPixelSize();
    m_tree->setIconSize(QSize(px, px));
    refreshIcons();
}

void QuickAccessPanel::refreshIcons()
{
    if (m_icons == nullptr || m_tree == nullptr)
    {
        return;
    }
    const int px = iconPixelSize();
    const qreal dpr = m_tree->devicePixelRatioF();
    for (int groupIndex = 0; groupIndex < m_tree->topLevelItemCount(); ++groupIndex)
    {
        QTreeWidgetItem* group = m_tree->topLevelItem(groupIndex);
        for (int i = 0; i < group->childCount(); ++i)
        {
            QTreeWidgetItem* item = group->child(i);
            const QString path = item->data(0, pathRole).toString();
            if (path.isEmpty() || win::isVfsPath(path) || isVirtualFolderPath(path))
            {
                continue; // remote entries keep their standard style icon
            }
            const QFileInfo info(path);
            const QPixmap pixmap =
                m_icons->iconFor(info.dir().path(), info.fileName(), info.isDir(), px, dpr);
            if (!pixmap.isNull())
            {
                item->setIcon(0, QIcon(pixmap));
            }
        }
    }
}

void QuickAccessPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    refresh();
}

void QuickAccessPanel::refreshPlaces()
{
    refresh();
}

void QuickAccessPanel::refresh()
{
    m_tree->clear();
    populateQuickAccess();
    populatePinned();
    populateDrives();
    populateRecent();
    populateSystem();
    populateRemote();
    populateVirtual();
    m_tree->expandAll();
    refreshIcons();
}

void QuickAccessPanel::populateQuickAccess()
{
    QTreeWidgetItem* group = addGroup(m_tree, tr("Quick Access"));
    const QStringList bookmarks = Settings::instance()
                                      .value(QLatin1String(settingsKey::navigationBookmarks))
                                      .toStringList();
    const QIcon icon = style()->standardIcon(QStyle::SP_DirIcon);
    for (const QString& path : uniquePaths(bookmarks))
    {
        addPathItem(group, path, labelForPath(path), icon, ItemKind::Bookmark);
    }
}

void QuickAccessPanel::populatePinned()
{
    QTreeWidgetItem* group = addGroup(m_tree, tr("Pinned"));
    const QIcon icon = style()->standardIcon(QStyle::SP_FileIcon);
    for (const QString& path : uniquePaths(pinnedFiles()))
    {
        addPathItem(group, path, labelForPath(path), icon, ItemKind::Pinned);
    }
}

void QuickAccessPanel::populateDrives()
{
    QTreeWidgetItem* group = addGroup(m_tree, tr("Drives"));
    const QIcon icon = style()->standardIcon(QStyle::SP_DriveHDIcon);

    QList<QStorageInfo> volumes = QStorageInfo::mountedVolumes();
    std::sort(volumes.begin(), volumes.end(),
              [](const QStorageInfo& left, const QStorageInfo& right) {
                  return left.rootPath().compare(right.rootPath(), Qt::CaseInsensitive) < 0;
              });

    for (const QStorageInfo& storage : volumes)
    {
        if (!storage.isValid() || !storage.isReady())
        {
            continue;
        }
        const QString root = QDir::fromNativeSeparators(storage.rootPath());
        QString name = storage.displayName();
        name = name.isEmpty() ? root : tr("%1 (%2)").arg(name, root);
        QTreeWidgetItem* item = addPathItem(group, root, name, icon, ItemKind::Drive);
        item->setToolTip(0,
                         tr("%1\n%2 free of %3")
                             .arg(QDir::toNativeSeparators(root),
                                  QLocale().formattedDataSize(storage.bytesAvailable()),
                                  QLocale().formattedDataSize(storage.bytesTotal())));
    }
}

void QuickAccessPanel::populateRecent()
{
    QTreeWidgetItem* group = addGroup(m_tree, tr("Recent"));
    const QStringList recent = Settings::instance()
                                   .value(QLatin1String(settingsKey::navigationRecent))
                                   .toStringList();
    const QIcon icon = style()->standardIcon(QStyle::SP_FileDialogListView);
    int shown = 0;
    for (const QString& path : uniquePaths(recent))
    {
        if (shown >= 10)
        {
            break;
        }
        addPathItem(group, path, labelForPath(path), icon, ItemKind::Recent);
        ++shown;
    }
}

void QuickAccessPanel::populateSystem()
{
    QTreeWidgetItem* group = addGroup(m_tree, tr("System"));

    struct Location
    {
        QStandardPaths::StandardLocation standardLocation;
        QString label;
        QStyle::StandardPixmap icon;
    };
    const Location locations[] = {
        {QStandardPaths::HomeLocation, tr("Home"), QStyle::SP_DirHomeIcon},
        {QStandardPaths::DesktopLocation, tr("Desktop"), QStyle::SP_DesktopIcon},
        {QStandardPaths::DocumentsLocation, tr("Documents"), QStyle::SP_DirIcon},
        {QStandardPaths::DownloadLocation, tr("Downloads"), QStyle::SP_DirIcon},
        {QStandardPaths::PicturesLocation, tr("Pictures"), QStyle::SP_DirIcon},
        {QStandardPaths::MusicLocation, tr("Music"), QStyle::SP_DirIcon},
        {QStandardPaths::MoviesLocation, tr("Videos"), QStyle::SP_DirIcon},
    };

    for (const Location& location : locations)
    {
        const QString path = QStandardPaths::writableLocation(location.standardLocation);
        if (path.isEmpty() || !QDir(path).exists())
        {
            continue;
        }
        addPathItem(group, path, location.label, style()->standardIcon(location.icon),
                    ItemKind::System);
    }
}

void QuickAccessPanel::populateRemote()
{
    QTreeWidgetItem* group = addGroup(m_tree, tr("Remote"), ItemKind::RemoteGroup);
    const QIcon networkIcon = style()->standardIcon(QStyle::SP_DriveNetIcon);
    const QIcon registryIcon = style()->standardIcon(QStyle::SP_FileDialogListView);

    const QStringList saved =
        uniquePaths(Settings::instance().value(QStringLiteral("network/connections")).toStringList());
    for (const QString& path : saved)
    {
        addPathItem(group, path, labelForPath(path), networkIcon, ItemKind::Remote);
    }

    const QStringList devices = win::mtpDeviceNames();
    for (qsizetype index = 0; index < devices.size(); ++index)
    {
        addPathItem(group, QStringLiteral("mtp://%1/").arg(index), devices.at(index), networkIcon,
                    ItemKind::Remote);
    }

    struct Hive
    {
        const char* authority;
        const char* label;
    };
    const Hive hives[] = {
        {"registry://HKLM", "Registry (HKLM)"},
        {"registry://HKCU", "Registry (HKCU)"},
        {"registry://HKCR", "Registry (HKCR)"},
        {"registry://HKU", "Registry (HKU)"},
        {"registry://HKCC", "Registry (HKCC)"},
    };
    for (const Hive& hive : hives)
    {
        addPathItem(group, QStringLiteral("%1/").arg(QLatin1String(hive.authority)),
                    tr(hive.label), registryIcon, ItemKind::Remote);
    }
}

void QuickAccessPanel::populateVirtual()
{
    const QIcon folderIcon = style()->standardIcon(QStyle::SP_DirIcon);
    const QIcon listIcon = style()->standardIcon(QStyle::SP_FileDialogListView);

    QTreeWidgetItem* smartGroup = addGroup(m_tree, tr("Smart Folders"), ItemKind::SmartGroup);
    for (const SmartFolderDef& definition : loadSmartFolders())
    {
        addPathItem(smartGroup, smartFolderPath(definition.name), definition.name, folderIcon,
                    ItemKind::SmartFolderItem);
    }

    QTreeWidgetItem* collectionGroup = addGroup(m_tree, tr("Collections"), ItemKind::CollectionGroup);
    for (const FileCollectionDef& definition : loadCollections())
    {
        addPathItem(collectionGroup, collectionPath(definition.name), definition.name, listIcon,
                    ItemKind::CollectionItem);
    }
}

void QuickAccessPanel::activateItem(QTreeWidgetItem* item)
{
    if (item == nullptr)
    {
        return;
    }
    const QString path = item->data(0, pathRole).toString();
    if (path.isEmpty())
    {
        return;
    }
    const ItemKind kind = static_cast<ItemKind>(item->data(0, kindRole).toInt());
    if (kind == ItemKind::Pinned)
    {
        // pathRequested() carries directories; a pinned file activates
        // its parent folder (use "Open File" to open the file itself).
        QString directory = parentDirectory(path);
        if (directory.isEmpty())
        {
            directory = QFileInfo(path).absolutePath();
        }
        if (!directory.isEmpty())
        {
            emit pathRequested(directory);
        }
        return;
    }
    emit pathRequested(path);
}

void QuickAccessPanel::showContextMenu(const QPoint& position)
{
    QTreeWidgetItem* item = m_tree->itemAt(position);
    if (item == nullptr)
    {
        return;
    }
    const QString path = item->data(0, pathRole).toString();
    if (path.isEmpty())
    {
        const ItemKind groupKind = static_cast<ItemKind>(item->data(0, kindRole).toInt());
        if (groupKind == ItemKind::SmartGroup)
        {
            QMenu menu(this);
            QAction* newAction = menu.addAction(tr("New Smart Folder..."));
            connect(newAction, &QAction::triggered, this, [this] {
                bool accepted = false;
                const QString name = QInputDialog::getText(
                    this, tr("New Smart Folder"), tr("Name:"), QLineEdit::Normal, {}, &accepted).trimmed();
                if (!accepted || name.isEmpty())
                {
                    return;
                }
                FindDialog dialog(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation), this);
                dialog.exec(); // Close accepts the configured query as-is
                SmartFolderDef definition;
                definition.name = name;
                definition.query = dialog.currentQuery();
                if (definition.query.rootPath.isEmpty())
                {
                    QMessageBox::warning(this, tr("New Smart Folder"),
                                         tr("Select a search directory in the search form first."));
                    return;
                }
                upsertSmartFolder(definition);
                refresh();
                emit pathRequested(smartFolderPath(name));
            });
            menu.exec(m_tree->viewport()->mapToGlobal(position));
            return;
        }
        if (groupKind == ItemKind::CollectionGroup)
        {
            QMenu menu(this);
            QAction* newAction = menu.addAction(tr("New Collection..."));
            connect(newAction, &QAction::triggered, this, [this] {
                bool accepted = false;
                const QString name = QInputDialog::getText(
                    this, tr("New Collection"), tr("Name:"), QLineEdit::Normal, {}, &accepted).trimmed();
                if (!accepted || name.isEmpty())
                {
                    return;
                }
                FileCollectionDef definition;
                definition.name = name;
                upsertCollection(definition);
                refresh();
                emit pathRequested(collectionPath(name));
            });
            menu.exec(m_tree->viewport()->mapToGlobal(position));
            return;
        }
        if (groupKind == ItemKind::RemoteGroup)
        {
            QMenu menu(this);
            QAction* connectAction = menu.addAction(tr("Connect to Server..."));
            connect(connectAction, &QAction::triggered, this, [this] {
                NetworkConnectDialog dialog(this);
                if (dialog.exec() != QDialog::Accepted)
                {
                    return;
                }
                const QString authority = dialog.authority();
                const win::VfsCredentials credentials = dialog.credentials();
                win::cacheVfsCredentials(authority, credentials);
                Settings& settings = Settings::instance();
                QStringList connections =
                    settings.value(QStringLiteral("network/connections")).toStringList();
                const QString url = dialog.url();
                if (!connections.contains(url))
                {
                    connections.append(url);
                    settings.setValue(QStringLiteral("network/connections"), connections);
                }
                if (dialog.remember())
                {
                    win::storeCredential(authority, credentials);
                }
                refresh();
                emit pathRequested(url);
            });
            menu.exec(m_tree->viewport()->mapToGlobal(position));
        }
        return;
    }

    QMenu menu(this);
    const ItemKind kind = static_cast<ItemKind>(item->data(0, kindRole).toInt());
    if (kind == ItemKind::Bookmark)
    {
        QAction* removeAction = menu.addAction(tr("Remove"));
        connect(removeAction, &QAction::triggered, this, [this, path] { removeBookmark(path); });
        menu.addSeparator();
    }
    else if (kind == ItemKind::Remote && win::vfsSchemeOf(path) != QStringLiteral("registry")
             && win::vfsSchemeOf(path) != QStringLiteral("mtp"))
    {
        QAction* removeAction = menu.addAction(tr("Remove Connection"));
        connect(removeAction, &QAction::triggered, this, [this, path] {
            Settings& settings = Settings::instance();
            QStringList connections =
                settings.value(QStringLiteral("network/connections")).toStringList();
            if (connections.removeAll(path) > 0)
            {
                settings.setValue(QStringLiteral("network/connections"), connections);
                refresh();
            }
        });
        menu.addSeparator();
    }
    if (kind == ItemKind::SmartFolderItem)
    {
        VirtualFolderKind virtualKind;
        QString virtualName;
        [[maybe_unused]] const bool parsedSmart = parseVirtualFolderPath(path, virtualKind, virtualName);
        QAction* editAction = menu.addAction(tr("Edit Search..."));
        connect(editAction, &QAction::triggered, this, [this, virtualName] {
            const std::optional<SmartFolderDef> existing = findSmartFolder(virtualName);
            if (!existing)
            {
                return;
            }
            FindDialog dialog(existing->query.rootPath, this);
            dialog.seedQuery(existing->query);
            dialog.exec();
            SmartFolderDef definition = *existing;
            definition.query = dialog.currentQuery();
            if (definition.query.rootPath.isEmpty())
            {
                return;
            }
            upsertSmartFolder(definition);
            refresh();
        });
        QAction* removeAction = menu.addAction(tr("Remove"));
        connect(removeAction, &QAction::triggered, this, [this, virtualName] {
            removeSmartFolder(virtualName);
            refresh();
        });
        menu.addSeparator();
    }
    else if (kind == ItemKind::CollectionItem)
    {
        VirtualFolderKind virtualKind;
        QString virtualName;
        [[maybe_unused]] const bool parsedCollection = parseVirtualFolderPath(path, virtualKind, virtualName);
        QAction* removeAction = menu.addAction(tr("Remove"));
        connect(removeAction, &QAction::triggered, this, [this, virtualName] {
            removeCollection(virtualName);
            refresh();
        });
        menu.addSeparator();
    }
    const bool isLocalFile = !win::isVfsPath(path) && !isVirtualFolderPath(path)
                             && QFileInfo(path).isFile();
    if (isLocalFile)
    {
        if (pinnedContains(pinnedFiles(), path))
        {
            QAction* unpinAction = menu.addAction(tr("Unpin File"));
            connect(unpinAction, &QAction::triggered, this, [this, path] { unpinFile(path); });
        }
        else
        {
            QAction* pinAction = menu.addAction(tr("Pin File"));
            connect(pinAction, &QAction::triggered, this, [this, path] { pinFile(path); });
        }
        if (kind == ItemKind::Pinned)
        {
            QAction* openAction = menu.addAction(tr("Open File"));
            connect(openAction, &QAction::triggered, this, [path] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            });
        }
        menu.addSeparator();
    }
    QAction* copyAction = menu.addAction(tr("Copy Path"));
    connect(copyAction, &QAction::triggered, this, [path] {
        if (QClipboard* clipboard = QGuiApplication::clipboard())
        {
            clipboard->setText(path);
        }
    });
    menu.exec(m_tree->viewport()->mapToGlobal(position));
}

void QuickAccessPanel::removeBookmark(const QString& path)
{
    Settings& settings = Settings::instance();
    QStringList bookmarks =
        settings.value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
    if (bookmarks.removeAll(path) == 0)
    {
        return;
    }
    settings.setValue(QLatin1String(settingsKey::navigationBookmarks), bookmarks);
    refresh();
}

void QuickAccessPanel::pinFile(const QString& path)
{
    const QString normalized = normalizedFilePath(path);
    Settings& settings = Settings::instance();
    QStringList pinned = pinnedFiles();
    pinned.removeAll(normalized);
    pinned.removeAll(path);
    pinned.prepend(normalized);
    settings.setValue(QLatin1String(pinnedFilesKey), pinned);
    refresh();
}

void QuickAccessPanel::unpinFile(const QString& path)
{
    const QString wanted = normalizedFilePath(path);
    Settings& settings = Settings::instance();
    QStringList pinned = pinnedFiles();
    QStringList kept;
    kept.reserve(pinned.size());
    for (const QString& candidate : pinned)
    {
        if (normalizedFilePath(candidate).compare(wanted, Qt::CaseInsensitive) != 0)
        {
            kept.append(candidate);
        }
    }
    if (kept.size() == pinned.size())
    {
        return;
    }
    settings.setValue(QLatin1String(pinnedFilesKey), kept);
    refresh();
}

} // namespace fc
