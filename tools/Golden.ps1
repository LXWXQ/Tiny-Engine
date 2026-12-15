[CmdletBinding()]
param(
    [string]$Phase = "",
    [switch]$Update,
    [switch]$Diff,
    [string]$BuildDir = "build",
    [string]$Config = "Release",
    [string]$Only = "",
    [string]$Python = "",
    [string]$CaptureDir = "",
    [double]$MaxMeanDiff = 1.0,
    [double]$MaxOver8Percent = 0.5,
    [int]$Frame = 40,
    [switch]$KeepEngineConfig,
    [switch]$PrepareAssets,
    [switch]$AutoEffectCases,
    [switch]$NoAutoEffectCases,
    [switch]$EffectOnly,
    [switch]$ListCases,
    [string]$VulkanSdk = $env:VULKAN_SDK
)

# ---------------------------------------------------------------------------
# Stage-scoped golden-image regression (P8-4, decision 149).
#
#   tools\Golden.ps1 -Phase p8 -Update      regenerate tools\golden\p8\*.png
#   tools\Golden.ps1 -Phase p6              compare against the goldens
#   tools\Golden.ps1                        every phase (effects included)
#   tools\Golden.ps1 -EffectOnly            only the p9-effect-<id>-on/off cases
#   tools\Golden.ps1 -NoAutoEffectCases     skip the registry-generated cases
#   tools\Golden.ps1 -ListCases             show the case table
#
# Every case is one named preset (or an explicit scene + camera + extra args)
# rendered through tools\Screenshot.ps1, which owns the single source of truth
# for presets and for how a frame is captured (runtime mode, panels off).
# Comparison goes through tools\image_diff.py: it looks at every pixel and
# separates shading differences from new holes, so a tolerance can be stated in
# "mean channel difference" without hiding pinholes (decision 126).
#
# Goldens are keyed by phase + case name: tools\golden\<phase>\<case>.png.
# Captures go to <CaptureDir>\<phase>\<case>.png (default build-ninja\golden-run),
# so a failing run leaves the PNG and the amplified diff next to each other.
#
# ASCII-only on purpose: Windows PowerShell 5.1 reads .ps1 without a BOM as ANSI.
# ---------------------------------------------------------------------------

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $repoRoot

$screenshotScript = Join-Path $repoRoot "tools\Screenshot.ps1"
$diffScript = Join-Path $repoRoot "tools\image_diff.py"
if (-not (Test-Path -LiteralPath $screenshotScript)) { throw "missing $screenshotScript" }
if (-not (Test-Path -LiteralPath $diffScript)) { throw "missing $diffScript" }

if ([string]::IsNullOrWhiteSpace($VulkanSdk)) { $VulkanSdk = $env:VULKAN_SDK } else { $env:VULKAN_SDK = $VulkanSdk }

$sceneHelmet = "tools\scenes\probe\m141-temporal-accum.scene.json"
$cameraHelmet = "0,1,4.2,0,210"

