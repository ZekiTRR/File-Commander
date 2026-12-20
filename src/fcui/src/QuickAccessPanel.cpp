#include "fcui/QuickAccessPanel.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcui/DirectoryTree.h"
#include "fcui/FindDialog.h"
#include "fcui/IconService.h"
#include "fcui/NetworkConnectDialog.h"
#include "fcui/VirtualFolders.h"
#include "fcwin/ShellIcons.h"
#include "fcwin/MtpProvider.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/VfsProvider.h"

#include <QAction>
#include <QButtonGroup>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QLocale>
#include <QMenu>
#include <QPixmap>
#include <QPushButton>
#include <QScrollBar>
#include <QShowEvent>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimer>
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
    CollectionItem,
    CustomGroup,
    CustomPlace,
    RecycleBin
};

bool sectionVisible(const char* id)
{
    return Settings::instance().value(QStringLiteral("places/sections/%1").arg(QLatin1String(id)), true).toBool();
}

bool placeIconsShown()
{
    return Settings::instance().value(QStringLiteral("places/showIcons"), true).toBool();
}

// Row height for the current density (places/density); -1 = default.
int densityRowHeight(const QString& density)
{
    if (density == QStringLiteral("compact"))
    {
        return 22;
    }
    if (density == QStringLiteral("minimal"))
    {
        return 18;
    }
    return -1;
}

// Both trees, including lazily loaded directories, use the same row geometry.
class PlacesDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        if (rowHeight > 0)
        {
            size.setHeight(std::max({rowHeight, option.fontMetrics.height(), option.decorationSize.height()}));
        }
        return size;
    }

    int rowHeight = -1;
};

struct CustomPlace
{
    QString name;
    QString path;
};

QList<CustomPlace> loadCustomPlaces()
{
    QList<CustomPlace> places;
    const QString text = Settings::instance().value(QStringLiteral("places/customPlaces")).toString();
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (!document.isArray())
    {
        return places;
    }
    for (const QJsonValue& value : document.array())
    {
        const QJsonObject object = value.toObject();
        CustomPlace place;
        place.name = object.value(QStringLiteral("name")).toString();
        place.path = object.value(QStringLiteral("path")).toString();
        if (!place.path.isEmpty())
        {
            places.append(place);
        }
    }
    return places;
}

