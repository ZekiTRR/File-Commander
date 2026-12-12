#pragma once

#include <QPoint>
#include <QWidget>

class QLabel;
class QShowEvent;
class QTreeWidget;
class QTreeWidgetItem;

namespace fc {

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

signals:
    void pathRequested(const QString& path);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refresh();
    void refreshIcons();
    [[nodiscard]] int iconPixelSize() const;
    void populateQuickAccess();
    void populatePinned();
    void populateDrives();
    void populateRecent();
    void populateSystem();
    void populateRemote();
    void populateVirtual();
    void activateItem(QTreeWidgetItem* item);
    void showContextMenu(const QPoint& position);
    void removeBookmark(const QString& path);
    void pinFile(const QString& path);
    void unpinFile(const QString& path);

    QTreeWidget* m_tree = nullptr;
    QLabel* m_titleLabel = nullptr;
    IconService* m_icons = nullptr;
    int m_zoomPercent = 100;
};

} // namespace fc
