# Plugin SDK: плагины в стиле Total Commander (WDX / WLX / WCX / WFX)

File Commander загружает внешние DLL-плагины в стиле Total Commander (TC).
Этот документ — контракт между хостом (`src/fcwin`: `WdxHost`, `WlxHost`,
`PluginSdk`) и авторами плагинов, а также точка подключения для
интеграторов потребительских окон (Multi-Rename, Viewer).

## Статус по типам плагинов

| Тип | Назначение | Хост в File Commander | Статус |
|-----|------------|----------------------|--------|
| WDX | Поля содержимого файлов (метаданные) | `fc::win::WdxPluginHost` | **Работает**: загрузка, перечисление полей, получение значений |
| WLX | Просмотрщик (Lister) | `fc::win::WlxPluginHost` | **Работает (подмножество ABI)**: загрузка, показ файла во вложенном окне, следующий файл, закрытие. Точка подключения в `ViewerWindow` — API менеджера, само окно не тронуто |
| WCX | Упаковщик (Packer) | — | **Только probe**: проверка разрядности и экспортов без загрузки (`probePlugin()`), рантайм-хоста нет |
| WFX | Файловая система (FS-плагин для панелей) | — | **Только probe**: проверка разрядности и экспортов без загрузки, рантайм-хоста нет |
| DSX | — | — | Отдельного хоста и ABI в проекте нет и не существовало; как самостоятельный тип плагинов не поддерживается. Файловодоступные плагины TC — это WFX |

Честно про потребителей: `WdxPluginHost` существует давно (с тестом
`wdxHostLoadsStubPlugin` и заглушкой `wdx_stub.dll`), но **ни один
потребитель в `src/` его до этого не вызывал**: в Multi-Rename токен
`[=plugin:...]` обрабатывался только для встроенных `exif`/`audioinfo`
(строка «external wdx plugins are not hosted yet»). Подключение
осуществляется через `PluginManager` (см. «API для интегратора» ниже) —
сами окна Multi-Rename/Viewer эта волна не меняет.

## Общие правила загрузки (все типы)

Код: `src/fcwin/include/fcwin/PluginSdk.h`, `src/fcwin/src/PluginSdk.cpp`.

1. **Проверка PE-заголовка до загрузки.** `checkPluginBitness()` читает
   только заголовки (через `inspectPeFile()`), DLL не загружается и код
   плагина не выполняется. Проверяются: файл существует, это PE, это DLL
   (бит `IMAGE_FILE_DLL`), разрядность и `Machine` совпадают с процессом
   File Commander (64-битный процесс требует AMD64). Ошибки — человеческим
   текстом, например «32-bit plugin … cannot be loaded into this 64-bit
   process», а не сырой `ERROR_BAD_EXE_FORMAT`.
2. **Загрузка.** `LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH)` —
   зависимости плагина ищутся в его собственной папке, путь не добавляется
   в общепроцессный поиск DLL. После загрузки проверяются обязательные
   экспорты (`GetProcAddress`); плагин без них отклоняется, модуль сразу
   выгружается.
3. **Выгрузка.** `FreeLibrary` через публичный `unload()` хоста или
   `PluginManager` (отключение плагина). Для WLX сначала закрываются
   открытые просмотрщики — их оконная процедура живёт в DLL.
4. **Доверие.** Плагин выполняется **внутри процесса** File Commander,
   его код ничем не изолирован. Загружайте только доверенные DLL.
   Битые плагины могут повесить или уронить приложение — хост это не лечит.
5. **Поток.** Все вызовы плагина синхронны и не синхронизированы хостом.
   Сериализуйте доступ снаружи (например, только GUI-поток).

### Настройки: только exe-local INI через `Settings`

Пути плагинов хранятся в `fc::Settings` (INI рядом с exe:
`FileCommander.ini`; никаких AppData). Схема ключей
(`fc::win::PluginManager` читает/пишет их сам):

