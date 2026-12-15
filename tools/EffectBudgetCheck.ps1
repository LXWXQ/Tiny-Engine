<#
.SYNOPSIS
G2: per-effect GPU budget table and regression gate.

.DESCRIPTION
One engine run with --gpu-timing yields the per-frame GPU milliseconds of every pass.
The script aggregates the median per pass (frames after -SkipFrames; median, not mean, because
some passes are bimodal), maps each pass to the effects it serves, writes docs/50-validation/effect-budgets.md together with a baseline
json, and (without -Update) fails when a pass is slower than baseline * -Tolerance.

Budget values come from src/Render/EffectRegistry.cpp (budgetMs) and are targets for
1080p / showcase, not hard limits; the gate compares against the measured baseline so
that machine differences are absorbed by the baseline instead of failing the gate.

Why the default camera and showcase scene: it is the same frame the golden p9-showcase
uses, and it is the only single run where all always-on passes (Lighting / SSAO / SSGI /
TAA / Present ...) are present at once. Passes of effects that are off by default are not
measured here; they are covered by their golden pair (tools/Golden.ps1 -EffectOnly).

Usage:
  tools\EffectBudgetCheck.ps1 -Update             # measure, refresh baseline json + doc
  tools\EffectBudgetCheck.ps1                     # gate: baseline * 1.25
  tools\EffectBudgetCheck.ps1 -Config Release     # gate with Release build

