[CmdletBinding()]
param(
    [string]$Scenario = "lights-512",
    [string[]]$ArmAArgs = @(),
    [string[]]$ArmBArgs = @("--set", "r.render.barrierBatch=false"),
    [int]$Rounds = 3,
    [int]$Frames = 600,
    [string]$BuildDir = "build-ninja",
    [string]$Config = "Release",
    [string]$OutDir = "",
    [double]$MinEffectPct = 0.5,
    [switch]$InProcess,
    [string]$CVar = "r.render.barrierBatch",
    [int]$Block = 300,
    [int]$Warmup = 60
)

# ---------------------------------------------------------------------------
# ABBA driver: two configurations, A B B A per round, all inside one batch.
#
# Why ABBA and not "A three times, then B three times": the engine drifts by a
# few percent between batches (thermal, background load, clock ramp). bench.ps1
# already answers "is this run stable"; this script answers "is arm A really
# different from arm B" by cancelling the linear drift inside every round:
#
#   paired diff per round = mean(A_first, A_last) - mean(B_first, B_last)
#
# The arms are command line fragments, so the same script measures a CVar
# switch (--set r.render.barrierBatch=false), a legacy flag (--no-merged-buffers)
# or any other pair that is decided at startup.
#
#   tools/AbBa.ps1                                              # P1 residual: barrier batching on/off
#   tools/AbBa.ps1 -ArmBArgs --no-merged-buffers -Rounds 4      # P2 residual: merged vs per-model buffers
#   tools/AbBa.ps1 -Scenario default -ArmBArgs --set,r.meshlet.hzb=false
#   tools/AbBa.ps1 -InProcess -CVar r.gpuscene.noMergedBuffers -Rounds 3   # one process, engine toggles the CVar in A,B,B,A blocks
#
#
# Verdict: when every round pairs the same way and the mean difference is at
# least -MinEffectPct% of the slower arm, prints "A vs B" with the percentage;
# otherwise prints "not separable within noise" (override -MinEffectPct to 0 to
# always print the number).
#
# IMPORTANT: keep this file ASCII-only and single-EOL (CRLF).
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
if (-not $scenarios.ContainsKey($Scenario)) { throw "unknown scenario '$Scenario' (default / voxel-world / lights-512 / cube-field)" }
$scenarioArgs = $scenarios[$Scenario]
# Same establishing shot as bench.ps1: without it the camera comes from
# config/engine.json and the two arms would render different frames.
$fixedArgs = @("--camera", "-4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765", "--stats-frame", "--hidden")

function Get-Metric([string]$text, [string]$pattern, [int]$group) {
    $m = [regex]::Match($text, $pattern)
    if (-not $m.Success) { return $null }
    return [double]$m.Groups[$group].Value
}