void saveCustomPlaces(const QList<CustomPlace>& places)
{
    QJsonArray array;
    for (const CustomPlace& place : places)
    {
        QJsonObject object;
        object.insert(QStringLiteral("name"), place.name);
        object.insert(QStringLiteral("path"), place.path);
        array.append(object);
    }
    Settings::instance().setValue(
        QStringLiteral("places/customPlaces"),
        QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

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
    if (placeIconsShown())
    {
        item->setIcon(0, icon);
    }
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
            return kind == VirtualFolderKind::RecycleBin ? QObject::tr("Recycle Bin") : name;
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

QTreeWidgetItem* findItemByPath(QTreeWidgetItem* parent, const QString& path)
{
    for (int i = 0; i < parent->childCount(); ++i)
    {
        QTreeWidgetItem* child = parent->child(i);
        if (child->data(0, pathRole).toString() == path)
        {
            return child;
        }
        if (QTreeWidgetItem* found = findItemByPath(child, path))
        {
            return found;
        }
    }
    return nullptr;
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

    auto* modeGroup = new QButtonGroup(this);
    modeGroup->setExclusive(true);
    const auto makeModeButton = [this, modeGroup, &header](const QString& text, const char* mode) {
        auto* button = new QPushButton(text, this);
        button->setCheckable(true);
        button->setFlat(true);
        modeGroup->addButton(button);
        header->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, mode] {
            Settings::instance().setValue(QStringLiteral("places/mode"), QString::fromLatin1(mode));
        });
        return button;
    };
    m_modePlacesButton = makeModeButton(tr("Places"), "places");
    m_modeTreeButton = makeModeButton(tr("Tree"), "tree");
    m_modeBothButton = makeModeButton(tr("Both"), "both");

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

    // Pages: Places list / directory tree (follows the active panel,
    // Directory Opus style) / both stacked in a splitter.
    m_placesStack = new QStackedWidget(this);
    auto* placesPage = new QWidget(this);
    m_placesPageLayout = new QVBoxLayout(placesPage);
    m_placesPageLayout->setContentsMargins(0, 0, 0, 0);
    m_placesPageLayout->setSpacing(0);
    m_placesPageLayout->addWidget(m_tree);

    m_dirTree = new DirectoryTree(this);
    m_tree->setItemDelegate(new PlacesDelegate(m_tree));
    m_dirTree->setItemDelegate(new PlacesDelegate(m_dirTree));
    connect(m_dirTree, &DirectoryTree::pathActivated, this,
            [this](const QString& path) { emit pathRequested(path); });
    auto* treePage = new QWidget(this);
    m_treePageLayout = new QVBoxLayout(treePage);
    m_treePageLayout->setContentsMargins(0, 0, 0, 0);
    m_treePageLayout->setSpacing(0);
    m_treePageLayout->addWidget(m_dirTree);

    auto* bothPage = new QWidget(this);
    auto* bothLayout = new QVBoxLayout(bothPage);
    bothLayout->setContentsMargins(0, 0, 0, 0);
    bothLayout->setSpacing(0);
    m_bothSplitter = new QSplitter(Qt::Vertical, bothPage);
    bothLayout->addWidget(m_bothSplitter);

    m_placesStack->addWidget(placesPage);
    m_placesStack->addWidget(treePage);
    m_placesStack->addWidget(bothPage);
    layout->addWidget(m_placesStack, 1);
    applyMode();
    applyDensity();

    connect(refreshButton, &QToolButton::clicked, this, &QuickAccessPanel::refresh);
    connect(m_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        activateItem(item);
    });
    connect(m_tree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int) {
        activateItem(item);
    });
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this,
            &QuickAccessPanel::showContextMenu);
    m_iconRefreshTimer = new QTimer(this);
    m_iconRefreshTimer->setSingleShot(true);
    m_iconRefreshTimer->setInterval(30);
    connect(m_iconRefreshTimer, &QTimer::timeout, this, &QuickAccessPanel::refreshIcons);
    if (m_icons != nullptr)
    {
        connect(m_icons, &IconService::iconReady, this, [this] {
            if (m_iconRefreshTimer != nullptr)
            {
                m_iconRefreshTimer->start();
            }
        });
    }
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QStringLiteral("places/mode"))
        {
            applyMode();
        }
        else if (key == QStringLiteral("places/density") || key == QStringLiteral("places/indentation"))
        {
            applyDensity();
        }
        else if (key == QStringLiteral("view/placesFontZoom") || key == QStringLiteral("view/fontZoom"))
        {
            const auto& settings = Settings::instance();
            const QVariant stored = settings.value(QStringLiteral("view/placesFontZoom"));
            if (!stored.isValid() || key == QStringLiteral("view/placesFontZoom"))
            {
                setZoomPercent(stored.isValid() ? stored.toInt() : settings.value(QStringLiteral("view/fontZoom"), 100).toInt());
            }
        }
        else if (key.startsWith(QStringLiteral("plugins/")))
        {
            // Enabled WFX plugins may have changed; re-query on the next
            // deferred sidebar load.
            m_wfxCacheValid = false;
            m_placesDirty = true;
            if (isVisible())
            {
                refresh();
            }
        }
        else if (key == QLatin1String(settingsKey::navigationBookmarks)
                 || key == QLatin1String(pinnedFilesKey)
                 || key == QStringLiteral("virtual/smartFolders")
                 || key == QStringLiteral("virtual/collections")
                 || key == QStringLiteral("network/connections")
                 || key.startsWith(QStringLiteral("places/")))
        {
            m_placesDirty = true;
            if (isVisible())
            {
                refresh();
            }
        }
    });

    // Apply the persisted zoom before the first populate so items are built
    // once with the final font/icon size (single icon pass, no re-run after a
    // default-zoom refresh).
    setZoomPercent(Settings::instance()
                       .value(QStringLiteral("view/placesFontZoom"),
                              Settings::instance().value(QStringLiteral("view/fontZoom"), 100))
                       .toInt());
    // Populate the cheap sections synchronously so the widget is never empty
    // right after construction, then defer the blocking parts (mounted
    // volumes, MTP/WFX enumeration, shell-icon pass) to the event loop.
    refreshInitial();
    m_initialRefreshPending = true;
    QTimer::singleShot(0, this, [this] {
        if (!m_initialRefreshPending)
        {
            return;
        }
        m_initialRefreshPending = false;
        refresh();
    });
}

