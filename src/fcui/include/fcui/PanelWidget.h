#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

#include <memory>
#include <vector>

class QEvent;
class QResizeEvent;
class QShowEvent;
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

namespace fc {

class ArchiveProvider;
class DirectorySizeService;
class DirectoryTree;
class FileTableModel;
class IconService;

// One file panel: navigation toolbar with breadcrumbs, quick filter, optional
// directory tree, table view and status.
class PanelWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit PanelWidget(IconService* icons, QWidget* parent = nullptr);
    ~PanelWidget() override;

    [[nodiscard]] QString currentPath() const;
    [[nodiscard]] FileTableModel* model() const noexcept;
    [[nodiscard]] QStringList selectedPaths() const;
    [[nodiscard]] bool isArchivePath() const;
    void focusView();
    void saveViewState() const;
    void exportListing();
    void openArchiveEntry(const QString& virtualPath);

public slots:
    void navigateTo(const QString& path);
    void goBack();
    void goForward();
    void goUp();
    void refresh();
    void focusAddressBar();
    void selectByMask(const QString& mask);
    void invertSelection();
    void selectAll();

signals:
    void pathChanged(const QString& path, int itemCount);
    void switchPanelRequested();
    void contextMenuRequested(const QPoint& globalPosition);
    void dropRequested(const QStringList& sources, const QString& targetDirectory, bool move);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void fitNameColumn();
    // One-time smart column sizing on the first loaded directory: widths are
    // derived from the actual content on display instead of pixel widths
    // saved by a previous session at a different window size.
    void autoFitColumnsOnFirstLoad(bool force = false);
    void scheduleAutoFitColumns(bool allowForcePass);
    void showColumnVisibilityMenu(const QPoint& headerPosition);
    void navigate(const QString& path, bool recordHistory);
    void loadDirectory(const QString& path);
    void loadArchiveDirectory(const QString& path, quint64 generation);
    [[nodiscard]] QString parentOfCurrentPath() const;
    void activateIndex(const QModelIndex& index);
    void recordHistoryEntry(const QString& path);
    void recordRecentDirectory(const QString& path);
    void updateNavigationButtons();
    void updateBreadcrumbs();
    void showAddressEdit();
    void hideAddressEdit();
    void showQuickFilter();
    void hideQuickFilter();
    void showContextMenu(QAbstractItemView* view, const QPoint& viewportPosition);
    void setTreeVisible(bool visible);
    void setViewMode(int mode);
    void previewCurrent();
    void populateDrives();
    void updateDriveSelection();
    void showBookmarksMenu();
    void addBookmark();

    // Guards against reacting to our own programmatic column resizes.
    bool m_applyingColumnFit = false;
    // State of an in-progress inverted Name-column drag (see the
    // sectionResized handler): sizes are traded against the neighboring
    // column from these drag-start snapshots, never accumulated per emit.
    bool m_nameDragActive = false;
    int m_nameDragStartName = 0;
    int m_nameDragNeighbor = -1;
    int m_nameDragNeighborStart = 0;
    bool m_firstSnapshotLoaded = false;
    bool m_autoFitApplied = false;
    bool m_userResizedColumns = false;
    int m_autoFitViewportWidth = -1;

    QLineEdit* m_pathEdit = nullptr;
    QLineEdit* m_filterEdit = nullptr;
    QWidget* m_breadcrumbBar = nullptr;
    QHBoxLayout* m_breadcrumbLayout = nullptr;
    QTableView* m_view = nullptr;
    QListView* m_listView = nullptr;
    QStackedWidget* m_viewStack = nullptr;
    QComboBox* m_viewModeCombo = nullptr;
    DirectoryTree* m_tree = nullptr;
    QSplitter* m_contentSplitter = nullptr;
    FileTableModel* m_model = nullptr;
    QLabel* m_statusLabel = nullptr;
    QComboBox* m_driveCombo = nullptr;
    DirectorySizeService* m_directorySizes = nullptr;
    QToolButton* m_backButton = nullptr;
    QToolButton* m_forwardButton = nullptr;
    QToolButton* m_upButton = nullptr;
    QToolButton* m_treeButton = nullptr;
    QToolButton* m_bookmarksButton = nullptr;
    QObject* m_watcher = nullptr;
    QFileSystemWatcher* m_directoryWatcher = nullptr;
    QTimer* m_reloadTimer = nullptr;
    QStringList m_history;
    qsizetype m_historyPos = -1;
    QString m_currentPath;
    QString m_watchedPath;
    quint64 m_loadGeneration = 0;
    std::shared_ptr<ArchiveProvider> m_archiveProvider;
    QString m_archiveFile;
    std::unique_ptr<QTemporaryDir> m_archiveTempDir;
    int m_archiveTempCounter = 0;
};

} // namespace fc
