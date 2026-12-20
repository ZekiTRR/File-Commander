#pragma once

#include "fcui/ActionIcons.h"
#include "fcui/ContextMenuItems.h"
#include "fcui/ToolbarDefinitions.h"
#include "fcui/PlaceholderExpander.h"

#include <QDialog>
#include <QHash>
#include <QKeySequence>

#include <array>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <vector>
#include <functional>

class QCheckBox;
class QComboBox;
class QFontComboBox;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTimer;
class QTreeWidget;

namespace fc {

namespace win {
class MasterPasswordStore;
} // namespace win

class SettingsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit SettingsDialog(QWidget* parent = nullptr);
    ~SettingsDialog() override;

    // Toolbar-registry action ids offered in the Toolbars page button
    // editor (MainWindow passes its registered actions; without this the
    // built-in default layout ids are used).
    void setToolbarActionIds(const QStringList& ids);

    // (id, label) pairs whose icons can be overridden selectively in the
    // Toolbars page (MainWindow passes its registered toolbar actions).
    void setActionIconTargets(const QList<QPair<QString, QString>>& targets);
    void setToolbarActionCategories(const QHash<QString, QString>& categories);
    void setContextProvider(std::function<placeholders::Context()> provider);

    // The master-password vault shown in the vault section (MainWindow
    // passes its shared store; without this the process-wide
    // sharedMasterPasswordStore() from VfsCredentialsDialog.h is used).
    // Non-owning: the caller keeps the store alive.
    void setMasterPasswordStore(win::MasterPasswordStore* store);

    // Icon pack path helpers (portable storage). Files under <exeDir>/icons
    // are stored relative to the executable directory ("icons/...") so the
    // portable folder can be moved; all other paths stay absolute/clean.
    // Relative paths are always resolved against the executable directory.
    [[nodiscard]] static QString iconPackStoragePath(const QString& path);
    [[nodiscard]] static QString iconPackResolvedPath(const QString& path);

    // Icon pack application helpers: assign pack icons sequentially to the
    // buttons (separators skipped, submenu children follow their parent)
    // and clear per-button icon overrides.
    static void applyIconPackToButtons(QList<ToolbarButtonDef>& buttons, const QString& packPath, int packCount);
    static void clearIconOverridesInButtons(QList<ToolbarButtonDef>& buttons);

protected:
    // Persists the dialog geometry (arbitrary user-chosen size) to
    // Settings before closing, on both OK and Cancel paths.
    void done(int result) override;

signals:
    void settingsApplied();
    void appearancePreview();
    // Live preview of in-memory toolbar edits (not yet persisted).
    void toolbarsPreview(const QList<ToolbarDef>& defs);

private:
    void load();
    bool save();
    void exportConfig();
    void importConfig();
    void updateAccentColorUi();

    // Master password (vault) section helpers (Config page). The vault
    // store is shared with the rest of the app (see
    // setMasterPasswordStore); unlock/lock act on it immediately.
    [[nodiscard]] win::MasterPasswordStore& vaultStore() const;
    void refreshVaultUi();

    // Toolbars page helpers. Edits are in-memory until save() persists
    // them through ToolbarDefinitions::save().
    void commitToolbarSettings();
    void loadToolbarSettingsForCurrent();
    void refreshSettingsToolbarList();
    void refreshSettingsButtonList();
    [[nodiscard]] QString uniqueSettingsToolbarName(const QString& wanted) const;
    void insertSettingsButton(const ToolbarButtonDef& def);
    void editSelectedSettingsButton();
    void deleteSelectedSettingsButton();
    void duplicateSelectedSettingsButton();
    void moveSelectedSettingsButton(int direction);
    void reorderSettingsButtonsFromList(int destRow);
    void pickIconForSelectedSettingsButton();
    void clearIconForSelectedSettingsButton();
    void applyIconPackToSelectedToolbar();
    void clearIconsInSelectedToolbar();
    void refreshIconPackPreview();
    void updateIconPackTargetLabel();
    void updateSettingsButtonActions();
    [[nodiscard]] int selectedSettingsButtonIndex() const;

