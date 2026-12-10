# Сборка из окружения MSVC 2022.
# Пример: .\scripts\build.ps1 -Preset msvc-debug -Test
param(
    [string]$Preset = "msvc-debug",
    [switch]$Test
)

$ErrorActionPreference = "Stop"

$vcvars = "E:\Visual Studio\Product\VC\Auxiliary\Build\vcvars64.bat"
$qtBin = "E:\Qt\6.12.0\msvc2022_64\bin"

if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat не найден: $vcvars"
}

# Импортируем переменные окружения из vcvars64 в текущий процесс.
$envLines = cmd /c "`"$vcvars`" >nul && set"
foreach ($line in $envLines) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path "env:$($matches[1])" -Value $matches[2]
    }
}

$env:PATH = "$qtBin;$env:PATH"

Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }

    cmake --build --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "Build failed" }

    if ($Test) {
        ctest --preset $Preset
        if ($LASTEXITCODE -ne 0) { throw "Tests failed" }
    }
}
finally {
    Pop-Location
}
