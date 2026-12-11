[CmdletBinding()]
param(
    [string]$BuildDir = "build",
    [string]$Config = "Debug",
    [int]$Frame = 60,
    [string]$Preset = "",
    [string]$Scene = "",
    [string]$Camera = "",
    # B6 (decision 192): name a camera bookmark to replay, or save the captured pose as one.
    [string]$Bookmark = "",
    [string]$BookmarkSave = "",
    [string]$BookmarksFile = "",
    [string[]]$ExtraArgs = @(),
    [string]$Out = "",
    [string]$Golden = "",
    [double]$MaxMeanDiff = 2.0,
    [double]$MaxOver8Percent = -1.0,
    [string]$DiffImage = "",
    [string]$Python = "",
    [ValidateSet("viewport", "runtime")]
    [string]$Mode = "runtime",
    [switch]$StatsFrame,
    [switch]$ListPresets,
    [string]$VulkanSdk = $env:VULKAN_SDK
)

# ---------------------------------------------------------------------------
# Headless screenshot + golden-image regression (P1-4, extended by P8-4).
#
#   - Captures one frame of a named preset (or an explicit -Scene/-ExtraArgs)
#     and writes it to PNG.
#   - -Mode runtime (default) captures the real runtime frame with the built-in
#     ImGui panels switched off (r.ui.panels=false): pure 3D, 1920x1080 and
#     bit-identical between runs. -Mode viewport uses the editor offscreen
#     viewport (1135x756) - also reproducible, but it never exercises the meshlet
#     replacement draw, so it is only for editor-side checks.
#   - With -Golden <png> the comparison goes through tools/image_diff.py, which
#     looks at EVERY pixel and separates shading differences from new holes
#     (the LOD pinholes of decision 126 were 0.09% of the frame and the old
#     every-other-pixel GetPixel sampler could not see them).
#
# ASCII-only on purpose: Windows PowerShell 5.1 reads .ps1 without a BOM as ANSI.
# ---------------------------------------------------------------------------

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $repoRoot

# Camera rigs reused by every decision since 111 (kept verbatim so old and new
# screenshots stay comparable).
$cameraStandard = "-4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765"
$cameraElevated = "-4.6485233,20,0.0523994,0.3507974,-17.3302765"

# P8-4 (decision 149): generated assets live in build-ninja\golden-assets, because
# tools\Validate.ps1 wipes build\ before every run - that used to delete the 2M
# triangle asset and silently make every p6 preset unrenderable. build\ stays as a
# fallback for trees that were prepared the old way. The one owner of how these are
# produced is tools\PrepareGoldenAssets.ps1.
$assetRoot = "build-ninja\golden-assets"
function Resolve-Asset([string]$Preferred, [string]$Fallback) {
    if (Test-Path -LiteralPath $Preferred) { return $Preferred }
    if (Test-Path -LiteralPath $Fallback) { return $Fallback }
    return $Preferred
}
$sceneLarge = Resolve-Asset (Join-Path $assetRoot "p6-2m.scene.json") "build\assets\p6-2m.scene.json"
$sceneEmpty = Resolve-Asset (Join-Path $assetRoot "p6-empty.scene.json") "build\assets\p6-empty.scene.json"
$meshLarge = Resolve-Asset (Join-Path $assetRoot "p6-2m.idx") "build\meshlet\p6-2m.idx"
$meshTeapot = Resolve-Asset (Join-Path $assetRoot "teapot_v2.idx") "build\meshlet\teapot_v2.idx"

# Preset name -> scene + engine flags. Keep names stable: goldens are keyed by
# them (build\golden\<preset>.png).
$presets = [ordered]@{
    "p6-2m-plain"           = @{ Scene = $sceneLarge; Camera = $cameraStandard; Args = @() }
    "p6-2m-preview"         = @{ Scene = $sceneLarge; Camera = $cameraStandard; Args = @("--meshlet-cull", "--meshlet-render", $meshLarge) }
    "p6-2m-replace"         = @{ Scene = $sceneLarge; Camera = $cameraStandard; Args = @("--meshlet-cull", "--meshlet-render", $meshLarge, "--meshlet-replace") }
    "p6-2m-replace-elevated"= @{ Scene = $sceneLarge; Camera = $cameraElevated; Args = @("--meshlet-cull", "--meshlet-render", $meshLarge, "--meshlet-replace") }
    "p6-2m-lod2"            = @{ Scene = $sceneLarge; Camera = $cameraElevated; Args = @("--meshlet-cull", "--meshlet-render", $meshLarge, "--meshlet-replace", "--set", "r.meshlet.lodBase=8192") }
    "p6-2m-lodbase8"        = @{ Scene = $sceneLarge; Camera = $cameraElevated; Args = @("--meshlet-cull", "--meshlet-render", $meshLarge, "--meshlet-replace", "--set", "r.meshlet.lodBase=8") }
    # Same scene as p6-2m plus 512 extra cubes (matches PassMedian "p6-multi").
    "p6-multi-replace"      = @{ Scene = $sceneLarge; Camera = $cameraStandard; Args = @("--cube-field", "512", "--meshlet-cull", "--meshlet-render", $meshLarge, "--meshlet-replace") }
    "p6-empty-teapot"       = @{ Scene = $sceneEmpty; Camera = $cameraStandard; Args = @("--meshlet-cull", "--meshlet-render", $meshTeapot) }
}

