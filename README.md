# FileCommander

Быстрый нативный файловый менеджер для Windows: C++23, Qt 6 Widgets, MSVC.

## Требования

- Windows 10/11 x64
- Visual Studio 2022 (MSVC v143+)
- Qt **6.6+** для MSVC — минимум по `find_package(Qt6 6.6 …)` в корневом
  `CMakeLists.txt` (компоненты Core, Gui, Widgets, Concurrent, Sql, Test,
  Network, Xml; LinguistTools подхватывается опционально и нужен только для
  сборки переводов). Пресеты и скрипты в репозитории указывают локальный
  путь `E:\Qt\6.12.0\msvc2022_64` — это путь конкретной dev-машины,
  поправь `CMAKE_PREFIX_PATH` под свою установку Qt.
- CMake >= 3.30, Ninja (`E:\Qt\Tools\Ninja` в пресетах)

## Сборка

```powershell
# из корня репозитория
.\scripts\build.ps1 -Preset msvc-debug -Test
```

Скрипт импортирует окружение `vcvars64`, добавляет `Qt\bin` в PATH и выполняет
`cmake --preset`, `cmake --build`, `ctest`.

Пресеты: `msvc-debug`, `msvc-release` (LTO), `msvc-ci` (`/WX`), `msvc-asan`.

## Структура

```
src/
  fccore/    базовые типы: Entry, DirectorySnapshot (UTF-16 арена),
             PathUtils, NaturalCompare, CancelToken, Settings
  fcwin/     Win32/Shell + VFS: DirectoryReader, FileOps, ShellIcons/
             ShellContextMenu, наблюдатели каталогов/томов, Hash, WicImage,
             провайдеры WebDAV/FTP/SFTP/MTP/Registry
  fpfs/      архивы: ArchiveProvider (ZIP/TAR/GZ/ISO/CAB/RAR/7Z/XZ/BZIP2),
             бэкенды на miniz/libarchive/FDI/unrar64.dll/7z.exe,
             archive://-пути, внешние MultiArc-архиваторы
  fcops/     файловые операции: Operation (copy/move/delete/…), OperationQueue
  fcsearch/  поиск: SearchQuery, SearchEngine (живой обход),
             FileIndex (SQLite FTS5 + USN)
  fcui/      Qt Widgets: MainWindow, панели, FileTableModel/делегат,
             диалоги и вьюверы, IconService, LuaScriptEngine, тулбары, Git
apps/
  filecommander/  исполняемый файл (main.cpp: single-instance, QTranslator)
third_party/      вендоренные библиотеки (miniz, libarchive+zlib+xz+bzip2,
                  libssh2, lua) — см. docs/third_party.md
translations/     каркас i18n: .ts → .qm рядом с exe (см. translations/README.md)
tests/
  unit/      юнит- и интеграционные тесты (Qt Test)
  bench/     бенчмарки (bench_filetable)
  fuzz/      ASan fuzz-харнесс парсеров (опция FC_BUILD_FUZZ, scripts/fuzz.ps1)
  fixtures/  тестовые данные
docs/        ARCHITECTURE.md, third_party.md
packaging/   portable-сборка (README, опциональный unrar64.dll рядом с exe)
scripts/     build.ps1, tidy.ps1, fuzz.ps1
```

## Переводы

Переводов в репозитории пока нет, но каркас готов: положи `*.ts` в
`translations/`, и сборка скомпилирует их в `*.qm` рядом с exe;
отсутствие `.qm` при запуске просто игнорируется. Инструкция —
`translations/README.md`.

## Документация

- `docs/ARCHITECTURE.md` — архитектура и правила проекта (с фактическим статусом)
- `docs/third_party.md` — вендоренные библиотеки, их лицензии, внешние
  зависимости и заимствования из кода
- `translations/README.md` — как устроены переводы интерфейса
