# 01. Архитектура FileCommander

> Аудит производительности FileCommander · документ 01 · 2026-12-20

FileCommander — нативный файловый менеджер Windows (C++23, Qt 6 Widgets, MSVC 2022 x64)
с шестью собственными модулями: `fccore`, `fcwin`, `fpfs`, `fcops`, `fcsearch`, `fcui`.
UI строится вокруг `MainWindow` → `PanelTabs` → `PanelWidget`; файловый ввод-вывод выполняется
в воркерах, а листинг каталога передаётся в UI как неизменяемый `DirectorySnapshot`
с именами в одной UTF-16 арене. Все данные хранятся портативно рядом с исполняемым файлом.
Этот документ фиксирует структуру и жизненные циклы, на которые опираются остальные документы
набора; собственных OPT-карточек он не содержит.

## Методика

- **Прочитано:** [docs/ARCHITECTURE.md](../ARCHITECTURE.md), `README.md`, `CMakeLists.txt`,
  `apps/filecommander/main.cpp`, `src/fcui/src/MainWindow.cpp`, `PanelTabs.cpp`, `PanelWidget.cpp`,
  `src/fccore` (`Entry.h`, `DirectorySnapshot.h`, `CancelToken.h`, `Settings.cpp`).
- **Измерено (данные окружения аудита, не в этом документе):** Windows x64, 8 логических ядер,
  Qt 6.12.0, MSVC 19.51, Release; запуск до первого окна — медиана 1135 мс;
  простой — Working Set ~95.8 МиБ, Private Bytes ~52.5 МиБ, 22 потока, ~640 handles, 130 DLL.
- **Рассчитано:** размер `Entry` по составу полей (см. §8).
- **Не делалось:** профилирование, сборка, запуск приложения, замеры отдельных модулей.

## Основная часть

### 1. Платформа и границы

Windows 10/11 x64 — единственная поддерживаемая платформа [README.md:17]. Код опирается на
Win32 API (например, `FindFirstFileExW`/`FindNextFileW` в `DirectoryReader.cpp:145-194`,
`ReadDirectoryChangesW` в наблюдателях) и на `windeployqt`-раскладку Qt
[apps/filecommander/CMakeLists.txt:36-38]. Переносимость на другие ОС не заявляется.

### 2. Карта модулей

| Модуль | Назначение | Ключевые сущности |
|---|---|---|
| `fccore` | Базовые типы и утилиты | `Entry`, `DirectorySnapshot`, `PathUtils`, `NaturalCompare`, `CancelToken`, `Settings` (INI) |
| `fcwin` | Win32/Shell и VFS | `DirectoryReader`, `FileOps`, провайдеры WebDAV/FTP/SFTP/MTP/Registry/SMB/WSL/Libraries, наблюдатели, иконки, плагины WDX/WLX/WCX/WFX, crash dump, JumpList |
| `fpfs` | Архивы и `archive://` | Свои парсеры ZIP/TAR/GZ/ISO/CAB, RAR через `unrar64.dll`, 7Z/XZ/BZIP2 через libarchive, внешний `7z.exe` |
| `fcops` | Файловые операции | `Operation` (Copy/Move/Delete/Recycle/…, конфликт-политики, undo-журнал), `OperationQueue` (пул, приоритеты, пауза, snapshot, JSONL) |
| `fcsearch` | Поиск и индекс | `SearchEngine` (живой обход), `FileIndex` (SQLite FTS5 + USN) |
| `fcui` | Весь интерфейс | Окна, панели, вкладки, модели, делегаты, дерево, диалоги, `ViewerWindow`, `PreviewPane`, `IconService`, Lua, тулбары, темы, терминал |
| `apps/filecommander` | Точка входа и ресурсы | `main()` |

Зависимости направлены вниз: `fcui` знает про всё, нижние библиотеки не знают про UI
([ARCHITECTURE.md](../ARCHITECTURE.md)).

### 3. Сборка

- CMake ≥ 3.30 [CMakeLists.txt:1], C++23 без расширений (`CMAKE_CXX_STANDARD 23`,
  `CMAKE_CXX_EXTENSIONS OFF`) [CMakeLists.txt:8-10], Ninja.
- Qt6: Core Gui Widgets Concurrent Sql Test Network Xml [CMakeLists.txt:35].
- Пресеты: `msvc-debug`, `msvc-relwithdebinfo`, `msvc-release` (`/O2`, без LTO),
  `msvc-release-lto` (экспериментальный, app-only), `msvc-ci` (`/WX`), `msvc-asan`
  [README.md:45-48].
- PCH для `fcui`/`fcwin` (`FC_ENABLE_PCH`), тесты и бенчмарки — `EXCLUDE_FROM_ALL`
  [CMakeLists.txt:24, 69-74].

### 4. Жизненный цикл приложения (`main()`)

`main()` начинается на `apps/filecommander/main.cpp:314`:

1. AUMID до создания любых окон [main.cpp:321] (вызов `SetCurrentProcessExplicitAppUserModelID`,
   `JumpList.cpp:63-68`).
