#pragma once

#include <QPoint>
#include <QString>
#include <QStringList>

namespace fc::win {

// Shows the native Explorer context menu for `paths` at `screenPosition`.
// When `paths` is empty, the background menu of `directory` is shown instead.
// `hwndOwner` must be the top-level window (void* to keep windows.h out of
// this header); its nativeEvent handler must call handleShellMenuMessage().
void showShellContextMenu(void* hwndOwner, const QPoint& screenPosition, const QStringList& paths, const QString& directory);

// Forwards WM_INITMENUPOPUP / WM_DRAWITEM / WM_MEASUREITEM / WM_MENUCHAR to the
// shell context menu that is currently being tracked. `message` is the MSG*.
// Returns true when the message was handled and `result` should be returned
// to Windows.
bool handleShellMenuMessage(void* message, long long* result);

} // namespace fc::win
