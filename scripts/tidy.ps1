<#
.SYNOPSIS
Runs clang-tidy over first-party C++ sources using the repo .clang-tidy.

.DESCRIPTION
Collects src/**/*.cpp (excluding third_party) and invokes clang-tidy with
the msvc-ci compile database when available. Exits non-zero when tidy
reports errors. Requires clang-tidy on PATH (LLVM tools); use
-ChocoLLVM or the Visual Studio bundled clang-tidy if present.

.PARAMETER Fix
Pass --fix to let clang-tidy apply autofixes (default off: report only).

.PARAMETER BuildDir
Build directory holding compile_commands.json (default build\msvc-ci).
Run a configure first, e.g. .\scripts\build.ps1 -Preset msvc-ci -ConfigureOnly-ish
or: cmake --preset msvc-ci (compile_commands is enabled in the base preset).
#>
param(
    [switch]$Fix,
    [string]$BuildDir = "build\msvc-ci"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

$tidy = Get-Command clang-tidy -ErrorAction SilentlyContinue
if (-not $tidy) {
    Write-Warning "clang-tidy not found on PATH; install LLVM or add its bin directory to PATH."
    exit 1
}

$compileDb = Join-Path $root "$BuildDir\compile_commands.json"
if (-not (Test-Path $compileDb)) {
    Write-Warning "No compile_commands.json in $BuildDir - configuring first."
    Push-Location $root
    try {
        & cmake --preset msvc-ci
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }
    } finally { Pop-Location }
}

$sources = Get-ChildItem -Path (Join-Path $root "src") -Recurse -Filter *.cpp |
    Where-Object { $_.FullName -notmatch '\\third_party\\' } |
    Select-Object -ExpandProperty FullName

if (-not $sources) {
    Write-Host "No sources found."
    exit 0
}

$tidyArgs = @("-p", $BuildDir)
if ($Fix) { $tidyArgs += "--fix" }
$tidyArgs += $sources

Push-Location $root
try {
    & $tidy.Source @tidyArgs
    $code = $LASTEXITCODE
} finally { Pop-Location }

exit $code
