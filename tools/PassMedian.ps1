[CmdletBinding()]
param(
    [string]$BuildDir = "build-ninja",
    [string]$Config = "Debug",
    [int]$Frames = 120,
    [int]$Runs = 2,
    [int]$DropFrames = 10,
    [string]$Scenario = "default",
    [string[]]$ExtraArgs = @(),
    # Cost-model probe forwarded to --meshlet-instances (1 = off). >1 draws each
    # visible cluster N times: cluster count unchanged, per-vertex work x N.
    [int]$MeshletInstances = 1,
    [double]$MeshletLodBase = 0,
    [switch]$MeshletCheapFrag,
    [switch]$MeshletLodDebug,
    # Decision 129: generic CVar assignments (name=value), forwarded as --set.
    # One switch for every CVar, so a new tunable needs no new PassMedian parameter.
    [string[]]$CVar = @(),
    [switch]$MeshletFullIndex,
    [switch]$MeshletReplace,
    [string]$Camera = "",
    [switch]$MeshletPerCluster,
    [string]$OutDir = "",
    [string]$VulkanSdk = $env:VULKAN_SDK
)

# ---------------------------------------------------------------------------
# Per-pass GPU medians for one scenario, repeated N times.
#
# Why this exists: bench.ps1 reports FPS and frame stats but not per-pass GPU
# time, and a FPS delta of a few percent cannot decide whether a pass got
# faster (the machine moves by 1..7% between runs). Every performance claim in
# the roadmap therefore has to be stated as "this command, this scenario, this
# build, median of the pass, window X" - this script produces exactly that.
#
#   tools/PassMedian.ps1 -Config Release -Scenario p6-2m
#   tools/PassMedian.ps1 -Config Release -Scenario default -Runs 3
#   tools/PassMedian.ps1 -Scenario meshlet-2m -ExtraArgs --meshlet-cull
#   tools/PassMedian.ps1 -Config Release -Scenario p6-2m-meshlet-cull -MeshletInstances 2
#   tools/PassMedian.ps1 -Config Release -Scenario p6-2m-meshlet-cull -MeshletPerCluster
#   tools/PassMedian.ps1 -Config Release -Scenario p6-2m-meshlet-cull -MeshletFullIndex
#   tools/PassMedian.ps1 -Config Release -Scenario p6-2m-meshlet-replace -MeshletLodBase 192
#
# Method: --selftest N --gpu-timing-csv, then drop the first -DropFrames frames
# (pipeline cache warmup, first-frame allocations, shader compile) and take the
# median of every pass over the remaining window, pooled across runs.
#
# NOTE: keep this file ASCII-only. Windows PowerShell 5.1 reads .ps1 without a
# BOM as ANSI, and a non-ASCII character can corrupt the following line.
# ---------------------------------------------------------------------------

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $repoRoot

function Quote-NativeArg([string]$Value) {
    if ($Value -notmatch '[\s"]') { return $Value }
    $escaped = $Value -replace '(\\*)"', '$1$1\"'
    $escaped = $escaped -replace '(\\+)$', '$1$1'
    return '"' + $escaped + '"'
}

function Get-Median($Values) {
    $s = @($Values | Where-Object { $null -ne $_ } | Sort-Object)
    if ($s.Count -eq 0) { return $null }
    $n = $s.Count
    if ($n % 2 -eq 1) { return [double]$s[[int](($n - 1) / 2)] }
    return ([double]$s[$n / 2 - 1] + [double]$s[$n / 2]) / 2.0
}

if (-not [string]::IsNullOrWhiteSpace($VulkanSdk)) { $env:VULKAN_SDK = $VulkanSdk }

$buildRoot = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRoot $BuildDir }
$exe = Join-Path $buildRoot (Join-Path $Config "TinyEngine.exe")
if (-not (Test-Path -LiteralPath $exe)) { throw "Executable not found: $exe (build first)" }