2. `QApplication` и базовые метаданные [main.cpp:322-329]; `quitOnLastWindowClosed(false)` [325].
3. `QTranslator` из `<exe>/translations` [main.cpp:337-364].
4. `QCommandLineParser` и разбор argv (включая Explorer-переключатели) [main.cpp:366-428].
5. `Settings::initialize()` [main.cpp:430] — см. §7.
6. Архивные хуки WCX и инициализация очистки temp [main.cpp:431-432].
7. Headless-импорт настроек Total Commander при `--import-tc`/`--import-usercmd` [main.cpp:437+].
8. Чтение `behavior/singleInstance` и `integration/explorerOpenMode` [main.cpp:643-648].
9. Проба single-instance через `QLocalSocket` до тяжёлой инициализации [main.cpp:679-741]:
   при `--from-shell` или включённом `singleInstance` до 6 попыток с `msleep(450)` [689-706].
10. Crash dump handler [main.cpp:743-744].
11. Автодетект внешнего просмотрщика, если команда не задана [main.cpp:745-752].
12. `ThemeManager::initialize()` + `applyFromSettings()` [main.cpp:753-754].
13. `MainWindow window` и `window.show()` [main.cpp:756-758].
14. `QLocalServer` single-instance (форвардинг путей в работающее окно) [main.cpp:760-998].
15. Открытие стартовых путей [main.cpp:1000-1015], `app.exec()` [main.cpp:1016].

### 5. Жизненный цикл MainWindow

Конструктор `MainWindow::MainWindow(bool primary, QWidget*)` начинается на
`MainWindow.cpp:526` и до `MainWindow.cpp:919` последовательно:

| Шаг | Строки |
|---|---|
| Иконка окна, строка состояния, постоянные виджеты | 536-577 |
| `IconService` и `OperationQueue` | 585-586 |
| Глобальный live-index: `FileIndex` + `DirectoryChangeWatcher` | 596-597 |
| Глобальный event filter (Ctrl+wheel zoom) | 634 |
| Скрытые доки: Operations, Terminal, Find | 646-648 |
| Восстановление snapshot очереди операций | 652 |
| Сплиттеры, `PanelTabs` для двух панелей | 666-709 |
| `SystemMonitorBar` | 780 |
| `createActions()` (тулбары, действия) | 812 |
| `VolumeWatcher` + 300 мс refresh-таймер | 819-840 |
| Master-password vault (модальный диалог при `vault/enabled`) | 869-871 |
| `restoreSession()` | 871 |
| 60-секундный таймер Smart Workspace | 889-893 |
| Трей и JumpList | 894-901 |
| Primary-only: `WinKeyHook`, `DialogTabBarController` | 902-918 |

`rebuildToolbar()` [MainWindow.cpp:8153-8180] загружает `toolbars.json`
(`ToolbarDefinitions::load`, `ToolbarDefinitions.cpp:1432-1459`) и перестраивает панели
инструментов; вызов входит в `createActions()` [MainWindow.cpp:9255].

### 6. Жизненный цикл вкладок и панелей

- Создание вкладки: `PanelTabs::createTab` [PanelTabs.cpp:1522-1549] → `new PanelWidget`
  [1526]; при `loadContent == false` путь откладывается в свойство `fcPendingPath`
  [1535-1540].
- Закрытие: `removeTab` + `deleteLater` [PanelTabs.cpp:2205-2207].
- Восстановление сессии: `restoreTabs` создаёт все вкладки сразу, но без загрузки содержимого
  [PanelTabs.cpp:1573-1610]; во время восстановления `currentChanged` подавлен
  [PanelTabs.cpp:1085-1086].
- Активация: `activatePanel` загружает отложенный путь только при первом показе вкладки
  [PanelTabs.cpp:1724-1751].
- Переключение 4 → 2 панели только скрывает лишние панели (`pane->hide()`), не удаляет их
  [MainWindow.cpp:2463-2480].

Конструктор `PanelWidget` [PanelWidget.cpp:934-1769] создаёт для каждой вкладки полный набор
виджетов (детальный вид, список, дерево-список, модель, `DirectoryTree`, `PreviewPane`, делегат,
сервисы `EntryInfo`/`DirectorySize`/`GitStatus`, `QFileSystemWatcher`, таймеры, кнопки).
Это ключевой факт для документа 07: лениво откладывается только содержимое каталога.

### 7. Хранение данных

Всё рядом с exe (портативный режим, без AppData) [ARCHITECTURE.md](../ARCHITECTURE.md),
подтверждено кодом: `configDirectory()` возвращает `applicationDirPath()` [Settings.cpp:21-25].

