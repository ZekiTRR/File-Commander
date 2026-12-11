#include "fcui/PanelWidget.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"
#include "fcui/DirectorySizeService.h"
#include "fcui/DirectoryTree.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/FileItemDelegate.h"
#include "fcui/FileTableModel.h"
#include "fcui/IconService.h"
#include "fcui/ViewerWindow.h"
#include "fcwin/DirectoryReader.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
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
#include <QListView>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPolygonF>
#include <QRegularExpression>
#include <QResizeEvent>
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
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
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
    return normalizePath(path);
}

struct ArchiveListing
{
    std::shared_ptr<ArchiveProvider> provider;
    std::vector<ArchiveEntry> entries;
};

using ArchiveResult = std::expected<ArchiveListing, QString>;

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
    const auto makeButton = [this](QStyle::StandardPixmap icon, const QString& tooltip) {
        auto* button = new QToolButton(this);
        button->setIcon(style()->standardIcon(icon));
        button->setToolTip(tooltip);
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
    m_treeButton->setCheckable(true);
    m_treeButton->setAutoRaise(true);

    m_driveCombo = new QComboBox(this);
    m_driveCombo->setMinimumWidth(140);
    m_driveCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    populateDrives();

    m_pathEdit = new QLineEdit(this);
    m_pathEdit->setPlaceholderText(tr("Path"));
    m_pathEdit->hide();

    m_breadcrumbBar = new QWidget(this);
    m_breadcrumbLayout = new QHBoxLayout(m_breadcrumbBar);
    m_breadcrumbLayout->setContentsMargins(0, 0, 0, 0);
    m_breadcrumbLayout->setSpacing(2);

    m_bookmarksButton = new QToolButton(this);
    m_bookmarksButton->setIcon(style()->standardIcon(QStyle::SP_DialogSaveButton));
    m_bookmarksButton->setToolTip(tr("Bookmarks (Ctrl+D adds the current folder)"));
    m_bookmarksButton->setAutoRaise(true);
    connect(m_bookmarksButton, &QToolButton::clicked, this, &PanelWidget::showBookmarksMenu);

    m_viewModeCombo = new QComboBox(this);
    m_viewModeCombo->addItem(tr("Details"), 0);
    m_viewModeCombo->addItem(tr("List"), 1);
    m_viewModeCombo->addItem(tr("Icons"), 2);
    m_viewModeCombo->addItem(tr("Thumbnails"), 3);

    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(tr("Filter (Ctrl+F, Esc to clear)"));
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
    toolbar->addWidget(m_viewModeCombo);

    m_model = new FileTableModel(this);
    m_directorySizes = new DirectorySizeService(this);
    m_model->setDirectorySizeService(m_directorySizes);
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
    };
    for (const auto& entry : fixedColumns)
    {
        m_view->setColumnWidth(entry.column, entry.width);
    }

    const Settings& settings = Settings::instance();
    // V3 key: the pre-Folder-Size-removal (V2 and older) header state cannot
    // be mapped reliably (Qt state is opaque), so it is intentionally not
    // restored; explicit column widths below still migrate.
    const QByteArray columnState = settings.value(QStringLiteral("view/columnsV3")).toByteArray();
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
    const QVariant savedSortColumn = settings.value(QStringLiteral("view/sortColumnV3"));
    const QVariant savedSortColumnV2 = settings.value(QStringLiteral("view/sortColumnV2"));
    const int sortColumn = savedSortColumn.isValid()
                               ? std::clamp(savedSortColumn.toInt(), 0, FileTableModel::ColumnCount - 1)
                               : savedSortColumnV2.isValid()
                                     ? migratedSortColumnV2(savedSortColumnV2.toInt())
                                     : migratedSortColumn(
                                           settings.value(QStringLiteral("view/sortColumn"),
                                                          FileTableModel::NameColumn)
                                               .toInt());
    const auto sortOrder = static_cast<Qt::SortOrder>(
        settings.value(QStringLiteral("view/sortOrder"), static_cast<int>(Qt::AscendingOrder)).toInt());
    m_view->sortByColumn(sortColumn, sortOrder);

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
        emit dropRequested(sources, targetDirectory, action == Qt::MoveAction);
    };
    tableView->setDropHandler(handleExternalDrop);

    m_tree = new DirectoryTree(this);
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

    m_viewStack = new QStackedWidget(this);
    m_viewStack->addWidget(m_view);
    m_viewStack->addWidget(m_listView);

    m_contentSplitter = new QSplitter(Qt::Horizontal, this);
    m_contentSplitter->addWidget(m_tree);
    m_contentSplitter->addWidget(m_viewStack);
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

    auto* treeShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+T")), this);
    treeShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(treeShortcut, &QShortcut::activated, this, [this] { setTreeVisible(!m_tree->isVisible()); });

    auto* bookmarkShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+D")), this);
    bookmarkShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(bookmarkShortcut, &QShortcut::activated, this, &PanelWidget::addBookmark);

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

    setViewMode(Settings::instance().value(QStringLiteral("view/mode"), 0).toInt());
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

