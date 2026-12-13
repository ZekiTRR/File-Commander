#include "fcui/PanelWidget.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcsearch/SearchEngine.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"
#include "fcui/ArchiveDialog.h"
#include "fcui/BookmarksDialog.h"
#include "fcui/DirectorySizeService.h"
#include "fcui/DirectoryTree.h"
#include "fcui/DirectoryTreeListModel.h"
#include "fcui/EntryInfoService.h"
#include "fcui/GitStatusService.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/FileColorsDialog.h"
#include "fcui/FileItemDelegate.h"
#include "fcui/FileTableModel.h"
#include "fcui/FilterDialog.h"
#include "fcui/IconService.h"
#include "fcui/PreviewPane.h"
#include "fcui/VfsCredentialsDialog.h"
#include "fcui/VirtualFolders.h"
#include "fcui/ViewerWindow.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/VfsProvider.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QInputDialog>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QMimeData>
#include <QPainter>
#include <QPolygonF>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShowEvent>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStorageInfo>
#include <QStyle>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cmath>
#include <expected>
#include <functional>
#include <memory>

namespace fc {
namespace {

using DirectoryResult = std::expected<DirectorySnapshotPtr, win::WinError>;

constexpr qsizetype maxHistoryEntries = 100;

QString normalizePath(const QString& raw)
{
    QString path = raw.trimmed();
    if (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
    {
        path = path.mid(1, path.size() - 2);
    }
    path = QDir::fromNativeSeparators(path);
    if (path.size() == 2 && path[1] == u':')
    {
        path += u'/';
    }
    return QDir::cleanPath(path);
}

// Virtual paths inside archives: "archive://<local archive file>/<inner path>".
// Parsing lives in fpfs/ArchivePath.h.
const QString archiveScheme = QStringLiteral("archive://");

QString normalizeInput(const QString& raw)
{
    QString path = raw.trimmed();
    if (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
    {
        path = path.mid(1, path.size() - 2);
    }
    if (path.startsWith(archiveScheme))
    {
        const ArchiveLocation location = parseArchivePath(path);
        if (!location.isArchive)
        {
            return {};
        }
        return makeArchivePath(QDir::cleanPath(location.archiveFile),
                               location.inner.isEmpty() ? QString() : QDir::cleanPath(location.inner));
    }
    if (isVirtualFolderPath(path))
    {
        VirtualFolderKind kind;
        QString name;
        return parseVirtualFolderPath(path, kind, name) ? path : QString{};
    }
    // Virtual-filesystem URLs keep their scheme/authority verbatim; only the
    // provider-relative remainder is cleaned (QDir::cleanPath on the whole
    // URL would collapse "ftp://host" to "ftp:/host").
    {
        QString candidate = path;
        if (!win::isVfsPath(candidate))
        {
            candidate.replace(u'\\', u'/');
        }
        if (win::isVfsPath(candidate))
        {
            const auto [authority, remainder] = win::splitVfsPath(candidate);
            QString cleanRemainder = QDir::cleanPath(QUrl::fromPercentEncoding(remainder.toUtf8()));
            if (cleanRemainder == QStringLiteral(".") || cleanRemainder.isEmpty())
            {
                cleanRemainder = QStringLiteral("/");
            }
            return authority + cleanRemainder;
        }
    }
    return normalizePath(path);
}

struct ArchiveListing
{
    std::shared_ptr<ArchiveProvider> provider;
    std::vector<ArchiveEntry> entries;
};

using ArchiveResult = std::expected<ArchiveListing, QString>;

struct VfsListing
{
    std::shared_ptr<win::VfsProvider> provider;
    std::vector<win::VfsEntryInfo> entries;
};

using VfsResult = std::expected<VfsListing, QString>;

// One flat record of a Smart Folder / File Collection listing. The entry
// name in the model is the full local path (see loadVirtualDirectory).
struct VirtualRecord
{
    QString path;
    qint64 size = 0;
    qint64 modifiedTicks = 0;
    bool isDirectory = false;
};

struct VirtualListing
{
    QList<VirtualRecord> records;
    int missingCount = 0;
};

// Table view that accepts files dragged from Explorer or another panel and
// reports them to the panel, which turns them into queued operations.
class FileTableView final : public QTableView
{
public:
    // The row is the drop target row (-1 for empty space); the owner resolves
    // a folder under the cursor into the target directory.
    using DropHandler = std::function<void(const QMimeData*, Qt::DropAction, int)>;

    explicit FileTableView(QWidget* parent = nullptr)
        : QTableView(parent)
    {
        m_typeAheadTimer.setSingleShot(true);
        m_typeAheadTimer.setInterval(800);
        connect(&m_typeAheadTimer, &QTimer::timeout, this, [this] { m_typeAhead.clear(); });
    }

    void setDropHandler(DropHandler handler)
    {
        m_dropHandler = std::move(handler);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QTableView::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QTableView::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        if (event->mimeData()->hasUrls() && m_dropHandler)
        {
            const int row = indexAt(event->position().toPoint()).row();
            m_dropHandler(event->mimeData(), event->proposedAction(), row);
            event->acceptProposedAction();
            return;
        }
        QTableView::dropEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        const QString text = event->text();
        if (!text.isEmpty() && text.at(0).isPrint() && (event->modifiers() & ~Qt::ShiftModifier) == Qt::NoModifier)
        {
            m_typeAhead += text;
            m_typeAheadTimer.start();
            if (selectByPrefix(m_typeAhead))
            {
                return;
            }
        }
        QTableView::keyPressEvent(event);
    }

private:
    bool selectByPrefix(const QString& prefix)
    {
        const auto* tableModel = qobject_cast<const FileTableModel*>(model());
        if (tableModel == nullptr)
        {
            return false;
        }
        for (int row = 0; row < tableModel->rowCount(); ++row)
        {
            const QStringView name = tableModel->nameView(tableModel->index(row, 0));
            if (name.startsWith(prefix, Qt::CaseInsensitive))
            {
                selectRow(row);
                scrollTo(tableModel->index(row, 0));
                return true;
            }
        }
        return false;
    }

    DropHandler m_dropHandler;
    QString m_typeAhead;
    QTimer m_typeAheadTimer;
};

// List/icon view with the same external-drop behaviour as FileTableView, so
// drag-and-drop also works outside Details mode.
class FileListView final : public QListView
{
public:
    using DropHandler = FileTableView::DropHandler;

    explicit FileListView(QWidget* parent = nullptr)
        : QListView(parent)
    {
    }

    void setDropHandler(DropHandler handler)
    {
        m_dropHandler = std::move(handler);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QListView::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QListView::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        if (event->mimeData()->hasUrls() && m_dropHandler)
        {
            const int row = indexAt(event->position().toPoint()).row();
            m_dropHandler(event->mimeData(), event->proposedAction(), row);
            event->acceptProposedAction();
            return;
        }
        QListView::dropEvent(event);
    }

private:
    DropHandler m_dropHandler;
};

// Sort direction arrows taken from Double Commander's theme
// (view-sort-ascending / view-sort-descending, 32px with 2x pixel ratio).
const QPixmap& sortAscendingPixmap()
{
    static const QPixmap pixmap = [] {
        QPixmap result(QStringLiteral(":/sort-ascending.png"));
        if (!result.isNull() && result.devicePixelRatio() == 1.0 && result.width() > 16)
        {
            result.setDevicePixelRatio(2.0);
        }
        return result;
    }();
    return pixmap;
}

const QPixmap& sortDescendingPixmap()
{
    static const QPixmap pixmap = [] {
        QPixmap result(QStringLiteral(":/sort-descending.png"));
        if (!result.isNull() && result.devicePixelRatio() == 1.0 && result.width() > 16)
        {
            result.setDevicePixelRatio(2.0);
        }
        return result;
    }();
    return pixmap;
}

// Flat file-manager style header (Double Commander / Salamander-like):
// no raised button chrome, just text with padding, a subtle bottom rule
// and a small sort arrow. The default QHeaderView style draws bevelled
// sections that make the panel look like a data table.
class FlatHeaderView final : public QHeaderView
{
public:
    using QHeaderView::QHeaderView;

protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override
    {
        const QPalette pal = palette();
        const QColor textColor = pal.color(QPalette::WindowText);

        painter->save();
        painter->fillRect(rect, pal.color(QPalette::Window));

        QColor ruleColor = textColor;
        ruleColor.setAlpha(70);
        painter->setPen(ruleColor);
        painter->drawLine(rect.bottomLeft(), rect.bottomRight());

        QString text;
        auto alignment = Qt::AlignLeft | Qt::AlignVCenter;
        if (model() != nullptr)
        {
            text = model()->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString();
            const QVariant alignValue = model()->headerData(logicalIndex, Qt::Horizontal, Qt::TextAlignmentRole);
            if (alignValue.isValid())
            {
                alignment = alignment | static_cast<Qt::Alignment>(alignValue.toInt());
            }
        }

        const bool isSortSection = logicalIndex == sortIndicatorSection();
        const QPixmap& arrowPixmap =
            sortIndicatorOrder() == Qt::DescendingOrder ? sortDescendingPixmap() : sortAscendingPixmap();
        const QSizeF arrowSize = arrowPixmap.isNull() ? QSizeF(16, 16) : arrowPixmap.deviceIndependentSize();
        const int rightInset = isSortSection ? -static_cast<int>(arrowSize.width()) - 14 : -8;
        const QRect textRect = rect.adjusted(8, 0, rightInset, 0);
        painter->setFont(font());
        painter->setPen(textColor);
        const QString elided = QFontMetrics(font()).elidedText(text, Qt::ElideRight, std::max(0, textRect.width()));
        painter->drawText(textRect, static_cast<int>(alignment), elided);

        if (isSortSection && !arrowPixmap.isNull())
        {
            const QPointF topLeft(rect.right() - 8 - arrowSize.width(), rect.center().y() - arrowSize.height() / 2.0);
            painter->drawPixmap(QRectF(topLeft, arrowSize), arrowPixmap, QRectF(arrowPixmap.rect()));
        }
        else if (isSortSection)
        {
            // Fallback if the theme icons failed to load.
            const QPointF center(rect.right() - 12, rect.center().y());
            const bool descending = sortIndicatorOrder() == Qt::DescendingOrder;
            const QPolygonF arrow({
                center + QPointF(-5.0, descending ? -3.0 : 3.0),
                center + QPointF(5.0, descending ? -3.0 : 3.0),
                center + QPointF(0.0, descending ? 4.0 : -4.0),
            });
            QColor arrowColor = textColor;
            arrowColor.setAlpha(180);
            painter->setBrush(arrowColor);
            painter->setPen(Qt::NoPen);
            painter->drawPolygon(arrow);
        }
        painter->restore();
    }
};

// Small width floor shared by every column, Name included. There is no
// special minimum for Name: it can be made almost arbitrarily narrow (and
// grown back by dragging the neighboring border), exactly like in Double
// Commander, where the AutoFill column is floored at 0. The header's global
// minimumSectionSize uses the same value, so Qt's own drag clamping and our
// pair-trade math agree instead of fighting over a larger floor.
constexpr int minimumColumnWidth = 10;

// Human-readable size for the status bar (mirrors FileTableModel::formatSize).
QString formatSizeForStatus(std::uint64_t bytes)
{
    constexpr std::array<const char*, 5> unitNames{"B", "KB", "MB", "GB", "TB"};
    if (bytes < 1024)
    {
        return QString::number(bytes) + QStringLiteral(" B");
    }
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < static_cast<int>(unitNames.size()))
    {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', 1) + u' ' + QLatin1String(unitNames[static_cast<std::size_t>(unit)]);
}

// Named column layout profiles (visibility + widths per logical column).
struct ColumnProfile
{
    QString name;
    QList<int> hidden;
    QList<int> widths; // logical order; empty = keep current widths
    bool builtin = false;
    bool operator==(const ColumnProfile&) const = default;
};

QList<ColumnProfile> builtinColumnProfiles()
{
    return {
        {QStringLiteral("Default"), {5, 6, 7, 8, 9, 10}, {}, true},
        {QStringLiteral("Explorer"), {5, 8, 9, 10}, {}, true},
        {QStringLiteral("Developer"), {}, {}, true},
    };
}

QList<ColumnProfile> loadColumnProfiles()
{
    QList<ColumnProfile> profiles = builtinColumnProfiles();
    const QString stored = Settings::instance().value(QStringLiteral("view/columnProfilesV1")).toString();
    if (stored.isEmpty())
    {
        return profiles;
    }
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
    if (!document.isArray())
    {
        return profiles;
    }
    for (const QJsonValue& value : document.array())
    {
        if (!value.isObject())
        {
            continue;
        }
        const QJsonObject object = value.toObject();
        ColumnProfile profile;
        profile.name = object.value(QStringLiteral("name")).toString();
        if (profile.name.isEmpty())
        {
            continue;
        }
        for (const QJsonValue& hidden : object.value(QStringLiteral("hidden")).toArray())
        {
            profile.hidden.append(hidden.toInt());
        }
        for (const QJsonValue& width : object.value(QStringLiteral("widths")).toArray())
        {
            profile.widths.append(width.toInt());
        }
        profiles.append(std::move(profile));
    }
    return profiles;
}

void saveUserColumnProfiles(const QList<ColumnProfile>& profiles)
{
    QJsonArray array;
    for (const ColumnProfile& profile : profiles)
    {
        if (profile.builtin)
        {
            continue;
        }
        QJsonArray hidden;
        for (const int column : profile.hidden)
        {
            hidden.append(column);
        }
        QJsonArray widths;
        for (const int width : profile.widths)
        {
            widths.append(width);
        }
        array.append(QJsonObject{{QStringLiteral("name"), profile.name},
                                 {QStringLiteral("hidden"), hidden},
                                 {QStringLiteral("widths"), widths}});
    }
    Settings::instance().setValue(QStringLiteral("view/columnProfilesV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

QString encodeSortKeys(const QList<FileTableModel::SortKey>& keys)
{
    QStringList parts;
    for (const auto& key : keys)
    {
        parts.append(QStringLiteral("%1:%2").arg(key.column).arg(static_cast<int>(key.order)));
    }
    return parts.join(u',');
}

QList<FileTableModel::SortKey> decodeSortKeys(const QString& text)
{
    QList<FileTableModel::SortKey> keys;
    for (const QString& part : text.split(u',', Qt::SkipEmptyParts))
    {
        const QStringList pieces = part.split(u':');
        if (pieces.size() != 2)
        {
            continue;
        }
        bool columnOk = false;
        bool orderOk = false;
        const int column = pieces.at(0).toInt(&columnOk);
        const int order = pieces.at(1).toInt(&orderOk);
        if (columnOk && orderOk && column >= 0 && column < FileTableModel::ColumnCount)
        {
            keys.append({column, static_cast<Qt::SortOrder>(order)});
        }
    }
    return keys;
}

// Accessible name for an icon-only button: its tooltip with a trailing
// parenthetical shortcut hint stripped ("Back (Alt+Left)" -> "Back").
QString accessibleNameFromToolTip(const QString& tooltip)
{
    QString name = tooltip.trimmed();
    const qsizetype hint = name.lastIndexOf(QStringLiteral(" ("));
    if (hint > 0 && name.endsWith(u')'))
    {
        name = name.left(hint).trimmed();
    }
    return name;
}

// Sets a flag for the scope and restores the previous value afterwards, so
// nested programmatic resizes (compensation inside a fit) stay guarded.
struct ScopedFitGuard
{
    explicit ScopedFitGuard(bool& flag)
        : m_flag(flag)
        , m_previous(flag)
    {
        m_flag = true;
    }
    ~ScopedFitGuard()
    {
        m_flag = m_previous;
    }
    ScopedFitGuard(const ScopedFitGuard&) = delete;
    ScopedFitGuard& operator=(const ScopedFitGuard&) = delete;

    bool& m_flag;
    bool m_previous;
};

} // namespace

PanelWidget::PanelWidget(IconService* icons, QWidget* parent)
    : QWidget(parent)
{
    // Pane sizes are owned by the splitters, never by content: ignoring
    // the horizontal size hint keeps navigation (folder/archive loads,
    // column auto-fitting) from resizing panels, only columns adapt.
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    const auto makeButton = [this](QStyle::StandardPixmap icon, const QString& tooltip) {
        auto* button = new QToolButton(this);
        button->setIcon(style()->standardIcon(icon));
        button->setToolTip(tooltip);
        button->setAccessibleName(accessibleNameFromToolTip(tooltip));
        button->setAutoRaise(true);
        return button;
    };

    m_backButton = makeButton(QStyle::SP_ArrowBack, tr("Back (Alt+Left)"));
    m_forwardButton = makeButton(QStyle::SP_ArrowForward, tr("Forward (Alt+Right)"));
    m_upButton = makeButton(QStyle::SP_ArrowUp, tr("Up (Backspace)"));
    auto* refreshButton = makeButton(QStyle::SP_BrowserReload, tr("Refresh (Ctrl+R)"));

    m_treeButton = new QToolButton(this);
    m_treeButton->setIcon(style()->standardIcon(QStyle::SP_DirOpenIcon));
    m_treeButton->setToolTip(tr("Directory Tree (Ctrl+Shift+T)"));
    m_treeButton->setAccessibleName(tr("Directory Tree"));
    m_treeButton->setCheckable(true);
    m_treeButton->setAutoRaise(true);

    m_driveCombo = new QComboBox(this);
    m_driveCombo->setToolTip(tr("Drive"));
    m_driveCombo->setAccessibleName(tr("Drive"));
    m_driveCombo->setMinimumWidth(140);
    m_driveCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    populateDrives();

    m_pathEdit = new QLineEdit(this);
    m_pathEdit->setPlaceholderText(tr("Path"));
    m_pathEdit->setToolTip(tr("Address bar (Alt+D)"));
    m_pathEdit->setAccessibleName(tr("Address bar"));
    m_pathEdit->hide();

    m_breadcrumbBar = new QWidget(this);
    m_breadcrumbLayout = new QHBoxLayout(m_breadcrumbBar);
    m_breadcrumbLayout->setContentsMargins(0, 0, 0, 0);
    m_breadcrumbLayout->setSpacing(2);

    m_bookmarksButton = new QToolButton(this);
    m_bookmarksButton->setIcon(style()->standardIcon(QStyle::SP_DialogSaveButton));
    m_bookmarksButton->setToolTip(tr("Bookmarks (Ctrl+D adds the current folder)"));
    m_bookmarksButton->setAccessibleName(tr("Bookmarks"));
    m_bookmarksButton->setAutoRaise(true);
    connect(m_bookmarksButton, &QToolButton::clicked, this, &PanelWidget::showBookmarksMenu);

    m_viewModeCombo = new QComboBox(this);
    m_viewModeCombo->setToolTip(tr("View mode"));
    m_viewModeCombo->setAccessibleName(tr("View mode"));
    m_viewModeCombo->addItem(tr("Details"), DetailsMode);
    m_viewModeCombo->addItem(tr("List"), ListMode);
    m_viewModeCombo->addItem(tr("Icons"), IconsMode);
    m_viewModeCombo->addItem(tr("Thumbnails"), ThumbnailsMode);
    m_viewModeCombo->addItem(tr("Tiles"), TilesMode);
    m_viewModeCombo->addItem(tr("Gallery"), GalleryMode);
    m_viewModeCombo->addItem(tr("Compact"), CompactMode);
    m_viewModeCombo->addItem(tr("Preview"), PreviewMode);
    m_viewModeCombo->addItem(tr("Tree in list"), TreeListMode);
    m_viewModeCombo->addItem(tr("Flat view"), FlatMode);
    m_viewModeCombo->addItem(tr("Branch view"), BranchMode);

    m_filterButton = new QToolButton(this);
    m_filterButton->setText(tr("Filter"));
    m_filterButton->setCheckable(true);
    m_filterButton->setAutoRaise(true);
    m_filterButton->setToolTip(tr("Filter by extension / attributes"));
    m_filterButton->setAccessibleName(accessibleNameFromToolTip(tr("Filter by extension / attributes")));
    connect(m_filterButton, &QToolButton::clicked, this, &PanelWidget::showFilterDialog);

    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(tr("Filter (Ctrl+F, Esc to clear)"));
    m_filterEdit->setAccessibleName(tr("Quick filter"));
    m_filterEdit->setClearButtonEnabled(true);
    m_filterEdit->hide();

    auto* toolbar = new QHBoxLayout();
    toolbar->setContentsMargins(0, 0, 0, 0);
    toolbar->addWidget(m_backButton);
    toolbar->addWidget(m_forwardButton);
    toolbar->addWidget(m_upButton);
    toolbar->addWidget(refreshButton);
    toolbar->addWidget(m_treeButton);
    toolbar->addWidget(m_driveCombo);
    toolbar->addWidget(m_breadcrumbBar, 1);
    toolbar->addWidget(m_pathEdit, 1);
    toolbar->addWidget(m_bookmarksButton);
    toolbar->addWidget(m_filterButton);
    toolbar->addWidget(m_viewModeCombo);

    m_model = new FileTableModel(this);
    m_directorySizes = new DirectorySizeService(this);
    m_model->setDirectorySizeService(m_directorySizes);
    m_directorySizes->setEnabled(
        Settings::instance()
            .value(QLatin1String(settingsKey::behaviorCountFolderSizes), true)
            .toBool());
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(settingsKey::behaviorCountFolderSizes))
        {
            m_directorySizes->setEnabled(Settings::instance()
                                              .value(QLatin1String(settingsKey::behaviorCountFolderSizes), true)
                                              .toBool());
        }
        else if (key == QStringLiteral("behavior/thumbnails")
                 && !Settings::instance().value(key, true).toBool()
                 && (m_currentViewMode == ThumbnailsMode || m_currentViewMode == GalleryMode))
        {
            setViewMode(DetailsMode);
        }
        else if (key == QStringLiteral("behavior/previewPane")
                 && !Settings::instance().value(key, true).toBool() && m_currentViewMode == PreviewMode)
        {
            setViewMode(DetailsMode);
        }
    });
    m_entryInfos = new EntryInfoService(this);
    m_model->setEntryInfoService(m_entryInfos);
    m_gitStatuses = new GitStatusService(this);
    m_model->setGitStatusService(m_gitStatuses);
    auto* tableView = new FileTableView(this);
    m_view = tableView;
    tableView->setHorizontalHeader(new FlatHeaderView(Qt::Horizontal, tableView));
    // The built-in header is clickable; a replacement header is not unless
    // told so, and without it header clicks never reach sortByColumn().
    tableView->horizontalHeader()->setSectionsClickable(true);
    m_view->viewport()->installEventFilter(this); // keeps Name fitted when scrollbars toggle
    tableView->horizontalHeader()->installEventFilter(this); // Name drag start/end tracking
    tableView->horizontalHeader()->viewport()->installEventFilter(this);
    m_view->setModel(m_model);
    m_view->setItemDelegate(new FileItemDelegate(icons, m_view));
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setSortingEnabled(true);
    m_view->setShowGrid(false);
    m_view->setWordWrap(false);
    m_view->setTextElideMode(Qt::ElideMiddle);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->verticalHeader()->hide();
    m_view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_view->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 10);
    m_view->horizontalHeader()->setSectionsMovable(true);
    // All columns are user-resizable (Interactive). The Name column used to
    // be Stretch, which squeezed it to icon width whenever the fixed-width
    // columns exceeded a narrow pane and made border-dragging feel broken;
    // fitNameColumn() now grows/shrinks it to fill the leftover space.
    m_view->horizontalHeader()->setMinimumSectionSize(minimumColumnWidth);
    m_view->setColumnWidth(FileTableModel::NameColumn, 260);
    const struct
    {
        int column;
        int width;
    } fixedColumns[] = {
        {FileTableModel::SizeColumn, 110},
        {FileTableModel::TypeColumn, 140},
        {FileTableModel::ModifiedColumn, 150},
        {FileTableModel::AttributesColumn, 110},
        {FileTableModel::OwnerColumn, 120},
        {FileTableModel::VersionColumn, 110},
        {FileTableModel::ManufacturerColumn, 140},
        {FileTableModel::HashColumn, 110},
        {FileTableModel::CountColumn, 90},
        {FileTableModel::GitColumn, 60},
    };
    for (const auto& entry : fixedColumns)
    {
        m_view->setColumnWidth(entry.column, entry.width);
    }

    const Settings& settings = Settings::instance();
    // V5 key: header states saved before the Git column was appended
    // cannot be mapped reliably (Qt state is opaque), so they are not
    // restored; explicit column widths below still migrate.
    const QByteArray columnState = settings.value(QStringLiteral("view/columnsV5")).toByteArray();
    if (!columnState.isEmpty())
    {
        // Restores column order/visibility (and legacy widths/modes).
        m_view->horizontalHeader()->restoreState(columnState);
    }
    {
        // Force predictable resize behaviour and clamp widths: legacy saved
        // states may contain a Name width squeezed by a narrow multi-pane
        // layout, which must not be resurrected.
        auto* header = m_view->horizontalHeader();
        header->setSectionsClickable(true); // restoreState may have reset it
        header->setMinimumSectionSize(minimumColumnWidth);
        for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
        {
            header->setSectionResizeMode(logical, QHeaderView::Interactive);
        }
        const auto clampWidth = [](int /*logical*/, int width) {
            return std::clamp(width, minimumColumnWidth, 4000);
        };
        const QStringList savedWidths = migratedColumnWidths(
            settings.value(QStringLiteral("view/columnWidths")).toString().split(u',', Qt::SkipEmptyParts));
        if (static_cast<int>(savedWidths.size()) == FileTableModel::ColumnCount)
        {
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                header->resizeSection(logical, clampWidth(logical, savedWidths.at(logical).toInt()));
            }
        }
        else
        {
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                header->resizeSection(logical, clampWidth(logical, header->sectionSize(logical)));
            }
        }
        fitNameColumn();
        if (columnState.isEmpty())
        {
            // No saved header state for the extended column set: start from
            // the active profile's visibility (Default hides the appended
            // metadata columns, preserving the familiar five-column layout).
            applyColumnProfile(
                settings.value(QStringLiteral("view/activeColumnProfile"), QStringLiteral("Default")).toString());
        }
    }
    // Column dragging: every column resizes normally (pull right = wider,
    // pull left = narrower). Name is the AutoFill column, so after dragging
    // any other column fitNameColumn() gives Name the remaining space.
    // Dragging Name itself trades its width against the neighboring visible
    // column, keeping the pane exactly filled. The trade is computed from
    // drag-start snapshots taken on the first emit: QHeaderView reports
    // sizes absolute from the grab point, so applying per-emit deltas
    // against our own corrected sizes would accumulate error and make the
    // column jump between extremes. Programmatic resizes are flagged and
    // ignored.
    connect(m_view->horizontalHeader(), &QHeaderView::sectionResized, this,
            [this](int logical, int oldSize, int newSize) {
                if (m_applyingColumnFit || logical < 0 || logical >= FileTableModel::ColumnCount)
                {
                    return;
                }
                m_userResizedColumns = true; // manual drag: stop startup auto-fitting
                auto* header = m_view->horizontalHeader();
                if (logical != FileTableModel::NameColumn)
                {
                    fitNameColumn();
                    return;
                }
                if (!m_nameDragActive)
                {
                    m_nameDragActive = true;
                    m_nameDragStartName = oldSize;
                    m_nameDragNeighbor = -1;
                    const int visual = header->visualIndex(logical);
                    for (int v = visual + 1; v < header->count() && m_nameDragNeighbor < 0; ++v)
                    {
                        const int candidate = header->logicalIndex(v);
                        if (!header->isSectionHidden(candidate))
                        {
                            m_nameDragNeighbor = candidate;
                        }
                    }
                    for (int v = visual - 1; v >= 0 && m_nameDragNeighbor < 0; --v)
                    {
                        const int candidate = header->logicalIndex(v);
                        if (!header->isSectionHidden(candidate))
                        {
                            m_nameDragNeighbor = candidate;
                        }
                    }
                    m_nameDragNeighborStart =
                        m_nameDragNeighbor >= 0 ? header->sectionSize(m_nameDragNeighbor) : 0;
                }
                const ScopedFitGuard guard(m_applyingColumnFit);
                if (m_nameDragNeighbor < 0)
                {
                    header->resizeSection(FileTableModel::NameColumn, m_nameDragStartName);
                    return;
                }
                // Pair trade: the two columns always keep the sum they had
                // when the drag started, so the pane stays exactly filled.
                const int pairSum = m_nameDragStartName + m_nameDragNeighborStart;
                int nameNew = newSize; // absolute from the grab point, no accumulation
                int neighborNew = pairSum - nameNew;
                neighborNew = std::clamp(neighborNew, minimumColumnWidth, 4000);
                nameNew = pairSum - neighborNew;
                if (nameNew < minimumColumnWidth)
                {
                    nameNew = minimumColumnWidth;
                    neighborNew = std::clamp(pairSum - nameNew, minimumColumnWidth, 4000);
                    nameNew = pairSum - neighborNew;
                }
                header->resizeSection(m_nameDragNeighbor, neighborNew);
                header->resizeSection(FileTableModel::NameColumn, nameNew);
            });
    // Right-click on the header toggles column visibility (Salamander-style).
    m_view->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_view->horizontalHeader(), &QWidget::customContextMenuRequested, this,
            [this](const QPoint& position) { showColumnVisibilityMenu(position); });
    const QVariant savedSortColumnV4 = settings.value(QStringLiteral("view/sortColumnV4"));
    const QVariant savedSortColumnV3 = settings.value(QStringLiteral("view/sortColumnV3"));
    const QVariant savedSortColumnV2 = settings.value(QStringLiteral("view/sortColumnV2"));
    const int sortColumn = savedSortColumnV4.isValid()
                               ? std::clamp(savedSortColumnV4.toInt(), 0, FileTableModel::ColumnCount - 1)
                               : savedSortColumnV3.isValid()
                                     ? std::clamp(savedSortColumnV3.toInt(),
                                                  0,
                                                  static_cast<int>(FileTableModel::AttributesColumn))
                                     : savedSortColumnV2.isValid()
                                           ? migratedSortColumnV2(savedSortColumnV2.toInt())
                                           : migratedSortColumn(
                                                 settings.value(QStringLiteral("view/sortColumn"),
                                                                FileTableModel::NameColumn)
                                                     .toInt());
    const auto sortOrder = static_cast<Qt::SortOrder>(
        settings.value(QStringLiteral("view/sortOrder"), static_cast<int>(Qt::AscendingOrder)).toInt());
    m_view->sortByColumn(sortColumn, sortOrder);
    // Multi-key sort (Ctrl+click on headers) restores on top of the primary
    // key set by sortByColumn above, which also sets the header indicator.
    if (const QList<FileTableModel::SortKey> savedKeys =
            decodeSortKeys(settings.value(QStringLiteral("view/sortKeysV1")).toString());
        savedKeys.size() > 1)
    {
        m_model->setSortKeys(savedKeys);
    }
    // Grouping, extension/attribute filters and file-type colors.
    m_model->setGroupingMode(static_cast<FileTableModel::GroupMode>(
        settings.value(QStringLiteral("view/groupByV1"), static_cast<int>(FileTableModel::GroupMode::None)).toInt()));
    {
        const QString extText = settings.value(QStringLiteral("view/extFilter")).toString();
        if (!extText.isEmpty())
        {
            m_model->setExtensionFilter(extText.split(u',', Qt::SkipEmptyParts));
            m_filterButton->setChecked(true);
        }
        const auto attrRequired =
            static_cast<std::uint32_t>(settings.value(QStringLiteral("view/attrFilterRequired"), 0).toInt());
        if (attrRequired != 0)
        {
            m_model->setAttributeFilter(attrRequired, 0);
            m_filterButton->setChecked(true);
        }
    }
    m_model->setFileColorRules(FileColorsDialog::loadFromSettings());
    const auto applyHighlightNewItems = [this]() {
        m_model->setHighlightNewItems(
            Settings::instance().value(QStringLiteral("view/highlightNewItems"), false).toBool(),
            Settings::instance().value(QStringLiteral("view/highlightNewMaxAgeHours"), 24).toInt());
    };
    applyHighlightNewItems();
    connect(&Settings::instance(), &Settings::changed, this, [this, applyHighlightNewItems](const QString& key) {
        if (key == QStringLiteral("view/fileColorsV1"))
        {
            m_model->setFileColorRules(FileColorsDialog::loadFromSettings());
        }
        else if (key == QStringLiteral("view/highlightNewItems")
                 || key == QStringLiteral("view/highlightNewMaxAgeHours"))
        {
            applyHighlightNewItems();
        }
    });

    tableView->setDragEnabled(true);
    tableView->setAcceptDrops(true);
    tableView->setDropIndicatorShown(true);
    tableView->setDragDropMode(QAbstractItemView::DragDrop);
    tableView->setDefaultDropAction(Qt::MoveAction);
    const auto handleExternalDrop = [this](const QMimeData* mimeData, Qt::DropAction action, int row) {
        QStringList sources;
        for (const QUrl& url : mimeData->urls())
        {
            if (url.isLocalFile())
            {
                sources.append(QDir::fromNativeSeparators(url.toLocalFile()));
            }
        }
        if (sources.isEmpty())
        {
            return;
        }
        // Dropping onto a folder targets that folder, not the panel directory.
        QString targetDirectory = m_currentPath;
        if (row >= 0)
        {
            const QModelIndex index = m_model->index(row, 0);
            if (const Entry* entry = m_model->entryAt(index); entry != nullptr && entry->isDirectory())
            {
                targetDirectory = joinPath(m_currentPath, m_model->nameView(index).toString());
            }
        }
        if (action == Qt::LinkAction)
        {
            emit dropLinkRequested(sources, targetDirectory);
        }
        else
        {
            emit dropRequested(sources, targetDirectory, action == Qt::MoveAction);
        }
    };
    tableView->setDropHandler(handleExternalDrop);

    m_tree = new DirectoryTree(this);
    m_tree->viewport()->installEventFilter(this); // side-button navigation
    m_tree->hide();

    auto* listView = new FileListView(this);
    m_listView = listView;
    m_listView->setModel(m_model);
    m_listView->setSelectionModel(m_view->selectionModel());
    m_listView->setItemDelegate(m_view->itemDelegate());
    m_listView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_listView->setUniformItemSizes(true);
    m_listView->setWordWrap(false);
    m_listView->setContextMenuPolicy(Qt::CustomContextMenu);
    listView->setDragEnabled(true);
    listView->setAcceptDrops(true);
    listView->setDragDropMode(QAbstractItemView::DragDrop);
    listView->setDefaultDropAction(Qt::MoveAction);
    listView->setDropHandler(handleExternalDrop);
    m_listView->viewport()->installEventFilter(this); // fast wheel scrolling

    m_treeListModel = new DirectoryTreeListModel(this);
    m_treeListView = new QTreeView(this);
    m_treeListView->setModel(m_treeListModel);
    m_treeListView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_treeListView->setDragEnabled(true);
    m_treeListView->setAcceptDrops(true);
    m_treeListView->setDragDropMode(QAbstractItemView::DragDrop);
    m_treeListView->setDefaultDropAction(Qt::MoveAction);
    m_treeListView->setContextMenuPolicy(Qt::CustomContextMenu);
    m_treeListView->setHeaderHidden(true);
    m_treeListView->setUniformRowHeights(true);
    m_treeListView->viewport()->installEventFilter(this); // fast wheel scrolling

    m_viewStack = new QStackedWidget(this);
    m_viewStack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_viewStack->addWidget(m_view);
    m_viewStack->addWidget(m_listView);
    m_viewStack->addWidget(m_treeListView);

    m_previewPane = new PreviewPane(this);
    m_previewPane->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_previewPane->hide();
    m_previewSplitter = new QSplitter(Qt::Horizontal, this);
    m_previewSplitter->addWidget(m_viewStack);
    m_previewSplitter->addWidget(m_previewPane);
    m_previewSplitter->setChildrenCollapsible(false);
    m_previewSplitter->setStretchFactor(0, 1);

    m_contentSplitter = new QSplitter(Qt::Horizontal, this);
    m_contentSplitter->addWidget(m_tree);
    m_contentSplitter->addWidget(m_previewSplitter);
    m_contentSplitter->setStretchFactor(0, 0);
    m_contentSplitter->setStretchFactor(1, 1);
    m_contentSplitter->setChildrenCollapsible(false);

    m_statusLabel = new QLabel(this);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(toolbar);
    layout->addWidget(m_filterEdit);
    layout->addWidget(m_contentSplitter, 1);
    layout->addWidget(m_statusLabel);

    connect(m_backButton, &QToolButton::clicked, this, &PanelWidget::goBack);
    connect(m_forwardButton, &QToolButton::clicked, this, &PanelWidget::goForward);
    connect(m_upButton, &QToolButton::clicked, this, &PanelWidget::goUp);
    connect(refreshButton, &QToolButton::clicked, this, &PanelWidget::refresh);
    connect(m_treeButton, &QToolButton::toggled, this, &PanelWidget::setTreeVisible);
    connect(m_pathEdit, &QLineEdit::returnPressed, this, [this] { navigateTo(m_pathEdit->text()); });
    connect(m_viewModeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        setViewMode(m_viewModeCombo->itemData(index).toInt());
    });
    connect(m_driveCombo, &QComboBox::activated, this, [this](int index) {
        const QString root = m_driveCombo->itemData(index).toString();
        if (!root.isEmpty())
        {
            navigateTo(root);
        }
    });
    connect(m_view, &QAbstractItemView::activated, this, &PanelWidget::activateIndex);
    connect(m_listView, &QAbstractItemView::activated, this, &PanelWidget::activateIndex);
    connect(m_view, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        showContextMenu(m_view, position);
    });
    connect(m_listView, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        showContextMenu(m_listView, position);
    });
    connect(m_tree, &DirectoryTree::pathActivated, this, &PanelWidget::navigateTo);

    if (icons != nullptr)
    {
        // Icon loads finish on the GUI thread; repaint visible rows only.
        connect(icons, &IconService::iconReady, m_view->viewport(), qOverload<>(&QWidget::update));
        connect(icons, &IconService::iconReady, m_listView->viewport(), qOverload<>(&QWidget::update));
    }

    const auto installViewShortcuts = [this](QAbstractItemView* view) {
        auto* upShortcut = new QShortcut(QKeySequence(Qt::Key_Backspace), view);
        upShortcut->setContext(Qt::WidgetShortcut);
        connect(upShortcut, &QShortcut::activated, this, &PanelWidget::goUp);

        auto* switchShortcut = new QShortcut(QKeySequence(Qt::Key_Tab), view);
        switchShortcut->setContext(Qt::WidgetShortcut);
        connect(switchShortcut, &QShortcut::activated, this, &PanelWidget::switchPanelRequested);

        auto* previewShortcut = new QShortcut(QKeySequence(Qt::Key_Space), view);
        previewShortcut->setContext(Qt::WidgetShortcut);
        connect(previewShortcut, &QShortcut::activated, this, &PanelWidget::previewCurrent);
    };
    installViewShortcuts(m_view);
    installViewShortcuts(m_listView);
    installViewShortcuts(m_treeListView);
    connect(m_treeListView, &QAbstractItemView::activated, this, &PanelWidget::activateTreeIndex);
    connect(m_treeListView, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        showContextMenu(m_treeListView, position);
    });
    // Status bar: total size of the selection (folders fill in asynchronously).
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection&, const QItemSelection&) { updateStatusSelection(); });
    connect(m_treeListView->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection&, const QItemSelection&) { updateStatusSelection(); });
    connect(m_directorySizes, &DirectorySizeService::sizeReady, this,
            [this](const QString&, quint64) { updateStatusSelection(); });
    // A folder whose size walk hit a traversal limit never gets a cached
    // size: the model shows the placeholder in the Size cell (see
    // FileTableModel::isDirectorySizeUnavailable), and the status line
    // must stop reporting the selection as still computing.
    connect(m_directorySizes, &DirectorySizeService::sizeUnavailable, this,
            [this](const QString&) { updateStatusSelection(); });
    // Preview pane follows the current row in Preview mode.
    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (const Entry* entry = current.isValid() ? m_model->entryAt(current) : nullptr;
                    entry != nullptr && !entry->isDirectory())
                {
                    emit currentFileChanged(joinPath(m_currentPath, m_model->nameView(current).toString()));
                }
                if (m_currentViewMode == PreviewMode)
                {
                    updatePreviewForIndex(current);
                }
                else if (!Settings::instance()
                              .value(QLatin1String(settingsKey::previewCommand), QString())
                              .toString()
                              .isEmpty())
                {
                    // External previewer (qlite/QuickLook) follows the
                    // current file when its preview window is open; the
                    // Switch message is a no-op when nothing is previewing.
                    if (const Entry* entry = current.isValid() ? m_model->entryAt(current) : nullptr;
                        entry != nullptr && !entry->isDirectory())
                    {
                        ExternalPreviewer::switchViaRunningInstance(
                            joinPath(m_currentPath, m_model->nameView(current).toString()));
                    }
                }
            });

    auto* addressEscape = new QShortcut(QKeySequence(Qt::Key_Escape), m_pathEdit);
    addressEscape->setContext(Qt::WidgetShortcut);
    connect(addressEscape, &QShortcut::activated, this, &PanelWidget::hideAddressEdit);

    connect(m_filterEdit, &QLineEdit::textChanged, this, [this](const QString& text) { m_model->setFilter(text); });
    auto* filterShortcut = new QShortcut(QKeySequence::Find, this);
    filterShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(filterShortcut, &QShortcut::activated, this, &PanelWidget::showQuickFilter);
    auto* escapeShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), m_filterEdit);
    escapeShortcut->setContext(Qt::WidgetShortcut);
    connect(escapeShortcut, &QShortcut::activated, this, &PanelWidget::hideQuickFilter);

    // Ctrl+B (Flat view) is a MainWindow hotkey action ("flatView",
    // rebindable in Settings > Hotkeys), not a panel-local shortcut.
    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex&, const QModelIndex&) {
                if (m_flatActive && !m_flatCursorToTopPending)
                {
                    m_flatAtTop = false;
                }
            });

    auto* treeShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+T")), this);
    treeShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(treeShortcut, &QShortcut::activated, this, [this] { setTreeVisible(!m_tree->isVisible()); });

    auto* bookmarkShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+D")), this);
    bookmarkShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(bookmarkShortcut, &QShortcut::activated, this, &PanelWidget::addBookmark);

    // Alt+D focuses this panel's address bar (Ctrl+L on the active panel is
    // the pre-existing MainWindow-level binding for the same edit).
    auto* addressShortcut = new QShortcut(QKeySequence(QStringLiteral("Alt+D")), this);
    addressShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(addressShortcut, &QShortcut::activated, this, &PanelWidget::focusAddressBar);

    // QFileSystemWatcher is ReadDirectoryChangesW-backed on Windows; reloads
    // are debounced because one change often produces several notifications.
    m_directoryWatcher = new QFileSystemWatcher(this);
    m_reloadTimer = new QTimer(this);
    m_reloadTimer->setSingleShot(true);
    m_reloadTimer->setInterval(300);
    connect(m_reloadTimer, &QTimer::timeout, this, [this] {
        if (!m_currentPath.isEmpty())
        {
            loadDirectory(m_currentPath);
        }
    });
    connect(m_directoryWatcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
        m_reloadTimer->start();
    });

    m_iconSizeUserSet = Settings::instance().value(QStringLiteral("view/iconSizePx")).isValid();
    m_iconPixelSize =
        std::clamp(Settings::instance().value(QStringLiteral("view/iconSizePx"), 48).toInt(), 16, 256);
    m_fontZoom = std::clamp(Settings::instance().value(QStringLiteral("view/fontZoom"), 100).toInt(), 50, 250);
    {
        const QVariant savedMode = Settings::instance().value(QStringLiteral("view/modeV2"));
        setViewMode(savedMode.isValid() ? savedMode.toInt()
                                        : Settings::instance().value(QStringLiteral("view/mode"), 0).toInt());
    }
    applyFontZoom();
    updateNavigationButtons();
}

