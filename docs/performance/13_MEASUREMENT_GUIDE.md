# Руководство по измерениям производительности FileCommander

Резюме:

- Любое «до/после» сравнивается на одной сборке, одном наборе данных и одной машине, с 3+ повторами и медианой.
- Working Set ≠ Private Bytes ≠ Private Working Set: смешивать их нельзя.
- Private Working Set в текущих замерах не снимался (нужен `QueryWorkingSetEx`/VMMap), PK не снят.
- GUI-замеры выполняются из копии приложения в temp; реальные пользовательские файлы не используются никогда.
- Разница в пределах разброса baseline (95.19-95.93 МиБ по WS) не считается результатом.
- Commit hash не зафиксирован: его нужно записывать в каждый протокол замеров.

## Методика

Базовые принципы:

1. **Один фактор за раз.** Между замерами «до» и «после» меняется только одно изменение (или один согласованный набор).
2. **Фиксируй конфигурацию.** Пресет сборки, путь Qt, commit, ОС, число ядер, режим питания, фоновые приложения, состояние кеша ОС.
3. **Повторяй.** 3+ запуска, медиана; при N ≥ 20 дополнительно P95.
4. **Сравнивай одинаковые метрики.** WS с WS, Private Bytes с Private Bytes, время со временем.
5. **Не складывай оптимизации.** Взаимозависимые пункты нельзя суммировать в «сэкономлено X МиБ».
6. **Пиши «не измерено», если не измерено.** Пустая ячейка лучше выдуманного числа.

Среда эталонных замеров: Windows x64, 8 логических ядер, Qt 6.12.0 `msvc2022_64`, MSVC 19.51, Release (`/O2`). Дата baseline: 20.12.2026.

## Сборка и запуск

```powershell
# Release-приложение
.\scripts\build.ps1 -Preset msvc-release

# Debug (для ASan/отладки)
.\scripts\build.ps1 -Preset msvc-debug

# Бенчмарки: цель fc_benchmarks, EXCLUDE_FROM_ALL
cmake --build --preset msvc-release --target fc_benchmarks

# Тесты (по меткам CTest)
ctest --preset msvc-release -LE "slow|external"
```

Пресеты: `msvc-release`, `msvc-debug`; для LTO-экспериментов — `msvc-release-lto` (app-only, тесты/бенчи выключены контрактом), для ASan — `msvc-asan`. Бенчмарки не входят в обычную сборку: их нужно собирать целью `fc_benchmarks`. Точный путь к `bench_filetable.exe` зависит от структуры build-дерева — запускайте из каталога сборки.

## Метрики и инструменты

| Метрика | Что показывает | Чем мерить |
|---|---|---|
| Working Set (WS) | физические страницы процесса, включая разделяемые | `GetProcessMemoryInfo` → `WorkingSetSize`; Task Manager, Process Explorer |
| Private Working Set | резидентные приватные страницы | VMMap, Process Explorer; программно — `QueryWorkingSetEx` (в текущих замерах не снимался) |
| Private Bytes | зафиксированная приватная виртуальная память (commit) | `GetProcessMemoryInfo` → `PagefileUsage`; Task Manager «Commit size» |
| Commit | суммарный commit системы; для процесса = Private Bytes | Task Manager, `Get-Counter` |
| Peak Working Set | максимум WS за жизнь процесса | `GetProcessMemoryInfo` → `PeakWorkingSetSize` |
| Handles | число открытых handle | `(Get-Process).Handles` |
| Threads | число потоков | `(Get-Process).Threads.Count` |
| GDI / USER | объекты GDI и USER | `GetGuiResources` (флаги 0 и 1) |
| Загруженные модули | DLL, реально загруженные в процесс | `(Get-Process).Modules`; Process Explorer |
| CPU | загрузка процессора | два сэмпла `TotalProcessorTime`; `Get-Counter`; ETW/WPA |
| Время запуска | до готовности окна | Stopwatch + `WaitForInputIdle`; ETW |

Инструменты:

- **VMMap** — разбивка heap/private/shared, Private Working Set, commit по типам.
- **Process Explorer** — handles, загруженные DLL, Private Working Set, GDI/USER.
- **PowerShell + psapi** — автоматизация и воспроизводимые прогоны.
- **Get-Counter** — альтернатива счётчикам процесса, если нужен системный контекст.
- **ETW / Windows Performance Analyzer** — CPU-профиль, фазы старта.
- **Visual Studio Profiler** — CPU и аллокации на конкретном сценарии.