# Fixed establishing shot, same as bench.ps1: without it the camera comes from
# config/engine.json and two runs would not measure the same picture.
$camera = "-4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765"
if ($Camera -ne "") { $camera = $Camera }
$largeScene = Join-Path $repoRoot "build\assets\p6-2m.scene.json"
$emptyScene = Join-Path $repoRoot "build\assets\p6-empty.scene.json"
$teapotIdx = Join-Path $repoRoot "build\meshlet\teapot.idx"
$largeIdx = Join-Path $repoRoot "build\meshlet\p6-2m.idx"
# Decision 115 acceptance arm: an empty scene gives the camera-only frame cost,
# so a meshlet draw can be priced against the plain draw of the same mesh.
if (-not (Test-Path -LiteralPath $emptyScene)) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $emptyScene) | Out-Null
    Set-Content -LiteralPath $emptyScene -Value '{ "entities": [] }' -Encoding UTF8
}

$scenarios = [ordered]@{
    "default"     = @()
    "voxel-world" = @("--voxel-world", "1")
    "lights-512"  = @("--voxel-world", "1", "--light-stress", "512", "--clustered-lighting", "--clustered-gpu-build")
    "cube-field"  = @("--cube-field", "10000")
    "p6-2m"       = @("--scene", $largeScene)
    # P6 arms: the meshlet path draws its own asset in front of the camera, so
    # these are cost-per-drawn-cluster measurements, not A/B of the same picture.
    "meshlet-teapot" = @("--meshlet-render", $teapotIdx)
    "meshlet-teapot-cull" = @("--meshlet-cull", "--meshlet-render", $teapotIdx)
    "meshlet-2m"      = @("--meshlet-render", $largeIdx)
    "meshlet-2m-cull" = @("--meshlet-cull", "--meshlet-render", $largeIdx)
    # True A/B of the same content: the p6-2m scene single 2M-triangle mesh
    # drawn plain, and the same mesh cut into meshlet clusters drawn on top of
    # it. Both arms therefore contain the identical geometry; the difference is
    # only how it is submitted.
    "p6-2m-meshlet"      = @("--scene", $largeScene, "--meshlet-render", $largeIdx)
    "p6-2m-meshlet-cull" = @("--scene", $largeScene, "--meshlet-cull", "--meshlet-render", $largeIdx)
    # Decision 115 acceptance: empty scene (camera-only frame cost) and empty
    # scene + meshlet only, so the meshlet draw can be compared against plain
    # drawing of the same 2M-triangle mesh.
    "p6-empty"           = @("--scene", $emptyScene)
    "p6-empty-meshlet"   = @("--scene", $emptyScene, "--meshlet-cull", "--meshlet-render", $largeIdx)
    # Decision 116 acceptance: the same mesh is replaced by the meshlet path, so
    # the frame contains the identical content exactly once. This is the arm in
    # which meshlet is supposed to be cheaper than plain drawing.
    "p6-2m-meshlet-replace" = @("--scene", $largeScene, "--meshlet-cull", "--meshlet-render", $largeIdx, "--meshlet-replace")
    # Decision 116 multi-object: 512 injected cubes share the frame with the 2M
    # heightfield. Plain draws both through the merged batch; the meshlet arm
    # replaces the heightfield, so the frame is a mixed submission.
    "p6-multi"              = @("--scene", $largeScene, "--cube-field", "512")
    "p6-multi-meshlet-replace" = @("--scene", $largeScene, "--cube-field", "512", "--meshlet-cull", "--meshlet-render", $largeIdx, "--meshlet-replace")

}
if (-not $scenarios.Contains($Scenario)) {
    throw "unknown scenario '$Scenario' ($(($scenarios.Keys) -join ' / '))"
}
$engineArgs = @($scenarios[$Scenario]) + $ExtraArgs
if ($MeshletInstances -gt 1) {
    $engineArgs += @("--meshlet-instances", [string]$MeshletInstances)
}
if ($MeshletPerCluster) {
    $engineArgs += @("--meshlet-per-cluster")
}
if ($MeshletFullIndex) {
    $engineArgs += @("--meshlet-full-index")
}
if ($MeshletReplace) {
    $engineArgs += @("--meshlet-replace")
}
if ($MeshletCheapFrag) {
    $engineArgs += @("--meshlet-cheap-frag")
}
if ($MeshletLodBase -gt 0) {
    $engineArgs += @("--meshlet-lod-base", [string]$MeshletLodBase)
}
if ($MeshletLodDebug) {
    $engineArgs += @("--meshlet-lod-debug")
}
foreach ($assignment in $CVar) {
    $engineArgs += @("--set", $assignment)
}

