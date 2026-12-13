# Архитектура

Фактическая структура по `CMakeLists.txt` в корне и в `src/*`. Модулей
`fcapp` и `fcthumb` не существует: роль Qt-шелла выполняют
`fcui::MainWindow` и `apps/filecommander/main.cpp`, а иконки/миниатюры
живёт внутри `fcui` (`IconService`).

```
apps/filecommander  main(): QApplication, AUMID, crash dump, Settings,
                      ThemeManager, single-instance (QLocalServer),
                      опциональный QTranslator (<exe>/translations)
        │
fcui                MainWindow, PanelWidget/PanelTabs, FileTableModel,
                    FileItemDelegate, DirectoryTree*, диалоги и вьюверы,
                    IconService, LuaScriptEngine, Toolbar*, Git*
        ├───────────────────────────────┐
fcops               Operation/OperationQueue (копия/перенос/удаление/…
                    undo-журнал, очередь на QThreadPool, snapshot+JSONL)
fcsearch            SearchQuery, SearchEngine (живой обход),
                    FileIndex (SQLite FTS5, инкремент по USN-журналу)
        ├───────────────┬───────────────┐
fpfs                 fcwin
архивы: ZIP/TAR/GZ/  Win32/Shell + VFS: DirectoryReader, FileOps,
ISO/CAB/RAR/7Z/XZ/   ShellIcons/ShellContextMenu, DirectoryChangeWatcher,
BZIP2, внешние       VfsProvider (WebDAV/FTP/SFTP/MTP/Registry)
архиваторы,          + DPAPI-хранилище учётных данных
archive://-пути
        └───────────────┬───────────────┘
fccore                Entry, DirectorySnapshot (UTF-16 arena),
                      PathUtils, NaturalCompare, CancelToken, Settings

third_party (вендорено, собирается статически в fpfs/fcwin/fcui):
miniz, libarchive (+zlib/xz/bzip2), libssh2, lua — см. docs/third_party.md
```

## Модули

| Модуль | Что внутри | Линкуется с |
|---|---|---|
| `fccore` | `Entry` (≤64 байт, имя — ссылка в арену), `DirectorySnapshot` (неизменяемый снимок, плоская UTF-16 арена имён), `PathUtils`, `NaturalCompare`, `CancelToken`/`CancelSource`, `Settings` (INI: Default/именованные профили, portable-режим) | Qt Core |
| `fcwin` | `DirectoryReader` (`FindFirstFileExW`), `FileOps` (`CopyFile2`, `MoveFileWithProgressW`, Корзина через `IFileOperation`), Shell-интеграция (`ShellIcons`, `ShellContextMenu`, `ShellActions`, `ShellShortcut`, `ShellProperties`), `DirectoryChangeWatcher`, `VolumeWatcher`, `Hash`, `WicImage`, `PeInspector`, `UsnJournal`, `CrashDump`, `JumpList`, `FileLocks`, `WdxHost`, `LinkCreator`, `SignatureVerifier` и др. VFS: интерфейс `VfsProvider` + провайдеры WebDAV/FTP/SFTP/MTP/Registry и кэш/DPAPI-хранилище учётных данных | fccore, Qt Core/Gui, win32-библиотеки, приватно vendored libssh2 |
| `fpfs` | Только архивы (не общий VFS и не реестр провайдеров): `ArchiveProvider` (open/list/read/extract/verify/create/repack), `ArchivePath` (`archive://<файл>/<внутр. путь>`). Бэкенды: ZIP/TAR — свои парсеры и писатели (miniz), GZIP — miniz inflate, ISO9660 — свой парсер, CAB — Windows FDI (`cabinet.dll`), RAR — динамически загружаемый `unrar64.dll`/`unrar.dll`, 7Z/XZ/BZIP2 и шифрованный ZIP — vendored libarchive, AES-/мультитомный 7Z — внешний `7z.exe`, плюс пользовательские MultiArc-стиля внешние архиваторы (`archives/externalArchiversV1`) | fccore, Qt Core, `cabinet`; приватно vendored libarchive (+zlib/xz/bzip2) и miniz |
| `fcops` | `Operation`: Copy/Move/Delete/Recycle/CreateDirectory/Wipe/Split/Combine/Extract/SetAttributes, политики конфликтов, undo-журнал, VFS-передача целых файлов; `OperationQueue`: ограниченный `QThreadPool`, приоритеты, пауза/отмена, redo, persisted snapshot очереди и JSONL-история | fccore, fcwin, fpfs, Qt Core/Concurrent |
| `fcsearch` | `SearchQuery` (маска/регулярка имени, размер, даты, атрибуты, содержимое/hex, дубликаты по SHA-256, хэш, сигнатура, поиск внутри архивов, предикаты метаданных), `SearchEngine` (один живой поиск за раз на глобальном пуле, батчи `matchesFound`, синхронный `runSearchSync`), `FileIndex` (SQLite FTS5 по дереву, инкрементальный USN-проход с фолбэком на полный обход, `query()` с воркера) | fccore, fcwin, fpfs, Qt Core/Concurrent, приватно Qt Sql |
| `fcui` | Widgets-only UI: `MainWindow`, панели/вкладки, своя таблица и дерево, диалоги (сравнение, переименование, хэши, синхронизация, диск/дерево, настройки, Git-история, инструменты разработчика и т.д.), вьюверы (`ViewerWindow`, `HexEditorView`, `ImageViewerWidget`, `PreviewPane`), `IconService` (асинхронные иконки/миниатюры), `LuaScriptEngine`, тулбары (TC/DC `.BAR`), `ThemeManager`, `TerminalWidget` | fccore, fcwin, fcops, fcsearch, fpfs, Qt Widgets/Concurrent, приватно Qt Xml и vendored Lua (`fclua`) |
| `apps/filecommander` | `main.cpp`, иконка и ресурсы, GUI-подсистема, деплой Qt-рантайма (`windeployqt --no-translations`) | fcui, Qt Network |

