#pragma once

#include "fcui/PlaceholderExpander.h"
#include "fcui/ToolbarDefinitions.h"

#include <QHash>
#include <QByteArray>
#include <QList>
#include <QPoint>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class QAction;
class QBoxLayout;
class QMainWindow;
class QMenu;
class QToolBar;
class QVariant;
class QWidget;

namespace fc {

// Builds QToolBar(s) in a QMainWindow from ToolbarDef layouts (loaded from
// toolbars.xml, falling back to ToolbarDefinitions::defaultMainToolbar()
// when that file does not exist yet).
//
// Action buttons never reparent the registered QAction objects: each button
// gets a freshly created clone QAction (text/icon/tooltip copied) which,
// when triggered, calls trigger() on the original. Clones mirror the
// original's enabled/checked state. The clone deliberately does NOT copy
// the original's shortcut sequence (two actions with the same shortcut in
// one window would fight over it); the shortcut text is appended to the
// tooltip instead.
//
// Program buttons and parameterized actions expand placeholders in
// command/arguments/parameters at click time via the unified expander
// (fcui/PlaceholderExpander.h): legacy %p/%t/%f/%n plus the wider
// Double Commander % variables and Salamander $(...) variables.
class ToolbarHost final : public QObject
{
    Q_OBJECT

public:
    explicit ToolbarHost(QObject* parent = nullptr);

    // id -> action (borrowed pointers; normally MainWindow::m_toolbarActions)
    void setActions(const QHash<QString, QAction*>& actions);

    // Panel context for placeholder expansion (%p/%f/$(Name)/...).
    struct ContextProvider
    {
        std::function<QString()> activeDirectory;
        std::function<QStringList()> selectedPaths;
        std::function<QString()> cursorPath;
        std::function<QString()> otherDirectory;
        std::function<QStringList()> otherSelectedPaths;
        std::function<QString()> otherCursorPath;
        std::function<QString()> leftDirectory;
        std::function<QString()> rightDirectory;
        std::function<QStringList()> leftSelectedPaths;
        std::function<QStringList()> rightSelectedPaths;
        std::function<QString()> leftCursorPath;
        std::function<QString()> rightCursorPath;
    };
    void setContextProvider(ContextProvider provider);

    // Handles parameterized internal commands (Action buttons with a
    // non-empty parameters list): return true when handled; returning
    // false falls back to triggering the registered action.
    using CommandDispatcher = std::function<bool(const QString& id, const QStringList& parameters)>;
    void setCommandDispatcher(CommandDispatcher dispatcher);

    // Runs a Lua script button (path + already-expanded arguments).
    using ScriptRunner = std::function<bool(const QString& scriptPath, const QStringList& arguments,
                                            QString* error)>;
    void setScriptRunner(ScriptRunner runner);
    using ScriptButtonRunner = std::function<bool(const ToolbarButtonDef&, const QStringList&,
                                                   const placeholders::Context&, QString*)>;
    void setScriptButtonRunner(ScriptButtonRunner runner);
    void setToolbarDataDirectory(const QString& directory);

    [[nodiscard]] QList<ToolbarButtonDef> searchableButtons() const;
    // Actual definitions currently built by this host (same UIDs as the
    // buttons returned by searchableButtons() and passed to triggerButton()).
    [[nodiscard]] QList<ToolbarDef> currentDefinitions() const { return m_lastDefs; }
    bool triggerButton(const QString& uid);

    // Generated drive bar support: navigate the active panel to a drive
    // root, and handle files dropped onto a drive button.
    using DriveNavigator = std::function<bool(const QString& rootPath)>;
    using DriveDropHandler = std::function<void(const QStringList& paths, const QString& rootPath, bool move)>;
    void setDriveNavigator(DriveNavigator navigator);
    void setDriveDropHandler(DriveDropHandler handler);

    // Bars with position "middle" are placed into this host widget
    // between the panels instead of a QMainWindow toolbar area. The
    // host is kept at a fixed thickness along the panels axis (40px
    // when a middle bar is built, 0 while none is), so the strip can
    // never be dragged/restored into a wide empty column next to the
    // panels and the buttons always hug the start edge under the
    // panel tab "+" button.
    void setMiddleBarHost(QWidget* host, QBoxLayout* layout);
    void setMiddleBarHorizontal(bool horizontal); // true when panels are stacked
    // Re-orients already built middle toolbars (splitter orientation may
    // change after construction, e.g. restored session) WITHOUT rebuilding
    // anything: a full rebuild while the restored window is being shown
    // crashes QtWidgets' layout activation.
    void applyMiddleBarOrientation(bool horizontal);

    // Icon size used for toolbars whose def has iconSize == 0 ("auto").
    void setBaseIconSize(int pixels);
    [[nodiscard]] int baseIconSize() const;

    // Removes toolbars built by earlier calls, then rebuilds from
    // toolbars.xml (or the default layout if the file does not exist).
    // A positive baseIconSize replaces the stored base size; <= 0 keeps it.
    void rebuild(QMainWindow* window, int baseIconSize = -1);
    // Same, but from explicit definitions (no file access).
    void rebuild(QMainWindow* window, const QList<ToolbarDef>& defs, int baseIconSize = -1);

