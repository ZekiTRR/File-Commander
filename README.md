# FileCommander

Быстрый нативный файловый менеджер для Windows: C++23, Qt 6 Widgets, MSVC.

## Требования

- Windows 10/11 x64
- Visual Studio 2022 (MSVC v143+)
- Qt 6.12+ для MSVC (`E:\Qt\6.12.0\msvc2022_64`)
- CMake >= 3.30, Ninja (`E:\Qt\Tools\Ninja`)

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
  fccore/   базовые типы: Entry, DirectorySnapshot, PathUtils, NaturalCompare,
            CancelToken, настройки, планировщик задач
  fcwin/    Win32/Shell-интеграция: перечисление каталогов, операции, иконки
  fcui/     Qt Widgets: модель таблицы, делегат, панель, главное окно
apps/
  filecommander/  исполняемый файл
tests/
  unit/           юнит- и интеграционные тесты (Qt Test)
```

## Документация

- `docs/ARCHITECTURE.md` — архитектура и правила проекта
- `docs/third_party.md` — происхождение идей и заимствований
