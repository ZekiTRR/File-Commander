#include "fcui/PanelWidget.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcui/DirectoryTree.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/FileItemDelegate.h"
#include "fcui/FileTableModel.h"
#include "fcui/IconService.h"
#include "fcwin/DirectoryReader.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QRegularExpression>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStorageInfo>
#include <QStyle>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <expected>
#include <functional>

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

// Table view that accepts files dragged from Explorer or another panel and
// reports them to the panel, which turns them into queued operations.
class FileTableView final : public QTableView
{
public:
    using DropHandler = std::function<void(const QMimeData*, Qt::DropAction)>;

    explicit FileTableView(QWidget* parent = nullptr)
        : QTableView(parent)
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
            m_dropHandler(event->mimeData(), event->proposedAction());
            event->acceptProposedAction();
            return;
        }
        QTableView::dropEvent(event);
    }

private:
    DropHandler m_dropHandler;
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

    m_model = new FileTableModel(this);
    auto* tableView = new FileTableView(this);
    m_view = tableView;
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
    m_view->horizontalHeader()->setSectionResizeMode(FileTableModel::NameColumn, QHeaderView::Stretch);
    const struct
    {
        int column;
        int width;
    } fixedColumns[] = {
        {FileTableModel::ExtensionColumn, 80},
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
    const QByteArray columnState = settings.value(QStringLiteral("view/columns")).toByteArray();
    if (!columnState.isEmpty())
    {
        m_view->horizontalHeader()->restoreState(columnState);
    }
    const int sortColumn = settings.value(QStringLiteral("view/sortColumn"), FileTableModel::NameColumn).toInt();
    const auto sortOrder = static_cast<Qt::SortOrder>(
        settings.value(QStringLiteral("view/sortOrder"), static_cast<int>(Qt::AscendingOrder)).toInt());
    m_view->sortByColumn(sortColumn, sortOrder);

    tableView->setDragEnabled(true);
    tableView->setAcceptDrops(true);
    tableView->setDropIndicatorShown(true);
    tableView->setDragDropMode(QAbstractItemView::DragDrop);
    tableView->setDefaultDropAction(Qt::MoveAction);
    tableView->setDropHandler([this](const QMimeData* mimeData, Qt::DropAction action) {
        QStringList sources;
        for (const QUrl& url : mimeData->urls())
        {
            if (url.isLocalFile())
            {
                sources.append(QDir::fromNativeSeparators(url.toLocalFile()));
            }
        }
        if (!sources.isEmpty())
        {
            emit dropRequested(sources, m_currentPath, action == Qt::MoveAction);
        }
    });

    m_tree = new DirectoryTree(this);
    m_tree->hide();

    m_contentSplitter = new QSplitter(Qt::Horizontal, this);
    m_contentSplitter->addWidget(m_tree);
    m_contentSplitter->addWidget(m_view);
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
    connect(m_driveCombo, &QComboBox::activated, this, [this](int index) {
        const QString root = m_driveCombo->itemData(index).toString();
        if (!root.isEmpty())
        {
            navigateTo(root);
        }
    });
    connect(m_view, &QAbstractItemView::activated, this, &PanelWidget::activateIndex);
    connect(m_view, &QWidget::customContextMenuRequested, this, &PanelWidget::showContextMenu);
    connect(m_tree, &DirectoryTree::pathActivated, this, &PanelWidget::navigateTo);

    if (icons != nullptr)
    {
        // Icon loads finish on the GUI thread; repaint visible rows only.
        connect(icons, &IconService::iconReady, m_view->viewport(), qOverload<>(&QWidget::update));
    }

    auto* upShortcut = new QShortcut(QKeySequence(Qt::Key_Backspace), m_view);
    upShortcut->setContext(Qt::WidgetShortcut);
    connect(upShortcut, &QShortcut::activated, this, &PanelWidget::goUp);

    auto* switchShortcut = new QShortcut(QKeySequence(Qt::Key_Tab), m_view);
    switchShortcut->setContext(Qt::WidgetShortcut);
    connect(switchShortcut, &QShortcut::activated, this, &PanelWidget::switchPanelRequested);

    auto* previewShortcut = new QShortcut(QKeySequence(Qt::Key_Space), m_view);
    previewShortcut->setContext(Qt::WidgetShortcut);
    connect(previewShortcut, &QShortcut::activated, this, &PanelWidget::previewCurrent);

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

    updateNavigationButtons();
}

QString PanelWidget::currentPath() const
{
    return m_currentPath;
}

FileTableModel* PanelWidget::model() const noexcept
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

void PanelWidget::saveViewState() const
{
    Settings& settings = Settings::instance();
    settings.setValue(QStringLiteral("view/columns"), m_view->horizontalHeader()->saveState());
    settings.setValue(QStringLiteral("view/sortColumn"), m_view->horizontalHeader()->sortIndicatorSection());
    settings.setValue(QStringLiteral("view/sortOrder"),
                      static_cast<int>(m_view->horizontalHeader()->sortIndicatorOrder()));
}

void PanelWidget::navigateTo(const QString& path)
{
    navigate(path, true);
}

void PanelWidget::navigate(const QString& rawPath, bool recordHistory)
{
    const QString path = normalizePath(rawPath);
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
    const QString parent = parentDirectory(m_currentPath);
    if (parent.isEmpty() || parent == m_currentPath)
    {
        return;
    }
    navigateTo(parent);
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

    const QString root = rootPathOf(m_currentPath);
    QString accumulated = root;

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

void PanelWidget::showContextMenu(const QPoint& viewportPosition)
{
    const QModelIndex index = m_view->indexAt(viewportPosition);
    if (index.isValid() && !m_view->selectionModel()->isRowSelected(index.row(), {}))
    {
        m_view->selectRow(index.row());
    }
    emit contextMenuRequested(m_view->viewport()->mapToGlobal(viewportPosition));
}

void PanelWidget::previewCurrent()
{
    const QModelIndex current = m_view->currentIndex();
    if (!current.isValid())
    {
        return;
    }
    const QString path = QDir::cleanPath(joinPath(m_currentPath, m_model->nameView(current).toString()));
    ExternalPreviewer::preview(path);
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
    m_upButton->setEnabled(!m_currentPath.isEmpty() && !isRootPath(m_currentPath));
}

void PanelWidget::loadDirectory(const QString& path)
{
    const quint64 generation = ++m_loadGeneration;
    if (m_watcher != nullptr)
    {
        m_watcher->deleteLater();
        m_watcher = nullptr;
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

void PanelWidget::activateIndex(const QModelIndex& index)
{
    const Entry* entry = m_model->entryAt(index);
    if (entry == nullptr)
    {
        return;
    }
    const QString path = QDir::cleanPath(joinPath(m_currentPath, m_model->nameView(index).toString()));
    if (entry->isDirectory())
    {
        navigateTo(path);
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(path)));
}

} // namespace fc
