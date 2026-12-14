# Total Commander settings port - report (2026-12-14)

Source: `E:\TCPU` (Total Commander-based build, read-only). Reference data:
`E:\TCPU\TCPU_настройки_и_ключи.txt` (21 290 INI rows, 1 809 of them in
`Wincmd.ini`). Per-key classification lives in `docs/TC-SETTINGS-MATRIX.md`.

## Delivered

### 1. Settings dialog redesign

The horizontal `QTabWidget` was replaced by a vertical grouped page tree
(`View`, `Panels`, `Files`, `Tools`, `Interface`, `System`) with a search box
that filters pages by their title and by the captions of their controls, and
focuses the first matching control when a page is opened. The last opened page
is restored on the next run.

### 2. Values imported from TCPU

`fc::TcSettingsImport` reads `Wincmd.ini` (UTF-16/UTF-8/ANSI), converts TC
values to FC values and reports every mappable key. A scan of the real TCPU
installation yields **23 mappable settings**; **16 were applied** to the active
profile (the rest already had the same value). The previous profile file was
kept as `FileCommander.ini.bak-20261214-121335`.

The same engine is available in the dialog (Settings -> Total Commander) and
from the command line:

    filecommander.exe --import-tc E:\TCPU\Wincmd.ini [--apply]

### 3. TC color schemes as themes

All **31** Impomezia color schemes shipped with TCPU are converted into
File Commander custom themes (`src/fcui/resources/tc_themes/*.json`,
`fc::TcColorScheme`, `ThemeManager::applyCustom`). `[Colors] RedirectSection`
of `Wincmd.ini` is imported too, so the TCPU scheme (`01 PowerUser`) becomes
the active custom theme. TC color filters are converted into File Commander
file-color rules when their masks are plain wildcards.

### 4. Usercmd.ini imported

`fc::importTcUsercmdFile` converts TC user commands into toolbar buttons. The
real `E:\TCPU\Usercmd.ini` produced **218 commands** (2 skipped: one empty
entry and one unmapped `cm_*` command). They were imported into **8 compact
bottom toolbars** of 30 buttons each; `toolbars.xml` was backed up as
`toolbars.xml.bak-20261214-122237` first. Available in the dialog and as:

    filecommander.exe --import-usercmd E:\TCPU\Usercmd.ini [--apply]

### 5. New settings with real behaviour

| Setting | Effect |
| --- | --- |
| `panels/showCentury` | Four-digit year in the Modified column |
| `panels/dirBrackets` | Directory names shown as `[name]` |
| `panels/spaceMovesDown` | Space marks and advances (TC behaviour) or marks in place |
| `panels/historyLen` | Number of entries kept in the recent-folders history |
| `layout/statusBar` | Show/hide the status bar |
| `layout/tabHeader` | Show/hide the tab header row |
| `operations/useRecycleBin` | Delete goes to the Recycle Bin or deletes permanently |
| `viewer/wordWrap` | Wrap long lines in the text viewer |
| `viewer/shrinkToFit` | Shrink large images to fit the viewer |
| `viewer/centerImage` | Center images in the viewer |
| `viewer/marginsPx` | Content margin in the text/image viewer |
| `archives/zipCompressionLevel` | Default ZIP compression level (0-9) |
| `archives/verifyAfterCreate` | Verify a created archive |
| `archives/sevenZipSolid` | `-ms=on/off` for 7z.exe |
| `archives/sevenZipThreads` | `-mmt=N` for 7z.exe (0 = default) |

## What cannot be implemented yet, and why

Counts from the matrix (1 809 `Wincmd.ini` keys): 25 MAPPED, 8 IMPLEMENTED,
166 NEW-SETTING, 1 612 SKIPPED.

- **Language/localization (2 keys)** - File Commander has no translation
  catalogs in the tree (the UI strings are source English; `translations/` was
  removed). Porting TC's language selection would first need an i18n catalog
  pipeline and an actual Russian translation; there is nothing to switch yet.
- **TC plugin configuration (182 keys)** - `PackerPlugins`, `ContentPlugins`,
  `ListerPlugins`, `FileSystemPlugins` and their `64` variants point at Total
  Commander plugin DLLs. File Commander hosts only WDX/WLX at runtime; WCX
  packers and WFX file systems are probe-only.
- **TC internal data (803 keys)** - install paths, first-run flags, button-bar
  caches, per-resolution font/layout sections, icon-library DLLs, menu and
  language file names, log options, and other TC-only bookkeeping.
- **History/session data (493 keys)** - TC's own folder, command-line, rename
  and button-bar histories plus window layout state. File Commander keeps its
  own per-profile history and smart workspace, so importing TC's would fight
  the existing session restore.
- **Already covered by another FC mechanism (92 keys)**.
- **Paths into the TC installation (20 keys)** - `Editor`, `Viewer`,
  `IViewPath`, `DriveLib`, `pluginbasedir`, icon libraries. They are skipped
  with a warning: importing them would point File Commander at TC's own tools.
- **Obsolete (15 keys)**.
- **Needs an unsupported subsystem (5 keys)** - Everything integration,
  multimedia/RTF/HTML rendering in the viewer, Explorer preview/thumbnail
  providers, WLX preload filters, TC drive-icon libraries.
- **Lister specifics that do not map** - `BmpStartup` (the page is chosen by
  content), `HTMLasText` (no HTML renderer), `Multimedia` (no playback),
  `RTF`, `LinkBraces`, `ModeByfileType`, `SearchGoBack`, `binwidth`/`textwidth`
  (hex view has no settings contract), `OldDefaultFonts`, and the lister's
  own overwrite prompts (the viewer has its own save funnel).
- **Packer specifics** - `LinuxCompatible`: 7z.exe normalizes stored paths to
  `\` on Windows and offers no separator switch, while the in-process writers
  already store `/` unconditionally, so there is nothing to toggle. For
  libarchive's 7z writer the `threads` option only affects the zstd encoder,
  so `sevenZipThreads` has a measurable effect only through 7z.exe.
  `sevenZipSolid` cannot be set in libarchive (its 7z writer has no solid
  option).
- **Usercmd specifics** - `iconic=` has no equivalent (ignored with a
  warning), TC-only placeholders (`%S`, `%M`, `%O`, ...) are passed literally
  with a warning, `%COMMANDER_PATH%` is kept literally (216 commands) instead
  of being rewritten to an invalid FC path, and 17 `cmd=` values contain a
  whole command line instead of a single executable, so they are imported
  verbatim and may need manual editing. `openbar` pseudo-commands are TC
  internal.
- **Color scheme specifics** - filter masks starting with `>` reference TC
  saved searches, not wildcards: they are stored in the scheme JSON but not
  applied as File Commander file colors.

## Semantics worth knowing

- `PanelsVertical=1` (panels stacked) becomes `layout/orientation =
  Qt::Vertical`; `0` becomes `Qt::Horizontal`.
- `ShowHiddenSystem` is a TC bit mask (hidden/system) collapsed into the
  single `behavior/showHidden` switch.
- `DarkMode` 0/1/2 = light/dark/follow Windows. When a `[Colors]` scheme is
  present it wins over `DarkMode` (theme `custom`).
- `Savepanels` maps to smart-workspace restore and `GetDirSize` to folder-size
  calculation - closest equivalents, not exact twins.
- `OverwriteFiles=1` (ask) maps to the conflict policy `ask`, `0` to
  `overwrite`.
- Fonts come from `[AllResolutions]` (resolution-specific sections are
  skipped); sizes are clamped to 6..24 pt.
