# Third-party provenance

Проект вдохновлён архитектурой и UX существующих файловых менеджеров.
Код копируется только из источников с совместимой лицензией и с явной
пометкой в месте заимствования.

Лицензия проекта: **не выбрана (открытый пункт)** — файла `LICENSE` в корне репозитория пока нет.

## Вендоренные библиотеки (`third_party/`)

| Библиотека | Каталог | Версия в дереве | Лицензия (по файлу в дереве) | Где используется |
|---|---|---|---|---|
| zlib | `third_party/zlib` | `ZLIB_VERSION "1.4.0.1-motley"` (`zlib.h`) | zlib License, текст — `LICENSE` (© 1995–2026 Jean-loup Gailly и Mark Adler) | `fpfs`: статическая `zlib_static` для libarchive (deflate, в т.ч. шифрованный ZIP) |
| XZ Utils / liblzma | `third_party/xz` | 5.8.5 (`src/liblzma/api/lzma/version.h`) | liblzma — 0BSD (сводка в `COPYING` пакета; в пакете также есть GPL/LGPL-части инструментов и тестов, которые не собираются — в `src/fpfs/CMakeLists.txt` все `XZ_TOOL_*` выключены) | `fpfs`: xz/lzma-фильтры libarchive |
| bzip2 | `third_party/bzip2` | CMake проекта в дереве объявляет 1.1.0; фактически собирается с `BZ_VERSION 1.0.8` (`src/fpfs/CMakeLists.txt` генерирует `bz_version.h`) | лицензия bzip2 по тексту `COPYING` (© 1996–2010 Julian R. Seward; BSD-подобные условия с запретом использовать имя автора для рекламы) | `fpfs`: bz2-фильтр libarchive |
| libarchive | `third_party/libarchive` | 3.9.0 (`build/version` = `3009000`) | основной текст — BSD (2 условия) в `COPYING`; там же перечислены исключения: 3-clause UC Regents для compress-фильтров и `mtree.5`, public domain для `archive_parse_date.c`, тройное лицензирование CC0/OpenSSL/Apache-2.0 для blake2-файлов; у build-файлов условия разные | `fpfs`: чтение 7z/XZ/BZIP2 и шифрованного ZIP, создание 7Z |
| libssh2 | `third_party/libssh2` | 1.11.2_DEV (`LIBSSH2_VERSION` в `libssh2.h`) | BSD (3 условия), текст — `COPYING` | `fcwin`: SFTP, собирается статически с бэкендом WinCNG |
| Lua | `third_party/lua` | 5.4.7 (см. `README.md` каталога; mains `lua.c`/`luac.c`/`print.c` исключены) | MIT-style: footer в `src/lua.h` (Copyright © 1994–2024 Lua.org, PUC-Rio) | `fcui`: `LuaScriptEngine`, статическая цель `fclua` |
| miniz | `third_party/miniz` | 3.1.2 (`miniz.h`) | public domain: заголовок `miniz.h` ссылается на Unlicense-заявление в конце `miniz.c`; в заголовках сплит-файлов (`miniz_tdef.c` и др.) также приведены MIT-подобные уведомления (RAD Game Tools/Valve, Rich Geldreich) | `fpfs`: ZIP (чтение/запись/добавление), GZIP inflate |

Отдельных LICENSE-файлов у miniz в каталоге нет — условия живут в
комментариях самих исходников (см. строки выше), у остальных библиотек
тексты лежат в их каталогах (`LICENSE`/`COPYING`).

## Внешние зависимости (не вендорятся)

