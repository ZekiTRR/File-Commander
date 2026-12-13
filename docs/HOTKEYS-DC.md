# Горячие клавиши Double Commander — полный справочник по умолчанию

> Документ создан только на основе анализа исходников эталона в
> `doublecmd/`. Код FileCommander и код Double Commander не менялся.
> Цель: зафиксировать дефолтные биндинги DC, команды `cm_*` без клавиш
> и занятые сочетания, чтобы в FileCommander не назначать те же
> сочетания на другое молча и осознанно выбрать TC-стиль.

## Источники и методика подсчёта

| Источник | Что использовано |
|---|---|
| `doublecmd/src/uglobs.pas`, `LoadDefaultHotkeyBindings` (реализация — строки 1146–1638) | **главный источник**: все вызовы `AddIfNotExists(...)` сгруппированы по формам/контекстам `HotMan` |
| `doublecmd/src/umaincommands.pas` (блок `published`, строки 169–…) | список главных команд `cm_*` главной формы: **221** уникальная команда |
| `doublecmd/src/*.pas`, `src/fileviews/*.pas`, `src/frames/*.pas` (поиск `procedure cm_…`) | полный реестр `cm_*` во всём проекте: **382** уникальные команды (главная форма + Viewer/Editor/Differ/Find/MultiRename/SyncDirs и др.) |
| `doublecmd/src/fmain.lfm` и `*.lfm` остальных форм | подписи действий `act…` (правило: `actFoo` ↔ `cm_Foo`, см. рецепт в `umaincommands.pas`, строки 130–168) |
| `doublecmd/language/doublecmd.ru.po` | русские подписи тех же действий (в таблицах ниже мнемоники `&` убраны) |
| `doublecmd/src/uhotkeymanager.pas` | формат `AddIfNotExists`: `[ключи…, '', параметры…, '', …]`; одна команда может иметь несколько клавиш с разными параметрами |
| `doublecmd/src/platform/ukeyboard.pas` (строки 40–54, 1327–1370) | расшифровка `SmkcSuper` и `ssModifier`; список сочетаний, конфликтующих с ОС/текстовыми контролами (`IsShortcutConflictingWithOS`) |
| `doublecmd/src/fmain.pas`, `src/fileviews/ufileview.pas`, `src/fileviews/ucolumnsfileview.pas` | захардкоженные клавиши панелей, которых **нет** в `LoadDefaultHotkeyBindings` (отмечены отдельно в §1.4) |

### Как считалось

- Вхождений `AddIfNotExists` в теле `LoadDefaultHotkeyBindings` (без комментария-образца на строке 1158): **236**.
  Одно из них — миграционное (строка 1210, ветка `HotMan.Version < 44`, заменяет старую
  `Ctrl+7` у `cm_ShowCmdLineHistory` на `Alt+F8`; та же привязка потом добавляется безусловно
  на строке 1224) — в дефолт для чистой установки **не входит** и ниже не считается.
- Итого дефолтных вызовов: **235** (217 для Windows/Linux + 18 альтернатив только для macOS/Darwin).
- Отдельных привязок «клавиша → команда» (один вызов может дать несколько, напр. `Alt+1…Alt+0`):
  **253 для Windows/Linux**, **271 с учётом Darwin-альтернатив**.
- Уникальных `cm_*`, имеющих хоть одну клавишу: **198 (Windows/Linux)**, **202 с учётом macOS**
  (Darwin-only команды: `cm_Open`, `cm_Options`, `cm_MainFontZoomIn`, `cm_MainFontZoomOut`).
- Главная форма: из **221** команды `cm_*` клавишу (хоть в каком контексте, Windows) имеют **87**,
  не имеют — **134** (кандидаты, §9.1). С учётом macOS не имеют 130.
- Все формы: из **382** команд клавишу (Windows) имеют **198**, не имеют — **184** (§9.1 + §9.2).

### Обозначения

- Контекст в колонке «Контекст» — имя формы/контрола Hotkey Manager: `Main` (главное окно),
  `Main / Files Panel` (главное окно, но действует, только когда фокус на файловом контроле панели;
  именно туда DC кладёт сочетания, конфликтующие с ОС и текстовым вводом, — комментарий в
  `uglobs.pas`, строки 1154–1156), `Viewer`, `Editor`, `Differ`, `Find Files`, `MultiRename`,
  `Synchronize Directories`, `Copy/Move Dialog`, `Confirmation`, `Edit Comment Dialog`.
- `SmkcSuper + 'F'` в исходнике = `Ctrl+F` на Windows/Linux и `Cmd+F` на macOS
  (`ukeyboard.pas:52`). `VK_… + [ssModifier]` = та же клавиша с Ctrl (Cmd на macOS).
  В таблицах для таких строк написано `Ctrl+…`, а macOS-вариант отмечен, если он задан явно.
- `Num+`, `Num-`, `Num*` — клавиши дополнительной цифровой клавиатуры (не основная строка цифр).
- Параметры в скобках после команды (`index=1`, `cursor=1`, `trashcan=reversesetting`, кодировки)
  взяты прямо из вызовов `AddIfNotExists`.
- Строки с пометкой «macOS» в Windows-сборку не попадают (`{$IFDEF DARWIN}`).
- Описания — русские подписи из `doublecmd.ru.po`, при необходимости уточнены по реализации
  в `umaincommands.pas` (напр. `cm_Rename` — это Move с диалогом, а `cm_RenameOnly` — переименование на месте).

---

## 1. Панели / навигация

Контексты: `Main`, если не указано иное; строки без пометки «Files Panel» работают по всему
главному окну, помеченные — только при фокусе на панели файлов.

### 1.1. Переходы по каталогам, история, диски

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+PgUp` | `cm_ChangeDirToParent` | Перейти в родительский каталог | Main |
| `Ctrl+\` | `cm_ChangeDirToRoot` | Перейти в корневой каталог | Main |
| `Ctrl+Shift+Home` | `cm_ChangeDirToHome` | Перейти в домашний каталог | Main / Files Panel |
| `Alt+Left` | `cm_ViewHistoryPrev` | Перейти к предыдущему каталогу по истории панели | Main |
| `Alt+Right` | `cm_ViewHistoryNext` | Перейти к следующему каталогу по истории панели | Main |
| `Ctrl+H` | `cm_DirHistory` | История каталогов (список посещённых каталогов) | Main |
| `Alt+Down` | `cm_DirHistory` | История каталогов (вторая клавиша той же команды) | Main |
| `Ctrl+D` | `cm_DirHotList` | Избранные каталоги (Directory Hotlist) | Main |
| `Ctrl+Shift+D` | `cm_ConfigDirHotList` | Настройка избранных каталогов | Main |
| `Alt+F1` | `cm_LeftOpenDrives` | Открыть список дисков левой панели | Main |
| `Alt+F2` | `cm_RightOpenDrives` | Открыть список дисков правой панели | Main |
| `Ctrl+1` | `cm_OpenDriveByIndex` (`index=1`) | Открыть диск/раздел по индексу 1 | Main |
| `Ctrl+2` | `cm_OpenDriveByIndex` (`index=2`) | Открыть диск/раздел по индексу 2 | Main |
| `Ctrl+3` | `cm_OpenDriveByIndex` (`index=3`) | Открыть диск/раздел по индексу 3 | Main |
| `Ctrl+4` | `cm_OpenDriveByIndex` (`index=4`) | Открыть диск/раздел по индексу 4 | Main |
| `Ctrl+5` | `cm_OpenDriveByIndex` (`index=5`) | Открыть диск/раздел по индексу 5 | Main |
| `Ctrl+6` | `cm_OpenDriveByIndex` (`index=6`) | Открыть диск/раздел по индексу 6 | Main |
| `Ctrl+7` | `cm_OpenDriveByIndex` (`index=7`) | Открыть диск/раздел по индексу 7 | Main |
| `Ctrl+8` | `cm_OpenDriveByIndex` (`index=8`) | Открыть диск/раздел по индексу 8 | Main |
| `Ctrl+9` | `cm_OpenDriveByIndex` (`index=9`) | Открыть диск/раздел по индексу 9 | Main |
| `Ctrl+Left` | `cm_TransferLeft` | Открыть каталог под курсором на левой панели | Main / Files Panel |
| `Ctrl+Right` | `cm_TransferRight` | Открыть каталог под курсором на правой панели | Main / Files Panel |
| `Alt+Z` | `cm_TargetEqualSource` | Получатель = источник: сделать противоположную панель копией активной | Main |
| `Ctrl+U` | `cm_Exchange` | Поменять панели местами (Swap Panels) | Main |

Отдельные боковые варианты тех же команд без клавиш — см. `cm_LeftEqualRight`,
`cm_RightEqualLeft`, `cm_SrcOpenDrives` в §9.1.

### 1.2. Режим отображения и сортировка панели

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+F1` | `cm_BriefView` | Краткий вид панели | Main |
| `Ctrl+F2` | `cm_ColumnsView` | Подробный (табличный) вид панели | Main |
| `Ctrl+Shift+F1` | `cm_ThumbnailsView` | Вид эскизами (thumbnails) | Main |
| `Ctrl+Shift+F8` | `cm_TreeView` | Панель дерева каталогов | Main |
| `Shift+Tab` | `cm_FocusTreeView` | Перейти в дерево каталогов | Main |
| `Ctrl+Q` | `cm_QuickView` | Быстрый просмотр (панель Quick View) | Main |
| `Ctrl+B` | `cm_FlatView` | Показать все файлы без подкаталогов (Flat view) активной панели | Main |
| `Ctrl+Shift+B` | `cm_FlatViewSel` | Flat view только в выделенном | Main |
| `Ctrl+Shift+H` | `cm_HorizontalFilePanels` | Панели одна над другой (horizontal mode) | Main |
| `Ctrl+R` | `cm_Refresh` | Обновить содержимое панели | Main |
| `Ctrl+.` | `cm_ShowSysFiles` | Показать/скрыть скрытые и системные файлы | Main |
| `Ctrl+F3` | `cm_SortByName` | Сортировать по имени | Main |
| `Ctrl+F4` | `cm_SortByExt` | Сортировать по расширению | Main |
| `Ctrl+F5` | `cm_SortByDate` | Сортировать по дате | Main |
| `Ctrl+F6` | `cm_SortBySize` | Сортировать по размеру | Main |

