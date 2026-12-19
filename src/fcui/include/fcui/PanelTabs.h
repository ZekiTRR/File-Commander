#pragma once

#include <QColor>
#include <QList>
#include <QSet>
#include <QStringView>
#include <QWidget>

#include <functional>

class QColor;
class QEvent;
class QLayout;
class QResizeEvent;
class QShowEvent;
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
// fcTabColor / fcTabGroup / fcTabPrefix / fcTabId dynamic properties, plus
// the tab path so the state can be matched back to a restored tab by
// index/order). color is a hex string ("#rrggbb") or empty when unset.
// prefix is the free-form label shown before the folder name in the tab
// title (empty = none). id is the tab's stable identity (a QUuid without
// braces, assigned when the tab is created and preserved across close /
// reopen / detach / session restore): the per-tab color and prefix are
// mirrored in Settings under "tabs/byId/<id>/color" and
// "tabs/byId/<id>/prefix" on every change, so they survive independently
// of the index-based session snapshot above. Older serialized states
// without id/prefix simply deserialize with those fields empty.
struct TabSessionState
{
    QString path;
    bool pinned = false;
    bool locked = false;
    QString color;
    QString group;
    QString id;
    QString prefix;
    // PanelWidget::ViewMode 0..10, or -1 when absent (legacy states):
    // -1 must stay distinct from explicit Details (0).
    int viewMode = -1;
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
    // Navigates the current tab. When the current tab is locked, the
    // navigation is refused unless the LockedNavigationCallback (if any)
    // approves it, in which case the tab is unlocked first; a refusal
    // emits lockedNavigationRequested. Navigating to the path the tab
    // already shows is a no-op and never asks. Note: this guard covers
    // only navigation routed through PanelTabs::navigateTo(); gestures
    // inside the panel itself (double-clicking a folder, breadcrumbs,
    // Back/Forward, the address bar) are blocked while locked by
    // PanelWidget directly ("Tab is locked" status) and do not consult
    // the callback -- routing those through the confirmation needs a
    // hook on the PanelWidget side, which is outside this widget.
    void navigateTo(const QString& path);
    void refreshAll();
    // Refreshes only the active tab (one directory read instead of all tabs).
    void refreshActive();
    // Marks tabs as stale: a stale tab reloads once, when it next becomes
    // active. Used after file operations instead of reloading every hidden
    // tab. With includeActiveTab the current tab is marked too (a hidden pane
    // skipped the refresh and must catch up when it is shown).
    void markStale(bool includeActiveTab = false);
    // Hides/shows the tab header row while keeping the tab pages intact
    // (Total Commander's [Layout] TabHeader option).
    void setTabHeaderVisible(bool visible);

    void closeTab(int index);
    // Closes every tab except the one at index (the "close others"
    // command). Pinned tabs survive, exactly as with closeTab(); every
    // tab actually closed is recorded on the closed-tab stack, so
    // reopenClosedTab() can bring them back one by one in their original
    // order. The kept tab becomes current. Returns the number of tabs
    // closed (0 for an invalid index).
    int closeAllTabsExcept(int index);
    // closeAllTabsExcept(currentIndex()).
    int closeAllTabsExceptCurrent();
    // Reopens the most recently closed tab with its full pre-close state
    // (pin/lock/color/group/prefix and stable id), not just its path
    // (Ctrl+digit selects tabs directly). Returns false when nothing is
    // on the closed-tab stack.
    bool reopenClosedTab();
    [[nodiscard]] bool hasClosedTabs() const;
    // Duplicates the tab at index immediately after it: same path and
    // same pin/lock/color/group/prefix, but a fresh stable id (the
    // decoration is stored under the new id). Returns the new panel, or
    // nullptr for an invalid index.
    PanelWidget* duplicateTab(int index);
    // Removes the tab (bypassing the pinned-close guard) and returns its
    // path for reopening elsewhere; empty when nothing was detached.
    // See the detachTabRequested signals below for the integrator-side
    // contract (this widget only removes the tab and reports it; showing
    // the new window/pane is the owner's job).
    QString detachTab(int index);