int QuickAccessPanel::iconPixelSize() const
{
    return std::clamp(qRound(16 * m_zoomPercent / 100.0), 16, 64);
}

void QuickAccessPanel::setZoomPercent(int percent)
{
    const int clampedPercent = std::clamp(percent, 50, 250);
    const bool zoomChanged = clampedPercent != m_zoomPercent;
    m_zoomPercent = clampedPercent;

    // Same compact base font as construction (app font minus 1pt), scaled.
    QFont scaled = QGuiApplication::font();
    if (scaled.pixelSize() > 0)
    {
        scaled.setPixelSize(std::max(6, qRound((scaled.pixelSize() - 1) * m_zoomPercent / 100.0)));
    }
    else
    {
        scaled.setPointSizeF(std::max(6.0, (scaled.pointSizeF() - 1.0) * m_zoomPercent / 100.0));
    }
    m_tree->setFont(scaled);
    m_dirTree->setFont(scaled);
    if (m_titleLabel != nullptr)
    {
        QFont titleFont = scaled;
        titleFont.setBold(true);
        m_titleLabel->setFont(titleFont);
    }
    const int px = iconPixelSize();
    m_tree->setIconSize(QSize(px, px));
    m_dirTree->setIconSize(QSize(px, px));
    // Repeated setZoomPercent() calls with the already-applied percentage
    // must not re-walk all items for nothing.
    if (zoomChanged)
    {
        refreshIcons();
    }
}

void QuickAccessPanel::applyMode()
{
    if (m_placesStack == nullptr || m_tree == nullptr || m_dirTree == nullptr)
    {
        return;
    }
    const QString mode =
        Settings::instance().value(QStringLiteral("places/mode"), QStringLiteral("places")).toString();
    if (mode == m_appliedMode)
    {
        return;
    }
    m_appliedMode = mode;
    const bool both = mode == QStringLiteral("both");
    const bool treeOnly = mode == QStringLiteral("tree");

    m_tree->setParent(nullptr);
    m_dirTree->setParent(nullptr);
    if (both)
    {
        m_bothSplitter->addWidget(m_dirTree);
        m_bothSplitter->addWidget(m_tree);
        m_placesStack->setCurrentIndex(2);
    }
    else if (treeOnly)
    {
        m_treePageLayout->addWidget(m_dirTree);
        m_placesStack->setCurrentIndex(1);
    }
    else
    {
        m_placesPageLayout->addWidget(m_tree);
        m_placesStack->setCurrentIndex(0);
    }
    if (m_modePlacesButton != nullptr)
    {
        m_modePlacesButton->setChecked(!both && !treeOnly);
        m_modeTreeButton->setChecked(treeOnly);
        m_modeBothButton->setChecked(both);
    }
}

void QuickAccessPanel::applyDensity()
{
    if (m_tree == nullptr)
    {
        return;
    }
    const QString density =
        Settings::instance().value(QStringLiteral("places/density"), QStringLiteral("comfortable")).toString();
    int indentation = Settings::instance().value(QStringLiteral("places/indentation"), 0).toInt();
    if (indentation <= 0)
    {
        indentation = density == QStringLiteral("compact") ? 10 : density == QStringLiteral("minimal") ? 6 : 12;
    }
    const auto apply = [indentation, height = densityRowHeight(density)](QTreeView* tree)
    {
        tree->setIndentation(indentation);
        static_cast<PlacesDelegate*>(tree->itemDelegate())->rowHeight = height;
        tree->doItemsLayout();
    };
    apply(m_tree);
    apply(m_dirTree);
}

