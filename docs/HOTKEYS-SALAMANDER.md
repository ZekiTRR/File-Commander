# Горячие клавиши Open Salamander (Open Samandarin) — полный справочник

> Документ создан только на основе анализа исходников эталона в
> `salamander/` и справочной документации. Код FileCommander не менялся.
>
> **Источники** (приоритет при расхождениях — исходники):
>
> | Источник | Что использовано |
> |---|---|
> | `salamander/help/src/hh/salamand/shortcuts_keyboard.htm` | основная таблица: панели, командная строка, внутренний просмотрщик |
> | `salamander/help/src/hh/salamand/shortcuts_mouse.htm` | сочетания с колесом мыши |
> | `salamander/help/src/hh/salamand/finddlg_main.htm` | окно Find (Find Files) |
> | `salamander/src/salamand.rc` (`IDA_MAINACCELS1/2`, `IDA_FINDDIALOGACCELS`, `IDA_VIEWERACCELS`) | фактические акселераторы `CM_*` |
> | `salamander/src/keyboard.cpp` (`IsSalHotKey`) | зарезервированные сочетания, блокирующие назначение плагинам |
> | `salamander/src/resource.rh2` | таблица идентификаторов `CM_*` |
> | `salamander/src/menu4.cpp` + `src/lang/texts.rc2` | состав меню, подписи с `\t<клавиша>`, команды без клавиш |
> | `salamander/src/finddlg1.cpp` (обработчик `LVN_KEYDOWN`) | клавиши окна Find, отсутствующие в help |
> | `salamander/doc/keyboard-shortcuts.md` | сводка по плагинам (см. примечание в §9) |
>
> Обозначения контекстов: **Панель** — фокус на активной панели;
> **Архив** — панель внутри архива (плагин ФС); **CMD** — командная
> строка под панелями; **Viewer** — внутренний просмотрщик; **Find** —
> окно поиска файлов; **Глав. окно** — главное окно в целом.
> `Num +` и т.п. — клавиши дополнительной цифровой клавиатуры
> (`VK_ADD`/`VK_SUBTRACT`/`VK_MULTIPLY`/`VK_DIVIDE`).
> В колонке «Команда» указан `CM_*`, где он известен из `salamand.rc`
> / `resource.rh2`; прочерк — клавиша обрабатывается напрямую в коде
> панели/просмотрщика без акселератора.

---

## 1. Панели и навигация

### 1.1. Диски, каталоги, история, переключение

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Esc` (в диалоге) / `F1` | `CM_HELP_CONTENTS` | Справка: содержание; в Branch View — тема Branch View для сфокусированной панели | Панель |
| `Shift+F1` | `CM_HELP_CONTEXT` | Режим «What Is This?» (контекстная подсказка по элементу) | Панель, глав. окно |
| `Ctrl+B` | `CM_BRANCHVIEW` | Включить/выключить **Branch View** в активной дисковой панели | Панель |
| `Alt+F1` | `CM_LCHANGEDRIVE` | Сменить диск в **левой** панели | Панель |
| `Alt+F2` | `CM_RCHANGEDRIVE` | Сменить диск в **правой** панели | Панель |
| `Shift+A`…`Shift+Z` | — | Сменить диск в активной панели на `A:`…`Z:` | Панель |
| `A…Z`, `0…9` (без модификаторов) | — | **Quick Search**: быстрый поиск по имени с клавиатуры | Панель |
| `Backspace` | `CM_ACTIVEPARENTDIR` | В родительский каталог | Панель |
| `Ctrl+Backspace`, `Shift+Backspace`, `Ctrl+\` | `CM_ACTIVEROOTDIR` | В корневой каталог (три взаимозаменяемых способа) | Панель |
| `Ctrl+Page Up` | `CM_ACTIVEPARENTDIR` | В родительский каталог | Панель |
| `Ctrl+Page Down` | — | Войти в сфокусированный каталог или файл как в архив (по содержимому, независимо от расширения) | Панель |
| `Enter` | `CM_OPEN` | Выполнить файл / войти в каталог или архив | Панель, Архив |
| `Alt+Left` | `CM_ACTIVEBACK` | Назад по истории каталогов | Панель |
| `Alt+Right` | `CM_ACTIVEFORWARD` | Вперёд по истории каталогов | Панель |
| `Alt+F12` | `CM_DIRHISTORY` | Список рабочих каталогов (Working Directories) | Панель |
| `Tab` | — | Переключиться на вторую панель | Панель |
| `Ctrl+Tab` | `CM_EDITLINE` | Переключиться на командную строку / обратно (см. §10) | Панель, CMD |
| `Ctrl+U` | `CM_SWAPPANELS` | Поменять панели местами (Swap Panels) | Панель |
| `Ctrl+G`, `Shift+F7` | `CM_ACTIVE_CHANGEDIR` | Диалог «Change Directory» для активной панели | Панель |
| `Ctrl+;` | — | Перейти в папку «Документы» (Documents) в активной панели | Панель |
| `Ctrl+.`, `Ctrl+Shift+\`` | `CM_ACTIVE_AS_OTHER` | Каталог активной панели := каталог другой панели | Панель |
| `Ctrl+F9`, `Ctrl+R` | `CM_ACTIVEREFRESH` | Обновить листинг активной панели | Панель |

### 1.2. Перемещение курсора и прокрутка

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Up` / `Down` | — | К предыдущему / следующему элементу | Панель |
| `Left` / `Right` | — | К элементу слева/справа или прокрутка панели влево/вправо | Панель |
| `Home` / `End` | — | К первому / последнему элементу | Панель |
| `Ctrl+Home` | — | К первому **файлу** (каталоги пропускаются) | Панель |
| `Page Up` / `Page Down` | — | На страницу вверх/вниз | Панель |
| `Ctrl+Up` / `Ctrl+Down` | — | Прокрутить панель на один элемент, не двигая фокус | Панель |
| `Ctrl+Left` / `Ctrl+Right` | — | Прокрутить панель влево/вправо, не двигая фокус | Панель |
| `Ctrl+Shift+Left/Right` | `CM_OPEN_IN_OTHER_PANEL[_ACT]` | Открыть сфокусированный каталог/архив в другой панели или показать сфокусированный файл в другой панели; стрелка в сторону другой панели дополнительно активирует её | Панель |

### 1.3. Отображение панели

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Alt+0`…`Alt+9` | `CM_ACTIVEVIEWMODE` | Сменить режим вида активной панели (пресеты видов 0–9) | Панель |
| `Ctrl+N` | `CM_TOGGLEELASTICSMART` | «Smart mode» ширины колонки Name (elastic/smart columns) вкл/выкл | Панель |
| `Ctrl+H` | `CM_TOGGLEHIDDENFILES` | Показать/скрыть скрытые и системные файлы и каталоги | Панель |
| `Ctrl+F12` | `CM_CHANGEFILTER` | Выбрать фильтр активной панели | Панель |
| `Ctrl+F11` | `CM_ACTIVEZOOMPANEL` | Maximise/Restore активной панели (в максимизированной `Tab` переключает максимизированную панель) | Панель |
| `Ctrl+Shift+F11` | `CM_FULLSCREEN` | Maximise/Restore главного окна | Глав. окно |
| `Ctrl+Shift+Y` | `CM_TOGGLETREEVIEW` | Показать/скрыть панель Tree View | Панель |
| `Shift+Escape` | `CM_MINIMIZE` | Свернуть главное окно | Глав. окно |
| `F10` или `Alt` | `CM_MENU` | Войти/выйти из строки меню | Глав. окно |
| `Alt+A`…`Alt+Z` | — | Открыть подменю по подчёркнутой букве в строке меню | Глав. окно |