    // Pinning protects a tab from closing; locking blocks navigation in
    // its panel until unlocked. Both are shown as tab icons.
    void setTabPinned(int index, bool pinned);
    void setTabLocked(int index, bool locked);
    [[nodiscard]] bool isTabPinned(int index) const;
    [[nodiscard]] bool isTabLocked(int index) const;
    void setTabColor(int index, const QColor& color);
    [[nodiscard]] QColor tabColor(int index) const;

    // Tab prefix: a short label rendered before the folder name in the
    // tab title ("<prefix> <folder>"). Stored trimmed; empty clears it.
    // Persisted in Settings under "tabs/byId/<id>/prefix" (see
    // TabSessionState), exactly like the tab color.
    void setTabPrefix(int index, const QString& prefix);
    [[nodiscard]] QString tabPrefix(int index) const;
    // Stable per-tab identity (see TabSessionState::id); empty when the
    // tab was created before ids existed or the index is invalid.
    [[nodiscard]] QString tabIdAt(int index) const;

    // Confirmation hook for navigation away from a locked tab, consulted
    // by navigateTo() only (see its documentation). Returning true means
    // "unlock this tab and navigate"; false (or no callback installed)
    // refuses the navigation, keeps the lock and emits
    // lockedNavigationRequested. Install with setLockedNavigationCallback;
    // pass an empty callback to restore the hard-lock behaviour.
    using LockedNavigationCallback =
        std::function<bool(int index, const QString& currentPath, const QString& requestedPath)>;
    void setLockedNavigationCallback(LockedNavigationCallback callback);
    [[nodiscard]] bool hasLockedNavigationCallback() const;

    // Named tab groups (Settings tabs/groupsV1): assigning a group colors
    // the tab with the group color, overriding any direct tab color.
    [[nodiscard]] static QList<TabGroupDef> tabGroups();
    static TabGroupDef addTabGroup(const QString& name, const QColor& color);
    void setTabGroup(int index, const QString& groupName);
    [[nodiscard]] QString tabGroup(int index) const;
    [[nodiscard]] QColor effectiveTabColor(int index) const;

    // Session persistence of pin/lock/color/group/prefix/id per tab. The
    // apply is by index and is a no-op unless the state count (and every
    // non-empty state path) matches the current tabs; it never navigates,
    // so a restored locked tab stays on its restored path. When a state
    // carries an id, the tab adopts it (and color/prefix fall back to the
    // Settings by-id store when the state has none).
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
    // Deferred "+" repositioning (also driven by the tab bar's layout
    // changes when tabs are added/removed/renamed).
    void scheduleNewTabButtonPosition();
    // Marks this pane active/inactive for tab painting: inactive-pane
    // tabs are painted gray (TC), active-pane tabs keep the blue blend.
    // Driven by MainWindow from focus changes, like PanelWidget's
    // setPanelActive.
    void setPaneActive(bool active);