### 1.3. Командная строка главного окна

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Shift+F2` | `cm_FocusCmdLine` | Перейти к командной строке под панелями | Main |
| `Alt+F8` | `cm_ShowCmdLineHistory` | История командной строки | Main |
| `Ctrl+Down` | `cm_ShowCmdLineHistory` | История командной строки (вторая клавиша) | Main |
| `Ctrl+P` | `cm_AddPathToCmdLine` | Копировать путь каталога под курсором в командную строку | Main |
| `Ctrl+Enter` | `cm_AddFilenameToCmdLine` | Добавить имя файла под курсором в командную строку | Main |
| `Ctrl+Shift+Enter` | `cm_AddPathAndFilenameToCmdLine` | Добавить путь и имя файла под курсором в командную строку | Main |

### 1.4. Захардкоженные клавиши панели (не из LoadDefaultHotkeyBindings)

Эти сочетания в Hotkey Manager не настраиваются через `shortcuts.scf`, но фактически заняты.
Для полноты картины (и чтобы не назначить их в FileCommander на другое) — отдельно:

| Клавиша | Что делает | Контекст | Источник в DC |
|---|---|---|---|
| `Tab` | Переключить активную панель (левая ↔ правая) | Панель | `fmain.pas`, обработчик `VK_TAB` |
| `Enter` | Открыть файл/каталог/архив под курсором (`ChooseFile`) | Панель | `fileviews/ufileview.pas` (`VK_RETURN`) |
| `Shift+Enter` | Выполнить файл под курсором в терминале (`ProcessExtCommandFork`) | Панель | `fileviews/ufileview.pas` (`VK_RETURN` + Shift) |
| `Backspace` | В родительский каталог | Панель | `fileviews/ufileview.pas` (`VK_BACK`) |
| `Space` | Инвертировать выделение файла под курсором и (для папки) подсчитать её размер; при включённой настройке курсор сдвигается вниз | Панель | `fileviews/ucolumnsfileview.pas` (`VK_SPACE`) |
| `↑` `↓` `←` `→` `Home` `End` `PgUp` `PgDn` | Стандартная навигация списка (в т.ч. `←`/`→` — выбор объекта/прокрутка в зависимости от вида) | Панель | контролы списка |

### 1.5. macOS-only навигация (в Windows не действует)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Cmd+Down` | `cm_Open` | Открыть файл/каталог под курсором | Main, macOS only |
| `Cmd+Up` | `cm_ChangeDirToParent` | В родительский каталог | Main, macOS only |
| `Cmd+[` | `cm_ViewHistoryPrev` | Назад по истории каталогов | Main, macOS only |
| `Cmd+]` | `cm_ViewHistoryNext` | Вперёд по истории каталогов | Main, macOS only |
| `Shift+Cmd+.` | `cm_ShowSysFiles` | Показать скрытые/системные файлы | Main, macOS only |

---

## 2. Файлы / операции

### 2.1. Основные операции F-клавиш (TC-стиль)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `F2` | `cm_RenameOnly` | Переименовать файл/папку под курсором на месте (inline), без перемещения | Main |
| `Shift+F6` | `cm_RenameOnly` | Переименовать на месте (вторая клавиша) | Main |
| `F3` | `cm_View` | Просмотр файла(ов): открыть во внутреннем просмотрщике (или по ассоциации) | Main |
| `Shift+F3` | `cm_View` (`cursor=1`) | Просмотр только файла под курсором (параметр `cursor=1`) | Main |
| `F4` | `cm_Edit` | Редактировать файл(ы) во внутреннем редакторе (или внешнем по ассоциации) | Main |
| `Shift+F4` | `cm_EditNew` | Создать новый текстовый файл или открыть существующий в редакторе | Main |
| `F5` | `cm_Copy` | Копировать в противоположную панель (с диалогом копирования) | Main |
| `Shift+F5` | `cm_CopySamePanel` | Копировать в ту же панель | Main |
| `F6` | `cm_Rename` | Переместить/переименовать в противоположную панель (с диалогом) | Main |
| `F7` | `cm_MakeDir` | Создать каталог | Main |
| `F8` | `cm_Delete` | Удалить (в корзину или безвозвратно — по настройкам) | Main |
| `Shift+F8` | `cm_Delete` (`trashcan=reversesetting`) | Удалить с обращённой настройкой корзины: если обычно удаление идёт в корзину — на этот раз мимо, и наоборот | Main |
| `Alt+Enter` | `cm_FileProperties` | Свойства файла/папки под курсором | Main |
| `Alt+Del` | `cm_Wipe` | Стереть (Wipe, перезапись данных перед удалением) | Main |
| `Ctrl+Alt+Enter` | `cm_ShellExecute` | Открыть файл под курсором через ShellExecute (системная ассоциация, минуя встроенные просмотрщик/редактор) | Main |
| `Shift+F10` | `cm_ContextMenu` | Показать контекстное меню текущей записи (как клавиша Menu у Windows) | Main |

### 2.2. Подсчёт размера, буфер обмена, имена в буфер

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+L` | `cm_CalculateSpace` | Посчитать занимаемое место выделенного/текущего | Main |
| `Alt+Shift+Enter` | `cm_CountDirContent` | Показать размеры всех папок в панели (подсчёт для каждой строки) | Main |
| `Ctrl+C` | `cm_CopyToClipboard` | Копировать выделенные файлы в буфер обмена как файлы | Main / Files Panel |
| `Ctrl+X` | `cm_CutToClipboard` | Вырезать выделенные файлы в буфер обмена как файлы | Main / Files Panel |
| `Ctrl+V` | `cm_PasteFromClipboard` | Вставить файлы из буфера обмена | Main / Files Panel |
| `Ctrl+Shift+C` | `cm_CopyFullNamesToClip` | Копировать полные имена (с путём) выделенных файлов в буфер обмена текстом | Main / Files Panel |
| `Ctrl+Shift+X` | `cm_CopyNamesToClip` | Копировать имена файлов (без пути) в буфер обмена текстом | Main |

### 2.3. Выделение (marking)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+A` | `cm_MarkMarkAll` | Выделить все записи панели | Main / Files Panel |
| `Ctrl+Num+` | `cm_MarkMarkAll` | Выделить все (вторая клавиша, TC-стиль) | Main / Files Panel |
| `Num+` | `cm_MarkPlus` | Выделить группу… (диалог маски) | Main / Files Panel |
| `Shift+Num+` | `cm_MarkCurrentExtension` | Выделить все с тем же расширением, что у текущей записи | Main / Files Panel |
| `Ctrl+Num-` | `cm_MarkUnmarkAll` | Снять выделение со всех | Main / Files Panel |
| `Num-` | `cm_MarkMinus` | Снять выделение с группы… (диалог маски) | Main / Files Panel |
| `Shift+Num-` | `cm_UnmarkCurrentExtension` | Снять выделение с файлов тем же расширением | Main / Files Panel |
| `Num*` | `cm_MarkInvert` | Инвертировать выделение | Main / Files Panel |
| `Del` | `cm_Delete` | Удалить выделенное | Main / Files Panel |
| `Shift+Del` | `cm_Delete` (`trashcan=reversesetting`) | Удалить с обращённой настройкой корзины | Main / Files Panel |

### 2.4. Комментарий к файлу

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+Z` | `cm_EditComment` | Редактировать комментарий к файлу под курсором (описание, `descript.ion`) | Main / Files Panel |

> ⚠️ `Ctrl+Z` на панели в DC — **не Undo**, а комментарий к файлу. См. рекомендации в §11.

---

## 3. Поиск / фильтр

### 3.1. Поиск и фильтр в главном окне

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Alt+F7` | `cm_Search` | Поиск файлов… (открыть окно Find Files) | Main |
| `Ctrl+Shift+F7` | `cm_AddNewSearch` | Новый экземпляр поиска… (ещё одно окно Find Files) | Main |
| `Ctrl+S` | `cm_QuickSearch` | Быстрый поиск по имени в активной панели | Main |
| `Ctrl+F` | `cm_QuickFilter` | Быстрый фильтр активной панели (скрыть не подходящее под маску) | Main |

### 3.2. Окно Find Files (контекст `Find Files`)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `F3` | `cm_View` | Просмотреть текущий найденный файл | Find Files |
| `F4` | `cm_Edit` | Редактировать текущий найденный файл | Find Files |
| `F7` | `cm_IntelliFocus` | Перейти в поле «С текстом» / умный фокус на вводе текста поиска | Find Files |
| `F9` | `cm_Start` | Старт (начать поиск) | Find Files |
| `Esc` | `cm_CancelClose` | Остановить поиск или закрыть окно | Find Files |
| `Ctrl+N` | `cm_NewSearch` | Новый поиск (новое окно/экземпляр) | Find Files |
| `Ctrl+Shift+N` | `cm_NewSearchClearFilters` | Новый поиск с очисткой фильтров | Find Files |
| `Ctrl+L` | `cm_LastSearch` | Предыдущий поиск (восстановить параметры последнего) | Find Files |
| `Alt+1` | `cm_PageStandard` | Перейти к вкладке «Стандартный» | Find Files |
| `Alt+F7` | `cm_PageStandard` | Перейти к вкладке «Стандартный» (вторая клавиша) | Find Files |
| `Alt+2` | `cm_PageAdvanced` | Перейти к вкладке «Расширенный» | Find Files |
| `Alt+3` | `cm_PagePlugins` | Перейти к вкладке «Плагины» | Find Files |
| `Alt+4` | `cm_PageLoadSave` | Перейти к вкладке «Загрузить/Сохранить» | Find Files |
| `Alt+5` | `cm_PageResults` | Перейти к вкладке «Результаты» | Find Files |
| `Alt+F4` | `cm_FreeFromMem` | Остановить поиск, закрыть окно и освободить память | Find Files |
| `Ctrl+Tab` | `cm_PageNext` | Перейти на следующую вкладку диалога | Find Files |
| `Ctrl+Shift+Tab` | `cm_PagePrev` | Перейти на предыдущую вкладку диалога | Find Files |