### 1.4. Сортировка (активная панель)

Повторное нажатие той же клавиши обращает порядок сортировки.

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+F3` | `CM_ACTIVENAME` | Сортировать по имени | Панель |
| `Ctrl+F4` | `CM_ACTIVEEXT` | Сортировать по расширению | Панель |
| `Ctrl+F5` | `CM_ACTIVETIME` | Сортировать по времени | Панель |
| `Ctrl+F6` | `CM_ACTIVESIZE` | Сортировать по размеру | Панель |

### 1.5. Hot Paths (сохранённые пути, 30 слотов)

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Shift+F9` | `CM_OPENHOTPATHS` | Открыть меню Hot Paths | Панель |
| `Ctrl+0`…`Ctrl+9`, `Shift+0`…`Shift+9` | `CM_ACTIVEHOTPATH_0..29` | Перейти в Hot Path № 0–9 в **активной** панели | Панель |
| `Ctrl+Alt+0`…`9`, `Shift+Alt+0`…`9` | `CM_LEFTHOTPATH_*` / `CM_RIGHTHOTPATH_*` | Перейти в Hot Path № 0–9 в **другой** панели | Панель |
| `Ctrl+Shift+0`…`Ctrl+Shift+9` | — | Назначить текущий каталог как Hot Path № 0–9 | Панель |
| `Ctrl+Shift+=` (`+`) | — | Добавить текущий каталог в Hot Paths (работает, только если свободен слот 11–30) | Панель |

> ⚠ `Ctrl+Alt+цифра` на европейских раскладках совпадает с `AltGr+цифра`
> (символы `[ ] { } @ \ |` и т.п.) — сам Salamander специально
> обрабатывает этот случай в редакторе командной строки
> (`editwnd.cpp`). См. рекомендации §15.

---

## 2. Выделение

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Insert` | — | Выделить/снять сфокусированный элемент | Панель |
| `Space` | — | Выделить/снять сфокусированный элемент **и** подсчитать размер каталога | Панель |
| `Shift+Up/Down/Left/Right` | — | Выделить (если элемент был невыделен при нажатии `Shift`) или снять выделение с пройденных элементов, двигая фокус | Панель |
| `Shift+Home` / `Shift+End` | — | Выделить/снять диапазон от фокуса до первого/последнего | Панель |
| `Shift+Page Up/Down` | — | Выделить/снять диапазон на страницу вверх/вниз | Панель |
| `Alt+Up` / `Alt+Down` | `CM_GOTO_PREV_SEL` / `CM_GOTO_NEXT_SEL` (`CM_GOTO_*_SEL`) | К предыдущему / следующему **выделенному** элементу | Панель |
| `Alt+Home` / `Alt+End` | — | К первому / последнему выделенному элементу | Панель |
| `Num +`, `Ctrl+=` | `CM_ACTIVESELECT` | Диалог **Select** (маска): выделить файлы (и опционально каталоги) по маске | Панель |
| `Num -`, `Ctrl+-` | `CM_ACTIVEUNSELECT` | Диалог **Unselect** (маска): снять выделение по маске | Панель |
| `Num *` | `CM_ACTIVEINVERTSEL` | Инвертировать выделение файлов (и опционально каталогов) | Панель |
| `Ctrl+Num +` | `CM_ACTIVESELECTALL` | Выделить **всё** (файлы и каталоги), без диалога | Панель |
| `Ctrl+Num -` | `CM_ACTIVEUNSELECTALL` | Снять выделение со всего | Панель |
| `Ctrl+Num *` | `CM_ACTIVEINVERTSELALL` | Инвертировать выделение всего | Панель |
| `Shift+Num +` | `CM_SELECTBYFOCUSEDEXT` | Выделить файлы с тем же расширением, что у сфокусированного | Панель |
| `Shift+Num -` | `CM_UNSELECTBYFOCUSEDEXT` | Снять выделение с файлов с тем же расширением | Панель |
| `Ctrl+Shift+Num +` | `CM_SELECTBYFOCUSEDNAME` | Выделить файлы с той же начальной частью имени, что у сфокусированного | Панель |
| `Ctrl+Shift+Num -` | `CM_UNSELECTBYFOCUSEDNAME` | Снять выделение с файлов с той же начальной частью имени | Панель |
| `Ctrl+A` | `CM_ACTIVESELECTALL` | Выделить все файлы и каталоги | Панель |
| `Ctrl+D` | `CM_ACTIVEUNSELECTALL` | Снять выделение со всех файлов и каталогов | Панель |
| `Ctrl+W` | `CM_RESELECT` | Восстановить выделение, бывшее перед последней операцией («Restore Selection» в смысле отката выделения) | Панель |
| `Ctrl+Shift+F5` | `CM_STORESEL` | **Сохранить** текущее выделение (Save Selection) | Панель |
| `Ctrl+Shift+F6` | `CM_RESTORESEL` | **Загрузить** ранее сохранённое выделение (Load Selection) | Панель |

Команды выделения только из меню (без клавиш): «Hide Selected Names»,
«Hide Unselected Names», «Show Hidden Names» (`CM_HIDE_SELECTED_NAMES`
и др.) — фильтр листинга по выделению, см. §13.

---

## 3. Файлы и операции

### 3.1. Основные действия с файлами

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `F2` | `CM_RENAMEFILE` | Quick Rename сфокусированного файла/каталога | Панель, Архив |
| `F3` | `CM_VIEW` | Просмотр сфокусированного файла (внутренний просмотрщик) | Панель, Архив, Find |
| `Alt+F3` | `CM_ALTVIEW` | Просмотр в **альтернативном** просмотрщике | Панель, Архив, Find |
| `Ctrl+Shift+F3` | `CM_VIEW_WITH` | Просмотр выбранным просмотрщиком (View With, подменю) | Панель, Архив, Find |
| `F4` | `CM_EDIT` | Редактировать сфокусированный файл | Панель, Архив, Find |
| `Ctrl+Shift+F4` | `CM_EDIT_WITH` | Редактировать выбранным редактором (Edit With) | Панель, Архив, Find |
| `Shift+F4` | `CM_EDITNEW` | Редактировать **новый** файл (имя запрашивается) | Панель |
| `F5` | `CM_COPYFILES` | Копировать выделенное в другую панель | Панель |
| `Shift+F5` | `CM_COPYTOSELECTEDDIRS` | Копировать в **каждую выбранную папку** целевой панели (Copy to Selected Folders). ⚠ В help-таблице `shortcuts_keyboard.htm` отсутствует; есть в `salamand.rc` и тексте меню | Панель |
| `F6` | `CM_MOVEFILES` | Переместить/переименовать выделенное | Панель |
| `F7` | `CM_CREATEDIR` | Создать каталог в активной панели | Панель |
| `F8`, `Delete` | `CM_DELETEFILES` | Удалить выделенное | Панель, Архив, Find |
| `Shift+F8`, `Shift+Delete` | `CM_DELETEFILES` | Удалить, **инвертируя** настройку «в Корзину» для этой операции | Панель |
| `Ctrl+F2` | `CM_CHANGEATTR` | Изменить атрибуты выделенного | Панель |
| `Ctrl+F7` | `CM_CHANGECASE` | Изменить регистр имён выделенного | Панель |
| `Ctrl+K` | `CM_CONVERTFILES` | Конвертировать содержимое текстовых файлов: кодировка и окончания строк | Панель |
| `Alt+Enter` | `CM_PROPERTIES` | Свойства сфокусированного файла/каталога | Панель, Архив, Find |
| `Ctrl+O` | — (Security/Owner) | Безопасность: владелец (Owner) | Панель |
| `Ctrl+P` | `CM_SEC_PERMISSIONS` | Безопасность: разрешения (Permissions) | Панель |
| `Ctrl+E` | `CM_EMAILFILES` | Отправить выделенное вложением письма (MAPI) | Панель |
| `Ctrl+T` | `CM_AFOCUSSHORTCUT` | Перейти к цели сфокусированного ярлыка (`.lnk`) / симлинка | Панель |
| `F9` | `CM_USERMENU` | Открыть пользовательское меню (User Menu) | Панель, Find |
| `Shift+F3` | `CM_OPENACTUALFOLDER` | Открыть текущий каталог в Windows Explorer | Панель |

### 3.2. Буфер обмена (файлы и текст)

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+X` | `CM_CLIPCUT` | Вырезать выделенное в буфер обмена (файлы) | Панель |
| `Ctrl+C`, `Ctrl+Insert` | `CM_CLIPCOPY` | Копировать выделенное в буфер обмена (файлы) | Панель, Viewer |
| `Ctrl+V`, `Shift+Insert` | `CM_CLIPPASTE` | Вставить файлы из буфера в текущий каталог; если в буфере **текст-путь** — перейти в активной панели по этому пути | Панель |
| `Ctrl+S` | `CM_CLIPPASTELINKS` | **Paste Shortcut**: вставить ярлыки по файлам из буфера | Панель |
| `Alt+Insert` | `CM_CLIPCOPYFULLNAME` | В буфер: полный путь + имя сфокусированного как текст | Панель, Find |
| `Alt+Shift+Insert` | `CM_CLIPCOPYNAME` | В буфер: только имя сфокусированного как текст | Панель, Find |
| `Ctrl+Alt+Insert` | `CM_CLIPCOPYFULLPATH` | В буфер: полный путь текущего каталога активной панели как текст | Панель, Find |
| `Ctrl+Shift+Insert` | `CM_CLIPCOPYUNCNAME` | В буфер: UNC-имя сфокусированного как текст | Панель, Find |

