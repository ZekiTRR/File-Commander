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
The presets do not enable CMAKE_EXPORT_COMPILE_COMMANDS, and MSVC PCH flags
(/Yu, /FI for cmake_pch.hxx) confuse clang-tidy, so this script configures
the msvc-ci preset itself with -DFC_ENABLE_PCH=OFF and
-DCMAKE_EXPORT_COMPILE_COMMANDS=ON whenever compile_commands.json is missing
or still contains PCH flags.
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
$needConfigure = -not (Test-Path $compileDb)
if (-not $needConfigure) {
    # A compile database produced with PCH enabled carries MSVC /Yu and /FI
    # flags (cmake_pch.hxx) that clang-tidy cannot process; reconfigure the
    # tree with PCH off instead of feeding those entries to clang-tidy.
    if (Select-String -Path $compileDb -Pattern 'cmake_pch' -SimpleMatch -Quiet) {
        Write-Warning "compile_commands.json in $BuildDir contains PCH flags - reconfiguring with FC_ENABLE_PCH=OFF."
        $needConfigure = $true
    }
}
if ($needConfigure) {
    Push-Location $root
    try {
        & cmake --preset msvc-ci "-DFC_ENABLE_PCH=OFF" "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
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