if ($ListPresets) {
    Write-Host "[screenshot] presets:"
    foreach ($name in $presets.Keys) {
        Write-Host ("  {0,-24} scene={1} args={2}" -f $name, $presets[$name].Scene, ($presets[$name].Args -join " "))
    }
    exit 0
}

# Start-Process -ArgumentList joins an array with spaces and does NOT quote the
# elements. This repo may live in a path containing spaces ("Vs code Demo"), so
# any argument that is a path has to be quoted explicitly here, otherwise the
# child process receives it split into several arguments.
function Quote-NativeArg([string]$Value) {
    if ($Value -notmatch '[\s"]') { return $Value }
    $escaped = $Value -replace '(\\*)"', '$1$1\"'
    $escaped = $escaped -replace '(\\+)$', '$1$1'
    return '"' + $escaped + '"'
}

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

if (-not [string]::IsNullOrWhiteSpace($VulkanSdk)) { $env:VULKAN_SDK = $VulkanSdk }

# Resolve executable: honour the requested config, but fall back to the real
# build tree so a plain "tools/Screenshot.ps1 -Frame 60" keeps working.
# -BuildDir may be handed in absolute (tools\Validate.ps1 does that); Join-Path with an
# absolute second argument used to produce "<repo>\C:\...\build\Debug\TinyEngine.exe".
$buildRoot = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRoot $BuildDir }
$exe = Join-Path $buildRoot (Join-Path $Config "TinyEngine.exe")
if (-not (Test-Path -LiteralPath $exe)) {
    $fallback = Join-Path $repoRoot "build-ninja\Release\TinyEngine.exe"
    if (Test-Path -LiteralPath $fallback) {
        Write-Host "[screenshot] $exe not found, using $fallback"
        $exe = $fallback
    }
    else {
        throw "Executable not found: $exe (build first)"
    }
}

$engineArgs = @()
if (-not [string]::IsNullOrWhiteSpace($Preset)) {
    if (-not $presets.Contains($Preset)) {
        throw "Unknown preset '$Preset'. Use -ListPresets to see the names."
    }
    $presetScene = $presets[$Preset].Scene
    $engineArgs += $presets[$Preset].Args
    if ([string]::IsNullOrWhiteSpace($Scene)) { $Scene = $presetScene }
    if ([string]::IsNullOrWhiteSpace($Camera)) { $Camera = $presets[$Preset].Camera }
}
if ([string]::IsNullOrWhiteSpace($Scene)) { $Scene = $sceneLarge }
if ($Camera -eq "standard") { $Camera = $cameraStandard }
elseif ($Camera -eq "elevated") { $Camera = $cameraElevated }
if ([string]::IsNullOrWhiteSpace($Camera)) { $Camera = $cameraStandard }