PanelWidget::~PanelWidget() = default;

QString PanelWidget::currentPath() const
{
    return m_currentPath;
}FileTableModel* PanelWidget::model() const noexcept
{
    return m_model;
}

GitStatusService* PanelWidget::gitStatusService() const noexcept
{
    return m_gitStatuses;
}

QStringList PanelWidget::selectedPaths() const
{
    QStringList paths;
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        for (const QModelIndex& index : m_treeListView->selectionModel()->selectedIndexes())
        {
            const QString path = m_treeListModel->pathForIndex(index);
            if (!path.isEmpty())
            {
                paths.append(QDir::cleanPath(path));
            }
        }
        return paths;
    }
    if (m_view->selectionModel() == nullptr)
    {
        return paths;
    }
    const QModelIndexList rows = m_view->selectionModel()->selectedRows();
    paths.reserve(rows.size());
    for (const QModelIndex& index : rows)
    {
        const QStringView name = m_model->nameView(index); // empty for group header rows
        if (name.isEmpty())
        {
            continue;
        }
        const QString joined = joinPath(m_currentPath, name.toString());
        // Virtual-folder entries are named by their full local path.
        paths.append(isVirtualFolderPath()
                         ? name.toString()
                         : (win::isVfsPath(m_currentPath) || isArchivePath() ? joined : QDir::cleanPath(joined)));
    }
    return paths;
}