    // Context Menu page helpers (user-defined items merged into the
    // native shell menu; in-memory until save()).
    void refreshContextMenuList();
    bool editContextMenuItem(ContextMenuCustomItem& item);
    void addContextMenuItem();
    void editSelectedContextMenuItem();
    void deleteSelectedContextMenuItem();
    void moveSelectedContextMenuItem(int direction);

    void refreshCustomPlacesList();
    void saveCustomPlacesNow();
    bool editCustomPlaceDialog(QString& name, QString& path);

    // System Monitor page helpers. The controls write monitor/* through
    // previewSetValue(); the order list mirrors monitor/order.
    void refreshMonitorOrderList(const QStringList& order);
    void updateMonitorOrderButtons();
    void moveSelectedMonitorMetric(int direction);
    [[nodiscard]] QString monitorOrderText() const;

    // Total Commander import page helpers.
    void scanTcSettings();
    void applyTcSettings();
    void importTcUsercmd();
    // Appearance page: apply a TC color scheme (built-in or loaded file)
    // as the custom theme, or load a scheme file into the combo.
    void applyTcColorScheme();
    void loadTcColorSchemeFile();

    // Plugins page helpers (WDX/WLX/WCX/WFX live hosts).
    // Actions apply immediately on the shared PluginManager and persist
    // through fc::Settings (exe-local INI).
    void refreshPluginList();
    void updatePluginInfo();
    void addPluginFromFile();
    void installPluginFromFolder();
    // `path` is a folder containing pluginst.inf or a path to a .inf file.
    void installPluginFromPluginstInf(const QString& path);
    // `pluginKind` is a win::PluginKind value; switches the type combo and
    // selects `dllPath` in the refreshed list.
    void showPluginInList(int pluginKind, const QString& dllPath);
    void removeSelectedPlugin();
    void toggleSelectedPlugin();

    // Action Icons section helpers.
    void refreshActionIconList();
    void pickActionIcon();
    void resetActionIcon();

    struct ShortcutRow
    {
        QString id;
        QString label;
        QKeySequence defaultSequence;
        QKeySequenceEdit* edit = nullptr;
    };

    // Vertical page navigation (grouped tree + search + page stack).
    QTreeWidget* m_pagesTree = nullptr;       // NOLINT: Qt-parented widget
    QLineEdit* m_pagesSearch = nullptr;       // NOLINT: Qt-parented widget
    QStackedWidget* m_pagesStack = nullptr;   // NOLINT: Qt-parented widget

    QComboBox* m_themeCombo = nullptr;
    QFontComboBox* m_fontCombo = nullptr;
    QSpinBox* m_fontSizeSpin = nullptr;
    QPushButton* m_accentColorButton = nullptr;
    QPushButton* m_accentColorResetButton = nullptr;
    QLabel* m_accentColorPreview = nullptr;
    QString m_accentColor;

    QSpinBox* m_fontZoomSpin = nullptr;
    QCheckBox* m_synchronizeZoomCheck = nullptr;
    QPushButton* m_resetZoomButton = nullptr;

