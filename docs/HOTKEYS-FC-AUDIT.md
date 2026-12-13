# Аудит хоткеев FileCommander — полный реестр QAction, переназначение, конфликты

> Чистый анализ исходников ворктри `D:\Code\FileCommander` (ветка main).
> Код не редактировался, сборка не запускалась.
>
> **Источники:**
>
> | Файл | Что аудировалось |
> |---|---|
> | `src/fcui/src/MainWindow.cpp` (7548 строк) | все `new QAction(...)`, `setShortcut/setShortcuts`, `m_hotkeyActions` (:6480), `applyHotkeys()` (:6656), `QShortcut` (:5856), эфемерные `menu->addAction(...)` |
> | `src/fcui/include/fcui/MainWindow.h` | методы `MainWindow` без постоянного `QAction` |
> | `src/fcui/src/SettingsDialog.cpp` | страница **Hotkeys**: `kShortcutDefinitions[]` (:66), таблица (:428), preview/save (:1506, :2289, :2909) |
> | `src/fcui/src/PanelWidget.cpp` | панельные `QShortcut` (:1117–1213), type-ahead (:244) — `QAction` в файле **нет** |
> | `src/fcui/src/PanelTabs.cpp` | `QShortcut` вкладок (:522–568) |
> | `src/fcui/src/ViewerWindow.cpp` | шорткаты окна просмотра (:375–562), для контекста конфликтов |
> | `src/fcui/src/ToolbarHost.cpp` | per-button `def.shortcut` клонов тулбара (:491–588) — источник дублей вне `MainWindow` |
>
> \* В ворктри есть незакоммиченные правки `SettingsDialog.cpp/h` (страница Plugins,
> +232 строки); реестр хоткеев ими не затронут, но номера строк ниже — по состоянию
> ворктри на момент аудита.
>
> **Стандартные последовательности Qt** (Windows): `QKeySequence::Copy` = Ctrl+C,
> `Cut` = Ctrl+X, `Paste` = Ctrl+V, `Undo` = Ctrl+Z, `Redo` = Ctrl+Y,
> `SelectAll` = Ctrl+A, `Find` = Ctrl+F, `Delete` = Delete.

---

## 0. Сводка (количества)

| Что | Количество |
|---|---|
| Постоянных именованных `QAction` в `MainWindow.cpp` (`new QAction` + член `m_fourPanesAction`) | **96** |
| из них с назначенным сочетанием (`setShortcut/setShortcuts`) | **50** |
| из них **без** сочетания | **46** |
| Цикл Icon Size в `createViewMenu()` (:5253) — 1 место конструирования, 6 экшенов | 6 (без хоткеев) |
| Зарегистрировано в `m_toolbarActions` (`registerToolbarAction`) | 94 (нет у `convertImages`, `lanTransfer`) |
| Реестр переназначения `m_hotkeyActions` | **25 id** (23 с запечённым дефолтом + `quit`, `diskAnalyzer` с пустым) |
| Редактируемых строк на странице Hotkeys в Settings | **27** (25 из `MainWindow` + `newTab`, `closeTab` из `PanelTabs`) |
| Точных дублей сочетаний среди запечённых дефолтов `MainWindow` | **0** |
| `QShortcut` без `QAction`: MainWindow / PanelWidget / PanelTabs / ViewerWindow | 1 / 9 мест / 12 мест (Ctrl+1..9 = 9) / 8 мест |

Создаются не через `new QAction` в `MainWindow.cpp`, но попадают в меню View:
`m_operationsDock->toggleViewAction()` и `m_stagingDock->toggleViewAction()` (:5327–5328,
экшены самих `QDockWidget`) — без хоткеев, не в реестрах. `quickAccessDock` (:561)
в меню View вообще не выведен.

---

## 1. Как работает переназначение

### 1.1. Реестр `m_hotkeyActions` + `applyHotkeys()`

- В конце `createActions()` собирается `m_hotkeyActions` (:6480–6506) — **25 пар
  `id → QAction*`**:
  `quit, copy, move, view, toggleViewer, flatView, delete, newFolder, rename,
  duplicate, find, refresh, goBack, goForward, up, terminal, driveLeft, driveRight,
  selectAll, invertSelection, multiRename, hashDialog, diskAnalyzer,
  developerTools, userMenu`.
  Обратите внимание: id реестра ≠ id тулбара у пары навигации
  (`back` в тулбаре = `goBack` в хоткеях, `forward` = `goForward`).
