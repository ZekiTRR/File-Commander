#pragma once

#include "fccore/CancelToken.h"
#include "fcui/PlaceholderExpander.h"

#include <QHash>
#include <QList>
#include <QMainWindow>
#include <QPoint>
#include <QPointer>
#include <QStringList>

#include <array>
#include <expected>
#include <functional>

class QAction;
class QBoxLayout;
class QDockWidget;
class QIcon;
class QLabel;
class QLineEdit;
class QMenu;
class QProgressDialog;
class QListWidget;
class QSplitter;
class QSystemTrayIcon;
class QTimer;
class QToolBar;
class QToolButton;

namespace fc {

namespace lua {
struct ScriptContext;
}

class CommandLineBar;
class ColumnBrowserWidget;
class DialogTabBarController;
class FileIndex;
class FindPanel;
class IconService;
class TerminalWidget;
class OperationQueue;
struct OperationRequest;
class PanelTabs;
struct TabSessionState;
class PanelWidget;
class QuickAccessPanel;
struct ToolbarDef;
struct ToolbarButtonDef;
class SystemMonitorBar;
class ToolbarHost;
class ViewerWindow;
struct ArchiveProgress;

// Progress callback / operation types for the archive-edit runner
// (ArchiveProvider::addFiles/deleteEntries/renameEntry report ArchiveProgress
// and take a CancelToken; see fpfs/ArchiveProvider.h).
using ArchiveEditProgressCallback = std::function<void(const ArchiveProgress&)>;
using ArchiveEditOperation =
    std::function<std::expected<void, QString>(const CancelToken&, const ArchiveEditProgressCallback&)>;

namespace win {
class DirectoryChangeWatcher;
class MasterPasswordStore;
class VolumeWatcher;
class WinKeyHook;
} // namespace win

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(bool primary = true, QWidget* parent = nullptr);

    // Navigates the active panel, or the other panel when inOtherPanel. A
    // file path opens its containing folder and selects the file there.
    // pathIsFolder tells the caller that path is already known to be a
    // folder, skipping the synchronous QFileInfo stat (used by IPC / shell
    // forwarding where the launch target was already resolved).
    void openPath(const QString& path, bool inOtherPanel = false, bool pathIsFolder = false);

    // Navigates the active panel (or the other panel when inOtherPanel) to
    // folder and selects selectPath there (file or folder row). When the
    // panel already shows folder the selection is applied immediately;
    // otherwise it is queued and applied when the load finishes.
    void openPathSelecting(const QString& folder, const QString& selectPath, bool inOtherPanel = false);

    // Opens path in a new tab of the active panel, or of the other panel
    // when inOtherPanel (falls back to the active tabs, then the first pane).
    // When the folder is already open in any pane of this window the
    // existing tab/panel is activated instead of creating a duplicate.
    // selectPath, when non-empty, is selected in the opened folder; a plain
    // file path is converted to its folder plus select target unless
    // pathIsFolder says it is already a folder.
    void openPathInNewTab(const QString& path, bool inOtherPanel = false, const QString& selectPath = {},
                          bool pathIsFolder = false);

    // Brings this window to the foreground, restoring it when minimized
    // (Explorer/Win+E integration hand-off).
    void activateFromIntegration();

    // Finds an already open tab showing folder in any top-level window
    // (this one included): brings that window to the front, makes its
    // pane/tab current, selects selectPath there and focuses its view.
    // Returns false when no window shows folder (the caller then opens it).
    static bool activateExistingFolder(const QString& folder, const QString& selectPath = {});

    // Like activateExistingFolder() but returns the window that was
    // activated (nullptr when no window shows folder) so the IPC handler
    // can open additional forwarded folders in the same window.
    static MainWindow* windowShowingFolder(const QString& folder, const QString& selectPath = {});