QString PanelWidget::currentItemPath() const
{
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        const QModelIndex index = m_treeListView->currentIndex();
        return index.isValid() ? QDir::cleanPath(m_treeListModel->pathForIndex(index)) : QString();
    }
    if (m_view == nullptr || m_model == nullptr)
    {
        return {};
    }
    const QModelIndex index = m_view->currentIndex();
    if (!index.isValid())
    {
        return {};
    }
    if (m_model->isUpRow(index.row()))
    {
        return m_flatActive ? m_flatRoot : parentOfCurrentPath();
    }
    const QStringView name = m_model->nameView(index);
    if (name.isEmpty())
    {
        return {};
    }
    const QString joined = joinPath(m_currentPath, name.toString());
    return isVirtualFolderPath() ? name.toString()
                                  : (win::isVfsPath(m_currentPath) || isArchivePath() ? joined
                                                                                       : QDir::cleanPath(joined));
}

void PanelWidget::focusView()
{
    m_view->setFocus(Qt::OtherFocusReason);
}

void PanelWidget::fitNameColumn()
{
    if (m_view == nullptr)
    {
        return;
    }
    auto* header = m_view->horizontalHeader();
    const int viewportWidth = m_view->viewport()->width();
    if (header == nullptr || viewportWidth <= 0)
    {
        return;
    }
    const ScopedFitGuard guard(m_applyingColumnFit);
    const int nameColumn = FileTableModel::NameColumn;

    // Double Commander's AutoFillColumns algorithm: Name is the single
    // variable-size (SizePriority) column and always receives the space the
    // fixed columns leave (client width minus their sum), floored only at
    // the small shared minimumColumnWidth - there is no special Name limit,
    // so it can be made arbitrarily narrow. Other columns keep exactly the
    // widths the user chose; if they alone overflow, the horizontal
    // scrollbar handles it instead of silently scaling user widths.
    std::array<int, FileTableModel::ColumnCount> display{};
    int total = 0;
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (!header->isSectionHidden(logical))
        {
            display[static_cast<std::size_t>(logical)] = header->sectionSize(logical);
            total += display[static_cast<std::size_t>(logical)];
        }
    }
    if (!header->isSectionHidden(nameColumn))
    {
        int& nameWidth = display[static_cast<std::size_t>(nameColumn)];
        if (total < viewportWidth)
        {
            nameWidth += viewportWidth - total;
        }
        else if (total > viewportWidth)
        {
            nameWidth = std::max(minimumColumnWidth, nameWidth - (total - viewportWidth));
        }
        header->resizeSection(nameColumn, nameWidth);
    }
}
void PanelWidget::autoFitColumnsOnFirstLoad(bool force)
{
    if ((!force && m_autoFitApplied) || (force && m_userResizedColumns) || !m_firstSnapshotLoaded
        || m_model == nullptr || m_view == nullptr)
    {
        return;
    }
    auto* header = m_view->horizontalHeader();
    const int viewportWidth = m_view->viewport()->width();
    if (header == nullptr || viewportWidth < 200)
    {
        return; // not laid out yet (hidden tab / pre-show); retried later
    }
    if (force && viewportWidth == m_autoFitViewportWidth)
    {
        return; // already fitted at exactly this width
    }

    // Smart startup sizing: instead of resurrecting pixel widths saved by a
    // previous session (possibly at a completely different window size),
    // derive every column's width from what will actually be displayed in
    // the first directory - header text and a strided sample of up to 100
    // rows - then let the AutoFill logic hand the leftover to Name. If the
    // content does not fit the pane, Name (middle-elided) absorbs the excess
    // first; only when the fixed columns alone overflow does everything
    // shrink proportionally above their floors. Applied on the first load (with one scheduled
    // re-pass shortly after, while startup layout settles); afterwards the
    // user's own drags are never second-guessed.
    const QFontMetrics dataMetrics(m_view->font());
    const QFontMetrics headerMetrics(header->font());
    constexpr int cellPadding = 20; // delegate/header inset the text by 8px per side, plus safety
    constexpr int nameIconAllowance = 20;
    constexpr int sortArrowAllowance = 24;
    constexpr int maxDesiredWidth = 500;
    constexpr int maxSampledRows = 100;

    std::array<int, FileTableModel::ColumnCount> desired{};
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        const auto slot = static_cast<std::size_t>(logical);
        if (header->isSectionHidden(logical))
        {
            desired[slot] = header->sectionSize(logical);
            continue;
        }
        int width = headerMetrics.horizontalAdvance(
                        m_model->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString())
                    + cellPadding;
        if (logical == header->sortIndicatorSection())
        {
            width += sortArrowAllowance; // the sort arrow occupies the right inset
        }
        const int rowCount = m_model->rowCount();
        const int stride = std::max(1, rowCount / maxSampledRows);
        for (int row = 0; row < rowCount; row += stride)
        {
            int textWidth =
                dataMetrics.horizontalAdvance(
                    m_model->data(m_model->index(row, logical), Qt::DisplayRole).toString())
                + cellPadding;
            if (logical == FileTableModel::NameColumn)
            {
                textWidth += nameIconAllowance;
            }
            width = std::max(width, textWidth);
        }
        desired[slot] = std::clamp(width, minimumColumnWidth, maxDesiredWidth);
    }

    int totalDesired = 0;
    int othersDesired = 0;
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (!header->isSectionHidden(logical))
        {
            totalDesired += desired[static_cast<std::size_t>(logical)];
            if (logical != FileTableModel::NameColumn)
            {
                othersDesired += desired[static_cast<std::size_t>(logical)];
            }
        }
    }
    // Name is the flexible AutoFill column: a single very long file name
    // must not force the fixed columns below their content width. Only when
    // the other columns alone (plus Name's floor) overflow do we shrink
    // everything proportionally.
    const bool nameAbsorbsOverflow = totalDesired > viewportWidth
                                     && othersDesired + minimumColumnWidth <= viewportWidth;
    if (totalDesired > viewportWidth && !nameAbsorbsOverflow)
    {
        const int excess = totalDesired - viewportWidth;
        double shrinkableTotal = 0.0;
        for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
        {
            if (!header->isSectionHidden(logical))
            {
                shrinkableTotal +=
                    std::max(0, desired[static_cast<std::size_t>(logical)] - minimumColumnWidth);
            }
        }
        if (shrinkableTotal > 0.0)
        {
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                const auto slot = static_cast<std::size_t>(logical);
                if (header->isSectionHidden(logical))
                {
                    continue;
                }
                const double share =
                    static_cast<double>(std::max(0, desired[slot] - minimumColumnWidth)) / shrinkableTotal;
                const int shrunk = static_cast<int>(std::round(desired[slot] - excess * share));
                desired[slot] = std::clamp(shrunk, minimumColumnWidth, desired[slot]);
            }
        }
    }

    const ScopedFitGuard guard(m_applyingColumnFit);
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (logical != FileTableModel::NameColumn && !header->isSectionHidden(logical))
        {
            header->resizeSection(logical, desired[static_cast<std::size_t>(logical)]);
        }
    }
    m_autoFitApplied = true;
    m_autoFitViewportWidth = viewportWidth;
    fitNameColumn(); // Name receives whatever the fitted columns leave
}

