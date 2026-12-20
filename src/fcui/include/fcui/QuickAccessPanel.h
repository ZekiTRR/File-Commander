#pragma once

#include <QPoint>
#include <QStorageInfo>
#include <QStringList>
#include <QWidget>

class QLabel;
class QPushButton;
class QShowEvent;
class QSplitter;
class QStackedWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;

namespace fc {

class DirectoryTree;
class IconService;

// Compact sidebar listing pinned folders, mounted drives, recent locations
// and the standard system folders. Emits pathRequested() when an entry is
// clicked or activated from the keyboard. Item icons come from the shared
// IconService (master-size shell icons, downscaled per zoom level) with
// standard style icons as the initial/fallback artwork.
class QuickAccessPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit QuickAccessPanel(IconService* icons = nullptr, QWidget* parent = nullptr);

    // Font/icon zoom of the Places sidebar, independent of the panels
    // (50..250 percent, persisted under view/placesFontZoom).
    void setZoomPercent(int percent);
    [[nodiscard]] int zoomPercent() const { return m_zoomPercent; }

public slots:
    void refreshPlaces();
    // Directory Opus-style tree following: syncs the embedded directory
    // tree to the active panel's directory (local paths only).
    void setActiveDirectory(const QString& path);

signals:
    void pathRequested(const QString& path);
    void emptyRecycleBinRequested();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refresh();
    // Synchronous startup populate: cheap sections only, no device/network
    // enumeration and no icon pass (those run in the deferred full refresh).
    void refreshInitial();
    void rebuildTree(bool includeDeferredWork);
    void refreshIcons();
    [[nodiscard]] int iconPixelSize() const;
    void populateQuickAccess();
    void populateCustom();
    void populatePinned();
    void populateDrives();
    void populateRecent();
    void populateSystem();
    void populateRemote();
    void populateVirtual();
    void loadWfxPlaces();
    void activateItem(QTreeWidgetItem* item);
    void showContextMenu(const QPoint& position);
    void removeBookmark(const QString& path);
    void pinFile(const QString& path);
    void unpinFile(const QString& path);
    void applyMode();
    void applyDensity();
    void addCustomPlace();
    void editCustomPlace(const QString& path);
    void removeCustomPlace(const QString& path);
    bool editCustomPlaceDialog(QString& name, QString& path);

    QTreeWidget* m_tree = nullptr;
    QLabel* m_titleLabel = nullptr;
    IconService* m_icons = nullptr;
    QStackedWidget* m_placesStack = nullptr;  // NOLINT: Qt-parented widget
    DirectoryTree* m_dirTree = nullptr;       // NOLINT: Qt-parented widget
    QSplitter* m_bothSplitter = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_modePlacesButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_modeTreeButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_modeBothButton = nullptr;   // NOLINT: Qt-parented widget
    QVBoxLayout* m_placesPageLayout = nullptr; // NOLINT: Qt-owned layout
    QVBoxLayout* m_treePageLayout = nullptr;   // NOLINT: Qt-owned layout
    QString m_activeDirectory;
    int m_zoomPercent = 100;
    QString m_appliedMode;
    bool m_placesDirty = true;
    bool m_initialRefreshPending = false;
    QTimer* m_iconRefreshTimer = nullptr; // NOLINT: Qt-parented timer
    QList<QStorageInfo> m_volumesCache;
    bool m_volumesCacheValid = false;
    QStringList m_mtpNamesCache;
    bool m_mtpCacheValid = false;
    QStringList m_wfxNamesCache;
    QStringList m_wfxPathsCache;
    bool m_wfxCacheValid = false;
    bool m_wfxLoadScheduled = false;
};

} // namespace fc