    // Returns defs with a generated "Middle Bar" (position "middle") appended
    // when legacyToggleOn (the former behavior/showMiddleBar toggle) is set
    // and no middle-position def exists yet; otherwise returns defs unchanged.
    // The generated bar holds the TC vertical-bar actions (View/Edit/
    // Copy/Move, separator, Pack, New Folder; bookmarks/driveRoots
    // parameters are retained for signature compatibility and unused).
    // Materialization happens once; afterwards the def is a normal
    // user-editable toolbar.
    [[nodiscard]] static QList<ToolbarDef> materializeMiddleBar(const QList<ToolbarDef>& defs,
                                                                 bool legacyToggleOn,
                                                                 const QStringList& bookmarks,
                                                                 const QStringList& driveRoots);

signals:
    // Emitted when the primary window closes; main() quits the app on it
    // (quitOnLastWindowClosed is disabled because dialogs and secondary
    // windows must never quit the application).
    void primaryWindowClosed();

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    void createActions();
    void createViewMenu();
    void createOperationsDock();
    void createTerminalDock();
    void toggleTerminalDock();
    // Points the embedded terminal at the panel's local directory (no-op
    // while the terminal is not running or the panel is not local).
    void syncTerminalToPanel(PanelWidget* panel);
    void registerToolbarAction(const QString& key, QAction* action);
    // Parameterized toolbar commands (Action buttons with parameters);
    // returns false for ids it does not handle (caller triggers the action).
    bool dispatchToolbarCommand(const QString& id, const QStringList& parameters);
    bool executeLuaCommand(const QString& command, const QStringList& arguments);
    bool runLuaScript(const QString& scriptPath, const QStringList& arguments, QString* error);
    [[nodiscard]] lua::ScriptContext makeLuaScriptContext(const placeholders::Context& snapshot,
                                                         const QStringList& arguments,
                                                         QList<std::function<void()>>* progressClosers);
    bool runToolbarScript(const ToolbarButtonDef& definition, const QStringList& arguments,
                          const placeholders::Context& snapshot, QString* error);
    [[nodiscard]] QIcon toolbarActionIcon(const QString& id) const;
    void rebuildToolbar();
    void setCompactMode(bool compact);
    void zoomIn();
    void zoomOut();
    void zoomReset();
    void applyZoomStep(PanelWidget* target, int direction);
    void setFontZoomAll(int percent);
    void connectPane(PanelTabs* pane);
    void connectPanel(PanelWidget* panel);
    // Reproduces a detached tab's pin/lock/color/group/prefix/id on the
    // single tab of a freshly created secondary window (its active pane):
    // navigates that tab to the state path first if needed, then applies
    // the snapshot via PanelTabs::applyTabSessionStates.
    void applyDetachedTabState(MainWindow* target, const TabSessionState& state) const;
    void ensurePane(int index);
    void setPaneCount(int count);
    void refreshAllPanes();
    [[nodiscard]] int paneIndexOf(PanelTabs* tabs) const;
    [[nodiscard]] PanelTabs* partnerTabsOf(PanelTabs* tabs) const;
    void setActivePanel(PanelWidget* panel);
    [[nodiscard]] PanelTabs* tabsForPanel(PanelWidget* panel) const;
    [[nodiscard]] PanelWidget* otherPanel() const;
    void switchPanel(PanelWidget* from);
    // Moves keyboard focus to the next/previous visible pane (wrapping).
    void cyclePanelFocus(int direction);
    void showKeyboardShortcuts();
    void updateWindowTitle();
    // Re-places the system monitor strip according to monitor/position,
    // compact mode and whether any metric is enabled, and refreshes the
    // window-title suffix (title position).
    void applySystemMonitorPlacement();
    void updateItemCountLabel();
    void updateOperationStatus();
    // Asks for the master password once at startup and unlocks the
    // shared vault, but only for the primary window, only when the
    // vault/enabled setting is on and a vault file already exists.
    // Cancelling simply leaves the vault locked for this session.
    void unlockMasterPasswordAtStartup();
    void openSettings();
    void refreshAppearance();
    void applySettings();
    // Global live index maintenance: keeps m_liveIndex/m_liveIndexWatcher
    // pointed at the active panel's root when that root already has an
    // index DB and behavior/indexFiles is enabled. A root switch requested
    // while an update is running is remembered in m_pendingLiveIndexRoot
    // and applied from handleLiveIndexFinished().
    void updateLiveIndexForPath(const QString& path);
    void stopLiveIndex();
    void handleLiveIndexFinished();
    void restoreSession();
    void toggleSplitOrientation();
    void fixMiddleSplitter();
    // Re-evaluates the between-panels host after a ToolbarHost rebuild with
    // the given defs: visible exactly when a visible "middle" toolbar def
    // with content exists (ToolbarHost builds it into m_middleHost).
    void refreshMiddleBar(const QList<ToolbarDef>& defs);
    // One-time migration of the former behavior/showMiddleBar toggle: when
    // the legacy key is set and no middle def exists, materializes the
    // "Middle Bar" def, persists it and clears the legacy key.
    [[nodiscard]] QList<ToolbarDef> migrateLegacyMiddleBar(const QList<ToolbarDef>& defs);
    // Shows/hides the middle bar by toggling the visible flag of the
    // middle-position def(s), materializing the bar first when showing it
    // and none exists. Persists and rebuilds.
    void setMiddleBarVisible(bool visible);
    void showMiddleBarContextMenu(const QPoint& globalPos);
    [[nodiscard]] bool isMiddleBarGapPosition(const QPoint& splitterPos) const;
    [[nodiscard]] static QStringList middleBarDriveRoots();
    [[nodiscard]] bool ensureLocalPanel();