    // Cross-panel tab dragging support.
    void adoptTab(const QString& path, int index);
    void removeTabByPath(const QString& path);
    [[nodiscard]] QString tabPathAt(int index) const;
    // Finds the tab showing `path`: local paths are cleaned and compared
    // case-insensitively (Windows), scheme paths ("archive://", VFS, virtual
    // folders) are compared with trailing slashes trimmed and without
    // collapsing the scheme. Lazy restored tabs report their pending path.
    // Returns the tab index or -1 when no tab shows the location.
    [[nodiscard]] int indexOfPath(const QString& path) const;
    // Makes the tab at index current (loading a lazy restored tab through
    // activatePanel). Returns false for an invalid index. When the index is
    // already current no currentPanelChanged is emitted (the panel is still
    // caught up like a tab activation).
    bool activateTab(int index);
    // Visible tab text (QTabWidget tabText); empty string for an invalid index.
    [[nodiscard]] QString tabTitleAt(int index) const;

signals:
    void currentPanelChanged(PanelWidget* panel);
    void panelAdded(PanelWidget* panel);
    void switchPanelRequested(PanelWidget* from);
    // Emitted when navigateTo() refused to leave a locked tab (no
    // callback installed, or the callback declined). Pure notification:
    // by the time this fires the navigation has already been refused;
    // use LockedNavigationCallback when a slot must decide.
    void lockedNavigationRequested(int index, const QString& currentPath, const QString& requestedPath);
    // Detach ("tear off") contract for the integrator:
    //   * Trigger: the tab context menu's "Detach to New Window" item, or
    //     a direct detachTab(index) call. Detaching requires more than
    //     one tab and bypasses the pinned-close guard (it is a move, not
    //     a close; the tab is NOT recorded on the closed-tab stack).
    //   * Effect here: the tab is removed from this PanelTabs and its
    //     panel is deleted (deferred); detachTab() returns its path.
    //   * Both signals below are emitted AFTER the removal, in this
    //     order: detachTabRequested(path), then
    //     detachTabRequestedWithState(path, state) where state is the
    //     tab's full pre-detach TabSessionState (path == the detached
    //     path; pin/lock/color/group/prefix/id as they were).
    //   * Owner's job (NOT done here): create the destination -- a new
    //     MainWindow or a host widget holding a PanelTabs with one tab at
    //     path -- show it, then optionally reproduce the decoration:
    //         tabs->applyTabSessionStates({state});   // single-tab pane
    //     (applyTabSessionStates matches by count+path, so it works for
    //     exactly that one-tab case; for a multi-tab destination apply
    //     the setters by the index of the tab created along path.)
    //   The simple path-only signal is kept for existing connections
    //   (MainWindow already opens a secondary window on it); connect to
    //   the WithState variant when the new window should inherit the
    //   tab's color/prefix/lock.
    void detachTabRequested(const QString& path);
    void detachTabRequestedWithState(const QString& path, const TabSessionState& state);
    // Emitted after the tab collection, a tab title, or the active tab
    // changed (including duplicate/detach/session restore); batched so a
    // multi-step mutation emits once at the end.
    void tabsChanged();

private:
    // loadContent=false creates the tab lazily: the path is kept pending and
    // read on first activation (restoreTabs() uses this for sessions with
    // many tabs on possibly slow paths).
    PanelWidget* createTab(const QString& path, int index, bool loadContent = true);
    // Loads a lazily created tab or reloads a stale one; no-op otherwise.
    void activatePanel(PanelWidget* panel);
    // Applies one snapshot to the tab at index (pin/lock/color/group/
    // prefix and, when restoreId is set, the stable id). Color/prefix
    // fall back to the Settings "tabs/byId/<id>/..." store when the
    // snapshot carries none. Never navigates.
    void applyStateToTab(int index, const TabSessionState& state, bool restoreId);
    void closeTabInternal(int index, bool recordClosed);
    void updateTabTitle(PanelWidget* panel);
    void positionNewTabButton();
    // tabsChanged() batching: nested mutations bump the depth so a
    // QTabWidget::currentChanged firing mid-mutation does not emit early;
    // the outermost mutation emits once when it finishes.
    void beginTabsMutation();
    void finishTabsMutation();
    void notifyTabsChanged();

    void resizeEvent(QResizeEvent* event) override;
    // Catches the current tab up when the pane becomes visible again: hidden
    // panes are only marked stale, they never reload while off screen.
    void showEvent(QShowEvent* event) override;
    // TC tab colors derived from the current palette (recomputed on
    // theme change): active tab lighter/less saturated than inactive.
    void refreshTabStyle();
    bool event(QEvent* event) override;

    IconService* m_icons = nullptr;
    QTabWidget* m_tabs = nullptr;
    bool m_paneActive = true;
    bool m_paneActiveKnown = false;
    // Tabs whose directory must be reloaded on next activation (see
    // markStale). Removed when their tab is closed/detached or activated.
    QSet<PanelWidget*> m_stalePanels;
    // restoreTabs(): insertTab makes every new tab current, which must not
    // load it - the target tab is activated once at the end.
    bool m_restoringTabs = false;

    // Closed-tab undo stack (most recent last, capped in closeTabInternal),
    // as full snapshots so reopenClosedTab() restores the decoration too.
    QList<TabSessionState> m_closedTabs;
    LockedNavigationCallback m_lockedNavigationCallback;
    QToolButton* m_newTabButton = nullptr; // NOLINT: Qt-parented widget
    bool m_newTabButtonFixScheduled = false;
    bool m_newTabButtonExternal = false;
    int m_newTabButtonColumnWidth = 0; // external "+" column width (0 = flush right)
    QLayout* m_externalStripLayout = nullptr; // strip layout under the external column (borrowed)
    int m_tabsChangeDepth = 0; // >0 while a batched tab mutation is in progress
};

} // namespace fc