    QCheckBox* m_showHiddenCheck = nullptr;
    QCheckBox* m_confirmDeleteCheck = nullptr;
    QCheckBox* m_indexFilesCheck = nullptr;
    QCheckBox* m_countFolderSizesCheck = nullptr;
    QCheckBox* m_exactFileSizesCheck = nullptr;
    QCheckBox* m_showNavButtonsCheck = nullptr;
    QCheckBox* m_showRefreshButtonCheck = nullptr;
    QCheckBox* m_showTreeButtonCheck = nullptr;
    QCheckBox* m_smartWorkspaceCheck = nullptr;
    QCheckBox* m_thumbnailsCheck = nullptr;
    QCheckBox* m_showCommandLineCheck = nullptr;
    QCheckBox* m_verifySftpHostKeysCheck = nullptr;
    QCheckBox* m_singleInstanceCheck = nullptr;
    QCheckBox* m_minimizeToTrayCheck = nullptr;
    QCheckBox* m_explorerIntegrationCheck = nullptr;
    QCheckBox* m_dialogTabBarCheck = nullptr;
    QComboBox* m_explorerOpenModeCombo = nullptr;
    QSpinBox* m_iconSizeSpin = nullptr;
    QComboBox* m_viewModeCombo = nullptr;
    QComboBox* m_orientationCombo = nullptr;
    QComboBox* m_paneCountCombo = nullptr;
    QCheckBox* m_highlightNewItemsCheck = nullptr;
    QSpinBox* m_highlightNewMaxAgeSpin = nullptr;
    QCheckBox* m_showCenturyCheck = nullptr;    // NOLINT: Qt-parented widget
    QCheckBox* m_dirBracketsCheck = nullptr;    // NOLINT: Qt-parented widget
    QCheckBox* m_spaceMovesDownCheck = nullptr; // NOLINT: Qt-parented widget
    QSpinBox* m_historyLenSpin = nullptr;       // NOLINT: Qt-parented widget
    QCheckBox* m_statusBarCheck = nullptr;      // NOLINT: Qt-parented widget
    QCheckBox* m_tabHeaderCheck = nullptr;      // NOLINT: Qt-parented widget
    QComboBox* m_tabShapeCombo = nullptr;       // NOLINT: Qt-parented widget

    // Total Commander import page state.
    QLineEdit* m_tcIniPathEdit = nullptr;     // NOLINT: Qt-parented widget
    QLineEdit* m_tcUsercmdPathEdit = nullptr; // NOLINT: Qt-parented widget
    QTreeWidget* m_tcChangesTree = nullptr;   // NOLINT: Qt-parented widget
    QLabel* m_tcScanSummary = nullptr;        // NOLINT: Qt-parented widget
    QComboBox* m_tcSchemeCombo = nullptr;     // NOLINT: Qt-parented widget

    QCheckBox* m_searchUseIndexCheck = nullptr;

    QLineEdit* m_previewCommandEdit = nullptr;
    QLineEdit* m_editorCommandEdit = nullptr;
    QLineEdit* m_unrarPathEdit = nullptr;
    QSpinBox* m_viewerCacheSpin = nullptr;
    QCheckBox* m_viewerWordWrapCheck = nullptr; // NOLINT: Qt-parented widget
    QCheckBox* m_viewerShrinkCheck = nullptr;   // NOLINT: Qt-parented widget
    QCheckBox* m_viewerCenterCheck = nullptr;   // NOLINT: Qt-parented widget
    QSpinBox* m_viewerMarginSpin = nullptr;     // NOLINT: Qt-parented widget
    QSpinBox* m_slideshowIntervalSpin = nullptr;
    QComboBox* m_profileCombo = nullptr;
    // Master password (vault) section state (Config page).
    QCheckBox* m_vaultEnabledCheck = nullptr;
    QLineEdit* m_vaultPasswordEdit = nullptr;
    QLineEdit* m_vaultConfirmEdit = nullptr;
    QLabel* m_vaultStatusLabel = nullptr;
    QLabel* m_vaultHintLabel = nullptr;
    QPushButton* m_vaultSetChangeButton = nullptr;
    QPushButton* m_vaultUnlockButton = nullptr;
    QPushButton* m_vaultLockButton = nullptr;
    win::MasterPasswordStore* m_masterPasswordStore = nullptr; // NOLINT: non-owning, caller-owned