    void copySelected();
    void editSelected();
    // TC Unpack button: extract selected archive file(s) to the other panel.
    void unpackSelectedArchive();
    // TC FTP Connect/New buttons: network server dialog, then navigate.
    void openNetworkConnect();
    // Launches the configured external editor for one file (F4). False
    // when launching failed (message already shown); the caller may fall
    // back to the built-in viewer.
    bool launchExternalEditor(const QString& path, const QString& commandTemplate);
    void copyToMultipleTargets();
    void moveSelected();
    void viewSelected();
    void toggleViewer();
    void showQuickView(const QString& path);
    void closeQuickView();
    void restoreQuickViewLayout();
    void deleteSelected(bool permanent);
    void createFolder();
    void createFile();
    // Explicit-directory variants (context menu builtins on a clicked
    // folder/file act in that folder, not necessarily the panel root).
    void createFolderIn(const QString& directory);
    void createFileIn(const QString& directory);
    // ShellNew template creation (extension verb from the shell menu,
    // e.g. ".txt"): prompts for the name, copies registry template
    // content when one is registered.
    void createTemplatedFileIn(const QString& directory, const QString& extension);
    void openWithSelected();
    void showProperties();
    void renameSelected();
    void selectByMask();
    void selectByRegex();
    void invertSelection();
    void handleDrop(const QStringList& sources, const QString& targetDirectory, bool move);
    void handleDropLink(const QStringList& sources, const QString& targetDirectory);
    void enqueueCopyOrMove(const QStringList& sources, const QString& targetDirectory, bool move);
    [[nodiscard]] bool prepareCopyOrMoveConflicts(OperationRequest& request);
    void duplicateSelected();
    void createShortcutSelected();
    void changeAttributesSelected();
    void runAsAdministratorSelected();
    void copyFilesToClipboard(bool move);
    void pasteFilesFromClipboard();
    void openFindDialog();
    // Directory Opus style Find panel (Ctrl+F): bottom dock whose Name field
    // live-filters the active panel (NameFilter) and whose Find button runs
    // a recursive search with results in the embedded table.
    void createFindDock();
    void showFindPanel();
    void hideFindPanel();
    void toggleFindPanel();
    void openSearchResult(const QString& path);
    void openMultiRename();
    void createArchiveFromSelected();
    void addSelectedToCollection();
    void testSelectedArchive();
    void showArchiveProperties();
    void replaceInArchiveSelected();
    // Archive extraction (with report) and in-archive editing. These run
    // off-thread behind a cancellable progress dialog because fpfs rewrites
    // whole archives; errors come from the fpfs expected<> results.
    void extractArchiveEntries(const QStringList& sources, const QString& targetDirectory);
    void addLocalFilesToArchive(const QStringList& sources, const QString& targetDirectory, bool moveSources);
    void addFilesToCurrentArchive();
    void deleteSelectedFromArchive();
    void renameSelectedInArchive();
    void refreshArchivePanelsForFile(const QString& archiveFile);
    [[nodiscard]] ArchiveEditProgressCallback makeArchiveProgressCallback(QProgressDialog* progress);
    void runArchiveEditOperation(const QString& title, const QString& failureTitle, ArchiveEditOperation operation,
                                  std::function<void()> onSuccess);
    void openHashDialog();
    void openDiskAnalyzer();
    void openCompareDialog();
    void openDeveloperTools();
    void compareFiles();
    void undoLastOperation();
    void redoLastOperation();
    void runPanelCommand();
    // Pushes left/right panel paths + active selection into the command
    // line bar (%p/%t/%f expansions). No-op until the bar exists.
    void updateCommandLineContext();
    void wipeSelected();
    void splitSelected();
    void combineSelected();
    void showDataStreams();
    void showCommandPalette();
    void saveWorkspace();
    void loadWorkspace(const QString& name);
    [[nodiscard]] QStringList workspaceNames() const;
    void addSelectionToStaging();
    void copyStagedToOtherPanel(bool move);
    void updateStagingList();
    void copyCurrentPath();
    void copySelectedNames();
    void copySelectedNamesWithoutExtension();
    void openTerminal();
    void openTerminalIn(const QString& directory);
    void openGitBashIn(const QString& directory);
    void pastePathFromClipboard();
    void openDiskTools();
    void openSyncDialog();
    void openGitHistory();
    void gitPull();
    void gitPush();
    void runGitCommand(const QStringList& arguments, const QString& title);
    void openPerfMonitor();
    void openTreeExport();
    void createLinkSelected(int kind); // 0 symlink, 1 junction, 2 hard link
    void createSymlinkSelected();
    void createJunctionSelected();
    void createHardLinkSelected();
    void showLockingProcesses();
    void sendToSelected(const QString& sendToPath);
    void applyHotkeys();
    void openFolderIntelligence();
    void customizeToolbars();
    void showUserMenuPopup();
    [[nodiscard]] placeholders::Context placeholderContextForPanel(PanelWidget* panel,
                                                                  const QStringList& selectedPaths,
                                                                  const QString& cursorOverride = {}) const;
    void saveSmartWorkspace();
    void updateTrayIcon();
    // Applies/rolls back the Windows Explorer integration and the Win+E hook
    // from the integration/* settings. Idempotent: live preview and Cancel
    // rollback from the Settings dialog arrive via Settings::changed.
    void applyWindowsIntegrationSettings();
    void emptyRecycleBinInteractive();
    // Restores the given Recycle Bin items (parsing names) on a worker
    // thread, then refreshes every panel showing the Recycle Bin and reports
    // failures (missing original folder, access denied, ...) in a message box.
    void restoreRecycledItemsInteractive(const QStringList& parsingNames);
    // Pushes every visible pane's tabs (title, path, active) into the dialog
    // tab-bar controller; no-op until the controller exists.
    void refreshDialogTabBar();
    // Coalesces refreshDialogTabBar() calls and runs the filesystem checks
    // (isNavigableFolderPath) off the calling stack once the event loop
    // turns, so IPC/setActivePanel bursts never stat every tab synchronously.
    void refreshDialogTabBarNow();
    // --- OneCommander-style column mode (hotkey ` / shortcuts/columnMode) ---
    void toggleColumnMode(bool enabled);
    void enterColumnMode();
    void leaveColumnMode();
    void ensureColumnWidgets();
    // Closes and schedules deletion of the column-mode widgets and clears
    // their pointers (leaving m_columnModeActive / the outer layout alone).
    void disposeColumnWidgets();
    // Syncs the right-hand preview with the lower panel's current item
    // (only while the preview panel is visible; folders / empty selections
    // show the placeholder inside the panel).
    void updateColumnPreview(PanelWidget* panel, const QString& path);
    // Ctrl+Q in column mode: shows/hides the full-height right preview panel.
    void toggleColumnPreview();
    void hideColumnPreview();
    // Applies the persisted Places (Quick Access) dock width while the dock
    // is docked; savePlacesDockWidth() stores the current width when visible.
    void applyPlacesDockWidth();
    void savePlacesDockWidth();
    // Applies the persisted width of the right preview panel in column mode.
    void applyColumnPreviewWidth(bool allowDefer);
    void saveColumnPreviewWidth();
    [[nodiscard]] bool columnBrowserHasFocusOrPointer() const;
    // Resolves the panel used by openPath()/openPathSelecting(): the active
    // panel when still valid in the current layout, else the first usable
    // pane (the lower column-mode pane while the mode is active).
    [[nodiscard]] PanelWidget* fallbackNavigationPanel() const;
    [[nodiscard]] bool isValidActivePanel(PanelWidget* panel) const;
    // Activates a tab already showing folder in this window; selects
    // selectPath and focuses its view. Used by openPathInNewTab() and the
    // single-instance IPC handler to avoid duplicate tabs/windows.
    bool activateOpenFolder(const QString& folder, const QString& selectPath = {});
    // Win+E: foreground this window and open a new tab in the active pane
    // (same path choice as the pane's Ctrl+T shortcut).
    void onExplorerWinEPressed();
    void updateJumpListFromSettings();
    [[nodiscard]] QMenu* buildFileTagsMenu(const QStringList& paths, int dataOffset);
    void showFileTagsMenu(const QPoint& position, const QStringList& paths, PanelWidget* panel);
    void applyFileTagChoice(int index, const QStringList& paths, PanelWidget* panel);
    void updateCutMarks();

