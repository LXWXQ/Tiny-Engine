[CmdletBinding()]
param(
    [double]$Minutes = 30.0,
    [double]$ChunkSeconds = 300.0,
    [int]$ProbeFrames = 120,
    [int]$MinChunkFrames = 300,
    [int]$MaxFrames = 0,
    [string]$BuildDir = "build-ninja",
    [string]$Config = "Release",
    [string]$Scenario = "",
    [string[]]$ExtraArgs = @(),
    [double]$MaxFpsDriftPct = 10.0,
    [double]$MaxHeapGrowthMiB = 64.0,
    [double]$MaxImageGrowth = 0.10,
    [switch]$NoHidden,
    [string]$OutDir = ""
)

# ---------------------------------------------------------------------------
# Long-run soak driver: repeat headless GPU frame runs until -Minutes is full
# and watch for the four things a smoke test cannot see.
#
#   exit / stderr      one chunk dies or starts logging warnings
#   validation         errors or warnings appear after a few thousand frames
#   steady-state alloc images/frame is 3.75 for a 40-frame run; a leak shows up
#                      as chunks whose created-image total grows chunk over chunk
#   drift              FPS / p95 / heap0 used of the last chunk versus the first
#
# Each chunk is its own process (--selftest N --hidden --stats-frame), so a
# chunk also proves the engine can still shut down cleanly after thousands of
# frames. -ChunkSeconds 300 with -Minutes 30 is six 5-minute processes.
#
#   tools/Soak.ps1                                   # 30 min, 6 chunks
#   tools/Soak.ps1 -Minutes 1 -ChunkSeconds 60       # smoke rehearsal
#   tools/Soak.ps1 -Minutes 45 -Scenario voxel-world -ExtraArgs --meshlet-cull
#
# Exit code: 0 only when every chunk exits 0 with 0/0 validation, steady-state
# image creation does not grow, heap0 stays inside -MaxHeapGrowthMiB and the
# last chunk keeps at least (100 - -MaxFpsDriftPct)% of the first chunk FPS.
#
# IMPORTANT: keep this file ASCII-only and single-EOL (CRLF). Windows
# PowerShell 5.1 reads .ps1 without a BOM as ANSI, and a mixed-EOL file trips
# tools/RepoGuards.ps1.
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

$buildRoot = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRoot $BuildDir }
$exe = Join-Path $buildRoot (Join-Path $Config "TinyEngine.exe")
if (-not (Test-Path -LiteralPath $exe)) { throw "Executable not found: $exe (build first)" }

$scenarios = @{
    "default"     = @()
    "voxel-world" = @("--voxel-world", "1")
    "lights-512"  = @("--voxel-world", "1", "--light-stress", "512", "--clustered-lighting", "--clustered-gpu-build")
    "cube-field"  = @("--cube-field", "10000")
}
$scenarioArgs = @()
$scenarioName = "default"
if (-not [string]::IsNullOrWhiteSpace($Scenario)) {
    if (-not $scenarios.ContainsKey($Scenario)) { throw "unknown scenario '$Scenario' (default / voxel-world / lights-512 / cube-field)" }
    $scenarioArgs = $scenarios[$Scenario]
    $scenarioName = $Scenario
}
$baseArgs = $scenarioArgs + @($ExtraArgs)
if (-not $NoHidden) { $baseArgs += "--hidden" }

function Get-Metric([string]$text, [string]$pattern, [int]$group) {
    $m = [regex]::Match($text, $pattern)
    if (-not $m.Success) { return $null }
    return [double]$m.Groups[$group].Value
}