---

## 4. Поиск / Find

### 4.1. Из панели

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Alt+F7`, `Ctrl+F` | `CM_FINDFILE` | Открыть диалог поиска файлов и каталогов (Find) | Панель |

### 4.2. В окне Find (результаты: список Found Items)

Источник: `finddlg1.cpp` (`LVN_KEYDOWN`) + `IDA_FINDDIALOGACCELS` в
`salamand.rc` + тексты меню Find в `texts.rc2`. В help отдельной
таблицы клавиш Find нет.

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+F` | `CM_FIND_NOW` | Find Now — начать поиск (повторно — новый проход) | Find |
| `Esc` | `CM_FIND_EXIT` / Stop | Прервать идущий поиск; закрытие диалога — системный `Alt+F4`/`Esc` по кнопке Stop/Close | Find |
| `Enter` | `CM_FIND_OPEN` | Открыть сфокусированное (Shift+Enter — открыть все выделенные) | Find |
| `Shift+Enter` | `CM_FIND_OPENSEL` | Открыть все выделенные результаты | Find |
| `Space` | `CM_FIND_FOCUS` | Focus: показать сфокусированный результат в панели | Find |
| `F3` | `CM_FIND_VIEW` | Просмотр файла | Find |
| `Alt+F3` | `CM_FIND_ALTVIEW` | Альтернативный просмотрщик | Find |
| `Ctrl+Shift+F3` | `CM_FIND_VIEW_WITH` | View With | Find |
| `F4` | `CM_FIND_EDIT` | Редактировать файл | Find |
| `Ctrl+Shift+F4` | `CM_FIND_EDIT_WITH` | Edit With | Find |
| `F9` | `CM_FIND_USERMENU` | User Menu для результата | Find |
| `F8`, `Delete`, `Shift+Delete` | `CM_FIND_DELETE` | Удалить результат(ы) | Find |
| `Alt+Enter` | `CM_FIND_PROPERTIES` | Свойства результата | Find |
| `Ctrl+A` | `CM_FIND_SELECTALL` | Выделить все результаты | Find |
| `Ctrl+C` | `CM_FIND_CLIPCOPY` | Копировать результаты в буфер (файлы) | Find |
| `Ctrl+X` | `CM_FIND_CLIPCUT` | Вырезать результаты в буфер (файлы) | Find |
| `Alt+Insert` / `Alt+Shift+Insert` / `Ctrl+Alt+Insert` / `Ctrl+Shift+Insert` | `CM_FIND_CLIPCOPYFULLNAME` / `…NAME` / `…FULLPATH` / `…UNCNAME` | Те же текстовые копии, что в панели (§3.2) | Find |
| `Ctrl+H` | `CM_FIND_HIDESEL` | Скрыть выделенные результаты из списка | Find |
| `Ctrl+Shift+H` | `CM_FIND_HIDE_DUP` | Скрыть дубликаты имён | Find |
| `Ctrl+L` | `CM_FIND_MESSAGES` | Показать журнал/лог поиска (Find Log) | Find |
| `Ctrl+D` | `CM_FIND_DUPLICATES` | Диалог поиска дубликатов по найденному | Find |
| `Ctrl+I` | `CM_FIND_INTERSECT` | Refine: пересечь текущий запрос с найденным | Find |
| `Ctrl+S` | `CM_FIND_SUBTRACT` | Refine: вычесть найденное из текущего запроса | Find |
| `Ctrl+W` | `CM_FIND_APPEND` | Append: добавить результаты к найденному | Find |
| `Ctrl+G` | `CM_FIND_IGNORE` | Ignore Directory List… (список игнорируемых каталогов) | Find |
| `Ctrl+N` | `CM_FIND_ADD_CURRENT` | Add Current — добавить текущий каталог в «Look in» | Find |
| `Ctrl+M` | `CM_FIND_MANAGE` | Manage… — управление наборами критериев поиска | Find |
| `Ctrl+F3` / `Ctrl+F4` / `Ctrl+F5` / `Ctrl+F6` | `CM_FIND_NAME` / `…_PATH` / `…_TIME` / `…_SIZE` | Сортировка результатов по имени / пути / времени / размеру | Find |

