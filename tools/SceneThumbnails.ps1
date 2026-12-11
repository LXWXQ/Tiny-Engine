<#
SceneThumbnails.ps1 - regenerate the thumbnails for tools/scenes/templates/.

Reads the camera entity out of each template JSON (translation + rotation in
radians), converts it into TinyEngine's --camera x,y,z,pitchDeg,yawDeg, renders
one headless frame and writes tools/scenes/templates/thumbnails/<id>.png.

Usage:
  powershell -NoProfile -ExecutionPolicy Bypass -File tools/SceneThumbnails.ps1
  powershell -NoProfile -ExecutionPolicy Bypass -File tools/SceneThumbnails.ps1 -Only blank,showcase
#>
param(
    [string[]] $Only = @('blank', 'showcase', 'terrain', 'water', 'indoor'),
    [string] $BuildDir = 'build-ninja',
    [string] $Config = 'Debug',
    [int] $Frame = 30
)

# -File passes "-Only a,b,c" as one string, so split it again here.
$Only = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $repo "$BuildDir\$Config\TinyEngine.exe"
if (-not (Test-Path $exe)) { throw "engine executable not found: $exe" }

$outDir = Join-Path $repo 'tools/scenes/templates/thumbnails'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$deg = 180.0 / [Math]::PI
$rows = @()

foreach ($id in $Only) {
    $json = Join-Path $repo "tools/scenes/templates/$id.scene.json"
    if (-not (Test-Path $json)) { Write-Warning "skip $id : no $json"; continue }

    $doc = Get-Content $json -Raw -Encoding utf8 | ConvertFrom-Json
    $cam = @($doc.entities | Where-Object { $_.name -eq 'Camera' })[0]
    if ($null -eq $cam) { Write-Warning "skip $id : template has no Camera entity"; continue }

    $t = $cam.translation
    $r = $cam.rotation
    $pitchDeg = [Math]::Round($r[0] * $deg, 2)
    $yawDeg = [Math]::Round($r[1] * $deg, 2)
    $camera = ('{0},{1},{2},{3},{4}' -f $t[0], $t[1], $t[2], $pitchDeg, $yawDeg)

    $rel = "tools/scenes/templates/thumbnails/$id.png"
    $png = Join-Path $repo $rel
    if (Test-Path $png) { Remove-Item $png }
    $args = @('--scene', "tools/scenes/templates/$id.scene.json", '--hidden',
              '--selftest', ($Frame + 10).ToString(),
              '--screenshot', $rel, '--screenshot-frame', $Frame.ToString(),
              '--set', 'r.ui.panels=false',
              # TD-36: 模板场景没有 skybox 实体，天空像素的 albedo 恒为 0 → 背景纯黑。
              # 缩略图这里开物理大气（A15），让缩略图有天空；引擎默认值不动。
              '--set', 'r.atmosphere.enabled=1', '--camera', $camera)
    $proc = Start-Process -FilePath $exe -WorkingDirectory $repo -ArgumentList $args -PassThru -WindowStyle Hidden
    $null = $proc.WaitForExit(120000)
    if (-not $proc.HasExited) { $proc.Kill(); Write-Warning "$id capture timed out" }

    $exists = Test-Path $png
    $rows += [pscustomobject]@{
        Template = $id
        Camera = $camera
        File = if ($exists) { '{0:N0} B' -f (Get-Item $png).Length } else { 'missing' }
    }
    Write-Host ("[thumb] {0,-10} camera={1} -> {2}" -f $id, $camera, $(if ($exists) { $rel } else { 'FAILED' }))
}

$rows | Format-Table -AutoSize
Write-Host "thumbnails: tools/scenes/templates/thumbnails/" -ForegroundColor Green