void QuickAccessPanel::setActiveDirectory(const QString& path)
{
    if (path.isEmpty() || win::isVfsPath(path) || isVirtualFolderPath(path)
        || path.startsWith(QStringLiteral("archive://")))
    {
        return; // local directories only; keep the last local directory
    }
    const QString clean = QDir::cleanPath(path);
    if (clean == m_activeDirectory || m_dirTree == nullptr)
    {
        return;
    }
    m_activeDirectory = clean;
    m_dirTree->setCurrentPath(clean);
}

void QuickAccessPanel::refreshIcons()
{
    if (m_icons == nullptr || m_tree == nullptr || !placeIconsShown())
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
            const ItemKind kind = static_cast<ItemKind>(item->data(0, kindRole).toInt());
            if (kind == ItemKind::RecycleBin)
            {
                if (const QImage image = win::recycleBinIcon(px); !image.isNull())
                {
                    item->setIcon(0, QIcon(QPixmap::fromImage(image)));
                }
                continue;
            }
            const QString path = item->data(0, pathRole).toString();
            if (path.isEmpty() || win::isVfsPath(path) || isVirtualFolderPath(path))
            {
                continue; // remote entries keep their standard style icon
            }
            const QFileInfo info(path);
            const QPixmap pixmap =
                m_icons->iconFor(info.dir().path(), info.fileName(), info.isDir(), px, dpr);
            if (pixmap.isNull())
            {
                continue; // shell icon not loaded yet; the standard icon stays
            }
            // Skip only when the item already shows this exact pixmap.
            // Freshly rebuilt items carry a standard style icon, so a
            // plain "icon already set" test would keep them from ever
            // being upgraded to the shell icon.
            if (item->icon(0).pixmap(QSize(px, px), dpr).handle() == pixmap.handle())
            {
                continue;
            }
            item->setIcon(0, QIcon(pixmap));
        }
    }
}

void QuickAccessPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_placesDirty)
    {
        refresh();
    }
}

void QuickAccessPanel::refreshPlaces()
{
    m_volumesCacheValid = false;
    m_mtpCacheValid = false;
    m_wfxCacheValid = false;
    m_placesDirty = true;
    refresh();
}

void QuickAccessPanel::refresh()
{
    // A full refresh supersedes the deferred initial populate.
    m_initialRefreshPending = false;
    rebuildTree(true);
}

void QuickAccessPanel::refreshInitial()
{
    rebuildTree(false);
}

