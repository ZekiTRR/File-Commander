#pragma once

#include <QPoint>
#include <QWidget>

class QShowEvent;
class QTreeWidget;
class QTreeWidgetItem;

namespace fc {

// Compact sidebar listing pinned folders, mounted drives, recent locations
// and the standard system folders. Emits pathRequested() when an entry is
// clicked or activated from the keyboard.
class QuickAccessPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit QuickAccessPanel(QWidget* parent = nullptr);

signals:
    void pathRequested(const QString& path);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refresh();
    void populateQuickAccess();
    void populateDrives();
    void populateRecent();
    void populateSystem();
    void activateItem(QTreeWidgetItem* item);
    void showContextMenu(const QPoint& position);
    void removeBookmark(const QString& path);

    QTreeWidget* m_tree = nullptr;
};

} // namespace fc
