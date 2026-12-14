# FileCommander

Быстрый нативный файловый менеджер для Windows: C++23, Qt 6 Widgets, MSVC.

## Документация

- [docs/README.md](docs/README.md) — индекс документации (русский).
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — архитектура и модули · [English](docs/en/ARCHITECTURE.md).
- [docs/COMMANDS.md](docs/COMMANDS.md) — команды, кнопки, горячие клавиши и скрипты · [English](docs/en/COMMANDS.md).
- [docs/STATUS.md](docs/STATUS.md) — текущий статус и ограничения · [English](docs/en/STATUS.md).
- [docs/PLUGIN_SDK.md](docs/PLUGIN_SDK.md) — плагины WDX/WLX/WCX/WFX.
- [docs/third_party.md](docs/third_party.md) — вендоренные библиотеки и лицензии.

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
```

Скрипт импортирует окружение `vcvars64`, добавляет `Qt\bin` в `PATH` и
выполняет `cmake --preset`, `cmake --build`, `ctest`.

Пресеты: `msvc-debug`, `msvc-release` (LTO), `msvc-ci` (`/WX`), `msvc-asan`.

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
