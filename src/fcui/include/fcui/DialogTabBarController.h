#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include "fcui/DialogTabBarOverlay.h"
#include "fcwin/FileDialogMonitor.h"

namespace fc {

// Glue between fcwin's FileDialogMonitor and the Qt DialogTabBarOverlay.
// While enabled, tracks the active common file dialog, shows the overlay
// docked to its bottom edge (DPI-aware, without stealing focus) and routes
// tab clicks to FileDialogNavigator.
class DialogTabBarController final : public QObject {
    Q_OBJECT
public:
    explicit DialogTabBarController(QObject* parent = nullptr);
    ~DialogTabBarController() override;

    void setEnabled(bool enabled);
    [[nodiscard]] bool isEnabled() const;
    // Прямая синхронизация в памяти: MainWindow передаёт актуальный список вкладок.
    void setTabs(const QList<DialogTabEntry>& tabs);

private:
    void onMonitorChanged();
    void onTabActivated(const QString& path);
    void updateOverlay();
    void hideOverlay();

    win::FileDialogMonitor m_monitor;
    DialogTabBarOverlay* m_overlay = nullptr;
    QList<DialogTabEntry> m_tabs;
    bool m_enabled = false;
};

} // namespace fc