    QSpinBox* m_maxParallelSpin = nullptr;
    QSpinBox* m_retryCountSpin = nullptr;
    QSpinBox* m_retryDelaySpin = nullptr;
    QComboBox* m_conflictPolicyCombo = nullptr;
    QCheckBox* m_verifyAfterCopyCheck = nullptr;
    QSpinBox* m_speedLimitSpin = nullptr; // MiB/s; 0 = unlimited
    QCheckBox* m_resumeCopiesCheck = nullptr;
    QCheckBox* m_copyAclCheck = nullptr;
    QCheckBox* m_useRecycleBinCheck = nullptr; // NOLINT: Qt-parented widget

    QTableWidget* m_shortcutTable = nullptr;
    std::vector<ShortcutRow> m_shortcutRows;

    // Toolbars page state.
    QList<ToolbarDef> m_toolbars;
    bool m_toolbarConfigValid = true;
    QString m_toolbarConfigError;
    int m_currentSettingsToolbar = -1;
    bool m_loadingSettingsToolbar = false;
    QStringList m_toolbarActionIds;
    QHash<QString, QString> m_toolbarActionCategories;
    QListWidget* m_settingsToolbarList = nullptr;   // NOLINT: Qt-parented widget
    QListWidget* m_settingsButtonList = nullptr;    // NOLINT: Qt-parented widget
    QLineEdit* m_settingsButtonFilter = nullptr;    // NOLINT: Qt-parented widget
    QComboBox* m_toolbarPositionCombo = nullptr;    // NOLINT: Qt-parented widget
    QComboBox* m_toolbarIconSizeCombo = nullptr;    // NOLINT: Qt-parented widget
    QComboBox* m_toolbarButtonSizeCombo = nullptr;  // NOLINT: Qt-parented widget
    QComboBox* m_toolbarTextModeCombo = nullptr;    // NOLINT: Qt-parented widget
    QCheckBox* m_toolbarVisibleCheck = nullptr;     // NOLINT: Qt-parented widget
    QCheckBox* m_toolbarBreakBeforeCheck = nullptr; // NOLINT: Qt-parented widget
    QCheckBox* m_toolbarFlatCheck = nullptr;        // NOLINT: Qt-parented widget
    QCheckBox* m_toolbarReportErrorsCheck = nullptr; // NOLINT: Qt-parented widget
    QCheckBox* m_toolbarMovableCheck = nullptr;     // NOLINT: Qt-parented widget
    QCheckBox* m_toolbarFloatableCheck = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_deleteToolbarButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_renameToolbarButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_duplicateToolbarButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_addActionButton = nullptr;       // NOLINT: Qt-parented widget
    QPushButton* m_addProgramButton = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_addScriptButton = nullptr;       // NOLINT: Qt-parented widget
    QPushButton* m_addSeparatorButton = nullptr;    // NOLINT: Qt-parented widget
    QPushButton* m_addSubmenuButton = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_editSettingsButton = nullptr;    // NOLINT: Qt-parented widget
    QPushButton* m_deleteSettingsButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_duplicateSettingsButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_moveSettingsUpButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_moveSettingsDownButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_pickSettingsIconButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_clearSettingsIconButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_searchReplaceButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_applyIconPackButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_clearToolbarIconsButton = nullptr; // NOLINT: Qt-parented widget
    QLineEdit* m_iconPackEdit = nullptr;            // NOLINT: Qt-parented widget
    QLabel* m_iconPackCountLabel = nullptr;         // NOLINT: Qt-parented widget
    QLabel* m_iconPackTargetLabel = nullptr;        // NOLINT: Qt-parented widget
    QListWidget* m_iconPackGallery = nullptr;       // NOLINT: Qt-parented widget
    QTimer* m_iconPackRefreshTimer = nullptr;       // NOLINT: Qt-parented object
    QComboBox* m_hotPathsBarCombo = nullptr;        // NOLINT: Qt-parented widget
    QCheckBox* m_fKeyBarCheck = nullptr;            // NOLINT: Qt-parented widget

