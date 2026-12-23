---
id: systems/climate-zone
title: 局部气候带（Climate Zone）
type: system
scope: src/Render/ClimateZone.h, src/Render/ClimateZone.cpp, src/Scene/FeatureComponents.h, src/Scene/FeatureComponents.cpp, src/Core/ApplicationRender.cpp, src/Core/ApplicationCVars.cpp, src/Core/Application.h, src/Core/EngineConfig.cpp, src/Core/FrameInfo.h, src/Scene/Scene.h, src/Scene/Scene.cpp, src/Scene/SceneComponents.cpp, shaders/lighting.frag, shaders/pond.frag
read-when: 在场景里摆放局部天气 / 昼夜 / 萤火虫区域，调气候带预设或新增预设，或修改 ambientScale 对天光 / 雾 / 水面的影响
size: ~150 行
updated: 2026-12-23
---

# 局部气候带（Climate Zone）

## 1. 这篇解决什么

场景里想只在地图某一块区域换一套氛围：一片湖在暴雨夜里、一处高地是阴天雪湖、另一处湖边是夏夜萤火虫，而其它地方保持原本的金橙时刻。原有的 `scene.weather` / `scene.sky` / `scene.sun` / `scene.grade` 都是**整场景一套**（`sceneComponents`），不能局部生效。

气候带是一个**实体组件** `effects.climateZone`（决策 257）：挂到任意有 Transform 的实体上，`center`/`size`/`rotation` 定义局部盒体，`blendRadius` 给出盒外线性过渡带，`preset` 选一套内置氛围。相机进入盒体时，每帧在 `ApplicationRender::render()` 开头把这套氛围按权重混合进 `EngineSettings`，离开后自动回到基线。最多同时存在 8 个区域（`kMaxClimateZones`），同一时刻只应用**权重最大**的一个。

## 2. 组件字段（`ClimateZoneComponent`）

| 字段 | 默认 | 说明 |
|---|---|---|
| `enabled` | true | 关闭后该区域不参与求值 |
| `center` | (0,0,0) | 盒体中心（实体局部空间） |
| `size` | (120,80,120) | 盒体尺寸（米） |
| `rotation` | (0,0,0) | 欧拉角（度，T·Ry·Rx·Rz） |
| `blendRadius` | 22 | 盒外过渡带宽度：盒内权重 1，距盒面 `blendRadius` 处线性降到 0 |
| `weight` | 1 | 区域总强度（0..1），最终权重 = `weight * volumeWeight` |
| `preset` | 1 | 1 = 雨夜暴风雨，2 = 冬日雪湖，3 = 夏夜萤火虫（编辑器里是枚举下拉） |
| `weatherType` | -1 | -1 = 跟随预设；0 雨 / 1 雪 |
| `weatherIntensity` | -1 | -1 = 跟随预设；其余乘到降水强度 |
| `fireflyCount` | -1 | -1 = 跟随预设；>= 0 覆盖萤火虫数量（0 = 关） |
| `fireflyRadius` | -1 | -1 = 跟随预设；萤火虫分布半径 |
| `fireflyOffset` | (0,5,0) | 萤火虫中心相对盒体中心的偏移 |

权重函数与 `PostProcessVolume` 的 `volumeWeight` 同一套：把相机变换到盒体局部空间，每轴 `clamp((halfExtent - |local|) / blendRadius, 0, 1)`，三轴相乘。

## 3. 三套预设（`climatePresetState`，`src/Render/ClimateZone.cpp`）