    // Resolves a toolbar button path (icon/program/script/working dir)
    // relative to the directory holding toolbars.xml when the relative
    // candidate exists there; portable layouts can ship their tools and
    // icons next to the executable. Absolute paths, placeholder paths
    // ('%...') and nonexistent candidates pass through unchanged (so bare
    // program names still resolve via PATH at launch time).
    [[nodiscard]] static QString resolvedToolbarPath(const QString& path);

signals:
    void definitionsChanged();

private:
    void rebuildFromDefs(QMainWindow* window, const QList<ToolbarDef>& defs);
    [[nodiscard]] int effectiveIconSize(const ToolbarDef& def) const;
    [[nodiscard]] placeholders::Context placeholderContext() const;
    [[nodiscard]] QString expandPlaceholders(const QString& text) const;
    void launchProgram(const ToolbarButtonDef& def, bool reportErrors = false,
                       const placeholders::Context* context = nullptr);
    void runScript(const ToolbarButtonDef& def, bool reportErrors = false,
                   const placeholders::Context* context = nullptr);
    bool executeButton(const ToolbarButtonDef& def, const placeholders::Context& context, bool reportErrors);
    QString targetPath(const ToolbarButtonDef& def, const placeholders::Context& context) const;
    bool targetMissing(const ToolbarButtonDef& def, const placeholders::Context& context, QString* path) const;
    bool recoverMissingTarget(const ToolbarButtonDef& def, const QString& path);
    void editButton(const QString& uid);
    void enterSubbar(const QString& uid);
    void leaveSubbar(QToolBar* toolbar);
    void scheduleRebuild();
    QList<ToolbarButtonDef>* buttonsAt(int defIndex, const QStringList& parentPath);

    // Creates one QAction for a non-separator button (owned by parent).
    [[nodiscard]] QAction* makeButtonAction(const ToolbarButtonDef& def, QObject* parent,
                                            bool reportErrors = false);
    [[nodiscard]] QMenu* makeSubmenu(const ToolbarButtonDef& def, QObject* parent);
    void applyMiddleThickness();
    void populateToolbar(QToolBar* toolbar, const QList<ToolbarButtonDef>& buttons, bool reportErrors = false);
    // Fills a dynamic-drives toolbar with one button per mounted drive
    // (navigation + drag&drop). Buttons are rebuilt from the live volume
    // list on every rebuild; the def stores no buttons for such bars.
    void populateDriveButtons(QToolBar* toolbar);
    void populateMenu(QMenu* menu, const QList<ToolbarButtonDef>& buttons);
    void showBarButtonMenu(QToolBar* toolbar, const QPoint& position);
    bool persistAndRebuild();
    bool eventFilter(QObject* watched, QEvent* event) override;
    // Generated bars from settings.
    void addHotPathsBar(QMainWindow* window, QSet<QString>& usedObjectNames, QSet<int>& edgesWithBars);
    void addFKeyBar(QMainWindow* window, QSet<QString>& usedObjectNames, QSet<int>& edgesWithBars);
    // Own context menu for the generated bars: Qt's built-in QMainWindow
    // toolbar menu only hides/shows the widget without persisting the state,
    // so the next rebuild would bring a hidden bar back. The menu writes the
    // settings key and rebuilds deferred.
    void installGeneratedBarMenu(QToolBar* bar, const QString& settingsKey,
                                 const QVariant& disabledValue, const QVariant& enabledValue,
                                 const QVariant& defaultValue);
    // Generated bars hidden by older builds (built-in menu / restoreState)
    // still have their settings key enabled; persist the hidden state so a
    // rebuild does not recreate them.
    void migrateHiddenGeneratedBars(QMainWindow* window);

    struct BarMapping
    {
        QPointer<QToolBar> toolbar;
        int defIndex = -1;
        QHash<QAction*, int> actionToButton; // action -> index into the def's buttons
        QStringList parentPath;
        int insertionEnd = 0;
    };

    QHash<QString, QAction*> m_actions;  // borrowed
    ContextProvider m_contextProvider;
    CommandDispatcher m_commandDispatcher;
    ScriptRunner m_scriptRunner;
    ScriptButtonRunner m_scriptButtonRunner;
    QString m_toolbarDataDirectory;
    DriveNavigator m_driveNavigator;
    DriveDropHandler m_driveDropHandler;
    QWidget* m_middleHost = nullptr;    // NOLINT: not owned (MainWindow widget)
    QBoxLayout* m_middleLayout = nullptr; // NOLINT: not owned
    bool m_middleHorizontal = false;
    bool m_middleShown = false; // last rebuild built a middle bar into the host
    QList<QPointer<QToolBar>> m_toolbars;
    QList<ToolbarDef> m_lastDefs;
    QList<BarMapping> m_barMappings;
    QByteArray m_buttonClipboardJson;
    QHash<int, QStringList> m_subbarPaths;
    QPointer<QWidget> m_dragWidget;
    QPoint m_dragStart;
    QString m_dragUid;
    QString m_dragToken;
    QPointer<QWidget> m_dropIndicator;
    bool m_dragActive = false;
    bool m_rebuildPending = false;
    QPointer<QMainWindow> m_window;
    int m_baseIconSize = 24;
};

}  // namespace fc
