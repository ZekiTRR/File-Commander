#pragma once

#include "fccore/CancelToken.h"
#include "fcui/NameFilter.h"
#include "fcwin/FileOps.h"

#include <QElapsedTimer>
#include <QList>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <memory>
#include <vector>

class QEvent;
class QHideEvent;
class QResizeEvent;
class QShowEvent;
class QWheelEvent;
class QAbstractItemView;
class QFileSystemWatcher;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListView;
class QModelIndex;
class QObject;
class QSplitter;
class QStackedWidget;
class QTableView;
class QTemporaryDir;
class QTimer;
class QToolButton;
class QTreeView;

namespace fc {

namespace win {
class VfsProvider;
} // namespace win

class ArchiveProvider;
class DirectorySizeService;
class DirectoryTree;
class DirectoryTreeListModel;
class EntryInfoService;
class GitStatusService;
class FileTableModel;
class IconService;
class PreviewPane;

// One file panel: navigation toolbar with breadcrumbs, live name filter,
// optional directory tree, table view and status.
class PanelWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit PanelWidget(IconService* icons, QWidget* parent = nullptr);
    ~PanelWidget() override;

    [[nodiscard]] QString currentPath() const;
    // Live name filter applied to the displayed listing (files and folders).
    // An empty filter shows everything. Setting it is immediate: the model
    // is rebuilt synchronously, no debounce. nameFilterChanged() is emitted
    // whenever the filter changes, including the automatic clear performed
    // on navigation, so an external filter editor can stay in sync.
    void setNameFilter(const NameFilter& filter);
    [[nodiscard]] const NameFilter& nameFilter() const noexcept;
    [[nodiscard]] FileTableModel* model() const noexcept;
    // This panel's Git status/operation service (owned by the panel, also
    // handed to the model). Exposed so MainWindow can surface operation
    // results (operationFinished) in the status bar.
    [[nodiscard]] GitStatusService* gitStatusService() const noexcept;
    [[nodiscard]] QStringList selectedPaths() const;
    // Selects exact paths represented by the current listing without moving
    // the cursor. When keepExisting is true, existing marks are preserved.
    // Returns false without changing selection if any path is unavailable.
    [[nodiscard]] bool selectPaths(const QStringList& paths, bool keepExisting);
    // Immediately selects and marks the row for path (cursor, mark, ensure
    // visible) and focuses the file view. Returns false without changing state
    // when the panel is loading or path is not in the loaded listing.
    [[nodiscard]] bool selectAndFocusPath(const QString& path);
    // selectedPaths(), or the single cursor item when nothing is selected
    // (the ".." row never counts): the TC/DC file-operation fallback.
    [[nodiscard]] QStringList selectedOrCursorPaths() const;
    // Recycle Bin rows map back to the shell items listed for recyclebin://
    // (selected rows, or the cursor row when nothing is marked). Empty for
    // non-Recycle-Bin folders; selectedPaths() intentionally stays empty
    // there because row names are deleted original paths, not live files.
    [[nodiscard]] QList<win::RecycledItem> selectedRecycledItems() const;
    // Toggles the mark on the cursor row; with advance=true the cursor
    // moves to the next row afterwards (Space and Ins), without it stays
    // (Ctrl+Space).
    void toggleCurrentSelection(bool advance);
    // Path of the current (cursor) item, or empty when there is none.
    [[nodiscard]] QString currentItemPath() const;
    [[nodiscard]] bool isArchivePath() const;
    [[nodiscard]] bool isVfsPath() const;
    [[nodiscard]] bool isVirtualFolderPath() const;
    // Provider bound to the current directory when it is a VFS path.
    [[nodiscard]] std::shared_ptr<win::VfsProvider> currentVfsProvider() const;
    // Provider bound to the current directory when it is an archive path
    // (already opened, possibly with the password entered to browse it),
    // else nullptr.
    [[nodiscard]] std::shared_ptr<ArchiveProvider> currentArchiveProvider() const;
    // View modes (persisted in view/modeV2; 0..3 keep the legacy meanings).
    enum ViewMode : int
    {
        DetailsMode = 0,
        ListMode = 1,
        IconsMode = 2,
        ThumbnailsMode = 3,
        TilesMode = 4,
        GalleryMode = 5,
        CompactMode = 6,
        PreviewMode = 7,
        TreeListMode = 8,
        FlatMode = 9,
        BranchMode = 10
    };
    void setIconPixelSize(int pixels);
    // Clears the user icon-size override (natural per-mode sizes return).
    void resetIconPixelSize();
    [[nodiscard]] int iconPixelSize() const;
    [[nodiscard]] int currentViewMode() const;
    // Font zoom for Details/List/Tree renderings (50..250, persisted).
    void setFontZoomPercent(int percent);
    void refreshAppearance();
    [[nodiscard]] int fontZoomPercent() const;
    void focusView();
    // Marks this panel active/inactive for painting: the header bar is
    // tinted and file selection painted at full strength only on the
    // active panel (inactive selection is muted). Driven by MainWindow
    // from focus changes; the delegate reads the "fcPanelActive" property
    // set on the views here.
    void setPanelActive(bool active);
    [[nodiscard]] bool isPanelActive() const { return m_panelActive; }
    void saveViewState() const;
    void exportListing();
    void openArchiveEntry(const QString& virtualPath);
    void openVfsEntry(const QString& virtualPath);

public slots:
    void navigateTo(const QString& path);
    void goBack();
    void goForward();
    void goUp();
    void refresh();
    // Drops the cached archive provider so the next load reopens the
    // archive file from disk (needed after repacking it in place).
    void invalidateArchiveCache();
    void focusAddressBar();
    void showDriveMenu();
    void refreshDrives();
    void restoreViewMode(int mode);
    void selectByMask(const QString& mask);
    void selectByRegex(const QString& pattern);
    void invertSelection();
    void selectAll();
    // Toggles Flat view on this panel (MainWindow's rebindable
    // "flatView" hotkey action calls this on the active panel).
    void toggleFlatView();
    // Toggles one column's visibility (header menu), persists view state.
    void toggleColumnVisibility(int logical);
    // Switches the Hash column to the next digest algorithm (SHA-256 ->
    // SHA-1 -> SHA-512 -> MD5) and persists the choice.
    void cycleHashAlgorithm();
    // Toggles this panel's side directory tree (TC separate-tree button).
    void toggleDirectoryTree();
    [[nodiscard]] QComboBox* driveComboWidget() const { return m_driveCombo; }
    // Selects the row for path after the next directory load finishes (cursor
    // + mark + scrolled into view). When the path is already present in the
    // loaded listing it is selected immediately.
    void queueSelectPath(const QString& path);

signals:
    void pathChanged(const QString& path, int itemCount);
    // Emitted whenever the live name filter changes (user edit, navigation
    // clearing it, or a failed-navigation rollback restoring it).
    void nameFilterChanged(const QString& pattern);
    // Ctrl+F is handled by MainWindow now; kept for panels hosted without it.
    // Emitted when the current row moves to another file (quick-view follow).
    void currentFileChanged(const QString& path);
    // Emitted synchronously in navigate() before the async load finishes.
    void navigationStarted(const QString& path);
    void switchPanelRequested();
    // Shift+Tab: focus the previous pane (wrapping).
    void switchPanelBackRequested();
    // clickedPaths is empty for a click on the directory background (no
    // item under the cursor); directoryPath is the panel's current path.
    void contextMenuRequested(const QPoint& globalPosition, const QStringList& clickedPaths,
                              const QString& directoryPath);
    void dropRequested(const QStringList& sources, const QString& targetDirectory, bool move);
    // Ctrl+Shift+drag (LinkAction): create shortcuts in the target folder.
    void dropLinkRequested(const QStringList& sources, const QString& targetDirectory);
    // A navigation gesture inside this panel (double-click, breadcrumbs,
    // Back/Forward, address bar, ...) was refused because the tab is
    // locked (fcTabLocked). Carries the normalized requested path.
    // PanelWidget itself never unlocks: the host may ask the user, unlock
    // the tab and retry navigateTo(requestedPath) once. Without a listener
    // the refusal stands (locked tab keeps its directory).
    void lockedNavigationRefused(const QString& requestedPath);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void fitNameColumn();
    void commitColumnWidth(int logical);
    void fitVisibleColumn(int logical);
    // One-time smart column sizing on the first loaded directory: widths are
    // derived from the actual content on display instead of pixel widths
    // saved by a previous session at a different window size.
    void autoFitColumnsOnFirstLoad(bool force = false);
    void scheduleAutoFitColumns(bool allowForcePass);
    void showColumnVisibilityMenu(const QPoint& headerPosition);
    // Toggles one column's visibility (header menu), persists view state.
    void applyColumnProfile(const QString& profileName, bool applyWidths = false);
    void showFilterDialog();
    void updateStatusSelection();
    // Shows/hides the empty-state hint over the file view (empty folder or
    // filter without matches) and keeps it aligned with the view stack.
    void updateEmptyState();
    // Moves the current index of the visible view by delta rows.
    void moveCurrentIndex(int delta);
    // Applies a Space/Ins toggle pressed while a directory load was in
    // flight (marking the old snapshot would be wiped by the finish).
    void applyPendingToggleAfterLoad();
    void exitFlatToCursorItem();
    void selectFirstEntryRow();
    // Cursor-only placement on the first entry row (TC initial state:
    // cursor on the first file, nothing marked). clearSelection=false
    // keeps a restored selection when only the cursor needs a home.
    void placeCursorOnFirstEntry(bool clearSelection);
    // Finds the row for target in the currently displayed listing (matched by
    // full path, scheme paths included) and selects it: mark, cursor and
    // scroll into view. Returns false when the row is absent.
    // clearHiddenFilter=false keeps the current listing untouched (no live
    // filter reset, no transient reveal): a target hidden by the filters is
    // left unselected. Used when a filter change restores the previous cursor.
    bool selectTargetRow(const QString& targetPath, bool clearHiddenFilter = true);
    // Consumes m_pendingSelectPath against the freshly loaded listing.
    // Returns true when the target row was selected; on failure the pending
    // path is kept for a retry instead of being dropped.
    bool applyPendingSelection();
    // Places the cursor only (no selection change) on an existing path in the
    // active view, handling the tree-in-list model too.
    bool placeCursorOnPath(const QString& path);
    // Restores selection/cursor after a reload of the same folder in any view
    // mode; falls back to the first entry when there is nothing to restore.
    void restoreSelectionAfterLoad(const QStringList& selectedPaths, const QString& cursorPath);
    // Path of the current cursor entry for reload restore (empty for ".." /
    // group rows and the tree-list root).
    [[nodiscard]] QString cursorPathForRestore() const;
    void schedulePendingSelectionRetry();
    void retryPendingSelection();
    // Applies the pending PanelWidget name filter to the freshly installed
    // listing (navigation clears the filter without touching the old rows).
    void syncModelNameFilterAfterLoad();
    bool selectPathRow(const QString& path);
    void selectPathsExact(const QStringList& paths);
    void enterFlatListing(const QString& rootPath);
    void exitFlatListing();
    void syncTreeListRoot();
    void refreshTreeListIfVisible();
    void navigate(const QString& path, bool recordHistory);
    // Common navigation body. historyPos >= 0 moves the history cursor to
    // that position instead of recording a new entry; the previous
    // history/position is snapshotted before any mutation so a failed load
    // can roll all of it back (see rollbackFailedNavigation).
    void navigateImpl(const QString& path, bool recordHistory, qsizetype historyPos);
    void navigateToHistoryPosition(qsizetype pos);
    void loadDirectory(const QString& path);
    void loadArchiveDirectory(const QString& path, quint64 generation);
    void loadVfsDirectory(const QString& path, quint64 generation);
    void loadVirtualDirectory(const QString& path, quint64 generation);
    [[nodiscard]] QString parentOfCurrentPath() const;
    void activateIndex(const QModelIndex& index);
    // Hash-cell activation: copies the digest to the clipboard, requesting it
    // first when it is not computed yet. Returns false for a non-hashable index.
    bool copyHashForIndex(const QModelIndex& index);
    // EntryInfoService::hashReady handler for a pending Hash-cell copy.
    void onHashReady(const QString& path);
    void recordHistoryEntry(const QString& path);
    // Restores path/history/UI to the last successfully loaded directory
    // after a failed navigation (no-op when no navigation is in flight).
    void rollbackFailedNavigation();
    void recordRecentDirectory(const QString& path);
    void updateNavigationButtons();
    void updateBreadcrumbs();
    // Coalesced re-elision of breadcrumbs after resize/show settles.
    void scheduleBreadcrumbUpdate();
    void showAddressEdit();
    void hideAddressEdit();
    // Direct type-to-filter: printable keys typed while a file view has
    // focus build a NameFilter pattern and filter the current listing only
    // (never navigate). Returns true when the key was consumed.
    [[nodiscard]] bool handleTypeFilterKey(QKeyEvent* event);
    void setTypedFilter(const QString& pattern);
    void clearTypedFilter();
    void updateTypeFilterBadge();
    // Applies `filter` immediately (programmatic callers, navigation and the
    // Find panel); cancels any queued type-to-filter debounce first.
    void applyNameFilter(const NameFilter& filter);
    void flushPendingNameFilter();
    // Remembers selection/cursor/scroll around a model filter update.
    void restoreFilterViewState(const QStringList& selectedPaths, const QString& cursorPath, int previousRow,
                                int scrollValue, QAbstractItemView* activeView);
    [[nodiscard]] QAbstractItemView* activeFilterView() const;
    void showContextMenu(QAbstractItemView* view, const QPoint& viewportPosition);
    void activateTreeIndex(const QModelIndex& index);
    void updatePreviewForIndex(const QModelIndex& index);
    void applyFontZoom();
    [[nodiscard]] bool handleWheelScroll(QWheelEvent* event, QAbstractItemView* view);
    void setTreeVisible(bool visible);
    void setViewMode(int mode);
    void applyListMetrics(int mode);
    void previewCurrent();
    void populateDrives();
    void updateVolumeLabel();
    // Shows/hides the header nav/refresh/tree buttons per settings.
    void applyHeaderButtonVisibility();
    void refreshIfDirectoryChanged();
    void updateDriveSelection();
    void showBookmarksMenu();
    void addBookmark();

