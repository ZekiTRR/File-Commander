# Финальный merge report — две ветки в `main` (13 Dec 2026)

## Что сделано

Ветки `feat/fc-complete-b1-b10` (B1–B10, волны 1–4) и `fix/context-menu`
(shell context menu round 2 + Disk Analyzer WinDirStat) слиты в `main`.
Общая база обеих веток — `5631a39`. Итог запушен в `origin/main`
(`5631a39..414387e`).

## Топология

| Ветка | Коммиты поверх базы | Head |
|---|---|---|
| `feat/fc-complete-b1-b10` | 9 коммитов B1–B10 (`e17e76c`…`9d776b5`) | `9d776b5` |
| `fix/context-menu` | `0ce223f`, `326bc02`, `f029e09`, `deb323f`, `42d0d2f` (merge report) | `42d0d2f` |
| Интеграция | `merge/fc-complete-context-menu` в ворктри `D:\Code\FileCommander-merge` | `7f704ad` (merge commit) |
| `main` | fast-forward до `7f704ad`, затем `414387e` (очистка) | `414387e` |

Итоговый дифф базы: 134 файла, ~+25 600/−1 695 (без учёта удаления
служебного файла ниже).

## Конфликты и их разрешение

Пересечение веток — 6 файлов: `MainWindow.{cpp,h}`, `PanelWidget.{cpp,h}`,
`ShellContextMenu.cpp`, `tests/unit/tst_panelwidget.cpp`.

- **Текстовый конфликт — один хунк** в `MainWindow.cpp`
  (fallback-контекстное меню при пустом клике): у нашей ветки —
  `addFilesToArchive` для архивного контекста и инлайн-вычисление
  `localDirectory`; у них — `localTargetDirectory` от кликнутой папки.
  Разрешение объединяющее: `addFilesToArchive` при `archiveContext` +
  creation-действия при `localTargetDirectory` (семантика — локальная
  кликнутая папка; для архива creation-действия не предлагаются).
- Остальные пересекающиеся файлы смерджились автоматически и проверены
  по отчётам четырёх субагентов: dispatch-порядок контекстного меню
  (`createFolderRequested > shellVerb > builtin > tags > matching`,
  `invokeFailed` независимым `if` — сохранён), encode/decode тегов
  парой `-tagCount`/`+tagCount`, archive-ветки rename/delete в fallback,
  selection-restore при reload (их) вместе с transactional navigation
  и locked-hook (наши), exe-local temp в preview (наши).
- `ShellContextMenu.cpp` взят по их версии с сохранением нашей правки:
  лог `FC_SHELLMENU_LOG` пишется в `<exe>/temp/filecommander-shellmenu.log`,
  а не в `%TEMP%` (проверено grep'ом после мержа).
- `DiskAnalyzerDialog.*` нашей веткой не тронуты — взяты целиком от
  `fix/context-menu`; параллельный скан не следует за junction/symlink-dir
  (проверено аудитом), отмена и generation-guard сохранены.
- `tst_panelwidget.cpp`: чистая union-сборка слотов — 64 теста
  (наши 60 + их 2 + init/cleanup), имён-конфликтов нет.

## Интеграторские правки поверх мержа

1. Guard от `archive://` в `createFolderIn`/`createFileIn`
   (`MainWindow.cpp`): раньше вызов с архивной панели показывал диалог,
   а потом падал в очереди операций; теперь — статус-подсказка про
   «Add files to archive» до диалога.
2. `panel-results.txt` (служебный вывод теста, случайно попавший в merge
   commit) удалён отдельным коммитом `414387e`.

## Проверка

- Сборка интеграционного дерева и отдельно чекаута `main`: OK
  (`msvc-debug`, без ctest на каждый фикс).
- Полный `ctest` на слитом дереве: **11/11 наборов, 100% passed**
  (`tst_panelwidget` — 64 passed, как предсказывал аудит 60+2+2).
- Portable-аудит (до мержа): нарушений 0 — все файловые данные приложения
  под каталогом exe; исключение по дизайну — креды в Windows Credential
  Manager. Их ветка новых записей вне exe не добавляет
  (ключи `diskAnalyzer/*` — в exe-local INI).

## Известные остатки (не блокируют мерж)

- Selection-restore при reload: захват выбора читает имена в момент,
  когда путь уже новый, а модель ещё старая — при навигации в другую
  папку одноимённые файлы могут выбраться; основной кейс (reload той же
  папки по watcher) корректен. Отдельный follow-up.
- Disk Analyzer: нет капа глубины/общего числа записей (в отличие от
  наших 250k в рекурсивном ридере) — полный скан корня по дизайну.
- `matchingContextMenuItems` классифицирует архивные папки через
  `QFileInfo::isDir()` (деferred из их отчёта).
- RAR — внешняя `unrar64.dll` рядом с exe (или `archives/unrarPath`/PATH);
  `7z.exe` для AES/мультитомных 7z — сначала рядом с exe, затем установленный.
- LICENSE проекта не выбран; полные переводы `.ts` не созданы (каркас есть).