    IconService* m_icons = nullptr;
    OperationQueue* m_queue = nullptr;
    QSplitter* m_outerSplitter = nullptr;
    QBoxLayout* m_centralLayout = nullptr; // NOLINT: Qt-parented layout
    QWidget* m_topRule = nullptr; // 1px separator under the top toolbars (fcTopRule)
    SystemMonitorBar* m_systemMonitorBar = nullptr; // NOLINT: Qt-parented widget
    bool m_compactMode = false;
    void updateTopRuleStyle();
    // Container holding the left column plus the middle strip at its
    // trailing edge (right edge side-by-side, bottom edge stacked), so
    // the pane "+" button can sit over the strip column instead of in
    // a reserved column inside the pane.
    QWidget* m_leftContainer = nullptr;
    QBoxLayout* m_leftContainerLayout = nullptr; // NOLINT: Qt-parented layout
    QSplitter* m_leftColumn = nullptr;
    QSplitter* m_rightColumn = nullptr;
    static constexpr int kMiddleBarThickness = 32; // TC vertical-bar width
    QWidget* m_middleHost = nullptr;     // between-panels toolbar host (inside m_leftContainer)
    QBoxLayout* m_middleLayout = nullptr; // NOLINT: Qt-parented layout
    bool m_hasUserMiddleBar = false;      // last rebuild had a visible user "middle" bar
    bool m_middleBarShown = false;        // m_middleHost visibility last applied by refreshMiddleBar()
    std::array<PanelTabs*, 4> m_panes{}; // 0 = top-left, 1 = top-right, 2 = bottom-left, 3 = bottom-right
    int m_paneCount = 2;
    PanelTabs* m_activeTabs = nullptr;
    QPointer<PanelWidget> m_activePanel;
    QPointer<ViewerWindow> m_quickView; // Ctrl+Q toggle target
    // OneCommander-style column mode: a miller-column browser on top and the
    // usual tabbed panel below on the left; an optional full-height preview
    // panel on the right is toggled with Ctrl+Q. The widgets are created
    // lazily on entering the mode and deleted (deleteLater) when leaving it;
    // the actions/splitter of the normal layout stay alive and hidden.
    QAction* m_columnModeAction = nullptr;
    bool m_columnModeActive = false;
    // Visibility of the Places dock before entering column mode; restored on
    // leaving so the dock stays left-aligned only while the mode is active.
    bool m_quickAccessVisibleBeforeColumn = false;
    bool m_columnModeSyncing = false; // guards browser <-> lower panel sync
    QWidget* m_columnModeRoot = nullptr;
    QSplitter* m_columnMainSplitter = nullptr;   // left area / right preview
    QSplitter* m_columnModeSplitter = nullptr;   // browser / lower panel
    ColumnBrowserWidget* m_columnBrowser = nullptr;
    PanelTabs* m_columnTabs = nullptr; // lower pane (one tab, may open more)
    QWidget* m_columnPreviewPanel = nullptr; // right preview panel (full height)
    QPointer<ViewerWindow> m_columnPreview;
    QLabel* m_columnPreviewPlaceholder = nullptr; // inside preview panel
    bool m_columnPreviewVisible = false;
    // Last/restored width of the right preview panel (0 = not set yet; the
    // toggle then falls back to ~1/3 of the splitter width).
    int m_columnPreviewWidth = 0;
    // Active panel/tab saved on entering column mode and restored on leave.
    QPointer<PanelWidget> m_columnSavedActivePanel;
    PanelTabs* m_columnSavedActiveTabs = nullptr;
    int m_columnSavedTabIndex = -1;
    bool m_dialogTabBarRefreshScheduled = false;
    QPointer<ViewerWindow> m_viewViewer; // F3 floating viewer (toggle target)
    QPointer<ViewerWindow> m_editViewer; // F4 floating viewer (toggle target)
    // Quick view replaces the opposite column's pane(s): in 4-pane mode both
    // panes of that column are hidden and one viewer spans the column. The
    // saved widgets/sizes are restored when the viewer is toggled off.
    bool m_quickViewActive = false;
    QSplitter* m_quickViewColumn = nullptr;
    QList<PanelTabs*> m_quickViewHiddenPanes;
    QList<int> m_quickViewColumnSizes;
    QAction* m_fourPanesAction = nullptr;
    QLabel* m_itemCountLabel = nullptr;
    QToolButton* m_operationStatusButton = nullptr;
    QHash<const PanelWidget*, int> m_panelItemCounts;
    int m_failedOperationNotices = 0;
    QString m_lastFailedOperationTitle;
    bool m_operationStatusErrorStyle = false;
    QDockWidget* m_operationsDock = nullptr;
    QDockWidget* m_findDock = nullptr;
    FindPanel* m_findPanel = nullptr;
    QAction* m_findPanelAction = nullptr;
    bool m_findPanelClearing = false;
    QDockWidget* m_quickAccessDock = nullptr;
    QDockWidget* m_terminalDock = nullptr;
    TerminalWidget* m_terminalWidget = nullptr;
    QDockWidget* m_stagingDock = nullptr;
    QuickAccessPanel* m_quickAccess = nullptr;
    QPointer<win::VolumeWatcher> m_volumeWatcher;
    FileIndex* m_liveIndex = nullptr;
    win::DirectoryChangeWatcher* m_liveIndexWatcher = nullptr;
    QString m_liveIndexRoot; // root m_liveIndex is open on and being watched (empty = none)
    QString m_pendingLiveIndexRoot; // switch here once the running update finishes
    bool m_liveIndexDirtyWhileBusy = false; // changes arrived during a running update
    QTimer* m_volumeRefreshTimer = nullptr;
    QTimer* m_smartWorkspaceTimer = nullptr;
    ToolbarHost* m_toolbarHost = nullptr;
    QHash<QString, QAction*> m_hotkeyActions;
    // Non-owning pointer to the process-wide shared master-password
    // vault (sharedMasterPasswordStore() in VfsCredentialsDialog.h,
    // whose function-local static owns the storage). One instance per
    // process is deliberate: the vault file is single, and panels in
    // every window must observe the same unlocked state. The primary
    // window unlocks it at startup; Settings and the VFS credential
    // prompt consume the same instance.
    win::MasterPasswordStore* m_masterPasswordStore = nullptr;
    int m_fontZoom = 100;
    bool m_zoomSyncState = false;
    int m_wheelZoomAccum = 0;
    // Last view/iconSizePx value pushed to the panels (-1: none stored).
    // Guards applySettings() so an unrelated settings change never forces
    // the icon size onto every panel again.
    int m_lastAppliedIconSize = -1;
    QHash<QString, QAction*> m_toolbarActions;
    QListWidget* m_stagingList = nullptr;
    QStringList m_stagingPaths;
    bool m_primary = true;
    bool m_clipboardIsMove = false; // last internal Ctrl+C (false) / Ctrl+X (true)
    QStringList m_clipboardPaths;   // sources of the last internal file copy/cut
    QLineEdit* m_commandLineEdit = nullptr;
    // Visible command line under the panes; the hidden QLineEdit above is
    // only the backing store runPanelCommand() reads commands from.
    CommandLineBar* m_commandLineBar = nullptr;
    QSystemTrayIcon* m_trayIcon = nullptr;
    bool m_quitRequested = false; // bypasses minimize-to-tray on close
    // Primary-only Windows integration services (QObject children of this
    // window; their destructors release the runtime hooks).
    DialogTabBarController* m_dialogTabBarController = nullptr;
    win::WinKeyHook* m_winKeyHook = nullptr;
    bool m_integrationSettingsApplied = false;
    bool m_lastExplorerIntegrationApplied = false;
    QStringList m_commandHistory;
    int m_commandHistoryIndex = -1;
};

} // namespace fc