QStringList PanelWidget::selectedPaths() const
{
    QStringList paths;
    if (m_view->selectionModel() == nullptr)
    {
        return paths;
    }
    const QModelIndexList rows = m_view->selectionModel()->selectedRows();
    paths.reserve(rows.size());
    for (const QModelIndex& index : rows)
    {
        paths.append(QDir::cleanPath(joinPath(m_currentPath, m_model->nameView(index).toString())));
    }
    return paths;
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
    return QWidget::eventFilter(watched, event);
}

void PanelWidget::showColumnVisibilityMenu(const QPoint& headerPosition)
{
    auto* header = m_view->horizontalHeader();
    QMenu menu(this);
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
    settings.setValue(QStringLiteral("view/columnsV3"), m_view->horizontalHeader()->saveState());
    // Explicit per-column widths (logical order). The header state above also
    // carries sizes, but its legacy values may be squeezed by a narrow pane;
    // the loader clamps these and prefers this key when present.
    QStringList widths;
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        widths.append(QString::number(m_view->horizontalHeader()->sectionSize(logical)));
    }
    settings.setValue(QStringLiteral("view/columnWidths"), widths.join(u','));
    settings.setValue(QStringLiteral("view/sortColumnV3"), m_view->horizontalHeader()->sortIndicatorSection());
    settings.setValue(QStringLiteral("view/sortOrder"),
                      static_cast<int>(m_view->horizontalHeader()->sortIndicatorOrder()));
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
    const QString path = normalizeInput(rawPath);
    if (path.isEmpty())
    {
        return;
    }
    m_currentPath = path;
    m_pathEdit->setText(QDir::toNativeSeparators(path));
    m_pathEdit->hide();
    m_breadcrumbBar->show();
    updateBreadcrumbs();
    updateDriveSelection();
    m_filterEdit->clear(); // resets the model filter through textChanged
    m_filterEdit->hide();
    if (recordHistory)
    {
        recordHistoryEntry(path);
    }
    updateNavigationButtons();
    loadDirectory(path);
}

void PanelWidget::goBack()
{
    if (m_historyPos <= 0)
    {
        return;
    }
    --m_historyPos;
    navigate(m_history.at(m_historyPos), false);
}

void PanelWidget::goForward()
{
    if (m_historyPos < 0 || m_historyPos + 1 >= m_history.size())
    {
        return;
    }
    ++m_historyPos;
    navigate(m_history.at(m_historyPos), false);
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
    return parentDirectory(m_currentPath);
}

bool PanelWidget::isArchivePath() const
{
    return parseArchivePath(m_currentPath).isArchive;
}