void PanelWidget::scheduleAutoFitColumns(bool allowForcePass)
{
    // First pass on the next tick, when startup layout has settled; a second
    // forced pass shortly after catches panels whose splitter/dock geometry
    // was still changing during the first pass - unless the user has
    // already dragged a column border by hand. The forced pass is only
    // scheduled for the first load, so later navigation never refits.
    QTimer::singleShot(0, this, [this] { autoFitColumnsOnFirstLoad(); });
    if (allowForcePass)
    {
        QTimer::singleShot(300, this, [this] { autoFitColumnsOnFirstLoad(true); });
    }
}

void PanelWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (!m_nameDragActive)
    {
        // Until the user drags a column border by hand, keep the smart fit
        // in sync with the pane width (startup layout settles through a
        // burst of resizes; fitted widths are width-stable thereafter).
        if (m_firstSnapshotLoaded && !m_userResizedColumns)
        {
            autoFitColumnsOnFirstLoad(true);
        }
        fitNameColumn();
    }
}

void PanelWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_firstSnapshotLoaded)
    {
        // Panels in hidden tabs load invisibly; fit once they become visible
        // at their real width, after layout settles.
        scheduleAutoFitColumns(!m_autoFitApplied);
    }
}

bool PanelWidget::eventFilter(QObject* watched, QEvent* event)
{
    // Mouse side buttons (XButton1/XButton2): back/forward navigation,
    // like the toolbar buttons and Alt+Left/Right.
    if (event->type() == QEvent::MouseButtonPress)
    {
        const auto* mouseEvent = static_cast<const QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::XButton1)
        {
            goBack();
            event->accept();
            return true;
        }
        if (mouseEvent->button() == Qt::XButton2)
        {
            goForward();
            event->accept();
            return true;
        }
    }

    if (m_view != nullptr && watched == m_view->horizontalHeader())
    {
        // A new press/release ends any inverted Name drag; the next emit
        // captures fresh drag-start snapshots.
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)
        {
            m_nameDragActive = false;
        }
    }
    else if (m_view != nullptr && watched == m_view->horizontalHeader()->viewport())
    {
        // Header mouse events are delivered to its viewport child.
        if (event->type() == QEvent::MouseButtonPress)
        {
            // Ctrl+click on a header section toggles/adds a secondary sort
            // key (Total Commander style multi-sort). Border grabs still
            // resize columns, so only handle presses away from handles.
            auto* header = m_view->horizontalHeader();
            auto* mouse = static_cast<QMouseEvent*>(event);
            const int x = mouse->position().toPoint().x();
            const int grip = header->style()->pixelMetric(QStyle::PM_HeaderGripMargin, nullptr, header);
            const int clickedLogical = header->logicalIndexAt(x);
            const bool nearBorder =
                clickedLogical >= 0
                && (x < header->sectionViewportPosition(clickedLogical) + grip
                    || x > header->sectionViewportPosition(clickedLogical)
                               + header->sectionSize(clickedLogical) - grip);
            if ((mouse->modifiers() & Qt::ControlModifier) != 0 && mouse->button() == Qt::LeftButton
                && !nearBorder)
            {
                const int logical = clickedLogical;
                if (logical >= 0 && logical < FileTableModel::ColumnCount)
                {
                    QList<FileTableModel::SortKey> keys = m_model->sortKeys();
                    bool found = false;
                    for (auto& key : keys)
                    {
                        if (key.column == logical)
                        {
                            key.order = key.order == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder;
                            found = true;
                            break;
                        }
                    }
                    if (!found)
                    {
                        keys.append({logical, Qt::AscendingOrder});
                    }
                    m_model->setSortKeys(keys);
                    if (!keys.isEmpty())
                    {
                        header->setSortIndicator(keys.first().column, keys.first().order);
                        Settings::instance().setValue(QStringLiteral("view/sortColumnV4"), keys.first().column);
                        Settings::instance().setValue(QStringLiteral("view/sortOrder"),
                                                      static_cast<int>(keys.first().order));
                    }
                    Settings::instance().setValue(QStringLiteral("view/sortKeysV1"), encodeSortKeys(keys));
                    m_nameDragActive = false;
                    return true;
                }
            }
        }
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)
        {
            m_nameDragActive = false;
        }
    }
    else if (m_view != nullptr && watched == m_view->viewport() && event->type() == QEvent::Resize)
    {
        // The viewport resizes when scrollbars appear/disappear even though
        // the panel itself does not; refitting keeps columns flush right.
        // Never refit mid-drag: it would fight the drag-start snapshot math.
        if (!m_nameDragActive)
        {
            fitNameColumn();
        }
    }
    else if (event->type() == QEvent::Wheel && (m_listView != nullptr || m_treeListView != nullptr))
    {
        // Fast wheel scrolling for the icon/list/tree views (Ctrl+wheel is
        // zoom and is handled by MainWindow's application-level filter).
        auto* wheel = static_cast<QWheelEvent*>(event);
        if ((wheel->modifiers() & Qt::ControlModifier) == 0)
        {
            if (watched == m_listView->viewport() && handleWheelScroll(wheel, m_listView))
            {
                return true;
            }
            if (watched == m_treeListView->viewport() && handleWheelScroll(wheel, m_treeListView))
            {
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PanelWidget::applyColumnProfile(const QString& profileName, bool applyWidths)
{
    const QList<ColumnProfile> profiles = loadColumnProfiles();
    const ColumnProfile* found = nullptr;
    for (const ColumnProfile& profile : profiles)
    {
        if (profile.name.compare(profileName, Qt::CaseInsensitive) == 0)
        {
            found = &profile;
            break;
        }
    }
    if (found == nullptr)
    {
        return;
    }
    auto* header = m_view->horizontalHeader();
    const ScopedFitGuard guard(m_applyingColumnFit);
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        const bool hide = logical != FileTableModel::NameColumn && found->hidden.contains(logical);
        header->setSectionHidden(logical, hide);
        if (applyWidths && found->widths.size() == FileTableModel::ColumnCount)
        {
            header->resizeSection(logical,
                                  std::clamp(found->widths.at(logical), minimumColumnWidth, 4000));
        }
    }
    m_activeColumnProfile = found->name;
    Settings::instance().setValue(QStringLiteral("view/activeColumnProfile"), found->name);
    fitNameColumn();
}

void PanelWidget::showColumnVisibilityMenu(const QPoint& headerPosition)
{
    auto* header = m_view->horizontalHeader();
    QMenu menu(this);

    // Column profiles submenu (built-in + user), plus save/delete for user ones.
    auto* profilesMenu = menu.addMenu(tr("Column profiles"));
    const QList<ColumnProfile> profiles = loadColumnProfiles();
    for (const ColumnProfile& profile : profiles)
    {
        auto* action = profilesMenu->addAction(profile.name);
        action->setCheckable(true);
        action->setChecked(profile.name.compare(m_activeColumnProfile, Qt::CaseInsensitive) == 0);
        connect(action, &QAction::triggered, this, [this, name = profile.name] {
            applyColumnProfile(name, true);
        });
    }
    profilesMenu->addSeparator();
    connect(profilesMenu->addAction(tr("Save current as profile...")), &QAction::triggered, this, [this, header] {
        bool ok = false;
        const QString name =
            QInputDialog::getText(this, tr("Save column profile"), tr("Profile name:"), QLineEdit::Normal,
                                  m_activeColumnProfile, &ok).trimmed();
        if (!ok || name.isEmpty())
        {
            return;
        }
        ColumnProfile profile;
        profile.name = name;
        for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
        {
            if (logical != FileTableModel::NameColumn && header->isSectionHidden(logical))
            {
                profile.hidden.append(logical);
            }
            profile.widths.append(header->sectionSize(logical));
        }
        QList<ColumnProfile> all = loadColumnProfiles();
        bool replaced = false;
        for (ColumnProfile& existing : all)
        {
            if (!existing.builtin && existing.name.compare(name, Qt::CaseInsensitive) == 0)
            {
                existing = profile;
                replaced = true;
                break;
            }
        }
        if (!replaced)
        {
            all.append(profile);
        }
        saveUserColumnProfiles(all);
        m_activeColumnProfile = name;
        Settings::instance().setValue(QStringLiteral("view/activeColumnProfile"), name);
    });
    auto* deleteMenu = profilesMenu->addMenu(tr("Delete profile"));
    for (const ColumnProfile& profile : profiles)
    {
        if (profile.builtin)
        {
            continue;
        }
        connect(deleteMenu->addAction(profile.name), &QAction::triggered, this,
                [this, name = profile.name] {
                    QList<ColumnProfile> all = loadColumnProfiles();
                    all.removeIf([&name](const ColumnProfile& entry) {
                        return !entry.builtin && entry.name.compare(name, Qt::CaseInsensitive) == 0;
                    });
                    saveUserColumnProfiles(all);
                    if (m_activeColumnProfile.compare(name, Qt::CaseInsensitive) == 0)
                    {
                        applyColumnProfile(QStringLiteral("Default"));
                    }
                });
    }
    if (deleteMenu->actions().isEmpty())
    {
        deleteMenu->setEnabled(false);
    }

    // Grouping submenu.
    auto* groupMenu = menu.addMenu(tr("Group by"));
    const QList<std::pair<FileTableModel::GroupMode, QString>> groupModes = {
        {FileTableModel::GroupMode::None, tr("No grouping")},
        {FileTableModel::GroupMode::Extension, tr("Extension")},
        {FileTableModel::GroupMode::Type, tr("Type")},
        {FileTableModel::GroupMode::Size, tr("Size")},
        {FileTableModel::GroupMode::ModifiedDay, tr("Modified day")},
        {FileTableModel::GroupMode::ModifiedMonth, tr("Modified month")},
        {FileTableModel::GroupMode::Attributes, tr("Attributes")},
    };
    for (const auto& [mode, caption] : groupModes)
    {
        auto* action = groupMenu->addAction(caption);
        action->setCheckable(true);
        action->setChecked(m_model->groupingMode() == mode);
        connect(action, &QAction::triggered, this, [this, mode] {
            m_model->setGroupingMode(mode);
            Settings::instance().setValue(QStringLiteral("view/groupByV1"), static_cast<int>(mode));
        });
    }
    menu.addSeparator();

    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (logical == FileTableModel::NameColumn)
        {
            continue; // Name is always visible
        }
        auto* action = menu.addAction(
            model()->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString());
        action->setCheckable(true);
        action->setChecked(!header->isSectionHidden(logical));
        action->setData(logical);
        connect(action, &QAction::triggered, this, [this, header, logical](bool checked) {
            header->setSectionHidden(logical, !checked);
            fitNameColumn();
        });
    }
    menu.exec(header->mapToGlobal(headerPosition));
}

void PanelWidget::saveViewState() const
{
    Settings& settings = Settings::instance();
    settings.setValue(QStringLiteral("view/columnsV5"), m_view->horizontalHeader()->saveState());
    // Explicit per-column widths (logical order). The header state above also
    // carries sizes, but its legacy values may be squeezed by a narrow pane;
    // the loader clamps these and prefers this key when present.
    QStringList widths;
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        widths.append(QString::number(m_view->horizontalHeader()->sectionSize(logical)));
    }
    settings.setValue(QStringLiteral("view/columnWidths"), widths.join(u','));
    const QList<FileTableModel::SortKey> keys = m_model->sortKeys();
    const FileTableModel::SortKey primary =
        keys.isEmpty() ? FileTableModel::SortKey{FileTableModel::NameColumn, Qt::AscendingOrder} : keys.first();
    settings.setValue(QStringLiteral("view/sortColumnV4"), primary.column);
    settings.setValue(QStringLiteral("view/sortOrder"), static_cast<int>(primary.order));
    settings.setValue(QStringLiteral("view/sortKeysV1"), encodeSortKeys(keys));
    settings.setValue(QStringLiteral("view/groupByV1"), static_cast<int>(m_model->groupingMode()));
}