Направленность зависимостей: нижние библиотеки не знают про `fcui`;
`fcops`/`fcsearch` стоят над `fcwin`+`fpfs` (VFS-передачи в операциях,
поиск внутри архивов), а Widgets используются только в `fcui` и приложении
(`fcwin` линкует Qt Gui ради `QImage`/иконок, но не Widgets).

Опциональный i18n: `translations/*.ts` (если появятся) корневой CMake
компилирует через `qt_add_translations` в `<exe>/translations/*.qm`,
`main.cpp` грузит каталог по `QLocale::system()`. Подробно —
`translations/README.md`.

## Обязательные правила проекта

Статус на момент написания сверен с кодом; «частично» означает, что
правило соблюдается не везде или реализовано иным механизмом.

| # | Правило | Статус |
|---|---|---|
| 1 | **Qt Widgets only.** Никакого QML/Qt Quick в линковке. | Выполняется: компоненты Qt — Core/Gui/Widgets/Concurrent/Sql/Test/Network/Xml (+ опционально LinguistTools только для `lrelease`); Quick/Qml нигде не линкуются. |
| 2 | **Никаких `QFileSystemModel` и `QSortFilterProxyModel`.** Своя `QAbstractTableModel` поверх `std::vector<Entry>`; сортировка/фильтр — перестановка индексов. | Выполняется: `FileTableModel` над `DirectorySnapshot`, `m_order` — `std::vector<std::uint32_t>`; при группировке `m_displayRows` разворачивает порядок заголовками групп. Упоминание proxy в коде — только комментарий, что он намеренно не используется. |
| 3 | **Жёсткая виртуализация таблицы.** Фиксированная высота строк, без word-wrap, без `setIndexWidget()`; вся отрисовка в делегате через QPainter. | Выполняется: `setIndexWidget` в `src` не встречается, отрисовка — `FileItemDelegate`. |
| 4 | **UTF-16 сквозь весь код.** `QString` для путей; WinAPI только W-версии; никаких UTF-8 раундтрипов в горячих путях. | Выполняется для локальной ФС (пути — `QString`, вызовы WinAPI — только W). Сетевые VFS-провайдеры (FTP/SFTP/WebDAV) кодируют имена по своим протоколам — это не горячий локальный путь. |
| 5 | **Асинхронные иконки.** Воркеры отдают `QImage`, GUI-поток конвертирует в `QPixmap`; кэш по расширению/системному индексу иконки; индивидуальная загрузка только для .exe/.ico/.dll/.lnk. | Выполняется: `IconService` — асинхронные master/smaller-pixmap кэши на `QCache`, per-file иконки ровно для exe/dll/ico/lnk, миниатюры через `thumbnailFor`. |
| 6 | **Батчинг `dataChanged`.** Воркеры копят изменения, UI раз в 16–30 мс делает один emit на диапазон. | Выполняется: `FileTableModel` копит pending-changes и сбрасывает одним `dataChanged` по таймеру 20 мс. |
| 7 | **`QAbstractNativeEventFilter`** для shell-меню (WM_INITMENUPOPUP, WM_DRAWITEM, WM_MEASUREITEM, WM_MENUCHAR) и WM_DEVICECHANGE. | Частично, другим механизмом: `VolumeWatcher` — именно `QAbstractNativeEventFilter` (WM_DEVICECHANGE); shell-меню (`ShellContextMenu`) обрабатывает те же WM_* через сабклассинг окна/`nativeEvent` — комментарий в коде фиксирует, что штатный framework-hook оказался ненадёжен. |
| 8 | **Худой Qt + LTO.** Только нужные модули; `/GL /LTCG` в Release. | Выполняется: модули перечислены в корневом `find_package(Qt6 6.6 …)`; LTO включается через IPO в Release при `FC_ENABLE_LTO=ON` (по умолчанию) и поддержке компилятора. |
| 9 | **UI-поток никогда не делает I/O.** Планировщик задач с приоритетами и токенами отмены. | Провозглашено, в основном соблюдается: горячие пути (панели, операции, поиск, иконки, индекс) работают на воркерах с `CancelToken`; правило не enforced механически, и часть диалогов/утилит выполняет небольшие синхронные операции (например чтение целиком в `HexEditorView::loadFile`). |
| 10 | **CppCoreGuidelines.** RAII, без владеющих сырых указателей, `std::expected` для ошибок, `gsl::span`; clang-tidy с `cppcoreguidelines-*` в CI. | Настроено: `.clang-tidy` включает `cppcoreguidelines-*`, `bugprone-*`, `performance-*`, `modernize-*`, `readability-*` с явным списком исключений; `WarningsAsErrors` в конфиге пуст. Запуск — `scripts/tidy.ps1` (не часть обычной сборки). |
| 11 | **Арены строк и разделяемые снимки каталогов.** | Выполняется: `DirectorySnapshot` хранит имена в одной плоской `std::vector<char16_t>`-арене, `Entry` ссылается на неё смещение+длина; снимок раздаётся как `shared_ptr<const …>`. |
| 12 | **Каждая оптимизация подтверждается бенчмарком.** | Частично: бенчмарк-харнесс есть (`tests/bench/bench_filetable.cpp`), но не на каждое изменение; правило остаётся требованием к новым оптимизациям горячих путей. |
| 13 | **Zero-copy в `data()`:** `QString::fromRawData` поверх арены иммутабельного снимка. | Выполняется для имени: `FileTableModel::data()` собирает `QString::fromRawData` из арены снимка. |
| 14 | **Свой быстрый natural-sort компаратор.** `StrCmpLogicalW` и `QCollator` в горячих путях запрещены. | Выполняется: `fccore::NaturalCompare`; `StrCmpLogicalW`/`QCollator` в `src` не используются. |
| 15 | **clang-tidy не трогает сгенерированное** (moc/qrc/uic). | Выполняется организационно: `scripts/tidy.ps1` гоняет tidy только по first-party исходникам из корневой `.clang-tidy` (сгенерированное исключено там же по комментарию). |
| 16 | **`IFileOperation` только для Корзины.** Копирование/перемещение — `CopyFile2`/`MoveFileWithProgressW` со своим прогрессом. | Выполняется: оба `IFileOperation` в `fcwin/FileOps.cpp` — отправка в Корзину и восстановление из неё; копирование — `CopyFile2`, перемещение — `MoveFileWithProgressW`. |
| 17 | **HiDPI:** иконки грузятся в `qRound(16 * dpr)`, `pixmap.setDevicePixelRatio(dpr)`, dpr входит в ключ кэша. | Выполняется: `IconService`/`FileItemDelegate` считают `qRound(logicalSize * dpr)`, ставят `setDevicePixelRatio` и прокидывают dpr в запросы иконок/миниатюр. |
