#pragma once

#include <QColor>
#include <QList>
#include <QStringView>
#include <QWidget>

class QColor;
class QEvent;
class QLayout;
class QResizeEvent;
class QSpacerItem;
class QTabWidget;
class QToolButton;

namespace fc {

struct TabGroupDef
{
    QString name;
    QColor color;
    bool operator==(const TabGroupDef&) const = default;
};

// Per-tab state persisted in the session (the fcTabPinned / fcTabLocked /
// fcTabColor / fcTabGroup dynamic properties, plus the tab path so the
// state can be matched back to a restored tab by index/order). color is a
// hex string ("#rrggbb") or empty when unset.
struct TabSessionState
{
    QString path;
    bool pinned = false;
    bool locked = false;
    QString color;
    QString group;
    bool operator==(const TabSessionState&) const = default;
};

class IconService;
class PanelWidget;

// A stack of independent file panels shown as closable tabs. Tabs can be
// dragged to another PanelTabs widget.
class PanelTabs final : public QWidget
{
    Q_OBJECT

public:
    explicit PanelTabs(IconService* icons, QWidget* parent = nullptr);
    ~PanelTabs() override;

    [[nodiscard]] PanelWidget* currentPanel() const;
    [[nodiscard]] QList<PanelWidget*> panels() const;

    PanelWidget* addTab(const QString& path);
    void restoreTabs(const QStringList& paths, int activeIndex);
    void resetTabs(const QStringList& paths, int activeIndex);
    [[nodiscard]] QStringList tabPaths() const;
    [[nodiscard]] int currentIndex() const;
    [[nodiscard]] int tabCount() const;
    void navigateTo(const QString& path);
    void refreshAll();

    void closeTab(int index);
    // Reopens the most recently closed tab (Ctrl+digit selects tabs
    // directly). Returns false when nothing is on the closed-tab stack.
    bool reopenClosedTab();
    [[nodiscard]] bool hasClosedTabs() const;
    // Removes the tab (bypassing the pinned-close guard) and returns its
    // path for reopening elsewhere; empty when nothing was detached.
    QString detachTab(int index);

    // Pinning protects a tab from closing; locking blocks navigation in
    // its panel until unlocked. Both are shown as tab icons.
    void setTabPinned(int index, bool pinned);
    void setTabLocked(int index, bool locked);
    [[nodiscard]] bool isTabPinned(int index) const;
    [[nodiscard]] bool isTabLocked(int index) const;
    void setTabColor(int index, const QColor& color);
    [[nodiscard]] QColor tabColor(int index) const;

    // Named tab groups (Settings tabs/groupsV1): assigning a group colors
    // the tab with the group color, overriding any direct tab color.
    [[nodiscard]] static QList<TabGroupDef> tabGroups();
    static TabGroupDef addTabGroup(const QString& name, const QColor& color);
    void setTabGroup(int index, const QString& groupName);
    [[nodiscard]] QString tabGroup(int index) const;
    [[nodiscard]] QColor effectiveTabColor(int index) const;

    // Session persistence of pin/lock/color/group per tab. The apply is
    // by index and is a no-op unless the state count (and every non-empty
    // state path) matches the current tabs; it never navigates, so a
    // restored locked tab stays on its restored path.
    [[nodiscard]] QList<TabSessionState> tabSessionStates() const;
    void applyTabSessionStates(const QList<TabSessionState>& states);
    [[nodiscard]] static QString serializeTabStates(const QList<TabSessionState>& states);
    [[nodiscard]] static QList<TabSessionState> deserializeTabStates(const QStringView& text);

    // Places the "+" (new tab) button into an external parent over a
    // column of rightColumnWidth px immediately to the right of this
    // widget (0 = flush with this widget's right edge), instead of
    // reserving a column inside this widget for it. MainWindow uses
    // this for the left pane so "+" sits exactly over the
    // between-panels strip column under which the middle-bar buttons
    // are stacked; stripLayout (the strip's layout, borrowed) then
    // gets its top margin synced to the tab bar height so the first
    // strip button starts below "+". Pass parent=nullptr to restore
    // the internal reserved column.
    void setNewTabButtonExternal(QWidget* parent, int rightColumnWidth, QLayout* stripLayout = nullptr);

    // Cross-panel tab dragging support.
    void adoptTab(const QString& path, int index);
    void removeTabByPath(const QString& path);
    [[nodiscard]] QString tabPathAt(int index) const;

signals:
    void currentPanelChanged(PanelWidget* panel);
    void panelAdded(PanelWidget* panel);
    void switchPanelRequested(PanelWidget* from);
    // Emitted after detachTab() removed a tab; carries its path so the
    // owner can reopen it (e.g. in a new window).
    void detachTabRequested(const QString& path);

private:
    PanelWidget* createTab(const QString& path, int index);
    void closeTabInternal(int index, bool recordClosed);
    void updateTabTitle(PanelWidget* panel);
    void positionNewTabButton();
    void scheduleNewTabButtonPosition();

    void resizeEvent(QResizeEvent* event) override;
    bool event(QEvent* event) override;

    IconService* m_icons = nullptr;
    QTabWidget* m_tabs = nullptr;
    QStringList m_closedTabPaths;
    QToolButton* m_newTabButton = nullptr; // NOLINT: Qt-parented widget
    bool m_newTabButtonFixScheduled = false;
    bool m_newTabButtonExternal = false;
    int m_newTabButtonColumnWidth = 0; // external "+" column width (0 = flush right)
    QLayout* m_externalStripLayout = nullptr; // strip layout under the external column (borrowed)
    QSpacerItem* m_newTabSpacer = nullptr; // internal reserved column item (layout-owned)
};

} // namespace fc
