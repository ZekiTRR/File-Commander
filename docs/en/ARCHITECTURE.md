# FileCommander architecture

FileCommander is a native Windows file manager: C++23, Qt 6 Widgets, MSVC.
The UI is two-panel based (4-panel mode is an option); every file operation
goes through an asynchronous queue with an undo journal.

## Modules

```
apps/filecommander   main(): QApplication, AUMID, crash dump, Settings,
                     ThemeManager, single-instance (QLocalServer),
                     QTranslator (<exe>/translations)
        │
fcui                 MainWindow, PanelWidget/PanelTabs, FileTableModel,
                     FileItemDelegate, DirectoryTree*, dialogs, ViewerWindow,
                     PreviewPane, IconService, LuaScriptEngine, Toolbar*, Git*
        ├───────────────────────────────┐
fcops               Operation/OperationQueue        fcsearch
copy, move, delete, Recycle Bin,  SearchEngine (live walk),
archives, undo journal, queue,    FileIndex (SQLite FTS5 + USN)
snapshot+JSONL
        ├───────────────┬───────────────┐
fpfs                 fcwin
archives: ZIP/TAR/GZ/ Win32/Shell + VFS: DirectoryReader, FileOps,
ISO/CAB/RAR/7Z/XZ/   shell integration, watchers, VfsProvider
BZIP2, archive://   (WebDAV/FTP/SFTP/MTP/Registry/SMB/WSL/Libraries)
        └───────────────┬───────────────┘
fccore               Entry, DirectorySnapshot (UTF-16 arena),
                     PathUtils, NaturalCompare, CancelToken, Settings
```

Vendored libraries (`third_party/`, statically linked): miniz, libarchive
(+zlib/xz/bzip2), libssh2, Lua. Details and licenses: [third_party.md](../third_party.md).

## Modules in brief

| Module | Purpose |
|---|---|
| `fccore` | Base types: `Entry`, immutable `DirectorySnapshot` with all names in one UTF-16 arena, path helpers, natural sort, cancel tokens, INI settings. |
| `fcwin` | Win32/Shell and VFS: directory reading, file operations, icons, context menu, watchers, hashing, WIC images, PE inspector, USN, crash dumps, Jump List, WDX/WLX hosts, WebDAV/FTP/SFTP/MTP/Registry/SMB/WSL/Libraries providers. |
| `fpfs` | Archives: `ArchiveProvider` (open/list/read/extract/verify/create/repack), `archive://` paths. Backends: own ZIP/TAR/GZ/ISO parsers, CAB via FDI, RAR via `unrar64.dll`, 7Z/XZ/BZIP2 and encrypted ZIP via libarchive, external `7z.exe` for AES/multi-volume 7z, user-defined MultiArc archivers. |
| `fcops` | `Operation` (Copy/Move/Delete/Recycle/CreateDirectory/Wipe/Split/Combine/Extract/SetAttributes, conflict policies, undo journal) and `OperationQueue` (thread pool, priorities, pause/cancel, redo, queue snapshot, JSONL history). |
| `fcsearch` | Search: `SearchQuery`, `SearchEngine` (live walk and content search), `FileIndex` (SQLite FTS5, incremental USN updates). |
| `fcui` | The whole UI: windows, panels, tabs, models, delegates, dialogs, viewer, preview, icons, Lua, toolbars, themes, embedded terminal. |
| `apps/filecommander` | Application entry point and resources. |

Dependencies point downwards: `fcui` knows everything, lower libraries know
nothing about the UI. `fcops`/`fcsearch` sit above `fcwin`+`fpfs`.

## Threads and asynchrony

- The UI thread performs no file I/O: listings, operations, search, indexing,
  icons and previews run on workers (`QThreadPool`, `QtConcurrent`).
- `OperationQueue` limits parallel operations (1–16, default 2), supports
  priorities, pause, cancel and redo.
- Long-lived `ArchiveProvider`/`VfsProvider` instances serialize access with
  an internal mutex: one panel can list, preview and extract at the same time.
- Cancellation uses `CancelToken`/`CancelSource`; progress and status are
  published through atomics and signals.

## Data storage

Everything lives next to the executable (portable mode, no AppData):

- `FileCommander.ini` — settings (profiles, history, bookmarks, hotkeys).
- `toolbars.json` — toolbar layout; when absent, legacy `toolbars.xml` is
  migrated once without modifying the XML source.
- `index/` — SQLite search indexes.
- `vault.dat` — master-password credential vault (AES-256-GCM).
- `temp/` — temporary files and logs.

## Build and tests

```powershell
.\scripts\build.ps1 -Preset msvc-debug -Test   # Debug + tests
.\scripts\build.ps1 -Preset msvc-release       # Release (/O2, no LTO), app-only
.\scripts\build.ps1 -Preset msvc-release -Test # Release + all tests
.\scripts\build.ps1 -Preset msvc-release-lto   # experimental Release + LTO (app-only)
.\scripts\tidy.ps1                            # clang-tidy
.\scripts\fuzz.ps1                            # ASan parser fuzzing
```

Presets: `msvc-debug`, `msvc-relwithdebinfo`, `msvc-release` (Release without
LTO), `msvc-release-lto` (experimental LTO, separate
`build/msvc-release-lto`, `BUILD_TESTING=OFF`, no benchmarks or fuzz),
`msvc-ci` (warnings as errors), `msvc-asan`. Key CMake options:
`BUILD_TESTING` (default `ON`), `FC_BUILD_BENCHMARKS` (`ON`),
`FC_ENABLE_PCH` (`ON`, PCH only for `fcui`/`fcwin`), `FC_ENABLE_LTO` (`OFF`).
Tests (`fc_tests`) and benchmarks (`fc_benchmarks`) are built through dedicated
targets (`EXCLUDE_FROM_ALL`) and carry CTest labels (`unit`, `gui`,
`integration`, `external`, `slow`), so a fast subset can be selected with
`ctest --preset msvc-release -LE "slow|external"`.
Commands and scripts are documented in [COMMANDS.md](COMMANDS.md).

## Extensibility

- **Archives:** a new backend implements `ArchiveBackend`; external archivers
  are configured without rebuilding.
- **VFS:** a new provider derives from `VfsProvider`; `openVfsProvider` wraps
  it in the serializing decorator.
- **Plugins:** WDX/WLX hosts in `fcwin` (see [PLUGIN_SDK.md](../PLUGIN_SDK.md)).
- **Lua:** file and inline scripts run through `LuaScriptEngine` with
  `DC`/`SysUtils` and the `fc` API; UI callbacks bind to panel snapshots.
- **Toolbars and context menu:** user commands and programs via
  `toolbars.json` and the context-menu settings. Legacy XML is imported without
  modifying its source, and only when JSON is absent; corrupt JSON is not
  replaced by defaults. `ToolbarHost` runs programs, Lua files/inline scripts
  and internal commands, supports nested bars, reorder/DnD and UID dispatch.
  The Command Palette indexes actionable leaves, including nested buttons and
  buttons on hidden toolbars.
  See [SMART-TOOLBARS.md](../SMART-TOOLBARS.md).
- **i18n:** `translations/*.ts` compile to `.qm` next to the exe; without files
  the UI keeps its source strings.