# Phase table. Each case: Name (golden file stem), then either Preset (resolved by
# Screenshot.ps1) or Scene/Camera/Extra (manual capture), plus tolerances.
# Tolerances are mean channel difference in 0..255 and percent of pixels over the
# 8-level threshold; both are per case so a 2M-triangle meshlet shot can be looser
# than a small extension shot.
$cases = [ordered]@{
    "p6" = @(
        @{ Name = "p6-2m-plain";          Preset = "p6-2m-plain";           MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p6-2m-replace";        Preset = "p6-2m-replace";         MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p6-2m-lod2";           Preset = "p6-2m-lod2";            MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p6-2m-lodbase8";       Preset = "p6-2m-lodbase8";        MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p6-multi-replace";     Preset = "p6-multi-replace";      MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p6-empty-teapot";      Preset = "p6-empty-teapot";       MaxMean = 1.0; MaxOver8 = 0.5 }
    )
    "p5" = @(
        @{ Name = "p5-helmet-still";      Scene = $sceneHelmet; Camera = $cameraHelmet; MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p5-helmet-pan1";       Scene = $sceneHelmet; Camera = $cameraHelmet; Extra = @("--camera-pan", "1"); MaxMean = 1.0; MaxOver8 = 0.5 }
    )
    "p8" = @(
        @{ Name = "p8-film-grain-off";    Scene = $sceneHelmet; Camera = $cameraHelmet; Extra = @("--set", "r.ext.grain=false"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p8-film-grain";        Scene = $sceneHelmet; Camera = $cameraHelmet; Extra = @("--set", "r.ext.grain=true", "--set", "r.ext.grain.strength=0.2"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p8-velocity-diff";     Scene = $sceneHelmet; Camera = $cameraHelmet; Extra = @("--set", "r.debug.velocityDiff=true"); MaxMean = 1.0; MaxOver8 = 0.5 }
    )
    "p7" = @(
        @{ Name = "p7-visibility-x"; Scene = "tools\scenes\probe\m141-temporal-accum.scene.json"; Camera = "0,1,4.2,0,210"; Extra = @("--set", "r.p7.visibilitySlice=1"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p7-sky-occlusion"; Scene = "tools\scenes\probe\m141-temporal-accum.scene.json"; Camera = "0,1,4.2,0,210"; Extra = @("--set", "r.p7.skyOcclusion=true"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p7-visibility-scene"; Scene = "tools\scenes\probe\m141-temporal-accum.scene.json"; Camera = "0,1,4.2,0,210"; Extra = @("--set", "r.p7.visibilitySlice=2", "--set", "r.p7.volumeSource=1"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p7-volume-follow";   Scene = "tools\scenes\probe\m141-temporal-accum.scene.json"; Camera = "0,1,8,0,210"; Extra = @("--set", "r.p7.skyOcclusion=true", "--set", "r.p7.volumeSource=1", "--set", "r.p7.volumeFollow=true"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p7-far-geometry";   Scene = "tools\scenes\probe\p7-far-geometry.scene.json"; Camera = "0,120,-900,-0.06,0"; Extra = @("--set", "r.atmosphere.enabled=1", "--set", "r.atmosphere.sunScale=20", "--set", "r.godray.intensity=4", "--set", "r.godray.weight=0.5", "--set", "r.exposure.bias=0.1"); Frame = 25; MaxMean = 0.05; MaxOver8 = 0.05 } # TD-41: far geometry beyond 833 m + sun, locks the kSkyDepth classification
    @{ Name = "p7-cloud-sun-occlusion"; Scene = "tools\scenes\probe\p7-cloud-sun-occlusion.scene.json"; Camera = "0,80,-900,0.2094,0"; Extra = @("--set", "r.exposure.bias=0.05", "--set", "r.sun.flare=1", "--set", "r.cloud.shadow.strength=1.0", "--set", "r.godray.intensity=0"); Frame = 40; MaxMean = 0.10; MaxOver8 = 0.1 } # TD-35: sun disk dimmed by cloud shadow at a 2.7 km crossing
    )
    # M1 (scene-fx-editor-plan): showcase scene + light presets + color grading + light toggle.
    "p9" = @(
        @{ Name = "p9-showcase";   Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-lights-off"; Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.light.local=0"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-grade";      Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.scene.lightPreset=1", "--set", "r.grade.tonemap=1", "--set", "r.grade.saturation=1.25", "--set", "r.grade.whiteBalance=true", "--set", "r.grade.temp=5200"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-preset-noon";     Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.scene.lightPreset=0"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-preset-golden";   Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.scene.lightPreset=1"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-preset-overcast"; Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.scene.lightPreset=2"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-preset-night";    Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.scene.lightPreset=3"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-view-wireframe"; Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.debug.view=1", "--set", "r.render.wireframeView=true"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-view-depth";     Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.debug.view=2"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-view-normals";   Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.debug.view=3"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-view-unlit";     Scene = "tools\scenes\showcase\showcase.scene.json"; Camera = "0,3.6,-14,0,0"; Extra = @("--set", "r.render.noWater=true", "--set", "r.debug.view=4", "--set", "r.render.unlit=true"); MaxMean = 1.0; MaxOver8 = 0.5 },
        @{ Name = "p9-underwater-snell-on";  Scene = "tools\scenes\probe\td38-underwater.scene.json"; Camera = "0,0.3,-4,-1.2,3.14159"; Extra = @("--set", "r.atmosphere.enabled=1", "--set", "r.water.refract=1"); MaxMean = 1.0; MaxOver8 = 0.5 }, # TD#38: underwater Snell window -- r.water.refract on
        @{ Name = "p9-underwater-snell-off"; Scene = "tools\scenes\probe\td38-underwater.scene.json"; Camera = "0,0.3,-4,-1.2,3.14159"; Extra = @("--set", "r.atmosphere.enabled=1", "--set", "r.water.refract=0"); MaxMean = 1.0; MaxOver8 = 0.5 }  # TD#38: underwater Snell window -- off (difference vs on is the refraction itself)
    )
}

# R1 B20：效果注册表 -> 金标用例。注册表是唯一权威，这里不再手写一份。
# 每条注册过的效果生成 <id>-on / <id>-off 两条用例；没有独立 CVar 的效果
# （fog / clouds / sun，只由组件控制）跳过 —— 它们的开关金标在组件级用例里。
# 逐像素不可重复的效果（见下面 maxOver8 处的注释）。加新条目要给出实测抖动数字。
$JitteryEffects = @("motion")

function Merge-AutoEffectCases {
    $engineExe = Join-Path $repoRoot (Join-Path $BuildDir (Join-Path $Config "TinyEngine.exe"))
    if (-not (Test-Path -LiteralPath $engineExe)) {
        throw "missing $engineExe (build TinyEngine before using -AutoEffectCases)"
    }
    $dumpArgs = @("--scene", "tools\scenes\showcase\showcase.scene.json",
                  "--set", "r.render.noWater=true", "--selftest", "2", "--dump-effects")
    $dumpOut = @(& $engineExe @dumpArgs 2>&1 | ForEach-Object { "$_" })
    $added = 0
    foreach ($line in $dumpOut) {
        if ($line -notmatch '^\[effects\] id=') { continue }
        $id = if ($line -match 'id=(\S+)') { $Matches[1] } else { "" }
        $cvar = if ($line -match 'cvar=(\S+)') { $Matches[1] } else { "-" }
        $on = if ($line -match ' on=(\S+)') { $Matches[1] } else { "" }
        $off = if ($line -match ' off=(\S+)') { $Matches[1] } else { "" }
        $cam = if ($line -match ' camera=(\S+)') { $Matches[1] } else { "-" }
        # TD-39：注册表可以给某条效果指定"金标专用额外参数"（例如运动模糊要 --camera-pan）。
        # extra= 是行尾最后一段，可能含空格（--camera-pan 1），必须吃到行尾。
        $extraFromRow = if ($line -match ' extra=(.+)$') { $Matches[1].Trim() } else { "-" }
        if ([string]::IsNullOrWhiteSpace($id) -or $cvar -eq "-" -or $cvar -eq "") { continue }
        $base = @("--set", "r.render.noWater=true")
        if ($cvar -eq "r.render.noWater") { $base = @() }
        # G1：TAA 的抖动是帧间的（每帧重建 history），同一份 exe 连跑两次都能差出
        # mean 1.19 / over8 3.4%，把 p9 的 24 条效果用例全拖红。所以除了"被测的就是
        # TAA"那两条，其余全部关掉 TAA，让 ON/OFF 只反映效果本身。
        if ($id -ne "taa") { $base = @($base) + @("--set", "r.render.noTaa=true") }
        foreach ($pair in @(@("on", $on), @("off", $off))) {
            if ([string]::IsNullOrWhiteSpace($pair[1])) { continue }
            $extra = @($base) + @("--set", ($cvar + "=" + $pair[1]))
            if ($extraFromRow -ne "-" -and -not [string]::IsNullOrWhiteSpace($extraFromRow)) {
                $extra += @($extraFromRow -split "\s+" | Where-Object { $_ -ne "" })
            }
            # TD-39：有些效果的输出本身带帧间抖动 —— 运动模糊按"相机这一帧走了多远"算速度，
            # ON 那张图逐像素不可重复（实测 over8 ≈ 1.05%），OFF 那张则是 0.000%。
            # 只放宽 over8、保留 mean 阈值：效果整体消失时 ON 会退化成 OFF，mean_diff 2.9 仍会被抓住。
            $maxOver8 = if ($JitteryEffects -contains $id) { 2.0 } else { 0.5 }
            $cases["p9"] = @($cases["p9"]) + @(@{
                Name = ("p9-effect-" + $id + "-" + $pair[0])
                Scene = "tools\scenes\showcase\showcase.scene.json"
                Camera = if ($cam -eq "-" -or [string]::IsNullOrWhiteSpace($cam)) { "0,3.6,-14,0,0" } else { $cam }
                Extra = $extra
                MaxMean = 1.0
                MaxOver8 = $maxOver8
            })
            $added += 1
        }
    }
    Write-Host ("[golden] auto effect cases: {0}" -f $added)
}

# G1：效果用例默认就生成 —— 卡片的验收是"全量 cases >= 60 且 passed = cases"，
# 要是每次都得手加 -AutoEffectCases，CI 和本地跑的就可能不是同一套用例。
# 需要只跑手写用例时用 -NoAutoEffectCases。
if (-not $NoAutoEffectCases) { Merge-AutoEffectCases }

# A20/A8: weather effect goldens must run on a scene that actually has the
# scene.weather component (showcase has none, so ON/OFF would be identical).
if ($cases.Contains("p9")) {
    foreach ($case in $cases["p9"]) {
        # A8: 火星/烟同样要跑带 scene.weather 的场景，否则 ON/OFF 两张图完全一样（空金标）。
        if ($case.Name -like "p9-effect-rain-*" -or $case.Name -like "p9-effect-snow-*" -or
            $case.Name -like "p9-effect-lightning-*" -or $case.Name -like "p9-effect-embers-*" -or
            $case.Name -like "p9-effect-smoke-*") {
            $case.Scene = "tools\scenes\weather\weather.scene.json"
            if ($case.Name -like "p9-effect-snow-*") { $case.Scene = "tools\scenes\weather\snow.scene.json" }
        }
        # A5: 高度雾/各向异性要有远景 + 足够浓的雾才看得出来。showcase 的
        # density 0.00045 在 200 米内几乎没有雾，所以重定向到 a5-fog 副本（density 0.004）。
        if ($case.Name -like "p9-effect-heightfog-*" -or $case.Name -like "p9-effect-foganiso-*") {
            $case.Scene = "tools\scenes\showcase\a5-fog.scene.json"
        }
        # G1: clouds / fog 两条效果在裸 showcase 上是空金标（云在头顶、雾盒没实体），
        # 必须带 demo 开关把"被测对象"放出来：--cloud-demo 造云层、--fog-demo 造雾盒。
        if ($case.Name -like "p9-effect-clouds-*") {
            $case.Extra = @($case.Extra) + @("--cloud-demo")
        }
        if ($case.Name -like "p9-effect-fog-*") {
            $case.Extra = @($case.Extra) + @("--fog-demo")
        }
        # A7: 贴花要有地形/模型承接，showcase 副本 a7-decal 里放了两个贴花实体。
        if ($case.Name -like "p9-effect-decals-*") {
            $case.Scene = "tools\scenes\showcase\a7-decal.scene.json"
            $case.Extra = @($case.Extra) + @("--set", "r.render.noWater=true")
        }
    }
}

function Show-Cases {
    foreach ($phase in $cases.Keys) {
        foreach ($case in $cases[$phase]) {
            $kind = if ($case.Preset) { "preset=$($case.Preset)" } else { "scene=$($case.Scene)" }
            Write-Host ("  {0,-4} {1,-20} {2}" -f $phase, $case.Name, $kind)
        }
    }
}

if ($ListCases) {
    Write-Host "[golden] cases:"
    Show-Cases
    exit 0
}

$phases = @()
if ([string]::IsNullOrWhiteSpace($Phase)) {
    $phases = @($cases.Keys)
}
else {
    foreach ($requested in ($Phase -split "[,;]")) {
        $name = $requested.Trim()
        if ([string]::IsNullOrWhiteSpace($name)) { continue }
        if (-not $cases.Contains($name)) {
            throw ("Unknown phase '$name'. Known: " + (@($cases.Keys) -join ", ") + " (see -ListCases)")
        }
        $phases += $name
    }
}
if ($phases.Count -eq 0) { throw "No phase selected." }
if ($Update -and $Diff) { throw "-Update and -Diff are mutually exclusive (omit both to diff)." }

$mode = if ($Update) { "update" } else { "diff" }
$goldenRoot = Join-Path $repoRoot "tools\golden"
if ([string]::IsNullOrWhiteSpace($CaptureDir)) {
    $CaptureDir = Join-Path $repoRoot "build-ninja\golden-run"
}
elseif (-not [IO.Path]::IsPathRooted($CaptureDir)) {
    $CaptureDir = Join-Path $repoRoot $CaptureDir
}

function Reset-EngineConfig {
    # config/engine.json is rewritten by the engine on every exit (camera pose and
    # the toggles it owns). A golden must not depend on what the last run left
    # behind, so the tracked copy is restored before each capture. Use
    # -KeepEngineConfig when you are deliberately measuring a drifted config.
    $configPath = Join-Path $repoRoot "config\engine.json"
    if (-not (Test-Path -LiteralPath $configPath)) { return }
    $status = & git -C $repoRoot status --porcelain -- config/engine.json 2>$null
    if ([string]::IsNullOrWhiteSpace(($status -join ""))) { return }
    & git -C $repoRoot checkout -- config/engine.json 2>$null | Out-Null
    Write-Host "[golden] config/engine.json restored from index (use -KeepEngineConfig to skip)"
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

$pythonExe = ""
if ($mode -eq "diff") {
    $pythonExe = Resolve-Python -Explicit $Python
    if ([string]::IsNullOrWhiteSpace($pythonExe)) {
        throw "Diff mode needs Python with Pillow + numpy (set -Python or DSH_PYTHON)."
    }
}

$powerShellExe = (Get-Process -Id $PID).Path
if ([string]::IsNullOrWhiteSpace($powerShellExe)) { $powerShellExe = "powershell.exe" }

$onlyList = @()
if (-not [string]::IsNullOrWhiteSpace($Only)) {
    $onlyList = @($Only -split "[,;]" | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

if ($PrepareAssets) {
    # Generated p6 assets (2M-triangle .obj/.scene.json + split .idx) live outside the
    # git tree, so a fresh clone or a tools\Validate.ps1 clean needs them rebuilt once.
    $prepareScript = Join-Path $repoRoot "tools\PrepareGoldenAssets.ps1"
    Write-Host "[golden] preparing generated assets"
    & $powerShellExe -NoProfile -ExecutionPolicy Bypass -File $prepareScript | ForEach-Object { Write-Host "  $_" }
    if ($LASTEXITCODE -ne 0) { throw "asset preparation failed ($LASTEXITCODE); run tools\PrepareGoldenAssets.ps1 by hand" }
}

$results = @()
$started = Get-Date

foreach ($phase in $phases) {
    $caseList = @($cases[$phase])
    if ($EffectOnly) {
        $caseList = @($caseList | Where-Object { $_.Name -like "p9-effect-*" })
    }
    if ($onlyList.Count -gt 0) {
        $caseList = @($caseList | Where-Object { $onlyList -contains $_.Name })
        if ($caseList.Count -eq 0) {
            Write-Host "[golden] $phase : no case matched -Only"
            continue
        }
    }
    $goldenDir = Join-Path $goldenRoot $phase
    $runDir = Join-Path $CaptureDir $phase
    New-Item -ItemType Directory -Force $goldenDir | Out-Null
    New-Item -ItemType Directory -Force $runDir | Out-Null

    foreach ($case in $caseList) {
        $name = $case.Name
        $goldenPath = Join-Path $goldenDir ($name + ".png")
        $target = if ($mode -eq "update") { $goldenPath } else { Join-Path $runDir ($name + ".png") }
        $splat = @{
            BuildDir = $BuildDir
            Config   = $Config
            Out      = $target
            Mode     = "runtime"
            Frame    = $Frame
        }
        if ($case.Preset) { $splat.Preset = $case.Preset }
        else {
            $splat.Scene = $case.Scene
            $splat.Camera = $case.Camera
            if ($case.Scene -and -not (Test-Path -LiteralPath (Join-Path $repoRoot $case.Scene))) {
                $results += [pscustomobject]@{ Phase = $phase; Case = $name; Status = "NO-SCENE"; Detail = "missing $($case.Scene)"; Seconds = 0.0 }
                continue
            }
        }
        if ($case.Extra) { $splat.ExtraArgs = @($case.Extra) }
        if ($case.Frame) { $splat.Frame = [int]$case.Frame }

        if (-not $KeepEngineConfig) { Reset-EngineConfig }
        Write-Host ("[golden] {0}/{1} capturing ({2})" -f $phase, $name, $mode)
        # In-process call on purpose: "powershell -File script -ExtraArgs a b" flattens
        # the array into separate arguments, so the child bound the flags to the wrong
        # parameters (an early version died with "Unknown preset 'r.ext.grain=false'").
        # Screenshot.ps1 only ever exits 0/1, and "exit" inside a called script returns
        # to this one, so the exit code has to be read from $LASTEXITCODE.
        $captureCode = 0
        try {
            & $screenshotScript @splat | ForEach-Object { Write-Host "  $_" }
            $captureCode = $LASTEXITCODE
        }
        catch {
            Write-Host ("  [capture] " + $_.Exception.Message)
            $captureCode = 1
        }
        $pngOk = Test-Path -LiteralPath $target
        if ($captureCode -ne 0 -or -not $pngOk) {
            $results += [pscustomobject]@{ Phase = $phase; Case = $name; Status = "CAPTURE-FAIL"; Detail = "exit=$captureCode png=$pngOk"; Seconds = 0.0 }
            continue
        }
        if ($mode -eq "update") {
            $results += [pscustomobject]@{ Phase = $phase; Case = $name; Status = "UPDATED"; Detail = "-"; Seconds = 0.0 }
            continue
        }

        $t0 = Get-Date
        if (-not (Test-Path -LiteralPath $goldenPath)) {
            $results += [pscustomobject]@{ Phase = $phase; Case = $name; Status = "NO-GOLDEN"; Detail = "run -Update"; Seconds = 0.0 }
            continue
        }
        $maxMean = if ($null -ne $case.MaxMean) { [double]$case.MaxMean } else { $MaxMeanDiff }
        $maxOver8 = if ($null -ne $case.MaxOver8) { [double]$case.MaxOver8 } else { $MaxOver8Percent }
        $diffOut = Join-Path $runDir ($name + ".diff.png")
        $diffArgs = @(
            $diffScript,
            "--baseline", $goldenPath,
            "--current", $target,
            "--diff", $diffOut,
            "--max-mean", ("{0:0.###}" -f $maxMean),
            "--max-over8-percent", ("{0:0.###}" -f $maxOver8),
            "--label", ($phase + "/" + $name)
        )
        # image_diff.py reports a tolerance failure through stderr, and with
        # $ErrorActionPreference = "Stop" a native command that writes to stderr
        # raises NativeCommandError, so the exit code used to be swallowed as 2.
        # Relax the preference just for this call, then restore it.
        $line = ""
        $ErrorActionPreference = "Continue"
        try {
            $line = (& $pythonExe @diffArgs 2>&1 | Out-String).Trim()
            $diffCode = $LASTEXITCODE
        }
        catch {
            $line = $_.Exception.Message
            $diffCode = 2
        }
        finally {
            $ErrorActionPreference = "Stop"
        }
        $metric = ($line -split "`n" | Where-Object { $_ -like "*[[]diff[]]*" } | Select-Object -First 1)
        if ([string]::IsNullOrWhiteSpace($metric)) { $metric = $line }
        $status = if ($diffCode -eq 0) { "PASS" } elseif ($diffCode -eq 1) { "FAIL" } else { "DIFF-ERROR" }
        $results += [pscustomobject]@{
            Phase = $phase; Case = $name; Status = $status
            Detail = $metric.Trim(); Seconds = [Math]::Round(((Get-Date) - $t0).TotalSeconds, 2)
        }
    }
}

Write-Host ""
Write-Host "[golden] ================================ summary ================================"
foreach ($row in $results) {
    Write-Host ("[golden] {0,-4} {1,-20} {2,-12} {3}" -f $row.Phase, $row.Case, $row.Status, $row.Detail)
}
$updated = @($results | Where-Object { $_.Status -eq "UPDATED" }).Count
$passed = @($results | Where-Object { $_.Status -eq "PASS" }).Count
$failed = @($results | Where-Object { $_.Status -ne "PASS" -and $_.Status -ne "UPDATED" }).Count
$elapsed = [Math]::Round(((Get-Date) - $started).TotalSeconds, 1)
$goldenCount = @(Get-ChildItem -Path $goldenRoot -Recurse -Filter *.png -ErrorAction SilentlyContinue).Count
Write-Host ("[golden] mode={0} cases={1} updated={2} passed={3} failed={4} goldens={5} elapsed={6}s" -f `
    $mode, $results.Count, $updated, $passed, $failed, $goldenCount, $elapsed)
Write-Host ("[golden] goldens: {0}" -f $goldenRoot)
if ($mode -eq "diff") { Write-Host ("[golden] captures: {0}" -f $CaptureDir) }

if ($results.Count -eq 0) { exit 2 }
if ($failed -gt 0) {
    Write-Host "[golden] RESULT: FAIL"
    exit 1
}
if ($updated -gt 0) {
    Write-Host "[golden] RESULT: UPDATED (review the images, then commit tools\golden)"
    exit 0
}
Write-Host "[golden] RESULT: PASS"
exit 0
