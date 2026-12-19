# Сборка из окружения MSVC 2022.
# Примеры:
#   .\scripts\build.ps1 -Preset msvc-debug
#   .\scripts\build.ps1 -Preset msvc-release -App
#   .\scripts\build.ps1 -Preset msvc-release -Target tst_panelwidget
#   .\scripts\build.ps1 -Preset msvc-release -Test
#   .\scripts\build.ps1 -Preset msvc-release -TestName panelwidget
#   .\scripts\build.ps1 -Preset msvc-release -Configure
param(
    [string]$Preset = "msvc-debug",
    [string]$Target,
    [switch]$App,
    [switch]$Test,
    [string]$TestName,
    [switch]$Configure,
    [switch]$NoConfigure
)

$ErrorActionPreference = "Stop"

function Fail {
    param(
        [string]$Message,
        [int]$Code = 1
    )
    [Console]::Error.WriteLine($Message)
    exit $Code
}

# Force English cl.exe output so Ninja /showIncludes dependency tracking works
# regardless of the installed MSVC display language.
$env:VSLANG = "1033"

$vcvars = "E:\Visual Studio\Product\VC\Auxiliary\Build\vcvars64.bat"
$qtBin = "E:\Qt\6.12.0\msvc2022_64\bin"

if (-not (Test-Path $vcvars)) {
    Fail "vcvars64.bat не найден: $vcvars" 1
}

# Импортируем переменные окружения из vcvars64 в текущий процесс.
$envLines = cmd /c "`"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {
    Fail "vcvars64.bat завершился с ошибкой (exit $LASTEXITCODE): $vcvars" $LASTEXITCODE
}
foreach ($line in $envLines) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path "env:$($matches[1])" -Value $matches[2]
    }
}

$env:VSLANG = "1033"
$env:PATH = "$qtBin;$env:PATH"

$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repoRoot "build\$Preset"
$cacheFile = Join-Path $buildDir "CMakeCache.txt"
$presetsFile = Join-Path $repoRoot "CMakePresets.json"

# --- Взаимоисключающие режимы -------------------------------------------------
$hasTestMode = [bool]$Test -or [bool]($TestName -and $TestName.Trim().Length -gt 0)
if ($Test -and $TestName) {
    Fail "Укажите либо -Test, либо -TestName, но не оба." 2
}
if ($hasTestMode -and ($App -or $Target)) {
    Fail "Параметры -App/-Target нельзя сочетать с -Test/-TestName." 2
}
if ($Configure -and $NoConfigure) {
    Fail "Параметры -Configure и -NoConfigure взаимоисключающие." 2
}

$effectiveTarget = $null
if ($App) {
    $effectiveTarget = "filecommander"
}
if ($Target) {
    if ($Target -eq "app") {
        if ($effectiveTarget -and $effectiveTarget -ne "filecommander") {
            Fail "-App и -Target указывают разные цели." 2
        }
        $effectiveTarget = "filecommander"
    } else {
        if ($effectiveTarget -and $effectiveTarget -ne $Target) {
            Fail "-App и -Target указывают разные цели." 2
        }
        $effectiveTarget = $Target
    }
}

$testTarget = $null
if ($TestName) {
    $testTarget = $TestName.Trim()
    if (-not $testTarget.StartsWith("tst_")) {
        $testTarget = "tst_$testTarget"
    }
}

# --- Решение о конфигурации ----------------------------------------------------
# По умолчанию существующее дерево не переконфигурируется: Ninja сам
# перегенерирует build.ninja при изменении CMakeLists.txt. Конфигурация нужна,
# только если кэша нет, CMakePresets.json новее кэша или задан -Configure.
$shouldConfigure = $false
if ($NoConfigure) {
    if (-not (Test-Path $cacheFile)) {
        Fail "Директория сборки не сконфигурирована: $buildDir (запустите без -NoConfigure или с -Configure)." 1
    }
    $shouldConfigure = $false
} elseif ($Configure -or -not (Test-Path $cacheFile)) {
    $shouldConfigure = $true
} elseif ((Get-Item $presetsFile).LastWriteTimeUtc -gt (Get-Item $cacheFile).LastWriteTimeUtc) {
    $shouldConfigure = $true
}

Push-Location $repoRoot
try {
    if ($shouldConfigure) {
        & cmake --preset $Preset
        if ($LASTEXITCODE -ne 0) {
            Fail "CMake configure failed для пресета '$Preset' (exit $LASTEXITCODE)" $LASTEXITCODE
        }
    }

    if ($hasTestMode) {
        # Тесты доступны только в конфигурации с BUILD_TESTING=ON (у LTO-пресета их нет).
        $cacheLines = @()
        if (Test-Path $cacheFile) {
            $cacheLines = Get-Content $cacheFile
        }
        $testsEnabled = $null -ne ($cacheLines |
            Where-Object { $_ -match '^BUILD_TESTING:[^=]+=(ON|TRUE|1|YES)$' } |
            Select-Object -First 1)
        if (-not $testsEnabled) {
            Fail "Пресет '$Preset' сконфигурирован без тестов (BUILD_TESTING=OFF); тесты недоступны." 1
        }

        if ($TestName) {
            & cmake --build --preset $Preset --target $testTarget
            if ($LASTEXITCODE -ne 0) {
                Fail "Сборка цели '$testTarget' не удалась (exit $LASTEXITCODE)" $LASTEXITCODE
            }
            & ctest --test-dir $buildDir -R "^$testTarget$" --output-on-failure --no-tests=error
            if ($LASTEXITCODE -ne 0) {
                Fail "Тест '$testTarget' не прошёл или не найден (exit $LASTEXITCODE)" $LASTEXITCODE
            }
        } else {
            & cmake --build --preset $Preset --target fc_tests
            if ($LASTEXITCODE -ne 0) {
                Fail "Сборка цели 'fc_tests' не удалась (exit $LASTEXITCODE)" $LASTEXITCODE
            }
            & ctest --test-dir $buildDir --output-on-failure --no-tests=error
            if ($LASTEXITCODE -ne 0) {
                Fail "Тесты не прошли (exit $LASTEXITCODE)" $LASTEXITCODE
            }
        }
    } else {
        if ($effectiveTarget) {
            & cmake --build --preset $Preset --target $effectiveTarget
        } else {
            & cmake --build --preset $Preset
        }
        if ($LASTEXITCODE -ne 0) {
            Fail "Сборка не удалась (exit $LASTEXITCODE)" $LASTEXITCODE
        }
    }
}
finally {
    Pop-Location
}
