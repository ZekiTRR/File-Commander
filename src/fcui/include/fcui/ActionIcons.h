#pragma once

#include <QIcon>
#include <QString>

namespace fc::actionIcons {

// Built-in line icons for the toolbar-registry actions registered in
// MainWindow (back/forward/up/refresh/copy/move/delete/view/settings/
// duplicate/copyfiles/cutfiles/pastefiles/attributes/runas/shortcut).
// Drawn at 96px (device pixel ratio 2) with the palette text colour, so
// they follow the light/dark theme. Returns a null QIcon for unknown ids.
[[nodiscard]] QIcon iconForActionId(const QString& id);

} // namespace fc::actionIcons