Инвертирование выделения в Find (`CM_FIND_INVERTSEL`) — только из
меню Edit, клавиши нет (§13).

---

## 5. Вкладки панелей

Salamander различает вкладки **левой и правой** панелей отдельными
командами; «активная» панель не является критерием.

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+Shift+T` | `CM_LEFT_NEWTAB` | Новая вкладка в **левой** панели | Панель |
| `Alt+Shift+T` | `CM_RIGHT_NEWTAB` | Новая вкладка в **правой** панели | Панель |
| `Ctrl+Shift+W` | `CM_LEFT_CLOSETAB` | Закрыть текущую вкладку левой панели | Панель |
| `Alt+Shift+W` | `CM_RIGHT_CLOSETAB` | Закрыть текущую вкладку правой панели | Панель |
| `Ctrl+Shift+Page Down` | `CM_LEFT_NEXTTAB` | Следующая вкладка левой панели | Панель |
| `Ctrl+Shift+Page Up` | `CM_LEFT_PREVTAB` | Предыдущая вкладка левой панели | Панель |
| `Alt+Shift+Page Down` | `CM_RIGHT_NEXTTAB` | Следующая вкладка правой панели | Панель |
| `Alt+Shift+Page Up` | `CM_RIGHT_PREVTAB` | Предыдущая вкладка правой панели | Панель |

> ⚠ В Salamander **`Ctrl+Tab` — это командная строка**, а не
> переключение вкладок (см. §10). Остальные операции с вкладками
> (дублировать, переоткрыть закрытую, блокировать, цвет/префикс,
> дублировать/переместить в другую панель, закрыть все и т.п.) —
> только из меню вкладок, §13.

---

## 6. Внутренний просмотрщик (Internal Viewer)

Источник: `shortcuts_keyboard.htm` (раздел Viewer) + `IDA_VIEWERACCELS`.

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `F1` | `CM_VIEWERHLP_INTRO` | Справка просмотрщика | Viewer |
| `F2`, `Ctrl+W` | `CM_WRAPED` | Перенос строк (wrap) в текстовом режиме вкл/выкл | Viewer |
| `F3`, `F6`, `Ctrl+L`, `Ctrl+N` | `CM_FINDNEXT` | Найти следующее вхождение | Viewer |
| `Shift+F3`, `Shift+F6`, `Ctrl+P` | `CM_FINDPREV` | Найти предыдущее вхождение | Viewer |
| `Ctrl+F3`, `F7`, `Ctrl+F` | `CM_FINDSET` | Диалог поиска (Find) | Viewer |
| `F4`, `Ctrl+H` | `CM_TO_HEX` | Шестнадцатиричный режим | Viewer |
| `F5`, `Ctrl+T` | `CM_TO_TEXT` | Текстовый режим | Viewer |
| `F8` / `Shift+F8` | `CM_NEXTCODING` / `CM_PREVCODING` | Следующая / предыдущая кодировка | Viewer |
| `F11` | `CM_VIEW_FULLSCREEN` | Maximise/Restore окна просмотрщика | Viewer |
| `Ctrl+A` | — | Выделить всё | Viewer |
| `Ctrl+C`, `Ctrl+Insert` | `CM_COPYTOCLIP` | Копировать выделение в буфер | Viewer |
| `Ctrl+S` | — | Сохранить выделение (или весь файл, если выделения нет) в файл | Viewer |
| `Ctrl+O` | — | Открыть файл (диалог) | Viewer |
| `Ctrl+G` | — | Перейти к смещению (Go to offset) | Viewer |
| `Ctrl+R` | — | Перечитать файл (Refresh) | Viewer |
| `Esc`, `Alt+F4` | `CM_EXIT` / `SC_CLOSE` | Закрыть просмотрщик | Viewer |
| `Up` / `Down` / `Left` / `Right` | — | Прокрутка на строку/столбец | Viewer |
| `Ctrl+Left` / `Ctrl+Right` | — | Прокрутка влево/вправо на несколько столбцов | Viewer |
| `Home` / `Ctrl+Home` / `Ctrl+Page Up` | — | К началу файла | Viewer |
| `End` / `Ctrl+End` / `Ctrl+Page Down` | — | К концу файла | Viewer |
| `Page Up` / `Page Down` | — | На страницу вверх/вниз | Viewer |
| `Shift+↑↓←→`, `Shift+Home/End` | — | Двигать конец существующего выделения (текстовый режим) | Viewer |
| `Shift+Ctrl+Home` / `Ctrl+End` | — | Конец выделения — к началу/концу файла (текст и hex) | Viewer |
| `Space` | — | Открыть **следующий** файл из панели/Find, откуда открыт просмотрщик | Viewer |
| `Backspace` | — | Открыть **предыдущий** файл | Viewer |
| `Ctrl+Space` | — | Открыть следующий **выделенный** файл | Viewer |
| `Ctrl+Backspace` | — | Открыть предыдущий **выделенный** файл | Viewer |
| `Shift+Space` | — | Открыть **последний** файл | Viewer |
| `Shift+Backspace` | — | Открыть **первый** файл | Viewer |

---

## 7. Архивы

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Alt+F5` | `CM_PACK` | Упаковать выделенное (Pack…) | Панель |
| `Alt+F6` | `CM_UNPACK` | Распаковать выбранный архив (Unpack…) | Панель |
| `Alt+F9` | `CM_UNPACK` | Распаковать выбранный архив (дубль `Alt+F6`, остался для совместимости) | Панель |
| `Ctrl+Page Down`, `Enter` | `CM_OPEN` | Войти в архив (по расширению / по содержимому для `Ctrl+PgDn`) | Панель |
| `F3` / `Alt+F3` / `Ctrl+Shift+F3` | `CM_VIEW` / `CM_ALTVIEW` / `CM_VIEW_WITH` | Просмотр файла внутри архива | Архив |
| `F4` / `Ctrl+Shift+F4` | `CM_EDIT` / `CM_EDIT_WITH` | Редактирование файла внутри архива | Архив |
| `F5`, `F8`, `Ctrl+C` | `CM_COPYFILES`, `CM_DELETEFILES`, `CM_CLIPCOPY` | Извлечь / удалить внутри / копировать в буфер — те же клавиши, что на обычной панели (контекстное меню архива `ArchiveMenuTemplate` в `menu4.cpp`) | Архив |

---