> В Find Files `Alt+F4` перехвачен под `cm_FreeFromMem` и **не** закрывает окно обычным
> оконным способом, а останавливает поиск и освобождает экземпляр. В FileCommander такое
> поведение стоит переносить осознанно, а не как «закрыть диалог» по умолчанию.

---

## 4. Вкладки

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+T` | `cm_NewTab` | Новая вкладка в активной панели | Main |
| `Ctrl+W` | `cm_CloseTab` | Закрыть текущую вкладку | Main |
| `Ctrl+Tab` | `cm_NextTab` | Переключиться на следующую вкладку | Main |
| `Ctrl+Shift+Tab` | `cm_PrevTab` | Переключиться на предыдущую вкладку | Main |
| `Ctrl+Up` | `cm_OpenDirInNewTab` | Открыть каталог под курсором в новой вкладке активной панели | Main |
| `Ctrl+Shift+A` | `cm_ShowTabsList` | Показать список вкладок (панели) | Main |
| `Alt+1` | `cm_ActivateTabByIndex` (`index=1`) | Активировать вкладку 1 | Main |
| `Alt+2` | `cm_ActivateTabByIndex` (`index=2`) | Активировать вкладку 2 | Main |
| `Alt+3` | `cm_ActivateTabByIndex` (`index=3`) | Активировать вкладку 3 | Main |
| `Alt+4` | `cm_ActivateTabByIndex` (`index=4`) | Активировать вкладку 4 | Main |
| `Alt+5` | `cm_ActivateTabByIndex` (`index=5`) | Активировать вкладку 5 | Main |
| `Alt+6` | `cm_ActivateTabByIndex` (`index=6`) | Активировать вкладку 6 | Main |
| `Alt+7` | `cm_ActivateTabByIndex` (`index=7`) | Активировать вкладку 7 | Main |
| `Alt+8` | `cm_ActivateTabByIndex` (`index=8`) | Активировать вкладку 8 | Main |
| `Alt+9` | `cm_ActivateTabByIndex` (`index=9`) | Активировать вкладку 9 | Main |
| `Alt+0` | `cm_ActivateTabByIndex` (`index=-1`) | Активировать 10-ю вкладку | Main |
| `Cmd+W` | `cm_CloseTab` | Закрыть текущую вкладку | Main, macOS only |

---

## 5. Просмотрщик / редактор

### 5.1. Внутренний просмотрщик (Viewer)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `F1` | `cm_About` | О программе | Viewer |
| `F2` | `cm_Reload` | Перезагрузить файл | Viewer |
| `N` | `cm_LoadNextFile` | Следующий файл в каталоге | Viewer |
| `Alt+Right` | `cm_LoadNextFile` | Следующий файл (вторая клавиша) | Viewer |
| `P` | `cm_LoadPrevFile` | Предыдущий файл в каталоге | Viewer |
| `Alt+Left` | `cm_LoadPrevFile` | Предыдущий файл (вторая клавиша) | Viewer |
| `1` | `cm_ShowAsText` | Показать как текст | Viewer |
| `2` | `cm_ShowAsBin` | Показать в двоичном виде | Viewer |
| `3` | `cm_ShowAsHex` | Показать в шестнадцатеричном виде | Viewer |
| `4` | `cm_ShowAsDec` | Показать в десятичном виде | Viewer |
| `5` | `cm_ShowAsBook` | Показать в режиме «Книга» (текст с колонками) | Viewer |
| `6` | `cm_ShowGraphics` | Показать как графику (картинку) | Viewer |
| `7` | `cm_ShowPlugins` | Показать через плагины просмотрщика (WLX) | Viewer |
| `8` | `cm_ShowOffice` | Показать офисные XML (только текст) | Viewer |
| `9` | `cm_ShowCode` | Показать как код | Viewer |
| `C` | `cm_ImageCenter` | Центрировать картинку в окне | Viewer |
| `F` | `cm_StretchImage` | Растянуть картинку в размер окна | Viewer |
| `L` | `cm_StretchOnlyLarge` | Растягивать в размер окна только большие картинки | Viewer |
| `W` | `cm_WrapText` | Переносить строки | Viewer |
| `F6` | `cm_ShowCaret` | Показывать текстовый курсор | Viewer |
| `Q` | `cm_ExitViewer` | Выход из просмотрщика | Viewer |
| `Esc` | `cm_ExitViewer` | Выход из просмотрщика (вторая клавиша) | Viewer |
| `Ctrl+F` | `cm_Find` | Найти… (`SmkcSuper+F`: Ctrl на Win/Linux, Cmd на macOS) | Viewer |
| `F7` | `cm_Find` | Найти… (вторая клавиша) | Viewer |
| `F3` | `cm_FindNext` | Найти далее | Viewer |
| `Shift+F3` | `cm_FindPrev` | Найти предыдущее | Viewer |
| `~` (клавиша Ё, `` ` ``) | `cm_Preview` | Предварительный просмотр (режим preview) | Viewer |
| `Num+` | `cm_ZoomIn` | Увеличить (масштаб картинки) | Viewer |
| `Num-` | `cm_ZoomOut` | Уменьшить (масштаб картинки) | Viewer |
| `Ctrl+G` | `cm_GotoLine` | Перейти к строке… | Viewer (Win/Linux) |
| `Alt+Enter` | `cm_Fullscreen` | Развернуть на весь экран | Viewer |
| `Ctrl+P` | `cm_Print` | Печать… | Viewer |
| `Ctrl+A` | `cm_SelectAll` | Выделить всё | Viewer |
| `Ctrl+C` | `cm_CopyToClipboard` | Копировать фрагмент/текст в буфер обмена | Viewer |
| `Ctrl+Z` | `cm_Undo` | Отменить (в редактируемых режимах, напр. hex) | Viewer |
| `A` | `cm_ChangeEncoding` (`ANSI`) | Сменить кодировку на ANSI | Viewer |
| `S` | `cm_ChangeEncoding` (`OEM`) | Сменить кодировку на OEM | Viewer |
| `Z` | `cm_ChangeEncoding` (`UTF-8`) | Сменить кодировку на UTF-8 | Viewer |
| `X` | `cm_ChangeEncoding` (`UTF-16LE`) | Сменить кодировку на UTF-16LE | Viewer |
| `Cmd+L` | `cm_GotoLine` | Перейти к строке… | Viewer, macOS only |
| `Cmd+G` | `cm_FindNext` | Найти далее | Viewer, macOS only |
| `Cmd+=` | `cm_ZoomIn` | Увеличить | Viewer, macOS only |
| `Cmd+-` | `cm_ZoomOut` | Уменьшить | Viewer, macOS only |

> Однобуквенные клавиши Viewer (`1`–`9`, `A/C/F/L/W/N/P/Q/S/X/Z`) действуют только внутри
> просмотрщика и перехватывают ввод, пока фокус не в строке поиска/текстовом поле.
> В FileCommander их стоит активировать только при фокусе на самом вьювере, а не на диалоге поиска.

### 5.2. Внутренний редактор (Editor)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+F` | `cm_EditFind` | Найти… (`SmkcSuper+F`) | Editor |
| `F7` | `cm_EditFind` | Найти… (вторая клавиша) | Editor |
| `F2` | `cm_FileSave` | Сохранить | Editor |
| `Ctrl+S` | `cm_FileSave` | Сохранить (вторая клавиша, `SmkcSuper+S`) | Editor |
| `F3` | `cm_EditFindNext` | Найти далее | Editor |
| `Shift+F3` | `cm_EditFindPrevious` | Найти предыдущее | Editor |
| `Alt+X` | `cm_FileExit` | Выход из редактора (первой клавишей — legacy-подпись в меню) | Editor |
| `Esc` | `cm_FileExit` | Выход из редактора (вторая клавиша) | Editor |
| `Ctrl+X` | `cm_EditCut` | Вырезать | Editor |
| `Ctrl+N` | `cm_FileNew` | Создать (новый файл) | Editor |
| `Ctrl+O` | `cm_FileOpen` | Открыть… | Editor |
| `Ctrl+R` | `cm_EditRplc` | Заменить… | Editor |
| `Ctrl+C` | `cm_EditCopy` | Копировать | Editor |
| `Ctrl+Z` | `cm_EditUndo` | Отменить | Editor |
| `Ctrl+V` | `cm_EditPaste` | Вставить | Editor |
| `Ctrl+A` | `cm_EditSelectAll` | Выделить всё | Editor |
| `Ctrl+Shift+Z` | `cm_EditRedo` | Повторить | Editor |
| `Ctrl+G` | `cm_EditGotoLine` | Перейти к строке… | Editor (Win/Linux) |
| `Cmd+L` | `cm_EditGotoLine` | Перейти к строке… | Editor, macOS only |
| `Cmd+G` | `cm_EditFindNext` | Найти далее | Editor, macOS only |
| `Cmd+=` | `cm_ZoomIn` | Увеличить шрифт редактора | Editor, macOS only |
| `Cmd+-` | `cm_ZoomOut` | Уменьшить шрифт редактора | Editor, macOS only |

> Навигация по тексту в редакторе (стрелки, Home/End, выделение и т.п.) — стандартные
> keystrokes контрола SynEdit из `feditor.lfm` (`Keystrokes = <… ecUp …>`), в Hotkey Manager
> не входят и здесь не перечислены.

