# Архитектура

```
┌──────────────────────────────────────────────────────────────┐
│ fcapp        Qt-шелл: CommandRegistry, Keybindings, Settings │
├──────────────────────────────────────────────────────────────┤
│ fcui         MainWindow, PanelWidget, TabBar,                │
│              FileTableModel (QAbstractTableModel),           │
│              FileItemDelegate (QStyledItemDelegate)          │
├──────────────────────────────────────────────────────────────┤
│ fcops        Job/TaskGraph, CopyEngine, ConflictResolver     │
│ fcsearch     Query, Matcher, Engine, Index                   │
│ fcthumb      иконки/миниатюры/кэш                              │
├──────────────────────────────────────────────────────────────┤
│ fpfs         VfsPath, ProviderRegistry + провайдеры          │
├──────────────────────────────────────────────────────────────┤
│ fccore       Entry, DirectorySnapshot, NaturalCompare,       │
│              PathUtils, CancelToken, настройки               │
├──────────────────────────────────────────────────────────────┤
│ fcwin        Win32: FindFirstFileExW/NtQueryDirectoryFile,    │
│              CopyFile2, IFileOperation (Корзина),             │
│              ReadDirectoryChangesW, IShellItemImageFactory   │
└──────────────────────────────────────────────────────────────┘
```

## Обязательные правила проекта

1. **Qt Widgets only.** Никакого QML/Qt Quick в линковке.
2. **Никаких `QFileSystemModel` и `QSortFilterProxyModel`.** Своя
   `QAbstractTableModel` поверх `std::vector<Entry>`; сортировка/фильтр —
   перестановка `std::vector<std::uint32_t>` индексов.
3. **Жёсткая виртуализация таблицы.** Фиксированная высота строк, без
   word-wrap, без `setIndexWidget()`; вся отрисовка в делегате через QPainter.
4. **UTF-16 сквозь весь код.** `QString` для путей; WinAPI только W-версии;
   никаких UTF-8 раундтрипов в горячих путях.
5. **Асинхронные иконки.** Воркеры отдают `QImage`, GUI-поток конвертирует
   в `QPixmap`; кэш по расширению/системному индексу иконки; индивидуальная
   загрузка только для .exe/.ico/.lnk/.dll.
6. **Батчинг `dataChanged`.** Воркеры копят изменения, UI раз в 16–30 мс
   делает один emit на диапазон.
7. **`QAbstractNativeEventFilter`** для shell-меню (WM_INITMENUPOPUP,
   WM_DRAWITEM, WM_MEASUREITEM, WM_MENUCHAR) и WM_DEVICECHANGE.
8. **Худой Qt + LTO.** Только нужные модули; `/GL /LTCG` в Release.
9. **UI-поток никогда не делает I/O.** Планировщик задач с приоритетами и
   токенами отмены.
10. **CppCoreGuidelines.** RAII, без владеющих сырых указателей,
    `std::expected` для ошибок, `gsl::span`; clang-tidy с
    `cppcoreguidelines-*` в CI.
11. **Арены строк и разделяемые снимки каталогов.**
12. **Каждая оптимизация подтверждается бенчмарком.**
13. **Zero-copy в `data()`:** `QString::fromRawData` поверх арены
    иммутабельного снимка.
14. **Свой быстрый natural-sort компаратор.** `StrCmpLogicalW` и
    `QCollator` в горячих путях запрещены.
15. **clang-tidy не трогает сгенерированное** (moc/qrc/uic).
16. **`IFileOperation` только для Корзины.** Копирование/перемещение —
    `CopyFile2`/`MoveFileWithProgressW` со своим прогрессом.
17. **HiDPI:** иконки грузятся в `qRound(16 * dpr)`, `pixmap.setDevicePixelRatio(dpr)`,
    dpr входит в ключ кэша.