## 8. Сеть и диски

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `F11` | `CM_CONNECTNET` | Подключить сетевой диск (Connect Network Drive) | Панель |
| `F12` | `CM_DISCONNECTNET` | Отключить сетевой диск | Панель |
| `Ctrl+Shift+F9` | `CM_SHARES` | Показать общие каталоги (Shared Directories) | Панель |
| `Ctrl+,`, `Ctrl+\`` | — | Открыть «Сеть» (Network) в активной панели (плагин Network Hood, если установлен) или окно Network для активной панели | Панель |
| `Ctrl+F1`, `Ctrl+L` | `CM_DRIVEINFO` | Информация о диске (Drive Information) — две клавиши на одну команду | Панель |
| `Alt+F1` / `Alt+F2` | `CM_LCHANGEDRIVE` / `CM_RCHANGEDRIVE` | Смена диска левой/правой панели (см. §1.1) | Панель |

---

## 9. Инструменты

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+F10` | `CM_COMPAREDIRS` | Сравнить каталоги активной и неактивной панелей | Панель |
| `Alt+F10`, `Ctrl+Q` | `CM_OCCUPIEDSPACE` | Подсчитать занятое место выделенным | Панель |
| `Ctrl+Shift+F10` | `CM_CALCDIRSIZES` | Подсчитать размеры каталогов в активной панели (показывать в листинге) | Панель |
| `Ctrl+M` | `CM_FILELIST` | Make File List — диалог списка файлов | Панель |
| `Alt+F11` | `CM_FILEHISTORY` | Список открытых файлов (List of Opened Files) | Панель |
| `Alt+F12` | `CM_DIRHISTORY` | Список рабочих каталогов (List of Working Directories) | Панель |
| `Ctrl+I` | `CM_LAST_PLUGIN_CMD` | Повторить последнюю плагинную команду (меню Plugins) | Панель |
| `Num /`, `Ctrl+/` | `CM_DOSSHELL` | Открыть окно командной оболочки (Command Shell) в текущем каталоге | Панель |
| `Shift+Num /` | `CM_DOSSHELLASADMIN` | Командная оболочка от имени администратора | Панель |
| `Shift+F10`, `VK_APPS` (Menu) | `CM_CONTEXTMENU` | Контекстное меню выделенного (или пункта меню Change Drive) | Панель |
| `Alt+Shift+F10` | `CM_DIRMENU` | Контекстное меню **текущего каталога** активной панели | Панель |

**Плагины.** Командам плагинов клавиши назначаются вручную в Plugins
Manager (кнопка Keyboard; валидатор запрещает брать зарезервированные
`IsSalHotKey`). Дефолты поставляемых плагинов (по
`salamander/doc/keyboard-shortcuts.md`) — в основном `Ctrl+Shift+<буква>`:
Automation `Ctrl+Shift+A` (+ `Ctrl+Break` — прервать скрипт), Checksum
`Ctrl+Shift+V`, DiskMap `Ctrl+Shift+D`, FTP `Ctrl+Shift+F`, Renamer
`Ctrl+Shift+R`, Undelete `Ctrl+Shift+U`, File Comparator — свой
набор внутри окна сравнения, PictView — клавиши внутри окна
просмотра картинок. Демо-плагины (`Ctrl+Shift+M/Z/T`) к продукту не
относятся и здесь не нормируются.

---

## 10. Командная строка

### 10.1. Редактирование и выполнение

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Escape` | — | Очистить командную строку и вернуться в панель | CMD |
| `Delete` | — | Удалить выделение или символ **после** курсора | CMD |
| `Shift+Delete` | — | Удалить выделение или символ **перед** курсором | CMD |
| `Backspace` | — | Удалить выделение или символ перед курсором | CMD |
| `Ctrl+Backspace` | — | Удалить слово целиком влево | CMD |
| `Ctrl+Left` / `Ctrl+Right` | — | Курсор на слово назад/вперёд | CMD |
| `Ctrl+Up` / `Ctrl+Down` | — | Листать историю команд вверх/вниз | CMD |
| `Alt+Down` | — | Выпадающий список истории команд | CMD |
| `Home` / `End` | — | В начало/конец строки | CMD |
| `Enter` | — | Выполнить команду | CMD |
| `Alt+Enter` | — | Выполнить, **инвертировав** настройку «Close shell window after command execution» | CMD |
| `Shift+Enter` | — | То же, что `Enter` в панели (нет фокуса CMD) | CMD |
| `Space`, `Num +`, `Num -`, `Num *`, `Num /` | — | Ввести символ пробела / `+` / `-` / `*` / `/` | CMD |
| `A…Z`, `Shift+A…Z`, `0…9` | — | Ввести символы как текст | CMD |
| `Ctrl+Tab` | `CM_EDITLINE` | Переключиться панель ↔ командная строка | Панель, CMD |
| прочие клавиши | — | Действуют как в панелях | CMD |

### 10.2. Вставка имён в командную строку (из панели)

| Клавиша | Команда | Что делает | Контекст |
|---|---|---|---|
| `Ctrl+Enter` | — | Имя сфокусированного файла/каталога в CMD | Панель |
| `Ctrl+Shift+Enter` | — | DOS-имя (8.3) сфокусированного в CMD | Панель |
| `Ctrl+Space` | — | Полное имя текущего каталога активной панели в CMD | Панель |
| `Ctrl+Shift+Space` | — | DOS-имя текущего каталога активной панели в CMD | Панель |
| `Ctrl+[` | — | Полное имя каталога **левой** панели в CMD | Панель |
| `Ctrl+Shift+[` | — | DOS-имя каталога левой панели в CMD | Панель |
| `Ctrl+]` | — | Полное имя каталога **правой** панели в CMD | Панель |
| `Ctrl+Shift+]` | — | DOS-имя каталога правой панели в CMD | Панель |

---

## 11. Мышь

Источник: `shortcuts_mouse.htm`.

| Действие | Что делает | Контекст |
|---|---|---|
| Вращение колеса | Прокрутить панель по вертикали (или по горизонтали, если видна только горизонтальная полоса) | Панель |
| Наклон колеса (tilt) | Прокрутить панель по горизонтали | Панель |
| `Ctrl` + вращение колеса | Размер миниатюры в режиме Thumbnails | Панель |
| `Shift` + вращение колеса | Прокрутить панель по горизонтали | Панель |
| `Alt` + вращение колеса | Выбрать текущий вид (view) панели | Панель |
| Правая кнопка (удерживать) + вращение колеса | Переключение между вкладками активной панели | Панель |
| Вращение колеса | Прокрутить окно по вертикали | Viewer |
| Наклон колеса | Прокрутить окно по горизонтали | Viewer |
| `Shift` + вращение колеса | Прокрутить окно по горизонтали | Viewer |

Наклон колеса поддерживается начиная с Windows Vista и требует
соответствующей мыши.

---

## 12. Сочетания, специфичные именно для Salamander