void PanelWidget::exportListing()
{
    if (m_model->rowCount() == 0)
    {
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Listing"),
        QDir(m_currentPath).filePath(QStringLiteral("listing.csv")),
        tr("CSV (*.csv);;Text (*.txt);;JSON (*.json)"));
    if (path.isEmpty())
    {
        return;
    }

    QByteArray payload;
    if (path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive))
    {
        QJsonArray array;
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, 0);
            const Entry* entry = m_model->entryAt(index);
            if (entry == nullptr)
            {
                continue;
            }
            QJsonObject object;
            object.insert(QStringLiteral("name"), m_model->nameView(index).toString());
            object.insert(QStringLiteral("size"), static_cast<qint64>(entry->size));
            object.insert(QStringLiteral("directory"), entry->isDirectory());
            object.insert(QStringLiteral("modified"), fileTimeToDateTime(entry->times.modified).toString(Qt::ISODate));
            array.append(object);
        }
        payload = QJsonDocument(array).toJson(QJsonDocument::Indented);
    }
    else
    {
        const bool csv = path.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive);
        QString text;
        if (csv)
        {
            text += QStringLiteral("\"Name\",\"Size\",\"Type\",\"Modified\"\r\n");
        }
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, 0);
            const Entry* entry = m_model->entryAt(index);
            if (entry == nullptr)
            {
                continue;
            }
            const QString name = m_model->nameView(index).toString();
            const QString type = entry->isDirectory() ? QStringLiteral("Folder") : QStringLiteral("File");
            const QString modified = fileTimeToDateTime(entry->times.modified).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            if (csv)
            {
                const auto quote = [](QString value) {
                    value.replace(u'"', QStringLiteral("\"\""));
                    return u'"' + value + u'"';
                };
                text += quote(name) + u',' + quote(QString::number(entry->size)) + u',' + quote(type) + u',' +
                        quote(modified) + QStringLiteral("\r\n");
            }
            else
            {
                text += QStringLiteral("%1\t%2\t%3\t%4\r\n").arg(name, QString::number(entry->size), type, modified);
            }
        }
        payload = text.toUtf8();
    }

    (void)QtConcurrent::run([path, payload] {
        QFile file(path);
        if (file.open(QIODevice::WriteOnly))
        {
            file.write(payload);
        }
    });
}

void PanelWidget::navigateTo(const QString& path)
{
    navigate(path, true);
}

void PanelWidget::navigate(const QString& rawPath, bool recordHistory)
{
    navigateImpl(rawPath, recordHistory, -1);
}

void PanelWidget::navigateToHistoryPosition(qsizetype pos)
{
    if (pos < 0 || pos >= m_history.size() || pos == m_historyPos)
    {
        return;
    }
    // The history cursor is only moved inside navigateImpl(), after the
    // rollback snapshot is taken; moving it here first (as before) made a
    // failed Back/Forward "restore" the already-moved position.
    navigateImpl(m_history.at(pos), false, pos);
}

void PanelWidget::navigateImpl(const QString& rawPath, bool recordHistory, qsizetype historyPos)
{
    const QString path = normalizeInput(rawPath);
    if (path.isEmpty())
    {
        return;
    }
    if (property("fcTabLocked").toBool())
    {
        m_statusLabel->setText(tr("Tab is locked"));
        // Same-path requests are not a navigation away (PanelTabs treats
        // them the same way): stay silent instead of prompting to unlock.
        if (QDir::cleanPath(path).compare(QDir::cleanPath(m_currentPath), Qt::CaseInsensitive) != 0)
        {
            emit lockedNavigationRefused(path);
        }
        return; // locked tab: navigation is blocked until unlocked
    }
    // Snapshot history and the UI state navigate() is about to change, so a
    // failed load can roll the whole navigation back instead of leaving the
    // panel aimed at a folder that never opened.
    m_navPreviousHistory = m_history;
    m_navPreviousHistoryPos = m_historyPos;
    m_navPreviousFilter = m_filterEdit->text();
    m_navPreviousFilterVisible = m_filterEdit->isVisible();
    m_navPreviousFlatActive = m_flatActive;
    m_navPreviousFlatRoot = m_flatRoot;
    m_navPreviousViewMode = m_currentViewMode;
    m_navInFlight = true;
    if (m_flatActive)
    {
        if (m_flatRoot.isEmpty())
        {
            m_flatRoot = path; // first navigation after Flat was chosen at startup
        }
        else if (path.compare(m_flatRoot, Qt::CaseInsensitive) != 0)
        {
            // Leaving the flat root returns to a normal listing.
            exitFlatListing();
            if (m_currentViewMode == FlatMode || m_currentViewMode == BranchMode)
            {
                m_currentViewMode = DetailsMode;
                const QSignalBlocker blocker(m_viewModeCombo);
                const int comboIndex = m_viewModeCombo->findData(DetailsMode);
                if (comboIndex >= 0)
                {
                    m_viewModeCombo->setCurrentIndex(comboIndex);
                }
                Settings::instance().setValue(QStringLiteral("view/modeV2"), DetailsMode);
            }
        }
    }
    m_currentPath = path;
    emit navigationStarted(path);
    m_pathEdit->setText((win::isVfsPath(path) || fc::isVirtualFolderPath(path) || path.startsWith(archiveScheme)
                             ? path
                             : QDir::toNativeSeparators(path))
                        + (m_flatActive ? tr("  [Flat: %1]").arg(QDir::toNativeSeparators(m_flatRoot)) : QString{}));
    m_pathEdit->hide();
    m_breadcrumbBar->show();
    updateBreadcrumbs();
    updateDriveSelection();
    m_filterEdit->clear(); // resets the model filter through textChanged
    m_filterEdit->hide();
    if (historyPos >= 0)
    {
        m_historyPos = historyPos;
    }
    else if (recordHistory)
    {
        recordHistoryEntry(path);
    }
    updateNavigationButtons();
    loadDirectory(path);
}

void PanelWidget::rollbackFailedNavigation()
{
    if (!m_navInFlight)
    {
        return;
    }
    m_navInFlight = false;
    m_pendingSelectPath.clear();
    m_history = m_navPreviousHistory;
    m_historyPos = m_navPreviousHistoryPos;
    // Undo a Flat exit that navigate() already applied optimistically.
    if (m_flatActive != m_navPreviousFlatActive || m_flatRoot != m_navPreviousFlatRoot
        || m_currentViewMode != m_navPreviousViewMode)
    {
        m_flatActive = m_navPreviousFlatActive;
        m_flatRoot = m_navPreviousFlatRoot;
        m_currentViewMode = m_navPreviousViewMode;
        const QSignalBlocker blocker(m_viewModeCombo);
        const int comboIndex = m_viewModeCombo->findData(m_navPreviousViewMode);
        if (comboIndex >= 0)
        {
            m_viewModeCombo->setCurrentIndex(comboIndex);
        }
        Settings::instance().setValue(QStringLiteral("view/modeV2"), m_navPreviousViewMode);
    }
    if (m_currentPath != m_loadedPath)
    {
        // m_loadedPath is also empty when no directory ever loaded: the
        // panel then correctly stays empty instead of claiming the failed
        // target as current. (The error text stays in the status label;
        // callers set it before rolling back.)
        m_currentPath = m_loadedPath;
        m_pathEdit->setText((win::isVfsPath(m_currentPath) || fc::isVirtualFolderPath(m_currentPath)
                             || m_currentPath.startsWith(archiveScheme)
                                 ? m_currentPath
                                 : QDir::toNativeSeparators(m_currentPath))
                            + (m_flatActive ? tr("  [Flat: %1]").arg(QDir::toNativeSeparators(m_flatRoot)) : QString{}));
        updateBreadcrumbs();
        updateDriveSelection();
    }
    // Restore the quick filter navigate() cleared (setText re-applies it to
    // the still-displayed snapshot through textChanged).
    if (m_filterEdit->text() != m_navPreviousFilter)
    {
        m_filterEdit->setText(m_navPreviousFilter);
    }
    if (m_navPreviousFilterVisible)
    {
        m_filterEdit->show();
    }
    updateNavigationButtons();
}

void PanelWidget::goBack()
{
    if (m_historyPos <= 0)
    {
        return;
    }
    navigateToHistoryPosition(m_historyPos - 1);
}

void PanelWidget::goForward()
{
    if (m_historyPos < 0 || m_historyPos + 1 >= m_history.size())
    {
        return;
    }
    navigateToHistoryPosition(m_historyPos + 1);
}

void PanelWidget::goUp()
{
    if (m_currentPath.isEmpty())
    {
        return;
    }
    const QString parent = parentOfCurrentPath();
    if (parent.isEmpty() || parent == m_currentPath)
    {
        return;
    }
    navigateTo(parent);
}

QString PanelWidget::parentOfCurrentPath() const
{
    if (isVirtualFolderPath())
    {
        return {}; // virtual folders have no parent page
    }
    const ArchiveLocation location = parseArchivePath(m_currentPath);
    if (location.isArchive)
    {
        if (location.inner.isEmpty())
        {
            return parentDirectory(location.archiveFile);
        }
        const qsizetype slash = location.inner.lastIndexOf(u'/');
        return makeArchivePath(location.archiveFile, slash < 0 ? QString() : location.inner.left(slash));
    }
    if (win::isVfsPath(m_currentPath))
    {
        const auto [authority, remainder] = win::splitVfsPath(m_currentPath);
        QStringList parts = remainder.split(u'/', Qt::SkipEmptyParts);
        if (parts.isEmpty())
        {
            return {}; // provider root has no parent page
        }
        parts.removeLast();
        return authority + (parts.isEmpty() ? QStringLiteral("/") : u'/' + parts.join(u'/'));
    }
    return parentDirectory(m_currentPath);
}

bool PanelWidget::isArchivePath() const
{
    return parseArchivePath(m_currentPath).isArchive;
}

bool PanelWidget::isVfsPath() const
{
    return win::isVfsPath(m_currentPath);
}

bool PanelWidget::isVirtualFolderPath() const
{
    return fc::isVirtualFolderPath(m_currentPath);
}

std::shared_ptr<win::VfsProvider> PanelWidget::currentVfsProvider() const
{
    return isVfsPath() ? m_vfsProvider : nullptr;
}

std::shared_ptr<ArchiveProvider> PanelWidget::currentArchiveProvider() const
{
    return isArchivePath() ? m_archiveProvider : nullptr;
}

void PanelWidget::invalidateArchiveCache()
{
    m_archiveProvider.reset();
    m_archiveFile.clear();
}

void PanelWidget::refresh()
{
    if (!m_currentPath.isEmpty())
    {
        if (m_gitStatuses != nullptr)
        {
            m_gitStatuses->invalidate(m_currentPath);
        }
        loadDirectory(m_currentPath);
    }
}

void PanelWidget::focusAddressBar()
{
    showAddressEdit();
}

void PanelWidget::showAddressEdit()
{
    m_breadcrumbBar->hide();
    m_pathEdit->show();
    m_pathEdit->setFocus(Qt::ShortcutFocusReason);
    m_pathEdit->selectAll();
}

void PanelWidget::hideAddressEdit()
{
    m_pathEdit->hide();
    m_breadcrumbBar->show();
    m_view->setFocus(Qt::ShortcutFocusReason);
}

