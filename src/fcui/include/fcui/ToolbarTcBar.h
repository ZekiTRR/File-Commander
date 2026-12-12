#pragma once

#include "fcui/ToolbarDefinitions.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

struct TcBarImportResult
{
    QList<ToolbarDef> toolbars;
    QStringList warnings;
};

// Imports a Total Commander button bar (.BAR) into FileCommander toolbar
// definitions. The file format (and the TC cm_* -> action equivalence
// table in the .cpp) follows Double Commander's Total Commander
// integration (uTotalCommander.pas / ukastoolitemsextended.pas):
//
//   [Buttonbar]
//   Buttoncount=<n>
//   button<N>=<icon file>[,<index>]   (empty + empty cmd<N> = separator;
//                                      a plain text without path/extension
//                                      is kept as the button label instead)
//   cmd<N>=<cm_* command | program | sub-bar .BAR file>
//   param<N>=<parameters>             menu<N>=<tooltip/hint>
//   path<N>=<start path>              iconic<N>=1 for sub-bars
//   hotkey<N>= / misk<N>=<hotkey>
//
// A wincmd.ini may be passed instead of a .BAR file: its
// [Buttonbar] Buttonbar=<file> entry is then followed (with a
// DEFAULT.bar next to the ini as fallback).
//
// Sub-bars (cmd<N> pointing at another .BAR file, or iconic<N>=1) are
// imported recursively as Submenu buttons. A visited-set cycle guard
// (a bar referenced twice becomes an empty submenu the second time,
// mirroring Double Commander) and a depth cap of 10 keep cyclic or
// pathological bars from looping forever; both cases add a warning.
//
// Internal cm_* commands are mapped to FileCommander action ids through
// the equivalence table in the .cpp. FileCommander Action buttons have
// no parameter/start-path/hotkey fields, so a non-empty param<N>,
// path<N> or hotkey<N>/misk<N> on a mapped internal command is ignored
// at runtime but preserved in the button tooltip as a
// "[TC: cm_*; param: ...; path: ...; hotkey: ...]" suffix (with a
// warning), which lets exportTcBarFile() restore it. Unmapped cm_*
// commands become placeholder Program buttons whose command is
// "???: <original cm_*>" (Double Commander's convention for "no
// equivalent"), with a warning.
//
// Program buttons keep command=cmd<N> and arguments=param<N> split on
// whitespace respecting double quotes. TC placeholders inside
// parameters (%P, %T, %S, ...) are passed through unchanged (they are
// not translated to FileCommander's %p/%t/%f/%n tokens). A non-empty
// path<N> (start path) has no FileCommander equivalent; it is noted in
// the tooltip marker and a warning is added.
//
// The returned list holds a single toolbar named after the .BAR base
// name (position "top"). On failure (missing/unreadable input) the list
// is empty and warnings explains why.
[[nodiscard]] TcBarImportResult importTcBarFile(const QString& path);

// Exports the FIRST toolbar in toolbars to a Total Commander .BAR file
// at path (any further toolbars are ignored). Submenu buttons are
// written as separate files "<basename>_SubBarNN_<timestamp>.BAR" next
// to path (NN = two-digit counter starting at 01, the timestamp is the
// sortable export time shared by all sub-bars of one export) and the
// parent button gets iconic<N>=1 with cmd<N> pointing at that file.
// Separators are written as an empty button<N>. Icons are written as
// "path,index" into button<N>; mapped Action buttons without an
// explicit icon get TC's stock "wcmicons.dll,<index>" from the
// equivalence table. Action ids are mapped back to TC cm_* names
// through the same table (an unmapped id originally imported from TC
// is recovered from its "[TC: ...]" tooltip marker when present,
// otherwise the id itself is written, mirroring Double Commander).
// Placeholder Program buttons ("???: cm_*") are written back as the
// bare cm_* command. Malformed buttons (an Action without id, a
// Program without command) are skipped. The file is written as
// UTF-8 with BOM.
//
// Returns true on success. On failure returns false and, when
// errorMessage is not null, stores a human-readable reason there.
[[nodiscard]] bool exportTcBarFile(const QList<ToolbarDef>& toolbars, const QString& path,
                                   QString* errorMessage = nullptr);

// Shared cm_* <-> FileCommander action-id equivalence (used by the DC
// .toolbar converter too). Empty when there is no mapping. For export the
// preferred (first table) TC name for an action id is returned.
[[nodiscard]] QString fcActionIdForTcCommand(const QString& tcName);
[[nodiscard]] QString tcCommandForFcActionId(const QString& fcId);

}  // namespace fc
