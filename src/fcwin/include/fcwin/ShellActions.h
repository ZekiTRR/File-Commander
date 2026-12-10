#pragma once

#include <QStringList>

namespace fc::win {

// Shows the Windows "Open with" dialog for the first path.
void showOpenWithDialog(void* hwndOwner, const QStringList& paths);

// Shows the shell properties dialog for the first path.
void showPropertiesDialog(void* hwndOwner, const QStringList& paths);

} // namespace fc::win