void PanelWidget::updateBreadcrumbs()
{
    while (QLayoutItem* item = m_breadcrumbLayout->takeAt(0))
    {
        // deleteLater: a breadcrumb button may be the sender of the click that
        // triggered this rebuild.
        if (QWidget* widget = item->widget())
        {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    if (m_currentPath.isEmpty())
    {
        return;
    }

    const auto addComponent = [this](const QString& path, const QString& label, bool last) {
        auto* button = new QToolButton(m_breadcrumbBar);
        button->setText(label);
        button->setAccessibleName(tr("Go to %1").arg(QDir::toNativeSeparators(path)));
        button->setAutoRaise(true);
        if (last)
        {
            QFont boldFont = button->font();
            boldFont.setBold(true);
            button->setFont(boldFont);
        }
        connect(button, &QToolButton::clicked, this, [this, path] { navigateTo(path); });
        m_breadcrumbLayout->addWidget(button);
        if (!last)
        {
            auto* separator = new QLabel(QStringLiteral("›"), m_breadcrumbBar);
            m_breadcrumbLayout->addWidget(separator);
        }
    };

    const ArchiveLocation archive = parseArchivePath(m_currentPath);
    if (archive.isArchive)
    {
        const QString driveRoot = rootPathOf(archive.archiveFile);
        addComponent(driveRoot, QDir::toNativeSeparators(driveRoot), false);
        addComponent(makeArchivePath(archive.archiveFile, {}),
                     QFileInfo(archive.archiveFile).fileName(),
                     archive.inner.isEmpty());

        QString accumulatedInner;
        const QStringList innerParts = archive.inner.split(u'/', Qt::SkipEmptyParts);
        for (qsizetype index = 0; index < innerParts.size(); ++index)
        {
            accumulatedInner = index == 0 ? innerParts.at(index) : accumulatedInner + u'/' + innerParts.at(index);
            addComponent(makeArchivePath(archive.archiveFile, accumulatedInner),
                         innerParts.at(index),
                         index == innerParts.size() - 1);
        }
        m_breadcrumbLayout->addStretch(1);
        return;
    }

    if (isVirtualFolderPath())
    {
        VirtualFolderKind kind;
        QString name;
        [[maybe_unused]] const bool parsed = parseVirtualFolderPath(m_currentPath, kind, name);
        const QString label = kind == VirtualFolderKind::SmartFolder
                                  ? tr("Smart Folder: %1").arg(name)
                                  : tr("Collection: %1").arg(name);
        addComponent(m_currentPath, label, true);
        m_breadcrumbLayout->addStretch(1);
        return;
    }

    if (win::isVfsPath(m_currentPath))
    {
        const auto [authority, remainder] = win::splitVfsPath(m_currentPath);
        const QStringList parts = remainder.split(u'/', Qt::SkipEmptyParts);
        addComponent(authority + u'/', authority, parts.isEmpty());
        QString accumulated = authority;
        for (qsizetype index = 0; index < parts.size(); ++index)
        {
            accumulated += u'/' + parts.at(index);
            addComponent(accumulated, parts.at(index), index == parts.size() - 1);
        }
        m_breadcrumbLayout->addStretch(1);
        return;
    }

    const QString root = rootPathOf(m_currentPath);
    QString accumulated = root;

    QString rootLabel = QDir::toNativeSeparators(root);
    while (rootLabel.size() > 2 && rootLabel.endsWith(u'\\'))
    {
        rootLabel.chop(1);
    }
    addComponent(root, rootLabel, m_currentPath == root);

    if (m_currentPath != root)
    {
        const QStringList parts = m_currentPath.mid(root.size()).split(u'/', Qt::SkipEmptyParts);
        for (qsizetype index = 0; index < parts.size(); ++index)
        {
            accumulated = joinPath(accumulated, parts.at(index));
            addComponent(accumulated, parts.at(index), index == parts.size() - 1);
        }
    }
    m_breadcrumbLayout->addStretch(1);
}

void PanelWidget::selectByMask(const QString& mask)
{
    if (m_view->selectionModel() == nullptr)
    {
        return;
    }
    const QRegularExpression expression(
        QStringLiteral("\\A(?:%1)\\z").arg(QRegularExpression::wildcardToRegularExpression(mask)),
        QRegularExpression::CaseInsensitiveOption);
    QItemSelection selection;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QString name = m_model->nameView(m_model->index(row, FileTableModel::NameColumn)).toString();
        if (expression.match(name).hasMatch())
        {
            selection.select(m_model->index(row, 0),
                             m_model->index(row, FileTableModel::ColumnCount - 1));
        }
    }
    m_view->selectionModel()->select(selection, QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void PanelWidget::selectByRegex(const QString& pattern)
{
    if (m_view->selectionModel() == nullptr || pattern.isEmpty())
    {
        return;
    }
    const QRegularExpression expression(pattern, QRegularExpression::CaseInsensitiveOption);
    if (!expression.isValid())
    {
        return;
    }
    QItemSelection selection;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        if (m_model->isGroupRow(row))
        {
            continue;
        }
        const QString name = m_model->nameView(m_model->index(row, FileTableModel::NameColumn)).toString();
        if (expression.match(name).hasMatch())
        {
            selection.select(m_model->index(row, 0),
                             m_model->index(row, FileTableModel::ColumnCount - 1));
        }
    }
    m_view->selectionModel()->select(selection, QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void PanelWidget::invertSelection()
{
    if (m_view->selectionModel() == nullptr)
    {
        return;
    }
    QSet<int> selectedRows;
    for (const QModelIndex& index : m_view->selectionModel()->selectedRows())
    {
        selectedRows.insert(index.row());
    }
    QItemSelection selection;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        if (!selectedRows.contains(row))
        {
            selection.select(m_model->index(row, 0),
                             m_model->index(row, FileTableModel::ColumnCount - 1));
        }
    }
    m_view->selectionModel()->clearSelection();
    m_view->selectionModel()->select(selection, QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void PanelWidget::selectAll()
{
    m_view->selectAll();
}

void PanelWidget::showQuickFilter()
{
    m_filterEdit->show();
    m_filterEdit->setFocus(Qt::ShortcutFocusReason);
    m_filterEdit->selectAll();
}

void PanelWidget::hideQuickFilter()
{
    m_filterEdit->clear();
    m_filterEdit->hide();
    m_view->setFocus(Qt::ShortcutFocusReason);
}

void PanelWidget::setTreeVisible(bool visible)
{
    m_treeButton->setChecked(visible);
    m_tree->setVisible(visible);
    if (visible)
    {
        m_contentSplitter->setSizes({250, std::max(1, m_contentSplitter->width() - 250)});
        m_tree->setCurrentPath(m_currentPath);
    }
}

void PanelWidget::showContextMenu(QAbstractItemView* view, const QPoint& viewportPosition)
{
    const QModelIndex index = view->indexAt(viewportPosition);
    // The tree-in-list model uses parented indexes; the row-selection fixup
    // below is only meaningful for the flat table/list models.
    const bool isTreeModel = qobject_cast<DirectoryTreeListModel*>(view->model()) != nullptr;
    QStringList clickedPaths;
    if (isTreeModel)
    {
        if (index.isValid())
        {
            // Mirror the flat-view fixup below, but only when the
            // clicked node is not already part of the selection --
            // right-clicking one of several selected nodes must not
            // collapse the multi-selection the menu acts on.
            const bool alreadySelected = view->selectionModel() != nullptr
                                         && view->selectionModel()->selectedRows().contains(index);
            if (!alreadySelected)
            {
                view->setCurrentIndex(index);
                if (view->selectionModel() != nullptr)
                {
                    view->selectionModel()->select(index,
                                                    QItemSelectionModel::ClearAndSelect
                                                        | QItemSelectionModel::Rows);
                }
            }
            const QString path = QDir::cleanPath(m_treeListModel->pathForIndex(index));
            if (!path.isEmpty())
            {
                const QStringList selected = selectedPaths();
                clickedPaths = selected.contains(path) ? selected : QStringList{path};
            }
        }
    }
    else if (index.isValid())
    {
        // Group header and ".." rows have no entry: treat them as
        // background WITHOUT touching the current selection.
        const bool specialRow = m_model->isGroupRow(index.row()) || m_model->isUpRow(index.row());
        if (!specialRow && !view->selectionModel()->isRowSelected(index.row(), {}))
        {
            view->setCurrentIndex(index);
            view->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        }
        if (!specialRow && !m_model->nameView(index).isEmpty())
        {
            clickedPaths = selectedPaths();
        }
    }
    emit contextMenuRequested(view->viewport()->mapToGlobal(viewportPosition), clickedPaths, m_currentPath);
}

void PanelWidget::applyListMetrics(int mode)
{
    // Until the user explicitly picks an icon size, thumbnail-style modes
    // use their natural larger defaults instead of the generic 48px.
    int px = m_iconPixelSize;
    if (!m_iconSizeUserSet)
    {
        if (mode == GalleryMode)
        {
            px = 128;
        }
        else if (mode == ThumbnailsMode)
        {
            px = 96;
        }
    }
    m_listView->setProperty("fcViewKind", mode);
    m_listView->setProperty("thumbnailMode", mode == ThumbnailsMode || mode == GalleryMode);
    m_listView->setFlow(mode == CompactMode ? QListView::TopToBottom : QListView::LeftToRight);
    // Uniform item sizes make QListView derive cell rects from the delegate
    // sizeHint instead of the grid size, which truncates Tiles text; the
    // custom-painted modes need true grid cells.
    m_listView->setUniformItemSizes(mode == IconsMode || mode == ThumbnailsMode);
    switch (mode)
    {
    case ListMode:
    {
        const int listIconPx = std::clamp(qRound(16 * m_fontZoom / 100.0), 16, 64);
        m_listView->setViewMode(QListView::ListMode);
        m_listView->setIconSize(QSize(listIconPx, listIconPx));
        m_listView->setGridSize(QSize());
        break;
    }
    case IconsMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(px + 72, px + 38));
        break;
    case ThumbnailsMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(px + 36, px + 48));
        break;
    case TilesMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(std::max(240, px + 130), px + 60));
        break;
    case GalleryMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(px + 28, px + 48));
        break;
    case CompactMode:
    {
        const int compactPx = std::min(px, 32);
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(compactPx, compactPx));
        m_listView->setGridSize(QSize(200, compactPx + 10));
        break;
    }
    default:
        break;
    }
}

void PanelWidget::setIconPixelSize(int pixels)
{
    m_iconPixelSize = std::clamp(pixels, 16, 256);
    m_iconSizeUserSet = true;
    Settings::instance().setValue(QStringLiteral("view/iconSizePx"), m_iconPixelSize);
    if (m_viewStack->currentWidget() == m_listView)
    {
        applyListMetrics(m_currentViewMode);
    }
}

void PanelWidget::resetIconPixelSize()
{
    m_iconPixelSize = 48;
    m_iconSizeUserSet = false;
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_listView)
    {
        applyListMetrics(m_currentViewMode);
    }
}

int PanelWidget::iconPixelSize() const
{
    return m_iconPixelSize;
}

int PanelWidget::currentViewMode() const
{
    return m_currentViewMode;
}

void PanelWidget::applyFontZoom()
{
    // Base font is always the application font (never the already-zoomed
    // widget font), so repeated zoom changes cannot compound.
    QFont scaled = QGuiApplication::font();
    scaled.setPointSizeF(std::max(6.0, scaled.pointSizeF() * m_fontZoom / 100.0));

    const int sidebarIconPx = std::clamp(qRound(16 * m_fontZoom / 100.0), 16, 64);
    if (m_view != nullptr)
    {
        m_view->setFont(scaled);
        if (auto* header = m_view->horizontalHeader())
        {
            header->setFont(scaled);
        }
        m_view->verticalHeader()->setDefaultSectionSize(m_view->fontMetrics().height() + 10);
    }
    if (m_listView != nullptr)
    {
        m_listView->setFont(scaled);
    }
    if (m_treeListView != nullptr)
    {
        m_treeListView->setFont(scaled);
        m_treeListView->setIconSize(QSize(sidebarIconPx, sidebarIconPx));
    }
    if (m_tree != nullptr)
    {
        m_tree->setFont(scaled);
        m_tree->setIconSize(QSize(sidebarIconPx, sidebarIconPx));
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_listView)
    {
        applyListMetrics(m_currentViewMode); // List-mode icon size follows zoom
    }
}

void PanelWidget::setFontZoomPercent(int percent)
{
    const int clamped = std::clamp(percent, 50, 250);
    if (clamped == m_fontZoom)
    {
        return;
    }
    m_fontZoom = clamped;
    // NOTE: deliberately does not write the global view/fontZoom key —
    // per-panel zoom must not contaminate it. MainWindow::setFontZoomAll
    // owns the global key; per-pane callers persist fontZoomPane<N>.
    applyFontZoom();
}

int PanelWidget::fontZoomPercent() const
{
    return m_fontZoom;
}

bool PanelWidget::handleWheelScroll(QWheelEvent* event, QAbstractItemView* view)
{
    // Precise (trackpad) pixel deltas keep Qt's smooth default scrolling.
    if (!event->pixelDelta().isNull() || event->angleDelta().y() == 0)
    {
        return false;
    }
    const double notches = event->angleDelta().y() / 120.0;

    if (view == m_listView && m_currentViewMode == CompactMode)
    {
        // Compact fills columns top-to-bottom, so the wheel moves sideways.
        QScrollBar* bar = m_listView->horizontalScrollBar();
        if (bar == nullptr || bar->maximum() == 0)
        {
            return false;
        }
        const int cellWidth = std::max(1, m_listView->gridSize().width());
        const int stepPx = std::max(2 * cellWidth, m_listView->viewport()->width() / 3);
        bar->setValue(bar->value() - qRound(notches * stepPx));
        return true;
    }

    QScrollBar* bar = view->verticalScrollBar();
    if (bar == nullptr || bar->maximum() == 0)
    {
        return false;
    }
    int cellHeight = 0;
    if (view == m_listView)
    {
        const QSize grid = m_listView->gridSize();
        cellHeight = grid.isValid() && grid.height() > 0 ? grid.height()
                                                          : m_listView->fontMetrics().height() + 8;
    }
    else
    {
        cellHeight = view->fontMetrics().height() + 6;
    }
    // Qt's default wheel step in icon modes moves only a few pixels per
    // notch (scrollbar units are pixels there), which feels extremely slow
    // with large icons. Scroll by whole rows instead: at least three rows
    // or a third of the viewport per notch, like Explorer.
    const int stepPx = std::max(3 * cellHeight, view->viewport()->height() / 3);
    bar->setValue(bar->value() - qRound(notches * stepPx));
    return true;
}

void PanelWidget::setViewMode(int mode)
{
    mode = std::clamp(mode, static_cast<int>(DetailsMode), static_cast<int>(BranchMode));
    if ((mode == ThumbnailsMode || mode == GalleryMode)
        && !Settings::instance().value(QStringLiteral("behavior/thumbnails"), true).toBool())
    {
        mode = DetailsMode;
    }
    if (mode == PreviewMode
        && !Settings::instance().value(QStringLiteral("behavior/previewPane"), true).toBool())
    {
        mode = DetailsMode;
    }
    const int requested = mode;
    m_currentViewMode = requested;

    const bool enteringFlat = requested == FlatMode || requested == BranchMode;
    if (!enteringFlat && m_flatActive)
    {
        // Leaving Flat via a mode switch lands in the cursor file's
        // directory (selecting the file there). Cursor on ".." (or
        // still at the top on entry) keeps the flat root directory.
        QString flatCursorPath;
        if (!m_flatAtTop && m_view != nullptr && m_view->currentIndex().isValid()
            && !m_model->isUpRow(m_view->currentIndex().row()))
        {
            flatCursorPath = currentItemPath();
        }
        m_flatActive = false;
        m_flatAtTop = false;
        m_flatRoot.clear();
        if (!flatCursorPath.isEmpty())
        {
            const QFileInfo info(flatCursorPath);
            if (info.isDir())
            {
                navigateTo(flatCursorPath);
            }
            else
            {
                m_pendingSelectPath = flatCursorPath;
                navigateTo(info.absolutePath());
            }
        }
        else if (!m_currentPath.isEmpty() && !isArchivePath())
        {
            loadDirectory(m_currentPath);
        }
    }
    if (enteringFlat && !isArchivePath())
    {
        QString root = m_currentPath;
        if (requested == BranchMode)
        {
            const QStringList selected = selectedPaths();
            if (selected.size() == 1 && QFileInfo(selected.first()).isDir())
            {
                root = QDir::fromNativeSeparators(selected.first());
            }
        }
        const bool rootChanged = m_flatRoot.compare(root, Qt::CaseInsensitive) != 0;
        m_flatActive = true;
        m_flatRoot = root;
        if (!root.isEmpty() && rootChanged)
        {
            if (root == m_currentPath || m_currentPath.isEmpty())
            {
                loadDirectory(root);
            }
            else
            {
                navigateTo(root);
            }
        }
        else if (!root.isEmpty())
        {
            loadDirectory(root);
        }
    }

    const int renderMode = enteringFlat || requested == PreviewMode ? DetailsMode : requested;
    if (renderMode == DetailsMode)
    {
        m_viewStack->setCurrentWidget(m_view);
        autoFitColumnsOnFirstLoad(); // no-op after the first successful fit
        fitNameColumn(); // viewport may have a stale width while hidden in the stack
    }
    else if (renderMode == TreeListMode)
    {
        syncTreeListRoot();
        m_viewStack->setCurrentWidget(m_treeListView);
    }
    else
    {
        m_viewStack->setCurrentWidget(m_listView);
        applyListMetrics(renderMode);
    }

    const bool showPreview = requested == PreviewMode;
    m_previewPane->setVisible(showPreview);
    if (showPreview)
    {
        updatePreviewForIndex(m_view->currentIndex());
    }

    const int comboIndex = m_viewModeCombo->findData(requested);
    if (comboIndex >= 0 && m_viewModeCombo->currentIndex() != comboIndex)
    {
        const QSignalBlocker blocker(m_viewModeCombo);
        m_viewModeCombo->setCurrentIndex(comboIndex);
    }
    if (m_pathEdit != nullptr && !m_currentPath.isEmpty())
    {
        m_pathEdit->setText((win::isVfsPath(m_currentPath) || fc::isVirtualFolderPath(m_currentPath)
                                 || m_currentPath.startsWith(archiveScheme)
                                 ? m_currentPath
                                 : QDir::toNativeSeparators(m_currentPath))
                            + (m_flatActive ? tr("  [Flat: %1]").arg(QDir::toNativeSeparators(m_flatRoot))
                                            : QString{}));
    }
    updateStatusSelection();

    Settings::instance().setValue(QStringLiteral("view/modeV2"), requested);
    Settings::instance().setValue(QStringLiteral("view/mode"), requested); // legacy key mirror
}

void PanelWidget::toggleFlatView()
{
    if (isArchivePath() || win::isVfsPath(m_currentPath) || isVirtualFolderPath() || m_currentPath.isEmpty())
    {
        return;
    }
    if (m_flatActive)
    {
        exitFlatToCursorItem();
        return;
    }
    m_modeBeforeFlat = m_currentViewMode;
    m_flatCursorToTopPending = true;
    setViewMode(FlatMode);
}

void PanelWidget::exitFlatToCursorItem()
{
    // setViewMode()'s exiting-Flat branch performs the cursor-item
    // navigation (cursor on ".."/top stays at the flat root).
    const int returnMode =
        (m_modeBeforeFlat == FlatMode || m_modeBeforeFlat == BranchMode) ? DetailsMode : m_modeBeforeFlat;
    setViewMode(returnMode);
}

void PanelWidget::selectFirstEntryRow()
{
    if (m_view == nullptr || m_model == nullptr)
    {
        return;
    }
    if (m_flatActive && m_model->isUpRow(0))
    {
        const QModelIndex index = m_model->index(0, FileTableModel::NameColumn);
        m_view->setCurrentIndex(index);
        if (m_view->selectionModel() != nullptr)
        {
            m_view->selectionModel()->select(index,
                                              QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        }
        m_view->scrollToTop();
        return;
    }
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
        if (m_model->entryAt(index) != nullptr)
        {
            m_view->setCurrentIndex(index);
            if (m_view->selectionModel() != nullptr)
            {
                m_view->selectionModel()->select(index,
                                                  QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            }
            m_view->scrollToTop();
            return;
        }
    }
}

void PanelWidget::queueSelectPath(const QString& path)
{
    m_pendingSelectPath = QDir::cleanPath(path);
}

void PanelWidget::selectPathsExact(const QStringList& paths)
{
    if (m_view == nullptr || m_model == nullptr || paths.isEmpty())
    {
        return;
    }
    QItemSelectionModel* selection = m_view->selectionModel();
    if (selection == nullptr)
    {
        return;
    }
    bool first = true;
    bool any = false;
    for (const QString& path : paths)
    {
        const QString target = QDir::cleanPath(path);
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
            if (m_model->entryAt(index) == nullptr)
            {
                continue;
            }
            const QStringView name = m_model->nameView(index);
            if (name.isEmpty())
            {
                continue;
            }
            const QString candidate = isVirtualFolderPath()
                                          ? name.toString()
                                          : QDir::cleanPath(joinPath(m_currentPath, name.toString()));
            if (candidate.compare(target, Qt::CaseInsensitive) != 0)
            {
                continue;
            }
            const QItemSelectionModel::SelectionFlags flags =
                first ? (QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows)
                      : (QItemSelectionModel::Select | QItemSelectionModel::Rows);
            selection->select(index, flags);
            if (first)
            {
                m_view->setCurrentIndex(index);
            }
            first = false;
            any = true;
            break;
        }
    }
    if (any)
    {
        m_view->scrollTo(m_view->currentIndex(), QAbstractItemView::EnsureVisible);
    }
}

