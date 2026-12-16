# Commands and scripts

Reference for everything that can be started from buttons, menus, the command
line and the console. Hotkeys are rebindable in **Settings → Hotkeys**.

## 1. Build and verification scripts

| Command | Purpose |
|---|---|
| `.\scripts\build.ps1 -Preset msvc-debug -Test` | Configure, build and test Debug. |
| `.\scripts\build.ps1 -Preset msvc-release` | Release build with LTO. |
| `.\scripts\build.ps1 -Preset msvc-ci` | Debug with `/WX` (warnings as errors). |
| `.\scripts\build.ps1 -Preset msvc-asan` | Debug with AddressSanitizer. |
| `ctest --test-dir build\msvc-debug --output-on-failure` | All tests of a preset. |
| `.\scripts\tidy.ps1 [-Fix] [-BuildDir build\msvc-ci]` | clang-tidy over first-party sources; `-Fix` applies fixes. |
| `.\scripts\fuzz.ps1 [-SkipBuild] [-TimeoutSec 20]` | Builds the ASan fuzz harness and runs every corpus file in its own process; failures go to `fuzz-crashes/`. |
| `build\msvc-release\tests\bench\bench_filetable.exe` | Table-model benchmark. |

The scripts need MSVC 2022 and Qt 6.6+; the `vcvars64.bat`/Qt paths are
configured for the dev machine in `scripts/*.ps1`.

## 2. Toolbar buttons

Toolbars are stored in `<exe>\toolbars.json` and edited in
**Settings → Toolbars**. Button types:

| Type | Purpose |
|---|---|
| `action` | Built-in command by `id` (see below). |
| `program` | Launch a program with arguments and working directory (placeholders supported). |
| `script` | Run a Lua file or inline Lua code through `LuaScriptEngine`. |
| `submenu` | Nested menu with child buttons. |
| `separator` | Line, space or line break. JSON uses the numeric
  `separatorStyle` field; the legacy XML `style="line|space|break"` attribute
  remains supported during import. |

Core built-in toolbar ids: `back`, `forward`, `up`, `refresh`, `copy`, `move`,
`delete`, `view`, `settings`, `duplicate`, `copyfiles`, `cutfiles`,
`pastefiles`, `attributes`, `runas`, `shortcut`. The full registry lives in
`MainWindow::registerToolbarAction()`; toolbar ids and hotkey ids differ
(`back` vs `goBack`).

Launch options for `program`/`script`:

- `runMode`: `0` normal, `1` terminal (stay open), `2` terminal (close after),
  `3` hidden, `4` elevated (`runas`).
- `waitForExit` — wait for the process.
- `throughShell` + `closeShell` — run through a generated `.bat`
  (`/C` close, `/K` stay).
- `shortcut` — per-button hotkey.
- `workingDirectory` and `arguments` expand placeholders.
- Scripts support `scriptMode=file|inline`, relative `scriptPath`, `inlineCode`,
  `loopMode=auto|perfile|once`, and the `@perfile` / `@once` directives. Lua
  runs once by default; `perfile` invokes it separately for each selected item.

On first launch, an existing `toolbars.xml` (including its backup) is imported;
the XML source is left untouched. JSON writes are atomic and keep
`toolbars.json.bak`. If no configuration exists, the built-in toolbar is shown
without writing a file until the user changes it. The Command Palette indexes
leaf `Action`, `Program`, and `Script` buttons, including nested buttons and
buttons on hidden toolbars. Submenu containers and separators are not separate
palette actions; dynamic drive toolbars are excluded.

## 3. Placeholders

Supported in program-button arguments, working directories, the context menu
and the command line. The full grammar is documented in
`src/fcui/include/fcui/PlaceholderExpander.h`.

| Token | Value |
|---|---|
| `%f` | first selected file (or the cursor file) |
| `%n` | all selected files, each quoted, space-joined |
| `%p` / `%t` | active / other panel directory |
| `%d` | directory of the selected file |
| `%a` | full path of the selected file |
| `%o` / `%e` | name without extension / extension without the dot |
| `%v` | path relative to the source panel directory |
| `%%` | literal `%` |

Modifiers: panel suffix `[lrstbp]` (`%pr` = right directory), a digit selects
the Nth file, `%{prefix}{postfix}` wrapping, `%"0`/`%"1` (quoting),
`%/0`/`%/1` (trailing slash), `%F`/`%L`/`%R` (temp `.tmp` file with names /
full paths / relative paths; `.bat` may be used for shell execution), `%?`
(confirm), `%[prompt;default]` (input),
`%[message]` (message), `%<command>` (substitute command output), `%NAME%`
(environment variable). Salamander variables `$(Name)`, `$(FullPath)`,
`$(WinDir)`, `$(SysDir)` and relatives are also supported.

