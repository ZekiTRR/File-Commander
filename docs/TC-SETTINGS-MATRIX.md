# Total Commander settings import matrix

Classification of every key in `Wincmd.ini` from the reference Total Commander
installation (`E:\TCPU`, 1809 keys, read-only source). The runtime importer
(`fc::TcSettingsImport`) reads the same file and applies only the MAPPED rows;
NEW-SETTING and IMPLEMENTED rows are reported as unmapped (an IMPLEMENTED option
exists in FC now, but there is still no automatic TC conversion), SKIPPED rows
are ignored.

Legend:

- **MAPPED** - imported into the given File Commander settings key.
- **NEW-SETTING** - no FC equivalent yet; the short name is the option that should be added.
- **IMPLEMENTED** - the suggested FC option now exists under the given key, but the TC
  key is still not converted automatically.
- **SKIPPED** - not imported, with one of: language/localization, TC plugin, TC internal,
  needs unsupported subsystem, history/session data, path into TC install, obsolete,
  already covered by a different FC mechanism.

## Mapped keys

| TC section | TC key | FC key |
| --- | --- | --- |
| AllResolutions | FontName | `appearance/fontFamily` |
| AllResolutions | FontSize | `appearance/fontSize` |
| Configuration | DarkMode | `appearance/theme` |
| Colors | RedirectSection | `appearance/theme='custom' + appearance/customPaletteV1` |
| Configuration | GetDirSize | `behavior/countFolderSizes` |
| Layout | CmdLine | `behavior/showCommandLine` |
| Configuration | ShowHiddenSystem | `behavior/showHidden` |
| Configuration | onlyonce | `behavior/singleInstance` |
| Configuration | Savepanels | `behavior/smartWorkspaceRestore` |
| Configuration | Editor | `editor/command` |
| Configuration | PanelsVertical | `layout/orientation` |
| Layout | StatusBar | `layout/statusBar` |
| Layout | TabHeader | `layout/tabHeader` |
| Confirmation | OverwriteFiles | `operations/defaultConflictPolicy` |
| Configuration | UseTrash | `operations/useRecycleBin` |
| Configuration | DirBrackets | `panels/dirBrackets` |
| Configuration | HistoryLen | `panels/historyLen` |
| Configuration | ShowCentury | `panels/showCentury` |
| Configuration | SpaceMovesDown | `panels/spaceMovesDown` |
| Configuration | Viewer | `preview/command` |
| Layout | KeyButtons | `toolbars/fKeyBar` (visibility source of truth) |
| Lister | CenterBitmap | `viewer/centerImage` |
| Lister | ShrinkBitmap | `viewer/shrinkToFit` |
| Lister | Wrap | `viewer/wordWrap` |

## Mapping notes

- `PanelsVertical` is TC's "panels stacked" switch: 1 means one panel above the
  other, so it becomes `Qt::Vertical`; 0 becomes `Qt::Horizontal` (side by side).
- `ShowHiddenSystem` is a bit mask in TC (1 = hidden files, 2 = system files).
  FC has a single `behavior/showHidden` switch, so any non-zero value enables it.
- `DarkMode` is 0 = light, 1 = dark, 2 = follow Windows; FC stores the strings
  `light`, `dark` and `system` in `appearance/theme`.
- `onlyonce`, `Savepanels` and `GetDirSize` are the closest equivalents rather than
  exact twins: TC's "only once" is FC's single-instance mode, TC's
  Savepanels(+Savepath) restores the panel workspace, and GetDirSize controls
  background folder-size calculation (`behavior/countFolderSizes`).
- `OverwriteFiles=1` (ask before overwriting) maps to the conflict policy `ask`;
  0 maps to `overwrite`.
- `Editor`/`Viewer` map to `editor/command` and `preview/command` only when the
  configured path is outside the TC installation. In this installation both point
  into `E:\TCPU` via `%COMMANDER_PATH%`, so the scan skips them with a warning
  instead of writing a TC-internal tool path into FC. `%COMMANDER_PATH%` is never
  expanded into an FC setting.
- `[AllResolutions] FontName/FontSize` is TC's fallback panel font for displays
  without a resolution-specific section; those sections are skipped, so the
  fallback is the only stable font source. Sizes are clamped to FC's 6..24 pt range.
- `[Layout] CmdLine`, `KeyButtons`, `StatusBar` and `TabHeader` map
  directly to the command line, F-key bar, status bar and tab header toggles.
  `toolbars/fKeyBar` is the single source of truth for the bottom F-key bar
  visibility: hiding/showing the bar from its own context menu writes the same
  key, and a bar hidden through the old built-in toolbar menu is migrated back
  into the key on the next toolbar rebuild. `toolbars/hotPathsBar` (`off`/`top`)
  works the same way for the Hot Paths (bookmarks) bar.
  `DriveBar1` is no longer imported: the drive bar is a toolbar definition now,
  edited in the toolbar dialogs.