if ($InProcess) {
    # One process, one --selftest run: the engine toggles the CVar itself in
    # A,B,B,A blocks (--abba-cvar / --abba-block / --abba-warmup) and prints the
    # same paired diff this script computes across processes. Process start-up,
    # driver caches and clock ramp are shared by both arms, which is the point
    # of engineering item 1 (P1/P2 residuals had no same-process baseline).
    $frames = $Warmup + 4 * $Block * $Rounds
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $buildRoot "abba\$stamp-inproc" }
    elseif (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $repoRoot $OutDir }
    New-Item -ItemType Directory -Force $OutDir | Out-Null
    $stdout = Join-Path $OutDir "abba.inprocess.stdout.log"
    $stderr = Join-Path $OutDir "abba.inprocess.stderr.log"
    $engineArgs = $scenarioArgs + $fixedArgs + @("--selftest", "$frames", "--abba-cvar", $CVar, "--abba-block", "$Block", "--abba-warmup", "$Warmup") + $ArmAArgs
    $argLine = ($engineArgs | ForEach-Object { Quote-NativeArg $_ }) -join " "
    Write-Host ("[abba] in-process | scenario={0} | frames={1} warmup={2} block={3} rounds={4} | cvar={5}" -f $Scenario, $frames, $Warmup, $Block, $Rounds, $CVar)
    $p = Start-Process -FilePath $exe -ArgumentList $argLine -WorkingDirectory $repoRoot `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr -Wait -PassThru -NoNewWindow
    if ($p.ExitCode -ne 0) { throw "in-process run exited $($p.ExitCode): $stdout" }
    $out = [string](Get-Content -LiteralPath $stdout -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)
    $validation = Get-Metric $out '\[Validation\] errors=(\d+)' 1
    if ($null -eq $validation -or $validation -ne 0) { throw "validation errors in $stdout" }
    $lines = @($out -split "`r?`n" | Where-Object { $_ -match '^\[abba\]' })
    if ($lines.Count -eq 0) { throw "no [abba] lines in $stdout" }
    $reportPath = Join-Path $OutDir "abba.txt"
    @(
        ("mode=in-process cvar={0} scenario={1} frames={2} warmup={3} block={4} rounds={5}" -f $CVar, $Scenario, $frames, $Warmup, $Block, $Rounds)
        ("armA={0}" -f ($ArmAArgs -join " "))
    ) + $lines | Set-Content -LiteralPath $reportPath -Encoding UTF8
    foreach ($line in $lines) { Write-Host $line }
    Write-Host ("[abba] report {0}" -f $reportPath)
    exit 0
}
function Invoke-Arm([string]$dir, [string]$arm, [int]$round, [int]$slot, [string[]]$armArgs) {
    $stdout = Join-Path $dir ("abba.r{0}.s{1}.{2}.stdout.log" -f $round, $slot, $arm)
    $stderr = Join-Path $dir ("abba.r{0}.s{1}.{2}.stderr.log" -f $round, $slot, $arm)
    $engineArgs = $scenarioArgs + $fixedArgs + @("--selftest", "$Frames") + $armArgs
    $argLine = ($engineArgs | ForEach-Object { Quote-NativeArg $_ }) -join " "
    $p = Start-Process -FilePath $exe -ArgumentList $argLine -WorkingDirectory $repoRoot `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr -Wait -PassThru -NoNewWindow
    $out = [string](Get-Content -LiteralPath $stdout -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)
    if ($p.ExitCode -ne 0) { throw "arm ${arm} round ${round} slot ${slot} exited $($p.ExitCode): $stdout" }
    $row = [pscustomobject]@{
        arm      = $arm
        round    = $round
        slot     = $slot
        fps      = Get-Metric $out '\[SelfTest\] performance: \d+ frames in [\d.]+ s \(([\d.]+) FPS\)' 1
        medianMs = Get-Metric $out '\[FrameTime\] frames=\d+ \| median=([\d.]+)ms' 1
        p95Ms    = Get-Metric $out 'median=[\d.]+ms p95=([\d.]+)ms' 1
        barriers = Get-Metric $out 'barriers/frame=([\d.]+) calls' 1
        entries  = Get-Metric $out 'barriers/frame=[\d.]+ calls ([\d.]+) entries' 1
        draws    = Get-Metric $out '\[SelfTest\] telemetry: draw calls (\d+)' 1
        errors   = Get-Metric $out '\[Validation\] errors=(\d+)' 1
        warnings = Get-Metric $out '\[Validation\] errors=\d+ warnings=(\d+)' 1
    }
    if ($null -eq $row.fps) { throw "no [SelfTest] performance line in $stdout" }
    if ($row.errors -ne 0 -or $row.warnings -ne 0) { throw "arm ${arm} round ${round}: validation $($row.errors)/$($row.warnings)" }
    return $row
}