$missing = @()
foreach ($a in $engineArgs) {
    if ($a -like "*.idx" -or $a -like "*.scene.json") {
        if (-not (Test-Path -LiteralPath $a)) { $missing += $a }
    }
}
if ($missing.Count -gt 0) {
    throw "missing asset: $($missing -join ', ') (run tools/meshlet split / tools/GenerateLargeScene.py first)"
}

$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $buildRoot "passtime\$stamp\$Scenario" }
elseif (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $repoRoot $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$samples = @{}
$frameTotals = @()
$runRows = @()

for ($i = 1; $i -le $Runs; $i++) {
    Write-Host ("[passtime] {0} run {1}/{2} ({3} frames) ..." -f $Scenario, $i, $Runs, $Frames)
    $csv = Join-Path $OutDir ("run{0}.csv" -f $i)
    $stdout = Join-Path $OutDir ("run{0}.stdout.log" -f $i)
    $stderr = Join-Path $OutDir ("run{0}.stderr.log" -f $i)
    $engineArgList = @("--selftest", "$Frames", "--stats-frame", "--camera", $camera,
              "--gpu-timing-csv", $csv) + $engineArgs
    $argLine = ($engineArgList | ForEach-Object { Quote-NativeArg $_ }) -join " "
    $p = Start-Process -FilePath $exe -ArgumentList $argLine -WorkingDirectory $repoRoot `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr -Wait -PassThru -NoNewWindow
    if (-not (Test-Path -LiteralPath $csv)) { throw "no gpu timing csv from run $i (exit $($p.ExitCode)): $stdout" }

    $rows = @(Import-Csv -LiteralPath $csv | Where-Object { [int]$_.frame -gt $DropFrames })
    if ($rows.Count -eq 0) { throw "csv has no frames after dropping the first $DropFrames -> $csv" }

    $runPass = @{}
    foreach ($r in $rows) {
        $ms = [double]$r.gpu_ms
        if (-not $samples.ContainsKey($r.pass)) { $samples[$r.pass] = New-Object System.Collections.ArrayList }
        [void]$samples[$r.pass].Add($ms)
        if (-not $runPass.ContainsKey($r.pass)) { $runPass[$r.pass] = New-Object System.Collections.ArrayList }
        [void]$runPass[$r.pass].Add($ms)
    }
    # Per-frame sum of all passes = GPU time of the frame as far as the timer sees it.
    $perFrame = @{}
    foreach ($r in $rows) {
        $f = [int]$r.frame
        if (-not $perFrame.ContainsKey($f)) { $perFrame[$f] = 0.0 }
        $perFrame[$f] += [double]$r.gpu_ms
    }
    foreach ($v in $perFrame.Values) { $frameTotals += $v }

    $out = [string](Get-Content -LiteralPath $stdout -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)
    $fps = [regex]::Match($out, '\[SelfTest\] performance: \d+ frames in [\d.]+ s \(([\d.]+) FPS\)')
    $tel = [regex]::Match($out, '\[SelfTest\] telemetry: (draw calls \d+ \| desc binds \d+ \| triangles \d+ \| vertices \d+)')
    $val = [regex]::Match($out, '\[Validation\] errors=(\d+) warnings=(\d+)')
    $stats = [regex]::Match($out, '\[SceneGpu\][^\r\n]*cull stats[^\r\n]*')
    $mesh = [regex]::Match($out, '\[meshlet\] draw commands (\d+) \| visible clusters (\d+) \| triangles (\d+) \| vertex slots (\d+)')
    $runRows += [pscustomobject]@{
        run      = $i
        exit     = $p.ExitCode
        stderr   = (Get-Item -LiteralPath $stderr).Length
        fps      = if ($fps.Success) { $fps.Groups[1].Value } else { "" }
        telemetry = if ($tel.Success) { $tel.Groups[1].Value } else { "" }
        errors   = if ($val.Success) { $val.Groups[1].Value } else { "" }
        warnings = if ($val.Success) { $val.Groups[2].Value } else { "" }
        gpuFrameMs = if ($perFrame.Count -gt 0) { [math]::Round((Get-Median $perFrame.Values), 4) } else { $null }
        cull     = if ($stats.Success) { $stats.Value.Trim() } else { "" }
        meshClusters  = if ($mesh.Success) { [int]$mesh.Groups[2].Value } else { $null }
        meshTriangles = if ($mesh.Success) { [int]$mesh.Groups[3].Value } else { $null }
        meshVertexSlots = if ($mesh.Success) { [int]$mesh.Groups[4].Value } else { $null }
    }
}

$frameMedian = Get-Median $frameTotals
$table = @()
foreach ($pass in $samples.Keys) {
    $med = Get-Median $samples[$pass]
    $table += [pscustomobject]@{
        pass     = $pass
        medianMs = [math]::Round($med, 4)
        samples  = $samples[$pass].Count
        sharePct = if ($frameMedian -gt 0) { [math]::Round(100.0 * $med / $frameMedian, 1) } else { 0 }
    }
}
$table = @($table | Sort-Object -Property medianMs -Descending)

$md = New-Object System.Collections.ArrayList
[void]$md.Add("# Pass medians: $Scenario ($stamp)")
[void]$md.Add("")
[void]$md.Add("- config: $Config")
[void]$md.Add("- exe: $exe")
[void]$md.Add("- frames per run: $Frames, dropped first $DropFrames")
[void]$md.Add("- runs: $Runs (samples pooled, median)")
[void]$md.Add("- engine args: $($engineArgs -join ' ')")
[void]$md.Add("- camera: $camera")
[void]$md.Add("- GPU frame total (median of per-frame pass sums): " + [math]::Round($frameMedian, 4) + " ms")
[void]$md.Add("")
[void]$md.Add("| pass | median ms | % of frame | samples |")
[void]$md.Add("|---|---|---|---|")
foreach ($t in $table) {
    [void]$md.Add(("| {0} | {1} | {2} | {3} |" -f $t.pass, $t.medianMs, $t.sharePct, $t.samples))
}
[void]$md.Add("")
[void]$md.Add("| run | exit | stderr | FPS | telemetry | validation | GPU frame ms | meshlet clusters | meshlet triangles | meshlet vertex slots |")
[void]$md.Add("|---|---|---|---|---|---|---|---|---|---|")
foreach ($r in $runRows) {
    $v = if ($r.errors -ne "") { "errors=$($r.errors) warnings=$($r.warnings)" } else { "" }
    [void]$md.Add(("| {0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} | {9} |" -f $r.run, $r.exit, $r.stderr, $r.fps, $r.telemetry, $v, $r.gpuFrameMs, $r.meshClusters, $r.meshTriangles, $r.meshVertexSlots))
}
$cullLines = @($runRows | Where-Object { $_.cull -ne "" } | ForEach-Object { "- run $($_.run): $($_.cull)" })
if ($cullLines.Count -gt 0) {
    [void]$md.Add("")
    [void]$md.Add("Cull stats:")
    foreach ($l in $cullLines) { [void]$md.Add($l) }
}

$mdPath = Join-Path $OutDir "passtime.md"
[IO.File]::WriteAllText($mdPath, (($md -join "`n") + "`n"), (New-Object Text.UTF8Encoding($false)))

Write-Host ""
Write-Host ("{0,-26} {1,10} {2,10} {3,8}" -f "pass", "median ms", "% frame", "samples")
foreach ($t in $table) { Write-Host ("{0,-26} {1,10} {2,10} {3,8}" -f $t.pass, $t.medianMs, $t.sharePct, $t.samples) }
foreach ($r in $runRows) {
    Write-Host ("[passtime] run {0}: exit={1} stderr={2}B fps={3} gpuFrame={4}ms {5}" -f $r.run, $r.exit, $r.stderr, $r.fps, $r.gpuFrameMs, $r.telemetry)
    if ($null -ne $r.meshClusters) {
        Write-Host ("[passtime]   meshlet: clusters={0} triangles={1} vertexSlots={2}" -f $r.meshClusters, $r.meshTriangles, $r.meshVertexSlots)
    }
    if ($r.cull -ne "") { Write-Host ("[passtime]   " + $r.cull) }
}
Write-Host ("[passtime] report -> {0}" -f $mdPath)
$bad = @($runRows | Where-Object { $_.exit -ne 0 -or $_.stderr -ne 0 -or ($_.errors -ne "" -and $_.errors -ne "0") })
if ($bad.Count -gt 0) { Write-Host "[passtime] FAIL (see run table)"; exit 1 }
Write-Host "[passtime] OK"
exit 0