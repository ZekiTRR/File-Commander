# Команды и скрипты

Справочник по тому, что можно запускать из кнопок, меню, командной строки и
консоли. Горячие клавиши переназначаются в **Настройки → Горячие клавиши**.

## 1. Скрипты сборки и проверки

| Команда | Что делает |
|---|---|
| `.\scripts\build.ps1 -Preset msvc-debug -Test` | Конфигурирует (при необходимости), собирает `fc_tests` и прогоняет все тесты в Debug. |
| `.\scripts\build.ps1 -Preset msvc-release` | Release-сборка приложения (`/O2`, без LTO; тесты и бенчмарки не собираются). |
| `.\scripts\build.ps1 -Preset msvc-release -App` | То же явно: только цель `filecommander`. |
| `.\scripts\build.ps1 -Preset msvc-release -TestName panelwidget` | Собирает и запускает один тест (`panelwidget` → `tst_panelwidget`). |
| `.\scripts\build.ps1 -Preset msvc-release -Test` | Собирает `fc_tests` и прогоняет все тесты в Release. |
| `.\scripts\build.ps1 -Preset msvc-relwithdebinfo -Test` | RelWithDebInfo: собирает и прогоняет все тесты. |
| `.\scripts\build.ps1 -Preset msvc-release-lto` | Экспериментальный Release + LTO, app-only (отдельная `build\msvc-release-lto`; без тестов и бенчмарков). |
| `.\scripts\build.ps1 -Preset msvc-ci` | Debug с `/WX` (предупреждения как ошибки). |
| `.\scripts\build.ps1 -Preset msvc-asan` | Debug + AddressSanitizer. |
| `cmake --build --preset msvc-release --target clean` | Очистка артефактов сборки пресета. |
| `cmake --preset msvc-release --fresh` | Пересоздание кэша с нуля при проблемах с `CMakeCache.txt`. |
| `cmake --build --preset msvc-release --target tst_panelwidget` | Сборка конкретной цели (также `fc_tests`, `fc_benchmarks`, `bench_filetable`). |
| `ctest --preset msvc-release --output-on-failure` | Все тесты пресета (имена тестовых пресетов есть у `msvc-debug`, `msvc-relwithdebinfo`, `msvc-release`). |
| `ctest --preset msvc-release -LE "slow\|external" --output-on-failure` | Быстрые тесты: исключить медленные и зависящие от внешних инструментов. |
| `ctest --preset msvc-release -L unit --output-on-failure` | Только тесты с меткой `unit`. |
| `ctest --test-dir build\msvc-ci --output-on-failure` | Все тесты дерева сборки без тестового пресета (например, `msvc-ci`/`msvc-asan`). |
| `.\scripts\tidy.ps1 [-Fix] [-BuildDir build\msvc-ci]` | clang-tidy по first-party исходникам; `-Fix` применяет автоправки. |
| `.\scripts\fuzz.ps1 [-SkipBuild] [-TimeoutSec 20]` | Собирает ASan fuzz-харнесс и прогоняет каждый файл корпуса в отдельном процессе; падения складывает в `fuzz-crashes/`. |
| `build\msvc-release\apps\filecommander\filecommander.exe` | Собранное приложение (`.\scripts\build.ps1 -Preset msvc-release`). |
| `build\msvc-release\tests\unit\tst_panelwidget.exe` | Тестовый exe после сборки теста/цели `fc_tests` (`tst_thememanager.exe` — в `tests\unit\Release\theme-test-profile\`). |
| `build\msvc-release\tests\bench\bench_filetable.exe [directory]` | Бенчмарк модели таблицы; появляется только после сборки цели `fc_benchmarks` (или `bench_filetable`), а не после app-сборки. |

Параметры `scripts/build.ps1`: `-Preset` (`msvc-debug` по умолчанию,
`msvc-relwithdebinfo`, `msvc-release`, `msvc-release-lto`, `msvc-ci`,
`msvc-asan`), `-App` (цель `filecommander`), `-Target <цель>`, `-Test` (собрать
`fc_tests` и прогнать все тесты), `-TestName <имя>` (собрать и прогнать один
тест; префикс `tst_` добавляется автоматически), `-Configure`/`-NoConfigure`.
По умолчанию повторный configure пропускается, если `CMakeCache.txt` не старше
`CMakePresets.json` (Ninja сам перегенерирует `build.ninja` при изменении
`CMakeLists.txt`). Скрипт выставляет `VSLANG=1033` и возвращает ненулевой код
возврата при ошибке configure/build/тестов (коды 1/2 и код cmake для configure).

Цели: обычная сборка пресета собирает только приложение; тесты
(`EXCLUDE_FROM_ALL`) собираются целью `fc_tests` или по имени `tst_*`,
бенчмарки — `fc_benchmarks`/`bench_filetable`, fuzz-харнесс — при
`FC_BUILD_FUZZ=ON`. Опции CMake: `BUILD_TESTING` (по умолчанию `ON`),
`FC_BUILD_BENCHMARKS` (`ON`), `FC_ENABLE_PCH` (`ON`, PCH только для
`fcui`/`fcwin`; отключается `cmake --preset msvc-release -DFC_ENABLE_PCH=OFF`,
вернуть — `-DFC_ENABLE_PCH=ON`), `FC_ENABLE_LTO` (`OFF`).

Метки CTest: `unit`, `gui`, `integration`, `external`, `slow`. Полный прогон
`ctest` метки не фильтруют; фильтрация — через `-L`/`-LE` (см. таблицу выше).

```powershell
# чистая пересборка Release
cmake --build --preset msvc-release --target clean
.\scripts\build.ps1 -Preset msvc-release

# отключение PCH и возврат обратно
cmake --preset msvc-release -DFC_ENABLE_PCH=OFF
cmake --build --preset msvc-release
cmake --preset msvc-release -DFC_ENABLE_PCH=ON
```

Скрипты требуют MSVC 2022 и Qt 6.6+; пути `vcvars64.bat`/Qt заданы в
`scripts/*.ps1` под dev-машину и при необходимости правятся там же.

## 2. Кнопки панели инструментов

Панели хранятся в `<exe>\toolbars.json` и редактируются в
**Настройки → Тулбары**. Типы кнопок:

| Тип | Назначение |
|---|---|
| `action` | Встроенная команда по `id` (см. таблицу ниже). |
| `program` | Запуск программы с аргументами и рабочей папкой (placeholders поддерживаются). |
| `script` | Запуск Lua-файла или встроенного Lua-кода через `LuaScriptEngine`. |
| `submenu` | Вложенное меню с дочерними кнопками. |
| `separator` | Линия, пробел или перенос строки. В JSON используется числовое поле
  `separatorStyle`; атрибут legacy XML `style="line|space|break"` сохраняет
  совместимость при импорте. |

Основные встроенные id тулбара: `back`, `forward`, `up`, `refresh`, `copy`,
`move`, `delete`, `view`, `settings`, `duplicate`, `copyfiles`, `cutfiles`,
`pastefiles`, `attributes`, `runas`, `shortcut`. Полный список id задаётся
`MainWindow::registerToolbarAction()`; в одном приложении id тулбара и id
горячей клавиши могут отличаться (`back` против `goBack`).

Опции запуска `program`/`script`:

- `runMode`: `0` обычный, `1` терминал (остаётся открытым), `2` терминал
  (закрывается), `3` скрытый, `4` от администратора (`runas`).
- `waitForExit` — ждать завершения процесса.
- `throughShell` + `closeShell` — выполнить через сгенерированный `.bat`
  (`/C` закрыть или `/K` оставить).
- `shortcut` — собственная горячая клавиша кнопки.
- `workingDirectory` и `arguments` раскрывают placeholders.
- Скрипты поддерживают `scriptMode=file|inline`, относительный `scriptPath`,
  `inlineCode`, `loopMode=auto|perfile|once` и директивы `@perfile` / `@once`.
  Lua по умолчанию запускается один раз; `perfile` создаёт отдельный вызов
  для каждого выбранного элемента.

При первом запуске новая конфигурация импортируется из существующего
`toolbars.xml` (включая резервную копию); XML остаётся нетронутым. JSON
записывается атомарно и имеет резервную копию `toolbars.json.bak`. Если
конфигурации ещё нет, встроенная панель показывается без записи файла до
пользовательского изменения. **Командная палитра** индексирует конечные кнопки
`Action`, `Program` и `Script`, включая вложенные кнопки и кнопки скрытых панелей.
Контейнеры подменю и разделители не являются отдельными действиями палитры;
динамические панели дисков исключены.

## 3. Placeholders

Поддерживаются в аргументах кнопок-программ, рабочей папке, контекстном меню и
командной строке. Полная грамматика — в комментарии
`src/fcui/include/fcui/PlaceholderExpander.h`.

Базовые переменные:

| Токен | Значение |
|---|---|
| `%f` | первый выбранный файл (или файл под курсором) |
| `%n` | все выбранные файлы, каждый в кавычках, через пробел |
| `%p` / `%t` | каталог активной / второй панели |
| `%d` | каталог выбранного файла |
| `%a` | полный путь выбранного файла |
| `%o` / `%e` | имя без расширения / расширение без точки |
| `%v` | путь относительно каталога исходной панели |
| `%%` | литеральный `%` |

Модификаторы: суффикс панели `[lrstbp]` (`%pr` — правый каталог), цифра для
N-го файла, `%{prefix}{postfix}`-обёртка, `%"0`/`%"1` (кавычки), `%/0`/`%/1`
  (хвостовой слэш), `%F`/`%L`/`%R` (временный `.tmp`-файл со списком имён /
  путей / относительных путей; через shell может использоваться `.bat`), `%?`
  (подтверждение), `%[prompt;default]` (ввод),
`%[message]` (сообщение), `%<command>` (подставить вывод команды), `%NAME%`
(переменная окружения). Также поддержаны Salamander-переменные `$(Name)`,
`$(FullPath)`, `$(WinDir)`, `$(SysDir)` и родственные.

## 4. Контекстное меню

По правому клику показывается нативное shell-меню (или Qt-меню внутри
архивов). Свои пункты добавляются в **Настройки → Контекстное меню** и
хранятся в `contextMenu/customItemsV1`.

Поля пункта: `name`, `command`, `arguments`, `appliesTo` (`any`/`files`/
`folders`/`background`), `workingDirectory`, `iconPath`, `runMode`,
`throughShell`, `closeShell`, `separatorBefore`, `enabled`.

Placeholders контекстного меню: `%p` активный каталог, `%t` второй каталог,
`%d` каталог клика, `%f` первый выбранный путь, `%n` все выбранные пути
(в кавычках), `%%` литеральный `%`.

## 5. Командная строка панели

Открывается `Ctrl+K`. Ввод выполняется в каталоге активной панели:

- `cd <путь>` / `chdir <путь>` — перейти в каталог (поддерживаются кавычки).
- `cls` — очистить историю/вывод.
- Любая другая команда запускается через `cmd.exe` в отдельном процессе.

Placeholders `%f`, `%p`, `%t`, `%d`, `%a` раскрываются перед запуском.

## 6. Lua-скрипты

Кнопка типа `script` запускает Lua-файл или inline-код. Доступны таблицы `DC` (файловые и
панельные операции, диалоги) и `SysUtils` (запуск процессов, дата/время,
реестр, работа с путями). Скрипты выполняются **без песочницы** — это
аналог запуска exe, используйте только доверенные скрипты.

Lua API `fc` предоставляет snapshot активной панели (`selection`, `focused`,
`source_path`, `dest_path`, `args`), файловые/путевые утилиты, `exec`,
`refresh`, `select`, уведомления и отменяемый `ui.progress`. `fc.refresh()`
обновляет обе панели, `fc.refresh("source"|"dest")` — выбранную; `fc.select`
меняет выделение активной панели только при наличии всех путей в текущем
списке. Палитра команд запускает листовые кнопки по UID, включая вложенные
кнопки и кнопки скрытых панелей, но не контейнеры подменю. Подробные примеры
и формат кнопок: [SMART-TOOLBARS.md](SMART-TOOLBARS.md).

## 7. Внешние архиваторы

MultiArc-подобные команды задаются в настройках
(`archives/externalArchiversV1`). Placeholders: `%A` архив, `%F` внутренний
путь, `%D` каталог назначения, `%S` исходный путь, `%P` пароль.

## 8. Горячие клавиши по умолчанию

Полный аудит — [HOTKEYS-FC-AUDIT.md](HOTKEYS-FC-AUDIT.md). Значения ниже можно
изменить в настройках.

- **Файлы:** `F5` копировать, `F6` переместить, `F8` в Корзину,
  `Shift+Delete` удалить навсегда, `F7` новая папка, `Shift+F4` новый файл,
  `F2` переименовать, `Ctrl+Shift+D` дублировать, `Ctrl+C/X/V` буфер обмена,
  `Ctrl+Alt+C` копировать путь, `Ctrl+Alt+N` копировать имена,
  `Ctrl+Alt+B` имена без расширения, `Ctrl+Alt+V` вставить путь,
  `Ctrl+Shift+S` создать ярлык. Если ничего не выделено, файловые операции
  действуют на файл под курсором (кроме строки «..»).
- **Навигация:** `Alt+Left/Right` назад/вперёд, `Alt+Up` вверх, `Ctrl+R`
  обновить, `Ctrl+L` адресная строка, `Ctrl+K` командная строка,
  `Tab`/`Shift+Tab` переключение панели, `Ctrl+T`/`Ctrl+W` новая/закрыть вкладку, `Ctrl+Shift+L` сменить
  расположение панелей, `Ctrl+Shift+Q` 4 панели, `Alt+F1/F2` выбор диска.
- **Просмотр и поиск:** `F3` просмотр (только чтение), `F4` редактировать
  (внешний редактор из **Настройки → Preview → Editor command**, `%f` — файл;
  пустая команда — встроенный редактор вьювера; без настройки — `notepad.exe %f`),
  повторный `F3`/`F4` закрывает открытый вьювер, `Ctrl+Q` quick view в противоположной
  панели, `Ctrl+B` плоский вид, `Ctrl+F` панель поиска (живой фильтр имени:
  текст — префикс, `*` — шаблон, regex — регулярное выражение; кнопка **Find**
  запускает рекурсивный поиск), `Ctrl+Shift+F` поиск, `Ctrl+M` multi-rename,
  `Ctrl+Shift+H` хэши, `Ctrl+Shift+G` анализ диска, `Ctrl+F3` инструменты
  разработчика.
- **Выделение:** `Space` отметить/снять файл под курсором и перейти к
  следующему, `Ctrl+Space` отметить/снять без перехода, `Ins` отметить и
  перейти к следующему, `Ctrl+A` всё, `Ctrl+I` инвертировать, `Ctrl+Shift+M` по
  маске, `Ctrl+Shift+R` по регулярке.
- **Операции и история:** `Ctrl+Z` отменить, `Ctrl+Y` повторить,
  `Ctrl+Shift+Y` история операций, `Alt+Shift+O` панель операций,
  `Ctrl+Alt+J` staging.
- **Архивы:** `Alt+A` создать, `Alt+Shift+E` проверить, `Alt+Shift+P`
  свойства, `Alt+Shift+A` добавить файлы, `Alt+Shift+D` удалить из архива,
  `Ctrl+Alt+R` переименовать внутри, `Ctrl+Alt+E` заменить.
- **Инструменты:** `F9` пользовательское меню, `Ctrl+,` настройки,
  `F1` справка по клавишам, `Ctrl+N` новое окно, `Ctrl+Alt+T` терминал,
  `Ctrl+`` встроенный терминал, `Ctrl+Shift+B` Git Bash,
  `Ctrl+Shift+K` инструменты диска, `Alt+Shift+Y` синхронизация,
  `Ctrl+Alt+L` передача по LAN, `Alt+Shift+H` история Git.