### 5.3. Сравнение файлов (Differ)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+R` | `cm_Reload` | Перезагрузить | Differ |
| `Ctrl+F` | `cm_Find` | Найти… (`SmkcSuper+F`) | Differ |
| `F7` | `cm_Find` | Найти… (вторая клавиша) | Differ |
| `F3` | `cm_FindNext` | Найти далее | Differ |
| `Shift+F3` | `cm_FindPrev` | Найти предыдущее | Differ |
| `Alt+Down` | `cm_NextDifference` | Следующее отличие | Differ |
| `Alt+Up` | `cm_PrevDifference` | Предыдущее отличие | Differ |
| `Alt+Home` | `cm_FirstDifference` | Первое отличие | Differ |
| `Alt+End` | `cm_LastDifference` | Последнее отличие | Differ |
| `Alt+X` | `cm_Exit` | Выход | Differ |
| `Alt+Left` | `cm_CopyRightToLeft` | Копировать блок налево (справа налево) | Differ |
| `Alt+Right` | `cm_CopyLeftToRight` | Копировать блок направо (слева направо) | Differ |
| `Ctrl+X` | `cm_EditCut` | Вырезать | Differ |
| `Ctrl+C` | `cm_EditCopy` | Копировать | Differ |
| `Ctrl+Z` | `cm_EditUndo` | Отменить | Differ |
| `Ctrl+V` | `cm_EditPaste` | Вставить | Differ |
| `Ctrl+A` | `cm_EditSelectAll` | Выделить всё | Differ |
| `Ctrl+Shift+Z` | `cm_EditRedo` | Повторить | Differ |
| `Ctrl+L` | `cm_GotoLine` | Перейти к строке… (в Differ — `Ctrl+L`, не `Ctrl+G`!) | Differ |
| `Cmd+G` | `cm_FindNext` | Найти далее | Differ, macOS only |

### 5.4. Диалог комментария к файлу

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `F2` | `cm_SaveDescription` | Сохранить описание (комментарий) | Edit Comment Dialog |

---

## 6. Архивы

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+PgDn` | `cm_OpenArchive` | Попробовать открыть архив (архив под курсором — как каталог) | Main |
| `Alt+F5` | `cm_PackFiles` | Упаковать… выделенное в архив | Main |
| `Alt+F9` | `cm_ExtractFiles` | Распаковать… выделенное/текущий архив | Main |
| `Alt+Shift+F9` | `cm_TestArchive` | Протестировать архив(ы) | Main |

---

## 7. Сеть / VFS

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+K` | `cm_MapNetworkDrive` | Подключить сетевой диск… (`VK_K` + ssModifier) | Main |

Больше сетевых/VFS-команд с дефолтными клавишами в главном окне нет: `cm_NetworkConnect`,
`cm_NetworkDisconnect`, `cm_OpenVirtualFileSystemList`, `cm_CopyNetNamesToClip` — без клавиш (§9.1).
Открытие архива как VFS фактически покрывается `Ctrl+PgDn` (`cm_OpenArchive`) и Enter на архиве.

---

## 8. Инструменты

### 8.1. Общие команды главного окна

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `F1` | `cm_HelpIndex` | Содержание справки (Help Index) | Main |
| `F9` | `cm_RunTerm` | Пуск терминала | Main |
| `Ctrl+O` | `cm_ToggleFullscreenConsole` | Переключить окно консоли в полноэкранный режим и обратно | Main |
| `Alt+V` | `cm_OperationsViewer` | Файловые операции (журнал/просмотр выполняющихся и выполненных операций) | Main |
| `Alt+X` | `cm_Exit` | Выход из Double Commander | Main |
| `Shift+F12` | `cm_DoAnyCmCommand` | Выполнить внутреннюю команду… (селектор всех `cm_*`) | Main |
| `Ctrl+M` | `cm_MultiRename` | Групповое переименование (открыть инструмент MultiRename, §8.2) | Main |
| `Cmd+,` | `cm_Options` | Параметры… | Main, macOS only |
| `Cmd+=` | `cm_MainFontZoomIn` | Увеличить шрифт главного окна | Main / Files Panel, macOS only |
| `Cmd+-` | `cm_MainFontZoomOut` | Уменьшить шрифт главного окна | Main / Files Panel, macOS only |

> Синхронизация каталогов (`cm_SyncDirs`) дефолтной клавиши в главном окне не имеет (§9.1),
> внутри её диалога клавиши — §8.3.

### 8.2. Групповое переименование (MultiRename)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+R` | `cm_ResetAll` | Восстановить всё (сбросить шаблон обратно) | MultiRename |
| `Ctrl+I` | `cm_InvokeEditor` | Редактировать (открыть имена в редакторе) | MultiRename |
| `F3` | `cm_LoadNamesFromFile` | Загрузить имена из файла… | MultiRename |
| `F4` | `cm_EditNames` | Редактировать имена… | MultiRename |
| `Shift+F4` | `cm_EditNewNames` | Редактировать текущие новые имена… | MultiRename |
| `F10` | `cm_Config` | Настройки (конфигурация инструмента) | MultiRename |
| `F9` | `cm_Rename` | Выполнить переименование | MultiRename |
| `Esc` | `cm_Close` | Закрыть диалог | MultiRename |
| `Shift+F2` | `cm_ShowPresetsMenu` | Показать меню шаблонов | MultiRename |
| `F2` | `cm_DropDownPresetList` | Раскрыть список шаблонов (пресетов) | MultiRename |
| `Alt+0` | `cm_LoadLastPreset` | Загрузить последний шаблон | MultiRename |
| `Alt+1` | `cm_LoadPreset1` | Загрузить шаблон 1 | MultiRename |
| `Alt+2` | `cm_LoadPreset2` | Загрузить шаблон 2 | MultiRename |
| `Alt+3` | `cm_LoadPreset3` | Загрузить шаблон 3 | MultiRename |
| `Alt+4` | `cm_LoadPreset4` | Загрузить шаблон 4 | MultiRename |
| `Alt+5` | `cm_LoadPreset5` | Загрузить шаблон 5 | MultiRename |
| `Alt+6` | `cm_LoadPreset6` | Загрузить шаблон 6 | MultiRename |
| `Alt+7` | `cm_LoadPreset7` | Загрузить шаблон 7 | MultiRename |
| `Alt+8` | `cm_LoadPreset8` | Загрузить шаблон 8 | MultiRename |
| `Alt+9` | `cm_LoadPreset9` | Загрузить шаблон 9 | MultiRename |
| `Ctrl+S` | `cm_SavePreset` | Сохранить шаблон | MultiRename |
| `F12` | `cm_SavePresetAs` | Сохранить шаблон как… | MultiRename |
| `Shift+F6` | `cm_RenamePreset` | Переименовать шаблон | MultiRename |
| `Ctrl+D` | `cm_DeletePreset` | Удалить шаблон | MultiRename |
| `Ctrl+Shift+S` | `cm_SortPresets` | Сортировать шаблоны | MultiRename |
| `Ctrl+F1` | `cm_PlgnNameMask` | Вставить плейсхолдер плагинов в маску имени | MultiRename |
| `Ctrl+F2` | `cm_AnyNameMask` | Вставить плейсхолдер имени файла в маску имени | MultiRename |
| `Ctrl+F3` | `cm_NameNameMask` | Вставить плейсхолдер имени в маску имени | MultiRename |
| `Ctrl+F4` | `cm_ExtNameMask` | Вставить плейсхолдер расширения в маску имени | MultiRename |
| `Ctrl+F5` | `cm_DateNameMask` | Вставить плейсхолдер даты в маску имени | MultiRename |
| `Ctrl+F6` | `cm_TimeNameMask` | Вставить плейсхолдер времени в маску имени | MultiRename |
| `Ctrl+F7` | `cm_CtrNameMask` | Вставить плейсхолдер счётчика в маску имени | MultiRename |
| `Ctrl+Shift+F1` | `cm_PlgnExtMask` | Вставить плейсхолдер плагинов в маску расширения | MultiRename |
| `Ctrl+Shift+F2` | `cm_AnyExtMask` | Вставить плейсхолдер расширения в маску расширения | MultiRename |
| `Ctrl+Shift+F3` | `cm_NameExtMask` | Вставить плейсхолдер имени в маску расширения | MultiRename |
| `Ctrl+Shift+F4` | `cm_ExtExtMask` | Вставить плейсхолдер расширения в маску расширения | MultiRename |
| `Ctrl+Shift+F5` | `cm_DateExtMask` | Вставить плейсхолдер даты в маску расширения | MultiRename |
| `Ctrl+Shift+F6` | `cm_TimeExtMask` | Вставить плейсхолдер времени в маску расширения | MultiRename |
| `Ctrl+Shift+F7` | `cm_CtrExtMask` | Вставить плейсхолдер счётчика в маску расширения | MultiRename |

