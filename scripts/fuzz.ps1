# Parser fuzz run: builds fuzz_parsers with the ASan preset and runs every
# corpus file in its own process (--one), so a crash cannot hide later files.
# Failures are copied to fuzz-crashes/ with their output and a report.txt.
#
# Example: .\scripts\fuzz.ps1
#          .\scripts\fuzz.ps1 -SkipBuild -TimeoutSec 20
#
# Corpus layout (target = parent directory name):
#   tests/fuzz/corpus/pe/*        -> fuzz_parsers --one pe <file>
#   tests/fuzz/corpus/cab/*       -> ... cab
#   tests/fuzz/corpus/iso/*       -> ... iso
#   tests/fuzz/corpus/gzip/*      -> ... gzip
#   tests/fuzz/corpus/archive/*   -> ... archive:<ext from file name, default zip>
# Regenerate/extend the corpus with: fuzz_parsers --gen-seeds <dir>
# Exit code: 0 = no failures, 1 = at least one crash/timeout.
param(
    [string]$Preset = "msvc-asan",
    [string]$CorpusDir = "",
    [string]$CrashDir = "",
    [int]$TimeoutSec = 10,
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
if (-not $CorpusDir) { $CorpusDir = Join-Path $root "tests/fuzz/corpus" }
if (-not $CrashDir) { $CrashDir = Join-Path $root "fuzz-crashes" }

$vcvars = "E:\Visual Studio\Product\VC\Auxiliary\Build\vcvars64.bat"
$qtBin = "E:\Qt\6.12.0\msvc2022_64\bin"
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found: $vcvars" }

# Import vcvars environment (same pattern as scripts/build.ps1), Qt on PATH.
$envLines = cmd /c "`"$vcvars`" >nul && set"
foreach ($line in $envLines) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path "env:$($matches[1])" -Value $matches[2]
    }
}
$env:PATH = "$qtBin;$env:PATH"
# Leak reports at process exit would mark every file a failure; triage by crash.
$env:ASAN_OPTIONS = "detect_leaks=0"

Push-Location $root
try {
    if (-not $SkipBuild) {
        # FC_BUILD_FUZZ is declared in tests/fuzz/CMakeLists.txt; the top-level
        # hookup (add_subdirectory) must exist for the target to be defined.
        cmake --preset $Preset -DFC_BUILD_FUZZ=ON
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed (is tests/fuzz hooked into the build?)" }
        cmake --build --preset $Preset --target fuzz_parsers
        if ($LASTEXITCODE -ne 0) { throw "Build of fuzz_parsers failed" }
    }

    $exe = Join-Path $root "build/$Preset/tests/fuzz/fuzz_parsers.exe"
    if (-not (Test-Path $exe)) {
        $found = Get-ChildItem (Join-Path $root "build/$Preset") -Recurse -Filter "fuzz_parsers.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $exe = $found.FullName } else { throw "fuzz_parsers.exe not found under build/$Preset (build first or drop -SkipBuild)" }
    }
    if (-not (Test-Path $CorpusDir)) { throw "Corpus directory not found: $CorpusDir" }

    New-Item -ItemType Directory -Force -Path $CrashDir | Out-Null
    $report = @(
        "fuzz_parsers run report"
        "date:      $(Get-Date -Format o)"
        "preset:    $Preset"
        "exe:       $exe"
        "corpus:    $CorpusDir"
        "timeout:   ${TimeoutSec}s per file"
        ""
    )

    $files = Get-ChildItem $CorpusDir -Recurse -File | Sort-Object FullName
    $okCount = 0; $failCount = 0; $skipCount = 0

    foreach ($file in $files) {
        $area = $file.Directory.Name.ToLowerInvariant()
        # if/elseif, not switch: `continue` inside a switch would only
        # continue the switch, not this foreach (learned the hard way).
        $target = $null
        if ($area -eq "pe") { $target = "pe" }
        elseif ($area -eq "cab") { $target = "cab" }
        elseif ($area -eq "iso") { $target = "iso" }
        elseif ($area -eq "gzip") { $target = "gzip" }
        elseif ($area -eq "archive") {
            $ext = $file.Extension.TrimStart('.').ToLowerInvariant()
            if ($ext -in @("zip","7z","tar","tgz","gz","xz","bz2","rar","cab","iso")) {
                $target = "archive:$ext"
            } else { $target = "archive:zip" }
        }
        if ($null -eq $target) {
            $skipCount++
            $report += "SKIP (unknown corpus area '$area') $($file.FullName)"
            Write-Host "SKIP $($file.FullName) (unknown area '$area')"
            continue
        }

        $outFile = Join-Path $env:TEMP "fuzz-out-$([guid]::NewGuid().ToString('N')).log"
        $errFile = Join-Path $env:TEMP "fuzz-err-$([guid]::NewGuid().ToString('N')).log"
        try {
            # Quote the path: PS 5.1 Start-Process joins ArgumentList with spaces.
            $proc = Start-Process -FilePath $exe -ArgumentList @("--one", $target, "`"$($file.FullName)`"") `
                -NoNewWindow -PassThru `
                -RedirectStandardOutput $outFile -RedirectStandardError $errFile
            $null = $proc.Handle # PS 5.1 quirk: caches the handle so ExitCode populates after WaitForExit(ms)
            $timedOut = -not $proc.WaitForExit($TimeoutSec * 1000)
            if ($timedOut) {
                $proc.Kill(); $proc.WaitForExit()
                $exitCode = "timeout" # ExitCode is unreliable for a killed process
            } else {
                $exitCode = $proc.ExitCode
            }
        } finally {
            $childOut = if (Test-Path $outFile) { Get-Content $outFile -Raw } else { "" }
            $childErr = if (Test-Path $errFile) { Get-Content $errFile -Raw } else { "" }
            Remove-Item $outFile, $errFile -ErrorAction SilentlyContinue -Force
        }

        if ($childOut -match '(?m)^SKIP ') {
            $skipCount++
            $report += "SKIP $target $($file.FullName)"
            Write-Host "SKIP $($file.Name) (reported skipped by harness)"
        } elseif ($timedOut -or $exitCode -ne 0) {
            $failCount++
            $stamp = "target=$target exit=$exitCode timeout=$timedOut file=$($file.FullName)"
            $flatName = ($target -replace '[^A-Za-z0-9]', '_') + "__" + $file.Name
            try { Copy-Item $file.FullName (Join-Path $CrashDir $flatName) -Force }
            catch { Write-Host "WARN could not copy failing input $($file.FullName): $($_.Exception.Message)" }
            @($stamp, "", "--- stdout ---", $childOut, "--- stderr ---", $childErr) |
                Set-Content (Join-Path $CrashDir "$flatName.log") -Encoding UTF8
            $report += "FAIL $stamp (copied to $flatName)"
            Write-Host "FAIL $($file.FullName) exit=$exitCode timeout=$timedOut -> fuzz-crashes/$flatName"
        } else {
            $okCount++
            $report += "OK   $target $($file.FullName)"
            Write-Host "OK   $($file.FullName)"
        }
    }

    $report += @("", "summary: ok=$okCount fail=$failCount skip=$skipCount total=$($files.Count)")
    $report | Set-Content (Join-Path $CrashDir "report.txt") -Encoding UTF8
    Write-Host ""
    Write-Host "Done: ok=$okCount fail=$failCount skip=$skipCount. Report: $CrashDir/report.txt"

    if ($failCount -gt 0) { exit 1 }
}
finally {
    Pop-Location
}