| 预设 | 天气 | 光照 / 天光 | 天空 / 云 | 其它 |
|---|---|---|---|---|
| 1 雨夜暴风雨 `StormNight` | 雨，intensity 1.05、wind 14、wetness 1.0、闪电率 0.42 / 强度 1.0 | `sunEnabled=false`，`lightColor (0.42,0.54,0.92,0.35)`、`exposure 1.45`、`ambientScale 0.16` | skyIntensity 0.085 / saturation 0.55 / horizon 0.70；云 coverage 1.0、density 2.0、ambient 0.13、speed 58 | 雾 start 18 / density 0.0055 / heightFalloff 0.22；bloom 1.5 / 0.24；grade sat 0.86 contrast 1.20 temp 4300；lens vignette 0.42；池面涟漪 2.4 |
| 2 冬日雪湖 `WinterSnowLake` | 雪，intensity 1.0、wind 2.4 | `lightColor (0.92,0.95,1.0,0.95)`、`exposure 1.02`、`ambientScale 1.05` | skyIntensity 0.88 / saturation 0.30 / horizon 1.35 / disk 1.6；云 coverage 0.82、density 1.15、ambient 0.58、speed 9 | 雾 start 60 / density 0.0011；bloom 2.0 / 0.15；grade sat 0.88 contrast 1.05 temp 7100；lens vignette 0.16；池面涟漪 0.40 |
| 3 夏夜萤火虫 `SummerFirefly` | 关闭降水 | `sunEnabled=true` 当「月亮」：sunIntensity 0.55、angularRadius 2.4、glow 0.55、flare 0.22、色 (0.80,0.88,1.0)；`lightColor (0.62,0.72,1.0,0.30)`、`exposure 1.55`、`ambientScale 0.085` | skyIntensity 0.075 / saturation 1.15 / halo 0.70 / horizon 1.10 / disk 2.4；云 coverage 0.22、density 0.55、ambient 0.035 | 雾 start 55 / density 0.0010；bloom 1.25 / 0.30；grade sat 1.10 contrast 1.06 temp 5200 tint 0.02；lens vignette 0.30；池面涟漪 0.8；fireflyCount 115 / radius 26 / offset (0,4.5,0) |

`blendEngineSettings(settings, state, weight)` 以**当前基线**为起点按权重线性插值（所以边界处是平滑过渡，而不是跳变）；`blendEngineSettings` 之后再 `applyWeather`，保证预设「无降水」时也会把基线里的 `scene.weather` 压掉。

## 4. ambientScale：天光缩放下发到哪

`EngineSettings::ambientScale` 默认 1.0（配置键 `lighting.ambientScale`），每帧写进 `GlobalUbo.ambientLightColor.x`（偏移 64，之前无人读）：

- `shaders/lighting.frag`：`ambient = (kD_ambient * diffuseIBL + specularIBL) * ubo.ambientLightColor.x`；`fogColour = SampleFogColor(V) * ubo.ambientLightColor.x`（闪电补光在其后，不被压暗）。
- `shaders/pond.frag`：水体散射 `litDeep/litShallow`、太阳高光、sparkle、泡沫、`envReflection`、雾色全部乘 `ambientScale`（泡沫下限 `max(ambientScale, 0.18)`）；`ambientScale < 1` 时按 `nightness = 1 - clamp(ambientScale, 0, 1)` 把散射色从白天青绿拉向冷蓝，避免夜里湖面变成「黑坑 + 亮绿边」。白天 `ambientScale == 1` 时数值与之前完全一致，金标画面不变。
- 反射通道（平面反射 / 环境图）本身是已着色的场景图或已乘过 `ambientScale` 的采样，不重复缩放。

## 5. 萤火虫与天气的接入

- `ApplicationRender::render()`：`r.climate.enabled`（bool，默认 true）时先 `render::restoreClimateBaseline(scene->getSettings(), climateBaseline)` 只回滚气候带自己拥有的字段（`blendEngineSettings` + `applyWeather` 写的那些），再 `evaluateClimateZones(*scene, cameraPos, settings)`。基线快照在第一次渲染时从当前 `EngineSettings` 取（因此在 CLI / 启动覆盖之后，保留 `--no-taa` / `--no-ssao` 等），之后每当 `Scene::syncSceneSettings()` 真正执行过（`Scene::settingsSyncRevision()` 版本号变化）时重取。**不要改回每帧 `scene->syncSceneSettings()`**：那会按组件重置所有组件-owned 字段（`taaEnabled` / `ssaoEnabled` / …），冲掉启动覆盖，`--no-taa` 失效 → `BookmarkCheck` 的确定性契约失效（TAA 速度附件内容未定义，每次运行漂移，见决策 137）。
- 萤火虫：`climateBlend.fireflyCount > 0` 时用 `fireflies.configure(count, climateBlend.fireflyCenter, climateBlend.fireflyRadius)`，否则退回 `r.diagnostics` 的沿视线 25 m 诊断萤火虫；两者都走 `lightSources.addPointLight` + 粒子实例。
- 降水与萤火虫粒子合并进同一个 `extraInstances`，天气块 / 萤火虫块不再各自 `setExtraInstances`，避免互相覆盖。
- 调试：`--set r.climate.debug=1`（bool）打印 `[Climate] active=.. weight=.. preset=.. fireflies=.. weather=.. type=.. intensity=.. ambientScale=..`。CVar 注册在 `src/Core/ApplicationCVars.cpp`。