void QuickAccessPanel::rebuildTree(bool includeDeferredWork)
{
    m_placesDirty = false;
    QString selectedPath;
    int scrollValue = 0;
    if (m_tree->currentItem() != nullptr)
    {
        selectedPath = m_tree->currentItem()->data(0, pathRole).toString();
    }
    if (m_tree->verticalScrollBar() != nullptr)
    {
        scrollValue = m_tree->verticalScrollBar()->value();
    }
    m_tree->setUpdatesEnabled(false);
    m_tree->clear();
    if (sectionVisible("quickAccess"))
    {
        populateQuickAccess();
    }
    if (sectionVisible("custom"))
    {
        populateCustom();
    }
    if (sectionVisible("pinned"))
    {
        populatePinned();
    }
    if (includeDeferredWork && sectionVisible("drives"))
    {
        populateDrives();
    }
    if (sectionVisible("recent"))
    {
        populateRecent();
    }
    if (sectionVisible("system"))
    {
        populateSystem();
    }
    if (includeDeferredWork && sectionVisible("remote"))
    {
        populateRemote();
    }
    if (sectionVisible("smart") || sectionVisible("collections"))
    {
        populateVirtual();
    }
    // Drop group headers that ended up empty.
    for (int i = m_tree->topLevelItemCount() - 1; i >= 0; --i)
    {
        QTreeWidgetItem* group = m_tree->topLevelItem(i);
        if (group->childCount() == 0)
        {
            delete m_tree->takeTopLevelItem(i);
        }
    }
    m_tree->expandAll();
    QTreeWidgetItem* restored = nullptr;
    if (!selectedPath.isEmpty())
    {
        for (int i = 0; i < m_tree->topLevelItemCount() && restored == nullptr; ++i)
        {
            QTreeWidgetItem* topLevel = m_tree->topLevelItem(i);
            if (topLevel->data(0, pathRole).toString() == selectedPath)
            {
                restored = topLevel;
            }
            else
            {
                restored = findItemByPath(topLevel, selectedPath);
            }
        }
    }
    if (restored != nullptr)
    {
        m_tree->setCurrentItem(restored);
        m_tree->scrollToItem(restored, QAbstractItemView::EnsureVisible);
    }
    else if (m_tree->verticalScrollBar() != nullptr)
    {
        m_tree->verticalScrollBar()->setValue(scrollValue);
    }
    m_tree->setUpdatesEnabled(true);
    if (includeDeferredWork)
    {
        refreshIcons();
    }
}

