<#
SceneThumbnails.ps1 - regenerate the thumbnails for tools/scenes/{templates,showcase}/.

Reads the camera entity out of each scene JSON (translation + rotation in
radians) and feeds it straight into TinyEngine's --camera x,y,z,pitch,yaw,
which is radians for pitch/yaw too (docs/50-validation/cli-reference.md: the
values reach CameraController::cameraForward unchanged, NOT degrees), renders
one headless frame and writes <scene dir>/thumbnails/<id>.png.

Usage:
  powershell -NoProfile -ExecutionPolicy Bypass -File tools/SceneThumbnails.ps1
  powershell -NoProfile -ExecutionPolicy Bypass -File tools/SceneThumbnails.ps1 -Only blank,showcase,lake-valley
#>
param(
    [string[]] $Only = @('blank', 'showcase', 'terrain', 'water', 'indoor', 'lake-valley'),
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

$sceneDirs = @('tools/scenes/templates', 'tools/scenes/showcase')
$rows = @()

# Thumbnails must show what SceneDemos.ps1 shows: when tools/templates/scene-demos.csv has a row for the
# same id, feed that row's extra args to the engine as well. The --camera pair is stripped (the camera
# comes from the scene's Camera entity, which is what the CSV's --camera repeats).
$demoArgs = @{}
$demoCsv = Join-Path $repo 'tools/templates/scene-demos.csv'
if (Test-Path $demoCsv) {
    foreach ($row in (Import-Csv $demoCsv -Encoding UTF8)) {
        $tokens = @()
        if (-not [string]::IsNullOrWhiteSpace($row.args)) { $tokens = @($row.args.Trim() -split '\s+') }
        $kept = New-Object System.Collections.Generic.List[string]
        for ($i = 0; $i -lt $tokens.Count; $i++) {
            if ($tokens[$i] -eq '--camera') { $i++; continue }
            $kept.Add($tokens[$i])
        }
        $demoArgs[$row.id] = $kept.ToArray()
    }
}

foreach ($id in $Only) {
    # A scene id lives in templates/ (baseline scenes) or showcase/ (showcase scenes).
    $dir = $null
    foreach ($d in $sceneDirs) {
        if (Test-Path (Join-Path $repo "$d/$id.scene.json")) { $dir = $d; break }
    }
    if (-not $dir) { Write-Warning "skip $id : no $id.scene.json in $($sceneDirs -join ' / ')"; continue }
    $json = Join-Path $repo "$dir/$id.scene.json"

    $doc = Get-Content $json -Raw -Encoding utf8 | ConvertFrom-Json
    $cam = @($doc.entities | Where-Object { $_.name -eq 'Camera' })[0]
    if ($null -eq $cam) { Write-Warning "skip $id : scene has no Camera entity"; continue }

    $t = $cam.translation
    $r = $cam.rotation
    # --camera pitch/yaw are radians (cli-reference.md) - same unit as the scene JSON.
    $camera = ('{0},{1},{2},{3},{4}' -f $t[0], $t[1], $t[2], $r[0], $r[1])

    $outDir = Join-Path $repo "$dir/thumbnails"
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    $rel = "$dir/thumbnails/$id.png"
    $png = Join-Path $repo $rel
    if (Test-Path $png) { Remove-Item $png }
    $engineArgs = @('--scene', "$dir/$id.scene.json", '--hidden',
              '--selftest', ($Frame + 10).ToString(),
              '--screenshot', $rel, '--screenshot-frame', $Frame.ToString(),
              '--set', 'r.ui.panels=false',
              # TD-36: 模板场景没有 skybox 实体，天空像素的 albedo 恒为 0 → 背景纯黑。
              # 缩略图这里开物理大气（A15），让缩略图有天空；引擎默认值不动。
              '--set', 'r.atmosphere.enabled=1', '--camera', $camera)
    if ($demoArgs.ContainsKey($id)) { $engineArgs += $demoArgs[$id] }
    $proc = Start-Process -FilePath $exe -WorkingDirectory $repo -ArgumentList $engineArgs -PassThru -WindowStyle Hidden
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
Write-Host "thumbnails: tools/scenes/{templates,showcase}/thumbnails/" -ForegroundColor Green