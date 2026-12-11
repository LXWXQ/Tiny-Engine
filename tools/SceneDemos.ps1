<#
.SYNOPSIS
G4: every effect reproducible with one command (demo scene pack index + verification).

.DESCRIPTION
The table lives in tools/templates/scene-demos.csv (UTF-8, Chinese notes) and is the single
place that answers "how do I see effect X": effect id, the scene that carries the needed
component (or showcase when the effect is a pure switch), extra CLI args, and what to look at.

Why not one brand-new scene file per effect: most effects are CVar switches already visible in
showcase, so a per-effect copy would be showcase with one flag flipped and would drift away.
The scenes reused here are exactly the ones that carry a component (fog volume, decal, post
volume, weather, contact probe), so every row is also a scene a human can open in the editor.

Usage:
  tools\SceneDemos.ps1 -List                # one command line per effect
  tools\SceneDemos.ps1                      # verify: run every row, assert capture not black
  tools\SceneDemos.ps1 -Effect decals       # one effect
  tools\SceneDemos.ps1 -Markdown            # markdown table for README / taskbook

Exit codes: 0 pass, 1 assertion failed, 2 run failed.
#>
[CmdletBinding()]
param(
    [string]$BuildDir = "build-ninja",
    [ValidateSet("Debug", "Release", "RelWithDebInfo")][string]$Config = "Debug",
    [string]$OutDir = ".tmp/scene-demos",
    [string]$Effect,
    [switch]$List,
    [switch]$Markdown,
    [switch]$Update
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
$csv = Join-Path $root "tools/templates/scene-demos.csv"
if (-not (Test-Path $csv)) {
    Write-Host "[scene-demos] missing table: $csv"
    exit 2
}
$demos = @(Import-Csv $csv -Encoding UTF8)
if ($Effect) {
    $demos = @($demos | Where-Object { $_.id -eq $Effect })
    if ($demos.Count -eq 0) {
        Write-Host "[scene-demos] unknown effect '$Effect'"
        exit 2
    }
}

function Get-Args([string]$text) {
    if ([string]::IsNullOrWhiteSpace($text)) { return @() }
    return @($text.Trim() -split "\s+")
}

function Join-Command($d) {
    $extra = if ([string]::IsNullOrWhiteSpace($d.args)) { "" } else { " " + $d.args }
    "TinyEngine.exe --scene $($d.scene) --camera 0,3.6,-14,12,135$extra --set r.ui.panels=false --selftest 40 --screenshot <out.png>"
}

if ($List) {
    foreach ($d in $demos) {
        Write-Host ("[scene-demos] {0,-11} {1}" -f $d.id, (Join-Command $d))
    }
    exit 0
}

if ($Update) {
    $headerTpl = Join-Path $root "tools/templates/scene-demos.header.md"
    $footerTpl = Join-Path $root "tools/templates/scene-demos.footer.md"
    $docPath = Join-Path $root "docs/50-validation/scene-demos.md"
    $rows = New-Object System.Collections.Generic.List[string]
    foreach ($d in $demos) {
        $extra = if ([string]::IsNullOrWhiteSpace($d.args)) { "-" } else { "``" + $d.args + "``" }
        $rows.Add(("| ``{0}`` | ``{1}`` | {2} | {3} |" -f $d.id, $d.scene, $extra, $d.note))
    }
    $md = New-Object System.Collections.Generic.List[string]
    if (Test-Path $headerTpl) {
        $tpl = Get-Content $headerTpl -Raw -Encoding UTF8
        $tpl = $tpl.Replace("__GENERATED__", (Get-Date -Format "yyyy-MM-dd HH:mm")).Replace("__DATE__", (Get-Date -Format "yyyy-MM-dd"))
        $tpl = $tpl.Replace("__SIZE__", "$($rows.Count + 30)")
        foreach ($line in ($tpl -split "`r?`n")) { $md.Add($line) }
    }
    foreach ($r in $rows) { $md.Add($r) }
    if (Test-Path $footerTpl) {
        foreach ($line in ((Get-Content $footerTpl -Raw -Encoding UTF8) -split "`r?`n")) { $md.Add($line) }
    }
    [IO.File]::WriteAllText($docPath, (($md -join "`r`n") + "`r`n"), (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "[scene-demos] doc -> docs/50-validation/scene-demos.md ($($rows.Count) rows)"
    exit 0
}

if ($Markdown) {
    Write-Host "| Effect | Scene | Extra args | What it shows |"
    Write-Host "|---|---|---|---|"
    foreach ($d in $demos) {
        $extra = if ([string]::IsNullOrWhiteSpace($d.args)) { "-" } else { "``" + $d.args + "``" }
        Write-Host ("| ``{0}`` | ``{1}`` | {2} | {3} |" -f $d.id, $d.scene, $extra, $d.note)
    }
    exit 0
}

if (-not (Test-Path $exe)) {
    Write-Host "[scene-demos] missing engine: $exe (build $Config first)"
    exit 2
}
$outDirFull = Join-Path $root $OutDir
New-Item -ItemType Directory -Force -Path $outDirFull | Out-Null
Add-Type -AssemblyName System.Drawing

$failures = New-Object System.Collections.Generic.List[string]
foreach ($d in $demos) {
    $sceneFull = Join-Path $root $d.scene
    if (-not (Test-Path $sceneFull)) {
        $failures.Add("$($d.id): missing scene $($d.scene)")
        continue
    }
    $png = Join-Path $outDirFull ("demo-" + $d.id + ".png")
    Remove-Item -Force -ErrorAction SilentlyContinue $png
    $arguments = @("--scene", $sceneFull, "--camera", "0,3.6,-14,12,135")
    $arguments += (Get-Args $d.args)
    $arguments += @("--set", "r.ui.panels=false", "--selftest", "40", "--screenshot", $png)
    Push-Location $root
    try { $null = & $exe @arguments 2>&1; $code = $LASTEXITCODE }
    finally { Pop-Location }
    if ($code -ne 0) { $failures.Add("$($d.id): engine exit $code"); continue }
    if (-not (Test-Path $png)) { $failures.Add("$($d.id): no screenshot"); continue }
    $bmp = [System.Drawing.Bitmap]::FromFile($png)
    try {
        $stepX = [math]::Max(1, [int]($bmp.Width / 32))
        $stepY = [math]::Max(1, [int]($bmp.Height / 32))
        $sum = 0L
        $n = 0
        for ($y = 0; $y -lt $bmp.Height; $y += $stepY) {
            for ($x = 0; $x -lt $bmp.Width; $x += $stepX) {
                $c = $bmp.GetPixel($x, $y)
                $sum += [int]$c.R + [int]$c.G + [int]$c.B
                $n++
            }
        }
    }
    finally { $bmp.Dispose() }
    $mean = [math]::Round($sum / [math]::Max(1, $n) / 3.0, 2)
    Write-Host ("[scene-demos] {0,-11} mean={1}" -f $d.id, $mean)
    if ($mean -lt 2.0) { $failures.Add("$($d.id): capture is black (mean $mean)") }
}

Write-Host "[scene-demos] effects=$($demos.Count) out=$OutDir"
if ($failures.Count -gt 0) {
    foreach ($f in $failures) { Write-Host "[scene-demos] FAIL $f" }
    Write-Host "[scene-demos] RESULT: FAIL"
    exit 1
}
Write-Host "[scene-demos] RESULT: PASS"
exit 0