void QuickAccessPanel::populateCustom()
{
    const QList<CustomPlace> places = loadCustomPlaces();
    if (places.isEmpty())
    {
        return;
    }
    QTreeWidgetItem* group = addGroup(m_tree, tr("Custom"), ItemKind::CustomGroup);
    for (const CustomPlace& place : places)
    {
        const QIcon icon = style()->standardIcon(QFileInfo(place.path).isDir() ? QStyle::SP_DirIcon
                                                                               : QStyle::SP_FileIcon);
        const QString label = place.name.isEmpty() ? labelForPath(place.path) : place.name;
        addPathItem(group, place.path, label, icon, ItemKind::CustomPlace);
    }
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

    if (!m_volumesCacheValid)
    {
        m_volumesCache = QStorageInfo::mountedVolumes();
        std::sort(m_volumesCache.begin(), m_volumesCache.end(),
                  [](const QStorageInfo& left, const QStorageInfo& right) {
                      return left.rootPath().compare(right.rootPath(), Qt::CaseInsensitive) < 0;
                  });
        m_volumesCacheValid = true;
    }

    for (const QStorageInfo& storage : m_volumesCache)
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
    const int recentLimit =
        std::clamp(Settings::instance().value(QStringLiteral("places/recentCount"), 10).toInt(), 0, 50);
    int shown = 0;
    for (const QString& path : uniquePaths(recent))
    {
        if (shown >= recentLimit)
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

    QIcon recycleIcon;
    if (const QImage image = win::recycleBinIcon(iconPixelSize()); !image.isNull())
    {
        recycleIcon = QIcon(QPixmap::fromImage(image));
    }
    else
    {
        recycleIcon = style()->standardIcon(QStyle::SP_TrashIcon);
    }
    QTreeWidgetItem* recycleBin =
        addPathItem(group, recycleBinPath(), tr("Recycle Bin"), recycleIcon, ItemKind::RecycleBin);
    recycleBin->setToolTip(0, tr("Recycle Bin"));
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

    if (!m_mtpCacheValid)
    {
        m_mtpNamesCache = win::mtpDeviceNames();
        m_mtpCacheValid = true;
    }
    for (qsizetype index = 0; index < m_mtpNamesCache.size(); ++index)
    {
        addPathItem(group, QStringLiteral("mtp://%1/").arg(index), m_mtpNamesCache.at(index), networkIcon,
                    ItemKind::Remote);
    }

    // WFX filesystem plugins appear as one root entry each. Loading enabled
    // plugins runs their DLL/init code, so it is deferred out of the
    // refresh/paint path; until the cache is filled the previous entries (if
    // any) are shown, and refresh() is only triggered when the list changes.
    if (!m_wfxCacheValid && !m_wfxLoadScheduled)
    {
        m_wfxLoadScheduled = true;
        QTimer::singleShot(0, this, &QuickAccessPanel::loadWfxPlaces);
    }
    const qsizetype wfxCount = std::min(m_wfxPathsCache.size(), m_wfxNamesCache.size());
    for (qsizetype index = 0; index < wfxCount; ++index)
    {
        addPathItem(group, m_wfxPathsCache.at(index), m_wfxNamesCache.at(index), networkIcon, ItemKind::Remote);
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

void QuickAccessPanel::loadWfxPlaces()
{
    m_wfxLoadScheduled = false;
    if (m_wfxCacheValid)
    {
        return;
    }

    QStringList labels;
    QStringList paths;
    // wfxHosts() lazily loads enabled WFX plugins (blocking on DLL code).
    // This runs from a deferred single-shot, never directly from populate.
    const auto& hosts = win::sharedPluginManager().wfxHosts();
    for (const auto& host : hosts)
    {
        if (host == nullptr)
        {
            continue;
        }
        const QString pluginName = host->pluginName();
        if (pluginName.isEmpty())
        {
            continue;
        }
        QString label = host->rootName().trimmed();
        if (label.isEmpty())
        {
            label = pluginName;
        }
        labels.append(label);
        paths.append(QStringLiteral("wfx://%1/").arg(pluginName));
    }

    m_wfxCacheValid = true;
    if (labels == m_wfxNamesCache && paths == m_wfxPathsCache)
    {
        return; // unchanged: no rebuild needed
    }
    m_wfxNamesCache = labels;
    m_wfxPathsCache = paths;
    if (isVisible())
    {
        refresh();
    }
    else
    {
        m_placesDirty = true;
    }
}

void QuickAccessPanel::populateVirtual()
{
    const QIcon folderIcon = style()->standardIcon(QStyle::SP_DirIcon);
    const QIcon listIcon = style()->standardIcon(QStyle::SP_FileDialogListView);

    if (sectionVisible("smart"))
    {
        QTreeWidgetItem* smartGroup = addGroup(m_tree, tr("Smart Folders"), ItemKind::SmartGroup);
        for (const SmartFolderDef& definition : loadSmartFolders())
        {
            addPathItem(smartGroup, smartFolderPath(definition.name), definition.name, folderIcon,
                        ItemKind::SmartFolderItem);
        }
    }

    if (sectionVisible("collections"))
    {
        QTreeWidgetItem* collectionGroup = addGroup(m_tree, tr("Collections"), ItemKind::CollectionGroup);
        for (const FileCollectionDef& definition : loadCollections())
        {
            addPathItem(collectionGroup, collectionPath(definition.name), definition.name, listIcon,
                        ItemKind::CollectionItem);
        }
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
        if (groupKind == ItemKind::CustomGroup)
        {
            QMenu menu(this);
            QAction* addAction = menu.addAction(tr("Add Place..."));
            connect(addAction, &QAction::triggered, this, &QuickAccessPanel::addCustomPlace);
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
    if (kind == ItemKind::RecycleBin)
    {
        QAction* emptyAction = menu.addAction(tr("Empty Recycle Bin..."));
        connect(emptyAction, &QAction::triggered, this, [this] { emit emptyRecycleBinRequested(); });
        menu.exec(m_tree->viewport()->mapToGlobal(position));
        return;
    }
    if (kind == ItemKind::CustomPlace)
    {
        QAction* editAction = menu.addAction(tr("Edit Place..."));
        connect(editAction, &QAction::triggered, this, [this, path] { editCustomPlace(path); });
        QAction* removeAction = menu.addAction(tr("Remove Place"));
        connect(removeAction, &QAction::triggered, this, [this, path] { removeCustomPlace(path); });
        menu.addSeparator();
    }
    else if (kind == ItemKind::Bookmark)
    {
        QAction* removeAction = menu.addAction(tr("Remove"));
        connect(removeAction, &QAction::triggered, this, [this, path] { removeBookmark(path); });
        menu.addSeparator();
    }
    else if (kind == ItemKind::Remote && win::vfsSchemeOf(path) != QStringLiteral("registry")
             && win::vfsSchemeOf(path) != QStringLiteral("mtp")
             && win::vfsSchemeOf(path) != QStringLiteral("wfx"))
    {
        QAction* removeAction = menu.addAction(tr("Remove Connection"));
        connect(removeAction, &QAction::triggered, this, [this, path] {
            Settings& settings = Settings::instance();
            QStringList connections =
                settings.value(QStringLiteral("network/connections")).toStringList();
            if (connections.removeAll(path) > 0)
            {
                settings.setValue(QStringLiteral("network/connections"), connections);
                // The user explicitly removed the connection: drop its
                // credentials too, both the in-memory copy (plaintext
                // password cached for this session) and the Windows
                // Credential Manager entry. Both are keyed by the provider
                // authority ("scheme://host[:port]"), which the shared
                // splitVfsPath() helper extracts; non-VFS entries yield an
                // empty authority and are simply skipped.
                const QString authority = win::isVfsPath(path) ? win::splitVfsPath(path).first : QString{};
                if (!authority.isEmpty())
                {
                    win::clearVfsCredentials(authority);
                    win::eraseCredential(authority);
                }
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

bool QuickAccessPanel::editCustomPlaceDialog(QString& name, QString& path)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Place"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* nameEdit = new QLineEdit(name, &dialog);
    nameEdit->setPlaceholderText(tr("Blank = folder/file name"));
    auto* pathEdit = new QLineEdit(path, &dialog);
    auto* browseButton = new QPushButton(tr("Browse..."), &dialog);
    auto* pathRow = new QHBoxLayout();
    pathRow->addWidget(pathEdit, 1);
    pathRow->addWidget(browseButton);
    connect(browseButton, &QPushButton::clicked, &dialog, [this, pathEdit] {
        const QString selected = QFileDialog::getExistingDirectory(
            this, tr("Select Folder"), QFileInfo(pathEdit->text()).absolutePath());
        if (!selected.isEmpty())
        {
            pathEdit->setText(QDir::toNativeSeparators(selected));
        }
    });

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Name:"), nameEdit);
    form->addRow(tr("Path:"), pathRow);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [pathEdit, &dialog] {
        if (pathEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(&dialog, tr("Place"), tr("A path is required."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    name = nameEdit->text().trimmed();
    path = QDir::cleanPath(pathEdit->text().trimmed());
    return true;
}

void QuickAccessPanel::addCustomPlace()
{
    QString name;
    QString path;
    if (!editCustomPlaceDialog(name, path))
    {
        return;
    }
    QList<CustomPlace> places = loadCustomPlaces();
    places.append(CustomPlace{name, path});
    saveCustomPlaces(places);
}

void QuickAccessPanel::editCustomPlace(const QString& path)
{
    QList<CustomPlace> places = loadCustomPlaces();
    for (CustomPlace& place : places)
    {
        if (QDir::cleanPath(place.path) == QDir::cleanPath(path))
        {
            QString name = place.name;
            QString placePath = place.path;
            if (editCustomPlaceDialog(name, placePath))
            {
                place.name = name;
                place.path = placePath;
                saveCustomPlaces(places);
            }
            return;
        }
    }
}

void QuickAccessPanel::removeCustomPlace(const QString& path)
{
    QList<CustomPlace> places = loadCustomPlaces();
    const int before = places.size();
    places.erase(std::remove_if(places.begin(), places.end(),
                                [&path](const CustomPlace& place) {
                                    return QDir::cleanPath(place.path) == QDir::cleanPath(path);
                                }),
                 places.end());
    if (places.size() != before)
    {
        saveCustomPlaces(places);
    }
}

} // namespace fc
