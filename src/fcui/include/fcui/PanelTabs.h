#pragma once

#include <QList>
#include <QWidget>

class QTabWidget;

namespace fc {

class IconService;
class PanelWidget;

// A stack of independent file panels shown as closable, movable tabs.
// Each tab owns its own history, model and snapshot.
class PanelTabs final : public QWidget
{
    Q_OBJECT

public:
    explicit PanelTabs(IconService* icons, QWidget* parent = nullptr);

    [[nodiscard]] PanelWidget* currentPanel() const;
    [[nodiscard]] QList<PanelWidget*> panels() const;

    PanelWidget* addTab(const QString& path);
    void restoreTabs(const QStringList& paths, int activeIndex);
    void resetTabs(const QStringList& paths, int activeIndex);
    [[nodiscard]] QStringList tabPaths() const;
    [[nodiscard]] int currentIndex() const;
    void navigateTo(const QString& path);
    void refreshAll();

signals:
    void currentPanelChanged(PanelWidget* panel);
    void panelAdded(PanelWidget* panel);
    void switchPanelRequested(PanelWidget* from);

private:
    void closeTab(int index);
    void updateTabTitle(PanelWidget* panel);

    IconService* m_icons = nullptr;
    QTabWidget* m_tabs = nullptr;
};

} // namespace fc