- `UseTrash`, `SpaceMovesDown`, `DirBrackets`, `ShowCentury` and `HistoryLen` map to
  `operations/useRecycleBin`, `panels/spaceMovesDown`, `panels/dirBrackets`,
  `panels/showCentury` and `panels/historyLen` (clamped to FC's 5..500 range).
- `[Lister] Wrap`, `ShrinkBitmap` and `CenterBitmap` map to `viewer/wordWrap`,
  `viewer/shrinkToFit` and `viewer/centerImage`.
- `[Colors] RedirectSection` is converted with `fc::TcColorScheme`: `appearance/theme`
  becomes `custom` and the palette is stored as JSON in `appearance/customPaletteV1`.
  `[ColorsDark]` is not imported separately (it normally redirects to the same scheme).
- Every other TC key is deliberately not imported; the matrix below gives the
  reason per key.

## Full key matrix

### 1024x600 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1024x768 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| MenuChangeDX | SKIPPED | TC internal |
| MenuChangeDY | SKIPPED | TC internal |
| MenuChangeMax | SKIPPED | TC internal |
| MenuChangeX | SKIPPED | TC internal |
| MenuChangeY | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1088x612 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1152x864 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1280x1024 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| CmdSelDX | SKIPPED | TC internal |
| CmdSelDY | SKIPPED | TC internal |
| CmdSelMax | SKIPPED | TC internal |
| CmdSelX | SKIPPED | TC internal |
| CmdSelY | SKIPPED | TC internal |
| CompareDX | SKIPPED | TC internal |
| CompareDY | SKIPPED | TC internal |
| CompareDivider | SKIPPED | TC internal |
| CompareMax | SKIPPED | TC internal |
| CompareX | SKIPPED | TC internal |
| CompareY | SKIPPED | TC internal |
| ConnectDX | SKIPPED | TC internal |
| ConnectDY | SKIPPED | TC internal |
| ConnectMax | SKIPPED | TC internal |
| ConnectX | SKIPPED | TC internal |
| ConnectY | SKIPPED | TC internal |
| CustColumnDX | SKIPPED | TC internal |
| CustColumnDY | SKIPPED | TC internal |
| CustColumnMax | SKIPPED | TC internal |
| CustColumnX | SKIPPED | TC internal |
| CustColumnY | SKIPPED | TC internal |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| DriveSelDX | SKIPPED | TC internal |
| DriveSelDY | SKIPPED | TC internal |
| DriveSelMax | SKIPPED | TC internal |
| DriveSelX | SKIPPED | TC internal |
| DriveSelY | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Iconsize32 | SKIPPED | TC internal |
| MenuChangeDX | SKIPPED | TC internal |
| MenuChangeDY | SKIPPED | TC internal |
| MenuChangeMax | SKIPPED | TC internal |
| MenuChangeX | SKIPPED | TC internal |
| MenuChangeY | SKIPPED | TC internal |
| RenameDX | SKIPPED | TC internal |
| RenameDY | SKIPPED | TC internal |
| RenameMax | SKIPPED | TC internal |
| RenameTabs | SKIPPED | TC internal |
| RenameX | SKIPPED | TC internal |
| RenameY | SKIPPED | TC internal |
| SearchDX | SKIPPED | TC internal |
| SearchDY | SKIPPED | TC internal |
| SearchMax | SKIPPED | TC internal |
| SearchX | SKIPPED | TC internal |
| SearchY | SKIPPED | TC internal |
| SyncDX | SKIPPED | TC internal |
| SyncDY | SKIPPED | TC internal |
| SyncMax | SKIPPED | TC internal |
| SyncTabs | SKIPPED | TC internal |
| SyncX | SKIPPED | TC internal |
| SyncY | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| TreeDlgDX | SKIPPED | TC internal |
| TreeDlgDY | SKIPPED | TC internal |
| TreeDlgMax | SKIPPED | TC internal |
| TreeDlgX | SKIPPED | TC internal |
| TreeDlgY | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 1280x720 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1280x768 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1280x800 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1280x960 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1360x768 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1366x768 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 1400x1050 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1440x900 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 1600x1024 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 1600x1200 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 1600x900 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 1680x1050 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 1920x1080 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| CmdSelDX | SKIPPED | TC internal |
| CmdSelDY | SKIPPED | TC internal |
| CmdSelMax | SKIPPED | TC internal |
| CmdSelX | SKIPPED | TC internal |
| CmdSelY | SKIPPED | TC internal |
| ConnectDX | SKIPPED | TC internal |
| ConnectDY | SKIPPED | TC internal |
| ConnectMax | SKIPPED | TC internal |
| ConnectX | SKIPPED | TC internal |
| ConnectY | SKIPPED | TC internal |
| CustColumnDX | SKIPPED | TC internal |
| CustColumnDY | SKIPPED | TC internal |
| CustColumnMax | SKIPPED | TC internal |
| CustColumnX | SKIPPED | TC internal |
| CustColumnY | SKIPPED | TC internal |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| DriveSelDX | SKIPPED | TC internal |
| DriveSelDY | SKIPPED | TC internal |
| DriveSelMax | SKIPPED | TC internal |
| DriveSelX | SKIPPED | TC internal |
| DriveSelY | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| MenuChangeDX | SKIPPED | TC internal |
| MenuChangeDY | SKIPPED | TC internal |
| MenuChangeMax | SKIPPED | TC internal |
| MenuChangeX | SKIPPED | TC internal |
| MenuChangeY | SKIPPED | TC internal |
| PrintDX | SKIPPED | TC internal |
| PrintDY | SKIPPED | TC internal |
| PrintMax | SKIPPED | TC internal |
| PrintX | SKIPPED | TC internal |
| PrintY | SKIPPED | TC internal |
| RenameDX | SKIPPED | TC internal |
| RenameDY | SKIPPED | TC internal |
| RenameMax | SKIPPED | TC internal |
| RenameTabs | SKIPPED | TC internal |
| RenameX | SKIPPED | TC internal |
| RenameY | SKIPPED | TC internal |
| SearchDX | SKIPPED | TC internal |
| SearchDY | SKIPPED | TC internal |
| SearchMax | SKIPPED | TC internal |
| SearchX | SKIPPED | TC internal |
| SearchY | SKIPPED | TC internal |
| SyncDX | SKIPPED | TC internal |
| SyncDY | SKIPPED | TC internal |
| SyncMax | SKIPPED | TC internal |
| SyncTabs | SKIPPED | TC internal |
| SyncX | SKIPPED | TC internal |
| SyncY | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| TreeDlgDX | SKIPPED | TC internal |
| TreeDlgDY | SKIPPED | TC internal |
| TreeDlgMax | SKIPPED | TC internal |
| TreeDlgX | SKIPPED | TC internal |
| TreeDlgY | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |
| FontCharsetDialog | SKIPPED | TC internal |

### 1920x1200 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| CmdSelDX | SKIPPED | TC internal |
| CmdSelDY | SKIPPED | TC internal |
| CmdSelMax | SKIPPED | TC internal |
| CmdSelX | SKIPPED | TC internal |
| CmdSelY | SKIPPED | TC internal |
| CompareDX | SKIPPED | TC internal |
| CompareDY | SKIPPED | TC internal |
| CompareDivider | SKIPPED | TC internal |
| CompareMax | SKIPPED | TC internal |
| CompareX | SKIPPED | TC internal |
| CompareY | SKIPPED | TC internal |
| ConnectDX | SKIPPED | TC internal |
| ConnectDY | SKIPPED | TC internal |
| ConnectMax | SKIPPED | TC internal |
| ConnectX | SKIPPED | TC internal |
| ConnectY | SKIPPED | TC internal |
| CustColumnDX | SKIPPED | TC internal |
| CustColumnDY | SKIPPED | TC internal |
| CustColumnMax | SKIPPED | TC internal |
| CustColumnX | SKIPPED | TC internal |
| CustColumnY | SKIPPED | TC internal |
| Divider | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| DriveSelDX | SKIPPED | TC internal |
| DriveSelDY | SKIPPED | TC internal |
| DriveSelMax | SKIPPED | TC internal |
| DriveSelX | SKIPPED | TC internal |
| DriveSelY | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeTip | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| IconsInMenus_96 | SKIPPED | TC internal |
| Iconsize32 | SKIPPED | TC internal |
| MenuChangeDX | SKIPPED | TC internal |
| MenuChangeDY | SKIPPED | TC internal |
| MenuChangeMax | SKIPPED | TC internal |
| MenuChangeX | SKIPPED | TC internal |
| MenuChangeY | SKIPPED | TC internal |
| PluginSelDX | SKIPPED | TC internal |
| PluginSelDY | SKIPPED | TC internal |
| PluginSelMax | SKIPPED | TC internal |
| PluginSelX | SKIPPED | TC internal |
| PluginSelY | SKIPPED | TC internal |
| PrintDX | SKIPPED | TC internal |
| PrintDY | SKIPPED | TC internal |
| PrintMax | SKIPPED | TC internal |
| PrintX | SKIPPED | TC internal |
| PrintY | SKIPPED | TC internal |
| RenameDX | SKIPPED | TC internal |
| RenameDY | SKIPPED | TC internal |
| RenameMax | SKIPPED | TC internal |
| RenameTabs | SKIPPED | TC internal |
| RenameX | SKIPPED | TC internal |
| RenameY | SKIPPED | TC internal |
| SearchDX | SKIPPED | TC internal |
| SearchDY | SKIPPED | TC internal |
| SearchMax | SKIPPED | TC internal |
| SearchX | SKIPPED | TC internal |
| SearchY | SKIPPED | TC internal |
| SyncDX | SKIPPED | TC internal |
| SyncDY | SKIPPED | TC internal |
| SyncMax | SKIPPED | TC internal |
| SyncTabs | SKIPPED | TC internal |
| SyncX | SKIPPED | TC internal |
| SyncY | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| TreeDlgDX | SKIPPED | TC internal |
| TreeDlgDY | SKIPPED | TC internal |
| TreeDlgMax | SKIPPED | TC internal |
| TreeDlgX | SKIPPED | TC internal |
| TreeDlgY | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |

### 2048x1152 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 2048x1536 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 2560x1600 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 2560x2048 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 800x600 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| SearchDX | SKIPPED | TC internal |
| SearchDY | SKIPPED | TC internal |
| SearchMax | SKIPPED | TC internal |
| SearchX | SKIPPED | TC internal |
| SearchY | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### 960x600 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |

### AllResolutions

| Key | Classification | Detail |
| --- | --- | --- |
| FontCharset | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontName | MAPPED | appearance/fontFamily |
| FontNameDialog | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontSize | MAPPED | appearance/fontSize |
| FontSizeWindow | SKIPPED | TC internal |
| FontWeight | NEW-SETTING | appearance/fontWeight |
| FontWeightWindow | SKIPPED | TC internal |
| FontCharsetDialog | SKIPPED | TC internal |

### Associations

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | path into TC install |

### Buttonbar

| Key | Classification | Detail |
| --- | --- | --- |
| Buttonbar | SKIPPED | path into TC install |
| Buttonheight | NEW-SETTING | toolbars/buttonheight |
| Buttonheight96 | SKIPPED | TC internal |
| DefaultDpi | SKIPPED | TC internal |
| FlatIcons | NEW-SETTING | toolbars/flatIcons |
| IconDll_Alternativ.bar | SKIPPED | TC internal |
| IconDll_Default.bar | SKIPPED | TC internal |
| IconDll_Help.bar | SKIPPED | TC internal |
| IconDll_ICQ.bar | SKIPPED | TC internal |
| IconDll_Kremlin.bar | SKIPPED | TC internal |
| IconDll_Monitoring.bar | SKIPPED | TC internal |
| IconDll_Net.bar | SKIPPED | TC internal |
| IconDll_NirsoftNet.bar | SKIPPED | TC internal |
| IconDll_PEcommand.bar | SKIPPED | TC internal |
| IconDll_PEprogramm.bar | SKIPPED | TC internal |
| IconDll_PEprogramm2.bar | SKIPPED | TC internal |
| IconDll_PEprogramm3.bar | SKIPPED | TC internal |
| IconDll_Putty.bar | SKIPPED | TC internal |
| IconDll_RDP.bar | SKIPPED | TC internal |
| IconDll_Scan.bar | SKIPPED | TC internal |
| IconDll_Search.bar | SKIPPED | TC internal |
| IconDll_SoftMaker.bar | SKIPPED | TC internal |
| IconDll_TA_TCIMG.bar | SKIPPED | TC internal |
| IconDll_TCmenu.bar | SKIPPED | TC internal |
| IconDll_TeamViewer.bar | SKIPPED | TC internal |
| IconDll_Tweaker.bar | SKIPPED | TC internal |
| IconDll_UninstallOffice.bar | SKIPPED | TC internal |
| IconDll_YdalennoeYpravlenie.bar | SKIPPED | TC internal |
| IconDll_antivirus.bar | SKIPPED | TC internal |
| IconDll_arc.bar | SKIPPED | TC internal |
| IconDll_arhiv.bar | SKIPPED | TC internal |
| IconDll_audio.bar | SKIPPED | TC internal |
| IconDll_calc.bar | SKIPPED | TC internal |
| IconDll_cd.bar | SKIPPED | TC internal |
| IconDll_cleaner.bar | SKIPPED | TC internal |
| IconDll_driver.bar | SKIPPED | TC internal |
| IconDll_error.bar | SKIPPED | TC internal |
| IconDll_favorit.bar | SKIPPED | TC internal |
| IconDll_hack.bar | SKIPPED | TC internal |
| IconDll_i.bar | SKIPPED | TC internal |
| IconDll_instrum.bar | SKIPPED | TC internal |
| IconDll_key.bar | SKIPPED | TC internal |
| IconDll_lnk.bar | SKIPPED | TC internal |
| IconDll_plan.bar | SKIPPED | TC internal |
| IconDll_poisk.bar | SKIPPED | TC internal |
| IconDll_radmin.bar | SKIPPED | TC internal |
| IconDll_raspak.bar | SKIPPED | TC internal |
| IconDll_reestr.bar | SKIPPED | TC internal |
| IconDll_removeantivir.bar | SKIPPED | TC internal |
| IconDll_shell.bar | SKIPPED | TC internal |
| IconDll_tc.bar | SKIPPED | TC internal |
| IconDll_tvradio.bar | SKIPPED | TC internal |
| IconDll_tvradio2.bar | SKIPPED | TC internal |
| IconDll_tweak.bar | SKIPPED | TC internal |
| IconDll_uninstall.bar | SKIPPED | TC internal |
| IconDll_vertical.bar | SKIPPED | TC internal |
| IconDll_video.bar | SKIPPED | TC internal |
| IconDll_virtualbox.bar | SKIPPED | TC internal |
| IconDll_virtualp.bar | SKIPPED | TC internal |
| IconDll_webinst.bar | SKIPPED | TC internal |
| IconDll_youtube.bar | SKIPPED | TC internal |
| SmallIconSize | NEW-SETTING | toolbars/smallIconSize |
| SmallIconSize96 | SKIPPED | TC internal |
| SmallIcons | NEW-SETTING | toolbars/smallIcons |
| XPstyle | SKIPPED | obsolete |
| Buttonheight120 | SKIPPED | TC internal |

### ButtonbarCache

| Key | Classification | Detail |
| --- | --- | --- |
| IconDll_Alternativ.bar | SKIPPED | TC internal |
| IconDll_Default.bar | SKIPPED | TC internal |
| IconDll_Help.bar | SKIPPED | TC internal |
| IconDll_ICQ.bar | SKIPPED | TC internal |
| IconDll_Kitty.bar | SKIPPED | TC internal |
| IconDll_Kremlin.bar | SKIPPED | TC internal |
| IconDll_Monitoring.bar | SKIPPED | TC internal |
| IconDll_Net.bar | SKIPPED | TC internal |
| IconDll_NetVoice.bar | SKIPPED | TC internal |
| IconDll_NirsoftNet.bar | SKIPPED | TC internal |
| IconDll_PEcommand.bar | SKIPPED | TC internal |
| IconDll_PEprogramm.bar | SKIPPED | TC internal |
| IconDll_PEprogramm2.bar | SKIPPED | TC internal |
| IconDll_PEprogramm3.bar | SKIPPED | TC internal |
| IconDll_Putty.bar | SKIPPED | TC internal |
| IconDll_RDP.bar | SKIPPED | TC internal |
| IconDll_Scan.bar | SKIPPED | TC internal |
| IconDll_Search.bar | SKIPPED | TC internal |
| IconDll_SoftMaker.bar | SKIPPED | TC internal |
| IconDll_TA_TCIMG.bar | SKIPPED | TC internal |
| IconDll_TCmenu.bar | SKIPPED | TC internal |
| IconDll_TeamViewer.bar | SKIPPED | TC internal |
| IconDll_Tweaker.bar | SKIPPED | TC internal |
| IconDll_USB.bar | SKIPPED | TC internal |
| IconDll_UninstallOffice.bar | SKIPPED | TC internal |
| IconDll_VirtualPanel.bar | SKIPPED | TC internal |
| IconDll_YdalennoeYpravlenie.bar | SKIPPED | TC internal |
| IconDll_abr.bar | SKIPPED | TC internal |
| IconDll_antivirus.bar | SKIPPED | TC internal |
| IconDll_arc.bar | SKIPPED | TC internal |
| IconDll_arhiv.bar | SKIPPED | TC internal |
| IconDll_audio.bar | SKIPPED | TC internal |
| IconDll_bak.bar | SKIPPED | TC internal |
| IconDll_br.bar | SKIPPED | TC internal |
| IconDll_browser.bar | SKIPPED | TC internal |
| IconDll_calc.bar | SKIPPED | TC internal |
| IconDll_cd.bar | SKIPPED | TC internal |
| IconDll_cleaner.bar | SKIPPED | TC internal |
| IconDll_developer.bar | SKIPPED | TC internal |
| IconDll_diagnostika.bar | SKIPPED | TC internal |
| IconDll_driver.bar | SKIPPED | TC internal |
| IconDll_error.bar | SKIPPED | TC internal |
| IconDll_favorit.bar | SKIPPED | TC internal |
| IconDll_filerepair.bar | SKIPPED | TC internal |
| IconDll_filezilla.bar | SKIPPED | TC internal |
| IconDll_hack.bar | SKIPPED | TC internal |
| IconDll_i.bar | SKIPPED | TC internal |
| IconDll_image.bar | SKIPPED | TC internal |
| IconDll_instrum.bar | SKIPPED | TC internal |
| IconDll_internet_url.bar | SKIPPED | TC internal |
| IconDll_key.bar | SKIPPED | TC internal |
| IconDll_lnk.bar | SKIPPED | TC internal |
| IconDll_office.bar | SKIPPED | TC internal |
| IconDll_plan.bar | SKIPPED | TC internal |
| IconDll_poisk.bar | SKIPPED | TC internal |
| IconDll_radmin.bar | SKIPPED | TC internal |
| IconDll_raspak.bar | SKIPPED | TC internal |
| IconDll_reestr.bar | SKIPPED | TC internal |
| IconDll_removeantivir.bar | SKIPPED | TC internal |
| IconDll_repair.bar | SKIPPED | TC internal |
| IconDll_security.bar | SKIPPED | TC internal |
| IconDll_shell.bar | SKIPPED | TC internal |
| IconDll_tc.bar | SKIPPED | TC internal |
| IconDll_tvradio.bar | SKIPPED | TC internal |
| IconDll_tvradio2.bar | SKIPPED | TC internal |
| IconDll_tweak.bar | SKIPPED | TC internal |
| IconDll_uninstall.bar | SKIPPED | TC internal |
| IconDll_vertical.bar | SKIPPED | TC internal |
| IconDll_vertical2.bar | SKIPPED | TC internal |
| IconDll_vertical3.bar | SKIPPED | TC internal |
| IconDll_video.bar | SKIPPED | TC internal |
| IconDll_virtualbox.bar | SKIPPED | TC internal |
| IconDll_virtualp.bar | SKIPPED | TC internal |
| IconDll_webinst.bar | SKIPPED | TC internal |
| IconDll_youtube.bar | SKIPPED | TC internal |
| IconDll_finereader15.bar | SKIPPED | TC internal |
| IconDll_browser3.bar | SKIPPED | TC internal |
| IconDll_browser_off.bar | SKIPPED | TC internal |
| IconDll_favorit1.bar | SKIPPED | TC internal |
| IconDll_favorit2.bar | SKIPPED | TC internal |
| IconDll_favorit3.bar | SKIPPED | TC internal |
| IconDll_favorit4.bar | SKIPPED | TC internal |
| IconDll_favorit5.bar | SKIPPED | TC internal |
| IconDll_favorit6.bar | SKIPPED | TC internal |
| IconDll_favorit7.bar | SKIPPED | TC internal |
| IconDll_favorit8.bar | SKIPPED | TC internal |
| IconDll_favorit9.bar | SKIPPED | TC internal |
| IconDll_favorit10.bar | SKIPPED | TC internal |
| IconDll_favorit11.bar | SKIPPED | TC internal |
| IconDll_favorit12.bar | SKIPPED | TC internal |
| IconDll_favorit13.bar | SKIPPED | TC internal |
| IconDll_favorit14.bar | SKIPPED | TC internal |
| IconDll_favorit15.bar | SKIPPED | TC internal |
| IconDll_favorit16.bar | SKIPPED | TC internal |
| IconDll_favorit17.bar | SKIPPED | TC internal |
| IconDll_favorit18.bar | SKIPPED | TC internal |

### ButtonbarVertical

| Key | Classification | Detail |
| --- | --- | --- |
| Buttonheight | NEW-SETTING | toolbars/buttonheight |
| Buttonheight96 | SKIPPED | TC internal |
| DefaultDpi | SKIPPED | TC internal |
| FlatIcons | NEW-SETTING | toolbars/flatIcons |
| SmallIconSize | NEW-SETTING | toolbars/smallIconSize |
| SmallIconSize96 | SKIPPED | TC internal |
| SmallIcons | NEW-SETTING | toolbars/smallIcons |
| XPstyle | SKIPPED | obsolete |
| Buttonheight120 | SKIPPED | TC internal |

### Colors

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | MAPPED | appearance/theme='custom' + appearance/customPaletteV1 |

### ColorsDark

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | already covered by a different FC mechanism |

### Configuration

| Key | Classification | Detail |
| --- | --- | --- |
| 1hourdif | NEW-SETTING | view/oneHourDifference |
| AdminShares | SKIPPED | needs unsupported subsystem |
| AdminTimeout | SKIPPED | needs unsupported subsystem |
| Aligned extension | NEW-SETTING | view/alignExtensions |
| AltSearch | SKIPPED | TC internal |
| AlwaysAsAdmin | NEW-SETTING | behavior/alwaysRunAsAdmin |
| AlwaysPackInBackground | NEW-SETTING | operations/alwaysPackInBackground |
| AlwaysRemoveInBackground | NEW-SETTING | operations/alwaysRemoveInBackground |
| AlwaysToRoot | NEW-SETTING | navigation/alwaysGoToRoot |
| AlwaysUnpackInBackground | NEW-SETTING | operations/alwaysUnpackInBackground |
| AppendLnk | NEW-SETTING | operations/appendLnkExtension |
| AssociationMultiVerbs | NEW-SETTING | behavior/associationMultiVerbs |
| AutoReUpload | SKIPPED | needs unsupported subsystem |
| BreadcrumbDelayButton | NEW-SETTING | view/breadcrumbDelayButton |
| CheckUsbHdd | SKIPPED | TC internal |
| CmdUpDown | NEW-SETTING | behavior/commandLineUpDown |
| CmtOemFont | SKIPPED | needs unsupported subsystem |
| CommentPreferredFormat | SKIPPED | needs unsupported subsystem |
| CompareBytesPerLine | NEW-SETTING | compare/bytesPerLine |
| CompareCaseSensitive | NEW-SETTING | compare/caseSensitive |
| CompareIgnoreRepSpace | NEW-SETTING | compare/ignoreRepeatedSpaces |
| CompareIgnoreRepeatedLines | NEW-SETTING | compare/ignoreRepeatedLines |
| CompareTool | SKIPPED | path into TC install |
| CompareVertical | NEW-SETTING | compare/verticalLayout |
| ContextProgress | SKIPPED | TC internal |
| CopyBlockSize | SKIPPED | TC internal |
| CopyBlockSizeOther | SKIPPED | TC internal |
| CopyComments | NEW-SETTING | operations/copyComments |
| CopyDirTimeStamp | NEW-SETTING | operations/copyDirectoryTimestamps |
| CopyHugeBlockSize | SKIPPED | TC internal |
| CopyHugeBlockSizeOther | SKIPPED | TC internal |
| CopyStreams | NEW-SETTING | operations/copyStreams |
| CountMarked | SKIPPED | already covered by a different FC mechanism |
| CountSpace | SKIPPED | already covered by a different FC mechanism |
| CrcSeparateFiles | NEW-SETTING | hash/separateFiles |
| CrcSeparateFolders | NEW-SETTING | hash/separateFolders |
| CustomFieldsInDlg | SKIPPED | already covered by a different FC mechanism |
| DarkMode | MAPPED | appearance/theme |
| DirBrackets | MAPPED | panels/dirBrackets |
| DirTabIcons | NEW-SETTING | tabs/icons |
| DirTabLimit | NEW-SETTING | tabs/limit |
| DirTabOptions | NEW-SETTING | tabs/options |
| DriveLib | SKIPPED | path into TC install |
| DriveTipDelay | SKIPPED | TC internal |
| EditWaitTime | SKIPPED | TC internal |
| Editor | MAPPED | editor/command |
| Everything | SKIPPED | path into TC install |
| EverythingForSize | NEW-SETTING | search/everythingForSize |
| ExplorerForCopy | NEW-SETTING | operations/useExplorerForCopy |
| FileTipWindows | SKIPPED | TC internal |
| FirstLang | SKIPPED | TC internal |
| FirstTime | SKIPPED | TC internal |
| FirstTimeIconLib | SKIPPED | TC internal |
| FirstTimeUnpack | SKIPPED | TC internal |
| FirstTimeZIP | SKIPPED | TC internal |
| FontQuality | SKIPPED | already covered by a different FC mechanism |
| FrequentlyUsedLen | SKIPPED | history/session data |
| HebrewListerFix | SKIPPED | TC internal |
| HideRemovableNoMedia | NEW-SETTING | view/hideRemovableNoMedia |
| HintMultiFilters | SKIPPED | TC internal |
| HistoryCut | SKIPPED | history/session data |
| IViewPath | SKIPPED | path into TC install |
| IconClickSelection | NEW-SETTING | behavior/iconClickSelection |
| IconOverlays | NEW-SETTING | view/iconOverlays |
| IconsInMenus | NEW-SETTING | appearance/iconsInMenus |
| IconsInThread | SKIPPED | TC internal |
| IconsOnNet | NEW-SETTING | view/networkIcons |
| IconsSpecialFolders | NEW-SETTING | view/specialFolderIcons |
| IgnoreListFile | NEW-SETTING | view/ignoreListFile |
| IgnoreListFileEnabled | NEW-SETTING | view/ignoreListFileEnabled |
| IgnoreWheel | NEW-SETTING | behavior/ignoreWheel |
| InactiveFocus | NEW-SETTING | view/dimInactivePanel |
| InplaceRenamePath | NEW-SETTING | behavior/inplaceRenamePreservesPath |
| InstallDir | SKIPPED | TC internal |
| KeyPath | SKIPPED | TC internal |
| LanguageIni | SKIPPED | language/localization |
| LastRunAs | SKIPPED | TC internal |
| LastSearchOptions | SKIPPED | history/session data |
| LockedTabChange | NEW-SETTING | tabs/lockedTabChange |
| LogFile | SKIPPED | TC internal |
| LogKeepCount | SKIPPED | TC internal |
| LogOptions | SKIPPED | TC internal |
| LogRotateLimit | SKIPPED | TC internal |
| LongNameCopy | SKIPPED | already covered by a different FC mechanism |
| LongNamesToDos | SKIPPED | obsolete |
| Mainmenu | SKIPPED | language/localization |
| MarkDirectories | NEW-SETTING | view/markDirectories |
| MinIconWidth | NEW-SETTING | view/minIconWidth |
| MinLineHeight | NEW-SETTING | view/minLineHeight |
| OldDriveIcons | SKIPPED | obsolete |
| OldListIcons | SKIPPED | obsolete |
| OldStyleTree | SKIPPED | obsolete |
| PanelsVertical | MAPPED | layout/orientation |
| PopupDelay | NEW-SETTING | view/popupDelay |
| QuickSearchAutoFilter | NEW-SETTING | view/quickSearchAutoFilter |
| QuickSearchExactMatch | NEW-SETTING | view/quickSearchExactMatch |
| QuickSearchMatchBeginning | NEW-SETTING | view/quickSearchMatchBeginning |
| RAR | SKIPPED | path into TC install |
| RenameSelOnlyName | NEW-SETTING | behavior/renameSelectsBaseName |
| ReverseHistory | SKIPPED | history/session data |
| SamePartitions | SKIPPED | TC internal |
| SaveCommands | SKIPPED | history/session data |
| SaveHistory | SKIPPED | history/session data |
| Savepanels | MAPPED | behavior/smartWorkspaceRestore |
| Savepath | SKIPPED | history/session data |
| SeparateTree | NEW-SETTING | tree/separateTree |
| SeparateTreeWidth | NEW-SETTING | tree/separateTreeWidth |
| SetArchiveBitOnRename | NEW-SETTING | operations/setArchiveBitOnRename |
| ShellExtIcons | NEW-SETTING | view/shellExtensionIcons |
| ShowCentury | MAPPED | panels/showCentury |
| ShowCopyOptions | NEW-SETTING | operations/showCopyOptions |
| ShowEXEandLNKicons | NEW-SETTING | view/exeLnkIcons |
| ShowHiddenSystem | MAPPED | behavior/showHidden |
| ShowInstanceNr | NEW-SETTING | behavior/showInstanceNumber |
| ShowParentDirInRoot | NEW-SETTING | view/showParentInRoot |
| Showicons | NEW-SETTING | view/showFileIcons |
| SingleClickStart | NEW-SETTING | behavior/singleClickOpen |
| SizeCheck | NEW-SETTING | operations/checkFreeSpace |
| SizeFooter | NEW-SETTING | view/sizeFooter |
| SizeStyle | NEW-SETTING | view/sizeStyle |
| Small83Names | SKIPPED | obsolete |
| SortDirExt | NEW-SETTING | view/sortDirsByExtension |
| SortDirsByName | NEW-SETTING | view/sortDirsByName |
| SortUpper | NEW-SETTING | view/sortUpperCaseMode |
| SoundDelay | SKIPPED | TC internal |
| SpaceMovesDown | MAPPED | panels/spaceMovesDown |
| SpecialCursorMovement | NEW-SETTING | behavior/cursorMovement |
| StartupScreen | NEW-SETTING | behavior/splashScreen |
| SyncButtons | NEW-SETTING | sync/buttonsMask |
| SyncFlags | NEW-SETTING | sync/flags |
| TabDir | SKIPPED | path into TC install |
| ThumbExplTypes | NEW-SETTING | view/thumbnailsExplorerTypes |
| ThumbHeightNoCache | NEW-SETTING | view/thumbnailHeight |
| ThumbIrfXnTypes | NEW-SETTING | view/thumbnailsIrfanTypes |
| ThumbOptions | NEW-SETTING | view/thumbnailOptions |
| ThumbPlgTypes | NEW-SETTING | view/thumbnailsPluginTypes |
| ThumbTxtTypes | NEW-SETTING | view/thumbnailsTextTypes |
| ThumbWidthNoCache | NEW-SETTING | view/thumbnailWidth |
| ThumbsCopyDel | NEW-SETTING | view/thumbnailsCopyDelete |
| ThumbsCustomField | NEW-SETTING | view/thumbnailsCustomField |
| ThumbsCustomFieldsEnabled | NEW-SETTING | view/thumbnailsCustomFieldsEnabled |
| ThumbsInDlg | NEW-SETTING | view/thumbnailsInDialog |
| ThumbsLocation | SKIPPED | path into TC install |
| Tips | NEW-SETTING | view/tooltips |
| ToolTipDelay | NEW-SETTING | view/toolTipDelay |
| TrayIcon | NEW-SETTING | behavior/trayIcon |
| TreeFileLocation | SKIPPED | path into TC install |
| UnicodeListWarn | SKIPPED | TC internal |
| UseEverything | NEW-SETTING | search/useEverything |
| UseFindForTime | SKIPPED | TC internal |
| UseIniInProgramDir | SKIPPED | TC internal |
| UseLongNames | SKIPPED | obsolete |
| UseNewDefFont | SKIPPED | obsolete |
| UseRightButton | NEW-SETTING | behavior/rightButtonSelection |
| UseTrash | MAPPED | operations/useRecycleBin |
| Version | SKIPPED | TC internal |
| Viewer | MAPPED | preview/command |
| Viewertype | SKIPPED | TC internal |
| WatchDirs | NEW-SETTING | behavior/watchDirectories |
| Win32TipWindows | SKIPPED | TC internal |
| Win95Delete | SKIPPED | obsolete |
| Winsock | SKIPPED | obsolete |
| ZipMagic | SKIPPED | obsolete |
| autotreechange | NEW-SETTING | tree/autoChange |
| firstmnu | SKIPPED | history/session data |
| lastmd5 | SKIPPED | history/session data |
| onlyonce | MAPPED | behavior/singleInstance |
| pluginbasedir | SKIPPED | TC plugin |
| test | SKIPPED | TC internal |
| ttciniwritable | SKIPPED | TC internal |
| x64DisableRedirection | SKIPPED | TC internal |
| CrcForceUtf8 | NEW-SETTING | hash/forceUtf8 |
| CrcForwardSlashes | NEW-SETTING | hash/forwardSlashes |
| ColorFilters | NEW-SETTING | view/colorFiltersEnabled |
| DirTabRevert | NEW-SETTING | tabs/revert |
| DirTabFilters | NEW-SETTING | tabs/filters |
| ShowProgressBarSpeed | NEW-SETTING | operations/showProgressSpeed |
| NewStyleProgress | NEW-SETTING | operations/newStyleProgress |
| DirMenuLast | SKIPPED | history/session data |
| ClockTC | NEW-SETTING | view/clockInTitle |
| HistoryIcons | SKIPPED | history/session data |
| SaveFrequentlyUsed | SKIPPED | history/session data |
| ShowFrequentlyUsedMaxInMiddle | SKIPPED | history/session data |
| ShowLastVisitedInMiddle | SKIPPED | history/session data |
| HistoryLenStored | SKIPPED | history/session data |
| HistoryLen | MAPPED | panels/historyLen |
| FrequentlyUsedLenStored | SKIPPED | history/session data |
| DirUsageLocation | SKIPPED | path into TC install |
| HistoryScrollTo | SKIPPED | history/session data |
| HistoryMaxWidth | SKIPPED | history/session data |
| IconLib | SKIPPED | path into TC install |
| SetEncoding | SKIPPED | TC internal |
| CopyDefaultMethod | NEW-SETTING | operations/defaultCopyMethod |
| WarnMissingExtensions | NEW-SETTING | operations/warnMissingExtensions |
| MultiRenameEdit | SKIPPED | path into TC install |
| GetDirSize | MAPPED | behavior/countFolderSizes |
| AutoUpdateCheck | NEW-SETTING | updates/autoCheck |

### Confirmation

| Key | Classification | Detail |
| --- | --- | --- |
| MouseActions | NEW-SETTING | confirmations/mouseActions |
| OverwriteFiles | MAPPED | operations/defaultConflictPolicy |
| OverwriteHidSys | NEW-SETTING | confirmations/overwriteHiddenSystem |
| OverwriteReadonly | NEW-SETTING | confirmations/overwriteReadonly |
| deleteDirs | NEW-SETTING | confirmations/deleteDirectories |
| MouseDelete | NEW-SETTING | confirmations/mouseDelete |

### CustomFields

| Key | Classification | Detail |
| --- | --- | --- |
| AutoLoad | SKIPPED | already covered by a different FC mechanism |
| Contents1 | SKIPPED | already covered by a different FC mechanism |
| Contents10 | SKIPPED | already covered by a different FC mechanism |
| Contents11 | SKIPPED | already covered by a different FC mechanism |
| Contents12 | SKIPPED | already covered by a different FC mechanism |
| Contents13 | SKIPPED | already covered by a different FC mechanism |
| Contents14 | SKIPPED | already covered by a different FC mechanism |
| Contents15 | SKIPPED | already covered by a different FC mechanism |
| Contents2 | SKIPPED | already covered by a different FC mechanism |
| Contents3 | SKIPPED | already covered by a different FC mechanism |
| Contents4 | SKIPPED | already covered by a different FC mechanism |
| Contents5 | SKIPPED | already covered by a different FC mechanism |
| Contents6 | SKIPPED | already covered by a different FC mechanism |
| Contents7 | SKIPPED | already covered by a different FC mechanism |
| Contents8 | SKIPPED | already covered by a different FC mechanism |
| Contents9 | SKIPPED | already covered by a different FC mechanism |
| Headers1 | SKIPPED | already covered by a different FC mechanism |
| Headers10 | SKIPPED | already covered by a different FC mechanism |
| Headers11 | SKIPPED | already covered by a different FC mechanism |
| Headers12 | SKIPPED | already covered by a different FC mechanism |
| Headers13 | SKIPPED | already covered by a different FC mechanism |
| Headers14 | SKIPPED | already covered by a different FC mechanism |
| Headers15 | SKIPPED | already covered by a different FC mechanism |
| Headers2 | SKIPPED | already covered by a different FC mechanism |
| Headers3 | SKIPPED | already covered by a different FC mechanism |
| Headers4 | SKIPPED | already covered by a different FC mechanism |
| Headers5 | SKIPPED | already covered by a different FC mechanism |
| Headers6 | SKIPPED | already covered by a different FC mechanism |
| Headers7 | SKIPPED | already covered by a different FC mechanism |
| Headers8 | SKIPPED | already covered by a different FC mechanism |
| Headers9 | SKIPPED | already covered by a different FC mechanism |
| Options1 | SKIPPED | already covered by a different FC mechanism |
| Options10 | SKIPPED | already covered by a different FC mechanism |
| Options11 | SKIPPED | already covered by a different FC mechanism |
| Options12 | SKIPPED | already covered by a different FC mechanism |
| Options13 | SKIPPED | already covered by a different FC mechanism |
| Options14 | SKIPPED | already covered by a different FC mechanism |
| Options15 | SKIPPED | already covered by a different FC mechanism |
| Options2 | SKIPPED | already covered by a different FC mechanism |
| Options3 | SKIPPED | already covered by a different FC mechanism |
| Options4 | SKIPPED | already covered by a different FC mechanism |
| Options5 | SKIPPED | already covered by a different FC mechanism |
| Options6 | SKIPPED | already covered by a different FC mechanism |
| Options7 | SKIPPED | already covered by a different FC mechanism |
| Options8 | SKIPPED | already covered by a different FC mechanism |
| Options9 | SKIPPED | already covered by a different FC mechanism |
| Titles | SKIPPED | already covered by a different FC mechanism |
| Widths1 | SKIPPED | already covered by a different FC mechanism |
| Widths10 | SKIPPED | already covered by a different FC mechanism |
| Widths11 | SKIPPED | already covered by a different FC mechanism |
| Widths12 | SKIPPED | already covered by a different FC mechanism |
| Widths13 | SKIPPED | already covered by a different FC mechanism |
| Widths14 | SKIPPED | already covered by a different FC mechanism |
| Widths15 | SKIPPED | already covered by a different FC mechanism |
| Widths2 | SKIPPED | already covered by a different FC mechanism |
| Widths3 | SKIPPED | already covered by a different FC mechanism |
| Widths4 | SKIPPED | already covered by a different FC mechanism |
| Widths5 | SKIPPED | already covered by a different FC mechanism |
| Widths6 | SKIPPED | already covered by a different FC mechanism |
| Widths7 | SKIPPED | already covered by a different FC mechanism |
| Widths8 | SKIPPED | already covered by a different FC mechanism |
| Widths9 | SKIPPED | already covered by a different FC mechanism |

### DirMenu

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | path into TC install |

### Extensions

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | path into TC install |

### Layout

| Key | Classification | Detail |
| --- | --- | --- |
| BreadCrumbBar | NEW-SETTING | layout/breadcrumbBar |
| Button | SKIPPED | obsolete |
| CmdLine | MAPPED | behavior/showCommandLine |
| CurDir | NEW-SETTING | layout/currentDirectoryField |
| DarkListBorders | NEW-SETTING | appearance/darkListBorders |
| DirectoryTabs | NEW-SETTING | tabs/directoryTabs |
| DriveBar1 | SKIPPED | already covered by a different FC mechanism: drive bar is a toolbar definition now (edited in the toolbar dialogs) |
| DriveBar2 | NEW-SETTING | toolbars/secondDriveBar |
| DriveBarFlat | NEW-SETTING | toolbars/driveBarFlat |
| DriveCombo | NEW-SETTING | toolbars/driveCombo |
| HistoryHotlistButtons | NEW-SETTING | toolbars/historyHotlistButtons |
| InterfaceFlat | NEW-SETTING | appearance/flatInterface |
| KeyButtons | MAPPED | toolbars/fKeyBar (visibility source of truth; also written by the bar's context menu and migrated from a hidden bar on rebuild) |
| StatusBar | MAPPED | layout/statusBar |
| TabHeader | MAPPED | layout/tabHeader |
| XPthemeBg | SKIPPED | obsolete |
| ButtonBar | NEW-SETTING | toolbars/buttonBarVisible |
| ButtonBarVertical | NEW-SETTING | toolbars/verticalButtonBar |

### Lister

| Key | Classification | Detail |
| --- | --- | --- |
| BmpStartup | NEW-SETTING | viewer/bmpStartup |
| BottomMargin | IMPLEMENTED | viewer/marginsPx |
| HTMLasText | NEW-SETTING | viewer/hTMLasText |
| IView | SKIPPED | TC internal |
| IViewPath | SKIPPED | path into TC install |
| LeftMargin | IMPLEMENTED | viewer/marginsPx |
| LinkBraces | NEW-SETTING | viewer/linkBraces |
| Maximized | SKIPPED | history/session data |
| MouseActions | NEW-SETTING | viewer/mouseActions |
| Multimedia | NEW-SETTING | viewer/multimedia |
| OverwriteFiles | NEW-SETTING | viewer/overwriteFiles |
| OverwriteHidSys | NEW-SETTING | viewer/overwriteHidSys |
| OverwriteReadonly | NEW-SETTING | viewer/overwriteReadonly |
| RTF | NEW-SETTING | viewer/rTF |
| RightMargin | IMPLEMENTED | viewer/marginsPx |
| SearchGoBack | NEW-SETTING | viewer/searchGoBack |
| TopMargin | IMPLEMENTED | viewer/marginsPx |
| Wrap | MAPPED | viewer/wordWrap |
| binwidth | NEW-SETTING | viewer/binwidth |
| deleteDirs | NEW-SETTING | viewer/deleteDirs |
| textwidth | NEW-SETTING | viewer/textwidth |
| IViewAdditionalTypes | NEW-SETTING | viewer/iViewAdditionalTypes |
| MediaAdditionalTypes | NEW-SETTING | viewer/mediaAdditionalTypes |
| ModeByfileType | NEW-SETTING | viewer/modeByfileType |
| PreviewHandlers | NEW-SETTING | viewer/previewHandlers |
| ThumbnailProviders | NEW-SETTING | viewer/thumbnailProviders |
| PreloadFilterType32 | SKIPPED | TC internal |
| OldDefaultFonts | SKIPPED | obsolete |
| PreloadFilterType64 | SKIPPED | TC internal |
| ShrinkBitmap | MAPPED | viewer/shrinkToFit |
| CenterBitmap | MAPPED | viewer/centerImage |

### OverwriteCustomField

| Key | Classification | Detail |
| --- | --- | --- |
| 0exts | SKIPPED | TC plugin |
| 0fields | SKIPPED | TC plugin |

### Packer

| Key | Classification | Detail |
| --- | --- | --- |
| ACE | SKIPPED | already covered by a different FC mechanism |
| ARJ | SKIPPED | already covered by a different FC mechanism |
| ARJlongnames | SKIPPED | already covered by a different FC mechanism |
| DefPlugin | SKIPPED | already covered by a different FC mechanism |
| ExpertMode | SKIPPED | already covered by a different FC mechanism |
| ExtractPathInZIP | NEW-SETTING | archives/extractPathInZip |
| InternalUnace | SKIPPED | already covered by a different FC mechanism |
| InternalUnarj | SKIPPED | already covered by a different FC mechanism |
| InternalUnlzh | SKIPPED | already covered by a different FC mechanism |
| InternalUnrar | SKIPPED | already covered by a different FC mechanism |
| InternalUnzip | SKIPPED | already covered by a different FC mechanism |
| InternalZip | SKIPPED | already covered by a different FC mechanism |
| InternalZipRate | IMPLEMENTED | archives/zipCompressionLevel |
| LHA | SKIPPED | already covered by a different FC mechanism |
| LastUsedPacker | SKIPPED | history/session data |
| LinuxCompatible | NEW-SETTING | archives/linuxCompatible |
| OpenPartial | NEW-SETTING | archives/openPartial |
| RAR | SKIPPED | already covered by a different FC mechanism |
| UC2 | SKIPPED | already covered by a different FC mechanism |
| UnZIP | SKIPPED | already covered by a different FC mechanism |
| UnZIPOverwrite | NEW-SETTING | archives/unzipOverwrite |
| UnZIPSeparateSubdirs | NEW-SETTING | archives/unZIPSeparateSubdirs |
| VerifyZIP | IMPLEMENTED | archives/verifyAfterCreate |
| ZIP | SKIPPED | already covered by a different FC mechanism |
| ZIPDirectoryOfFile | NEW-SETTING | archives/zipDirectoryOfFile |
| ZIPRecurseSubdirs | NEW-SETTING | archives/zipRecurseSubdirs |
| ZIPlikeDirectory | NEW-SETTING | archives/zipLikeDirectory |
| Zip83Name | SKIPPED | already covered by a different FC mechanism |
| ZipSetDateToNewest | SKIPPED | already covered by a different FC mechanism |
| nodelete | NEW-SETTING | archives/keepSourceAfterPack |
| zipnt | SKIPPED | already covered by a different FC mechanism |
| RememberLastPassword | NEW-SETTING | archives/rememberLastPassword |
| zip7z | SKIPPED | already covered by a different FC mechanism |
| LastUsedPacker64 | SKIPPED | history/session data |
| 7zip | SKIPPED | already covered by a different FC mechanism |
| 7zPreferPlugin | SKIPPED | already covered by a different FC mechanism |
| 7zRate | NEW-SETTING | archives/sevenZipCompressionLevel |
| 7zSolid | NEW-SETTING | archives/sevenZipSolid |
| 7zThreads | NEW-SETTING | archives/sevenZipThreads |
| 7ZencryptNames | NEW-SETTING | archives/encryptNames |
| 7zInternal | SKIPPED | already covered by a different FC mechanism |

### PackerPlugins

| Key | Classification | Detail |
| --- | --- | --- |
| multiarc | SKIPPED | TC plugin |
| cab | SKIPPED | TC plugin |
| uha | SKIPPED | TC plugin |
| arc | SKIPPED | TC plugin |
| upx | SKIPPED | TC plugin |
| inno | SKIPPED | TC plugin |
| TreeCopy | SKIPPED | TC plugin |
| b64 | SKIPPED | TC plugin |
| bzip2 | SKIPPED | TC plugin |
| chm | SKIPPED | TC plugin |
| eml | SKIPPED | TC plugin |
| esd | SKIPPED | TC plugin |
| gif | SKIPPED | TC plugin |
| gzip | SKIPPED | TC plugin |
| hlp | SKIPPED | TC plugin |
| icl | SKIPPED | TC plugin |
| icl32 | SKIPPED | TC plugin |
| img | SKIPPED | TC plugin |
| iso | SKIPPED | TC plugin |
| its | SKIPPED | TC plugin |
| lst | SKIPPED | TC plugin |
| lzh | SKIPPED | TC plugin |
| lzma | SKIPPED | TC plugin |
| mdf | SKIPPED | TC plugin |
| mht | SKIPPED | TC plugin |
| mhtml | SKIPPED | TC plugin |
| mpq | SKIPPED | TC plugin |
| msg | SKIPPED | TC plugin |
| mvb | SKIPPED | TC plugin |
| nrg | SKIPPED | TC plugin |
| sas | SKIPPED | TC plugin |
| tar | SKIPPED | TC plugin |
| torrent | SKIPPED | TC plugin |
| uue | SKIPPED | TC plugin |
| wim | SKIPPED | TC plugin |
| xxe | SKIPPED | TC plugin |
| xz | SKIPPED | TC plugin |
| nsis | SKIPPED | TC plugin |
| 7z | SKIPPED | TC plugin |
| cpio | SKIPPED | TC plugin |
| rpm | SKIPPED | TC plugin |

### PrintDir

| Key | Classification | Detail |
| --- | --- | --- |
| FontFlags | SKIPPED | TC internal |
| FontName | NEW-SETTING | print/fontFamily |
| FontSize | NEW-SETTING | print/fontSize |

### Shortcuts

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | path into TC install |

### ShortcutsWin

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | path into TC install |

### Tabstops

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | TC internal |
| 1 | SKIPPED | TC internal |
| 3 | SKIPPED | TC internal |
| 4 | SKIPPED | TC internal |
| 5 | SKIPPED | TC internal |
| 6 | SKIPPED | TC internal |
| AdjustWidth | SKIPPED | TC internal |

### left

| Key | Classification | Detail |
| --- | --- | --- |
| SpecialView | SKIPPED | history/session data |
| ViewMode | SKIPPED | history/session data |
| activepanelcolor | SKIPPED | history/session data |
| activepanelcolor2 | SKIPPED | history/session data |
| activepanelcolordark | SKIPPED | history/session data |
| activepanelcolordark2 | SKIPPED | history/session data |
| negative Sortorder | SKIPPED | history/session data |
| path | SKIPPED | history/session data |
| ShowAllDetails | SKIPPED | history/session data |
| show | SKIPPED | history/session data |
| userspec | SKIPPED | history/session data |
| sortorder | SKIPPED | history/session data |

### rename

| Key | Classification | Detail |
| --- | --- | --- |
| <Артист> - <Название>_ext | SKIPPED | history/session data |
| <Артист> - <Название>_name | SKIPPED | history/session data |
| <Артист> - <Название>_params | SKIPPED | history/session data |
| <Имя><Дата сьемки>_ext | SKIPPED | history/session data |
| <Имя><Дата сьемки>_name | SKIPPED | history/session data |
| <Имя><Дата сьемки>_params | SKIPPED | history/session data |
| Без нижних подчеркиваний_ext | SKIPPED | history/session data |
| Без нижних подчеркиваний_name | SKIPPED | history/session data |
| Без нижних подчеркиваний_params | SKIPPED | history/session data |
| Без нижних подчеркиваний_replace | SKIPPED | history/session data |
| Без нижних подчеркиваний_search | SKIPPED | history/session data |
| Название продукта Версия_name | SKIPPED | history/session data |
| Название продукта Версия_params | SKIPPED | history/session data |
| Нижний регистр_ext | SKIPPED | history/session data |
| Нижний регистр_name | SKIPPED | history/session data |
| Нижний регистр_params | SKIPPED | history/session data |
| По имени текущей папки_ext | SKIPPED | history/session data |
| По имени текущей папки_name | SKIPPED | history/session data |
| По имени текущей папки_params | SKIPPED | history/session data |

### right

| Key | Classification | Detail |
| --- | --- | --- |
| SpecialView | SKIPPED | history/session data |
| ViewMode | SKIPPED | history/session data |
| activepanelcolor | SKIPPED | history/session data |
| activepanelcolor2 | SKIPPED | history/session data |
| activepanelcolordark | SKIPPED | history/session data |
| activepanelcolordark2 | SKIPPED | history/session data |
| negative Sortorder | SKIPPED | history/session data |
| path | SKIPPED | history/session data |
| ShowAllDetails | SKIPPED | history/session data |
| show | SKIPPED | history/session data |
| userspec | SKIPPED | history/session data |
| sortorder | SKIPPED | history/session data |

### searches

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | already covered by a different FC mechanism |

### user

| Key | Classification | Detail |
| --- | --- | --- |
| RedirectSection | SKIPPED | path into TC install |

### 2560x1440 (8x16)

| Key | Classification | Detail |
| --- | --- | --- |
| MenuChangeX | SKIPPED | TC internal |
| MenuChangeY | SKIPPED | TC internal |
| MenuChangeDX | SKIPPED | TC internal |
| MenuChangeDY | SKIPPED | TC internal |
| MenuChangeMax | SKIPPED | TC internal |
| maximized | SKIPPED | TC internal |
| x | SKIPPED | TC internal |
| y | SKIPPED | TC internal |
| dx | SKIPPED | TC internal |
| dy | SKIPPED | TC internal |
| Divider | SKIPPED | TC internal |
| DividerQuickView | SKIPPED | TC internal |
| DividerComments | SKIPPED | TC internal |
| Tabstops | SKIPPED | TC internal |
| monitor(0,0,2560,1440;96) | SKIPPED | TC internal |
| CmdSelX | SKIPPED | TC internal |
| CmdSelY | SKIPPED | TC internal |
| CmdSelDX | SKIPPED | TC internal |
| CmdSelDY | SKIPPED | TC internal |
| CmdSelMax | SKIPPED | TC internal |
| PluginSelX | SKIPPED | TC internal |
| PluginSelY | SKIPPED | TC internal |
| PluginSelDX | SKIPPED | TC internal |
| PluginSelDY | SKIPPED | TC internal |
| PluginSelMax | SKIPPED | TC internal |
| CustColumnX | SKIPPED | TC internal |
| CustColumnY | SKIPPED | TC internal |
| CustColumnDX | SKIPPED | TC internal |
| CustColumnDY | SKIPPED | TC internal |
| CustColumnMax | SKIPPED | TC internal |
| SearchX | SKIPPED | TC internal |
| SearchY | SKIPPED | TC internal |
| SearchDX | SKIPPED | TC internal |
| SearchDY | SKIPPED | TC internal |
| SearchMax | SKIPPED | TC internal |
| RenameX | SKIPPED | TC internal |
| RenameY | SKIPPED | TC internal |
| RenameDX | SKIPPED | TC internal |
| RenameDY | SKIPPED | TC internal |
| RenameMax | SKIPPED | TC internal |
| RenameTabs | SKIPPED | TC internal |
| ConnectX | SKIPPED | TC internal |
| ConnectY | SKIPPED | TC internal |
| ConnectDX | SKIPPED | TC internal |
| ConnectDY | SKIPPED | TC internal |
| ConnectMax | SKIPPED | TC internal |
| SyncX | SKIPPED | TC internal |
| SyncY | SKIPPED | TC internal |
| SyncDX | SKIPPED | TC internal |
| SyncDY | SKIPPED | TC internal |
| SyncMax | SKIPPED | TC internal |
| SyncTabs | SKIPPED | TC internal |
| TreeDlgX | SKIPPED | TC internal |
| TreeDlgY | SKIPPED | TC internal |
| TreeDlgDX | SKIPPED | TC internal |
| TreeDlgDY | SKIPPED | TC internal |
| TreeDlgMax | SKIPPED | TC internal |
| FontSize | SKIPPED | TC internal |
| FontName | SKIPPED | TC internal |
| FontCharset | SKIPPED | TC internal |
| FontSizeWindow | SKIPPED | TC internal |
| FontNameWindow | SKIPPED | TC internal |
| FontCharsetWindow | SKIPPED | TC internal |
| FontWeight | SKIPPED | TC internal |
| FontWeightWindow | SKIPPED | TC internal |
| FontNameDialog | SKIPPED | TC internal |
| FontCharsetDialog | SKIPPED | TC internal |
| ThumbScaleFactor | SKIPPED | TC internal |
| ThumbScaleFactor_dpi | SKIPPED | TC internal |
| Iconsize32 | SKIPPED | TC internal |
| Iconsize32_dpi | SKIPPED | TC internal |
| IconsInMenus_96 | SKIPPED | TC internal |

### 1920x1080 (10x20)

| Key | Classification | Detail |
| --- | --- | --- |
| SearchX | SKIPPED | TC internal |
| SearchY | SKIPPED | TC internal |
| SearchDX | SKIPPED | TC internal |
| SearchDY | SKIPPED | TC internal |
| SearchMax | SKIPPED | TC internal |
| CmdSelX | SKIPPED | TC internal |
| CmdSelY | SKIPPED | TC internal |
| CmdSelDX | SKIPPED | TC internal |
| CmdSelDY | SKIPPED | TC internal |
| CmdSelMax | SKIPPED | TC internal |
| MenuChangeX | SKIPPED | TC internal |
| MenuChangeY | SKIPPED | TC internal |
| MenuChangeDX | SKIPPED | TC internal |
| MenuChangeDY | SKIPPED | TC internal |
| MenuChangeMax | SKIPPED | TC internal |

### ReplaceIniLocation

| Key | Classification | Detail |
| --- | --- | --- |
| davplug.wfx | SKIPPED | path into TC install |

### ViewModeSwitch

| Key | Classification | Detail |
| --- | --- | --- |
| Enabled | NEW-SETTING | view/autoViewModeSwitch |
| 0_rules | NEW-SETTING | view/autoViewModeSwitch |
| 0_mode | NEW-SETTING | view/autoViewModeSwitch |

### HintsCustomField

| Key | Classification | Detail |
| --- | --- | --- |
| 0exts | SKIPPED | TC plugin |
| 0fields | SKIPPED | TC plugin |
| 1exts | SKIPPED | TC plugin |
| 1fields | SKIPPED | TC plugin |
| 2exts | SKIPPED | TC plugin |
| 2fields | SKIPPED | TC plugin |
| 3exts | SKIPPED | TC plugin |
| 3fields | SKIPPED | TC plugin |

### ViewModes

| Key | Classification | Detail |
| --- | --- | --- |
| 0_name | NEW-SETTING | view/customViewModes |
| 0_icon | NEW-SETTING | view/customViewModes |
| 0_options | NEW-SETTING | view/customViewModes |
| 1_name | NEW-SETTING | view/customViewModes |
| 1_icon | NEW-SETTING | view/customViewModes |
| 1_options | NEW-SETTING | view/customViewModes |
| 2_name | NEW-SETTING | view/customViewModes |
| 2_icon | NEW-SETTING | view/customViewModes |
| 2_options | NEW-SETTING | view/customViewModes |

### ContentPlugins

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | TC plugin |
| 0_detect | SKIPPED | TC plugin |
| 1 | SKIPPED | TC plugin |
| 1_detect | SKIPPED | TC plugin |
| 2 | SKIPPED | TC plugin |
| 2_detect | SKIPPED | TC plugin |
| 3 | SKIPPED | TC plugin |
| 3_detect | SKIPPED | TC plugin |
| 4 | SKIPPED | TC plugin |
| 5 | SKIPPED | TC plugin |
| 6 | SKIPPED | TC plugin |
| 7 | SKIPPED | TC plugin |
| 8 | SKIPPED | TC plugin |
| 9 | SKIPPED | TC plugin |
| 9_detect | SKIPPED | TC plugin |
| 10 | SKIPPED | TC plugin |
| 10_detect | SKIPPED | TC plugin |
| 11 | SKIPPED | TC plugin |
| 12 | SKIPPED | TC plugin |
| 13 | SKIPPED | TC plugin |
| 14 | SKIPPED | TC plugin |
| 15 | SKIPPED | TC plugin |
| 15_detect | SKIPPED | TC plugin |
| 16 | SKIPPED | TC plugin |
| 16_detect | SKIPPED | TC plugin |
| 4_detect | SKIPPED | TC plugin |
| 5_detect | SKIPPED | TC plugin |
| 6_detect | SKIPPED | TC plugin |
| 7_detect | SKIPPED | TC plugin |
| 8_detect | SKIPPED | TC plugin |
| 11_detect | SKIPPED | TC plugin |
| 12_detect | SKIPPED | TC plugin |
| 13_detect | SKIPPED | TC plugin |
| 14_detect | SKIPPED | TC plugin |

### ContentPlugins64

| Key | Classification | Detail |
| --- | --- | --- |
| $checksum$ | SKIPPED | TC plugin |
| 0 | SKIPPED | TC plugin |
| 1 | SKIPPED | TC plugin |
| 2 | SKIPPED | TC plugin |
| 3 | SKIPPED | TC plugin |
| 4 | SKIPPED | TC plugin |
| 5 | SKIPPED | TC plugin |
| 6 | SKIPPED | TC plugin |
| 7 | SKIPPED | TC plugin |
| 8 | SKIPPED | TC plugin |
| 9 | SKIPPED | TC plugin |
| 10 | SKIPPED | TC plugin |
| 11 | SKIPPED | TC plugin |
| 12 | SKIPPED | TC plugin |
| 13 | SKIPPED | TC plugin |
| 14 | SKIPPED | TC plugin |
| 15 | SKIPPED | TC plugin |
| 16 | SKIPPED | TC plugin |

### ListerPlugins

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | TC plugin |
| 0_detect | SKIPPED | TC plugin |
| 1 | SKIPPED | TC plugin |
| 2 | SKIPPED | TC plugin |
| 2_detect | SKIPPED | TC plugin |
| 3 | SKIPPED | TC plugin |
| 3_detect | SKIPPED | TC plugin |
| 4 | SKIPPED | TC plugin |
| 4_detect | SKIPPED | TC plugin |
| 5 | SKIPPED | TC plugin |
| 6 | SKIPPED | TC plugin |
| 6_detect | SKIPPED | TC plugin |
| 7 | SKIPPED | TC plugin |
| 7_detect | SKIPPED | TC plugin |
| 8 | SKIPPED | TC plugin |
| 8_detect | SKIPPED | TC plugin |
| 9 | SKIPPED | TC plugin |
| 9_detect | SKIPPED | TC plugin |
| 10 | SKIPPED | TC plugin |
| 10_detect | SKIPPED | TC plugin |
| 11 | SKIPPED | TC plugin |
| 11_detect | SKIPPED | TC plugin |
| 12 | SKIPPED | TC plugin |
| 13 | SKIPPED | TC plugin |
| 13_detect | SKIPPED | TC plugin |
| 14 | SKIPPED | TC plugin |
| 14_detect | SKIPPED | TC plugin |

### ListerPlugins64

| Key | Classification | Detail |
| --- | --- | --- |
| $checksum$ | SKIPPED | TC plugin |
| 0 | SKIPPED | TC plugin |
| 1 | SKIPPED | TC plugin |
| 2 | SKIPPED | TC plugin |
| 3 | SKIPPED | TC plugin |
| 4 | SKIPPED | TC plugin |
| 5 | SKIPPED | TC plugin |
| 6 | SKIPPED | TC plugin |
| 7 | SKIPPED | TC plugin |
| 8 | SKIPPED | TC plugin |
| 9 | SKIPPED | TC plugin |
| 10 | SKIPPED | TC plugin |
| 11 | SKIPPED | TC plugin |
| 12 | SKIPPED | TC plugin |
| 13 | SKIPPED | TC plugin |
| 14 | SKIPPED | TC plugin |

### PackerPlugins64

| Key | Classification | Detail |
| --- | --- | --- |
| $checksum$ | SKIPPED | TC plugin |
| exts | SKIPPED | TC plugin |

### FileSystemPlugins

| Key | Classification | Detail |
| --- | --- | --- |
| Android | SKIPPED | TC plugin |
| Cloud | SKIPPED | TC plugin |
| MediaAudio2 | SKIPPED | TC plugin |
| Radmin | SKIPPED | TC plugin |
| Secure FTP | SKIPPED | TC plugin |
| Secure FTP Connections | SKIPPED | TC plugin |
| Virtual Panel | SKIPPED | TC plugin |
| WebDAV | SKIPPED | TC plugin |
| Восстановление файлов | SKIPPED | TC plugin |
| Журнал событий | SKIPPED | TC plugin |
| Переменные окружения | SKIPPED | TC plugin |
| Редактор реестра | SKIPPED | TC plugin |
| Службы | SKIPPED | TC plugin |
| Удаление программ | SKIPPED | TC plugin |
| Mega | SKIPPED | TC plugin |
| Буфер обмена | SKIPPED | TC plugin |

### FileSystemPlugins64

| Key | Classification | Detail |
| --- | --- | --- |
| $checksum$ | SKIPPED | TC plugin |
| Android | SKIPPED | TC plugin |
| Cloud | SKIPPED | TC plugin |
| MediaAudio2 | SKIPPED | TC plugin |
| Radmin | SKIPPED | TC plugin |
| Secure FTP | SKIPPED | TC plugin |
| Secure FTP Connections | SKIPPED | TC plugin |
| Virtual Panel | SKIPPED | TC plugin |
| WebDAV | SKIPPED | TC plugin |
| Восстановление файлов | SKIPPED | TC plugin |
| Журнал событий | SKIPPED | TC plugin |
| Переменные окружения | SKIPPED | TC plugin |
| Редактор реестра | SKIPPED | TC plugin |
| Службы | SKIPPED | TC plugin |
| Удаление программ | SKIPPED | TC plugin |
| Mega | SKIPPED | TC plugin |
| Буфер обмена | SKIPPED | TC plugin |

### MkDirHistory

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |
| 1 | SKIPPED | history/session data |
| 2 | SKIPPED | history/session data |
| 3 | SKIPPED | history/session data |
| 4 | SKIPPED | history/session data |
| 5 | SKIPPED | history/session data |
| 6 | SKIPPED | history/session data |
| 7 | SKIPPED | history/session data |
| 8 | SKIPPED | history/session data |
| 9 | SKIPPED | history/session data |
| 10 | SKIPPED | history/session data |
| 11 | SKIPPED | history/session data |
| 12 | SKIPPED | history/session data |
| 13 | SKIPPED | history/session data |
| 14 | SKIPPED | history/session data |
| 15 | SKIPPED | history/session data |
| 16 | SKIPPED | history/session data |
| 17 | SKIPPED | history/session data |
| 18 | SKIPPED | history/session data |
| 19 | SKIPPED | history/session data |
| 20 | SKIPPED | history/session data |

### SearchText

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |

### RenameTemplates

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |

### NewFileHistory

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |
| 1 | SKIPPED | history/session data |

### SearchName

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |
| 1 | SKIPPED | history/session data |

### SearchIn

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |

### Command line history

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |

### lefttabs

| Key | Classification | Detail |
| --- | --- | --- |
| 0_path | SKIPPED | history/session data |
| 0_options | SKIPPED | history/session data |
| 1_path | SKIPPED | history/session data |
| 1_options | SKIPPED | history/session data |
| activetab | SKIPPED | history/session data |

### RightHistory

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |
| 1 | SKIPPED | history/session data |
| 2 | SKIPPED | history/session data |
| 3 | SKIPPED | history/session data |
| 4 | SKIPPED | history/session data |
| 5 | SKIPPED | history/session data |
| 6 | SKIPPED | history/session data |
| 7 | SKIPPED | history/session data |
| 8 | SKIPPED | history/session data |
| 9 | SKIPPED | history/session data |
| 10 | SKIPPED | history/session data |
| 11 | SKIPPED | history/session data |
| 12 | SKIPPED | history/session data |
| 13 | SKIPPED | history/session data |
| 14 | SKIPPED | history/session data |
| 15 | SKIPPED | history/session data |
| 16 | SKIPPED | history/session data |
| 17 | SKIPPED | history/session data |
| 18 | SKIPPED | history/session data |
| 19 | SKIPPED | history/session data |
| 20 | SKIPPED | history/session data |
| 21 | SKIPPED | history/session data |
| 22 | SKIPPED | history/session data |
| 23 | SKIPPED | history/session data |
| 24 | SKIPPED | history/session data |
| 25 | SKIPPED | history/session data |
| 26 | SKIPPED | history/session data |
| 27 | SKIPPED | history/session data |
| 28 | SKIPPED | history/session data |
| 29 | SKIPPED | history/session data |
| 30 | SKIPPED | history/session data |
| 31 | SKIPPED | history/session data |
| 32 | SKIPPED | history/session data |
| 33 | SKIPPED | history/session data |
| 34 | SKIPPED | history/session data |
| 35 | SKIPPED | history/session data |
| 36 | SKIPPED | history/session data |
| 37 | SKIPPED | history/session data |
| 38 | SKIPPED | history/session data |
| 39 | SKIPPED | history/session data |
| 40 | SKIPPED | history/session data |
| 41 | SKIPPED | history/session data |
| 42 | SKIPPED | history/session data |
| 43 | SKIPPED | history/session data |
| 44 | SKIPPED | history/session data |
| 45 | SKIPPED | history/session data |
| 46 | SKIPPED | history/session data |
| 47 | SKIPPED | history/session data |
| 48 | SKIPPED | history/session data |
| 49 | SKIPPED | history/session data |
| 50 | SKIPPED | history/session data |
| 51 | SKIPPED | history/session data |
| 52 | SKIPPED | history/session data |
| 53 | SKIPPED | history/session data |
| 54 | SKIPPED | history/session data |
| 55 | SKIPPED | history/session data |
| 56 | SKIPPED | history/session data |
| 57 | SKIPPED | history/session data |
| 58 | SKIPPED | history/session data |
| 59 | SKIPPED | history/session data |
| 60 | SKIPPED | history/session data |
| 61 | SKIPPED | history/session data |
| 62 | SKIPPED | history/session data |
| 63 | SKIPPED | history/session data |
| 64 | SKIPPED | history/session data |
| 65 | SKIPPED | history/session data |
| 66 | SKIPPED | history/session data |
| 67 | SKIPPED | history/session data |
| 68 | SKIPPED | history/session data |
| 69 | SKIPPED | history/session data |
| 70 | SKIPPED | history/session data |
| 71 | SKIPPED | history/session data |
| 72 | SKIPPED | history/session data |
| 73 | SKIPPED | history/session data |
| 74 | SKIPPED | history/session data |
| 75 | SKIPPED | history/session data |
| 76 | SKIPPED | history/session data |
| 77 | SKIPPED | history/session data |
| 78 | SKIPPED | history/session data |
| 79 | SKIPPED | history/session data |
| 80 | SKIPPED | history/session data |
| 81 | SKIPPED | history/session data |
| 82 | SKIPPED | history/session data |
| 83 | SKIPPED | history/session data |
| 84 | SKIPPED | history/session data |
| 85 | SKIPPED | history/session data |
| 86 | SKIPPED | history/session data |
| 87 | SKIPPED | history/session data |
| 88 | SKIPPED | history/session data |
| 89 | SKIPPED | history/session data |
| 90 | SKIPPED | history/session data |
| 91 | SKIPPED | history/session data |
| 92 | SKIPPED | history/session data |
| 93 | SKIPPED | history/session data |
| 94 | SKIPPED | history/session data |
| 95 | SKIPPED | history/session data |
| 96 | SKIPPED | history/session data |
| 97 | SKIPPED | history/session data |
| 98 | SKIPPED | history/session data |
| 99 | SKIPPED | history/session data |
| 100 | SKIPPED | history/session data |
| 101 | SKIPPED | history/session data |
| 102 | SKIPPED | history/session data |
| 103 | SKIPPED | history/session data |
| 104 | SKIPPED | history/session data |
| 105 | SKIPPED | history/session data |
| 106 | SKIPPED | history/session data |
| 107 | SKIPPED | history/session data |
| 108 | SKIPPED | history/session data |
| 109 | SKIPPED | history/session data |
| 110 | SKIPPED | history/session data |
| 111 | SKIPPED | history/session data |
| 112 | SKIPPED | history/session data |
| 113 | SKIPPED | history/session data |
| 114 | SKIPPED | history/session data |
| 115 | SKIPPED | history/session data |
| 116 | SKIPPED | history/session data |
| 117 | SKIPPED | history/session data |
| 118 | SKIPPED | history/session data |
| 119 | SKIPPED | history/session data |
| 120 | SKIPPED | history/session data |
| 121 | SKIPPED | history/session data |
| 122 | SKIPPED | history/session data |
| 123 | SKIPPED | history/session data |
| 124 | SKIPPED | history/session data |
| 125 | SKIPPED | history/session data |
| 126 | SKIPPED | history/session data |
| 127 | SKIPPED | history/session data |
| 128 | SKIPPED | history/session data |
| 129 | SKIPPED | history/session data |
| 130 | SKIPPED | history/session data |
| 131 | SKIPPED | history/session data |
| 132 | SKIPPED | history/session data |
| 133 | SKIPPED | history/session data |
| 134 | SKIPPED | history/session data |
| 135 | SKIPPED | history/session data |
| 136 | SKIPPED | history/session data |
| 137 | SKIPPED | history/session data |
| 138 | SKIPPED | history/session data |
| 139 | SKIPPED | history/session data |
| 140 | SKIPPED | history/session data |
| 141 | SKIPPED | history/session data |
| 142 | SKIPPED | history/session data |
| 143 | SKIPPED | history/session data |
| 144 | SKIPPED | history/session data |
| 145 | SKIPPED | history/session data |
| 146 | SKIPPED | history/session data |
| 147 | SKIPPED | history/session data |
| 148 | SKIPPED | history/session data |
| 149 | SKIPPED | history/session data |
| 150 | SKIPPED | history/session data |
| 151 | SKIPPED | history/session data |
| 152 | SKIPPED | history/session data |
| 153 | SKIPPED | history/session data |
| 154 | SKIPPED | history/session data |
| 155 | SKIPPED | history/session data |
| 156 | SKIPPED | history/session data |
| 157 | SKIPPED | history/session data |
| 158 | SKIPPED | history/session data |
| 159 | SKIPPED | history/session data |
| 160 | SKIPPED | history/session data |
| 161 | SKIPPED | history/session data |
| 162 | SKIPPED | history/session data |
| 163 | SKIPPED | history/session data |
| 164 | SKIPPED | history/session data |
| 165 | SKIPPED | history/session data |
| 166 | SKIPPED | history/session data |
| 167 | SKIPPED | history/session data |
| 168 | SKIPPED | history/session data |
| 169 | SKIPPED | history/session data |
| 170 | SKIPPED | history/session data |
| 171 | SKIPPED | history/session data |
| 172 | SKIPPED | history/session data |
| 173 | SKIPPED | history/session data |
| 174 | SKIPPED | history/session data |
| 175 | SKIPPED | history/session data |
| 176 | SKIPPED | history/session data |
| 177 | SKIPPED | history/session data |
| 178 | SKIPPED | history/session data |
| 179 | SKIPPED | history/session data |
| 180 | SKIPPED | history/session data |
| 181 | SKIPPED | history/session data |
| 182 | SKIPPED | history/session data |
| 183 | SKIPPED | history/session data |
| 184 | SKIPPED | history/session data |
| 185 | SKIPPED | history/session data |
| 186 | SKIPPED | history/session data |
| 187 | SKIPPED | history/session data |
| 188 | SKIPPED | history/session data |
| 189 | SKIPPED | history/session data |
| 190 | SKIPPED | history/session data |
| 191 | SKIPPED | history/session data |
| 192 | SKIPPED | history/session data |
| 193 | SKIPPED | history/session data |
| 194 | SKIPPED | history/session data |
| 195 | SKIPPED | history/session data |
| 196 | SKIPPED | history/session data |
| 197 | SKIPPED | history/session data |
| 198 | SKIPPED | history/session data |

### LeftHistory

| Key | Classification | Detail |
| --- | --- | --- |
| 0 | SKIPPED | history/session data |
| 1 | SKIPPED | history/session data |
| 2 | SKIPPED | history/session data |
| 3 | SKIPPED | history/session data |
| 4 | SKIPPED | history/session data |
| 5 | SKIPPED | history/session data |
| 6 | SKIPPED | history/session data |
| 7 | SKIPPED | history/session data |
| 8 | SKIPPED | history/session data |
| 9 | SKIPPED | history/session data |
| 10 | SKIPPED | history/session data |
| 11 | SKIPPED | history/session data |
| 12 | SKIPPED | history/session data |
| 13 | SKIPPED | history/session data |
| 14 | SKIPPED | history/session data |
| 15 | SKIPPED | history/session data |
| 16 | SKIPPED | history/session data |
| 17 | SKIPPED | history/session data |
| 18 | SKIPPED | history/session data |
| 19 | SKIPPED | history/session data |
| 20 | SKIPPED | history/session data |
| 21 | SKIPPED | history/session data |
| 22 | SKIPPED | history/session data |
| 23 | SKIPPED | history/session data |
| 24 | SKIPPED | history/session data |
| 25 | SKIPPED | history/session data |
| 26 | SKIPPED | history/session data |
| 27 | SKIPPED | history/session data |
| 28 | SKIPPED | history/session data |
| 29 | SKIPPED | history/session data |
| 30 | SKIPPED | history/session data |
| 31 | SKIPPED | history/session data |
| 32 | SKIPPED | history/session data |
| 33 | SKIPPED | history/session data |
| 34 | SKIPPED | history/session data |
| 35 | SKIPPED | history/session data |
| 36 | SKIPPED | history/session data |
| 37 | SKIPPED | history/session data |
| 38 | SKIPPED | history/session data |
| 39 | SKIPPED | history/session data |
| 40 | SKIPPED | history/session data |
| 41 | SKIPPED | history/session data |
| 42 | SKIPPED | history/session data |
| 43 | SKIPPED | history/session data |
| 44 | SKIPPED | history/session data |
| 45 | SKIPPED | history/session data |
| 46 | SKIPPED | history/session data |
| 47 | SKIPPED | history/session data |
| 48 | SKIPPED | history/session data |
| 49 | SKIPPED | history/session data |
| 50 | SKIPPED | history/session data |
| 51 | SKIPPED | history/session data |
| 52 | SKIPPED | history/session data |
| 53 | SKIPPED | history/session data |
| 54 | SKIPPED | history/session data |
| 55 | SKIPPED | history/session data |
| 56 | SKIPPED | history/session data |
| 57 | SKIPPED | history/session data |
| 58 | SKIPPED | history/session data |
| 59 | SKIPPED | history/session data |
| 60 | SKIPPED | history/session data |
| 61 | SKIPPED | history/session data |
| 62 | SKIPPED | history/session data |
| 63 | SKIPPED | history/session data |
| 64 | SKIPPED | history/session data |
| 65 | SKIPPED | history/session data |
| 66 | SKIPPED | history/session data |
| 67 | SKIPPED | history/session data |
| 68 | SKIPPED | history/session data |
| 69 | SKIPPED | history/session data |
| 70 | SKIPPED | history/session data |
| 71 | SKIPPED | history/session data |
| 72 | SKIPPED | history/session data |
| 73 | SKIPPED | history/session data |
| 74 | SKIPPED | history/session data |
| 75 | SKIPPED | history/session data |
| 76 | SKIPPED | history/session data |
| 77 | SKIPPED | history/session data |
| 78 | SKIPPED | history/session data |
| 79 | SKIPPED | history/session data |
| 80 | SKIPPED | history/session data |
| 81 | SKIPPED | history/session data |
| 82 | SKIPPED | history/session data |
| 83 | SKIPPED | history/session data |
| 84 | SKIPPED | history/session data |
| 85 | SKIPPED | history/session data |
| 86 | SKIPPED | history/session data |
| 87 | SKIPPED | history/session data |
| 88 | SKIPPED | history/session data |
| 89 | SKIPPED | history/session data |
| 90 | SKIPPED | history/session data |
| 91 | SKIPPED | history/session data |
| 92 | SKIPPED | history/session data |
| 93 | SKIPPED | history/session data |
| 94 | SKIPPED | history/session data |
| 95 | SKIPPED | history/session data |
| 96 | SKIPPED | history/session data |
| 97 | SKIPPED | history/session data |
| 98 | SKIPPED | history/session data |
| 99 | SKIPPED | history/session data |
| 100 | SKIPPED | history/session data |
| 101 | SKIPPED | history/session data |
| 102 | SKIPPED | history/session data |
| 103 | SKIPPED | history/session data |
| 104 | SKIPPED | history/session data |
| 105 | SKIPPED | history/session data |
| 106 | SKIPPED | history/session data |
| 107 | SKIPPED | history/session data |
| 108 | SKIPPED | history/session data |
| 109 | SKIPPED | history/session data |
| 110 | SKIPPED | history/session data |
| 111 | SKIPPED | history/session data |
| 112 | SKIPPED | history/session data |
| 113 | SKIPPED | history/session data |
| 114 | SKIPPED | history/session data |
| 115 | SKIPPED | history/session data |
| 116 | SKIPPED | history/session data |
| 117 | SKIPPED | history/session data |
| 118 | SKIPPED | history/session data |
| 119 | SKIPPED | history/session data |
| 120 | SKIPPED | history/session data |
| 121 | SKIPPED | history/session data |
| 122 | SKIPPED | history/session data |
| 123 | SKIPPED | history/session data |
| 124 | SKIPPED | history/session data |
| 125 | SKIPPED | history/session data |
| 126 | SKIPPED | history/session data |
| 127 | SKIPPED | history/session data |
| 128 | SKIPPED | history/session data |
| 129 | SKIPPED | history/session data |
| 130 | SKIPPED | history/session data |
| 131 | SKIPPED | history/session data |
| 132 | SKIPPED | history/session data |
| 133 | SKIPPED | history/session data |
| 134 | SKIPPED | history/session data |
| 135 | SKIPPED | history/session data |
| 136 | SKIPPED | history/session data |
| 137 | SKIPPED | history/session data |
| 138 | SKIPPED | history/session data |
| 139 | SKIPPED | history/session data |
| 140 | SKIPPED | history/session data |
| 141 | SKIPPED | history/session data |
| 142 | SKIPPED | history/session data |
| 143 | SKIPPED | history/session data |
| 144 | SKIPPED | history/session data |
| 145 | SKIPPED | history/session data |
| 146 | SKIPPED | history/session data |
| 147 | SKIPPED | history/session data |
| 148 | SKIPPED | history/session data |
| 149 | SKIPPED | history/session data |
| 150 | SKIPPED | history/session data |
| 151 | SKIPPED | history/session data |
| 152 | SKIPPED | history/session data |
| 153 | SKIPPED | history/session data |
| 154 | SKIPPED | history/session data |
| 155 | SKIPPED | history/session data |
| 156 | SKIPPED | history/session data |
| 157 | SKIPPED | history/session data |
| 158 | SKIPPED | history/session data |
| 159 | SKIPPED | history/session data |
| 160 | SKIPPED | history/session data |
| 161 | SKIPPED | history/session data |
| 162 | SKIPPED | history/session data |
| 163 | SKIPPED | history/session data |
| 164 | SKIPPED | history/session data |
| 165 | SKIPPED | history/session data |
| 166 | SKIPPED | history/session data |
| 167 | SKIPPED | history/session data |
| 168 | SKIPPED | history/session data |
| 169 | SKIPPED | history/session data |
| 170 | SKIPPED | history/session data |
| 171 | SKIPPED | history/session data |
| 172 | SKIPPED | history/session data |
| 173 | SKIPPED | history/session data |
| 174 | SKIPPED | history/session data |
| 175 | SKIPPED | history/session data |
| 176 | SKIPPED | history/session data |
| 177 | SKIPPED | history/session data |
| 178 | SKIPPED | history/session data |
| 179 | SKIPPED | history/session data |
| 180 | SKIPPED | history/session data |
| 181 | SKIPPED | history/session data |
| 182 | SKIPPED | history/session data |
| 183 | SKIPPED | history/session data |
| 184 | SKIPPED | history/session data |
| 185 | SKIPPED | history/session data |
| 186 | SKIPPED | history/session data |
| 187 | SKIPPED | history/session data |
| 188 | SKIPPED | history/session data |
| 189 | SKIPPED | history/session data |
| 190 | SKIPPED | history/session data |
| 191 | SKIPPED | history/session data |
| 192 | SKIPPED | history/session data |
| 193 | SKIPPED | history/session data |
| 194 | SKIPPED | history/session data |
| 195 | SKIPPED | history/session data |

## Summary

| Category | Keys |
| --- | --- |
| MAPPED | 24 |
| IMPLEMENTED | 6 |
| SKIPPED - TC internal | 803 |
| SKIPPED - history/session data | 493 |
| SKIPPED - TC plugin | 182 |
| SKIPPED - already covered by a different FC mechanism | 93 |
| SKIPPED - path into TC install | 20 |
| SKIPPED - obsolete | 15 |
| SKIPPED - needs unsupported subsystem | 5 |
| SKIPPED - language/localization | 2 |
| NEW-SETTING | 166 |
| **Total** | **1809** |

## Top 20 NEW-SETTING candidates

Ranked by user value (how often the option changes day-to-day behaviour), highest first.

| # | Suggested FC key | Source TC keys |
| --- | --- | --- |
| 1 | `behavior/singleClickOpen` | Configuration:SingleClickStart |
| 2 | `navigation/alwaysGoToRoot` | Configuration:AlwaysToRoot |
| 3 | `behavior/renameSelectsBaseName` | Configuration:RenameSelOnlyName |
| 4 | `view/alignExtensions` | Configuration:Aligned extension |
| 5 | `behavior/inplaceRenamePreservesPath` | Configuration:InplaceRenamePath |
| 6 | `view/quickSearchAutoFilter` | Configuration:QuickSearchAutoFilter |
| 7 | `tabs/limit` | Configuration:DirTabLimit |
| 8 | `tree/separateTree` | Configuration:SeparateTree |
| 9 | `operations/copyStreams` | Configuration:CopyStreams |
| 10 | `operations/copyComments` | Configuration:CopyComments |
| 11 | `operations/copyDirectoryTimestamps` | Configuration:CopyDirTimeStamp |
| 12 | `archives/rememberLastPassword` | Packer:RememberLastPassword |
| 13 | `compare/verticalLayout` | Configuration:CompareVertical |
| 14 | `operations/warnMissingExtensions` | Configuration:WarnMissingExtensions |
| 15 | `updates/autoCheck` | Configuration:AutoUpdateCheck |
| 16 | `view/customViewModes` | ViewModes:0_name, ViewModes:0_icon, ViewModes:0_options, ViewModes:1_name, ViewModes:1_icon, ViewModes:1_options, ViewModes:2_name, ViewModes:2_icon, ViewModes:2_options |
| 17 | `view/iconOverlays` | Configuration:IconOverlays |
| 18 | `view/shellExtensionIcons` | Configuration:ShellExtIcons |
| 19 | `tabs/lockedTabChange` | Configuration:LockedTabChange |
| 20 | `behavior/trayIcon` | Configuration:TrayIcon |

## Post-matrix note (packer follow-up)

- `Packer 7zSolid` -> `archives/sevenZipSolid` and `Packer 7zThreads` ->
  `archives/sevenZipThreads` are implemented as well (external `7z.exe` path;
  see `docs/TC-SETTINGS-PORT-REPORT.md`).
- `Packer LinuxCompatible` is **not** implementable: `7z.exe` normalizes
  stored paths to `\` on Windows and offers no separator switch, while the
  in-process writers already store `/` unconditionally.