- Каждый экшен сначала получает запечённый дефолт через `setShortcut(...)`
  в месте создания; `quit` и `diskAnalyzer` создаются **без** сочетания —
  их дефолт «пусто» (у `quit` намеренно: комментарий :6173 «No Ctrl+Q shortcut:
  it toggles the viewer»).
- `applyHotkeys()` (:6656–6692): для каждого id читает
  `Settings::value("shortcuts/<id>")`:
  - значения нет (invalid) → остаётся запечённый дефолт;
  - значение есть → `setShortcut(QKeySequence(stored))`; **пустая строка
    отвязывает** экшен — *кроме* `delete` (см. риск C3);
  - особый случай `delete`: к сохранённому сочетанию **всегда** дописывается
    клавиша Delete (или F8, если сохранено пусто). Отвязать `delete` полностью
    через Settings невозможно.
- Подписка на живой ре-апплай: `connect(Settings::changed)` с фильтром
  `key.startsWith("shortcuts/")` (:6508–6513). Аналогично в `PanelTabs`
  (:548–553) отдельно перечитываются только `newTab`/`closeTab`.
- Вне реестра остаются **27 экшенов с запечёнными сочетаниями** — их переназначить
  нельзя в принципе: `fullScreen` (F11), `zoomIn/Out/Reset`, `address` (Ctrl+L),
  `focusCommandLine` (Ctrl+K), `orientation` (Ctrl+Shift+L), `fourPanes`
  (Ctrl+Shift+Q), `permanentDelete`, `newFile`, `properties`, `selectMask`,
  `selectRegex`, `compareDirs`, `undo`, `redo`, `commandPalette` (Ctrl+Shift+P!),
  `copyPath`, `copyNames`, `copyFiles`, `cutFiles`, `pasteFiles`, `attributes`,
  `runas`, `embeddedTerminal`, `newWindow`, `settings`. Парадокс: палитра команд
  и фокусные хоткеи Ctrl+K/Ctrl+L — самые «настраиваемые по смыслу», но не переназначаемы.

### 1.2. Страница Keyboard/Hotkeys в `SettingsDialog`

- `kShortcutDefinitions[]` (:66–93) — **27 строк** `{id, label, defaultSequence}`;
  дефолты совпадают с запечёнными в `MainWindow` (исключения: `delete` — в таблице
  только `F8`, без Delete; `selectAll` — `Ctrl+A` = `QKeySequence::SelectAll`;
  `quit` и `diskAnalyzer` — пустые).
- Таблица `m_shortcutTable` (:428–514): колонки Action | Shortcut (`QKeySequenceEdit`)
  | Reset; кнопка Reset All (:464). Пустая последовательность = «не назначено».
- Live-preview: `editingFinished` → `previewSetValue("shortcuts/<id>", …)` (:1506),
  который **сразу пишет в Settings** и эмитит `settingsApplied()` (:2289–2301);
  так как `Settings::setValue` эмитит `changed(key)` (`src/fccore/src/Settings.cpp:98`),
  `MainWindow::applyHotkeys()` и `PanelTabs` переприменяют сочетание ещё до OK.
  Отмена (`restorePreviewSnapshot`, :2303) восстанавливает снапшот всех
  `shortcuts/*`.
- Сохранение при Accept — цикл по строкам (:2909): `settings.setValue("shortcuts/<id>", …)`.
- **Проверки конфликтов нет**: ни дублей между строками, ни зарезервированных
  последовательностей (Escape, Tab, Ctrl+C и т.п.) диалог не валидирует —
  см. риски C1/C5.
- Вне страницы остаются: все 27 экшенов из §1.1, панельные `QShortcut` (`Ctrl+F`
  фильтр, `Ctrl+Shift+T` дерево, `Ctrl+D` закладка, `Alt+D`, Backspace/Tab/Space),
  `PanelTabs` кроме `newTab/closeTab`, курсорные Up/Down в командной строке.

---

## 2. (а) Уже назначено — 50 экшенов `MainWindow`

Все — `createActions()` (:5794+), кроме первых четырёх — `createViewMenu()` (:5220+).
Колонка «Hotkey-id» — наличие в `m_hotkeyActions` (переназначаемость в Settings);
«Toolbar-id» — ключ в `m_toolbarActions`.