    // Context Menu page state.
    QList<ContextMenuCustomItem> m_contextMenuItems;
    QListWidget* m_contextMenuList = nullptr;       // NOLINT: Qt-parented widget
    QComboBox* m_contextMenuPositionCombo = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_editContextMenuButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_deleteContextMenuButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_moveContextUpButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_moveContextDownButton = nullptr; // NOLINT: Qt-parented widget

    // System Monitor page state.
    QComboBox* m_monitorPositionCombo = nullptr;    // NOLINT: Qt-parented widget
    QCheckBox* m_monitorCpuEnabledCheck = nullptr;  // NOLINT: Qt-parented widget
    QCheckBox* m_monitorRamEnabledCheck = nullptr;  // NOLINT: Qt-parented widget
    QCheckBox* m_monitorGpuEnabledCheck = nullptr;  // NOLINT: Qt-parented widget
    QComboBox* m_monitorCpuModeCombo = nullptr;     // NOLINT: Qt-parented widget
    QComboBox* m_monitorRamModeCombo = nullptr;     // NOLINT: Qt-parented widget
    QComboBox* m_monitorGpuModeCombo = nullptr;     // NOLINT: Qt-parented widget
    QListWidget* m_monitorOrderList = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_monitorMoveUpButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_monitorMoveDownButton = nullptr; // NOLINT: Qt-parented widget

    // Only undo writes still owned by this modeless dialog.
    struct PreviewChange
    {
        QVariant original;
        QVariant written;
    };
    QHash<QString, PreviewChange> m_previewSnapshot;
    QList<ToolbarDef> m_snapshotToolbars;
    bool m_toolbarsPreviewed = false;
    std::function<placeholders::Context()> m_contextProvider;
    bool m_previewEnabled = false;
    void recordPreview(const QString& key, const QVariant& before, const QVariant& after);
    void previewActionIcons();
    void previewSetValue(const QString& key, const QVariant& value);
    void restorePreviewSnapshot(bool notifyUi);
    void emitToolbarsPreview();

    // Places page state.
    std::array<QCheckBox*, 9> m_placeSectionChecks{};
    QComboBox* m_placesDensityCombo = nullptr;     // NOLINT: Qt-parented widget
    QSpinBox* m_placesIndentationSpin = nullptr;   // NOLINT: Qt-parented widget
    QSpinBox* m_placesRecentSpin = nullptr;        // NOLINT: Qt-parented widget
    QCheckBox* m_placesShowIconsCheck = nullptr;   // NOLINT: Qt-parented widget
    QComboBox* m_placesModeCombo = nullptr;        // NOLINT: Qt-parented widget
    QListWidget* m_customPlacesList = nullptr;     // NOLINT: Qt-parented widget
    QList<QPair<QString, QString>> m_customPlaces; // (name, path)

    // Plugins page state.
    QListWidget* m_pluginList = nullptr;        // NOLINT: Qt-parented widget
    QComboBox* m_pluginKindCombo = nullptr;     // NOLINT: Qt-parented widget
    QPushButton* m_addPluginButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_installPluginButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_removePluginButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_togglePluginButton = nullptr; // NOLINT: Qt-parented widget
    QLabel* m_pluginInfoLabel = nullptr;         // NOLINT: Qt-parented widget
    // dllPath -> description remembered from a pluginst.inf install, used
    // when the manifest lives outside the DLL folder or has another name.
    QHash<QString, QString> m_pluginDescriptions;

    // Action Icons section state.
    QList<QPair<QString, QString>> m_actionIconTargets;
    actionIcons::IconOverrides m_actionIconOverrides;
    QListWidget* m_actionIconList = nullptr;        // NOLINT: Qt-parented widget
    QPushButton* m_pickActionIconButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_resetActionIconButton = nullptr; // NOLINT: Qt-parented widget

    // Set after a successful config import: the imported INI replaces the
    // profile file on disk, but the in-memory QSettings still holds the old
    // values, so save() must not sync them back over the imported file.
    bool m_configImported = false;
};

}  // namespace fc
