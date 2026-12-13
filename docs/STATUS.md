# Статус блоков B1–B10

Статусы сверены с кодом и коммитами ветки `feat/fc-complete-b1-b10`
(волна 1: `e17e76c` B1/B3, `34aa93b` B4/B5/B6/B7a, `f58dec9` B2/B3/B8/B10;
волна 2: `022d673` B2/B5/B7, `72339ae` B7 UI; волна 3: `38fd755` B7
plugins/LAN/SMB/WSL/vault, `06b7e63` B7/B9/B10, `48129e1` vault UI,
`9d776b5` PDF-page removal + exe-side unrar/7z; затем мердж ветки
`fix/context-menu` (shell context menu round 2 + Disk Analyzer WinDirStat,
база та же `5631a39`) — portable-аудит подтвердил: файловых данных вне
каталога exe нет, лог shell-меню остался в `<exe>/temp`.

- **Сделано** — реализовано в ветке и покрыто существующими тестами/кодом.
- **Частично** — основная часть реализована, но есть задокументированный
  остаток (см. примечания и раздел «Честные остатки» ниже).
- **Не сделано** — в таблице нет полностью невыполненных блоков; отдельные
  невыполненные подпункты честно вынесены в «Честные остатки».

| Блок | Тема | Статус | Что фактически сделано / остаток |
|---|---|---|---|
| B1 | Ядро: exe-local Settings, Unicode natural sort, CP437 | Сделано | `Settings` хранит данные рядом с exe (portable-режим, профили); `NaturalCompare` — свой Unicode-совместимый компаратор без `StrCmpLogicalW`/`QCollator` в горячих путях; CP437-декодирование имён в архивах (`fpfs/ArchiveUtils`). Покрыто `tst_naturalcompare`, `tst_pathutils`. |
| B2 | Производительность UI и передач: батчинг модели, потоковые передачи | Сделано | `FileTableModel` копит изменения и сбрасывает одним `dataChanged` (~20 мс); операции копирования стримятся чанками (`readRange`/`forEachChunk` в `VfsProvider`, native ranges у FTP/WebDAV), с rate-limit, resume-журналом и scan-ahead расчётом размера. Остаток: у провайдеров без seekable-бэкенда `readRange` по умолчанию грузит файл через `readFile` и режет на месте (задокументировано в `VfsProvider.h`). |
| B3 | Целостность навигации и обхода: транзакционная навигация, junction-safe traversal | Сделано | Неудачная навигация панели откатывается (путь, история и листинг остаются согласованными); обход каталогов и удаление не следуют за junction/symlink-целями; `..`-сегменты отклоняются локальными провайдерами (SMB/WSL/Libraries/MTP/Registry), у сетевых FTP/WebDAV/SFTP путь уходит серверу как есть. Покрыто `tst_panelwidget::failedNavigationRollsBack`, `tst_fcwin::deletePathDoesNotFollowJunction`. |
| B4 | Безопасные VFS и учётные данные | Частично | DPAPI-хранилище Windows Credential Manager + per-process кэш; SFTP host keys — trust-on-first-use (`known_hosts.sftp` рядом с exe); `MasterPasswordStore` — AES-256-GCM vault под PBKDF2-HMAC-SHA256 (600k), без plaintext-fallback, подключён к UI (секция в Settings: set/unlock/lock/change password; `VfsCredentialsDialog` читает/пишет vault при разблокированном store; разблокировка при старте по `vault/enabled`), roundtrip/wrong-password/lock/changePassword покрыты тестом (`tst_fcwin::masterPasswordStoreRoundtrip`). Остаток: SMB идёт через текущую Windows-сессию (провайдер сознательно не запрашивает учётные данные — нужен заранее подключённый ресурс/`net use`/CredMan), LAN-доступ может блокироваться файрволом (см. ниже). |
| B5 | Стриминг в архивах и VFS: ranges, потоковое чтение/запись архивов | Сделано | Единый контракт `readFile(maxBytes)`/`readRange`/`forEachChunk`; потоковое чтение — через бэкенды ZIP/TAR/GZ/ISO/CAB/7Z/XZ/BZIP2, а редактирование (rewrite add/delete/rename) поддержано только для ZIP/TAR/TAR.GZ/7Z и внешних MultiArc с add-командой, архивы открываются в панелях как папки (`archive://`). Остаток по RAR — см. «Честные остатки» (внешняя DLL). |
| B6 | Архивы и индекс: бэкенды, создание/переупаковка, ошибки индекса | Частично | Собственные парсеры ZIP/TAR/GZ/ISO и писатели только для ZIP/TAR/TAR.GZ/7Z (miniz/libarchive), CAB через Windows FDI, 7Z/XZ/BZIP2 и шифрованный ZIP через vendored libarchive, внешние MultiArc-архиваторы и `7z.exe` для AES-/мультитомных 7z; `FileIndex` (SQLite FTS5 + USN) с обработкой ошибок и живым обновлением по watcher'у. Остаток: RAR — только внешняя `unrar64.dll` (см. ниже); мультитомный/AES 7z требует внешнего `7z.exe`. |
| B7 | UI: редактирование архивов в панелях, командная строка, вкладки, терминал и Lua, Git-операции, плагины, LAN | Частично | Archive editing в панелях; `CommandLineBar` под панелями (`%f/%p/%t/%d/%a/%%`, квотирование, active-panel semantics — покрыто тестами волны 2); tab pin/lock/prefix/duplicate/detach-with-state и persisted tab states; встроенный терминал на ConPTY (cwd-трекинг, `startInDirectory`); Lua-контекст панелей (`DC.*`, `SysUtils.*`); Git-операции сервиса (fetch/pull/push/checkout с отменой) и статус-бар; плагины WDX (подключены в multi-rename) и WLX (подключены в `ViewerWindow`, x64-only, `PluginManager` в `fcwin`, настройки — только exe-local INI); LAN-передача (`fcwin::LanTransfer` + диалог в Tools: UDP-discovery, TCP, 6-значный код до передачи байтов, SHA-256 пост-проверка); shell context menu round 2 (fake browser site, ShellNew-шаблоны, invokeFailed в статус-баре), Disk Analyzer в стиле WinDirStat (параллельный скан без следования за junction, легенда расширений, cleanup-действия), сохранение выделения после watcher-reload — всё из `fix/context-menu`, смержено без потери archive-edit и exe/temp-лога. Остатки: elevated-терминал внутри ConPTY невозможен (ниже); WCX/WFX — только probe без рантайм-хоста; конвертер и LAN-ядро без автотестов передачи по сети (нужен живой LAN/файрвол-разрешение). |
| B8 | Предпросмотр и вьюверы | Частично | Асинхронный preview pane (воркер в `PreviewPane`, кэш миниатюр — в `ImageDecodeService`), мёртвый `HexView` удалён, остался ограниченный по размеру `HexEditorView` (кап 512 МиБ, тест `hexEditorRejectsOversizedFile`); image viewer с zoom/rotate/edit. Выделенного PDF-просмотрщика нет по решению пользователя: PDF открывается как raw bytes на Text/Hex (read-only), а рендер возможен только через настроенный WLX-плагин. Медиа (video/audio) — stub-страница с метаданными без встроенного плеера. Конвертер изображений — диалог в Tools (PNG/JPEG/BMP/WebP/TIFF по возможностям сборки, без молчаливой перезаписи). Остаток: MF-воспроизведение — отдельный эпик. |
| B9 | Качество: тесты, CI, доступность (волна 2) | Частично | Добавлены тесты: `MasterPasswordStore` roundtrip на временном vault-пути + wrong password + lock, публичный контракт VFS-схем (`vfsSchemeOf` для smb/wsl/libraries/ftps и др., `splitVfsPath`, authority-парсинг SMB/WSL через `server()`/`distro()` — чистых публичных функций path<->UNC в провайдерах нет), `CommandLineBar::expandCommand` (все плейсхолдеры, квотирование с пробелами, `setActiveIsLeft(false)`). В `tests/unit/CMakeLists.txt` убран захардкоженный `E:/Qt/...` — каталог Qt берётся из `Qt6_DIR`, найденного корневым `find_package`. Новый `.github/workflows/quality.yml`: job clang-tidy (`scripts/tidy.ps1` + compile database пресета msvc-ci) и job ASan fuzz-корпуса (msvc-asan + `FC_BUILD_FUZZ=ON`, каждый файл корпуса — отдельный процесс с таймаутом). Доступность: точечно `setAccessibleName`/`setAccessibleDescription` в диалогах Settings/NetworkConnect/VfsCredentials/Conflict/Archive/MultiRename/Find (без изменения логики; MainWindow/PanelWidget/FileTableModel ведёт параллельный агент). Остатки: сборку/тесты этого блока по принятой схеме прогоняет главный агент; в `.clang-tidy` по-прежнему пустой `WarningsAsErrors`, поэтому tidy-job падает только на ошибках tidy, а не на находках; fuzz-job прогоняет только seed-корпус (детерминированная smoke-проверка), а не непрерывный фаззинг; доступность добавлена точечно, полного аудита скринридером не проводилось. |
| B10 | Документация и i18n | Частично | Есть `README.md`, `docs/ARCHITECTURE.md`, `docs/third_party.md`, `translations/README.md`; корневой CMake компилирует `translations/*.ts` → `.qm` рядом с exe при их наличии, `main.cpp` грузит каталог приложения по системной локали. Не сделано (честно): **LICENSE проекта не выбран** — корневого файла `LICENSE` нет, пункт открыт в `docs/third_party.md`; **полные переводы `.ts` не созданы** — в репозитории ни одного `.ts`, только каркас и инструкция, без `.qm` показываются исходные строки; каталоги Qt (`qt_<locale>.qm`) не поставляются (`windeployqt --no-translations`), выбора языка в UI нет. |

## Честные остатки

- **LICENSE не выбран.** Корневого `LICENSE` в репозитории нет; это открытый
  пункт (`docs/third_party.md`: «Лицензия проекта: не выбрана»). Файлы лицензий
  в `third_party/` относятся только к вендоренным библиотекам и лицензию
  проекта не заменяют.
- **Полные переводы `.ts` не созданы.** `translations/` содержит только
  `README.md` с инструкцией. Механика `.ts` → `.qm` → `QTranslator` готова и
  инертна при отсутствии файлов; переводов UI и настроек языка пока нет.
- **Elevated-терминал внутри ConPTY невозможен.** Из unelevated-процесса
  нельзя поднять только shell внутри уже созданной псевдоконсоли:
  `TerminalWidget` честно стартует сессию без повышения
  (`m_adminEffective == false`, см. комментарий в `TerminalWidget.cpp`).
  Повышенный shell доступен только как отдельное окно через `runas`
  (`launchElevatedShell`) либо если само приложение уже запущено от
  администратора.
- **RAR — только внешняя DLL.** `RarBackend` динамически грузит
  `unrar64.dll`/`unrar.dll` (рядом с exe, затем PATH, либо путь из Settings);
  проект DLL не поставляет. Без неё RAR-операции возвращают явную ошибку
  «unrar64.dll not found», а не молчаливый успех.
- **Сеть может блокироваться файрволом.** SMB/WSL делегируют в локальную ФС
  по UNC, FTP/FTPS/WebDAV/SFTP — в сетевой стек ОС; провайдеры не обходят
  файрвол/VPN/политики сервера: закрытый порт, недоступный сервер или
  отсутствующие в Windows-сессии учётные данные дадут обычную сетевую ошибку.
  Отдельно — `LanTransfer` сам слушает UDP 47831/TCP 47832 и файрвол может
  потребовать разрешения. У SMB/WSL нет прикладного отменяемого таймаута —
  операции синхронны на рабочих потоках и ограничены таймаутами ОС.
- **LAN-протокол открыт.** `LanTransfer` идёт открытым TCP с 6-значным
  человеческим кодом подтверждения: пассивный наблюдатель в LAN видит файлы,
  SHA-256 защищает от порчи/обрыва, но не от активной подмены. Шифрования
  (TLS/QUIC) и аутентификации устройств нет — только своя доверенная сеть.
- **Медиа-плеер — эпик.** Видео/аудио показывают stub с метаданными;
  MF-воспроизведение не реализовано (см. B8). Выделенный PDF-просмотрщик
  сознательно убран по решению пользователя: PDF — raw bytes на Text/Hex
  либо WLX-плагин. RAR требует `unrar64.dll` рядом с exe (или
  `archives/unrarPath`/PATH), проекту не поставляется; `7z.exe` ищется
  сначала рядом с exe, затем установленный (PATH/Program Files).
  Мастер-пароль подключён к UI, но приоритет источников credentials:
  Credential Manager → per-process кэш → vault → диалог, поэтому vault
  эффективен прежде всего в портативном сценарии без CM-записи.
