#pragma once

#include "fcwin/FileOps.h"

#include <QStringList>

#include <expected>

namespace fc::win {

// Shows the Windows "Open with" dialog for the first path.
void showOpenWithDialog(void* hwndOwner, const QStringList& paths);

// Shows the shell properties dialog for the first path.
void showPropertiesDialog(void* hwndOwner, const QStringList& paths);

// Runs each path elevated through the "runas" verb (UAC prompt per path).
// Cancelling the UAC prompt returns FileOpError{1223, "User cancelled UAC"}
// immediately, without attempting the remaining paths.
[[nodiscard]] std::expected<void, FileOpError> runAsAdministrator(void* hwndOwner, const QStringList& paths);

} // namespace fc::win
