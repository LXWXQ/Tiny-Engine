<#
.SYNOPSIS
    B6 (decision 192) camera bookmark regression: does replaying a bookmark
    reproduce the frame it was saved from?

.DESCRIPTION
    Three engine runs, all with TAA and SSAO switched off so the renderer is
    deterministic (with them on, two identical runs already differ by up to 8
    levels, which would hide a real pose drift):

      1. screenshot with --camera 0,3.6,-14,35,45          -> camera.png
      2. same camera plus --bookmark-save <name>           -> saved.png
      3. screenshot with --bookmark <name>, no --camera    -> replay.png

    camera.png vs replay.png must agree within 1 per channel - that is the card
    criterion. Run 2 also proves the file is written, run 3 proves the pose
    survives the JSON round trip.

    Exits 0 on success, 1 when the frames drift, 2 on a setup/IO problem.
    ASCII-only on purpose: PowerShell 5.1 reads BOM-less scripts as ANSI.
#>
param(
    [string]$BuildDir = "build-ninja",
    [string]$Config = "Debug",
    [string]$Scene = "tools\scenes\showcase\showcase.scene.json",
    [string]$Camera = "0,3.6,-14,35,45",
    [string]$Name = "ci-bookmark",
    [string]$WorkDir = ".tmp\bookmark-check",
    [int]$Frame = 11,
    [int]$Frames = 12,
    [double]$MaxMean = 0.01,
    [switch]$Keep
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $repoRoot (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
if (-not (Test-Path $exe)) {
    Write-Host "[bookmark] engine not found: $exe (build first)" -ForegroundColor Red
    exit 2
}

$work = Join-Path $repoRoot $WorkDir
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
New-Item -ItemType Directory -Force -Path $work | Out-Null

$bookmarkFile = Join-Path $work "camera-bookmarks.json"
$shotA = Join-Path $work "camera.png"
$shotB = Join-Path $work "saved.png"
$shotC = Join-Path $work "replay.png"

# Deterministic capture: no temporal accumulation, no screen-space AO.
$deterministic = @(
    "--set", "r.ui.panels=false",
    "--set", "r.render.noTaa=true",
    "--set", "r.render.noSsao=true"
)

function Invoke-Engine {
    param([string]$Label, [string[]]$ExtraArgs, [string]$Screenshot, [string]$LogName)
    $arguments = @("--scene", $Scene, "--selftest", "$Frames", "--screenshot", $Screenshot,
                   "--screenshot-frame", "$Frame") + $deterministic + $ExtraArgs
    $log = Join-Path $work $LogName
    Push-Location $repoRoot
    try {
        & $exe @arguments 2>&1 | Out-File -FilePath $log -Encoding UTF8
    } finally {
        Pop-Location
    }
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[bookmark] $Label failed (exit $LASTEXITCODE), see $log" -ForegroundColor Red
        exit 2
    }
    if (-not (Test-Path $Screenshot)) {
        Write-Host "[bookmark] $Label produced no screenshot: $Screenshot" -ForegroundColor Red
        exit 2
    }
    return Get-Content $log
}

Write-Host "[bookmark] 1/3 ground truth (--camera $Camera)" -ForegroundColor Cyan
$null = Invoke-Engine -Label "camera capture" -ExtraArgs @("--camera", $Camera) -Screenshot $shotA -LogName "1-camera.log"

Write-Host "[bookmark] 2/3 saving bookmark '$Name'" -ForegroundColor Cyan
$saveLines = Invoke-Engine -Label "bookmark save" -ExtraArgs @("--camera", $Camera, "--bookmark-save", $Name, "--bookmarks-file", $bookmarkFile) -Screenshot $shotB -LogName "2-save.log"
# The engine reports the stored pose; matching on "name=<name>" keeps this ASCII-only.
$savedLine = $saveLines | Select-String -SimpleMatch ("name=" + $Name) | Select-Object -First 1
if (-not $savedLine) {
    Write-Host "[bookmark] save did not report the stored bookmark, see $work\2-save.log" -ForegroundColor Red
    exit 2
}

if (-not (Test-Path $bookmarkFile)) {
    Write-Host "[bookmark] bookmark file missing: $bookmarkFile" -ForegroundColor Red
    exit 2
}
$table = Get-Content $bookmarkFile -Raw | ConvertFrom-Json
$names = @($table.bookmarks | ForEach-Object { $_.name })
if ($names -notcontains $Name) {
    Write-Host "[bookmark] '$Name' not found in $bookmarkFile (has: $($names -join ', '))" -ForegroundColor Red
    exit 2
}
$entry = $table.bookmarks | Where-Object { $_.name -eq $Name } | Select-Object -First 1
if (-not $entry.position -or -not $entry.rotation) {
    Write-Host "[bookmark] stored entry has no pose (position/rotation missing)" -ForegroundColor Red
    exit 2
}

Write-Host "[bookmark] 3/3 replaying bookmark '$Name'" -ForegroundColor Cyan
$replayLines = Invoke-Engine -Label "bookmark replay" -ExtraArgs @("--bookmark", $Name, "--bookmarks-file", $bookmarkFile) -Screenshot $shotC -LogName "3-replay.log"
$replayedLine = $replayLines | Select-String -SimpleMatch ("name=" + $Name) | Select-Object -First 1
if (-not $replayedLine) {
    Write-Host "[bookmark] replay did not apply the bookmark, see $work\3-replay.log" -ForegroundColor Red
    exit 2
}

$diffScript = Join-Path $repoRoot "tools\image_diff.py"
Write-Host "[bookmark] comparing camera.png vs replay.png (per-channel delta must stay <= 1)" -ForegroundColor Cyan
Push-Location $repoRoot
try {
    $diffJson = & python "-X" "utf8" $diffScript --baseline $shotA --current $shotC --threshold 1 --max-mean $MaxMean --max-over8-percent 0 --json
} finally {
    Pop-Location
}
$diffExit = $LASTEXITCODE
$diffSummary = $null
try { $diffSummary = ($diffJson | Out-String | ConvertFrom-Json) } catch { }

# image_diff's own exit code already covers mean/over8; the card criterion is
# stricter ("max delta <= 1"), so re-assert it on the reported peak.
$peak = -1
if ($diffSummary -ne $null -and $diffSummary.PSObject.Properties.Name -contains "max_diff") {
    $peak = [double]$diffSummary.max_diff
}
if ($diffExit -eq 0 -and $peak -gt 1) {
    Write-Host "[bookmark] peak delta $peak exceeds the 1-level budget" -ForegroundColor Red
    $diffExit = 1
}

if ($diffExit -ne 0) {
    Write-Host "[bookmark] FAIL: replay drifted from the saved pose (images kept in $work)" -ForegroundColor Red
    exit 1
}

if (-not $Keep) {
    Remove-Item $work -Recurse -Force
}

Write-Host "[bookmark] PASS: replay reproduces the saved camera (delta <= 1)" -ForegroundColor Green
exit 0