## Скрипт-эскиз

Эскиз, не готовый инструмент: проверяйте на своей машине.

```powershell
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class FcMem {
    [StructLayout(LayoutKind.Sequential)]
    public struct PMC {
        public uint cb; public uint PageFaultCount;
        public IntPtr PeakWorkingSetSize, WorkingSetSize;
        public IntPtr QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage;
        public IntPtr QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage;
        public IntPtr PagefileUsage, PeakPagefileUsage;
    }
    [DllImport("psapi.dll", SetLastError = true)]
    public static extern bool GetProcessMemoryInfo(IntPtr h, ref PMC m, uint size);
    [DllImport("user32.dll")]
    public static extern uint GetGuiResources(IntPtr h, uint flags);
}
"@

$exe = Join-Path $env:TEMP "fc-bench\FileCommander.exe"   # копия приложения в temp
$p = Start-Process $exe -PassThru
$null = $p.WaitForInputIdle(30000)                          # время до окна
$h = (Get-Process -Id $p.Id).Handle

$samples = for ($i = 0; $i -lt 300; $i++) {                 # 300 x 100 мс = 30 с
    $m = [FcMem+PMC]::new()
    $m.cb = [Runtime.InteropServices.Marshal]::SizeOf($m)
    if ([FcMem]::GetProcessMemoryInfo($h, [ref]$m, $m.cb)) {
        [pscustomobject]@{
            WS_MiB = [math]::Round($m.WorkingSetSize.ToInt64()  / 1MB, 2)
            PB_MiB = [math]::Round($m.PagefileUsage.ToInt64()   / 1MB, 2)
            GDI    = [FcMem]::GetGuiResources($h, 0)
            USER   = [FcMem]::GetGuiResources($h, 1)
        }
    }
    Start-Sleep -Milliseconds 100
}
$samples | Measure-Object WS_MiB, PB_MiB -Minimum -Maximum -Average
$p.CloseMainWindow() | Out-Null
```

Дополнения:

```powershell
# Время запуска
$sw = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process $exe -PassThru
$null = $p.WaitForInputIdle(30000)
$sw.Stop(); "{0} мс до готовности окна" -f $sw.ElapsedMilliseconds

# CPU за 5 с (в процентах от всех логических ядер)
$procId = $p.Id
$g = Get-Process -Id $procId
$t1 = $g.TotalProcessorTime; Start-Sleep -Seconds 5; $g.Refresh()
$t2 = $g.TotalProcessorTime
100 * ($t2 - $t1).TotalMilliseconds / (5000 * [Environment]::ProcessorCount)

# Число загруженных модулей и потоков
(Get-Process -Id $procId).Modules.Count
(Get-Process -Id $procId).Threads.Count
```

`PagefileUsage` в psapi — это Private Bytes (commit), а не Private Working Set. Для Private Working Set нужен `QueryWorkingSetEx` или VMMap.

## Тестовые данные

Только временные каталоги. Реальные пользовательские файлы не используются никогда.

```powershell
$root = Join-Path $env:TEMP "fc-bench-100k"
New-Item -ItemType Directory -Force -Path $root | Out-Null
for ($i = 1; $i -le 100000; $i++) {
    $f = Join-Path $root ("file{0:D6}.dat" -f $i)
    [IO.File]::Create($f).Dispose()      # пустой файл
}
```

Для 1k/10k/100k/500k/1M меняется только верхняя граница цикла. Каталоги пересоздаются заново перед серией, чтобы исключить влияние предыдущих прогонов.

## Сценарии A-H

| Сценарий | Процедура | Что записывать |
|---|---|---|
| A. Запуск | Копия приложения в temp, чистый INI, 3 запуска; фиксировать холодный/тёплый кеш ОС | Время до первого окна и до первых элементов, полную готовность, WS/PB после окна, handles/threads, число модулей |
| B. Простой | 30 с после старта, сэмплы каждые 100-1000 мс; отдельно чистый INI и INI разработчика | WS/PB/Peak, CPU, GDI/USER, handles/threads |
| C. Каталоги | Открыть сгенерированные 1k/10k/100k, дождаться стабилизации (WS/PB не растут на серии сэмплов); затем 500k/1M | Время до первых элементов, полную загрузку, WS/PB/Peak, CPU, рассчитанный байт/элемент |
| D. Навигация | 100 и 1000 переходов между каталогами (вверх/вниз, повторно) | Время перехода, зависания UI, WS/PB после, handles/threads |
| E. Вкладки | Открыть 10/50/100 вкладок на разных каталогах | Время создания, WS/PB суммарно и на вкладку, время переключения |
| F. Файловые операции | Копирование, перенос, удаление сгенерированных наборов (много мелких файлов) | Пропускную способность, CPU, WS/PB, ошибки/повторы |
| G. Сортировка/фильтрация | В GUI на 100k менять колонку, направление, фильтр | Время до перерисовки, длительность заморозки UI, CPU, WS/PB; сравнить с `bench_filetable` |
| H. Длительная работа | Часы работы с навигацией и операциями | Дрейф WS/PB, handles/threads, GDI/USER, рост кешей, утечки |