### 8.3. Синхронизация каталогов (Synchronize Directories)

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+M` | `cm_SelectClear` | Снять метку копирования/удаления | Synchronize Directories |
| `Ctrl+D` | `cm_SelectCopyDefault` | Отметить для копирования (направление по умолчанию) | Synchronize Directories |
| `Ctrl+W` | `cm_SelectCopyReverse` | Поменять направление копирования | Synchronize Directories |
| `Ctrl+L` | `cm_SelectCopyLeftToRight` | Отметить для копирования слева направо | Synchronize Directories |
| `Ctrl+R` | `cm_SelectCopyRightToLeft` | Отметить для копирования справа налево | Synchronize Directories |

### 8.4. Диалоги копирования/перемещения и подтверждения

| Клавиша | Команда (`cm_*`) | Что делает | Контекст |
|---|---|---|---|
| `F2` | `cm_AddToQueue` | Добавить операцию в очередь (кнопка Add to Queue) | Confirmation |
| `F2` | `cm_AddToQueue` | Добавить операцию в очередь | Copy/Move Dialog |
| `F5` | `cm_ToggleSelectionInName` | Циклически переключать выделение в поле имени назначения (целое имя / имя без расширения / расширение / путь) | Copy/Move Dialog |
| `F6` | `cm_ToggleSelectionInName` | Циклически переключать выделение в поле имени назначения (вторая клавиша) | Copy/Move Dialog |

---

## 9. Команды без горячих клавиш по умолчанию (кандидаты для назначения)

Определение: команда объявлена как `procedure cm_…`, но ни один
`AddIfNotExists` в `LoadDefaultHotkeyBindings` не ссылается на неё
(Windows/Linux; macOS-only привязки отмечены для `cm_Open`, `cm_Options`,
`cm_MainFontZoomIn`, `cm_MainFontZoomOut` — они есть только под Cmd).
Всего таких команд: **184** — 134 главных (§9.1) и 50 из остальных форм (§9.2).
Это не «мёртвые» команды: большинство доступно из меню, тулбара, по параметрам
`cm_…` из кнопок/скриптов или как внутренние команды панелей.

### 9.1. Команды главного окна без клавиш (134)

#### Панели, навигация, вид, сортировка, командная строка

| Команда (`cm_*`) | Что делает |
|---|---|
| `cm_CmdLineNext` | Следующая командная строка |
| `cm_CmdLinePrev` | Предыдущая командная строка |
| `cm_LeftFlatView` | Flat view в левой панели |
| `cm_RightFlatView` | Flat view в правой панели |
| `cm_LeftEqualRight` | Левая панель := правая |
| `cm_RightEqualLeft` | Правая панель := левая |
| `cm_SrcOpenDrives` | Открыть список дисков активной панели (без привязки к стороне) |
| `cm_OpenBar` | Открыть BAR-файл (панель кнопок) |
| `cm_ShowButtonMenu` | Показать панель инструментов (button bar) |
| `cm_GoToFirstEntry` | Курсор на первую папку или файл в списке |
| `cm_GoToLastEntry` | Курсор на последнюю папку или файл в списке |
| `cm_GoToFirstFile` | Курсор на первый файл в списке |
| `cm_GoToNextEntry` | Курсор на следующую папку или файл |
| `cm_GoToPrevEntry` | Курсор на предыдущую папку или файл |
| `cm_GoToLastFile` | Курсор на последний файл в списке |
| `cm_EditPath` | Редактировать путь в заголовке панели |
| `cm_ShowMainMenu` | Показать главное меню |
| `cm_FocusSwap` | Переключить фокус между панелями (Swap focus) |
| `cm_SyncChangeDir` | Синхронная навигация (вторая панель следует за активной) |
| `cm_ChangeDir` | Сменить каталог (с параметром пути) |
| `cm_ViewHistory` | Показать историю посещённых каталогов активной вкладки (список; Prev/Next — с клавишами, сам список — без) |
| `cm_PanelsSplitterPerPos` | Установить позицию разделителя панелей (с параметром, %) |
| `cm_Minimize` | Свернуть окно |
| `cm_SwitchIgnoreList` | Вкл/выкл игнорирования имён файлов по ignore-list |
| `cm_WorkWithDirectoryHotlist` | Работа с избранными каталогами и параметрами |
| `cm_LeftBriefView` | Краткий вид в левой панели |
| `cm_RightBriefView` | Краткий вид в правой панели |
| `cm_LeftColumnsView` | Подробный вид в левой панели |
| `cm_RightColumnsView` | Подробный вид в правой панели |
| `cm_LeftThumbView` | Эскизы в левой панели |
| `cm_RightThumbView` | Эскизы в правой панели |
| `cm_ReverseOrder` | Обратный порядок сортировки активной панели |
| `cm_LeftReverseOrder` | Обратный порядок в левой панели |
| `cm_RightReverseOrder` | Обратный порядок в правой панели |
| `cm_UniversalSingleDirectSort` | Сортировка по параметрам (универсальная, с параметрами) |
| `cm_SortByAttr` | Сортировать по атрибутам |
| `cm_LeftSortByName` | Сортировать по имени в левой панели |
| `cm_LeftSortByExt` | Сортировать по расширению в левой панели |
| `cm_LeftSortByDate` | Сортировать по дате в левой панели |
| `cm_LeftSortBySize` | Сортировать по размеру в левой панели |
| `cm_LeftSortByAttr` | Сортировать по атрибутам в левой панели |
| `cm_RightSortByName` | Сортировать по имени в правой панели |
| `cm_RightSortByExt` | Сортировать по расширению в правой панели |
| `cm_RightSortByDate` | Сортировать по дате в правой панели |
| `cm_RightSortBySize` | Сортировать по размеру в правой панели |
| `cm_RightSortByAttr` | Сортировать по атрибутам в правой панели |
| `cm_SetSortMode` | Установить метод сортировки (с параметром режима) |
| `cm_MainFontZoomIn` | Увеличить шрифт главного окна (macOS: `Cmd+=`; на Windows клавиши нет) |
| `cm_MainFontZoomOut` | Уменьшить шрифт главного окна (macOS: `Cmd+-`; на Windows клавиши нет) |

#### Файлы, выделение, буфер обмена

| Команда (`cm_*`) | Что делает |
|---|---|
| `cm_Open` | Открыть файл/каталог под курсором (macOS: `Cmd+Down`; на Windows — захардкоженный `Enter`, §1.4) |
| `cm_CopyNoAsk` | Копировать без запроса подтверждения |
| `cm_RenameNoAsk` | Переместить/переименовать без запроса подтверждения |
| `cm_CheckSumCalc` | Посчитать контрольные суммы… |
| `cm_CheckSumVerify` | Проверить контрольные суммы… |
| `cm_SetFileProperties` | Изменить атрибуты… (внимание: это не `cm_FileProperties` с `Alt+Enter`, а пакетная смена атрибутов) |
| `cm_FileLinker` | Объединить файлы… (Linker) |
| `cm_FileSpliter` | Разрезать файл… (Splitter; написание `Spliter` — как в коде DC) |
| `cm_HardLink` | Создать жёсткую ссылку… |
| `cm_SymLink` | Создать символическую ссылку… |
| `cm_MarkCurrentName` | Выделить все файлы по текущему имени |
| `cm_UnmarkCurrentName` | Снять выделение по текущему имени |
| `cm_MarkCurrentNameExt` | Выделить все по текущему имени и расширению |
| `cm_UnmarkCurrentNameExt` | Снять выделение по текущему имени и расширению |
| `cm_MarkCurrentPath` | Выделить все с этим путём |
| `cm_UnmarkCurrentPath` | Снять выделение с этого пути |
| `cm_SaveSelection` | Сохранить выделение |
| `cm_RestoreSelection` | Восстановить выделение |
| `cm_SaveSelectionToFile` | Сохранить выделение в файл… |
| `cm_LoadSelectionFromFile` | Загрузить выделение из файла… |
| `cm_LoadSelectionFromClip` | Загрузить выделение из буфера обмена |
| `cm_CopyFileDetailsToClip` | Копировать содержимое всех видимых колонок в буфер обмена |
| `cm_SaveFileDetailsToFile` | Сохранить содержимое всех видимых колонок в файл |
| `cm_CopyPathOfFilesToClip` | Копировать полный путь выделенных файлов в буфер |
| `cm_CopyPathNoSepOfFilesToClip` | Копировать полный путь без конечного разделителя каталогов |
| `cm_LoadList` | Загрузить список (файлов из текстового списка в панель) |
| `cm_AddToStash` | Добавить в хранилище (Stash) |
| `cm_RemoveFromStash` | Удалить из хранилища |
| `cm_EmptyStash` | Очистить хранилище |

#### Вкладки

| Команда (`cm_*`) | Что делает |
|---|---|
| `cm_RenameTab` | Переименовать вкладку |
| `cm_CloseAllTabs` | Закрыть все вкладки панели |
| `cm_CloseDuplicateTabs` | Закрыть дубликаты вкладок |
| `cm_MoveTabLeft` | Переместить текущую вкладку влево |
| `cm_MoveTabRight` | Переместить текущую вкладку вправо |
| `cm_SaveTabs` | Сохранить вкладки в файл… |
| `cm_LoadTabs` | Загрузить вкладки из файла… |
| `cm_SetTabOptionNormal` | Сделать текущую вкладку обычной |
| `cm_SetTabOptionPathLocked` | Заблокировать текущую вкладку (путь фиксирован) |
| `cm_SetTabOptionPathResets` | Заблокировать вкладку, но разрешить смену каталога |
| `cm_SetTabOptionDirsInNewTab` | Заблокировать вкладку и открывать каталоги в новых вкладках |
| `cm_SetAllTabsOptionNormal` | Сделать все вкладки обычными |
| `cm_SetAllTabsOptionPathLocked` | Заблокировать все вкладки |
| `cm_SetAllTabsOptionPathResets` | Все вкладки заблокированы со сменой каталога |
| `cm_SetAllTabsOptionDirsInNewTab` | Все вкладки заблокированы, каталоги — в новых вкладках |
| `cm_CopyAllTabsToOpposite` | Скопировать все вкладки на противоположную панель |
| `cm_ConfigFolderTabs` | Настройка вкладок папок (folder tabs) |
| `cm_ConfigFavoriteTabs` | Настройка избранных вкладок |
| `cm_LoadFavoriteTabs` | Загрузить вкладки из избранных |
| `cm_SaveFavoriteTabs` | Сохранить текущие вкладки как избранные |
| `cm_ReloadFavoriteTabs` | Перезагрузить последние загруженные избранные вкладки |
| `cm_PreviousFavoriteTabs` | Загрузить предыдущие избранные вкладки из списка |
| `cm_NextFavoriteTabs` | Загрузить следующие избранные вкладки из списка |
| `cm_ResaveFavoriteTabs` | Пересохранить последние загруженные избранные вкладки |

#### Поиск, сравнение, синхронизация, сеть/VFS

| Команда (`cm_*`) | Что делает |
|---|---|
| `cm_CompareContents` | Сравнить по содержимому (Compare by Contents) |
| `cm_CompareDirectories` | Сравнить каталоги |
| `cm_SyncDirs` | Синхронизировать каталоги… |
| `cm_ViewSearches` | Список запущенных окон поиска |
| `cm_DeleteSearches` | Остановить и закрыть все окна поиска, освободить память |
| `cm_ConfigSearches` | Настройка поиска (сохранённые поиски) |
| `cm_NetworkConnect` | Соединиться с сервером… (сеть) |
| `cm_NetworkDisconnect` | Разорвать соединение |
| `cm_CopyNetNamesToClip` | Копировать в буфер имена с UNC-путём |
| `cm_OpenVirtualFileSystemList` | Открыть список VFS (плагинов файловых систем) |

#### Инструменты, настройки, справка, журнал

| Команда (`cm_*`) | Что делает |
|---|---|
| `cm_Options` | Параметры… (macOS: `Cmd+,`; на Windows клавиши нет) |
| `cm_Keyboard` | Горячие клавиши (открыть редактор сочетаний) |
| `cm_ConfigHotKeys` | Настройка горячих клавиш |
| `cm_VisitHomePage` | Посетить сайт Double Commander |
| `cm_FileAssoc` | Настройка файловых ассоциаций |
| `cm_ConfigArchivers` | Настройка архиваторов |
| `cm_ConfigPlugins` | Настройка плагинов |
| `cm_AddPlugin` | Добавить плагин |
| `cm_ConfigToolbars` | Настройка панели инструментов (Toolbar…) |
| `cm_ConfigTooltips` | Настройка всплывающих подсказок |
| `cm_ConfigTreeViewMenus` | Настройка древовидного меню |
| `cm_ConfigTreeViewMenusColors` | Настройка цветов древовидного меню |
| `cm_ConfigSavePos` | Сохранить позицию (окон/панелей) |
| `cm_ConfigSaveSettings` | Сохранить настройки |
| `cm_ClearLogWindow` | Очистить окно протокола (лога) |
| `cm_ClearLogFile` | Очистить файл протокола |
| `cm_ViewLogFile` | Просмотреть файл протокола |
| `cm_Benchmark` | Тест производительности |
| `cm_ExecuteScript` | Выполнить скрипт (Lua) |
| `cm_DebugShowCommandParameters` | Показать параметры команды (отладка) |
| `cm_CallPlatformFunctions` | Вызвать функции платформы |
| `cm_ExecuteToolbarItem` | Выполнить элемент тулбара по ID (программная команда без подписи в lfm) |

Несколько команд §9.1 имеют «парную» клавишу у родственной команды и потому
кандидатами являются условно: `cm_ViewHistory` (список) при живых `cm_ViewHistoryPrev/Next`,
`cm_SrcOpenDrives` при живых Left/Right-вариантах, `cm_SetFileProperties` при живом
`cm_FileProperties` (`Alt+Enter`), `cm_Options`/`cm_Open`/`cm_MainFontZoom*` — только macOS.

### 9.2. Команды остальных форм без клавиш (50)

| Команда (`cm_*`) | Что делает | Форма |
|---|---|---|
| `cm_AutoReload` | Автообновление (перечитывать файл при изменении на диске) | Viewer |
| `cm_Cancel` | Отмена | Find Files |
| `cm_ClearExtMask` | Очистить маску расширения | MultiRename |
| `cm_ClearNameMask` | Очистить маску имени | MultiRename |
| `cm_ConfHigh` | Настройки (подсветки/синтаксиса) | Editor |
| `cm_ConfigFileSearchHotKeys` | Настройка горячих клавиш окна поиска | Find Files |
| `cm_CopyFile` | Копировать файл (из просмотрщика) | Viewer |
| `cm_CopyPropertiesLeftToRight` | Копировать свойства файлов слева направо… | Synchronize Directories |
| `cm_CopyPropertiesRightToLeft` | Копировать свойства файлов справа налево… | Synchronize Directories |
| `cm_CopyToClipboardFormatted` | Копировать в буфер с форматированием | Viewer |
| `cm_DeleteBoth` | Удалить с обеих сторон | Synchronize Directories |
| `cm_DeleteFile` | Удалить файл (из просмотрщика) | Viewer |
| `cm_DeleteLeft` | Удалить слева | Synchronize Directories |
| `cm_DeleteRight` | Удалить справа | Synchronize Directories |
| `cm_EditDelete` | Удалить (фрагмент/символ) | Editor, Differ |
| `cm_EditLineEndCr` | Концы строк: Mac (CR) | Editor |
| `cm_EditLineEndCrLf` | Концы строк: Windows (CRLF) | Editor |
| `cm_EditLineEndLf` | Концы строк: Unix (LF) | Editor |
| `cm_EditTimeDate` | Вставить время и дату | Editor |
| `cm_FeedToListbox` | Файлы на панель (Feed to listbox: результат поиска — в панель) | Find Files |
| `cm_FileReload` | Перезагрузить файл | Editor |
| `cm_FileSaveAs` | Сохранить как… | Editor |
| `cm_FindReplace` | Заменить… | Differ |
| `cm_FreeFromMemAllOthers` | Остановить и закрыть все другие окна поиска | Find Files |
| `cm_GoToFile` | Перейти к файлу (в результатах поиска) | Find Files |
| `cm_LoadNamesFromClipboard` | Загрузить имена из буфера обмена | MultiRename |
| `cm_LoadPreset` | Загрузить шаблон по имени или индексу (с параметром) | MultiRename |
| `cm_MirrorHorz` | Отразить картинку по горизонтали | Viewer |
| `cm_MirrorVert` | Отразить картинку по вертикали | Viewer |
| `cm_MoveFile` | Переместить файл (из просмотрщика) | Viewer |
| `cm_PrintSetup` | Параметры печати… | Viewer |
| `cm_Rotate180` | Повернуть картинку на 180° | Viewer |
| `cm_Rotate270` | Повернуть картинку на 270° | Viewer |
| `cm_Rotate90` | Повернуть картинку на 90° | Viewer |
| `cm_Save` | Сохранить (в просмотрщике/Differ) | Viewer, Differ |
| `cm_SaveAs` | Сохранить как… | Viewer, Differ |
| `cm_SaveLeft` | Сохранить левую часть | Differ |
| `cm_SaveRight` | Сохранить правую часть | Differ |
| `cm_Screenshot` | Скриншот (снимок картинки из просмотрщика) | Viewer |
| `cm_ScreenshotDelay3sec` | Скриншот с задержкой 3 секунды | Viewer |
| `cm_ScreenshotDelay5sec` | Скриншот с задержкой 5 секунд | Viewer |
| `cm_ScreenshotWithDelay` | Скриншот с задержкой (параметризуемая) | Viewer |
| `cm_SelectDeleteBoth` | Отметить для удаления с обеих сторон | Synchronize Directories |
| `cm_SelectDeleteLeft` | Отметить для удаления слева | Synchronize Directories |
| `cm_SelectDeleteRight` | Отметить для удаления справа | Synchronize Directories |
| `cm_ShowAsWrapText` | Показать как текст с разрывами строк | Viewer |
| `cm_ShowTransparency` | Показывать прозрачность картинки | Viewer |
| `cm_ViewRenameLogFile` | Просмотреть файл протокола переименования | MultiRename |
| `cm_WordWrap` | Перенос слов | Editor |
| `cm_Zoom` | Увеличение (задать масштаб, с параметром) | Viewer |

---

## 10. Занятые сочетания в DC (не назначать на другое без осознанного решения)

Сводка по главному окну (Main + Files Panel). Формат: клавиша → в DC это … .
Сочетания в диалогах (Viewer/Editor/Differ/Find/MultiRename/Sync) заняты только там
и перечислены в своих разделах; здесь — главное окно и захардкоженная навигация.

| Клавиша | В DC занято под | Контекст |
|---|---|---|
| `F1` | `cm_HelpIndex` — справка | Main |
| `F2`, `Shift+F6` | `cm_RenameOnly` — переименовать на месте | Main |
| `F3`, `Shift+F3` | `cm_View` — просмотр | Main |
| `F4` | `cm_Edit` — редактирование | Main |
| `Shift+F4` | `cm_EditNew` — новый файл в редакторе | Main |
| `F5` | `cm_Copy` — копировать | Main |
| `Shift+F5` | `cm_CopySamePanel` — копировать в ту же панель | Main |
| `F6` | `cm_Rename` — переместить/переименовать с диалогом | Main |
| `F7` | `cm_MakeDir` — создать каталог | Main |
| `F8`, `Shift+F8` | `cm_Delete` — удалить (Shift — обращённая корзина) | Main |
| `F9` | `cm_RunTerm` — терминал | Main |
| `Shift+F2` | `cm_FocusCmdLine` — фокус в командную строку | Main |
| `Shift+F10` | `cm_ContextMenu` — контекстное меню | Main |
| `Shift+F12` | `cm_DoAnyCmCommand` — селектор внутренних команд | Main |
| `Shift+Tab` | `cm_FocusTreeView` — фокус в дерево каталогов | Main |
| `Alt+F1`, `Alt+F2` | `cm_LeftOpenDrives`, `cm_RightOpenDrives` — диски левой/правой панели | Main |
| `Alt+F5`, `Alt+F9`, `Alt+Shift+F9` | `cm_PackFiles`, `cm_ExtractFiles`, `cm_TestArchive` | Main |
| `Alt+F7` | `cm_Search` — поиск | Main |
| `Alt+F8` | `cm_ShowCmdLineHistory` — история командной строки | Main |
| `Alt+V`, `Alt+X`, `Alt+Z` | `cm_OperationsViewer`, `cm_Exit`, `cm_TargetEqualSource` | Main |
| `Alt+Del` | `cm_Wipe` — стереть | Main |
| `Alt+Enter` | `cm_FileProperties` — свойства | Main |
| `Alt+Left`, `Alt+Right`, `Alt+Down` | история каталогов (назад/вперёд/список) | Main |
| `Alt+Shift+Enter` | `cm_CountDirContent` — размеры всех папок | Main |
| `Alt+1` … `Alt+9`, `Alt+0` | `cm_ActivateTabByIndex` — вкладки 1–9 и 10-я | Main |
| `Ctrl+Tab`, `Ctrl+Shift+Tab` | `cm_NextTab`, `cm_PrevTab` | Main |
| `Ctrl+T`, `Ctrl+W` | `cm_NewTab`, `cm_CloseTab` | Main |
| `Ctrl+Shift+A` | `cm_ShowTabsList` — список вкладок | Main |
| `Ctrl+1` … `Ctrl+9` | `cm_OpenDriveByIndex` — диски по индексу | Main |
| `Ctrl+B` | `cm_FlatView` | Main |
| `Ctrl+D`, `Ctrl+Shift+D` | избранные каталоги и их настройка | Main |
| `Ctrl+F` | `cm_QuickFilter` — быстрый фильтр | Main |
| `Ctrl+H` | `cm_DirHistory` — история каталогов | Main |
| `Ctrl+L` | `cm_CalculateSpace` — подсчитать место | Main |
| `Ctrl+M` | `cm_MultiRename` — групповое переименование | Main |
| `Ctrl+O` | `cm_ToggleFullscreenConsole` — полный экран консоли | Main |
| `Ctrl+P` | `cm_AddPathToCmdLine` — путь в командную строку | Main |
| `Ctrl+Q` | `cm_QuickView` — быстрый просмотр | Main |
| `Ctrl+S` | `cm_QuickSearch` — быстрый поиск по имени | Main |
| `Ctrl+R` | `cm_Refresh` — обновить | Main |
| `Ctrl+U` | `cm_Exchange` — поменять панели | Main |
| `Ctrl+F1` … `Ctrl+F6` | вид Brief/Columns и сортировка по имени/расширению/дате/размеру | Main |
| `Ctrl+Shift+F1`, `Ctrl+Shift+F8` | эскизы, дерево каталогов | Main |
| `Ctrl+Shift+F7` | `cm_AddNewSearch` — новый поиск | Main |
| `Ctrl+Shift+B`, `Ctrl+Shift+H`, `Ctrl+Shift+D` | Flat по выделенному, горизонтальные панели, настройка hotlist | Main |
| `Ctrl+Shift+X` | `cm_CopyNamesToClip` — имена файлов в буфер текстом | Main |
| `Ctrl+Enter`, `Ctrl+Shift+Enter` | имя файла (с путём) в командную строку | Main |
| `Ctrl+PgUp`, `Ctrl+PgDn` | родительский каталог; открыть архив | Main |
| `Ctrl+Up` | `cm_OpenDirInNewTab` — каталог в новой вкладке | Main |
| `Ctrl+Down` | `cm_ShowCmdLineHistory` — история командной строки | Main |
| `Ctrl+Left`, `Ctrl+Right` | `cm_TransferLeft/Right` — каталог под курсором в левую/правую панель | Main / Files Panel |
| `Ctrl+\` | `cm_ChangeDirToRoot` — корень диска | Main |
| `Ctrl+.` | `cm_ShowSysFiles` — скрытые/системные файлы | Main |
| `Ctrl+A`, `Ctrl+Num+` | `cm_MarkMarkAll` — выделить всё | Main / Files Panel |
| `Ctrl+Num-` | `cm_MarkUnmarkAll` — снять всё выделение | Main / Files Panel |
| `Ctrl+Shift+Home` | `cm_ChangeDirToHome` — домашний каталог | Main / Files Panel |
| `Ctrl+Shift+C` | `cm_CopyFullNamesToClip` — полные имена с путями в буфер | Main / Files Panel |
| `Ctrl+C`, `Ctrl+X`, `Ctrl+V` | файлы в/из буфера обмена как файлы | Main / Files Panel |
| `Ctrl+Z` | `cm_EditComment` — комментарий к файлу (НЕ Undo на панели!) | Main / Files Panel |
| `Ctrl+K` | `cm_MapNetworkDrive` — подключить сетевой диск | Main |
| `Ctrl+Alt+Enter` | `cm_ShellExecute` — открыть через ShellExecute | Main |
| `Num+`, `Shift+Num+`, `Num-`, `Shift+Num-`, `Num*` | выделение группы / по расширению / инверсия | Main / Files Panel |
| `Del`, `Shift+Del` | `cm_Delete` (Shift — обращённая корзина) | Main / Files Panel |
| `Tab` | переключить панель (захардкожено, §1.4) | Панель |
| `Enter` / `Shift+Enter` | открыть / выполнить в терминале (захардкожено, §1.4) | Панель |
| `Backspace` | родительский каталог (захардкожено, §1.4) | Панель |
| `Space` | инвертировать выделение под курсором (захардкожено, §1.4) | Панель |

Диалоговые контексты заняты так (кратко, полностью — в §3.2, §5, §8.2–8.4):
Viewer: `F1/F2/F3/F6/F7`, `1`–`9`, буквы `A/C/F/L/N/P/Q/S/W/X/Z`, `` ` ``, `Num+/-`, `Ctrl+A/C/F/G/P/Z`, `Alt+Enter`, `Alt+Left/Right`, `Esc`.
Editor: `F2/F3/F7`, `Alt+X`, `Esc`, `Ctrl+A/C/G/N/O/R/S/V/X/Z`, `Ctrl+Shift+Z`.
Differ: `F3/F7`, `Alt+Down/Up/Home/End/Left/Right/X`, `Ctrl+A/C/F/L/R/V/X/Z`, `Ctrl+Shift+Z`.
Find Files: `F3/F4/F7/F9`, `Esc`, `Alt+1…5`, `Alt+F4`, `Alt+F7`, `Ctrl+N/L/Tab`, `Ctrl+Shift+N/Tab`.
MultiRename: `F2/F3/F4/F9/F10/F12`, `Shift+F2/F4/F6`, `Esc`, `Alt+0…9`, `Ctrl+D/I/R/S`, `Ctrl+Shift+S`, `Ctrl+F1…F7`, `Ctrl+Shift+F1…F7`.
SyncDirs: `Ctrl+D/L/M/R/W`. Copy/Move и Confirmation: `F2` (очередь), Copy/Move ещё `F5/F6`.
Edit Comment: `F2` (сохранить).

