# FileCommander

Быстрый нативный файловый менеджер для Windows: C++23, Qt 6 Widgets, MSVC.

## Документация

- [docs/README.md](docs/README.md) — индекс документации (русский).
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — архитектура и модули · [English](docs/en/ARCHITECTURE.md).
- [docs/COMMANDS.md](docs/COMMANDS.md) — команды, кнопки, горячие клавиши и скрипты · [English](docs/en/COMMANDS.md).
- [docs/STATUS.md](docs/STATUS.md) — текущий статус и ограничения · [English](docs/en/STATUS.md).
- [docs/PLUGIN_SDK.md](docs/PLUGIN_SDK.md) — плагины WDX/WLX/WCX/WFX.
- [docs/third_party.md](docs/third_party.md) — вендоренные библиотеки и лицензии.
- [docs/BUILD_PERFORMANCE.md](docs/BUILD_PERFORMANCE.md) — скорость сборки: замеры до и после оптимизаций.

## Требования

- Windows 10/11 x64
- Visual Studio 2022 (MSVC v143+)
- Qt **6.6+** для MSVC (Core, Gui, Widgets, Concurrent, Sql, Test, Network,
  Xml; LinguistTools опционален). Пресеты указывают локальный путь
  `E:\Qt\6.12.0\msvc2022_64` — поправьте `CMAKE_PREFIX_PATH` под свою установку.
- CMake >= 3.30, Ninja

## Сборка

```powershell
# из корня репозитория
.\scripts\build.ps1 -Preset msvc-debug -Test
.\scripts\build.ps1 -Preset msvc-release          # только приложение (app-only)
.\scripts\build.ps1 -Preset msvc-release -Test    # все тесты
.\scripts\build.ps1 -Preset msvc-release -TestName panelwidget  # один тест
```

Скрипт импортирует окружение `vcvars64`, добавляет `Qt\bin` в `PATH` и
выставляет `VSLANG=1033` (английский вывод `cl.exe` для корректного
`/showIncludes` в Ninja). Далее выполняются `cmake --preset` (по умолчанию
пропускается, если `CMakeCache.txt` актуален: Ninja сам перегенерирует
`build.ninja` при изменении `CMakeLists.txt`; `-Configure`/`-NoConfigure`
принудительно включают/отключают), `cmake --build` и, при `-Test`/`-TestName`,
`ctest`. Параметры: `-Preset`, `-App`, `-Target <цель>`, `-Test`,
`-TestName <имя>` (`panelwidget` нормализуется в `tst_panelwidget`),
`-Configure`/`-NoConfigure`. При ошибке скрипт завершается с ненулевым кодом
возврата.

Пресеты: `msvc-debug`, `msvc-relwithdebinfo`, `msvc-release` (Release с `/O2`
без LTO), `msvc-release-lto` (экспериментальный Release + LTO, отдельная
директория `build/msvc-release-lto`, app-only: без тестов и бенчмарков),
`msvc-ci` (Debug с `/WX`), `msvc-asan` (Debug + AddressSanitizer). Тесты
(`fc_tests`) и бенчмарки (`fc_benchmarks`) исключены из цели по умолчанию
(`EXCLUDE_FROM_ALL`), но зарегистрированы в CTest; обычная сборка пресета
`msvc-release` собирает только приложение.

Опции CMake:

- `BUILD_TESTING` (стандартная опция CTest, по умолчанию `ON`) — регистрация
  тестов; при `OFF` цели `fc_tests` нет.
- `FC_BUILD_BENCHMARKS` (по умолчанию `ON`) — цели бенчмарков
  (`fc_benchmarks`); независима от `BUILD_TESTING`.
- `FC_ENABLE_PCH` (по умолчанию `ON`) — precompiled headers только для
  `fcui`/`fcwin`; отключается `-DFC_ENABLE_PCH=OFF`.
- `FC_ENABLE_LTO` (по умолчанию `OFF`) — экспериментальный LTO для
  first-party целей; рассчитан на `BUILD_TESTING=OFF`,
  `FC_BUILD_BENCHMARKS=OFF`, `FC_BUILD_FUZZ=OFF` (пресет `msvc-release-lto`).

Тесты помечены CTest labels (`unit`, `gui`, `integration`, `external`,
`slow`); ярлыки не фильтруют полный прогон `ctest --preset msvc-release`, а
позволяют выбирать подмножества, например
`ctest --preset msvc-release -LE "slow|external" --output-on-failure`.

## Структура

```
apps/filecommander  точка входа приложения
src/fccore          Entry, DirectorySnapshot (UTF-16 арена), PathUtils,
                    NaturalCompare, CancelToken, Settings
src/fcwin           Win32/Shell + VFS-провайдеры (WebDAV/FTP/SFTP/MTP/
                    Registry/SMB/WSL/Libraries)
src/fpfs            архивы и archive://-пути
src/fcops           Operation/OperationQueue: файловые операции, undo
src/fcsearch        поиск и индекс SQLite FTS5 + USN
src/fcui            Qt Widgets UI: окна, панели, диалоги, вьюверы, Lua
third_party         вендоренные библиотеки (см. docs/third_party.md)
tests               unit, bench, fuzz, fixtures
docs                документация (русский + английские зеркала)
scripts             build.ps1, tidy.ps1, fuzz.ps1
packaging           portable-сборка
```