Сейчас выполнены A (запуск), B (частично) и C (1k/10k/100k). Остальные сценарии нужно выполнить до выводов о «долгой работе» и вкладках.

## Сравнение с Total Commander / Double Commander

- Сравнивать только одинаковые метрики и одинаковые сценарии: WS с WS, Private Bytes с Private Bytes, время запуска со временем запуска.
- TC и DC не построены на Qt: их внутренняя структура другая; разница объясняется совокупностью причин, а не одним фактором.
- **Нельзя** сравнивать Working Set одного менеджера с Private Bytes другого: это разные метрики.
- Записывать версии и архитектуру (x86/x64) сравниваемых программ; на x86 числа несопоставимы с x64.
- Сравнение даёт ориентир, а не цель «догнать любой ценой».

## Правила достоверности

- 3+ повтора, медиана; P95 при N ≥ 20.
- Фиксировать: пресет/сборку, путь Qt, commit, версию ОС, режим питания, фоновые процессы, состояние кеша ОС.
- Не смешивать чистый INI и INI разработчика в одной серии.
- Не считать результатом разницу в пределах шума: разброс baseline по WS — 95.19-95.93 МиБ.
- Не складывать взаимозависимые оптимизации и не экстраполировать 100k на 1M без замера.
- Если число получено расчётом (байт/элемент, дельта), помечать его «рассчитано».

## Шаблоны таблиц результатов

```markdown
### <ID>: <название> · <дата> · <пресет, commit>

Данные: <каталог, N файлов>; INI: чистый/разработчика; повторов: 3.

| Повтор | Время до первых элементов, мс | Полная загрузка, мс | WS, МиБ | PB, МиБ | Peak WS, МиБ | CPU, % | Handles | Threads | GDI | USER |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | | | | | | | | | | |
| 2 | | | | | | | | | | |
| 3 | | | | | | | | | | |
| **Медиана** | | | | | | | | | | |
```

```markdown
| Каталог | WS, МиБ | PB, МиБ | ΔPB к baseline, МиБ | Байт/элемент (рассчитано) |
|---|---|---|---|---|
| baseline | | | | |
| 1k | | | | |
| 10k | | | | |
| 100k | | | | |
```

```markdown
| Операция | 1 | 2 | 3 | Медиана |
|---|---|---|---|---|
| natural lazy | | | | |
| keys sort | | | | |
| key build | | | | |
| parallel | | | | |
| setSnapshot | | | | |
| sort size | | | | |
| sort name | | | | |
```

## Чеклист перед/после каждой оптимизации

- [ ] Один и тот же пресет, Qt и машина до и после.
- [ ] Commit hash записан (сейчас не фиксируется автоматически).
- [ ] Данные заново сгенерированы в temp; реальные файлы не использовались.
- [ ] Указано, какой INI использовался (чистый или разработчика).
- [ ] 3+ повтора, медиана и разброс указаны.
- [ ] Фоновые приложения закрыты, питание от сети.
- [ ] Состояние кеша ОС зафиксировано (первый запуск / тёплый).
- [ ] Сняты WS/PB/Peak/handles/threads/GDI/USER.
- [ ] Для GUI-замеров приложение запущено из копии в temp.
- [ ] Результат внесён в 11_BENCHMARKS.md и отмечен в 12_OPTIMIZATION_ROADMAP.md.

## Ограничения анализа

- Private Working Set не измерялся: нужен `QueryWorkingSetEx` или VMMap.
- PK не снят; разбивка heap по типам не делалась.
- Фазовый профиль запуска отсутствует: 1135 мс не разложены по шагам.
- Commit hash не зафиксирован, поэтому числа не привязаны к версии кода.
- Сценарии D-H ещё не выполнены; их шаблоны выше пока пустые.
