#pragma once

#include "fcui/ToolbarDefinitions.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>

class QAction;
class QMainWindow;
class QMenu;
class QToolBar;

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
// Program buttons expand these placeholders in command/arguments at click
// time (single pass, unknown %x tokens are left untouched):
//   %p  active panel path            %f  first selected path (or empty)
//   %t  other panel path             %n  all selected paths
// %n is replaced inline by space-joined, double-quoted paths (embedded
// quotes escaped as \") and the result stays ONE argument -- it is meant
// for use inside one argument, not in the command itself.
class ToolbarHost final : public QObject
{
    Q_OBJECT

public:
    explicit ToolbarHost(QObject* parent = nullptr);

    // id -> action (borrowed pointers; normally MainWindow::m_toolbarActions)
    void setActions(const QHash<QString, QAction*>& actions);
    void setContextProvider(std::function<QString()> activePanelPath, std::function<QStringList()> selectedPaths,
                            std::function<QString()> otherPanelPath);

    // Icon size used for toolbars whose def has iconSize == 0 ("auto").
    void setBaseIconSize(int pixels);
    [[nodiscard]] int baseIconSize() const;

    // Removes toolbars built by earlier calls, then rebuilds from
    // toolbars.xml (or the default layout if the file does not exist).
    // A positive baseIconSize replaces the stored base size; <= 0 keeps it.
    void rebuild(QMainWindow* window, int baseIconSize = -1);
    // Same, but from explicit definitions (no file access).
    void rebuild(QMainWindow* window, const QList<ToolbarDef>& defs, int baseIconSize = -1);

private:
    void rebuildFromDefs(QMainWindow* window, const QList<ToolbarDef>& defs);
    [[nodiscard]] int effectiveIconSize(const ToolbarDef& def) const;
    [[nodiscard]] QString activePanelPath() const;
    [[nodiscard]] QString otherPanelPath() const;
    [[nodiscard]] QStringList selectedPaths() const;
    [[nodiscard]] QString expandPlaceholders(const QString& text) const;
    void launchProgram(const ToolbarButtonDef& def, bool reportErrors = false);

    // Creates one QAction for a non-separator button (owned by parent).
    [[nodiscard]] QAction* makeButtonAction(const ToolbarButtonDef& def, QObject* parent,
                                            bool reportErrors = false);
    [[nodiscard]] QMenu* makeSubmenu(const ToolbarButtonDef& def, QObject* parent);
    void populateToolbar(QToolBar* toolbar, const QList<ToolbarButtonDef>& buttons, bool reportErrors = false);
    void populateMenu(QMenu* menu, const QList<ToolbarButtonDef>& buttons);

    QHash<QString, QAction*> m_actions;  // borrowed
    std::function<QString()> m_activePanelPath;
    std::function<QStringList()> m_selectedPaths;
    std::function<QString()> m_otherPanelPath;
    QList<QPointer<QToolBar>> m_toolbars;
    QPointer<QMainWindow> m_window;
    int m_baseIconSize = 24;
};

}  // namespace fc