void PanelWidget::selectPathRow(const QString& path)
{
    if (m_view == nullptr || m_model == nullptr)
    {
        return;
    }
    const QString targetName = QFileInfo(path).fileName();
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
        const Entry* entry = m_model->entryAt(index);
        if (entry == nullptr)
        {
            continue;
        }
        if (m_model->nameView(index).compare(targetName, Qt::CaseInsensitive) == 0)
        {
            m_view->setCurrentIndex(index);
            if (m_view->selectionModel() != nullptr)
            {
                m_view->selectionModel()->select(index,
                                                  QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            }
            m_view->scrollTo(index, QAbstractItemView::EnsureVisible);
            return;
        }
    }
}

void PanelWidget::enterFlatListing(const QString& rootPath)
{
    m_flatActive = true;
    m_flatRoot = rootPath;
}

void PanelWidget::exitFlatListing()
{
    m_flatActive = false;
    m_flatRoot.clear();
}

void PanelWidget::syncTreeListRoot()
{
    if (m_treeListModel == nullptr)
    {
        return;
    }
    if (isArchivePath() || isVfsPath() || isVirtualFolderPath() || m_flatActive || m_currentPath.isEmpty())
    {
        m_treeListModel->setRoot(m_currentPath, {});
        return;
    }
    QList<TreeListRootEntry> entries;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
        const Entry* entry = m_model->entryAt(index);
        if (entry == nullptr)
        {
            continue; // group header row
        }
        entries.append({m_model->nameView(index).toString(), entry->isDirectory()});
    }
    m_treeListModel->setRoot(m_currentPath, entries);
}

void PanelWidget::activateTreeIndex(const QModelIndex& index)
{
    const QString path = m_treeListModel->pathForIndex(index);
    if (path.isEmpty())
    {
        return;
    }
    const QFileInfo info(path);
    if (info.isDir())
    {
        navigateTo(path);
        return;
    }
    if (ArchiveProvider::isSupportedArchive(path))
    {
        navigateTo(archiveScheme + path);
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(QDir::cleanPath(path))));
}

void PanelWidget::updatePreviewForIndex(const QModelIndex& index)
{
    if (!m_previewPane->isVisible() || !index.isValid())
    {
        m_previewPane->clearPreview();
        return;
    }
    const Entry* entry = m_model->entryAt(index);
    if (entry == nullptr)
    {
        m_previewPane->clearPreview();
        return;
    }
    m_previewPane->setFilePath(isVirtualFolderPath()
                                   ? m_model->nameView(index).toString()
                                   : joinPath(m_currentPath, m_model->nameView(index).toString()));
}

void PanelWidget::updateStatusSelection()
{
    if (m_statusLabel == nullptr || m_model == nullptr)
    {
        return;
    }
    const bool treeMode = m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView;
    quint64 total = 0;
    int selectedCount = 0;
    int pendingFolders = 0;
    int unavailableFolders = 0; // size walk gave up (sizeUnavailable): not pending, not counted
    if (treeMode)
    {
        const QStringList paths = selectedPaths();
        selectedCount = static_cast<int>(paths.size());
        for (const QString& path : paths)
        {
            const QFileInfo info(path);
            if (info.isDir())
            {
                if (const auto size = m_directorySizes->cachedSize(path))
                {
                    total += *size;
                }
                else if (m_model->isDirectorySizeUnavailable(path))
                {
                    ++unavailableFolders;
                }
                else
                {
                    ++pendingFolders;
                    m_directorySizes->request(path);
                }
            }
            else
            {
                total += static_cast<quint64>(std::max<qint64>(info.size(), 0));
            }
        }
    }
    else
    {
        const QModelIndexList selected = m_view->selectionModel()->selectedRows();
        selectedCount = static_cast<int>(selected.size());
        for (const QModelIndex& index : selected)
        {
            const Entry* entry = m_model->entryAt(index);
            if (entry == nullptr)
            {
                continue;
            }
            if (entry->isDirectory())
            {
                const QString path = joinPath(m_currentPath, m_model->nameView(index).toString());
                if (const auto size = m_directorySizes->cachedSize(path))
                {
                    total += *size;
                }
                else if (m_model->isDirectorySizeUnavailable(path))
                {
                    ++unavailableFolders;
                }
                else
                {
                    ++pendingFolders;
                    m_directorySizes->request(path);
                }
            }
            else
            {
                total += entry->size;
            }
        }
    }

    const QString flatPrefix =
        m_flatActive ? tr("Flat ▸ %1 — ").arg(QDir::toNativeSeparators(m_flatRoot)) : QString{};
    if (selectedCount == 0)
    {
        m_statusLabel->setText(flatPrefix + tr("%n item(s)", nullptr, m_model->rowCount()));
        return;
    }
    const QString sizeText = formatSizeForStatus(total);
    m_statusLabel->setText(flatPrefix
                           + (pendingFolders > 0
                                  ? tr("%1 selected, total size at least %2 (computing folders...)")
                                        .arg(selectedCount)
                                        .arg(sizeText)
                                  : unavailableFolders > 0
                                        ? tr("%1 selected, total size %2 (some folder sizes unavailable)")
                                              .arg(selectedCount)
                                              .arg(sizeText)
                                        : tr("%1 selected, total size %2").arg(selectedCount).arg(sizeText)));
}

void PanelWidget::showFilterDialog()
{
    FilterDialog dialog(this);
    const QStringList extensions = m_model->extensionFilter();
    dialog.setExtensionText(extensions.join(QStringLiteral(", ")));
    dialog.setAttributeRequired(m_model->attributeRequired());
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    QStringList parsed;
    for (const QString& raw : dialog.extensionText().split(u',', Qt::SkipEmptyParts))
    {
        parsed.append(raw);
    }
    m_model->setExtensionFilter(parsed);
    m_model->setAttributeFilter(dialog.attributeRequired(), 0);
    Settings::instance().setValue(QStringLiteral("view/extFilter"), parsed.join(u','));
    Settings::instance().setValue(QStringLiteral("view/attrFilterRequired"),
                                  static_cast<int>(dialog.attributeRequired()));
    m_filterButton->setChecked(!parsed.isEmpty() || dialog.attributeRequired() != 0);
}

void PanelWidget::previewCurrent()
{
    const QModelIndex current = m_view->currentIndex();
    if (!current.isValid())
    {
        return;
    }
    const QString path = joinPath(m_currentPath, m_model->nameView(current).toString());
    if (parseArchivePath(m_currentPath).isArchive)
    {
        const Entry* entry = m_model->entryAt(current);
        if (entry != nullptr && !entry->isDirectory())
        {
            openArchiveEntry(path);
        }
        return;
    }
    ExternalPreviewer::preview(QDir::cleanPath(path));
}

void PanelWidget::populateDrives()
{
    m_driveCombo->clear();
    const QIcon driveIcon = style()->standardIcon(QStyle::SP_DriveHDIcon);
    for (const QStorageInfo& storage : QStorageInfo::mountedVolumes())
    {
        if (!storage.isValid() || !storage.isReady())
        {
            continue;
        }
        const QString root = QDir::fromNativeSeparators(storage.rootPath());
        QString label = storage.displayName();
        if (label.isEmpty())
        {
            label = root;
        }
        m_driveCombo->addItem(driveIcon, QStringLiteral("%1 (%2)").arg(label, root), root);
    }
}

void PanelWidget::restoreViewMode(int mode)
{
    setViewMode(mode);
}

void PanelWidget::refreshDrives()
{
    populateDrives();
    updateDriveSelection();
}

void PanelWidget::showDriveMenu()
{
    populateDrives();

    QMenu menu(this);
    const QString currentRoot = m_currentPath.isEmpty() ? QString{} : rootPathOf(m_currentPath);
    for (int index = 0; index < m_driveCombo->count(); ++index)
    {
        const QString root = m_driveCombo->itemData(index).toString();
        QAction* action =
            menu.addAction(m_driveCombo->itemIcon(index), m_driveCombo->itemText(index));
        action->setCheckable(true);
        action->setChecked(root.compare(currentRoot, Qt::CaseInsensitive) == 0);
        connect(action, &QAction::triggered, this, [this, root] { navigateTo(root); });
    }
    if (!menu.actions().isEmpty())
    {
        menu.exec(m_driveCombo->mapToGlobal(QPoint(0, m_driveCombo->height())));
    }
}

void PanelWidget::updateDriveSelection()
{
    const int index = m_driveCombo->findData(rootPathOf(m_currentPath));
    if (index >= 0)
    {
        const QSignalBlocker blocker(m_driveCombo);
        m_driveCombo->setCurrentIndex(index);
    }
}

void PanelWidget::showBookmarksMenu()
{
    QMenu menu(this);
    const QStringList bookmarks =
        Settings::instance().value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
    for (const QString& bookmark : bookmarks)
    {
        QAction* action = menu.addAction(QDir::toNativeSeparators(bookmark));
        connect(action, &QAction::triggered, this, [this, bookmark] { navigateTo(bookmark); });
    }
    if (!bookmarks.isEmpty())
    {
        menu.addSeparator();
    }
    const QStringList recent =
        Settings::instance().value(QLatin1String(settingsKey::navigationRecent)).toStringList();
    if (!recent.isEmpty())
    {
        QMenu* recentMenu = menu.addMenu(tr("Recent"));
        for (const QString& path : recent)
        {
            QAction* action = recentMenu->addAction(QDir::toNativeSeparators(path));
            connect(action, &QAction::triggered, this, [this, path] { navigateTo(path); });
        }
        menu.addSeparator();
    }
    QAction* addAction = menu.addAction(tr("Add Current Folder"));
    connect(addAction, &QAction::triggered, this, &PanelWidget::addBookmark);
    auto* manageAction = menu.addAction(tr("Manage Bookmarks..."));
    connect(manageAction, &QAction::triggered, this, [this] {
        BookmarksDialog dialog(
            Settings::instance().value(QLatin1String(settingsKey::navigationBookmarks)).toStringList(), m_currentPath,
            this);
        if (dialog.exec() == QDialog::Accepted)
        {
            Settings::instance().setValue(QLatin1String(settingsKey::navigationBookmarks), dialog.bookmarks());
        }
    });
    menu.exec(m_bookmarksButton->mapToGlobal(QPoint(0, m_bookmarksButton->height())));
}

void PanelWidget::addBookmark()
{
    if (m_currentPath.isEmpty())
    {
        return;
    }
    Settings& settings = Settings::instance();
    QStringList bookmarks = settings.value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
    if (bookmarks.contains(m_currentPath))
    {
        return;
    }
    bookmarks.append(m_currentPath);
    settings.setValue(QLatin1String(settingsKey::navigationBookmarks), bookmarks);
}

void PanelWidget::recordRecentDirectory(const QString& path)
{
    Settings& settings = Settings::instance();
    QStringList recent = settings.value(QLatin1String(settingsKey::navigationRecent)).toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > 20)
    {
        recent.removeLast();
    }
    settings.setValue(QLatin1String(settingsKey::navigationRecent), recent);
}

void PanelWidget::recordHistoryEntry(const QString& path)
{
    if (m_historyPos >= 0 && m_history.at(m_historyPos) == path)
    {
        return;
    }
    while (m_history.size() > m_historyPos + 1)
    {
        m_history.removeLast();
    }
    m_history.append(path);
    while (m_history.size() > maxHistoryEntries)
    {
        m_history.removeFirst();
    }
    m_historyPos = m_history.size() - 1;
}

void PanelWidget::updateNavigationButtons()
{
    m_backButton->setEnabled(m_historyPos > 0);
    m_forwardButton->setEnabled(m_historyPos >= 0 && m_historyPos + 1 < m_history.size());
    const bool inArchive = parseArchivePath(m_currentPath).isArchive;
    bool vfsHasParent = false;
    if (win::isVfsPath(m_currentPath))
    {
        const auto [authority, remainder] = win::splitVfsPath(m_currentPath);
        Q_UNUSED(authority);
        vfsHasParent = !remainder.split(u'/', Qt::SkipEmptyParts).isEmpty();
    }
    m_upButton->setEnabled(!m_currentPath.isEmpty() && !isVirtualFolderPath()
                           && (inArchive || vfsHasParent
                               || (!win::isVfsPath(m_currentPath) && !isRootPath(m_currentPath))));
}

void PanelWidget::loadDirectory(const QString& path)
{
    const quint64 generation = ++m_loadGeneration;
    m_loadCancelSource.cancel();
    m_loadCancelSource = CancelSource{};
    const CancelToken loadToken = m_loadCancelSource.token();
    if (m_virtualSearchCancel != nullptr)
    {
        // Superseded Smart-Folder search: its worker polls this flag.
        m_virtualSearchCancel->store(true, std::memory_order_relaxed);
        m_virtualSearchCancel.reset();
    }
    if (m_watcher != nullptr)
    {
        // Prevent a still-queued stale load from occupying a pool thread;
        // a running one is discarded by the generation check on finish
        // (cooperatively cancelled above where the read API supports it).
        if (auto* futureWatcher = qobject_cast<QFutureWatcherBase*>(m_watcher); futureWatcher != nullptr)
        {
            futureWatcher->cancel();
        }
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }

    if (path.startsWith(archiveScheme))
    {
        m_model->setShowUpEntry(false);
        loadArchiveDirectory(path, generation);
        return;
    }

    if (win::isVfsPath(path))
    {
        m_model->setShowUpEntry(false);
        loadVfsDirectory(path, generation);
        return;
    }

    if (fc::isVirtualFolderPath(path))
    {
        m_model->setShowUpEntry(false);
        loadVirtualDirectory(path, generation);
        return;
    }

    // Type-erased in the header; the concrete watcher type lives only here.
    auto* watcher = new QFutureWatcher<DirectoryResult>(this);
    m_watcher = watcher;

    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path] {
        if (generation != m_loadGeneration)
        {
            return;
        }
        const DirectoryResult result = watcher->result();
        if (result)
        {
            m_loadedPath = path;
            m_navInFlight = false;
            // Capture the outgoing selection by path so a reload of
            // the same folder (watcher refresh after creating a file,
            // operation finished, ...) keeps it instead of dropping
            // to whatever row the reset model picks. An explicit
            // pending select (create-file flow) takes precedence.
            const QStringList previouslySelected =
                (m_pendingSelectPath.isEmpty() && m_viewStack != nullptr
                 && m_viewStack->currentWidget() == m_view)
                    ? selectedPaths()
                    : QStringList{};
            // ".." row: always in Flat view (it marks the flat root),
            // otherwise everywhere except at a drive root.
            m_model->setShowUpEntry(m_flatActive || !isRootPath(m_currentPath));
            m_model->setDirectory(m_currentPath);
            m_model->setSnapshot(*result);
            m_firstSnapshotLoaded = true;
            m_autoFitViewportWidth = -1; // new content: refit allowed on resize
            // Defer so startup layout (restored window geometry,
            // splitter/dock settlement) reaches its final width first.
            scheduleAutoFitColumns(!m_autoFitApplied);
            syncTreeListRoot();
            updateStatusSelection();
            emit pathChanged(m_currentPath, m_model->rowCount());

            m_tree->setCurrentPath(m_currentPath);

            if (m_flatCursorToTopPending)
            {
                m_flatCursorToTopPending = false;
                selectFirstEntryRow();
                m_flatAtTop = true;
            }
            if (!m_pendingSelectPath.isEmpty())
            {
                const QString target = m_pendingSelectPath;
                m_pendingSelectPath.clear();
                selectPathRow(target);
            }
            else if (!previouslySelected.isEmpty())
            {
                selectPathsExact(previouslySelected);
            }

            if (m_watchedPath != m_currentPath)
            {
                if (!m_watchedPath.isEmpty())
                {
                    m_directoryWatcher->removePath(m_watchedPath);
                }
                m_watchedPath = m_currentPath;
                m_directoryWatcher->addPath(m_watchedPath);
            }
            recordRecentDirectory(m_currentPath);
        }
        else
        {
            m_statusLabel->setText(result.error().message);
            rollbackFailedNavigation();
        }
    });

    if (m_flatActive && path.compare(m_flatRoot, Qt::CaseInsensitive) == 0)
    {
        watcher->setFuture(QtConcurrent::run([path, loadToken] { return win::readDirectoryRecursive(path, loadToken); }));
    }
    else
    {
        watcher->setFuture(QtConcurrent::run(&win::readDirectory, path));
    }
}

