<#
.SYNOPSIS
B7 regression check: the GPU pass time curves must agree with GpuTimer's own CSV.

.DESCRIPTION
Runs the engine once with --gpu-timing and --stats-plot-export, then compares the
two CSVs row by row on (frame, pass). The curve history and the timer CSV are two
independent copies of the same samples, so any drift means one of the two lost or
duplicated a point.

Pass criterion (taskbook B7): |plot - timing| <= 0.2 ms for every (frame, pass),
identical key sets, at least 3 passes, and at least Frames-2 frames captured.

Exit codes: 0 pass, 1 assertion failed, 2 run failed.
#>
[CmdletBinding()]
param(
    [string]$BuildDir = "build-ninja",
    [ValidateSet("Debug", "Release", "RelWithDebInfo")][string]$Config = "Debug",
    [string]$Scene = "tools/scenes/showcase/showcase.scene.json",
    [int]$Frames = 220,
    [string]$OutDir = ".tmp/stats-plot",
    [double]$MaxDiffMs = 0.2,
    [switch]$SkipRun
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
$outDirFull = Join-Path $root $OutDir
$timingCsv = Join-Path $outDirFull "gpu_timing.csv"
$plotCsv = Join-Path $outDirFull "stats_plot.csv"

if (-not (Test-Path $exe)) {
    Write-Host "[stats-plot] missing engine: $exe (build $Config first)"
    exit 2
}

if (-not $SkipRun) {
    New-Item -ItemType Directory -Force -Path $outDirFull | Out-Null
    Remove-Item -Force -ErrorAction SilentlyContinue $timingCsv, $plotCsv

    $arguments = @(
        "--scene", (Join-Path $root $Scene),
        "--selftest", "$Frames",
        "--set", "r.ui.panels=false",
        "--gpu-timing",
        "--gpu-timing-csv", $timingCsv,
        "--stats-plot-export", $plotCsv
    )
    Push-Location $root
    try {
        $output = & $exe @arguments 2>&1
        $code = $LASTEXITCODE
    }
    finally {
        Pop-Location
    }
    if ($code -ne 0) {
        Write-Host "[stats-plot] engine exited $code"
        $output | Select-Object -Last 12 | ForEach-Object { Write-Host "  $_" }
        exit 2
    }
    $written = $output | Where-Object { "$_" -match "stats_plot\.csv written" }
    if (-not $written) {
        Write-Host "[stats-plot] engine did not write the curve CSV:"
        $output | Where-Object { "$_" -match "stats_plot|gpu_timing" } | ForEach-Object { Write-Host "  $_" }
        exit 2
    }
    Write-Host "[stats-plot] run: $($written -join ' ')"
}

foreach ($path in @($timingCsv, $plotCsv)) {
    if (-not (Test-Path $path)) {
        Write-Host "[stats-plot] missing csv: $path"
        exit 2
    }
}

$timing = Import-Csv $timingCsv
$plot = Import-Csv $plotCsv
if ($timing.Count -eq 0 -or $plot.Count -eq 0) {
    Write-Host "[stats-plot] empty csv (timing=$($timing.Count) plot=$($plot.Count))"
    exit 1
}

$timingMap = @{}
foreach ($row in $timing) { $timingMap["$($row.frame)|$($row.pass)"] = [double]$row.gpu_ms }
$plotMap = @{}
foreach ($row in $plot) { $plotMap["$($row.frame)|$($row.pass)"] = [double]$row.gpu_ms }

$missing = @($timingMap.Keys | Where-Object { -not $plotMap.ContainsKey($_) })
$extra = @($plotMap.Keys | Where-Object { -not $timingMap.ContainsKey($_) })
if ($missing.Count -gt 0 -or $extra.Count -gt 0) {
    Write-Host "[stats-plot] key sets differ: missing=$($missing.Count) extra=$($extra.Count)"
    ($missing + $extra) | Select-Object -First 5 | ForEach-Object { Write-Host "  $_" }
    exit 1
}

$maxDiff = 0.0
$worstKey = ""
foreach ($key in $timingMap.Keys) {
    $diff = [math]::Abs($timingMap[$key] - $plotMap[$key])
    if ($diff -gt $maxDiff) { $maxDiff = $diff; $worstKey = $key }
}

$frameNumbers = @($timing | ForEach-Object { [int]$_.frame } | Sort-Object -Unique)
$passes = @($timing | ForEach-Object { $_.pass } | Sort-Object -Unique)

Write-Host ("[stats-plot] samples {0} | frames {1} ({2}..{3}) | passes {4} | max|diff| {5:f6} ms at {6}" -f `
    $timingMap.Count, $frameNumbers.Count, $frameNumbers[0], $frameNumbers[$frameNumbers.Count - 1], $passes.Count, $maxDiff, $worstKey)

$failures = 0
if ($maxDiff -gt $MaxDiffMs) {
    Write-Host ("[stats-plot] FAIL max|diff| {0:f4} > {1}" -f $maxDiff, $MaxDiffMs)
    $failures++
}
if ($passes.Count -lt 3) {
    Write-Host "[stats-plot] FAIL only $($passes.Count) passes captured"
    $failures++
}
if ($frameNumbers.Count -lt ($Frames - 2)) {
    Write-Host "[stats-plot] FAIL only $($frameNumbers.Count) frames captured (asked $Frames)"
    $failures++
}

if ($failures -ne 0) { exit 1 }
Write-Host "[stats-plot] PASS"
exit 0