| Компонент | Как подключается | Лицензия / статус |
|---|---|---|
| `unrar64.dll` / `unrar.dll` (UnRAR) | Динамическая загрузка в `src/fpfs/src/RarBackend.cpp`: рядом с exe, затем PATH, либо путь из Settings (`archives/unrarPath`). Нужна только для RAR; проект DLL не поставляет — пользователь кладёт её сам (см. `packaging/portable/README.md`) | Проприетарная UnRAR (RarLab); в дереве отсутствует |
| `7z.exe` (7-Zip) | Внешний процесс в `SevenZipBackend.cpp`: поиск на PATH, в `Program Files\7-Zip` и scoop shim; нужна для AES-шифрованных и мультитомных 7z | Внешний инструмент, устанавливается отдельно; не вендорится |
| Пользовательские внешние архиваторы | MultiArc-стиля определения из Settings (`archives/externalArchiversV1`), `ExternalArchiverBackend` | Произвольные команды пользователя |
| Qt 6 | `find_package(Qt6 6.6 …)` в корневом CMake; собирается с `windeployqt --no-translations` | LGPL-3.0 / коммерческая |
| Ninja, MSVC STL | Сборка и рантайм компилятора | Apache-2.0; MIT-подобная (Microsoft) |
| Системные DLL Windows | `cabinet.dll` (FDI/CAB), `shell32`, `bcrypt`, `winhttp` и др. (линковка `fcwin`/`fpfs`) | Системные компоненты Windows |

## Подсветка синтаксиса (Ctrl+Q и F3)

Проект статически связывает Lexilla 5.6.0, собранную с заголовками Scintilla 5.6.0.
Ссылки на [официальные архивы и их SHA-256](../third_party/scintilla/README.md).
Оба компонента распространяются по [общей лицензии](../third_party/scintilla/License.txt)
(© 1998–2021 Neil Hodgson). В portable-сборке её текст находится в `licenses/Lexilla-Scintilla.txt`.

## Заимствования из кода

Зафиксировано по комментариям в самом коде (место указано в комментарии):

| Место | Что | Источник по комментарию |
|---|---|---|
| `src/fcui/include/fcui/GitGraphLayout.h`, `src/fcui/src/GitGraphLayout.cpp` | Назначение «дорожек» (lane assignment) в git-графе | «adapted from gitcraft (MIT/Apache-2.0)», https://github.com/Vancete/gitcraft (`src/graph.rs`) |
| `src/fcui/include/fcui/MultiRenameEngine.h` | Чистое вычисление multi-rename (FreshText pipeline: маски → join → find&replace → кейс-стили → валидация) | «ported from Double Commander's TfrmMultiRename» |
| `src/fcui/src/PanelWidget.cpp` + `src/fcui/resources/sort-ascending.png`, `sort-descending.png` | Стрелки направления сортировки | «taken from Double Commander's theme (view-sort-ascending / view-sort-descending, 32px with 2x pixel ratio)» |
| `src/fcui/include/fcui/ToolbarTcBar.h` | Экспорт/импорт тулбаров TC `.BAR`: таблица эквивалентностей `cm_*`, «mirroring Double Commander» для восстановления id | Поведенческая/форматная совместимость с Total/Double Commander по комментариям в файле |
| `src/fpfs/src/RarBackend.cpp` | Структуры и константы ABI UnRAR | «Minimal mirror of unrar's dll.hpp structures and constants» (свои структуры намеренно не меньше оригинальных) |

## Изученные проекты (идеи и UX, не код)

| Проект | Лицензия | Что берём |
|---|---|---|
| Arke | AGPL-3.0 | идеи: NTFS USN/MFT-индексатор, превью форматов, timeline, thumb cache, WPD/MTP |
| rustyfiles | MIT | идеи: shell-интеграция, fast copy/delete/recycle, disk usage, дубликаты, Git-статус, Everything-мост |
| Open Samandarin | GPL-2.0 | идеи: движок файловых операций source→target, plugin SDK с capability-интерфейсами, семейство архивных плагинов, UAC broker |
| Double Commander | GPL-2.0 | идеи: VFS «filesources», операции в потоках, архив как папка, flat view, search results (кодовые заимствования — только перечисленные выше с пометками в комментариях) |
| Total Commander | проприетарный | только UX-идеи: двухпанельность, F3–F8, quick filter, branch view, multi-rename, sync dirs |