void PanelWidget::loadArchiveDirectory(const QString& path, quint64 generation)
{
    const ArchiveLocation location = parseArchivePath(path);
    if (!location.isArchive)
    {
        m_statusLabel->setText(tr("Invalid archive path: %1").arg(path));
        rollbackFailedNavigation();
        return;
    }

    const std::shared_ptr<ArchiveProvider> cached =
        m_archiveFile == location.archiveFile ? m_archiveProvider : nullptr;
    const QString password = m_archivePasswordForNextOpen;
    m_archivePasswordForNextOpen.clear();

    auto* watcher = new QFutureWatcher<ArchiveResult>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path, location, password] {
        if (generation != m_loadGeneration)
        {
            return;
        }
        const ArchiveResult result = watcher->result();
        if (!result)
        {
            const QString errorText = result.error();
            const bool passwordProblem =
                errorText.contains(QStringLiteral("password"), Qt::CaseInsensitive)
                || errorText.contains(QStringLiteral("passphrase"), Qt::CaseInsensitive)
                || errorText.contains(QStringLiteral("encrypted"), Qt::CaseInsensitive);
            if (password.isEmpty() && passwordProblem)
            {
                if (const std::optional<QString> entered = promptArchivePassword(location.archiveFile, this))
                {
                    m_archivePasswordForNextOpen = *entered;
                    loadDirectory(m_currentPath);
                    return;
                }
            }
            m_statusLabel->setText(errorText);
            rollbackFailedNavigation();
            return;
        }
        if (password.isEmpty() && result->provider != nullptr && result->provider->info().anyEncrypted)
        {
            if (const std::optional<QString> entered = promptArchivePassword(location.archiveFile, this))
            {
                m_archivePasswordForNextOpen = *entered;
                m_archiveProvider.reset();
                m_archiveFile.clear();
                loadDirectory(m_currentPath);
                return;
            }
        }
        m_archiveProvider = result->provider;
        m_archiveFile = location.archiveFile;
        m_loadedPath = path;
        m_navInFlight = false;

        std::vector<Entry> entries;
        std::vector<char16_t> names;
        entries.reserve(result->entries.size());
        for (const ArchiveEntry& child : result->entries)
        {
            const QString childName = child.path.section(u'/', -1);
            Entry entry;
            entry.nameOffset = static_cast<std::uint32_t>(names.size());
            entry.nameLength = static_cast<std::uint16_t>(childName.size());
            entry.size = child.isDirectory ? 0 : child.size;
            entry.times.modified = child.modifiedTicks;
            entry.kind = child.isDirectory ? EntryKind::Directory : EntryKind::File;
            names.insert(names.end(), childName.utf16(), childName.utf16() + childName.size());
            entries.push_back(entry);
        }

        m_model->setDirectory(path);
        m_model->setSnapshot(std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names)));
        m_firstSnapshotLoaded = true;
        m_autoFitViewportWidth = -1;
        scheduleAutoFitColumns(!m_autoFitApplied);
        syncTreeListRoot();
        updateStatusSelection();
        emit pathChanged(path, m_model->rowCount());
    });

    watcher->setFuture(QtConcurrent::run([location, cached, password]() -> ArchiveResult {
        std::shared_ptr<ArchiveProvider> provider = cached;
        if (provider == nullptr)
        {
            auto opened = ArchiveProvider::open(location.archiveFile, password);
            if (!opened)
            {
                return std::unexpected(opened.error());
            }
            provider = *opened;
        }
        return ArchiveListing{provider, provider->list(location.inner)};
    }));
}

void PanelWidget::loadVfsDirectory(const QString& path, quint64 generation)
{
    const auto [authority, remainder] = win::splitVfsPath(path);
    const QString scheme = win::vfsSchemeOf(path);
    const bool needsCredentials = scheme == QStringLiteral("ftp") || scheme == QStringLiteral("ftps")
                                  || scheme == QStringLiteral("sftp") || scheme == QStringLiteral("webdav")
                                  || scheme == QStringLiteral("webdavs");

    const std::shared_ptr<win::VfsProvider> cached =
        m_vfsAuthority == authority ? m_vfsProvider : nullptr;

    // Credentials are resolved on the UI thread (dialog), never inside the
    // worker that opens the provider.
    std::optional<win::VfsCredentials> credentials;
    if (needsCredentials && cached == nullptr)
    {
        credentials = promptVfsCredentials(authority, this);
        if (!credentials)
        {
            m_statusLabel->setText(tr("Login cancelled"));
            rollbackFailedNavigation();
            return;
        }
    }

    auto* watcher = new QFutureWatcher<VfsResult>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation, path, authority] {
                if (generation != m_loadGeneration)
                {
                    return;
                }
                const VfsResult result = watcher->result();
                if (!result)
                {
                    m_statusLabel->setText(result.error());
                    rollbackFailedNavigation();
                    return;
                }
                m_vfsProvider = result->provider;
                m_vfsAuthority = authority;
                m_loadedPath = path;
                m_navInFlight = false;

                std::vector<Entry> entries;
                std::vector<char16_t> names;
                entries.reserve(result->entries.size());
                for (const win::VfsEntryInfo& child : result->entries)
                {
                    Entry entry;
                    entry.nameOffset = static_cast<std::uint32_t>(names.size());
                    entry.nameLength = static_cast<std::uint16_t>(child.name.size());
                    entry.size = child.isDirectory ? 0 : child.size;
                    entry.times.modified = child.modifiedTicks;
                    entry.attributes = child.attributes;
                    entry.kind = child.isDirectory ? EntryKind::Directory : EntryKind::File;
                    names.insert(names.end(), child.name.utf16(),
                                 child.name.utf16() + child.name.size());
                    entries.push_back(entry);
                }

                m_model->setDirectory(path);
                m_model->setSnapshot(
                    std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names)));
                m_firstSnapshotLoaded = true;
                m_autoFitViewportWidth = -1;
                scheduleAutoFitColumns(!m_autoFitApplied);
                syncTreeListRoot();
                updateStatusSelection();
                emit pathChanged(path, m_model->rowCount());
            });

    watcher->setFuture(QtConcurrent::run(
        [path, remainder, credentials, cached, authority]() -> VfsResult {
            std::shared_ptr<win::VfsProvider> provider = cached;
            if (provider == nullptr)
            {
                auto opened = win::openVfsProvider(
                    path, [credentials](const QString&) { return credentials; });
                if (!opened)
                {
                    return std::unexpected(opened.error());
                }
                provider = std::shared_ptr<win::VfsProvider>(std::move(*opened));
            }
            Q_UNUSED(authority);
            auto listed = provider->listDirectory(remainder);
            if (!listed)
            {
                return std::unexpected(listed.error());
            }
            return VfsListing{provider, std::move(*listed)};
        }));
}

void PanelWidget::loadVirtualDirectory(const QString& path, quint64 generation)
{
    VirtualFolderKind kind;
    QString name;
    if (!parseVirtualFolderPath(path, kind, name))
    {
        m_statusLabel->setText(tr("Invalid virtual folder path: %1").arg(path));
        rollbackFailedNavigation();
        return;
    }

    // Resolve the definition on the UI thread; the worker only carries
    // plain data (query or path list) across.
    std::optional<SearchQuery> query;
    QStringList collectionPaths;
    if (kind == VirtualFolderKind::SmartFolder)
    {
        const std::optional<SmartFolderDef> definition = findSmartFolder(name);
        if (!definition)
        {
            m_statusLabel->setText(tr("Smart Folder not found: %1").arg(name));
            rollbackFailedNavigation();
            return;
        }
        query = definition->query;
    }
    else
    {
        const std::optional<FileCollectionDef> definition = findCollection(name);
        if (!definition)
        {
            m_statusLabel->setText(tr("Collection not found: %1").arg(name));
            rollbackFailedNavigation();
            return;
        }
        collectionPaths = definition->paths;
    }

    auto* watcher = new QFutureWatcher<VirtualListing>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path, kind] {
        if (generation != m_loadGeneration)
        {
            return;
        }
        const VirtualListing listing = watcher->result();

        std::vector<Entry> entries;
        std::vector<char16_t> names;
        entries.reserve(listing.records.size());
        for (const VirtualRecord& record : listing.records)
        {
            Entry entry;
            entry.nameOffset = static_cast<std::uint32_t>(names.size());
            entry.nameLength = static_cast<std::uint16_t>(record.path.size());
            entry.size = record.isDirectory ? 0 : static_cast<std::uint64_t>(std::max<qint64>(record.size, 0));
            entry.times.modified = record.modifiedTicks;
            entry.kind = record.isDirectory ? EntryKind::Directory : EntryKind::File;
            names.insert(names.end(), record.path.utf16(), record.path.utf16() + record.path.size());
            entries.push_back(entry);
        }

        m_loadedPath = path;
        m_navInFlight = false;
        m_model->setDirectory(path);
        m_model->setSnapshot(std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names)));
        m_firstSnapshotLoaded = true;
        m_autoFitViewportWidth = -1;
        scheduleAutoFitColumns(!m_autoFitApplied);
        syncTreeListRoot();
        updateStatusSelection();
        emit pathChanged(path, m_model->rowCount());
        if (listing.missingCount > 0)
        {
            m_statusLabel->setText(tr("%1 item(s) no longer exist").arg(listing.missingCount));
        }
        (void)kind;
    });

    // runSearchSync polls this flag, so a superseded Smart-Folder load stops
    // scanning instead of holding a pool thread until the tree is walked.
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_virtualSearchCancel = cancelled;
    watcher->setFuture(QtConcurrent::run([query, collectionPaths, cancelled]() -> VirtualListing {
        VirtualListing listing;
        const auto ticksOf = [](const QFileInfo& info) -> qint64 {
            return (info.lastModified().toUTC().toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
        };
        if (query)
        {
            for (const SearchMatchRecord& match : SearchEngine::runSearchSync(*query, cancelled.get()))
            {
                const QFileInfo info(match.path);
                listing.records.append(VirtualRecord{QDir::fromNativeSeparators(match.path), match.size,
                                                     match.modifiedTicks, info.isDir()});
            }
        }
        else
        {
            for (const QString& storedPath : collectionPaths)
            {
                if (cancelled->load(std::memory_order_relaxed))
                {
                    break; // superseded; the generation check discards this
                }
                const QFileInfo info(storedPath);
                if (!info.exists())
                {
                    ++listing.missingCount;
                    continue;
                }
                const bool isDir = info.isDir();
                listing.records.append(VirtualRecord{
                    QDir::fromNativeSeparators(QDir::cleanPath(storedPath)),
                    isDir ? 0 : info.size(), ticksOf(info), isDir});
            }
        }
        return listing;
    }));
}

void PanelWidget::openVfsEntry(const QString& virtualPath)
{
    const auto [authority, remainder] = win::splitVfsPath(virtualPath);
    std::shared_ptr<win::VfsProvider> provider =
        m_vfsAuthority == authority ? m_vfsProvider : nullptr;
    if (provider == nullptr)
    {
        m_statusLabel->setText(tr("Not connected to %1").arg(authority));
        return;
    }

    auto* watcher = new QFutureWatcher<std::expected<QByteArray, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, remainder] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            m_statusLabel->setText(result.error());
            return;
        }
        if (!m_vfsTempDir || !m_vfsTempDir->isValid())
        {
            // Exe-local temp (portable policy): never the system temp dir.
            const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
            QDir().mkpath(tempBase);
            m_vfsTempDir = std::make_unique<QTemporaryDir>(QDir(tempBase).filePath(
                QStringLiteral("fc-vfs-preview-XXXXXX")));
        }
        if (!m_vfsTempDir->isValid())
        {
            return;
        }
        QString fileName = remainder.section(u'/', -1);
        fileName.replace(u'/', u'_').replace(u'\\', u'_').replace(u':', u'_');
        if (fileName.isEmpty())
        {
            fileName = QStringLiteral("file");
        }
        const QString tempPath = joinPath(m_vfsTempDir->path(),
                                          QStringLiteral("%1_%2").arg(++m_vfsTempCounter).arg(fileName));
        QFile file(tempPath);
        if (!file.open(QIODevice::WriteOnly))
        {
            return;
        }
        file.write(*result);
        file.close();

        auto* viewer = new ViewerWindow(tempPath, window());
        viewer->show();
    });
    watcher->setFuture(QtConcurrent::run([provider, remainder]() -> std::expected<QByteArray, QString> {
        return provider->readFile(remainder);
    }));
}

void PanelWidget::openArchiveEntry(const QString& virtualPath)
{
    const ArchiveLocation location = parseArchivePath(virtualPath);
    if (!location.isArchive || m_archiveProvider == nullptr)
    {
        return;
    }
    const std::shared_ptr<ArchiveProvider> provider = m_archiveProvider;
    const QString innerPath = location.inner;

    auto* watcher = new QFutureWatcher<std::expected<QByteArray, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, innerPath] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            m_statusLabel->setText(result.error());
            return;
        }
        if (!m_archiveTempDir || !m_archiveTempDir->isValid())
        {
            const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
            QDir().mkpath(tempBase);
            m_archiveTempDir = std::make_unique<QTemporaryDir>(QDir(tempBase).filePath(
                QStringLiteral("fc-archive-preview-XXXXXX")));
        }
        if (!m_archiveTempDir->isValid())
        {
            return;
        }
        const QString fileName = QFileInfo(innerPath).fileName();
        const QString tempPath = joinPath(m_archiveTempDir->path(),
                                          QStringLiteral("%1_%2").arg(++m_archiveTempCounter).arg(fileName));
        QFile file(tempPath);
        if (!file.open(QIODevice::WriteOnly))
        {
            return;
        }
        file.write(*result);
        file.close();

        auto* viewer = new ViewerWindow(tempPath, window());
        viewer->show();
    });
    watcher->setFuture(QtConcurrent::run([provider, innerPath]() -> std::expected<QByteArray, QString> {
        return provider->readFile(innerPath);
    }));
}

void PanelWidget::activateIndex(const QModelIndex& index)
{
    if (m_model->isUpRow(index.row()))
    {
        if (m_flatActive)
        {
            toggleFlatView(); // exit Flat at its root (directory unchanged)
        }
        else
        {
            navigateTo(parentOfCurrentPath());
        }
        return;
    }
    const Entry* entry = m_model->entryAt(index);
    if (entry == nullptr)
    {
        return;
    }
    const QString name = m_model->nameView(index).toString();
    // Virtual-folder entries carry their full local path as the entry name.
    const QString path = isVirtualFolderPath() ? name : joinPath(m_currentPath, name);
    if (entry->isDirectory())
    {
        navigateTo(path);
        return;
    }
    if (isVfsPath())
    {
        openVfsEntry(path);
        return;
    }
    if (ArchiveProvider::isSupportedArchive(path))
    {
        navigateTo(archiveScheme + path);
        return;
    }
    if (parseArchivePath(m_currentPath).isArchive)
    {
        openArchiveEntry(path);
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(QDir::cleanPath(path))));
}

} // namespace fc