## 6. 测试场景里已摆好的三个区域（`Resources/Scenes/test.scene.json`）

坐标为**原始世界坐标**（未 rebase；引擎在相机远离原点时会做 origin rebase，日志里的坐标可能已减去 delta）。

| 实体 | 位置 | size / blend | 预设 | 覆盖 | 推荐机位（`--camera x,y,z,pitch,yaw`，弧度） |
|---|---|---|---|---|---|
| `ClimateZone_StormNight` | (-2193.7, 395.0, 1713.9) | 240×150×240 / 40 | 1 雨夜暴风雨 | 无（覆盖大湖 pond 69，水位 366.2） | `-2155,395,1724,0.6,-2.008` |
| `ClimateZone_WinterSnowLake` | (-1914.8, 440.0, 785.9) | 240×150×240 / 40 | 2 冬日雪湖 | 无（最高湖 pond 28，水位 408.0，近雪线） | `-1850,450,830,0.32,-2.168` |
| `ClimateZone_SummerFirefly` | (-1233.8, 276.0, 2521.7) | 200×110×200 / 36 | 3 夏夜萤火虫 | fireflyCount 150 / radius 26 / offset (0,1.5,0)（pond 55，水位 272.9） | `-1272,277,2550,0.08,2.21` |

默认相机不在任何区域内（`active=0`，仍是金橙时刻基线）。`--set r.climate.enabled=0` 可做 A/B 对照。

## 7. 已知限制

- 同一时刻只应用权重最高的一个区域；多区域重叠不叠加、不混合。
- 气候带开启时每帧做一次气候字段回滚（约 50 个字段赋值，O(1)）+ 区域求值；基线快照只在首次渲染与每次 `Scene::syncSceneSettings()` 之后重建（`Application.h` 的 `climateBaseline` / `climateBaselineSyncRevision` / `climateBaselineValid`）。运行期若绕过组件系统直接改气候-owned 的 `EngineSettings` 字段，下一帧会被基线回滚掉 —— 改这些参数要走场景组件（会触发 `syncSceneSettings()`，版本号变化后自动重取基线）。
- 雪地观感里的白色地形来自**海拔雪线**（`shaders/mrt.frag` 地形材质，约 y≈444 以上），气候带不改地形反照率，所以雪湖要摆在接近雪线的高度才有雪地。
- 气候带只改全局氛围参数，不渲染额外几何、不隔断降雨粒子；降水仍是跟随相机的 billboard 粒子（既有天气系统的局限）。
- 预设参数硬编码在 `climatePresetState()`；新增预设要同时改枚举下拉（`FeatureComponents.cpp`）与 preset 范围（1..3）。
- 权重只按相机位置求值，不含旋转，也不是体积雾式的射线积分；相机贴在过渡带上时随位置平滑变化。

## 8. 相关

- 决策记录：[decisions](../10-architecture/decisions.md) 决策 257
- 天气 / 粒子：`scene.weather` 组件（`src/Scene/SceneComponents.cpp`）、`config/presets/particles/*.json`、`r.weather.*` CVar
- 局部雾盒：[fog-volume](fog-volume.md)；后处理体积 `effects.fxVolume`（`src/Render/PostProcessVolume.*`）
- 相机与 `--camera` 参数：[cli-reference](../50-validation/cli-reference.md)
