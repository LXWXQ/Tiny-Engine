[CmdletBinding()]
param(
    [string]$BuildDir = "build-ninja",
    [string]$Config = "Release"
)

# ---------------------------------------------------------------------------
# R1 B20: every registered effect must own its ON/OFF golden pair.
#
# The effect registry (src/Render/EffectRegistry.cpp) is the single authority:
# tools\Golden.ps1 -AutoEffectCases materialises the very same list, so this
# check catches "someone added an effect but forgot the goldens" before a push.
#
# ASCII-only on purpose: Windows PowerShell 5.1 reads .ps1 without a BOM as ANSI.
# ---------------------------------------------------------------------------

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $repoRoot

$exe = Join-Path $repoRoot (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
if (-not (Test-Path -LiteralPath $exe)) { throw "missing $exe" }

$dumpArgs = @("--scene", "tools\scenes\showcase\showcase.scene.json",
              "--set", "r.render.noWater=true", "--selftest", "2", "--dump-effects")
$dumpOut = @(& $exe @dumpArgs 2>&1 | ForEach-Object { "$_" })

$effects = 0
$cases = 0
$missing = @()
foreach ($line in $dumpOut) {
    if ($line -notmatch '^\[effects\] id=') { continue }
    $id = if ($line -match 'id=(\S+)') { $Matches[1] } else { "" }
    $cvar = if ($line -match 'cvar=(\S+)') { $Matches[1] } else { "-" }
    if ([string]::IsNullOrWhiteSpace($id)) { continue }
    $effects += 1
    if ($cvar -eq "-" -or $cvar -eq "") { continue }
    foreach ($mode in @("on", "off")) {
        $cases += 1
        $rel = "tools\golden\p9\p9-effect-$id-$mode.png"
        $full = Join-Path $repoRoot $rel
        if (-not (Test-Path -LiteralPath $full)) { $missing += $rel }
    }
}

if ($missing.Count -gt 0) {
    foreach ($rel in $missing) { Write-Host "[effect-golden] MISSING $rel" }
    Write-Host ("[effect-golden] FAIL | effects={0} cases={1} missing={2}" -f $effects, $cases, $missing.Count)
    Write-Host "[effect-golden] fix: tools\Golden.ps1 -Update -AutoEffectCases -Phase p9 -BuildDir $BuildDir"
    exit 1
}
Write-Host ("[effect-golden] PASS | effects={0} cases={1} missing=0" -f $effects, $cases)
exit 0
