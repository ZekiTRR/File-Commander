#pragma once

#include <QString>
#include <QStringList>

#include <functional>

class QWidget;

namespace fc::lua {

// Host callbacks backing the DC / SysUtils / Dialogs / Clipbrd / LazUtf8
// Lua tables. Every callback is optional: when a std::function is empty the
// corresponding Lua function falls back to a documented default (previous
// panel -1, command execution false, ExpandVar returns its input unchanged,
// LogWrite/GoToFile become no-ops).
//
// The context is copied by value into each run's Lua registry, so the
// caller's ScriptContext only needs to stay alive for the duration of the
// executeScript() call itself.
struct ScriptContext
{
    // DC.CurrentPanel: returns the active pane index 0..3 (or -1 when
    // unknown); the setter switches the active panel and its result is
    // ignored by Lua -- DC.CurrentPanel() always returns the index that
    // was current before the switch.
    std::function<int()> currentPanelIndex;
    std::function<bool(int)> setCurrentPanel; // may be empty

    // DC.ExecuteCommand(cmd, args...): cmd is a DC-style cm_* name or an
    // FC action id; returns true on success.
    std::function<bool(const QString& command, const QStringList& arguments)> executeCommand;

    // DC.ExpandVar(text): placeholder expansion against the current panels.
    std::function<QString(const QString& text)> expandVar;

    std::function<void(const QString& text)> logWrite;

    // DC.GoToFile(path, active): navigate the (in)active panel to the
    // file's directory and select the file if possible.
    std::function<bool(const QString& path, bool activePanel)> goToFile;

    // Panel context for scripts (DC.GetPanelPath / DC.GetActivePanelPath /
    // DC.GetInactivePanelPath / DC.GetSelectedFiles / DC.GetCursorFile).
    // `activePanel` selects the active (true) or inactive (false) panel;
    // the inactive panel is the "other" panel of the host. All three are
    // optional: an empty callback yields "" (paths/cursor file) or an
    // empty list (selected files). Paths are full paths as the host
    // reports them; selectedFiles returns every selected entry of the
    // panel (full paths, files and directories alike). The host wires
    // these from its panel widgets (e.g. PanelWidget::currentPath(),
    // selectedPaths(), currentItemPath()) -- the engine itself stays
    // free of any MainWindow/PanelWidget dependency.
    //
    // Running commands from scripts: internal commander commands by name
    // go through executeCommand above (DC.ExecuteCommand, alias
    // DC.ExecuteInternalCommand); external processes go through
    // SysUtils.Execute / SysUtils.RunCommand / SysUtils.RunCommandEx /
    // SysUtils.StartProcess, which need no host callback.
    std::function<QString(bool activePanel)> panelPath;
    std::function<QStringList(bool activePanel)> selectedFiles;
    std::function<QString(bool activePanel)> cursorFile;

    // Parent for modal dialogs (script errors and Dialogs.* calls);
    // nullptr suppresses the error dialog (the error is still reported
    // through the out parameter).
    QWidget* dialogParent = nullptr;
};

// Runs the Lua script at scriptPath with a fresh lua_State on the calling
// (GUI) thread. scriptPath is read with QFile (never handed to Lua's
// ANSI fopen), so Unicode paths work. Each entry of arguments becomes a
// string argument to the script's main chunk.
//
// On success returns true. On failure returns false, stores the Lua error
// message (including a traceback for runtime errors) in *error when error
// is non-null, and shows a critical message box titled scriptPath when
// context.dialogParent is set. Nested calls (e.g. from an executeCommand
// callback) are allowed up to a total depth of 4; deeper nesting fails
// with an error instead of recursing further.
bool executeScript(const QString& scriptPath, const QStringList& arguments,
                   const ScriptContext& context, QString* error = nullptr);

} // namespace fc::lua