| Приём | Клавиши | В чём особенность |
|---|---|---|
| Диалоговая селекция с NumPad | `Num +` / `Num -` / `Num *` (+ алиасы `Ctrl+=` / `Ctrl+-`), `Ctrl+Num +` / `-` / `*` — всё | `+`/`-` открывают диалоги Select/Unselect по маске, `Ctrl+Num +` — «выделить всё» без диалога; каталоги включаются опционально |
| Селекция «по сфокусированному» | `Shift+Num +`/`-` (по расширению), `Ctrl+Shift+Num +`/`-` (по префиксу имени) | Аналогов в TC/DC нет |
| Сохранённое выделение | `Ctrl+Shift+F5` / `Ctrl+Shift+F6` (Save/Load), `Ctrl+W` (откат к выделению перед последней операцией) | Трёхэтажная модель выделения |
| Сортировка `Ctrl+F3..F6` | имя / расширение / время / размер, повтор — реверс | В Find те же клавиши сортируют результаты (имя/путь/время/размер) |
| Hot Paths 0–9 | `Ctrl+0..9` или `Shift+0..9` — активная панель; `Ctrl+Alt+0..9` / `Shift+Alt+0..9` — другая панель; `Ctrl+Shift+0..9` — назначить; `Ctrl+Shift+=` — добавить в слот 11–30 | Полная матрица «куда × какая панель»; `Shift+цифра` занята под Hot Paths, а не под символы |
| Виды панели | `Alt+0..9` | Пресеты видов одной клавишей |
| Смена диска буквой | `Shift+A..Z` | Буквы без модификаторов — Quick Search, с `Shift` — диски |
| Пунктуационная навигация | `Ctrl+\` корень, `Ctrl+;` Документы, `Ctrl+.` каталог другой панели, `Ctrl+,`/`Ctrl+\`` Сеть, `Ctrl+/` Shell, `Ctrl+[`/`]` каталоги панелей в CMD | Вся пунктуация US-раскладки занята навигацией |
| Корень тремя способами | `Ctrl+Backspace` = `Shift+Backspace` = `Ctrl+\` | Исторические дубли |
| `Space` = выделение + размер | `Space` в панели; в Viewer — следующий файл, `Ctrl+Space` — следующий выделенный, `Shift+Space` — последний | Одна клавиша — три роли по контексту |
| Прыжки между выделенными | `Alt+Up/Down`, `Alt+Home/End` | Навигация только по выделенному подмножеству |
| Открытие в другую панель стрелкой | `Ctrl+Shift+Left/Right` | Стрелка «в сторону» другой панели заодно её активирует |
| Вкладки по сторонам | `Ctrl+Shift+…` — левая, `Alt+Shift+…` — правая (`T/W/PgUp/PgDn`) | Сторона зашита в модификатор, а не в «активную панель» |
| Find-операции над найденным | `Ctrl+I` пересечение, `Ctrl+S` вычитание, `Ctrl+W` добавление, `Ctrl+D` дубликаты | Рефайнмент выборки поверх результатов |
| `F9`/`Shift+F9` | User Menu / Hot Paths | Пара «главных меню» на одной клавише |
| `Alt+F9` = `Alt+F6` | обе — Unpack | Дубль-совместимость со старыми версиями |
| Зарезервированный диапазон для плагинов | весь `Ctrl+A..Z`, `Shift+A..Z`, `Alt+A..Z`, `Ctrl+0..9`… (`keyboard.cpp`) | Плагин **не может** получить эти сочетания — валидатор Plugins Manager их отклоняет; поэтому плагины используют `Ctrl+Shift+*<буква>` |
| Branch View | `Ctrl+B`, из Branch View `F1` открывает тему справки вместо Contents | Единственная клавиша, меняющая смысл `F1` |

---

## 13. Команды без дефолтных клавиш

Доступны из меню (Left/Right, Files, Edit, Commands, Plugins,
Options, Help), тулбаров или контекстных меню. Составлено по
`menu4.cpp`/`texts.rc2`: пункты без суффикса `\t<клавиша>` и без
записи в `salamand.rc`.

| Группа | Команды (CM_*) | Доступ |
|---|---|---|
| Левая/правая панель: виды и сортировка по сторонам | Customize View (колонки), Sort Options, все пункты Sort By для конкретной стороны, пресеты видов для конкретной стороны | Меню Left/Right |
| Панель: видимость элементов | Directory/Header/Information Line по сторонам, Show-тумблеры панелей | Меню Left/Right → Show |
| Панель: калькуляция | Zoom для конкретной стороны (есть только `Ctrl+F11` для активной), Detach Panels (`CM_DETACHPANELS`) | Меню |
| Вкладки (обе стороны) | Duplicate Tab, Reopen Closed Tab, Lock/Unlock Tab, Set/Clear Tab Color, Set/Clear Tab Prefix, Duplicate/Move Tab в другую панель, Close All Except Default / Except This+Default, Tab Groups, Lock Group и др. (`CM_*_DUPLICATETAB`, `CM_*_LOCKTAB`, `CM_TABGROUP_*`…) | Меню вкладок / контекстное меню вкладки |
| Файлы | **Edit Properties** (`CM_EDITPROPERTIES`), NTFS: Compress / Uncompress / Encrypt / Decrypt (`CM_COMPRESS`…), View With / Edit With как пункты меню (клавиши есть — §3), **Paste Links** есть (`Ctrl+S`) | Меню Files |
| Edit / выделение (расширенное) | **Restore Selection** (`CM_RESELECT` — это `Ctrl+W`), Hide Selected/Unselected Names, Show Hidden Names, **Copy to Selected Folders** есть (`Shift+F5`) | Меню Edit → Advanced |
| Commands: служебное | **Reread Associations** (`CM_REFRESHASSOC`), File/Dir History как пункты меню (клавиши-списки есть), **Compare Directories** есть (`Ctrl+F10`) | Меню Commands |
| Commands: папки оболочки | Open Folder: Desktop, Computer, Control Panel, Network, Recycle Bin, Fonts, Printers, Recent, Documents, Templates, SendTo, Desktop Directory, Start Menu, Programs, Startup (`CM_OPEN*`) — кроме Active Folder (`Shift+F3`) | Меню Commands → Open Folder |
| Plugins / Extensions | Plugins Manager (`CM_PLUGINS`), Extensions Manager, Plugin Configuration | Меню Plugins/Extensions/Options |
| Options | Configuration, Skill Level, **Archivers Autoconfiguration** (`CM_AUTOCONFIG`), Save/Export/Import Configuration, Manage Profiles, все Show-тумблеры тулбаров (Top/Plugin/Extension/UserMenu/HotPaths/DriveBar×2/Tabs/Middle/Command Line/Tree/Bottom), Lock Toolbars, Always on Top, все Customize тулбаров, **Remember Directory Sizes** (`Ctrl+Alt+F10` — строка меню есть, но пункт в `menu4.cpp` **закомментирован**: клавиша мертва, см. §14) | Меню Options |
| Help | Help Index, Help Search, Keyboard Shortcuts (как тема), Task List (`CM_TASKLIST`), Forum, Credits, About Plugins, About, Check updates (`CM_HELP_*`) — кроме Contents (`F1`) и Context Help (`Shift+F1`) | Меню Help |
| Find: опции | Show Error Messages, Full Row Select, Sort Files and Directories Together, Invert Selection (`CM_FIND_INVERTSEL`), One Find Window | Меню Find → Options/Edit |

Отдельно: командам плагинов дефолтных клавиш у Salamander нет в
принципе (назначаются пользователем; поставляемые плагины
регистрируют свои `Ctrl+Shift+*`, см. §9).

---

## 14. Расхождения между help и исходниками

| # | Место | Расхождение |
|---|---|---|
| 1 | `Shift+F5` Copy to Selected Folders | Есть в `salamand.rc` и в тексте меню `IDS_MENU_FILES_COPYTOSELECTEDDIRS`, **отсутствует** в таблице `shortcuts_keyboard.htm` |
| 2 | `Alt+F6` и `Alt+F9` | Обе ведут на `CM_UNPACK` (help документирует обе — это легальный дубль) |
| 3 | `Ctrl+Alt+F10` Remember Directory Sizes | Строка меню с этой подсказкой есть в `texts.rc2`, но пункт в `menu4.cpp` закомментирован, акселератора нет — **недействующая** комбинация |
| 4 | Окно Find | В `shortcuts_keyboard.htm` клавиш Find нет; восстановлены по `finddlg1.cpp` + `IDA_FINDDIALOGACCELS` + текстам меню Find (§4.2) |
| 5 | `Alt+Num +` / `Alt+Shift+Num +` | В `keyboard.cpp` помечены как зарезервированные (`restore selection` / `store selection`), но обработчика в панелях не найдено — не считать действующими; действующие Save/Load — `Ctrl+Shift+F5/F6` |
| 6 | `Shift+Space` в панели | В `keyboard.cpp` зарезервирован как Quick Search-триггер; в help не документирован |
| 7 | Продукт переименован | Help и часть исходников — форк **Open Samandarin** (бывш. Open Salamander); сочетания клавиш идентичны upstream |

---

## 15. Рекомендации для FileCommander

База сравнения: дефолты Double Commander из локального эталона
`doublecmd/src/uglobs.pas` и уже принятые в FileCommander сочетания
(`docs/REPORT.md`). FileCommander исторически DC-совместим, поэтому
приоритет — не ломать DC-привычки пользователей.

### 15.1. Взять как есть (совместимо с DC/Windows, частично уже есть в FC)

| Сочетание | Почему можно |
|---|---|
| `F2` rename, `F3` view, `F4` edit, `F5` copy, `F6` move, `F7` mkdir, `F8`/`Delete` delete | Общий минимум TC/DC/Salamander; в FC уже так |
| `Alt+F1` / `Alt+F2` диски левой/правой панели | Совпадает с DC (`cm_LeftOpenDrives`/`cm_RightOpenDrives`) |
| `Ctrl+F3/F4/F5/F6` сортировка имя/расширение/дата/размер | Совпадает с DC (`cm_SortByName` и др. в `uglobs.pas:1243-1246`) |
| `Ctrl+F12` фильтр панели, `Ctrl+F10` сравнить каталоги, `Ctrl+F11` максимизация панели, `Ctrl+Shift+F11` fullscreen окна | В FC уже есть (`REPORT.md`); в DC конфликтов нет |
| `Alt+F5` pack, `Alt+F9` extract, `Alt+F7` поиск | Совпадает с DC (`cm_PackFiles`, `cm_ExtractFiles`, `cm_Search`) |
| `Ctrl+Enter` имя в CMD, `Ctrl+PgUp` родитель, `Ctrl+PgDn` войти в архив, `Ctrl+\` корень, `Alt+Enter` свойства, `Shift+F10`/`Menu` контекстное меню | Совпадает с DC и Windows; в FC уже есть |
| `Alt+Left/Right` история, `Tab` другая панель, `Ctrl+U` обмен, `Ctrl+R`/`Ctrl+F9` refresh, `Ctrl+H` скрытые файлы | Совпадает с DC/FC (в DC история — `Alt+Left/Right`, refresh — `Ctrl+R`) |
| `Ctrl+B` рекурсивный вид | В FC уже `Ctrl+B` = Flat View (`REPORT.md:59,162`); семантику Salamander Branch View (с реальными путями) можно накладывать на тот же режим, а **не** заводить отдельную клавишу |
| NumPad-выделение `Num +`/`-`/`*`, `Ctrl+Num +`/`-`/`*`, `Shift+Num +`/`-` по расширению | В DC есть `Shift+Num+`/`Shift+Num-` (mark extension) и `Ctrl+Num-` — частично совпадает, остальное свободно; `Ctrl+=`/`Ctrl+-` как алиасы без NumPad взять обязательно (ноутбуки!) |
| Вьювер: `F3`/`Shift+F3` следующий/предыдущий, `F4` hex, `F5` текст, `F8` кодировка, `Space`/`Backspace` следующий/предыдущий файл | DC-вьювер использует те же `F3`/`Shift+F3`; навигация по файлам пробелом — удобна и безопасна |
| Find: `Alt+F7` открыть, `F3` view, `F4` edit, `F8`/`Delete` удалить найденное, `Ctrl+F3..F6` сортировки результатов | Полностью совместимо с DC Search |
| Hot Paths: `Ctrl+0..9` переход, `Ctrl+Shift+0..9` назначить | В FC уже есть (`REPORT.md:165`); **только** вариант с `Ctrl` |

### 15.2. Взять, но с заменой клавиши (конфликт с DC/Windows/FC)

| Salamander | Конфликт | Чем заменить в FC |
|---|---|---|
| `Ctrl+F` Find Files | DC/FC: Quick Filter (`cm_QuickFilter`, `uglobs.pas:1228`; FC `REPORT.md:60`) | Оставить `Alt+F7` (= DC Search). Дополнительно: `Ctrl+Alt+F` |
| `Ctrl+S` Paste Shortcut | DC/FC: Quick Search (`cm_QuickSearch`, `uglobs.pas:1236`) | `Ctrl+Shift+V` (в FC уже есть) или только меню |
| `Ctrl+D` снять выделение всё | DC/FC: Directory Hotlist / закладки (`cm_DirHotList`, `uglobs.pas:1227`) | `Ctrl+Num -` уже есть; плюс пункт меню. `Ctrl+D` не отдавать |
| `Ctrl+L` Drive Information | DC: Calculate Space (`uglobs.pas:1231`); FC: адресная строка (`Ctrl+L`/`Alt+D`, `REPORT.md:279`) | Только `Ctrl+F1` (у Salamander это основная клавиша) |
| `Ctrl+M` Make File List | DC: MultiRename (`uglobs.pas:1232`) | Только меню/кнопка `Ctrl+Shift+M` если найдётся свободным при аудите |
| `Ctrl+Q` Occupied Space | DC/FC: QuickView (`cm_QuickView`, `uglobs.pas:1235`) | Только `Alt+F10` (у Salamander основная) |
| `Ctrl+W` Restore Selection | DC/FC/Windows: Close Tab (`cm_CloseTab`, `uglobs.pas:1240`) | Close Tab оставить на `Ctrl+W`; восстановление выделения — `Ctrl+Shift+F6`-пара не нужна, достаточно Save/Load `Ctrl+Shift+F5/F6` из меню |
| `Ctrl+T` к цели ярлыка | DC/FC: New Tab (`cm_NewTab`, `uglobs.pas:1238`) | Меню + `Alt+Enter` на `.lnk`; отдельную клавишу не выделять |
| `Ctrl+O` / `Ctrl+P` Owner/Permissions | DC: `Ctrl+O` fullscreen-консоль, `Ctrl+P` путь в CMD (`uglobs.pas:1233-1234`) | Только из диалога Properties (вкладки Security) |
| Вкладки `Ctrl+Shift+T/W`, `Ctrl+Shift+PgUp/PgDn` (левая) | Windows/браузеры: `Ctrl+Shift+T` переоткрыть закрытую вкладку; DC: `Ctrl+T` новая, `Ctrl+W` закрыть, `Ctrl+Tab` следующая | Модель FC/DC «активная панель»: `Ctrl+T`, `Ctrl+W`, `Ctrl+Tab`/`Ctrl+Shift+Tab`. Salamander-сторонние варианты — только как необязательные алиасы |
| `Ctrl+Tab` = командная строка | DC/Windows: следующая вкладка (`cm_NextTab`, `uglobs.pas:1261`) | **Не брать**: `Ctrl+Tab` = следующая вкладка. Фокус в CMD — `Shift+F2`/клик (в DC `Shift+F2` = `cm_FocusCmdLine`) |
| `Alt+0..9` режимы вида | На EU-раскладках `Alt+цифра`/`AltGr+цифра` печатает `[ ] { } @ \\` и т.п.; конфликт с вводом в CMD | Оставить только при фокусе панели и сделать настраиваемым; дефолт в FC — уже существующие `Ctrl+F1/F2`, `Ctrl+Shift+F1` (Brief/Columns/Thumbnails) |
| Hot Paths `Shift+0..9`, `Ctrl+Alt+0..9` (другая панель) | `Shift+цифра` печатает `! @ # $ %…`; `Ctrl+Alt+цифра` = `AltGr+цифра` на EU-раскладках | Только `Ctrl+0..9`; переход в другую панель — сначала фокус в неё (`Tab`), либо `Ctrl+Shift+0..9` уже занято назначением — вторую панель вести через `Ctrl+Enter`-стиль: не делать |
| `Shift+A..Z` смена диска | Конфликт с вводом заглавных букв в Quick Search/CMD при потере контекста | Оставить контекстно (только фокус панели, CMD не в вводе) как legacy-алиас; основной путь — `Alt+F1/F2` и Drive Bar |
| `Num /` Shell | В DC терминал — `F9` (`cm_RunTerm`, `uglobs.pas:1202`); в FC терминал — `Ctrl+Shift+\`` (`REPORT.md:535`) | Основное — FC-шные `Ctrl+Shift+\`` и меню; `Ctrl+/` как алиас допустим, `Num /` — опционально |
| `F11` Connect Net / `F12` Disconnect | `F11` в Windows везде fullscreen; FC-вьювер `F11` fullscreen | Не брать на панель; Connect/Disconnect — меню Commands. `F11` во вьювере оставить |
| `F9` User Menu | DC: `F9` = терминал (`cm_RunTerm`) | Если в FC нет User Menu-концепции — не занимать; если есть — `F9` свободен только при условии, что терминал остаётся на `Ctrl+Shift+\`` |

