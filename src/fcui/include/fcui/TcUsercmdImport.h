#pragma once

#include "fcui/ToolbarDefinitions.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

struct TcUsercmdImportResult
{
    QList<ToolbarDef> toolbars;  // one toolbar named by toolbarName
    QStringList warnings;
    int importedCommands = 0;  // every imported entry, Action buttons included
    int importedActions = 0;   // subset of importedCommands imported as Action buttons
    int skipped = 0;           // sections that produced no button
};

// Imports Total Commander user commands (Usercmd.ini) into FileCommander
// toolbar definitions:
//
//   [em_<Name>]
//   cmd=<program | %COMMANDER_PATH%\... | cm_* command>
//   param=<arguments>        menu=<caption>      tooltip=<hint>
//   path=<start path>        startdir=<start path if path is empty>
//   button=<icon file>[,<index>]                 iconic=<flag>
//
// Every [em_*] section is imported in file order (duplicate section names
// are merged, first occurrence wins for the order). menu= becomes the button
// label, with the section name as fallback; tooltip= becomes the tooltip.
//
// cmd= starting with cm_ becomes an Action button using the shared
// cm_* -> FileCommander action-id table of ToolbarTcBar.cpp
// (fcActionIdForTcCommand()). A cm_* command without an equivalent is
// skipped with a warning. Every other cmd= becomes a Program button:
// command=cmd (a single pair of surrounding quotes is removed, the value is
// otherwise kept literally), arguments=param split on whitespace respecting
// double quotes, workingDirectory=path= or startdir=. %COMMANDER_PATH% is
// deliberately NOT rewritten: the literal path points into the Total
// Commander installation, so it is kept and one summary warning is added.
//
// button= becomes iconPath/iconIndex (a ",<index>" suffix selects an icon
// library index); a button= that references a .bar file is dropped with a
// warning because a button bar cannot be used as an icon. iconic= has no
// FileCommander equivalent and is ignored with a warning when it is set to
// a non-zero value.
//
// Program button placeholders are passed through unchanged: FileCommander
// expands %p/%t/%f/%n and the aliases %P/%T/%N, the DC letters
// f d z o e v a n p t D Z A F L R P T N and %NAME% environment variables
// (see PlaceholderExpander.h). TC-only placeholders (%S, %M, %O, %B, %C1,
// %|env|, substring fields %N:~2,5, ...) are not expanded by FileCommander
// and are reported in a warning instead of being translated. Note that a
// few letters mean something different in TC (e.g. %N is the cursor name in
// TC but the effective file list in FileCommander, and %F/%L/%R create a
// list file here).
//
// Entries with an empty cmd= are skipped with a warning. The returned list
// holds a single toolbar named toolbarName (empty toolbarName falls back to
// "TC User Commands"). On failure (empty, missing or unreadable input) the
// toolbar list is empty and warnings explains why.
[[nodiscard]] TcUsercmdImportResult
importTcUsercmdFile(const QString& iniPath, const QString& toolbarName = QStringLiteral("TC User Commands"));

}  // namespace fc
