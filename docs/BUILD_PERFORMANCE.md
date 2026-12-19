# Скорость сборки: до и после оптимизаций

Документ фиксирует фактические замеры времени сборки FileCommander до и после
перехода на новую систему сборки: LTO по умолчанию выключен, цели разделены
через `EXCLUDE_FROM_ALL` и агрегаты `fc_tests`/`fc_benchmarks`, отключено
сканирование C++-модулей и включён адресный Qt autogen, внедрены управляемые
PRIVATE PCH для `fcui` и `fcwin`. Все числа ниже — результаты реальных замеров
на одной машине; величины, которых нет в замерах, в таблицы не включены.

## Окружение и методика

- Windows x64, MSVC (Visual Studio 2022, v143), Qt 6.12.0 (`msvc2022_64`),
  CMake 4.3.1, Ninja, конфигурация Release, `VSLANG=1033` (английский вывод
  `cl.exe` для корректного `/showIncludes`), C++23.
- Время сборки — wall-clock от запуска сборки до её завершения; длительности
  параллельных задач не складываются в wall-clock.
- Разбор `.ninja_log`: сумма длительностей задач с дедупликацией
  multi-output (один и тот же вывод не учитывается дважды). Средний
  параллелизм (`avg par`) — отношение суммы задач к времени работы ninja.
- Отдельно фиксируются число шагов, распределение по типам задач, самые
  долгие TU и пиковая память процессов `cl.exe`.
- Бенчмарки `bench_filetable` — медианы 5 прогонов.

## Сводная таблица этапов

| Этап | Ключевые изменения | Чистая сборка, с | Детали |
|---|---|---|---|
| Baseline | Release + LTO (исторический замер) | ~792 | исторический замер до оптимизаций |
| Этап 1 | LTO по умолчанию OFF (`FC_ENABLE_LTO=OFF`) | 413.7 | все цели |
| Этап 2 | `EXCLUDE_FROM_ALL` для тестов/бенчей, агрегаты `fc_tests`/`fc_benchmarks`, `miniz_static` без IPO, `scripts/build.ps1` | 377.5 / 423.4 | app-only / все 22 цели; добавка тестов и бенчмарков 45.9 с |
| Этап 3 | `CMAKE_CXX_SCAN_FOR_MODULES OFF`, адресный `AUTOMOC`/`AUTORCC` вместо глобального autogen | 311.4 / 354.9 | app-only / все 22 цели; добавка тестов и бенчмарков 43.5 с; −66.1 с / −17.5% к этапу 2 |
| Этап 4 | PCH ON (`target_precompile_headers` для `fcui`/`fcwin`) | 202.6 (первый замер) / 178.71 (финальный чистый замер) / 227.82 (все 22 цели) | все 22 цели: bench 7.99 с + tests 41.12 с |
| Этап 4, контроль | PCH OFF (`-DFC_ENABLE_PCH=OFF`) | 309.1 | app-only |
| Итог | чистая сборка всех целей + полный ctest | 333.89 | 227.82 с сборка + 106.07 с ctest, 19/19 тестов |

## Вклад оптимизаций

### 1. LTO по умолчанию OFF

Переход с Release+LTO на Release без LTO сократил чистую сборку с ~792 с до
413.7 с (все цели). LTO-профиль сохранён отдельным пресетом
`msvc-release-lto` (см. раздел про бенчмарки: ускорения рантайма он не даёт).

### 2. Разделение целей, `EXCLUDE_FROM_ALL` и `miniz_static` без IPO

Тесты и бенчмарки выведены из цели по умолчанию (`EXCLUDE_FROM_ALL`) и
собираются через агрегаты `fc_tests`/`fc_benchmarks`; `miniz_static` больше
не участвует в IPO; сборка идёт через `scripts/build.ps1`. Результат: чистая
app-only сборка — 377.5 с; сборка всех 22 целей — 423.4 с, то есть тесты и
бенчмарки добавляют 45.9 с.

### 3. Отключение сканирования модулей и точечный autogen

C++-модули в проекте не используются, поэтому `CMAKE_CXX_SCAN_FOR_MODULES`
выключен; `AUTOMOC`/`AUTORCC` включаются только у целей, которым они нужны
(`fccore`, `fcwin`, `fcops`, `fcsearch`, `fcui`, тесты QtTest; `fcui` также
`AUTORCC` для двух `.qrc`), а вендоры, `fpfs`, бенчмарки, fuzz и приложение
освобождены от autogen.