### 15.3. Не брать (устарело, опасно или бесполезно в FC)

| Сочетание | Причина |
|---|---|
| `Ctrl+E` Email (MAPI) | Устаревший механизм, в DC/Windows не используется |
| `Ctrl+N` Smart Name column | Специфика рендера панелей Salamander; в FC колонки настраиваются иначе |
| `Ctrl+I` Last Plugin Cmd | Низкая ценность; плагины в FC имеют свои шорткаты (`Ctrl+Shift+*`) |
| `Ctrl+K` Convert files | Только если в FC появится конвертер кодировок; тогда `Ctrl+Alt+K`, т.к. `Ctrl+K` в текстовых вьюверах часто «delete to end» |
| `Shift+Escape` Minimize | `Ctrl+Shift+Esc` — Диспетчер задач Windows; сворачивание окна кнопкой не востребовано |
| `Ctrl+;` Documents, `Ctrl+,`/`Ctrl+.` пунктуационная навигация | На не-US раскладках (RU/EU) эти VK-коды дают другие символы; `Ctrl+.` в DC — `cm_ShowSysFiles` (`uglobs.pas:1264`) — прямой конфликт |
| `Ctrl+Shift+F5/F6` Save/Load Selection | Взять **только** если реализуется модель сохранённого выделения; по умолчанию — меню (в DC аналога нет, конфликта нет, но и пользы без фичи нет) |
| `Ctrl+Space` / `Ctrl+Shift+Space` в CMD из панели | `Ctrl+Space` — переключение IME в азиатских раскладках; в DC путь в CMD — `Ctrl+P`/`Ctrl+Enter` (уже есть) |