---

## 11. Рекомендации для FileCommander

### 11.1. Брать как есть (TC-стиль и общепринятые соглашения совпадают с DC)

| Сочетание в DC | Почему брать |
|---|---|
| `F1` справка, `F2` переименовать на месте (`Shift+F6` — вторая), `F3` просмотр (`Shift+F3` — курсорный), `F4` правка, `Shift+F4` новый файл, `F5` копировать, `Shift+F5` копировать в ту же панель, `F6` переместить с диалогом, `F7` новый каталог, `F8` удалить, `Shift+F8`/`Shift+Del` удалить с обращённой корзиной, `F9` терминал | Классика Norton/TC; пользователи двухпанельников ждут именно это поведение, включая различие `F2` (inline) и `F6` (Move-диалог в другую панель) |
| `Alt+F5` упаковать, `Alt+F9` распаковать, `Alt+Shift+F9` тест архива, `Ctrl+PgDn` открыть архив как каталог | TC-семейство `Alt+F*` у архивов; `Ctrl+PgDn` — TC-способ «войти в архив» |
| `Alt+F1`/`Alt+F2` диски левой/правой панели, `Ctrl+1…9` диски по индексу | TC-привычка; но см. оговорку про `Ctrl+цифры` в §11.3 |
| `Ctrl+Q` Quick View, `Ctrl+U` поменять панели, `Ctrl+M` MultiRename, `Ctrl+R` обновить, `Ctrl+Enter`/`Ctrl+Shift+Enter` имя в командную строку, `Alt+Enter` свойства, `Alt+Left/Right` история каталогов, `Shift+F10` контекстное меню | TC-стиль DC; `Alt+Enter` и `Shift+F10` совпадают с Windows, `Alt+Left/Right` — с браузерами |
| `Ctrl+T` новая вкладка, `Ctrl+W` закрыть вкладку, `Ctrl+Tab`/`Ctrl+Shift+Tab` соседние вкладки | Совпадают и с TC, и с Qt/браузерами — брать без колебаний (но помнить, что `Ctrl+Tab` в DC ещё и next-page в Find) |
| `Num+`/`Num-`/`Num*`, `Ctrl+Num+`, `Ctrl+Num-`, `Shift+Num±` по расширению | TC/Norton-маркировка; на Windows-Qt ок, но на ноутбуках без numpad недоступно — дублировать кнопками меню |
| `Space` инвертировать выделение, `Backspace` наверх, `Tab` другая панель, `Enter` открыть, `Shift+Enter` выполнить в терминале | Захардкоженное поведение панелей DC (не Hotkey Manager); в двухпанельниках это второй язык — брать целиком |
| Viewer: `1…9` режимы, `F3`/`Shift+F3` далее/назад, `Ctrl+F`/`F7` найти, `F2` перезагрузить, `Q`/`Esc` выход, `Num+/-` масштаб | Согласовано внутри DC и понятно; однобуквенные режимы — только при фокусе на вьювере |
| Editor/Differ: `Ctrl+S` сохранить (`F2` вторая), `Ctrl+O/N/X/C/V`, `Ctrl+Z`/`Ctrl+Shift+Z`, `Ctrl+A`, `Ctrl+F`/`F7`, `F3`/`Shift+F3`, `Alt+X`/`Esc` выход, Differ `Alt+Down/Up/Home/End` по отличиям | Стандартные Qt/Windows текстовые соглашения + TC-`F2`/`F7` внутри редактора; конфликта нет, если редактор — отдельное окно/контекст |