$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
if ([string]::IsNullOrWhiteSpace($OutDir)) { $OutDir = Join-Path $buildRoot "abba\$stamp" }
elseif (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path $repoRoot $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null

Write-Host ("[abba] {0} | scenario={1} | frames={2} rounds={3}" -f (Split-Path -Leaf $OutDir), $Scenario, $Frames, $Rounds)
Write-Host ("[abba] armA = (default) {0}" -f ($ArmAArgs -join " "))
Write-Host ("[abba] armB = {0}" -f ($ArmBArgs -join " "))

$rows = New-Object System.Collections.ArrayList
$pairs = New-Object System.Collections.ArrayList
for ($r = 1; $r -le $Rounds; $r++) {
    $order = @("A", "B", "B", "A")
    $roundA = @()
    $roundB = @()
    for ($s = 1; $s -le 4; $s++) {
        $arm = $order[$s - 1]
        $args = if ($arm -eq "A") { $ArmAArgs } else { $ArmBArgs }
        $row = Invoke-Arm $OutDir $arm $r $s $args
        [void]$rows.Add($row)
        if ($arm -eq "A") { $roundA += $row.fps } else { $roundB += $row.fps }
        Write-Host ("[abba] r{0} s{1} {2} fps={3} median={4}ms p95={5}ms calls={6} entries={7} draws={8}" -f `
            $r, $s, $arm, $row.fps, $row.medianMs, $row.p95Ms, $row.barriers, $row.entries, $row.draws)
    }
    $meanA = ($roundA | Measure-Object -Average).Average
    $meanB = ($roundB | Measure-Object -Average).Average
    $diff = $meanA - $meanB
    $pct = if ($meanB -gt 0) { 100.0 * $diff / $meanB } else { 0 }
    [void]$pairs.Add([pscustomobject]@{ round = $r; meanA = $meanA; meanB = $meanB; diff = $diff; pct = $pct })
    Write-Host ("[abba] r{0} paired | A={1} B={2} | diff={3} fps ({4}%)" -f $r, [math]::Round($meanA, 2), [math]::Round($meanB, 2), [math]::Round($diff, 2), [math]::Round($pct, 2))
}

$allA = @($rows | Where-Object { $_.arm -eq "A" } | ForEach-Object { $_.fps } | Sort-Object)
$allB = @($rows | Where-Object { $_.arm -eq "B" } | ForEach-Object { $_.fps } | Sort-Object)
$medA = $allA[[int][Math]::Floor($allA.Count / 2)]
$medB = $allB[[int][Math]::Floor($allB.Count / 2)]
$meanPct = ($pairs | ForEach-Object { $_.pct } | Measure-Object -Average).Average
$sameSign = @($pairs | Where-Object { $_.diff -gt 0 }).Count
$sameSign = [Math]::Max($sameSign, $pairs.Count - $sameSign)

$verdict = "not separable within noise"
if ($sameSign -eq $pairs.Count -and [Math]::Abs($meanPct) -ge $MinEffectPct) {
    $faster = if ($meanPct -gt 0) { "A" } else { "B" }
    $verdict = ("{0} faster by {1}% (all {2} rounds agree)" -f $faster, [math]::Round([Math]::Abs($meanPct), 2), $pairs.Count)
}

$summary = ("[abba] median fps A={0} B={1} | paired mean diff={2}% | {3}" -f [math]::Round($medA, 2), [math]::Round($medB, 2), [math]::Round($meanPct, 2), $verdict)
Write-Host $summary
$reportPath = Join-Path $OutDir "abba.txt"
@(
    ("scenario={0} frames={1} rounds={2}" -f $Scenario, $Frames, $Rounds)
    ("armA={0}" -f ($ArmAArgs -join " "))
    ("armB={0}" -f ($ArmBArgs -join " "))
    $summary
) + @($rows | ForEach-Object { "round={0} slot={1} arm={2} fps={3} median={4}ms p95={5}ms calls={6} entries={7} draws={8}" -f `
    $_.round, $_.slot, $_.arm, $_.fps, $_.medianMs, $_.p95Ms, $_.barriers, $_.entries, $_.draws }) |
    Set-Content -LiteralPath $reportPath -Encoding UTF8
Write-Host ("[abba] report {0}" -f $reportPath)
exit 0