## 4. Context menu

Right-click shows the native shell menu (or a Qt menu inside archives).
Custom items are configured in **Settings → Context menu** and stored under
`contextMenu/customItemsV1`.

Item fields: `name`, `command`, `arguments`, `appliesTo` (`any`/`files`/
`folders`/`background`), `workingDirectory`, `iconPath`, `runMode`,
`throughShell`, `closeShell`, `separatorBefore`, `enabled`.

Context-menu placeholders: `%p` active directory, `%t` other directory,
`%d` clicked directory, `%f` first clicked path, `%n` all clicked paths
(quoted), `%%` literal `%`.

## 5. Panel command line

Opened with `Ctrl+K`. The command runs in the active panel directory:

- `cd <path>` / `chdir <path>` — navigate (quotes supported).
- `cls` — clear the command history/output.
- Anything else is started through `cmd.exe` as a separate process.

Placeholders `%f`, `%p`, `%t`, `%d`, `%a` are expanded before launch.

## 6. Lua scripts

A `script` button runs a Lua file or inline code. The `DC` table (file and panel operations,
dialogs) and `SysUtils` table (process launch, date/time, registry, paths) are
available. Scripts run **without a sandbox** — treat them like executables and
only run trusted scripts.

The Lua `fc` API exposes a snapshot of the active panel (`selection`,
`focused`, `source_path`, `dest_path`, `args`), path/filesystem helpers,
`exec`, `refresh`, `select`, notifications, and cancellable `ui.progress`.
`fc.refresh()` refreshes both panels; `fc.refresh("source"|"dest")` targets one.
`fc.select` changes the active panel selection only when every path is present
in its current listing. The Command Palette invokes actionable toolbar leaves
by UID, including nested buttons and buttons on hidden toolbars, but not
submenu containers. See [SMART-TOOLBARS.md](../SMART-TOOLBARS.md) for examples
and the button format.

## 7. External archivers

MultiArc-style commands are configured in settings
(`archives/externalArchiversV1`). Placeholders: `%A` archive, `%F` inner path,
`%D` destination directory, `%S` source path, `%P` password.

## 8. Default hotkeys

Full audit: [HOTKEYS-FC-AUDIT.md](../HOTKEYS-FC-AUDIT.md). Every binding can be
changed in Settings.

- **Files:** `F5` copy, `F6` move, `F8` to Recycle Bin, `Shift+Delete` delete
  permanently, `F7` new folder, `Shift+F4` new file, `F2` rename,
  `Ctrl+Shift+D` duplicate, `Ctrl+C/X/V` clipboard, `Ctrl+Alt+C` copy path,
  `Ctrl+Alt+N` copy names, `Ctrl+Alt+B` names without extension,
  `Ctrl+Alt+V` paste path, `Ctrl+Shift+S` create shortcut.
- **Navigation:** `Alt+Left/Right` back/forward, `Alt+Up` up, `Ctrl+R`
  refresh, `Ctrl+L` address bar, `Ctrl+K` command line, `Ctrl+T`/`Ctrl+W`
  new/close tab, `Ctrl+Shift+L` toggle panel arrangement, `Ctrl+Shift+Q`
  4 panels, `Alt+F1/F2` select drive.
- **View and search:** `F3` view, `Ctrl+Q` quick view in the opposite panel,
  `Ctrl+B` flat view, `Ctrl+Shift+F` find, `Ctrl+M` multi-rename,
  `Ctrl+Shift+H` hashes, `Ctrl+Shift+G` disk analyzer, `Ctrl+F3` developer tools.
- **Selection:** `Ctrl+A` all, `Ctrl+I` invert, `Ctrl+Shift+M` by mask,
  `Ctrl+Shift+R` by regex.
- **Operations and history:** `Ctrl+Z` undo, `Ctrl+Y` redo,
  `Ctrl+Shift+Y` operation history, `Alt+Shift+O` operations panel,
  `Ctrl+Alt+J` staging.
- **Archives:** `Alt+A` create, `Alt+Shift+E` test, `Alt+Shift+P`
  properties, `Alt+Shift+A` add files, `Alt+Shift+D` delete from archive,
  `Ctrl+Alt+R` rename inside, `Ctrl+Alt+E` replace.
- **Tools:** `F9` user menu, `Ctrl+,` settings, `F1` keyboard help,
  `Ctrl+N` new window, `Ctrl+Alt+T` terminal, `Ctrl+`` embedded terminal,
  `Ctrl+Shift+B` Git Bash, `Ctrl+Shift+K` disk tools, `Alt+Shift+Y` sync,
  `Ctrl+Alt+L` LAN transfer, `Alt+Shift+H` Git history.
