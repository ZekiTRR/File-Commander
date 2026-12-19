# Архитектура FileCommander

FileCommander — нативный файловый менеджер для Windows: C++23, Qt 6 Widgets,
MSVC. Интерфейс двухпанельный (режим 4 панелей — опция), все файловые
операции идут через асинхронную очередь с undo-журналом.

## Модули

```
apps/filecommander   main(): QApplication, AUMID, crash dump, Settings,
                     ThemeManager, single-instance (QLocalServer),
                     QTranslator (<exe>/translations)
        │
fcui                 MainWindow, PanelWidget/PanelTabs, FileTableModel,
                     FileItemDelegate, DirectoryTree*, диалоги, ViewerWindow,
                     PreviewPane, IconService, LuaScriptEngine, Toolbar*, Git*
        ├───────────────────────────────┐
fcops               Operation/OperationQueue        fcsearch
копирование, перенос, удаление,   SearchEngine (живой обход),
Корзина, архивы, undo-журнал,     FileIndex (SQLite FTS5 + USN)
очередь, snapshot+JSONL
        ├───────────────┬───────────────┐
fpfs                 fcwin
архивы: ZIP/TAR/GZ/  Win32/Shell + VFS: DirectoryReader, FileOps,
ISO/CAB/RAR/7Z/XZ/   Shell-интеграция, наблюдатели, VfsProvider
BZIP2, archive://   (WebDAV/FTP/SFTP/MTP/Registry/SMB/WSL/Libraries)
        └───────────────┬───────────────┘
fccore               Entry, DirectorySnapshot (UTF-16 арена),
                     PathUtils, NaturalCompare, CancelToken, Settings
```

Вендоренные библиотеки (`third_party/`, статически): miniz, libarchive
(+zlib/xz/bzip2), libssh2, Lua. Подробности и лицензии — [third_party.md](third_party.md).

## Модули кратко

| Модуль | Назначение |
|---|---|
| `fccore` | Базовые типы и утилиты: `Entry`, неизменяемый `DirectorySnapshot` с именами в одной UTF-16 арене, пути, natural-sort, токены отмены, настройки INI. |
| `fcwin` | Win32/Shell и VFS: чтение каталогов, файловые операции, иконки, контекстное меню, наблюдатели, хэши, WIC-изображения, PE-инспектор, USN, crash dump, Jump List, WDX/WLX-хосты, провайдеры WebDAV/FTP/SFTP/MTP/Registry/SMB/WSL/Libraries. |
| `fpfs` | Архивы: `ArchiveProvider` (open/list/read/extract/verify/create/repack), `archive://`-пути. Бэкенды: свои парсеры ZIP/TAR/GZ/ISO, CAB через FDI, RAR через `unrar64.dll`, 7Z/XZ/BZIP2 и шифрованный ZIP через libarchive, внешний `7z.exe` для AES/мультитомных 7z, пользовательские MultiArc-архиваторы. |
| `fcops` | `Operation` (Copy/Move/Delete/Recycle/CreateDirectory/Wipe/Split/Combine/Extract/SetAttributes, конфликт-политики, undo-журнал) и `OperationQueue` (пул потоков, приоритеты, пауза/отмена, redo, snapshot очереди, JSONL-история). |
| `fcsearch` | Поиск: `SearchQuery`, `SearchEngine` (живой обход и контентный поиск), `FileIndex` (SQLite FTS5, инкрементальное обновление по USN-журналу). |
| `fcui` | Весь интерфейс: окна, панели, вкладки, модели, делегаты, диалоги, просмотрщик, превью, иконки, Lua, тулбары, темы, встроенный терминал. |
| `apps/filecommander` | Точка входа и ресурсы приложения. |

Зависимости направлены вниз: `fcui` знает про всё, библиотеки нижних уровней не
знают про UI. `fcops`/`fcsearch` стоят над `fcwin`+`fpfs`.

## Потоки и асинхронность

- UI-поток не выполняет файловый I/O: листинги, операции, поиск, индексация,
  иконки и превью идут на воркерах (`QThreadPool`, `QtConcurrent`).
