[CmdletBinding()]
param(
    [ValidateSet("Fast", "Standard", "Full")]
    [string]$Mode = "Standard",
    [string]$BuildDir = "build-ninja",
    [string]$Config = "Release",
    [switch]$Build,
    [switch]$Golden,
    [string]$GoldenPhase = "p5,p6,p8",
    [switch]$All,
    [switch]$InstallHooks,
    [switch]$ListSteps,
    [int]$TailLines = 25
)

# One entry point for "did I break something?".
#
# Modes are the gate tiers, and the git hooks in .githooks/ map onto them:
#   Fast     doc system + repository guards            (pre-commit,  ~6 s)
#   Standard Fast + engine self tests                  (pre-push,   ~45 s)
#   Full     Standard + staged golden regression       (before a release/decision)
#
# Rendering checks are deliberately local-only: the golden cases need a Vulkan
# device, which hosted CI runners do not have. The CI workflow therefore runs the
# doc check and the repository guards, which are the checks that can be honest
# without a GPU.
$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $repoRoot

if ($InstallHooks) {
    & git -C $repoRoot config core.hooksPath .githooks
    if ($LASTEXITCODE -ne 0) { throw "git config core.hooksPath failed with exit code $LASTEXITCODE" }
    Write-Host "[precommit] hooks installed: core.hooksPath = .githooks"
    Write-Host "[precommit] pre-commit runs -Mode Fast, pre-push runs -Mode Standard (TINY_PRECOMMIT_FULL=1 -> Full)"
    exit 0
}

$exe = Join-Path $repoRoot (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
$powershell = "powershell"

function New-Step {
    param([string]$Name, [string]$File, [string[]]$Arguments, [string]$Description)
    return [pscustomobject]@{
        Name = $Name
        File = $File
        Arguments = $Arguments
        Description = $Description
    }
}

$fastSteps = @(
    (New-Step -Name "docs" -File $powershell -Arguments @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "DocCheck.ps1")) -Description "documentation system (docs/00-meta/doc-rules.md)"),
    (New-Step -Name "guards" -File $powershell -Arguments (@("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "RepoGuards.ps1")) + $(if ($All) { @("-All") } else { @() })) -Description "probe residue, mixed line endings, BOM drift")
)

$engineSteps = @(
    (New-Step -Name "cvar" -File $exe -Arguments @("--cvar-selftest") -Description "CVar registry + legacy flag alias table"),
    (New-Step -Name "effects" -File $exe -Arguments @("--dump-effects-selftest") -Description "effect registry (R1 B20)"),
    (New-Step -Name "preview-sphere" -File $exe -Arguments @("--dump-preview-selftest") -Description "material preview sphere shading (R3 B16)"),
    (New-Step -Name "presets" -File $exe -Arguments @("--dump-presets-selftest") -Description "preset library round trip (R4 B21)"),
(New-Step -Name "preset-scan" -File $exe -Arguments @("--preset-scan") -Description "on-disk preset assets load back (R1 B21)"),
    (New-Step -Name "component-set" -File $exe -Arguments @("--dump-component-set-selftest") -Description "component set paste + single undo (R4 B5)"),
    (New-Step -Name "assets" -File $exe -Arguments @("--dump-assets-selftest") -Description "asset favorites + grid layout (R4 B22)"),
(New-Step -Name "thumbnails" -File $exe -Arguments @("--thumbnail-selftest") -Description "asset thumbnail cache: key sensitivity / letterbox / silhouette / per-frame cost (R4 B22)"),
(New-Step -Name "water-refract" -File $exe -Arguments @("--water-refract-selftest") -Description "underwater refraction math: vertical / 30deg / critical angle / tilted normal / wave gradient (TD#38)"),
(New-Step -Name "scene-json" -File $exe -Arguments @("--scene-json-selftest") -Description "scene JSON: material diff + terrain sculpt/paint deltas (TD#10)"),
(New-Step -Name "scene-roundtrip" -File $exe -Arguments @("--scene-roundtrip-check", "tools\scenes\fixtures\td10-terrain-paint.scene.json", ".tmp\scene-roundtrip.scene.json") -Description "scene file load -> save keeps sculpt/paint deltas (TD#10)"),
    (New-Step -Name "statreg" -File $exe -Arguments @("--stats-registry-selftest") -Description "stat registry (P8-2)"),
(New-Step -Name "stats-panel" -File $exe -Arguments @("--scene", "tools\scenes\showcase\showcase.scene.json", "--selftest", "20", "--stats-panel-selftest", "--hidden", "--camera", "0,3.6,-14,0,0") -Description "stats panel readout: objects/draws/triangles + per-pass rows vs registry (B23)"),
    (New-Step -Name "cvar-console" -File $exe -Arguments @("--cvar-console-selftest") -Description "console command source + ini (P8-2)"),
    (New-Step -Name "distfield" -File $exe -Arguments @("--distance-field-selftest") -Description "distance-field bake + sample (decision 156)"),
    (New-Step -Name "cli-parser" -File $exe -Arguments @("--cli-parser-selftest") -Description "CLI table-driven parse + help table parity (decision 152)"),
    (New-Step -Name "viewext" -File $exe -Arguments @("--viewext-selftest") -Description "view extensions (P8-3)"),
    (New-Step -Name "meshlet-cull" -File $exe -Arguments @("--meshlet-cull-selftest") -Description "meshlet cull CPU/GPU parity"),
    (New-Step -Name "meshlet-render" -File $exe -Arguments @("--meshlet-render-selftest") -Description "meshlet batch render + pipeline hot recreate (TD-29)"),
    (New-Step -Name "bookmark" -File $exe -Arguments @("--bookmark-selftest") -Description "camera bookmarks: save/reload/overwrite/remove (B6)"),
    (New-Step -Name "selftest" -File $exe -Arguments @("--selftest", "30", "--hidden") -Description "30-frame render self test + validation layers"),
    (New-Step -Name "effect-golden" -File $powershell -Arguments @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "CheckEffectGoldens.ps1"), "-BuildDir", $BuildDir, "-Config", $Config) -Description "every registered effect owns an ON/OFF golden pair (R1 B20)"),
    (New-Step -Name "bookmark-replay" -File $powershell -Arguments @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "BookmarkCheck.ps1"), "-BuildDir", $BuildDir, "-Config", $Config) -Description "replayed camera bookmark reproduces the saved frame (B6, delta <= 1)"),
    (New-Step -Name "stats-plot" -File $exe -Arguments @("--stats-plot-selftest") -Description "GPU pass curve ring buffer: wraparound / average / peak / CSV (B7)"),
    (New-Step -Name "particle-curve" -File $exe -Arguments @("--particle-curve-selftest") -Description "particle gradient stops + size curve + 31 property round trip (B15)"),
