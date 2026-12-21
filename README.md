# FileCommander

[![Release](https://img.shields.io/github/v/release/ZekiTRR/File-Commander?label=release)](https://github.com/ZekiTRR/File-Commander/releases)
![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-0078D6)
![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C)
![Qt](https://img.shields.io/badge/Qt-6.6%2B-41CD52)
![Tests](https://img.shields.io/badge/tests-21%2F21-brightgreen)

Быстрый нативный файловый менеджер для Windows на C++23 и Qt 6 Widgets: две (или четыре) панели, вкладки, архивы и виртуальные файловые системы, встроенные просмотрщик, поиск и плагины.

## Скриншоты

![Главное окно FileCommander: две панели, вкладки и быстрый доступ](screenshots/main-window.png)

*Две панели, вкладки и быстрый доступ.*

| ![Четыре панели в одном окне](screenshots/four-panels.png) | ![Колонки Миллера в режиме OneCommander](screenshots/column-mode.png) |
| :---: | :---: |
| Четыре панели в одном окне | Колонки Миллера в режиме OneCommander |

## Возможности

- **Две и четыре панели** в одном окне, вкладки в каждой панели, дерево каталогов и режим колонок Миллера.
- **Файловые операции**: копирование, перемещение, удаление в корзину и мимо неё, переименование (в том числе групповое), очередь операций, отмена и повтор (undo/redo).
- **Архивы**: ZIP, 7z, RAR, TAR, GZ, CAB, ISO и другие — просмотр и распаковка прямо в панели, плагины-упаковщики WCX и внешние архиваторы.
- **Виртуальные файловые системы**: FTP, FTPS, WebDAV, SFTP, содержимое архивов и WFX-плагины.
- **Просмотр и поиск**: встроенный просмотрщик с подсветкой синтаксиса (Lexilla/Scintilla), быстрый просмотр, поиск по маске и регулярным выражениям, индекс файлов.
- **Настройка под себя**: плагины WDX/WLX/WCX/WFX, цветовые схемы Total Commander, наборы иконок (`.icl`/`.dll`), настраиваемые панели инструментов и встроенный терминал.
- **Дополнительно**: git-история и статус, передача по локальной сети, синхронизация каталогов, анализ диска и монитор системы в заголовке окна.

## Быстрый старт

1. Скачайте `FileCommander-<версия>-portable.zip` (например, `FileCommander-1.2.0-portable.zip`) со [страницы релизов](https://github.com/ZekiTRR/File-Commander/releases).
2. Распакуйте архив в доступную для записи папку (не в `Program Files`).
3. Запустите `filecommander.exe`. Рядом с ним лежит `FileCommander.ini`: его наличие включает portable-режим, в котором настройки и все данные (индекс, история операций) хранятся в этой же папке.

## Сборка из исходников

Требования: Windows 10/11 x64, Visual Studio 2022/2026 (MSVC v143+), Qt 6.6+ для MSVC, CMake ≥ 3.30, Ninja. Пресеты указывают локальный путь `E:\Qt\6.12.0\msvc2022_64` — поправьте `CMAKE_PREFIX_PATH` под свою установку.

```powershell
# из корня репозитория
.\scripts\build.ps1 -Preset msvc-release                        # только приложение
.\scripts\build.ps1 -Preset msvc-release -Test                  # сборка и все тесты
.\scripts\build.ps1 -Preset msvc-release -TestName panelwidget  # один тест
```

Пресеты: `msvc-debug`, `msvc-relwithdebinfo`, `msvc-release`, `msvc-release-lto`, `msvc-ci`, `msvc-asan`.
Скрипт импортирует окружение `vcvars64`, добавляет Qt в `PATH` и при `-Test`/`-TestName` запускает `ctest`.

## Тесты

```powershell
ctest --preset msvc-release                                         # все тесты
ctest --preset msvc-release -LE "slow|external" --output-on-failure # без медленных и внешних
```

Набор — 21 тест; на пресете `msvc-release` проходят все (21/21).

## Структура

- `apps/filecommander` — исполняемый файл, ресурс `.rc` с иконкой приложения.
- `src/fc*` — ядро и интерфейс: `fccore`, `fcwin`, `fcops`, `fpfs`, `fcsearch`, `fcui`.
- `third_party` — вендорные зависимости: Scintilla, Lexilla 5.6.0 (`lexilla560`), Lua, libarchive, libssh2, miniz, zlib, bzip2, xz.
- `icons` — `packs/` (.icl-паки), `Miranda/` (.dll), `app/`, `ui/`, `tcicons/` (встроенные в exe ресурсы).
- `screenshots` — скриншоты для README.
- `scripts` — вспомогательные скрипты: `build.ps1`, `build_tc_icon_pack.py`, `fuzz.ps1`, `tidy.ps1`.

## Примечания

- Лицензия проекта пока не выбрана.
- RAR требует внешнюю `unrar64.dll` рядом с `filecommander.exe`; AES- и многотомные 7z — внешний `7z.exe`.
- Переводов интерфейса нет.