- `OperationQueue` ограничивает число параллельных операций (1–16, по
  умолчанию 2), поддерживает приоритеты, паузу, отмену и redo.
- Долгоживущие `ArchiveProvider`/`VfsProvider` сериализуют доступ внутренним
  мьютексом: одна панель может одновременно листать каталог, открывать превью
  и распаковывать архив.
- Отмена — через `CancelToken`/`CancelSource`; прогресс и статус операций
  публикуются атомиками и сигналами.

## Хранение данных

Всё лежит рядом с исполняемым файлом (портативный режим, без AppData):

- `FileCommander.ini` — настройки (профили, история, закладки, горячие клавиши).
- `toolbars.json` — раскладка панелей инструментов; при отсутствии выполняется
  однократная миграция из `toolbars.xml` без изменения XML-источника.
- `index/` — индексы поиска SQLite.
- `vault.dat` — мастер-пароль/vault учётных данных (AES-256-GCM).
- `temp/` — временные файлы и логи.

## Сборка и тесты

```powershell
.\scripts\build.ps1 -Preset msvc-debug -Test   # Debug + тесты
.\scripts\build.ps1 -Preset msvc-release       # Release (/O2, без LTO), только приложение
.\scripts\build.ps1 -Preset msvc-release -Test # Release + все тесты
.\scripts\build.ps1 -Preset msvc-release-lto   # экспериментальный Release + LTO (app-only)
.\scripts\tidy.ps1                            # clang-tidy
.\scripts\fuzz.ps1                            # ASan fuzz парсеров
```

Пресеты: `msvc-debug`, `msvc-relwithdebinfo`, `msvc-release` (Release без
LTO), `msvc-release-lto` (экспериментальный LTO, отдельная
`build/msvc-release-lto`, `BUILD_TESTING=OFF`, без бенчмарков и fuzz),
`msvc-ci` (warnings as errors), `msvc-asan`. Ключевые опции CMake:
`BUILD_TESTING` (по умолчанию `ON`), `FC_BUILD_BENCHMARKS` (`ON`),
`FC_ENABLE_PCH` (`ON`, PCH только для `fcui`/`fcwin`), `FC_ENABLE_LTO`
(`OFF`). Тесты (`fc_tests`) и бенчмарки (`fc_benchmarks`) собираются
отдельными целями (`EXCLUDE_FROM_ALL`) и помечены CTest labels (`unit`, `gui`,
`integration`, `external`, `slow`), что позволяет запускать быстрое
подмножество через `ctest --preset msvc-release -LE "slow|external"`.
Подробно о командах и скриптах — [COMMANDS.md](COMMANDS.md).

## Расширяемость

- **Архивы:** новый бэкенд реализует интерфейс `ArchiveBackend`; внешние
  архиваторы настраиваются без пересборки.
- **VFS:** новый провайдер наследует `VfsProvider`; фабрика `openVfsProvider`
  оборачивает его в сериализующий декоратор.
- **Плагины:** WDX/WLX-хосты в `fcwin` (см. [PLUGIN_SDK.md](PLUGIN_SDK.md)).
- **Lua:** файловые и inline-скрипты выполняются `LuaScriptEngine` с таблицами
  `DC`/`SysUtils` и `fc` API; callbacks UI привязаны к snapshot панелей.
- **Тулбары и контекстное меню:** `ToolbarDefinitions` хранит JSON с атомарной
  записью/backup и импортирует legacy XML только при отсутствии JSON;
  повреждённый JSON не заменяется настройками по умолчанию. `ToolbarHost`
  запускает программы, Lua-файлы/inline-скрипты и внутренние команды,
  поддерживает вложенные панели, reorder/DnD и вызов по UID. Command Palette
  индексирует действия-листья, в том числе скрытых и вложенных панелей.
  См. [SMART-TOOLBARS.md](SMART-TOOLBARS.md).
- **i18n:** `translations/*.ts` компилируются в `.qm` рядом с exe; при
  отсутствии файлов интерфейс остаётся на исходных строках.
