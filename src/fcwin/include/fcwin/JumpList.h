#pragma once

#include <QStringList>

namespace fc::win {

// Explicit Application User Model ID shared by the process setup and the
// jump list, so taskbar entries attach to our windows.
inline constexpr const wchar_t* kAppUserModelId = L"FileCommander.FileCommander";

// Calls SetCurrentProcessExplicitAppUserModelID(kAppUserModelId). Must run
// before any top-level window is created. Best effort: failures are
// ignored (the jump list then simply stays unassociated).
void setExplicitAppUserModelId();

// Replaces the custom category of this app's taskbar jump list with links
// that launch the executable on each given folder ("Recent Folders"),
// and (re-)adds the user tasks "Open FileCommander" and "New Window"
// (the latter launching the executable with "-w"). Tasks are published
// even when recentFolders is empty. Only existing directories are used,
// at most 10. Best effort: returns false when COM or the jump list is
// unavailable (e.g. no taskbar).
bool updateJumpList(const QStringList& recentFolders);

} // namespace fc::win