| Ключ | Значение |
|------|----------|
| `plugins/wdx/dlls` | `QStringList` — все известные WDX DLL, в порядке предпочтения |
| `plugins/wdx/enabledDlls` | `QStringList` — включённое подмножество |
| `plugins/wlx/dlls`, `plugins/wlx/enabledDlls` | то же для WLX |
| `plugins/wcx/dlls`, `plugins/wcx/enabledDlls` | то же для WCX (probe-only) |
| `plugins/wfx/dlls`, `plugins/wfx/enabledDlls` | то же для WFX (probe-only) |

Порядок в списке = порядок предпочтения: первый подошедший плагин
побеждает. Отсутствие записи = плагин не настроен (ничего не грузится).

## WDX — поля содержимого

Хост: `fc::win::WdxPluginHost` (`src/fcwin/include/fcwin/WdxHost.h`).
Используемые экспорты (WinAPI, `__stdcall`, `extern "C"`, wide-вариант
предпочтительнее; ANSI — запасной):

```cpp
// Обязателен хотя бы один из пары:
int WINAPI ContentGetValueW(void* fileHandle /* всегда null от хоста */,
                            const wchar_t* fileName, int field, int unit,
                            void* fieldValue, int maxLen, int flags /* 0 */);
int WINAPI ContentGetValue(/* аналогично, char* */);

// Необязателен; без него supportedFields() пуст, но значения читаются:
BOOL WINAPI ContentGetSupportedFieldW(int fieldIndex, wchar_t* fieldName,
                                      wchar_t* units, int maxLen);

// Необязателен, вызывается один раз при load():
void WINAPI ContentSetDefaultParams(ContentDefaultParamStruct* params);
```

Коды возврата `ContentGetValue(W)` (`FT_*` в `WdxHost.h`):

| Код | Константа | Буфер |
|-----|-----------|-------|
| 0 | `FT_NOSUCHFIELD` | поля нет → ошибка хоста |
| 1 | `FT_NO_SUCH_VALUE` | значения нет у этого файла → ошибка |
| 2 | `FT_NUMERIC` | `qint64` |
| 3 | `FT_STRING` | текст inline, NUL-terminated (W-вариант — wide) |
| 4 | `FT_FILESIZ` | `qint64` (размер файла) |
| 5/6/7 | `FT_DATE` / `FT_TIME` / `FT_DATETIME` | `FILETIME` → `QDateTime` в UTC |
| 8 | `FT_UNICODE` | wide-текст inline |

> ⚠️ Неопределённость контракта: коды 0–3 и 5–7 — общепринятые; `FT_FILESIZ`
> (4) и `FT_UNICODE` (8) в разных версиях документации TC трактуются
> по-разному. Хост трактует как в таблице выше (см. комментарий в
> `WdxHost.h`). Проверяйте на живых плагинах.

Нюансы хоста:

- `maxLen` всегда 4096; буфер хоста — ровно 4096 `wchar_t`, поэтому
  переполнение не грозит при обоих прочтениях (символы/байты).
- Поля перечисляются пробами 0..63 до первого отказа/пустого имени.
  Имя вида `"name;units;type"` (или `"name;type"`) разбирается на
  `WdxField{name, units, typeHint}`; отдельный буфер units выигрывает.
- `ContentSetDefaultParams` получает интерфейс `2.0`
  (`0x00020000`) и путь INI: по умолчанию `<база DLL>.ini` рядом с DLL
  (конвенция TC). Чтобы остаться portable при read-only папке плагина,
  интегратор может передать exe-local путь: `load(dllPath, iniPath, &error)`.
- Хост возвращает `QVariant` (`qint64` / `QString` / UTC `QDateTime`).

Минимальный WDX-плагин (как `tests/unit/wdx_stub.cpp`):