void PanelWidget::refresh()
{
    if (!m_currentPath.isEmpty())
    {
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
    if (index.isValid() && !view->selectionModel()->isRowSelected(index.row(), {}))
    {
        view->setCurrentIndex(index);
        view->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    emit contextMenuRequested(view->viewport()->mapToGlobal(viewportPosition));
}

void PanelWidget::setViewMode(int mode)
{
    mode = std::clamp(mode, 0, 3);
    if (mode == 0)
    {
        m_viewStack->setCurrentWidget(m_view);
        autoFitColumnsOnFirstLoad(); // no-op after the first successful fit
        fitNameColumn(); // viewport may have a stale width while hidden in the stack
    }
    else
    {
        m_viewStack->setCurrentWidget(m_listView);
        const bool icons = mode >= 2;
        m_listView->setViewMode(icons ? QListView::IconMode : QListView::ListMode);
        m_listView->setProperty("thumbnailMode", mode == 3);
        if (mode == 3)
        {
            m_listView->setIconSize(QSize(96, 96));
            m_listView->setGridSize(QSize(140, 132));
        }
        else if (mode == 2)
        {
            m_listView->setIconSize(QSize(48, 48));
            m_listView->setGridSize(QSize(180, 72));
        }
        else
        {
            m_listView->setIconSize(QSize(16, 16));
            m_listView->setGridSize(QSize());
        }
    }

    const int comboIndex = m_viewModeCombo->findData(mode);
    if (comboIndex >= 0 && m_viewModeCombo->currentIndex() != comboIndex)
    {
        const QSignalBlocker blocker(m_viewModeCombo);
        m_viewModeCombo->setCurrentIndex(comboIndex);
    }
    Settings::instance().setValue(QStringLiteral("view/mode"), mode);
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
    m_upButton->setEnabled(!m_currentPath.isEmpty() && (inArchive || !isRootPath(m_currentPath)));
}

void PanelWidget::loadDirectory(const QString& path)
{
    const quint64 generation = ++m_loadGeneration;
    if (m_watcher != nullptr)
    {
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }

    if (path.startsWith(archiveScheme))
    {
        loadArchiveDirectory(path, generation);
        return;
    }

    // Type-erased in the header; the concrete watcher type lives only here.
    auto* watcher = new QFutureWatcher<DirectoryResult>(this);
    m_watcher = watcher;

    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        if (generation != m_loadGeneration)
        {
            return;
        }
        const DirectoryResult result = watcher->result();
        if (result)
        {
            m_model->setDirectory(m_currentPath);
            m_model->setSnapshot(*result);
            m_firstSnapshotLoaded = true;
            m_autoFitViewportWidth = -1; // new content: refit allowed on resize
            // Defer so startup layout (restored window geometry,
            // splitter/dock settlement) reaches its final width first.
            scheduleAutoFitColumns(!m_autoFitApplied);
            m_statusLabel->setText(tr("%n item(s)", nullptr, m_model->rowCount()));
            emit pathChanged(m_currentPath, m_model->rowCount());

            m_tree->setCurrentPath(m_currentPath);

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
        }
    });

    watcher->setFuture(QtConcurrent::run(&win::readDirectory, path));
}

void PanelWidget::loadArchiveDirectory(const QString& path, quint64 generation)
{
    const ArchiveLocation location = parseArchivePath(path);
    if (!location.isArchive)
    {
        return;
    }

    const std::shared_ptr<ArchiveProvider> cached =
        m_archiveFile == location.archiveFile ? m_archiveProvider : nullptr;

    auto* watcher = new QFutureWatcher<ArchiveResult>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path, location] {
        if (generation != m_loadGeneration)
        {
            return;
        }
        const ArchiveResult result = watcher->result();
        if (!result)
        {
            m_statusLabel->setText(result.error());
            return;
        }
        m_archiveProvider = result->provider;
        m_archiveFile = location.archiveFile;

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
        m_statusLabel->setText(tr("%n item(s) in archive", nullptr, m_model->rowCount()));
        emit pathChanged(path, m_model->rowCount());
    });

    watcher->setFuture(QtConcurrent::run([location, cached]() -> ArchiveResult {
        std::shared_ptr<ArchiveProvider> provider = cached;
        if (provider == nullptr)
        {
            auto opened = ArchiveProvider::open(location.archiveFile);
            if (!opened)
            {
                return std::unexpected(opened.error());
            }
            provider = *opened;
        }
        return ArchiveListing{provider, provider->list(location.inner)};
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
            m_archiveTempDir = std::make_unique<QTemporaryDir>();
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
    const Entry* entry = m_model->entryAt(index);
    if (entry == nullptr)
    {
        return;
    }
    const QString name = m_model->nameView(index).toString();
    const QString path = joinPath(m_currentPath, name);
    if (entry->isDirectory())
    {
        navigateTo(path);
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
