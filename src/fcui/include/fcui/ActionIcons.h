#pragma once

#include <QHash>
#include <QIcon>
#include <QString>

namespace fc::actionIcons {

// Built-in line icons for the toolbar-registry actions registered in
// MainWindow (back/forward/up/refresh/copy/move/delete/view/settings/
// duplicate/copyfiles/cutfiles/pastefiles/attributes/runas/shortcut).
// Drawn at 96px (device pixel ratio 2) with the palette text colour, so
// they follow the light/dark theme. Returns a null QIcon for unknown ids.
[[nodiscard]] QIcon iconForActionId(const QString& id);

// Per-action icon overrides chosen in Settings (pack icon or own image),
// persisted as JSON in Settings under "actions/iconOverridesV1".
struct IconOverride
{
    QString path;
    int index = 0; // zero-based index for icon libraries
};

using IconOverrides = QHash<QString, IconOverride>;

[[nodiscard]] IconOverrides loadIconOverrides();
void saveIconOverrides(const IconOverrides& overrides);

// The icon an action should actually show, in precedence order: its
// Settings override, then the TC icon pack (WCMICONS bitmaps embedded
// via scripts/build_tc_icon_pack.py), then the drawn built-in icon.
[[nodiscard]] QIcon resolvedActionIcon(const QString& id);

// Drops the cached resolved action icons, the parsed icon overrides and the
// pack-icon cache so palette/theme changes and override edits are picked up
// on the next resolvedActionIcon()/loadIconOverrides() call.
void invalidateActionIconCaches();

} // namespace fc::actionIcons
