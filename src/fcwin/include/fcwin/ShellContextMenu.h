#pragma once

#include <QList>
#include <QPoint>
#include <QString>
#include <QStringList>

namespace fc::win {

// One user-defined item inserted into the native shell popup menu.
struct ShellContextMenuCustomItem
{
    QString label;
    bool separatorBefore = false;
};

struct ShellContextMenuOutcome
{
    bool menuShown = false;   // A popup menu was actually shown
    int customIndex = -1;     // Index into the custom items when one was picked, else -1
    // The shell "New Folder" verb was picked. It is not invoked through
    // the shell (foreign hosts cannot rely on it); the caller should
    // run its own create-folder flow instead.
    bool createFolderRequested = false;
    // Lowercase shell verb ("rename"/"cut"/"copy"/"paste"/"delete") for
    // commands FileCommander handles itself instead of invoking through
    // the shell; empty when the command was invoked normally.
    QString shellVerb;
    // The picked shell command was invoked but InvokeCommand (or the
    // dropped-id path) reported failure; the caller should surface it.
    bool invokeFailed = false;
    int failedCommand = 0;
};

// Shows the native Explorer context menu for `paths` at `screenPosition`,
// optionally with `customItems` inserted into the same popup menu (at the
// top when `insertCustomAtTop`, else appended at the bottom after a
// separator). When `paths` is empty, the background menu of `directory`
// is shown instead. `hwndOwner` must be the top-level window (void* to
// keep windows.h out of this header); its nativeEvent handler must call
// handleShellMenuMessage(). When the shell menu cannot be created at
// all (e.g. archive-internal paths), menuShown stays false so the
// caller can fall back to a menu with only the custom items.
[[nodiscard]] ShellContextMenuOutcome showShellContextMenuWithCustomItems(
    void* hwndOwner, const QPoint& screenPosition, const QStringList& paths, const QString& directory,
    const QList<ShellContextMenuCustomItem>& customItems, bool insertCustomAtTop);

// Convenience wrapper: native shell menu only.
void showShellContextMenu(void* hwndOwner, const QPoint& screenPosition, const QStringList& paths,
                          const QString& directory);

// Forwards WM_INITMENUPOPUP / WM_DRAWITEM / WM_MEASUREITEM / WM_MENUCHAR to the
// shell context menu that is currently being tracked. `message` is the MSG*.
// Returns true when the message was handled and `result` should be returned
// to Windows.
bool handleShellMenuMessage(void* message, long long* result);

} // namespace fc::win