- scan-задач: 295 → 0;
- autogen/mocs: 16 → 7;
- autogen timestamp: 14 → 5;
- время: app-only 377.5 → 311.4 с (−66.1 с, −17.5%); все 22 цели 423.4 →
  354.9 с.

### 4. Управляемые PCH для `fcui` и `fcwin`

`target_precompile_headers` (PRIVATE, только внешние Qt/STL-заголовки, без
`windows.h` и собственных заголовков; отключается `-DFC_ENABLE_PCH=OFF`)
применён только к `fcui` и `fcwin`.

- app-only: 309.1 с (PCH OFF) → 202.6 с (первый замер PCH ON); −34.5%;
  финальный чистый замер — 178.71 с;
- сумма задач `.ninja_log`: 2749.2 → 1639.3 → 1440.7 с (PCH OFF → PCH ON →
  финальный замер);
- суммарное время компиляции (`compile`): 2627.5 → 1526.7 → 1333.6 с;
- пик памяти `cl.exe`: 672.7 МБ (PCH OFF) → 512.1 МБ (PCH ON);
- сборка PCH (`compile_pch`, 2 задачи): 13.3 с.

### 5. CI, labels и документация

Метки тестов, CI-workflow и документация на время сборки не влияют.

## Финальная чистая сборка app-only

Команда: `.\scripts\build.ps1 -Preset msvc-release -App`.

| Показатель | Значение |
|---|---|
| wall-clock | 178.71 с |
| время работы ninja (span) | 169.9 с |
| шагов | 622 |
| сумма задач `.ninja_log` | 1440.7 с |
| средний параллелизм | 8.48 |

### Разбивка `.ninja_log` по типам задач

| Тип задачи | Шагов | Сумма, с | Max, с |
|---|---:|---:|---:|
| compile_source | 589 | 1333.6 | 25.0 |
| compile_pch | 2 | 13.3 | — |
| compile_mocs | 5 | 53.1 | — |
| autogen_timestamp | 5 | 15.5 | — |
| autogen_rcc | 2 | 0.5 | — |
| compile_qrc | 2 | 1.6 | — |
| link_static_lib | 14 | 20.4 | — |
| link_exe_dll | 1 | 2.4 | — |
| rc | 1 | 0.2 | — |
| verify_globs | 1 | 0.1 | — |
| scan | 0 | — | — |

Max зафиксирован только для `compile_source` (самая долгая задача — 25.0 с).

### Самые долгие TU

| TU | Время, с |
|---|---:|
| `mocs_compilation` | 27.8 |
| `SettingsDialog` | 25.0 |
| `ToolbarEditorDialog` | 22.5 |
| `ToolbarHost` | 22.1 |
| `Operation` | 20.3 |
| `OperationQueue` | 20.3 |
| `SearchEngine` | 20.0 |
| `MainWindow` | 20.0 |
| `FileIndex` | 19.6 |
| `LexHTML` | 18.4 |
| `PanelWidget` | 15.8 |
| `PeInspector` (`fcwin`) | 10.1 |
| `LanTransfer` (`fcwin`) | 9.1 |

## Инкрементальные сборки (PCH ON)

| Сценарий | Время, с | Детали |
|---|---:|---|
| no-op (raw ninja) | 0.23 | без изменений |
| no-op через `scripts/build.ps1 -Preset msvc-release -App` | 8.59 | включает импорт окружения `vcvars64` и запуск скрипта |
| touch `MainWindow.cpp` + `PanelWidget.cpp` | 21.44 (медиана) | прогоны 21.33 / 21.82 / 21.44; 6 шагов |
| touch `PathUtils.cpp` | 6.14 | один мелкий TU |
| touch `tst_naturalcompare.cpp` + сборка цели | 5.36 | один тест |
| touch `MainWindow.h` | 21.65 | 7 шагов; 8 зависимых объектных файлов |
| baseline инкремент (до оптимизаций) | ~524 | исторический замер |

Ориентиры, которые должны выполняться: полная сборка 3–5 мин; две правки UI
cpp 15–45 с; мелкий cpp 5–15 с; no-op 1–3 с; один тест 10–30 с. По
результатам замеров все ориентиры выполнены (raw no-op — 0.23 с; 8.59 с у
`build.ps1` — это время скрипта вместе с импортом `vcvars64`).

## Бенчмарки `bench_filetable`