function Invoke-Chunk([string]$dir, [int]$index, [int]$frames, [string]$label) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    $stdout = Join-Path $dir ("{0}.chunk{1}.stdout.log" -f $label, $index)
    $stderr = Join-Path $dir ("{0}.chunk{1}.stderr.log" -f $label, $index)
    $engineArgs = @("--selftest", "$frames", "--stats-frame") + $baseArgs
    $argLine = ($engineArgs | ForEach-Object { Quote-NativeArg $_ }) -join " "
    $started = Get-Date
    $p = Start-Process -FilePath $exe -ArgumentList $argLine -WorkingDirectory $repoRoot `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr -Wait -PassThru -NoNewWindow
    $wall = ((Get-Date) - $started).TotalSeconds
    $out = [string](Get-Content -LiteralPath $stdout -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)
    $row = [ordered]@{
        chunk    = $index
        frames   = $frames
        exit     = $p.ExitCode
        stderr   = (Get-Item -LiteralPath $stderr).Length
        wall     = [math]::Round($wall, 1)
        fps      = Get-Metric $out '\[SelfTest\] performance: \d+ frames in [\d.]+ s \(([\d.]+) FPS\)' 1
        medianMs = Get-Metric $out '\[FrameTime\] frames=\d+ \| median=([\d.]+)ms' 1
        p95Ms    = Get-Metric $out 'median=[\d.]+ms p95=([\d.]+)ms' 1
        errors   = Get-Metric $out '\[Validation\] errors=(\d+)' 1
        warnings = Get-Metric $out '\[Validation\] errors=\d+ warnings=(\d+)' 1
        images   = Get-Metric $out '\[Resources\] frames=\d+ \| images/frame=[\d.]+ total=(\d+)' 1
        heapLast = Get-Metric $out '\[Memory\] heap0 used first=[\d.]+ last=([\d.]+) peak=' 1
        heapPeak = Get-Metric $out '\[Memory\] heap0 used first=[\d.]+ last=[\d.]+ peak=([\d.]+)' 1
    }
    if ($null -eq $row.fps) { throw "no [SelfTest] performance line in $stdout (chunk $index)" }
    return [pscustomobject]$row
}

$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $buildRoot "soak\$stamp" }
elseif (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $repoRoot $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null

Write-Host ("[soak] {0} | scenario={1} | minutes={2} chunkSeconds={3}" -f (Split-Path -Leaf $OutDir), $scenarioName, $Minutes, $ChunkSeconds)
Write-Host ("[soak] probe {0} frames for the frame-rate estimate" -f $ProbeFrames)
$probe = Invoke-Chunk $OutDir 0 $ProbeFrames "probe"
Write-Host ("[soak] probe fps={0} median={1}ms errors={2} warnings={3}" -f $probe.fps, $probe.medianMs, $probe.errors, $probe.warnings)

$framesPerChunk = [int][Math]::Round([double]$probe.fps * $ChunkSeconds)
if ($framesPerChunk -lt $MinChunkFrames) { $framesPerChunk = $MinChunkFrames }
$chunkCount = [int][Math]::Ceiling(($Minutes * 60.0) / $ChunkSeconds)
if ($chunkCount -lt 1) { $chunkCount = 1 }
$totalFrames = $framesPerChunk * $chunkCount
if ($MaxFrames -gt 0 -and $totalFrames -gt $MaxFrames) {
    $chunkCount = [int][Math]::Ceiling($MaxFrames / [double]$framesPerChunk)
    if ($chunkCount -lt 1) { $chunkCount = 1 }
    $totalFrames = $framesPerChunk * $chunkCount
}
Write-Host ("[soak] plan {0} chunks x {1} frames = {2} frames" -f $chunkCount, $framesPerChunk, $totalFrames)

$rows = New-Object System.Collections.ArrayList
for ($i = 1; $i -le $chunkCount; $i++) {
    Write-Host ("[soak] chunk {0}/{1} ({2} frames) ..." -f $i, $chunkCount, $framesPerChunk)
    $row = Invoke-Chunk $OutDir $i $framesPerChunk "soak"
    [void]$rows.Add($row)
    Write-Host ("[soak] chunk {0} exit={1} stderr={2} fps={3} median={4}ms p95={5}ms heap0={6}MiB images={7}" -f `
        $i, $row.exit, $row.stderr, $row.fps, $row.medianMs, $row.p95Ms, $row.heapLast, $row.images)
}

$problems = @()
$allRows = @($rows)
$first = $allRows[0]
$last = $allRows[$allRows.Count - 1]
foreach ($r in $allRows) {
    if ($r.exit -ne 0) { $problems += ("chunk {0}: exit={1}" -f $r.chunk, $r.exit) }
    if ($r.stderr -ne 0) { $problems += ("chunk {0}: stderr={1} bytes" -f $r.chunk, $r.stderr) }
    if ($r.errors -ne 0) { $problems += ("chunk {0}: validation errors={1}" -f $r.chunk, $r.errors) }
    if ($r.warnings -ne 0) { $problems += ("chunk {0}: validation warnings={1}" -f $r.chunk, $r.warnings) }
}
if ($allRows.Count -ge 2) {
    $imageLimit = $first.images * (1.0 + $MaxImageGrowth)
    if ($last.images -gt $imageLimit) {
        $problems += ("images created grew {0} -> {1} across chunks (limit +{2}%)" -f $first.images, $last.images, [math]::Round($MaxImageGrowth * 100, 1))
    }
    $heapGrowth = $last.heapLast - $first.heapLast
    if ($heapGrowth -gt $MaxHeapGrowthMiB) {
        $problems += ("heap0 used grew {0} -> {1} MiB (+{2}, limit {3})" -f $first.heapLast, $last.heapLast, [math]::Round($heapGrowth, 1), $MaxHeapGrowthMiB)
    }
    $fpsFloor = $first.fps * (1.0 - ($MaxFpsDriftPct / 100.0))
    if ($last.fps -lt $fpsFloor) {
        $problems += ("fps drifted {0} -> {1} (limit -{2}%)" -f $first.fps, $last.fps, $MaxFpsDriftPct)
    }
}

$summary = ("[soak] chunks={0} framesPerChunk={1} totalFrames={2} | fps first={3} last={4} | heap0 first={5} last={6} MiB | images first={7} last={8}" -f `
    $allRows.Count, $framesPerChunk, ($framesPerChunk * $allRows.Count), $first.fps, $last.fps, $first.heapLast, $last.heapLast, $first.images, $last.images)
Write-Host $summary
$reportPath = Join-Path $OutDir "soak.txt"
@($summary) + @($allRows | ForEach-Object { "chunk {0} frames={1} exit={2} stderr={3} wall={4}s fps={5} median={6}ms p95={7}ms heap0={8}MiB images={9} errors={10} warnings={11}" -f `
    $_.chunk, $_.frames, $_.exit, $_.stderr, $_.wall, $_.fps, $_.medianMs, $_.p95Ms, $_.heapLast, $_.images, $_.errors, $_.warnings }) |
    Set-Content -LiteralPath $reportPath -Encoding UTF8
Write-Host ("[soak] report {0}" -f $reportPath)

if ($problems.Count -gt 0) {
    foreach ($p in $problems) { Write-Host ("[soak] FAIL " + $p) }
    Write-Host ("[soak] FAILED ({0} problem(s))" -f $problems.Count)
    exit 1
}
Write-Host "[soak] PASS"
exit 0