| # | Действие (текст) | Сейчас | Hotkey-id | Toolbar-id | Строка |
|---|---|---|---|---|---|
| 1 | Full Screen | F11 | — | `fullScreen` | 5224 |
| 2 | Zoom In | Ctrl+Plus, Ctrl+Equal | — | `zoomIn` | 5334 |
| 3 | Zoom Out | Ctrl+Minus, Ctrl+Underscore | — | `zoomOut` | 5338 |
| 4 | Reset Zoom | Ctrl+0 | — | `zoomReset` | 5342 |
| 5 | Back | Alt+Left | `goBack` | `back` | 5794 |
| 6 | Forward | Alt+Right | `goForward` | `forward` | 5803 |
| 7 | Up | Alt+Up | `up` | `up` | 5812 |
| 8 | Refresh | Ctrl+R | `refresh` | `refresh` | 5821 |
| 9 | Focus Address Bar | Ctrl+L | — | `address` | 5830 |
| 10 | Focus Command Line | Ctrl+K | — | `focusCommandLine` | 5839 |
| 11 | Toggle Panel Arrangement | Ctrl+Shift+L | — | `orientation` | 5860 |
| 12 | Four Panels | Ctrl+Shift+Q | — | `fourPanes` | 5864 |
| 13 | Copy to Other Panel | F5 | `copy` | `copy` | 5869 |
| 14 | Move to Other Panel | F6 | `move` | `move` | 5873 |
| 15 | View | F3 | `view` | `view` | 5883 |
| 16 | Toggle Viewer | Ctrl+Q | `toggleViewer` | `toggleViewer` | 5887 |
| 17 | Flat View | Ctrl+B | `flatView` | `flatView` | 5892 |
| 18 | Select Drive (Left Panel) | Alt+F1 | `driveLeft` | `driveLeft` | 5901 |
| 19 | Select Drive (Right Panel) | Alt+F2 | `driveRight` | `driveRight` | 5910 |
| 20 | New Folder | F7 | `newFolder` | `newFolder` | 5936 |
| 21 | Rename | F2 | `rename` | `rename` | 5940 |
| 22 | Delete to Recycle Bin | F8, Delete | `delete` | `delete` | 5944 |
| 23 | Delete Permanently | Shift+Delete | — | `permanentDelete` | 5948 |
| 24 | New File | Shift+F4 | — | `newFile` | 5952 |
| 25 | Properties | Alt+Return | — | `properties` | 5959 |
| 26 | Select All | Ctrl+A (`SelectAll`) | `selectAll` | `selectAll` | 5963 |
| 27 | Select by Mask... | Ctrl+Shift+M | — | `selectMask` | 5972 |
| 28 | Select by Regular Expression... | Ctrl+Shift+R | — | `selectRegex` | 5976 |
| 29 | Invert Selection | Ctrl+I | `invertSelection` | `invertSelection` | 5980 |
| 30 | Find Files... | Ctrl+Shift+F | `find` | `find` | 5984 |
| 31 | Multi Rename... | Ctrl+M | `multiRename` | `multiRename` | 5988 |
| 32 | Calculate Hashes... | Ctrl+Shift+H | `hashDialog` | `hashDialog` | 6007 |
| 33 | Compare Directories... | Ctrl+Shift+C | — | `compareDirs` | 6037 |
| 34 | Developer Tools... | Ctrl+F3 | `developerTools` | `developerTools` | 6041 |
| 35 | Undo Last Operation | Ctrl+Z (`Undo`) | — | `undo` | 6084 |
| 36 | Redo Last Operation | Ctrl+Y (`Redo`) | — | `redo` | 6088 |
| 37 | User Menu... | F9 | `userMenu` | `userMenu` | 6116 |
| 38 | Command Palette... | Ctrl+Shift+P | — | `commandPalette` | 6120 |
| 39 | Copy Path | Ctrl+Alt+C | — | `copyPath` | 6124 |
| 40 | Copy Names | Ctrl+Alt+N | — | `copyNames` | 6128 |
| 41 | Copy (файлы в буфер) | Ctrl+C (`Copy`) | — | `copyfiles` | 6138 |
| 42 | Cut (файлы в буфер) | Ctrl+X (`Cut`) | — | `cutfiles` | 6142 |
| 43 | Paste (файлы из буфера) | Ctrl+V (`Paste`) | — | `pastefiles` | 6146 |
| 44 | Duplicate | Ctrl+Shift+D | `duplicate` | `duplicate` | 6150 |
| 45 | Change Attributes... | Ctrl+Shift+A | — | `attributes` | 6157 |
| 46 | Run as Administrator | Ctrl+Shift+Return | — | `runas` | 6161 |
| 47 | Open Terminal Here | Ctrl+Alt+T | `terminal` | `terminal` | 6165 |
| 48 | Toggle Embedded Terminal | Ctrl+` | — | `embeddedTerminal` | 6169 |
| 49 | New Window | Ctrl+N | — | `newWindow` | 6180 |
| 50 | Settings... | Ctrl+, | — | `settings` | 6188 |

### 2.1. Без `QAction`, но с хоткеем (`QShortcut` / обработчики клавиш)

| Сочетание | Действие | Где | Контекст |
|---|---|---|---|
| Shift+F6 | Previous pane (`cyclePanelFocus(-1)`) | `MainWindow.cpp:5856` | окно (WindowShortcut) |
| Ctrl+T / Ctrl+W | New Tab / Close Tab (переназначаемы, id `newTab`/`closeTab`) | `PanelTabs.cpp:528,532` | WidgetWithChildren от `m_tabs` |
| Ctrl+Tab, Ctrl+1..9 | Следующая вкладка / вкладка N | `PanelTabs.cpp:554–568` | WidgetWithChildren |
| Backspace | Up (на уровень вверх) | `PanelWidget.cpp:1118` | только view/list/treeList (Widget) |
| Tab | Следующая панель | `PanelWidget.cpp:1122` | только view (Widget) |
| Space | Preview текущего файла | `PanelWidget.cpp:1126` | только view (Widget) |
| Ctrl+F (`Find`) | Quick Filter в панели | `PanelWidget.cpp:1184` | WidgetWithChildren от панели |
| Ctrl+Shift+T | Дерево каталогов панели | `PanelWidget.cpp:1201` | WidgetWithChildren |
| Ctrl+D | Add Bookmark | `PanelWidget.cpp:1205` | WidgetWithChildren |
| Alt+D | Focus Address Bar (эта панель) | `PanelWidget.cpp:1211` | WidgetWithChildren |
| Escape | Скрыть адрес-бар / quick-filter | `PanelWidget.cpp:1179,1187` | только соответствующее поле (Widget) |
| Up/Down | История командной строки | `MainWindow.cpp:2623,2636`; `CommandLineBar.cpp:345,350` | фокус в командной строке |
| Ctrl+S / Ctrl+F | Save / Find text (вьювер) | `ViewerWindow.cpp:375,377` | отдельный топ-левел вьювера |
| Ctrl+Q / F3 | Закрыть вьювер | `ViewerWindow.cpp:538,541` | вьювер (WidgetWithChildren) |
| Right/PgDn, Left/PgUp, Home, End | Навигация по картинкам (вьювер) | `ViewerWindow.cpp:555–562` | вьювер, только Image mode |

Печатные символы без модификаторов в `FileTableView` — type-ahead поиск по префиксу
(`PanelWidget.cpp:244–257`), Shift допустим.

---

## 3. (б) Без хоткеев — 46 экшенов + предложения

Предложения выверены скриптом на отсутствие коллизий с: таблицей §2, панельными
`QShortcut` (§2.1), вкладками (`Ctrl+T/W/Tab/1..9`), полевыми стандартами
(`Ctrl+C/X/V/A/Z/Y`, `Ctrl+F`, `Ctrl+Shift+Z`), зрителем (`Ctrl+S`), меню-мнемониками
`&File/&View/&Selection/&Tools/&Navigation/&Workspaces/&Help`
(Alt+F/V/S/T/N/W/H — **не** предлагаются), а также с палитрой
Ctrl+Q / F3 / Ctrl+K / Ctrl+L / Ctrl+R / Ctrl+B / Ctrl+M / Ctrl+N / Ctrl+Shift+P.
Стиль: `Ctrl+Shift+<буква>` (как существующие маска/хэш/сравнение) и `Alt(+Shift)+<буква>`,
свободные F1. Для `quit` и `goToPath` предложение — намеренно пусто (обоснование в таблице).

| # | Действие | Toolbar-id / Hotkey-id | Сейчас | Предложение | Мнемоника |
|---|---|---|---|---|---|
| 1 | Compact Mode | `compact` / — | — | **Alt+C** | Compact |
| 2 | Customize Toolbars... | `customizeToolbars` / — | — | **Ctrl+Shift+U** | cUstomize |
| 3 | File Type Colors... | `fileColors` / — | — | **Ctrl+Alt+O** | cOlors |
| 4 | Copy to Multiple Targets... | `copyMultiple` / — | — | **Ctrl+Alt+M** | Multiple |
| 5 | Add Selected to Collection... | `addToCollection` / — | — | **Ctrl+Shift+J** | collection (J — свободна) |
| 6 | Go to Path (якорь без `connect`, только параметры тулбара/Lua) | `goToPath` / — | — | **— (не вешать)** | параметрическая команда, хоткей без параметра бессмыслен |
| 7 | Open With... | `openWith` / — | — | **Ctrl+Shift+O** | Open |
| 8 | Create Archive from Selected... | `createArchive` / — | — | **Alt+A** | Archive |
| 9 | Test Archive | `testArchive` / — | — | **Alt+Shift+E** | tEst |
| 10 | Archive Properties... | `archiveProperties` / — | — | **Alt+Shift+P** | Properties |
| 11 | Replace in Archive... | `replaceInArchive` / — | — | **Ctrl+Alt+E** | rEplace |
| 12 | Add files to archive... | `addFilesToArchive` / — | — | **Alt+Shift+A** | Add to Archive |
| 13 | Delete from archive | `deleteFromArchive` / — | — | **Alt+Shift+D** | Delete (серия с Shift+Delete) |
| 14 | Rename in archive | `renameInArchive` / — | — | **Ctrl+Alt+R** | Rename |
| 15 | Convert Images... | *(нет в реестре тулбара)* / — | — | **Ctrl+Shift+I** | Images |
| 16 | Send via LAN... | *(нет в реестре тулбара)* / — | — | **Ctrl+Alt+L** | Lan |
| 17 | Export Listing... | `export` / — | — | **Ctrl+Shift+E** | Export |
| 18 | Disk Analyzer... | `diskAnalyzer` / **`diskAnalyzer` (дефолт пуст!)** | — | **Ctrl+Shift+G** | Analyzer (D занят Duplicate) |
| 19 | Disk Tools... | `diskTools` / — | — | **Ctrl+Shift+K** | DisK |
| 20 | Folder Intelligence... | `folderIntelligence` / — | — | **Alt+Shift+I** | Intelligence |
| 21 | Synchronize Directories... | `sync` / — | — | **Alt+Shift+Y** | sYnchronize |
| 22 | Git History... | `gitHistory` / — | — | **Alt+Shift+H** | History |
| 23 | Git Pull | `gitPull` / — | — | **Alt+Shift+U** | pUll |
| 24 | Git Push | `gitPush` / — | — | **Ctrl+Alt+U** | pUsh |
| 25 | Performance Monitor... | `perfMonitor` / — | — | **Alt+Shift+F** | perFormance |
| 26 | Export Directory Tree... | `treeExport` / — | — | **Alt+Shift+T** | Tree |
| 27 | Create Symbolic Link... | `createSymlink` / — | — | **Alt+Shift+L** | Link |
| 28 | Create Junction... | `createJunction` / — | — | **Alt+Shift+J** | Junction |
| 29 | Create Hard Link... | `createHardLink` / — | — | **Ctrl+Alt+H** | Hard |
| 30 | Show Locking Processes... | `locking` / — | — | **Alt+Shift+K** | locKing |
| 31 | Compare Files... | `compareFiles` / — | — | **Ctrl+Alt+F** | Files |
| 32 | Operation History... | `history` / — | — | **Ctrl+Shift+Y** | historY |
| 33 | Wipe... | `wipe` / — | — | **Ctrl+Shift+W** | Wipe |
| 34 | Split File... | `split` / — | — | **Alt+Shift+S** | Split |
| 35 | Combine Parts | `combine` / — | — | **Alt+Shift+B** | comBine |
| 36 | Data Streams... | `streams` / — | — | **Ctrl+Alt+S** | Streams |
| 37 | Copy Names Without Extension | `copyBaseNames` / — | — | **Ctrl+Alt+B** | Base names |
| 38 | Paste Path from Clipboard | `pastePath` / — | — | **Ctrl+Alt+V** | paste (V) |
| 39 | Create Shortcut... | `shortcut` / — | — | **Ctrl+Shift+S** | Shortcut |
| 40 | Quit | `quit` / **`quit` (дефолт пуст!)** | — | **— (оставить пустым)** | Alt+F4 закрывает окно ОС; Ctrl+Q занят Toggle Viewer; Ctrl+Shift+Q занят Four Panels |
| 41 | Profiles... | `profiles` / — | — | **Alt+Shift+R** | pRofiles |
| 42 | About FileCommander | `about` / — | — | **Ctrl+Alt+A** | About |
| 43 | Keyboard Shortcuts | `keyboardShortcuts` / — | — | **F1** | Help (стандарт TC/Windows) |
| 44 | Index Files (toggle) | `indexFiles` / — | — | **Ctrl+Alt+I** | Index |
| 45 | Calculate Folder Sizes (toggle) | `folderSizes` / — | — | **Alt+Shift+G** | folder siZes/Gauge |
| 46 | Save Current... (workspace) | `saveWorkspace` / — | — | **Alt+Shift+W** | Workspace |

Все 44 предложенных сочетания попарно различны и не пересекаются с занятыми (§2/§2.1,
проверено скриптом). Для внедрения каждое предложение должно также попасть в
`m_hotkeyActions` + `kShortcutDefinitions`, иначе останется «запечённым» и
непереназначаемым (как 27 экшенов §1.1). Для `diskAnalyzer` достаточно сменить
дефолт в обеих таблицах с `""` на `Ctrl+Shift+G`.

### 3.1. Вне 46: док-тогглы и Icon Size

| Экшен | Сейчас | Предложение |
|---|---|---|
| `m_operationsDock->toggleViewAction()` (View-меню, :5327) | — | **Alt+Shift+O** (Operations) |
| `m_stagingDock->toggleViewAction()` (View-меню, :5328) | — | **Ctrl+Alt+J** (staging — J свободна) |
| `quickAccessDock->toggleViewAction()` (в меню не выведен, :561) | — | **Ctrl+Alt+Q** (Quick Access) + вывести в View |
| Icon Size: Small 16 … Maximum 256 (6 шт., :5253) | — | не вешать (меню/радиогруппа; Ctrl+1..9 заняты вкладками) |

### 3.2. Эфемерные `QAction` (созданы через `menu->addAction`, без хоткеев)

| Место | Что | Хоткей |
|---|---|---|
| `buildFileTagsMenu` :582, :599 | по одному на тег + New Tag... | нет (динамический список) |
| Fallback-контекстное меню :906/:909/:913/:918 | New Folder / New File / Open Terminal Here / Open **Git Bash Here** — копии с привязкой к кликнутой папке (`createFolderIn`/`openTerminalIn`/…) | нет; Git Bash вообще не имеет постоянного `QAction` |
| Fallback custom items :991; `showUserMenuPopup` :5446 | пользовательские пункты контекстного меню / User Menu (F9 открывает попап) | нет |
| File → Send to :6256 | по пункту назначения `sendToSelected()` | нет (динамика) |
| Workspaces → Load :6372 | по имени воркспейса `loadWorkspace(name)` (Save — постоянный экшен §3.1) | нет |
| View → Toolbars :5306 | тогглы видимости тулбаров по `ToolbarDef` | нет |
| Tray-меню :6727, :6733 | Open FileCommander / Quit (второй `Quit` в обход `quitAction`) | нет |
| Middle-bar контекст :7295, :7299 | Show Middle Bar (checkable) / Customize Toolbars... | нет |
| `PanelWidget` :1710–3249 | меню профилей вью, колонок, дисков, закладок, недавних | нет (в `PanelWidget` нет постоянных `QAction`) |

Палитра команд (`showCommandPalette`, :4816) собирает только экшены меню менюбара —
эфемерные пункты (SendTo, workspace-load, теги) в неё не попадают.

### 3.3. Методы `MainWindow` вообще без `QAction` (вызываемы из UI/тулбара иначе)

| Метод | Как вызывается сейчас | Кандидат в хоткей |
|---|---|---|
| `openPath(path, inOtherPanel)` (public, :68) | `dispatchToolbarCommand("goToPath"/"openPath")` — диспетчер тулбара/Lua обходит пустой `goToPathAction` | нет (параметрическая) |
| `createFolderIn(dir)`, `createFileIn(dir)`, `createTemplatedFileIn(dir,ext)` | эфемерное fallback-меню (:1039+), shell-verb шаблонов (:1058) | нет (контекст = кликнутый путь) |
| `openTerminalIn(dir)`, `openGitBashIn(dir)` | эфемерное fallback-меню (:913–921, :1103); Git Bash — только отсюда и из `openTerminalIn`-цепочки | Git Bash: **Ctrl+Alt+B занят** предложением copyBaseNames → альтернатива **Alt+Shift+B занят Combine**; свободный кандидат — **Ctrl+Shift+B** (Bash) |
| `extractArchiveEntries(src,dst)` (:212) | drag-and-drop/открытие архива (:1633), меню-экшена «Extract» нет вовсе | **Ctrl+Shift+? — свободных букв не осталось: E занят Export**; кандидат **Alt+Shift+X** (eXtract) |
| `addLocalFilesToArchive(...)` (:213) | только drop на архив | нет |
| `addSelectionToStaging()`, `copyStagedToOtherPanel(move)` (:240–241) | кнопки внутри staging-дока (:541–543) | см. док-тогглы §3.1 |
| `setMiddleBarVisible(bool)` (:164) | эфемерный checkable в middle-bar контекст-меню | **Ctrl+Alt+M занят** copyMultiple → кандидат **Alt+Shift+M** (Middle Bar) |
| `loadWorkspace(name)` (:238) | динамическое подменю Workspaces→Load | нет (имя — параметр) |
| `cyclePanelFocus(dir)`, `switchPanel(from)` (:130–132) | `QShortcut` Shift+F6 / панельный Tab | уже есть (§2.1), не `QAction` |
| `sendToSelected(path)` (:263) | динамическое Send to | нет |

---

## 4. (в) Конфликты и риски

| # | Риск | Доказательство в коде | Тяжесть |
|---|---|---|---|
| C1 | **Ctrl+C/X/V — файловый буфер против текста.** Экшены `copyFiles/cutFiles/pasteFiles` — стандартные последовательности с дефолтным `WindowShortcut` (ни в одном месте `MainWindow.cpp` не выставляется `setShortcutContext`). При фокусе в адрес-бар/фильтр/командную строку (под окном) сочетание может перехватывать файловую операцию вместо текстовой. Защитного гарда по типу сфокусированного виджета нет — `eventFilter` (:2600) перехватывает только Up/Down командной строки и Ctrl-колесо. | :6138–6148; grep `setShortcutContext` по `fcui` = 0 | Высокая — требует ручной проверки приоритета Qt (шорткат окна vs `QLineEdit`) |
| C2 | **Ctrl+A / Ctrl+Z / Ctrl+Y** — та же проблема для `selectAll` (панель), `undo`/`redo` (файловая очередь) против текстовых `QLineEdit`/`QPlainTextEdit` внутри главного окна. | :5963, :6084–6089 | Высокая |
| C3 | **Delete / Shift+Delete против текстового удаления символа/строки**, плюс `delete` **нельзя отвязать**: `applyHotkeys()` при пустом сохранённом значении всё равно ставит F8+Delete, а при кастомном — дописывает Delete. В Settings строка `delete` показывает только «F8», скрывая реальный второй биндинг. | :5944–5949, :6666–6688; Settings :72 | Высокая |
| C4 | **Ctrl+Shift+C = Compare Directories** с дефолтным WindowShortcut конфликтует с классическим «копировать выделение» во встроенном терминале (`m_terminalDock`, Ctrl+`) при фокусе в терминале. Аналогично прочие Ctrl+Shift+* могут перехватываться у дочернего терминала. | :6037–6039; док терминала | Средняя |
| C5 | **Переназначение без валидации дублей.** Страница Hotkeys не проверяет ни повторные последовательности между 27 строками, ни зарезервированные (Ctrl+C, Escape, Tab). `applyHotkeys()` слепо ставит сохранённое: дубль двух экшенов = один недостижим, поведение — первое совпадение Qt. Пример: назначить `quit`=Ctrl+Q (сейчас пуст намеренно) — тихий конфликт с `toggleViewer`. | SettingsDialog: нет проверок; `applyHotkeys` :6690 | Средняя |
| C6 | **Только 25 из 50** назначенных экшенов переназначаемы; 27 с запечёнными сочетаниями (включая Ctrl+K, Ctrl+L, Ctrl+Shift+P, Ctrl+N, Ctrl+, зум) не редактируются в Settings вообще. | §1.1; `m_hotkeyActions` :6480 | Средняя (UX) |
| C7 | **ToolbarHost: per-button hotkey клона.** Если в `toolbars.xml` у Action-кнопки задан `hotkey=` равный сочетанию оригинала, `def.shortcut` ставится и на клон (:491–493), хотя комментарий :500 утверждает обратное («Deliberately no setShortcut()»). Оба экшена сработают: клон триггерит оригинал → для тогглов двойное срабатывание (вкл/выкл), для копирования — двойная постановка в очередь. Дубли не проверяются; Program/Script/Submenu-кнопки (:545,:568,:587) могут занять любое сочетание молча. | `ToolbarHost.cpp:491–528` | Средняя |
| C8 | **`showKeyboardShortcuts()` врёт полнотой**: захардкоженный список из 23 строк (:6597–6621) не сгенерирован из экшенов и не содержит большинства Ctrl+Shift+* (Find, Hash, Mask, Compare…), зума, F11, Alt+F1/F2, Ctrl+Shift+P, Ctrl+C/X/V файлов, Undo/Redo, Ctrl+N и др. Плюс там же «Ctrl+S (только viewer)» и «Alt+D / Ctrl+L». | :6592–6654 | Средняя (документация вранья) |
| C9 | **Ctrl+F в панели** (`Find` → Quick Filter, WidgetWithChildren от `PanelWidget`, :1184) перехватывает Ctrl+F и в дочерних полях ввода панели (адрес, фильтр) — текстовый поиск там недоступен; при этом «настоящий» Find Files — Ctrl+Shift+F, т.е. мнемоника Ctrl+F занята фильтром. В отдельном окне вьювера Ctrl+F свободен под текст (:377) — поведение зависит от окна. | `PanelWidget.cpp:1184` | Низкая–средняя |
| C10 | **Tab только вперёд и только из view**: переключение панелей Tab — `WidgetShortcut` на view (:1122), назад — `Shift+F6` уровня окна (:5856). Из адрес-бара/командной строки Tab ведёт обычную фокус-навигацию. Несогласованность захвата. | :1122, MainWindow :5856 | Низкая |
| C11 | **Space = превью** в панелях (:1126) против type-ahead: пробел — печатный символ, `FileTableView::keyPressEvent` (:247) добавляет его в префикс; срабатывает то, что Qt отдаст раньше. Семантически Space в TC — выбор файла, здесь — превью. | :1126, :244–257 | Низкая |
| C12 | **Alt+D (панель) vs Ctrl+L (главное окно)** — два биндинга одного действия с разным скоупом: Alt+D на неактивной панели недостижим (WidgetWithChildren), Ctrl+L действует только на активную. В диалоге справки перечислены как равноправные. | :1211, :5830 | Низкая |
| C13 | **Раскладочная зависимость**: `Ctrl+`` (embedded terminal, :6170) на ряде раскладок — мёртвая клавиша; `Ctrl+,` (Settings) и `Ctrl+Shift+Return` верны только для части раскладок. | :6169–6171, :6188 | Низкая |
| C14 | **`convertImages` и `lanTransfer` не зарегистрированы** в `m_toolbarActions` → невидимы редактору тулбаров, иконкам и Lua-алиасам `executeLuaCommand` (:5567–5571 смотрит только toolbar/hotkey реестры). | grep реестра: отсутствуют | Низкая (полнота реестра) |
| C15 | **Точные дубли запечённых дефолтов отсутствуют (0)**, но пары «почти дублей» путают: Alt+F1/F2 драйвы vs меню Alt+F; Ctrl+= / Ctrl++ и Ctrl+- / Ctrl+_ — алиасы одного экшена (намеренно); `F4` свободен, хотя TC-традиция ждёт там Edit — в FC это Shift+F4 New File. | §2 | Информация |
| C16 | **Вьювер дублирует** Ctrl+Q/F3 на закрытие (:538–541) — не конфликт (отдельное окно, шорткаты главного окна неактивны), но пара «открыть F3 / закрыть F3» держится только на активности окна. | `ViewerWindow.cpp` | Информация |

### Что сделано правильно (контекстные примеры для остальных)

- Backspace/Tab/Space/Escape в `PanelWidget` — `WidgetShortcut`/`WidgetWithChildrenShortcut`
  с сужением до конкретного view/поля (:1117–1189): текстовое редактирование не страдает.
- `PanelTabs` шорткаты (`Ctrl+T/W/Tab/1..9`) — `WidgetWithChildren` от `m_tabs` (:523),
  в текстовых полях вне вкладок не срабатывают.
- `delete` в `applyHotkeys` сохраняет Delete рядом с F8 (:6666) — как идея; как UX — C3.

---

## 5. Итог для внедрения (приоритеты, без правок кода в этом аудите)

1. **Проверить вживую C1–C3** (Ctrl+C/X/V/A/Z/Y/Delete в адрес-баре, фильтре,
   командной строке, терминале) — если перехватывает главное окно, сужать контекст
   экшенов или ставить гард по фокусу (WidgetWithChildren-подобный подход `PanelWidget`).
2. **Добавить предложения §3 в оба реестра** (`m_hotkeyActions` + `kShortcutDefinitions`),
   иначе новые сочетания будут «запечёнными» как 27 старых (C6);
   `diskAnalyzer` = Ctrl+Shift+G вписать дефолтом в обе таблицы; `quit` оставить пустым.
3. **Валидация дублей** на странице Hotkeys (C5) и **дедуп per-button hotkey клонов**
   в `ToolbarHost` (C7).
4. **Генерировать справку хоткеев из реестров** вместо захардкоженного списка (C8).
5. Зарегистрировать `convertImages`/`lanTransfer` в `m_toolbarActions` (C14).
