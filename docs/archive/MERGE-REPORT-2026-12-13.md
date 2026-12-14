# Merge report — branch `fix/context-menu` (13 Dec 2026)

Purpose: everything done in this session that is **not yet in `main`**,
so the two agent branches (`fix/context-menu` and, presumably,
`feat/fc-complete-b1-b10`) can be merged into one patch with minimal
friction. Read this first during the merge.

## Topology

| Item | Value |
|---|---|
| Branch | `fix/context-menu` (pushed: `origin/fix/context-menu`) |
| Base | `main` @ `5631a39` (exactly the parent of the branch's first commit) |
| Head | `deb323f` (4 commits, see below) |
| Worktree | `D:\Code\FileCommander-context-menu` (session cwd) |
| Test shortcut | `D:\Code\FileCommander\FileCommander-context-menu.lnk` → worktree build exe. The original `FileCommander.lnk` still points at the main checkout build — untouched. |
| Diff vs base | 10 files, +2448/−158 (see file table) |

The other agent's worktree (`feat/fc-complete-b1-b10`) was also based
on `5631a39`, so the merge base is clean. Expect conflicts only where
both branches edited the same functions (see "Conflict map").

## Already in `main` (do NOT re-apply)

These landed directly on `main` earlier today and are the branch base:

- `5d3c627` — Middle toolbar: strip inside the left container under the
  panel "+" button, fixed 40px thickness, splitter-state migration.
- `5631a39` — Places/tree speedups (dirty-flag refresh, debounced icons,
  cached volumes/MTP, multi-root directory tree with walk cache),
  red new-item highlighting in panels/tree, the native image viewer
  (`ImageDecodeService` + `ImageViewerWidget` inside `ViewerWindow`,
  folder navigation, slideshow, Ctrl+Q follow), PDF tab removal,
  context-menu round 1 (subclass forwarding, invoke fields,
  NewFolder/rename/cut/copy/paste/delete verb interceptions, builtin
  New Folder/New File/Terminal items), Delete-key-always-mirrors-F8,
  synthetic ".." row, Flat View Ctrl+B + exit-to-cursor semantics.

## Branch commits (the actual merge payload)

### 1. `0ce223f` — Fix remaining shell context menu items

Files: `ShellContextMenu.{h,cpp}`, `MainWindow.{h,cpp}`,
`PanelWidget.{h,cpp}`, `ContextMenuItems.cpp`, tests.

- Owner-window subclass installed for the whole tracking+invoke
  lifetime; menu destroyed **after** `InvokeCommand` (cascade
  handlers resolve picked items against the live `HMENU` — destroying
  it first made New >/Open With/Send To silently fail).
- Invoke: synchronous (no ASYNC masks), `lpDirectory` ANSI+Wide,
  `ptInvokePoint`, Shift/Ctrl snapshots; query flags gain
  `CMF_SYNCCASCADEMENU`, `CMF_CANRENAME`, shift-gated
  `CMF_EXTENDEDVERBS`; `GCS_VERBW` fallback in verb lookup.
- Builtin New Folder/New File/Open Terminal Here entries inserted
  into the native menu as reserved-id custom items (work from any
  click, incl. full folders); fallback Qt menu activates the clicked
  panel before `exec()`, offers creation entries for file clicks too,
  and its Tags submenu encoding no longer collides with custom-item
  indices (negative namespace `-tagCount+i`).
- `createFolderIn`/`createFileIn`/`openTerminal` refactor: shared
  name validation with re-prompting, `New file.txt` prefill, exists
  checks (`NewOnly` for files — no more silent truncation),
  terminal verified launch with `wt → cmd` fallback.
- Custom context-menu item failures now surface in the status bar
  instead of only `qWarning`.
- Tree-list right-click now selects the clicked node (fixed again in
  commit 3 to be conditional).

### 2. `326bc02` — Finish context-menu fixes (fake site, ShellNew, RAII)

Files: `ShellContextMenu.{h,cpp}`, `MainWindow.{h,cpp}`,
`PanelWidget.{h,cpp}`.

- Fake browser site (`IServiceProvider`/`IFolderView`/`IShellBrowser`/
  `IOleWindow` stubs, `IObjectWithSite::SetSite`) for the menu object:
  Win11 background static verbs (Git Bash/File Pilot "here") resolve
  the folder through the site; without it they fail with
  `0x80070483`. `CMF_EXPLORE` dropped for background queries on
  Windows 11+. `SetLastError` reset before tracking so ESC-cancel is
  no longer misread as display failure; zero-item shell menus fall
  back to the Qt menu; outgoing subclass state is stack-saved
  (nested menus cannot strand the owner on the subclass).
- Multi-parent selections (Flat) no longer feed child PIDLs from
  several folders to the first folder's menu — clean fallback instead.
- ShellNew items (verb = extension, e.g. `.txt`) are intercepted:
  name is prompted, content resolved by the standard priority
  `FileName > Data > NullFile` with ProgID-key fallback, Templates
  search and env expansion; new file ends up selected. `.lnk` and the
  `link` verb route to our own shortcut creation.
- Remaining invoked-verb failures surface `invokeFailed` in the
  outcome and a status-bar message instead of silence.
- Fallback creation actions are freshly bound to the clicked folder
  (or clicked file's parent), incl. Git Bash when installed;
  tree-list selection fixup is conditional (multi-selection preserved)
  and group/`..` right-clicks no longer clear the selection.

### 3. `f029e09` — Keep selection on the created file; double the new-item dialog

Files: `MainWindow.cpp`, `PanelWidget.{h,cpp}`, tests.

- Root cause of "selection flashes and drops": the directory watcher
  reloads the folder right after creation, and the model reset lost
  the just-selected file. Reloads now capture the outgoing selection
  by path and restore it exact-by-path afterwards (explicit
  `queueSelectPath` from create flows still wins). New test
  `selectionPreservedAcrossRefresh`.
- New Folder/New File prompt is an explicit `QInputDialog` instance
  resized to 2× its default size.

### 4. `deb323f` — Disk Analyzer WinDirStat upgrade

Files: `DiskAnalyzerDialog.{h,cpp}`, `MainWindow.cpp`, tests.
(No new files; everything inside the existing dialog.)

- **Parallel scan**: directory workers (2..8 threads) over a shared
  LIFO queue, batch merges under one mutex per directory; `deque`
  records (address-stable), atomic progress counters preserved,
  cooperative cancellation preserved. Junctions/directory symlinks
  still never followed; symlink *files* still excluded (pre-existing).
- **Extension ranking/colors (WinDirStat-faithful)**: WinDirStat has
  no categories — extensions are ranked by bytes and colored from
  its 18-color equalized palette (ranks ≥18 share grey). Folder
  tiles use its 8-color branch palette. Per-directory top-24 direct
  files are retained (bounded, global cap 400k entries) so treemap
  shows individual file tiles + an aggregate "Files" remainder tile.
- **Extension legend** (Extension/Size/%/Files, color swatches):
  selection highlights matching file tiles in the treemap (others
  dimmed, matches get a white outline); double-click filters the
  largest-files table by that extension (incl. empty-extension).
- **Directories tab**: current folder's children (size, %, file
  count), synced with treemap drill-down.
- **Cleanup actions** on treemap tiles and both tables: Open,
  Open Containing Folder (`explorer /select`), Open Terminal Here,
  Open Git Bash Here (when `git-bash.exe` is found), Copy Path,
  Delete to Recycle Bin (confirm → signal → main window's operation
  queue → delayed rescan of the analyzer).
- **Controls**: editable root path + Browse + Rescan, Exclude
  patterns field (semicolon wildcard masks, persisted), dialog
  geometry + splitter state persisted (`done()`).
- First DiskAnalyzer test (`diskAnalyzerShowsLegendAndTables`).

## Files changed by the branch (10)

| File | Why it changed |
|---|---|
| `src/fcwin/src/ShellContextMenu.cpp` (+716) | subclass through invoke, fake site, verb interception, query/invoke flags, multi-parent guard, diagnostics log |
| `src/fcwin/include/fcui/../ShellContextMenu.h` | outcome fields (`createFolderRequested`, `shellVerb`, `invokeFailed`) |
| `src/fcui/src/DiskAnalyzerDialog.cpp` (+1118) | parallel scan, categories/legend, directories tab, cleanup menus, path/exclude controls |
| `src/fcui/include/fcui/DiskAnalyzerDialog.h` | signals (`recycle/terminal/gitBashRequested`), new widgets/models |
| `src/fcui/src/MainWindow.cpp` (+517) | context-menu outcome dispatch, create*In/openTerminalIn/openGitBashIn, analyzer signal wiring |
| `src/fcui/include/fcui/MainWindow.h` | `createFolderIn/createFileIn/createTemplatedFileIn/openTerminalIn/openGitBashIn` decls |
| `src/fcui/src/PanelWidget.cpp` | tree-list conditional selection fixup, group/`..` selection preservation, selection restore on reload, `queueSelectPath/selectPathsExact` |
| `src/fcui/include/fcui/PanelWidget.h` | `toggleFlatView` public (already in base? made public in `5631a39` round — verify), `queueSelectPath` public |
| `src/fcui/src/ContextMenuItems.cpp` | launch failures surface in status bar/dialog |
| `tests/unit/tst_panelwidget.cpp` (+79 net) | `diskAnalyzerShowsLegendAndTables`, `selectionPreservedAcrossRefresh` (+ earlier-branch tests already in base) |

No CMake changes needed in this branch (no new files).

## Conflict map vs the other branch (likely hotspots)

Both branches base on `5631a39`. Expect textual conflicts mainly in:

1. **`tests/unit/tst_panelwidget.cpp`** — slot declarations + appended
   test functions at the end of the slot list / file. Resolution:
   keep both slot lists and all test bodies; order doesn't matter.
2. **`src/fcui/src/MainWindow.cpp`** — context-menu handler
   (`connectPanel`, ~650–980), `createFolderIn/createFileIn/
   createTemplatedFileIn` (~1700–1950), `openTerminalIn/openGitBashIn`
   (~3900), `openDiskAnalyzer` (~3110). If the other branch touched
   panel actions/menus, resolve per-function (ours are additive
   branches inside the handler chain; keep the dispatch order:
   createFolderRequested > shellVerb > builtin range > tags > matching).
3. **`src/fcui/src/PanelWidget.cpp`** — `showContextMenu` (~2340),
   `loadDirectory` finish (~3230, selection capture), `activateIndex`
   (already in base), flat-exit in `setViewMode` (already in base).
4. **`src/fcui/include/fcui/MainWindow.h` / `PanelWidget.h`** —
   declaration lists; additive, low risk.
5. **`src/fcwin/src/ShellContextMenu.cpp`** — only this branch touched
   it (verify on the other side); if untouched there, take ours wholesale.

Not touched by this branch (safe): `SettingsDialog.*` (only via base),
`ToolbarHost.*`, `FileTableModel.*` (via base), `fcsearch/fcops/fccore`,
all `CMakeLists.txt`, packaging.

## Settings keys introduced by this branch

- `diskAnalyzer/excludeDirs` (string, exclude mask text)
- `diskAnalyzer/geometry`, `diskAnalyzer/splitter` (dialog state)
- Env var (not a setting): `FC_SHELLMENU_LOG=1` enables
  `%TEMP%\filecommander-shellmenu.log` diagnostics in shell menus.

(Pre-branch keys from `5631a39` for reference: `viewer/cacheMb`,
`viewer/slideshowIntervalSec`, `view/highlightNewItems`,
`view/highlightNewMaxAgeHours`, `shortcuts/flatView`,
`layout/splitterContainerV1`.)

## Verification status at branch tip (`deb323f`)

- `tst_panelwidget`: **62 passed, 0 failed** (worktree build,
  `build/msvc-release/tests/unit/tst_panelwidget.exe`).
- Other test targets (`tst_filetablemodel`, `tst_fcsearch`, …) were
  **not** run this session — run full `ctest` after merging.
- App builds in the worktree; shortcut
  `FileCommander-context-menu.lnk` points at
  `D:\Code\FileCommander-context-menu\build\msvc-release\apps\filecommander\filecommander.exe`.
  The main-checkout shortcut still points at the main build (untouched).
- Manual checks already done by the user across the session:
  folder creation, file creation with name prompt, Git Bash,
  selection staying on created file. Still worth a pass after merge:
  shell menu Properties/Open With/Send To leaves, terminal from a
  file in a full folder, tree-list multi-select right-click.

## Deferred / known limitations (not in this branch)

- Packaged Win11 `IExplorerCommand` verbs (modern menu items) invoked
  via the classic aggregator may still no-op without a real site +
  selection array; failures now surface in the status bar and log.
  Direct `IExplorerCommand::Invoke(IShellItemArray)` enumeration
  (Files-app approach) is a possible follow-up.
- Disk Analyzer: NTFS-MFT fast finder, hardlink adjustment/free-space
  pseudo-items, duplicate finder, live treemap growth during scan,
  cushion shading (tiles are flat colors).
- `matchingContextMenuItems` still classifies archive/VFS paths via
  `QFileInfo::isDir()` (folders inside archives misclassify as files).
- ShellNew `Command`/`Handler` template types (e.g. `.lnk` wizard
  templates beyond shortcut creation) are not reproduced; empty-file
  and `Data`/`FileName` templates are.