if (-not (Test-Path -LiteralPath $Scene)) { throw "Scene not found: $Scene" }
$viewportArgs = @()
# viewport: editor offscreen viewport (1135x756, pure 3D). runtime: real runtime path + ImGui
# panels switched off through r.ui.panels, which makes the window capture pure 3D AND
# bit-reproducible - the editor viewport never exercises the replacement draw (the scene is
# loaded after the meshlet asset, so the replace arm stays in preview placement).
if ($Mode -eq "viewport") {
    $engineArgs = @("--editor") + $engineArgs
    $viewportArgs = @("--screenshot-viewport")
}
else {
    $engineArgs += @("--set", "r.ui.panels=false")
}
$engineArgs += @("--scene", $Scene)
# Replaying a bookmark already fixes the pose, so --camera is only forwarded when no
# bookmark is named (the engine would let the bookmark win anyway, but two sources of
# truth in one command line is how "I changed --camera and nothing happened" starts).
if (-not [string]::IsNullOrWhiteSpace($Bookmark)) {
    $engineArgs += @("--bookmark", $Bookmark)
}
else {
    $engineArgs += @("--camera", $Camera)
}
if (-not [string]::IsNullOrWhiteSpace($BookmarkSave)) {
    $engineArgs += @("--bookmark-save", $BookmarkSave)
}
if (-not [string]::IsNullOrWhiteSpace($BookmarksFile)) {
    $engineArgs += @("--bookmarks-file", $BookmarksFile)
}
if ($null -ne $ExtraArgs -and $ExtraArgs.Count -gt 0) {
    # P8-4: these used to be declared and documented but never forwarded, so a
    # manual (non-preset) capture silently dropped every extra engine flag.
    $engineArgs += @($ExtraArgs | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
}

if ([string]::IsNullOrWhiteSpace($Out)) {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $tag = if ([string]::IsNullOrWhiteSpace($Preset)) { "manual" } else { $Preset }
    $dir = Join-Path $buildRoot "screenshots"
    New-Item -ItemType Directory -Force $dir | Out-Null
    $Out = Join-Path $dir "$stamp-$tag.png"
}
$outDir = Split-Path -Parent $Out
if (-not [string]::IsNullOrWhiteSpace($outDir)) { New-Item -ItemType Directory -Force $outDir | Out-Null }

# Logs go to the temp dir, not next to the capture: goldens live under tools/golden
# and every capture used to leave a .stdout.log/.stderr.log sibling behind.
$logDir = Join-Path ([IO.Path]::GetTempPath()) "TinyEngineScreenshot"
New-Item -ItemType Directory -Force $logDir | Out-Null
$logStem = [IO.Path]::GetFileNameWithoutExtension($Out) + "-" + (Get-Date -Format "HHmmss")
$stdout = Join-Path $logDir ($logStem + ".stdout.log")
$stderr = Join-Path $logDir ($logStem + ".stderr.log")
$frames = [Math]::Max($Frame + 5, 20)

Write-Host ("[screenshot] preset={0} scene={1}" -f $(if ($Preset) { $Preset } else { "-" }), $Scene)
Write-Host ("[screenshot] engine args: {0}" -f ($engineArgs -join " "))
$statsArgs = @()
if ($StatsFrame) { $statsArgs = @("--stats-frame") }
$shotArgs = @("--selftest", "$frames", "--screenshot", $Out, "--screenshot-frame", "$Frame") + $statsArgs + $viewportArgs + $engineArgs
$shotArgLine = ($shotArgs | ForEach-Object { Quote-NativeArg $_ }) -join " "
$p = Start-Process -FilePath $exe -ArgumentList $shotArgLine `
     -WorkingDirectory $repoRoot -RedirectStandardOutput $stdout -RedirectStandardError $stderr -Wait -PassThru -NoNewWindow

$stderrBytes = (Get-Item -LiteralPath $stderr).Length
$pngOk = Test-Path -LiteralPath $Out
Write-Host ("[screenshot] exit={0} stderr={1} bytes png={2}" -f $p.ExitCode, $stderrBytes, $pngOk)

# Editor mode writes informational lines to stderr (e.g. the meshlet replace
# notice), so stderr alone is not a failure. Validation errors are.
$failed = ($p.ExitCode -ne 0) -or (-not $pngOk)
$validation = Select-String -LiteralPath $stdout -Pattern '\[Validation\] errors=(\d+) warnings=(\d+)' | Select-Object -Last 1
if ($validation) {
    Write-Host ("[screenshot] {0}" -f $validation.Line.Trim())
    if ($validation.Matches[0].Groups[1].Value -ne "0") { $failed = $true }
}
if ($failed) {
    Get-Content -LiteralPath $stdout -Tail 30
    if ($stderrBytes -gt 0) { Get-Content -LiteralPath $stderr -Tail 10 }
    exit 1
}
Write-Host "[screenshot] result -> $Out"

if ([string]::IsNullOrWhiteSpace($Golden)) { exit 0 }
if (-not (Test-Path -LiteralPath $Golden)) { throw "Golden image not found: $Golden" }

$pythonExe = Resolve-Python -Explicit $Python
if ([string]::IsNullOrWhiteSpace($pythonExe)) {
    throw "Golden compare needs Python with Pillow + numpy (set -Python or DSH_PYTHON)."
}
$diffScript = Join-Path $repoRoot "tools\image_diff.py"
$diffArgs = @($diffScript, "--baseline", $Golden, "--current", $Out, "--max-mean", "$MaxMeanDiff")
if ($MaxOver8Percent -ge 0.0) { $diffArgs += @("--max-over8-percent", "$MaxOver8Percent") }
if (-not [string]::IsNullOrWhiteSpace($DiffImage)) { $diffArgs += @("--diff", $DiffImage) }
$diffLine = ($diffArgs | ForEach-Object { Quote-NativeArg $_ }) -join " "
$dp = Start-Process -FilePath $pythonExe -ArgumentList $diffLine -WorkingDirectory $repoRoot -Wait -PassThru -NoNewWindow
if ($dp.ExitCode -ne 0) {
    Write-Host ("[screenshot] REGRESSION: golden compare failed (exit {0})" -f $dp.ExitCode)
    exit 1
}
Write-Host "[screenshot] golden compare PASS"
exit 0