```cpp
#include <windows.h>
#include <cstdint>
#include <cstring>

extern "C" __declspec(dllexport)
BOOL WINAPI ContentGetSupportedFieldW(int fieldIndex, wchar_t* fieldName,
                                      wchar_t* units, int maxLen)
{
    const wchar_t* name = (fieldIndex == 0) ? L"Author" : nullptr;
    if (!name || maxLen <= 0) return FALSE;
    lstrcpynW(fieldName, name, maxLen);
    lstrcpynW(units, L"", maxLen);
    return TRUE;
}

extern "C" __declspec(dllexport)
int WINAPI ContentGetValueW(void*, const wchar_t*, int field, int,
                            void* fieldValue, int maxLen, int)
{
    if (field != 0 || !fieldValue || maxLen <= 0) return 1; // FT_NO_SUCH_VALUE
    lstrcpynW(static_cast<wchar_t*>(fieldValue), L"Stub Author", maxLen);
    return 3; // FT_STRING
}
```

Сборка плагина: x64 DLL, экспорты — `extern "C"`, `/DEF` не нужен при
`__declspec(dllexport)`. Qt плагину не требуется.

## WLX — просмотрщик (Lister)

Хост: `fc::win::WlxPluginHost` (`src/fcwin/include/fcwin/WlxHost.h`).
Handles обмениваются как `void*` (HWND), чтобы заголовок не тянул
`<windows.h>` (как `WdxHost`).

```cpp
// Обязателен хотя бы один. Возвращает дочернее HWND внутри parentHwnd
// или null, если плагин файл не берёт («не мой» — нормальный сигнал).
HWND WINAPI ListLoadW(HWND parentWin, const wchar_t* fileToLoad, int showBorder);
HWND WINAPI ListLoad(HWND parentWin, const char* fileToLoad, int showBorder);

// Необязательны:
HWND WINAPI ListLoadNextW(HWND parentWin, HWND pluginWin, const wchar_t* fileToLoad, int showBorder);
void WINAPI ListCloseWindow(HWND pluginWin);
```

Минимальный WLX-плагин:

```cpp
#include <windows.h>

extern "C" __declspec(dllexport)
HWND WINAPI ListLoadW(HWND parent, const wchar_t* path, int showBorder)
{
    // Проверка расширения и т.п.; если не наш формат — вернуть nullptr.
    HWND child = CreateWindowExW(0, L"STATIC", path, WS_CHILD | WS_VISIBLE,
                                 0, 0, 100, 100, parent, nullptr, nullptr, nullptr);
    return child;
}

extern "C" __declspec(dllexport)
void WINAPI ListCloseWindow(HWND pluginWin)
{
    DestroyWindow(pluginWin);
}
```

Ограничения подмножества:

- `ListSetDefaultParams` **не вызывается** (структура менялась между
  версиями TC; угадывать раскладку хуже, чем не звать).
- Строки обнаружения (detect string вида `EXT="PDF"`) хостом не парсятся:
  соответствие «плагин ↔ файл» решает сам плагин, вернув null из
  `ListLoad`. Менеджер пробует плагины по порядку настроек.
- Команды `ListSendCommand`, `ListSearchText` и пр. не поддерживаются.

Подключение в просмотрщик (для интегратора `ViewerWindow`, здесь только
API): создать пустой родительский виджет-контейнер, вызвать
`PluginManager::loadViewerWithPlugins((void*)container->winId(), path)`,
полученный child-HWND встроить `QWidget::fromWinId((WId)child)` /
`createWindowContainer`, при закрытии/навигации — `manager.closeViewer(child)`
до уничтожения контейнера. См. «API для интегратора».

## WCX — упаковщик (только probe)

Рантайм-хоста нет. `probePlugin(path, PluginKind::Wcx)` проверяет PE и
наличие экспортов:

```cpp
int WINAPI CanPackFile(const char* fileName);
int WINAPI PackFiles(char* packedFile, char* subPath, char* srcPath, void* addList, int flags);
int WINAPI UnpackFiles(char*Files, char*DstPath, char*DstName, int mode);
```