    // Guards against reacting to our own programmatic column resizes.
    bool m_applyingColumnFit = false;
    int m_draggedColumn = -1;
    int m_dragNeighbor = -1;
    int m_dragPairWidth = 0;
    bool m_manualNameWidth = false;
    bool m_breadcrumbUpdatePending = false;
    // Last rendered breadcrumb signature: identical path+width+font
    // skips the teardown/rebuild that made the path visibly blink.
    QString m_breadcrumbCachePath;
    int m_breadcrumbCacheWidth = -1;
    QFont m_breadcrumbCacheFont;
    bool m_breadcrumbCacheValid = false;
    bool m_firstSnapshotLoaded = false;
    bool m_autoFitApplied = false;
    bool m_userResizedColumns = false;
    int m_autoFitViewportWidth = -1;

    QWidget* m_headerBar = nullptr; // container of the navigation toolbar row
    QHBoxLayout* m_headerLayout = nullptr;
    bool m_panelActive = false;
    bool m_panelActiveKnown = false;
    QLineEdit* m_pathEdit = nullptr;
    NameFilter m_nameFilter;
    // Pattern accumulated from keystrokes on the file view; kept separately
    // from a Find-panel filter so the badge can show exactly what was typed.
    QString m_typedFilter;
    // Type-to-filter is leading-edge + coalescing: the first keystroke applies
    // at once, subsequent fast keystrokes settle on this single-shot timer.
    QTimer* m_filterDebounceTimer = nullptr; // NOLINT: Qt-parented timer
    NameFilter m_pendingNameFilter;
    bool m_hasPendingNameFilter = false;
    int m_typeFilterErrorState = -1; // -1 unstyled, 0 valid, 1 invalid
    QString m_navPreviousTypedFilter;
    QLabel* m_typeFilterBadge = nullptr;
    QWidget* m_breadcrumbBar = nullptr;
    QHBoxLayout* m_breadcrumbLayout = nullptr;
    QTableView* m_view = nullptr;
    QListView* m_listView = nullptr;
    QTreeView* m_treeListView = nullptr;
    DirectoryTreeListModel* m_treeListModel = nullptr;
    // The tree-in-list model is populated lazily: loads while another view is
    // active only set this flag instead of rebuilding hundreds of nodes.
    bool m_treeListDirty = true;
    PreviewPane* m_previewPane = nullptr;
    QSplitter* m_previewSplitter = nullptr;
    QStackedWidget* m_viewStack = nullptr;
    QComboBox* m_viewModeCombo = nullptr;
    DirectoryTree* m_tree = nullptr;
    QSplitter* m_contentSplitter = nullptr;
    FileTableModel* m_model = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_emptyStateLabel = nullptr;
    QComboBox* m_driveCombo = nullptr;
    QLabel* m_volumeLabel = nullptr; // "C: 42.99 GB free" (drive bar)
    DirectorySizeService* m_directorySizes = nullptr;
    EntryInfoService* m_entryInfos = nullptr;
    GitStatusService* m_gitStatuses = nullptr;
    QToolButton* m_filterButton = nullptr;
    bool m_flatActive = false;
    bool m_loadedFlat = false; // mode of the last committed local snapshot
    QString m_flatRoot;
    int m_modeBeforeFlat = DetailsMode;
    bool m_flatCursorToTopPending = false;
    bool m_flatAtTop = false;
    QString m_pendingSelectPath;
    // Retry timer for a pending select target that is not in the model yet
    // (deferred tree populate, watcher reload, etc.): 5 attempts, 50 ms each.
    QTimer* m_pendingSelectRetryTimer = nullptr; // NOLINT: Qt-parented timer
    int m_pendingSelectRetryCount = 0;
    // Path whose hash is awaited before copying it to the clipboard (Hash
    // column activation); cleared on algorithm changes.
    QString m_pendingHashPath;
    int m_iconPixelSize = 48;
    bool m_iconSizeUserSet = false;
    int m_fontZoom = 100;
    int m_currentViewMode = DetailsMode;
    QString m_activeColumnProfile;
    QToolButton* m_backButton = nullptr;
    QToolButton* m_forwardButton = nullptr;
    QToolButton* m_upButton = nullptr;
    QToolButton* m_refreshButton = nullptr;
    QToolButton* m_treeButton = nullptr;
    QToolButton* m_bookmarksButton = nullptr;
    QObject* m_watcher = nullptr;
    QFileSystemWatcher* m_directoryWatcher = nullptr;
    QTimer* m_reloadTimer = nullptr;
    QTimer* m_directoryPollTimer = nullptr; // NOLINT: Qt-parented timer
    quint64 m_directoryStamp = 0;           // last-write stamp of the loaded local folder
    // Path that requested the debounced reload (watcher event or poll) and
    // whether its directory stamp was already validated by the poll path.
    QString m_reloadRequestedPath;
    bool m_reloadStampPrevalidated = false;
    QStringList m_driveRoots; // cached async drive enumeration (QStorageInfo off the GUI thread)
    quint64 m_driveRequestId = 0;
    QStringList m_history;
    qsizetype m_historyPos = -1;
    QString m_currentPath;
    QString m_loadedPath; // last successfully loaded path (rollback target)
    QStringList m_navPreviousHistory;
    qsizetype m_navPreviousHistoryPos = -1;
    // Pre-navigation UI state restored by rollbackFailedNavigation():
    // the live name filter (cleared by navigate) and the Flat-view state
    // (exiting Flat is part of navigate() when leaving the flat root).
    NameFilter m_navPreviousFilter;
    bool m_navPreviousFlatActive = false;
    QString m_navPreviousFlatRoot;
    int m_navPreviousViewMode = DetailsMode;
    bool m_navInFlight = false;
    bool m_pendingToggleAfterLoad = false;
    bool m_pendingToggleAdvance = true;
    QString m_watchedPath;
    QString m_navPreviousWatchedPath; // watch restored when a navigation fails
    QString m_archivePasswordForNextOpen;
    quint64 m_loadGeneration = 0;
    CancelSource m_loadCancelSource;
    // Path of the read currently in flight (local/archive/VFS/virtual): a
    // repeated loadDirectory() for it is a no-op instead of a cancel+re-read.
    QString m_loadingPath;
    // Debounce for bursts of navigation (held arrows, fast clicks): while a
    // read is running or a debounce is pending, only the newest path is kept
    // and read after a short settle; the superseded read is cancelled.
    QTimer* m_loadDebounceTimer = nullptr; // NOLINT: Qt-parented timer
    QString m_pendingLoadPath;
    // Shell items behind the current recyclebin:// listing (selectedRecycledItems).
    QList<win::RecycledItem> m_recycledItems;
    // Free-space label cache: QStorageInfo can block on dead shares, so it is
    // never queried synchronously in the load path.
    QString m_volumeCacheRoot;
    QString m_volumeCacheText;
    QElapsedTimer m_volumeCacheTimer; // monotonic TTL clock for the label cache
    bool m_volumeCacheValid = false;
    quint64 m_volumeRequestId = 0;
    QString m_volumeRequestRoot;
    // Cooperative cancel flag for a Smart-Folder sync search running in a
    // load worker; set (and dropped) when a newer load supersedes it.
    std::shared_ptr<std::atomic<bool>> m_virtualSearchCancel;
    std::shared_ptr<ArchiveProvider> m_archiveProvider;
    QString m_archiveFile;
    std::unique_ptr<QTemporaryDir> m_archiveTempDir;
    int m_archiveTempCounter = 0;
    std::shared_ptr<win::VfsProvider> m_vfsProvider;
    QString m_vfsAuthority;
    std::unique_ptr<QTemporaryDir> m_vfsTempDir;
    int m_vfsTempCounter = 0;
};

} // namespace fc
