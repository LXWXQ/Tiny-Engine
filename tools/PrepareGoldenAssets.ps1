[CmdletBinding()]
param(
    [string]$OutDir = "build-ninja\golden-assets",
    [int]$Triangles = 2000000,
    [string]$Python = "",
    [switch]$Force,
    [switch]$SkipVerify
)

# ---------------------------------------------------------------------------
# Golden-asset preparation (P8-4, decision 149).
#
#   tools\PrepareGoldenAssets.ps1          create what is missing
#   tools\PrepareGoldenAssets.ps1 -Force   rebuild everything (~80 s for 2M tris)
#
# The p6 golden cases render a 2M-triangle height field through the meshlet path,
# which needs a generated .obj/.scene.json plus a split .idx (116 MB together).
# Those are build products, so they cannot be committed - but they also cannot
# live in build\ either: tools\Validate.ps1 wipes build\ (its own CMake tree)
# before every run, which silently deleted the assets and left the p6 goldens
# unrenderable. They live in build-ninja\golden-assets\ instead, next to the real
# build tree, and this script is the one owner of how they are produced.
#
# ASCII-only on purpose: Windows PowerShell 5.1 reads .ps1 without a BOM as ANSI.
# ---------------------------------------------------------------------------

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $repoRoot

function Resolve-Python {
    param([string]$Explicit)
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) { return $Explicit }
    if (-not [string]::IsNullOrWhiteSpace($env:DSH_PYTHON)) { return $env:DSH_PYTHON }
    foreach ($candidate in @("python", "python3")) {
        $found = Get-Command $candidate -ErrorAction SilentlyContinue
        if ($found) { return $found.Source }
    }
    $bundled = "C:\Users\Admin\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
    if (Test-Path -LiteralPath $bundled) { return $bundled }
    return ""
}

if (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $repoRoot $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$scenePath = Join-Path $OutDir "p6-2m.scene.json"
$objPath = Join-Path $OutDir "p6-2m.obj"
$idxPath = Join-Path $OutDir "p6-2m.idx"
$emptyScenePath = Join-Path $OutDir "p6-empty.scene.json"
$teapotIdxPath = Join-Path $OutDir "teapot_v2.idx"

# The empty scene is a two-line JSON document; regenerate it if a clean removed it.
if ($Force -or -not (Test-Path -LiteralPath $emptyScenePath)) {
    $empty = '{' + "`n" + '    "entities": [],' + "`n" + '    "sceneComponents": [],' + "`n" + '    "version": 1' + "`n" + '}' + "`n"
    Set-Content -LiteralPath $emptyScenePath -Value $empty -NoNewline -Encoding ASCII
    Write-Host "[golden-assets] scene: $emptyScenePath"
}

if ($Force -or -not ((Test-Path -LiteralPath $objPath) -and (Test-Path -LiteralPath $scenePath))) {
    $pythonExe = Resolve-Python -Explicit $Python
    if ([string]::IsNullOrWhiteSpace($pythonExe)) { throw "GenerateLargeScene.py needs Python (set -Python or DSH_PYTHON)." }
    & $pythonExe (Join-Path $repoRoot "tools\GenerateLargeScene.py") --tris $Triangles --name "p6-2m" --out-dir $OutDir
    if ($LASTEXITCODE -ne 0) { throw "GenerateLargeScene.py failed ($LASTEXITCODE)" }
}
else {
    Write-Host "[golden-assets] keep existing p6-2m.obj / p6-2m.scene.json"
}

$splitter = Join-Path $OutDir "meshlet_split.exe"
if (-not (Test-Path -LiteralPath $splitter)) {
    $built = Join-Path $repoRoot "build\meshlet\meshlet_split.exe"
    if (-not (Test-Path -LiteralPath $built)) {
        Write-Host "[golden-assets] building the offline splitter (tools\meshlet\build.ps1)"
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot "tools\meshlet\build.ps1") | Out-Null
        if (-not (Test-Path -LiteralPath $built)) { throw "meshlet_split.exe was not built at $built" }
    }
    Copy-Item -LiteralPath $built -Destination $splitter -Force
    Write-Host "[golden-assets] splitter: $splitter"
}

$jobs = @(
    @{ Input = $objPath; Output = $idxPath; Label = "p6-2m" },
    @{ Input = (Join-Path $repoRoot "Resources\Models\teapot.obj"); Output = $teapotIdxPath; Label = "teapot" }
)
foreach ($job in $jobs) {
    if (-not $Force -and (Test-Path -LiteralPath $job.Output)) {
        Write-Host ("[golden-assets] keep existing {0}" -f $job.Output)
        continue
    }
    if (-not (Test-Path -LiteralPath $job.Input)) { throw "missing source mesh: $($job.Input)" }
    $splitArgs = @("--input", $job.Input, "--output", $job.Output)
    if (-not $SkipVerify) { $splitArgs += "--verify" }
    Write-Host ("[golden-assets] splitting {0} -> {1}" -f $job.Label, $job.Output)
    & $splitter @splitArgs
    if ($LASTEXITCODE -ne 0) { throw ("meshlet_split failed for {0} ({1})" -f $job.Label, $LASTEXITCODE) }
}

$missing = @()
foreach ($required in @($scenePath, $objPath, $idxPath, $emptyScenePath, $teapotIdxPath)) {
    if (-not (Test-Path -LiteralPath $required)) { $missing += $required }
}
if ($missing.Count -gt 0) {
    Write-Host "[golden-assets] MISSING:"
    $missing | ForEach-Object { Write-Host ("  " + $_) }
    exit 1
}
$total = (@($scenePath, $objPath, $idxPath, $emptyScenePath, $teapotIdxPath) | ForEach-Object { (Get-Item -LiteralPath $_).Length } | Measure-Object -Sum).Sum
Write-Host ("[golden-assets] ready | dir={0} | bytes={1}" -f $OutDir, $total)
exit 0
