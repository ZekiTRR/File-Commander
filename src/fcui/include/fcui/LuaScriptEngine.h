#pragma once

#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

class QWidget;

namespace fc::lua {

enum class ScriptPanel { Source, Dest, Both };

struct ProgressCallbacks
{
    // Exceptions from callbacks are reported as Lua runtime errors. close is
    // invoked at most once, including runner cleanup after script failure.
    std::function<void(const QString&)> step;
    std::function<bool()> isCanceled;
    std::function<void()> close;
};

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

    // Host metadata; fc.args is always the canonical newline-joined argv.
    QString toolbarArguments;
    std::function<void(ScriptPanel)> refreshPanels;
    std::function<bool(const QStringList&, bool)> selectFiles;
    std::function<void(const QString&, const QString&)> notify;
    std::function<std::shared_ptr<ProgressCallbacks>(const QString&, int)> createProgress;

    // executeScript override for relative fc.* filesystem paths, fc.exec and
    // scoped loadfile/dofile/require. Empty keeps the script's directory.
    // Standard Lua io/os and legacy DC/SysUtils keep their existing semantics;
    // this never changes the process cwd or the loaded script's source name.
    QString workingDirectory;
};

// fc.fs.file_count(paths) counts existing regular files in a path array; use
// it for progress denominators when loops skip directories. fc.fs.write_text
// atomically replaces an existing target (or creates it if absent). Copy and
// move do not overwrite targets. Copy supports regular files only; directory
// move is rename-only (cross-volume directory moves are not supported). A
// canceled chunked operation raises a Lua runtime error and discards its
// partial output; scripts that check progress:is_canceled() between items,
// break, and close progress may intentionally save partial results. Already
// completed operations in a script are not rolled back. Progress close is
// idempotent and runner cleanup closes it on success or failure.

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

// Relative fc filesystem paths, loadfile/dofile and local require modules
// resolve against scriptDirectory without changing the process working directory.
bool executeInlineScript(const QString& source, const QString& sourceName,
                         const QString& scriptDirectory, const QStringList& arguments,
                         const ScriptContext& context, QString* error = nullptr);

} // namespace fc::lua
