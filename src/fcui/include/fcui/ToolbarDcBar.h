#pragma once

#include "fcui/ToolbarDefinitions.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

struct DcBarImportResult
{
    QList<ToolbarDef> toolbars;
    QStringList warnings;
};

// Imports a Double Commander toolbar file (.toolbar, or a full DC
// doublecmd.xml) into a single FileCommander toolbar definition. The DC
// layout followed here is Toolbars/MainToolbar/Row with item elements
// Command/Program/Normal/Menu/Separator/Drive (see DC's KASToolBar
// components); a bare <Row> anywhere in the document is also accepted.
//
// Command items carry a cm_* internal command: mapped through the shared
// TC/DC equivalence table (ToolbarTcBar.h) they become Action buttons with
// the DC <Param> entries as action parameters; unmapped cm_* commands
// become placeholder Program buttons ("???: <cm_*>") with a warning.
// Program items keep command/params/start-path. Menu items import
// recursively as Submenu buttons. Separator styles map 1:1
// (0=line, 1=divider/space, 2=line break; the legacy boolean form is
// accepted). Normal (icon-only) and Drive items have no FileCommander
// equivalent: Normal items are skipped with a warning, Drive items become
// placeholders. Icons written as "path,index" split into iconPath/index.
[[nodiscard]] DcBarImportResult importDcToolbarFile(const QString& path);

// Exports the FIRST toolbar to a DC .toolbar file
// (configuration/Toolbars/MainToolbar/Row). Action buttons become Command
// items via the shared equivalence table (unmapped ids are written as-is),
// placeholder Program buttons ("???: cm_*") become Command items again,
// Scripts are skipped (no DC equivalent). Returns false with a reason in
// errorMessage when there is nothing to export or the file cannot be
// written.
[[nodiscard]] bool exportDcToolbarFile(const QList<ToolbarDef>& toolbars, const QString& path,
                                       QString* errorMessage = nullptr);

} // namespace fc