(New-Step -Name "command-palette" -File $exe -Arguments @("--command-palette-selftest") -Description "command palette: fuzzy ranking / recents ordering / exec side effects (B24)"),
    (New-Step -Name "stats-plot-csv" -File $powershell -Arguments @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "StatsPlotCheck.ps1"), "-BuildDir", $BuildDir, "-Config", $Config, "-Frames", "120") -Description "curve CSV agrees with gpu_timing.csv within 0.2 ms (B7)"),
    (New-Step -Name "effect-budget" -File $powershell -Arguments @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "EffectBudgetCheck.ps1"), "-BuildDir", $BuildDir, "-Config", $Config, "-Frames", "120") -Description "per-pass GPU ms against baseline, tolerance 25% (G2)")

)

$buildStep = New-Step -Name "build" -File "cmd" -Arguments @("/c", ("call ""C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"" >nul && ninja -C " + $BuildDir + " -f build-" + $Config + ".ninja")) -Description "incremental " + $Config + " build"

$goldenStep = New-Step -Name "golden" -File $powershell -Arguments @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "Golden.ps1"), "-Phase", $GoldenPhase, "-BuildDir", $BuildDir, "-Config", $Config) -Description "staged golden regression (" + $GoldenPhase + ")"

$steps = @()
$steps += $fastSteps
if ($Mode -ne "Fast") { $steps += $engineSteps }
if ($Build) { $steps += $buildStep }
if ($Golden -or $Mode -eq "Full") { $steps += $goldenStep }

if ($ListSteps) {
    Write-Host ("[precommit] mode={0} steps={1}" -f $Mode, $steps.Count)
    foreach ($s in $steps) {
        Write-Host ("  {0,-14} {1}" -f $s.Name, $s.Description)
    }
    Write-Host ("  exe: {0} ({1})" -f $exe, $(if (Test-Path -LiteralPath $exe) { "found" } else { "MISSING" }))
    exit 0
}

$logDir = Join-Path $repoRoot (Join-Path $BuildDir "precommit")
New-Item -ItemType Directory -Force -Path $logDir | Out-Null

$failed = @()
$started = Get-Date
$index = 0
foreach ($step in $steps) {
    $index++
    $out = Join-Path $logDir ($step.Name + ".out.txt")
    if ((Test-Path -LiteralPath $step.File) -eq $false -and -not [System.IO.Path]::IsPathRooted($step.File) -and $step.File -eq "cmd") {
        # "cmd" is resolved from PATH below.
    } elseif ($step.File -eq $exe -and -not (Test-Path -LiteralPath $exe)) {
        $failed += ("step=" + $step.Name + " (missing binary: " + $exe + ")")
        Write-Host ("[precommit] FAIL {0,-14} binary missing: {1}" -f $step.Name, $exe)
        continue
    }
    $stepStart = Get-Date
    # Native invocation with splatting: Start-Process joins -ArgumentList
    # without quoting, which breaks every path under "Vs code Demo".
    # Native stderr under ErrorActionPreference=Stop would become a terminating
    # NativeCommandError, hiding the step's real exit code and log.
    $savedEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $step.File @($step.Arguments) > $out 2>&1
    $code = $LASTEXITCODE
    $ErrorActionPreference = $savedEap
    if ($null -eq $code) { $code = 0 }
    $seconds = ((Get-Date) - $stepStart).TotalSeconds
    if ($code -eq 0) {
        Write-Host ("[precommit] PASS {0,-14} {1,6:N1}s  {2}" -f $step.Name, $seconds, $step.Description)
    } else {
        Write-Host ("[precommit] FAIL {0,-14} {1,6:N1}s  exit={2}  {3}" -f $step.Name, $seconds, $code, $step.Description)
        if (Test-Path -LiteralPath $out) {
            $lines = @(Get-Content -LiteralPath $out -Tail $TailLines)
            if ($lines.Count -gt 0) {
                Write-Host "  --- last lines ---"
                foreach ($line in $lines) { Write-Host ("  " + $line) }
            }
        }
        $failed += ("step=" + $step.Name + " exit=" + $code)
    }
}

$elapsed = ((Get-Date) - $started).TotalSeconds
$passed = $steps.Count - $failed.Count
$summary = ("[precommit] mode={0} steps={1} passed={2} failed={3} elapsed={4:N1}s" -f $Mode, $steps.Count, $passed, $failed.Count, $elapsed)
Write-Host $summary
if ($failed.Count -gt 0) {
    Write-Host ("[precommit] FAILED: " + ($failed -join "; "))
    exit 1
}
Write-Host "[precommit] PASS"
exit 0