Exit codes: 0 pass, 1 assertion failed, 2 run failed.
#>
# The gate retries the whole measurement up to -Attempts times when a pass exceeds its
# limit: GPU timings are sensitive to transient desktop contention / clock ramp, while a
# real regression fails every attempt.
[CmdletBinding()]
param(
    [string]$BuildDir = "build-ninja",
    [ValidateSet("Debug", "Release", "RelWithDebInfo")][string]$Config = "Debug",
    [string]$Scene = "tools/scenes/showcase/showcase.scene.json",
    [int]$Frames = 120,
    [int]$SkipFrames = 30,
    [double]$Tolerance = 1.25,
    [double]$NoiseFloorMs = 0.02,
    [int]$Attempts = 3,
    [switch]$Update,
    [string]$OutDir = ".tmp/effect-budget"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
$outDirFull = Join-Path $root $OutDir
$timingCsv = Join-Path $outDirFull "gpu_timing.csv"
$baselinePath = Join-Path $root "docs/50-validation/effect-budgets.json"
$docPath = Join-Path $root "docs/50-validation/effect-budgets.md"
$headerTpl = Join-Path $root "tools/templates/effect-budgets.header.md"
$footerTpl = Join-Path $root "tools/templates/effect-budgets.footer.md"

# pass -> effects served + budget ms (budget from src/Render/EffectRegistry.cpp).
# "-" means: no 1:1 effect budget (infrastructure pass), baseline gate still applies.
$passInfo = [ordered]@{
    "Lighting"      = @{ effects = "atmosphere, decals"; budget = 1.80 }
    "SSAO"          = @{ effects = "ssao, contact";      budget = 0.25 }
    "SSAOBlur"      = @{ effects = "ssao";               budget = 0.25 }
    "SSGI"          = @{ effects = "ssgi";               budget = 1.50 }
    "SunFlare"      = @{ effects = "sun";                budget = 0.12 }
    "TAA"           = @{ effects = "taa";                budget = 0.20 }
    "Present"       = @{ effects = "vignette, lenschroma, lensdirt"; budget = 0.60 }
    "PresentTransition" = @{ effects = "-";              budget = 0.10 }
    "Geometry"      = @{ effects = "-";                  budget = 3.00 }
    "Shadow"        = @{ effects = "-";                  budget = 2.00 }
    "Vegetation"    = @{ effects = "-";                  budget = 0.80 }
    "Particle"      = @{ effects = "rain, snow, embers, smoke, lightning"; budget = 0.35 }
    "Glass"         = @{ effects = "-";                  budget = 0.30 }
    "SceneGpuCull"  = @{ effects = "-";                  budget = 0.60 }
    "TerrainGpuSelection" = @{ effects = "-";            budget = 0.40 }
}

if (-not (Test-Path $exe)) {
    Write-Host "[effect-budget] missing engine: $exe (build $Config first)"
    exit 2
}

New-Item -ItemType Directory -Force -Path $outDirFull | Out-Null
function Measure-Passes {
    Remove-Item -Force -ErrorAction SilentlyContinue $timingCsv

    $arguments = @(
        "--scene", (Join-Path $root $Scene),
        "--camera", "0,3.6,-14,12,135",
        "--selftest", "$Frames",
        "--set", "r.ui.panels=false",
        "--gpu-timing",
        "--gpu-timing-csv", $timingCsv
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
        Write-Host "[effect-budget] engine exited $code"
        $output | Select-Object -Last 10 | ForEach-Object { Write-Host "  $_" }
        exit 2
    }
    if (-not (Test-Path $timingCsv)) {
        Write-Host "[effect-budget] engine did not write $timingCsv"
        exit 2
    }

    $rows = Import-Csv $timingCsv
    if (-not $rows -or $rows.Count -eq 0) {
        Write-Host "[effect-budget] empty timing csv"
        exit 2
    }
    $cols = $rows[0].PSObject.Properties.Name
    if (-not (($cols -contains "frame") -and ($cols -contains "pass") -and ($cols -contains "gpu_ms"))) {
        Write-Host "[effect-budget] unexpected csv header: $($cols -join ', ')"
        exit 2
    }

    $byPass = @{}
    foreach ($r in $rows) {
        if ([int]$r.frame -lt $SkipFrames) { continue }
        $name = "$($r.pass)"
        if (-not $byPass.ContainsKey($name)) { $byPass[$name] = New-Object System.Collections.Generic.List[double] }
        $byPass[$name].Add([double]$r.gpu_ms)
    }
    if ($byPass.Count -lt 5) {
        Write-Host "[effect-budget] only $($byPass.Count) passes in csv"
        exit 2
    }

    $script:measured = [ordered]@{}
    foreach ($name in $passInfo.Keys) {
        if (-not $byPass.ContainsKey($name)) { continue }
        $vals = $byPass[$name]
        if ($vals.Count -eq 0) { continue }
        # 中位数而不是均值：Present 这类 Pass 是双峰的（走后期分流 vs 直接拷贝），
        # 少量重帧就能把均值从 0.075 抬到 0.168，同一份代码时红时绿。中位数 = 典型帧成本。
        $sorted = [double[]]$vals.ToArray()
        [Array]::Sort($sorted)
        $n = $sorted.Count
        $median = if (($n % 2) -eq 1) { $sorted[[int](($n - 1) / 2)] }
                  else { ($sorted[[int]($n / 2) - 1] + $sorted[[int]($n / 2)]) / 2.0 }
        $script:measured[$name] = [math]::Round($median, 3)
    }
    if ($script:measured.Count -lt 5) {
        Write-Host "[effect-budget] matched only $($script:measured.Count) known passes"
        exit 2
    }
}

if ($Update) {
    Measure-Passes
    $measured = $script:measured
    $baseline = [ordered]@{}
    foreach ($name in $measured.Keys) { $baseline[$name] = $measured[$name] }
    $json = [ordered]@{
        note      = "G2 per-pass GPU budget baseline (ms, 1080p / showcase / camera 0,3.6,-14,12,135, median after frame 30)"
        generated = (Get-Date -Format "yyyy-MM-dd HH:mm")
        config    = $Config
        tolerance = $Tolerance
        baselines = $baseline
    }
    [IO.File]::WriteAllText($baselinePath, ($json | ConvertTo-Json -Depth 4), (New-Object System.Text.UTF8Encoding($false)))

    $md = New-Object System.Collections.Generic.List[string]
    if (Test-Path $headerTpl) {
        $tpl = Get-Content $headerTpl -Raw -Encoding UTF8
        $tpl = $tpl.Replace("__GENERATED__", $json.generated).Replace("__CONFIG__", $Config)
        $tpl = $tpl.Replace("__DATE__", (Get-Date -Format "yyyy-MM-dd"))
        foreach ($line in ($tpl -split "`r?`n")) { $md.Add($line) }
    }
    else {
        $md.Add("# Per-effect GPU budgets")
        $md.Add("")
    }
    foreach ($name in $measured.Keys) {
        $budget = $passInfo[$name].budget
        $effects = $passInfo[$name].effects
        $mean = $measured[$name]
        $budgetText = if ($null -ne $budget) { "{0:0.00}" -f [double]$budget } else { "-" }
        $ratio = if ($null -ne $budget -and [double]$budget -gt 0) { "{0:P0}" -f ($mean / [double]$budget) } else { "-" }
        $md.Add("| $effects | $name | $budgetText | $("{0:0.000}" -f $mean) | $ratio |")
    }
    if (Test-Path $footerTpl) {
        foreach ($line in ((Get-Content $footerTpl -Raw -Encoding UTF8) -split "`r?`n")) { $md.Add($line) }
    }
    [IO.File]::WriteAllText($docPath, (($md -join "`r`n") + "`r`n"), (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "[effect-budget] updated baseline ($($measured.Count) passes) -> $baselinePath"
    Write-Host "[effect-budget] updated doc -> $docPath"
}

if (-not (Test-Path $baselinePath)) {
    Write-Host "[effect-budget] no baseline; run with -Update first"
    exit 2
}
$saved = (Get-Content $baselinePath -Raw -Encoding UTF8 | ConvertFrom-Json).baselines
$maxAttempts = [math]::Max(1, $Attempts)
$failures = New-Object System.Collections.Generic.List[string]
for ($attempt = 1; $attempt -le $maxAttempts; $attempt++) {
    Measure-Passes
    $measured = $script:measured
    $failures = New-Object System.Collections.Generic.List[string]
    foreach ($name in $measured.Keys) {
        $prop = $saved.PSObject.Properties[$name]
        if (-not $prop) { continue }
        $base = [double]$prop.Value
        $now = $measured[$name]
        $limit = $base * $Tolerance + $NoiseFloorMs
        if ($now -gt $limit) {
            $failures.Add(("{0}: measured {1:0.000} ms > baseline {2:0.000} ms x {3}" -f $name, $now, $base, $Tolerance))
        }
    }
    if ($failures.Count -eq 0) { break }
    if ($attempt -lt $maxAttempts) {
        Write-Host "[effect-budget] attempt $attempt/$maxAttempts failed (retrying):"
        foreach ($f in $failures) { Write-Host "[effect-budget]   $f" }
    }
}
Write-Host "[effect-budget] passes=$($measured.Count) tolerance=$Tolerance config=$Config"
if ($failures.Count -gt 0) {
    foreach ($f in $failures) { Write-Host "[effect-budget] FAIL $f" }
    Write-Host "[effect-budget] RESULT: FAIL"
    exit 1
}
Write-Host "[effect-budget] RESULT: PASS"
exit 0