| Файл/каталог | Содержимое | Источник |
|---|---|---|
| `FileCommander.ini` | Настройки, профили, история, закладки, горячие клавиши | `Settings.cpp:53-58` (QSettings IniFormat) |
| `profile.txt` | Имя активного профиля (первая строка) | `Settings.cpp:29-43` |
| `toolbars.json` | Раскладка тулбаров; legacy `toolbars.xml` мигрируется | `ToolbarDefinitions.cpp:1357-1365, 1432-1459` |
| `index/` | SQLite-индексы поиска | `FileIndex::indexDirectory`, `FileIndex.cpp:1896-1902` |
| `vault.dat` | Мастер-пароль/vault учётных данных (AES-256-GCM) | `MainWindow.cpp:11291-11321` (использование) |
| `dumps/` | Crash dumps | `main.cpp:743-744` |
| `workspaces/` | Автосохранение рабочего пространства | `SmartWorkspace.cpp:67-71` |
| `temp/` | Временные файлы | по [ARCHITECTURE.md](../ARCHITECTURE.md); свип временных файлов работает с системным `%TEMP%` (`PlaceholderExpander.cpp:314`) |

`Settings::initialize()` создаёт `QSettings` для активного профиля [Settings.cpp:70-79];
INI разбирается целиком при первом обращении к значению (поведение `QSettings`,
подтверждается первым чтением в `main.cpp:643-648`).

### 8. Поток данных «каталог → DirectoryReader → DirectorySnapshot → FileTableModel → view → paint → IconService»

1. **Навигация:** `PanelWidget::loadDirectory(path)` [PanelWidget.cpp:5840].
2. **Поколение и отмена:** `++m_loadGeneration`, `m_loadCancelSource.cancel()`, новый
   `CancelSource` [PanelWidget.cpp:5856-5859]; поле `m_loadGeneration` — `PanelWidget.h:447`.
3. **Debounce:** при уже идущем чтении путь только запоминается, таймер 60 мс
   [PanelWidget.cpp:5878-5888; интервал 1735].
4. **Фоновая задача:** `QtConcurrent::run` → `win::readDirectoryWithCancel(path, loadToken)`
   [PanelWidget.cpp:6032-6042].
5. **Чтение каталога:** `FindFirstFileExW` + один `FindNextFileW` на запись, отмена каждые
   256 записей [DirectoryReader.cpp:139-203, проверка 168, цикл 194].
6. **Снимок:** `Entry` (размер, три времени, атрибуты, смещение/длина имени, вид) + арена имён
   UTF-16 [Entry.h:24-37; DirectorySnapshot.h:17-35]. `Entry` занимает **48 байт на x64**
   (рассчитано: 8 + 3×8 + 4 + 4 + 2 + 1 = 43 → выравнивание до 48; `static_assert ≤ 64`
   [Entry.h:39]).
7. **Возврат в UI:** `QFutureWatcher::finished` [PanelWidget.cpp:5914-6030]; устаревшее
   поколение отбрасывается [5921-5923]; результат — `shared_ptr<const DirectorySnapshot>`
   без копирования записей [5925].
8. **Модель:** `m_model->setListing(path, *result, …)` [PanelWidget.cpp:5951],
   `FileTableModel::setListing` [FileTableModel.cpp:198].
9. **Вид и отрисовка:** `QTableView`/`QListView`/дерево → `FileItemDelegate::paint`
   [FileItemDelegate.cpp:127].
10. **Иконки:** `IconService::iconFor` [IconService.cpp:282] с кешем master-иконок и
    фоновой загрузкой в пуле из 2 потоков [IconService.cpp:237-241].

Для архивов, VFS и виртуальных папок шаги 4–7 отличаются: результаты материализуются в
`Entry` + арену имён [архив: PanelWidget.cpp:6111-6125; VFS: 6228-6243], а отмена не покрывает
архивный листинг и VFS-листинг [6161-6173, 6280-6299] (подробно — в документе 06).

## Находки

Карточек OPT в этом документе нет: он описательный. Наблюдения, требующие оптимизации,
разнесены по тематическим документам набора (02–09); например, 1-секундный polling скрытых
вкладок — OPT-F07 в 04_FILESYSTEM_AUDIT.md, жадное создание вкладок — OPT-S04 в
07_STARTUP_AUDIT.md.

## Что уже хорошо

- Чёткое разделение слоёв: UI (`fcui`) не смешан с файловым I/O (`fcwin`/`fpfs`) и операциями
  (`fcops`); зависимости направлены вниз.
- `DirectorySnapshot` неизменяем и передаётся между потоками по `shared_ptr` без копирования
  записей [PanelWidget.cpp:5925].
- Портативная модель хранения без AppData — просто и предсказуемо для аудита.
- Раздельные цели сборки: приложение, тесты и бенчмарки (`EXCLUDE_FROM_ALL`) не мешают друг другу.
- Документация модулей и пресетов поддерживается в репозитории ([docs/ARCHITECTURE.md](../ARCHITECTURE.md), README).

## Ограничения анализа

- Ничего не профилировалось: документ описывает структуру по коду и документации; доли модулей
  в 1135 мс запуска или 95.8 МиБ Working Set не измерены.
- Стоимость одной вкладки (~100–150 КБ по разведке) — **оценка**, а не измерение.
- Количество таймеров на панель описано по коду (`PanelWidget.h:362, 401, 419-420, 455` и локальные таймеры),
  без поштучного измерения их вклада.
- Внутреннее поведение Qt (разбор INI, потоки глобального пула) принимается по документации Qt
  и требует подтверждения профилировщиком при спорных выводах.