Медианы 5 прогонов, миллисекунды; сравнение сборок без LTO и с LTO.

### Синтетика, 100 000 записей

| Метрика | no-LTO, мс | LTO, мс |
|---|---:|---:|
| lazy | 930.1 | 978.5 |
| keys | 36.8 | 40.1 |
| par | 10.7 | 12.2 |
| setSnapshot | 131.8 | 136.4 |
| sort size | 34.3 | 35.7 |
| sort name | 48.6 | 49.3 |

### Каталог `C:\Windows\System32` (5012 записей)

| Метрика | no-LTO, мс | LTO, мс |
|---|---:|---:|
| lazy | 930.2 | 970.4 |
| keys | 36.6 | 40.9 |
| setSnapshot | 130.7 | 132.7 |
| size | 34.6 | 35.8 |
| name | 49.1 | 49.4 |
| readDirectory | 2.1 | 2.2 |

- Сборка bench-цели в LTO-профиле: 189.6 с, из них LTCG-линковка — 64.4 с.
- Размер `bench_filetable.exe`: no-LTO — 10 391 040 Б, LTO — 10 208 768 Б.

**Вывод:** LTO не ускоряет бенчмарки — медианы с LTO на 0.6–14% выше (в
пределах шума или хуже). Функциональность и рантайм при этом не потеряны;
LTO-профиль сохранён как опциональный (`msvc-release-lto`).

## Флаги по конфигурациям

| Пресет | Конфигурация | Флаги и особенности |
|---|---|---|
| `msvc-release` | Release | `/O2`, без `/GL` и `/LTCG`; PCH ON для `fcui`/`fcwin` |
| `msvc-debug` | Debug | `/Od /RTC1 -Zi` |
| `msvc-ci` | Debug | `/WX` (`FC_WARNINGS_AS_ERRORS=ON`) |
| `msvc-relwithdebinfo` | RelWithDebInfo | `/O2 -Zi` |
| `msvc-release-lto` | Release + LTO | `/GL` для first-party целей + `/LTCG` при линковке `filecommander`; PCH ON; app-only (`BUILD_TESTING=OFF`, `FC_BUILD_BENCHMARKS=OFF`, `FC_BUILD_FUZZ=OFF`) |

Общее для всех конфигураций: C++23 (`CMAKE_CXX_STANDARD 23`),
`CMAKE_CXX_SCAN_FOR_MODULES OFF`, Qt autogen (`AUTOMOC`/`AUTORCC`) включается
только адресно на уровне целей, PCH — только PRIVATE для `fcui` и `fcwin`
(`FC_ENABLE_PCH`, по умолчанию `ON`).

## Тесты

- 19/19 тестов CTest проходят; полный прогон `ctest` — 106.07 с.
- Метки CTest: `unit` — 12, `gui` — 8, `integration` — 5, `external` — 4,
  `slow` — 4 (метки могут пересекаться).
- Быстрый прогон `ctest --preset msvc-release -LE "slow|external"` — 14
  тестов.
- В одном из промежуточных прогонов был единичный флейк `tst_panelwidget`;
  повторные прогоны прошли.

## Воспроизведение (PowerShell)

```powershell
# из корня репозитория; build.ps1 сам импортирует vcvars64, добавляет Qt\bin
# в PATH и выставляет VSLANG=1033

# чистая сборка app-only
Remove-Item build\msvc-release -Recurse -Force
.\scripts\build.ps1 -Preset msvc-release -App

# инкрементальная сборка приложения и тесты
.\scripts\build.ps1 -Preset msvc-release -App
.\scripts\build.ps1 -Preset msvc-release -Test
.\scripts\build.ps1 -Preset msvc-release -TestName panelwidget

# отдельные цели и полный ctest
cmake --build --preset msvc-release --target fc_tests
cmake --build --preset msvc-release --target fc_benchmarks
ctest --preset msvc-release --output-on-failure

# бенчмарк: без аргумента — синтетика 100k, с каталогом — по каталогу
build\msvc-release\tests\bench\bench_filetable.exe
build\msvc-release\tests\bench\bench_filetable.exe C:\Windows\System32

# PCH ON/OFF
cmake --preset msvc-release -DFC_ENABLE_PCH=ON
cmake --preset msvc-release -DFC_ENABLE_PCH=OFF

# LTO-профиль (app-only, без тестов и бенчмарков)
cmake --preset msvc-release-lto
cmake --build --preset msvc-release-lto
```