### 15.4. Итоговая политика для FC (кратко)

1. **Ядро — DC-набор** (он в FC уже дефолт): `F2–F8`, `Alt+F1/F2`,
   `Ctrl+F3–F6`, `Ctrl+Enter/PgUp/PgDn`, `Alt+Enter`, `Ctrl+\`,
   `Ctrl+U`, `Alt+Left/Right`, `Tab` — саламандровский набор тут же.
2. **Salamander-ядро без конфликтов** добрать точечно: `Shift+F5`
   (Copy to Selected), `Ctrl+Shift+F5/F6` (Save/Load Selection, при
   реализации фичи), `Ctrl+Num +`/`-`/`*` и `Ctrl+=`/`Ctrl+-`,
   `Shift+Num +`/`-`, `Ctrl+Shift+Num +`/`-`, `Alt+Up/Down/Home/End`
   по выделенному, `Ctrl+Shift+Left/Right` в другую панель,
   вьюверные `F8` кодировка и `Space`-навигация по файлам.
3. **Никогда не отдавать Salamander**: `Ctrl+F` (фильтр), `Ctrl+S`
   (quick search), `Ctrl+D` (hotlist), `Ctrl+L` (адресная строка),
   `Ctrl+Q` (QuickView), `Ctrl+T/W` и `Ctrl+Tab` (вкладки),
   `Ctrl+M` (multi-rename), `F11` на панели (fullscreen).
4. Все спорные/legacy сочетания (`Shift+0..9`, `Shift+A..Z`,
   `Alt+0..9`, `Num /`) — **настраиваемый слой**, включённый по
   умолчанию только там, где нет конфликта с раскладкой и вводом.