Пока это только проверка «можно ли такой плагин вообще грузить в будущем
хосте»; упаковка/распаковка не вызывается.

## WFX — файловая система (только probe)

Рантайм-хоста нет. `probePlugin(path, PluginKind::Wfx)` проверяет PE и
экспорты (предпочтительны W-варианты, A удовлетворяют требование наравне):

`FsInit`, `FsFindFirstW|FsFindFirst`, `FsFindNextW|FsFindNext`,
`FsFindClose`, `FsGetFileW|FsGetFile`, `FsPutFileW|FsPutFile`.

`FsInit` при этом в будущем хосте должен был бы получить
`tFsInitDef` с колбэками прогресса/лога — сигнатуры здесь не фиксируем,
пока хоста нет, чтобы не обещать лишнего.

## API для интегратора

Вся точка подключения — `fc::win::PluginManager` (`PluginSdk.h`)
и свободные probe-функции. Окна (Multi-Rename/Viewer/Settings) этой
волной не меняются; интегратор вызывает:

```cpp
fc::win::PluginManager plugins;
QString error;
plugins.loadEnabled(&error);              // все включённые WDX+WLX из Settings

// Multi-Rename: токен [=plugin.<field>] для файла:
auto v = plugins.wdxValueForFile(QStringLiteral("exif"), // имя = база DLL, регистронезависимо
                                 QStringLiteral("Date Taken"),
                                 filePath);              // expected<QVariant, QString>
// Пустое имя плагина = поиск по всем загруженным WDX по порядку.
// Поле ищется регистронезависимо по supportedFields() (каждый вызов плагина!).

// Viewer: первый WLX, который согласился показать файл:
void* child = plugins.loadViewerWithPlugins(parentHwnd, filePath, /*border=*/true,
                                            &usedHost, &error);
// ...
plugins.closeViewer(child);                // перед уничтожением родителя
```

Управление (будущий UI настроек плагинов):

```cpp
plugins.addPluginPath(fc::win::PluginKind::Wdx, dllPath, true);
plugins.setPluginEnabled(fc::win::PluginKind::Wlx, dllPath, false);          // только INI
plugins.setPluginEnabledAndApply(fc::win::PluginKind::Wlx, dllPath, true, &error); // INI + сразу загрузить
plugins.removePluginPath(fc::win::PluginKind::Wdx, dllPath);                  // INI + выгрузить
auto probe = fc::win::probePlugin(dllPath, fc::win::PluginKind::Wcx);        // безопасно, без загрузки
```

`PluginManager` не потокобезопасен; `unloadAll()` (и деструктор) сначала
закрывает просмотрщики, открытые через него, потом выгружает DLL.
Просмотрщик, открытый напрямую через `WlxPluginHost`, менеджер не видит —
закрывайте его владельцем.

## Ограничения и риски

- **Только x64** (процесс приложения): 32-битные TC-плагины отклоняются
  до загрузки с понятной ошибкой; хоста-обёртки WoW64 нет.
- WDX: `flags` всегда 0, `fileHandle` всегда null (имя файла
  авторитетно); максимум 64 поля; значения дней `FT_DATE` — UTC,
  локализацию делает вызывающий.
- WLX: нет `ListSetDefaultParams`, нет detect-строк, нет команд плагину.
- WCX/WFX: хостов нет, есть только probe — не выдавать их за работающие
  сценарии в UI.
- Плагинный код выполняется в процессе приложения; падение/зависание
  плагина = падение/зависание File Commander.
- Пути плагинов — только из Settings (exe-local INI). Хардкодов путей
  и AppData в хостах нет; INI конкретного WDX-плагина по умолчанию лежит
  рядом с его DLL (конвенция TC), что при read-only папке надо
  перекрывать явным `iniPath`.