### 11.2. Брать с оговоркой или не брать (конфликты с Windows / Qt / ожиданиями пользователя)

| Сочетание в DC | Конфликт / риск | Рекомендация |
|---|---|---|
| `Ctrl+Q` = Quick View | В Qt/Windows `Ctrl+Q` — выход из приложения (Qt standard). DC-исторический TC-смысл сильнее для файл-менеджера, но для Qt-пользователя это сюрприз | Если целевая аудитория — TC-пользователи, брать `Ctrl+Q` = Quick View и **не** вешать на него Quit. Если нужен нативный Qt-UX, Quick View переназначить (напр. на кнопку/пресет вида) |
| `Ctrl+Z` на панели = комментарий к файлу | Универсальное Undo во всех Qt-приложениях; DC сознательно (миграция в коде специально снимала старую привязку) отдаёт его под `descript.ion` | В FileCommander `Ctrl+Z` на панели отдавать под Undo/«отменить последнюю файловую операцию», а комментарий — под отдельную переназначаемую команду без дефолта либо контекстно только для файлов с комментариями |
| `Ctrl+H` = история каталогов | В TC и многих менеджерах `Ctrl+H` — показать скрытые файлы; в DC скрытые — `Ctrl+.` | Не копировать вслепую: либо TC-семейно `Ctrl+H` = скрытые файлы, либо DC-семейно история. Не делать оба на одной клавише. В §9 `cm_ViewHistory` (список) — кандидат на `Ctrl+H`, если скрытые увести на `Ctrl+.` |
| `Ctrl+F` = Quick Filter (Main), но = Find (Viewer/Editor/Differ) | Одно сочетание — разный смысл по контексту; Qt-пользователь ждёт «найти» | Допустимо при жёстком разделении контекстов (панель vs текст), но в подсказках показывать именно фильтр/слово. Альтернатива — в Main `Ctrl+F` тоже поиск с переходом к результатам |
| `Ctrl+S` = Quick Search (Main), но = Save (Editor) | Qt save-ожидание; в главном окне DC сохранять нечего | В Main `Ctrl+S` свободна под Quick Search только пока там нет «сохранить сессию/вкладки». Если появится Save Tabs — будет конфликт, см. §9 `cm_SaveTabs` без клавиши |
| `Ctrl+O` = полноэкранная консоль, `Ctrl+P` = путь в командную строку, `Ctrl+D` = избранные каталоги, `Ctrl+B` = Flat view, `Ctrl+U` = поменять панели | В Qt/тексте: Open, Print, Duplicate/Bookmarks, Bold, Underline/«взять в работу». Работают только потому, что в Main нет документа | Брать только с контекстом `Main/панель` и не пробрасывать в текстовые поля/диалоги. В диалогах значение клавиш должно быть Qt-стандартным |
| `Shift+Tab` = фокус в дерево каталогов | В Windows/Qt `Shift+Tab` — предыдущий контрол в цепочке фокуса; DC ломает навигацию с клавиатуры | **Не брать**. Дерево открывать `Ctrl+Shift+F8` (у DC оно и есть) и/или кнопкой |
| `Alt+X` = выход | Windows-закрытие — `Alt+F4`; `Alt+X` — legacy Norton/TC | Оставить как вторую клавишу выхода, но не единственную; `Alt+F4` не перехватывать в главном окне. В Find DC перехватывает `Alt+F4` под освобождение памяти — так не делать по умолчанию |
| `Alt+V`, `Alt+Z` | Мнемоники операций (Viewer/Target=Source) ничего не подсказывают пользователю Qt | Брать можно, но не рассчитывать на обнаруживаемость; дублировать пунктами меню/тулбара |
| `Ctrl+Alt+Enter` = ShellExecute | `Ctrl+Alt` = AltGr на международных раскладках; сам DC в комментарии (строки 1160–1161) запрещает `Ctrl+Alt+<буква>` именно поэтому. С `Enter` символов нет, но на части раскладок это всё равно AltGr-комбинация | Если брать — только с `Enter`; буквенных `Ctrl+Alt+…` не вводить. Альтернатива ShellExecute — `Ctrl+Shift+Enter` занят в DC под путь+имя, так что не вариант без переопределения |
| `Ctrl+Down` = история командной строки, `Ctrl+Up` = каталог в новой вкладке, `Alt+Down` = история каталогов | `Ctrl+стрелки` в Qt-списках/тексте — перемещение по словам/краям; `Alt+Down` в Windows — выпадающий список адресной строки | Брать только в контексте панели/командной строки и документировать; в списках и полях ввода эти сочетания не перехватывать |
| `Alt+1…0` = вкладки, `Ctrl+1…9` = диски | В браузерах/Qt `Ctrl+1…9` — сами вкладки, а `Alt+цифры` — мнемоники меню/диалогов | Для Qt FileCommander честнее `Ctrl+1…9` = вкладки, а диски оставить на `Alt+F1/F2` и меню. Если сохранять DC-совместимость 1-в-1 — зафиксировать обмен как осознанное TC-наследие в настройках |
| `F2` в диалогах = очередь/сохранить/перезагрузить/список пресетов; `F5/F6` в Copy/Move = выделение имени | `F2` в Windows Explorer/Qt — rename; внутри модальных диалогов DC перегружает клавишу | Внутри модалок допустимо, но в главном окне `F2` строго RenameOnly. `F5/F6` в Copy/Move не переносить в главное окно (там `F5` Copy, `F6` Rename) |
| `Ctrl+L`: Main — размер, Find — прошлый поиск, Differ — к строке; `Ctrl+G`: Viewer/Editor — к строке | Внутри самого DC одна клавиша имеет три разных смысла по формам | В FileCommander унифицировать: `Ctrl+G` = «перейти к строке» везде в тексте, `Ctrl+L` в Main оставить под размер каталога только если нет адресной строки в стиле Explorer (`Ctrl+L` = фокус в адрес) |
| Однобуквенные `A/S/Z/X/C/F/L/W/N/P/Q` и `1…9` в Viewer | Перехватывают обычные буквы; конфликт с поиском по вьюверу и быстрым вводом | Только при фокусе на полотне вьювера; при фокусе в поиске/поле ввода — отпускать в контроль. Кодировки `A/S/Z/X` не выводить в главное окно |
| `Ctrl+\`, `Ctrl+.`, `Ctrl+[`/`]` (macOS) | Пунктуация зависит от физической раскладки; в Qt `QKeySequence` на русской раскладке это другие легенды клавиш | В FileCommander биндить по виртуальному коду/скан-коду с покажем именно физической клавиши; для скрытых файлов проверить легенду на RU-раскладке |
| `Del`/`Shift+Del` с параметром `trashcan=reversesetting` | Пользователь может не понять, что `Shift+Del` на этот раз значит обратное обычному | В UI писать прямо: «Удалить мимо корзины» / «Удалить в корзину» в зависимости от текущей настройки, а не просто «Удалить» |
| Нет клавиш на `cm_SyncDirs`, `cm_CompareContents`, `cm_CheckSumCalc/Verify`, `cm_SetFileProperties`, `cm_HardLink/SymLink`, `cm_RenameTab`, `cm_SaveTabs/LoadTabs`, сетевые и VFS-команды | DC их специально не занимает (философия «не злоупотреблять шорткатами» — `umaincommands.pas`, пункт 22 рецепта) | Это и есть главный пул кандидатов §9: при назначении в FileCommander сначала брать отсюда, а не отнимать `F`-клавиши или `Ctrl+Z`/`Ctrl+Q` |

### 11.3. Короткий вывод

- Ядро (`F1–F9` с `Shift+F*`, `Alt+F5/F7/F9`, `Ctrl+PgDn/PgUp`, диски `Alt+F1/F2`,
  `Ctrl+Q/U/M/R`, `Alt+Enter`, `Num±*`, `Space/Tab/Enter/Backspace`) — переносить как есть:
  это TC-контракт, на который DC смотрит даже в комментариях кода.
- Вкладки `Ctrl+T/W/Tab` и текстовые `Ctrl+S/O/N/C/X/V/Z/A/F` внутри редактора —
  переносить как есть: совпадают с Qt.
- Сознательно **не** копировать три DC-исключения, ломающих Qt/Windows-ожидания:
  `Ctrl+Z` = комментарий на панели, `Shift+Tab` = дерево каталогов,
  `Ctrl+H` = история (если скрытые файлы остаются на `Ctrl+.`, нужна явная фиксация выбора).
- Всё остальное спорное (Quick Filter vs Find на `Ctrl+F`, диски на `Ctrl+цифры` против
  вкладок на `Ctrl+цифры` в Qt, `Ctrl+L` в трёх смыслах) — решать пресетами
  «TC-совместимость» / «Qt-нативные», а не молча одним дефолтом.

---

## Приложение. Сводка по контекстам Hotkey Manager

| Контекст | Вызовов `AddIfNotExists` (всего) | из них Win/Linux | Привязок Win/Linux | Раздел выше |
|---|---|---|---|---|
| Main | 79 | 72 | 93 | §1–§4, §6–§8.1 |
| Main / Files Panel | 18 | 16 | 18 | §1, §2 |
| Viewer | 36 | 32 | 39 | §5.1 |
| Differ | 19 | 18 | 19 | §5.3 |
| Editor | 19 | 15 | 18 | §5.2 |
| Confirmation | 1 | 1 | 1 | §8.4 |
| Copy/Move Dialog | 2 | 2 | 3 | §8.4 |
| Edit Comment Dialog | 1 | 1 | 1 | §5.4 |
| Synchronize Directories | 5 | 5 | 5 | §8.3 |
| Find Files | 16 | 16 | 17 | §3.2 |
| MultiRename | 39 | 39 | 39 | §8.2 |
| **Итого** | **235** | **217** | **253** | |

macOS: итого `235 вызовов / 271 привязка` (217+18 Darwin-вызовов, 253+18 привязок);
уникальных `cm_*` с клавишами — 202 против 198 на Windows/Linux.
Миграционный вызов на строке 1210 (`Alt+F8` внутри `HotMan.Version < 44`) в итог не включён.
