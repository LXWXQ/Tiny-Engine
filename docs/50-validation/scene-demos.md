---
id: validation/scene-demos
title: 效果演示场景包
type: validation
scope: tools/SceneDemos.ps1, tools/templates/scene-demos.csv
read-when: 想「看一眼某个效果」、给美术/评审演示、或怀疑某个效果没了
size: ~57 行
updated: 2026-12-15
---

# 效果演示场景包（G4）

> 由 `tools\SceneDemos.ps1 -Update` 生成（2026-12-15 18:00），表格来源 `tools/templates/scene-demos.csv`。
> 每一行的「一条命令」都是 `TinyEngine.exe --scene <场景> --camera 0,3.6,-14,12,135 <额外参数> --set r.ui.panels=false --selftest 40 --screenshot <out.png>`。

**为什么不是「一个效果一个新场景文件」**：27 个效果里大部分只是 CVar 开关，在 showcase 上就能看；
为它们各复制一份场景，等于「同一份 showcase 换一个开关」，很快就会和 showcase 脱节。
真正需要独立场景的只有「靠组件承载参数」的那几个 —— 雾盒（`a5-fog`）、贴花（`a7-decal`）、
接触阴影探针（`a9-contact`）、天气（`weather` / `snow`），它们本来就是人能在编辑器里打开的场景。

**怎么验**：`tools\SceneDemos.ps1` 逐行跑一遍，断言退出码为 0、截图写出来了、且不是全黑（32×32 抽样均值 ≥ 2.0）。
`-List` 只打印命令行，`-Effect <id>` 只跑一条，`-Markdown` 输出下面的表。

| 效果 | 场景 | 额外参数 | 看什么 |
|---|---|---|---|
| `bloom` | `tools/scenes/showcase/showcase.scene.json` | - | showcase 的太阳与自发光体 |
| `ssao` | `tools/scenes/showcase/showcase.scene.json` | - | Helmet 与球体接触处 |
| `ssr` | `tools/scenes/showcase/showcase.scene.json` | - | 湿地与金属球反射 |
| `taa` | `tools/scenes/showcase/showcase.scene.json` | - | 摇镜下的边缘稳定性 |
| `water` | `tools/scenes/showcase/showcase.scene.json` | - | 地形上的水面 |
| `fog` | `tools/scenes/showcase/a5-fog.scene.json` | - | 30x10x36 雾盒（effects.fogVolume） |
| `clouds` | `tools/scenes/showcase/showcase.scene.json` | `--cloud-demo` | --cloud-demo 生成的演示云 |
| `godrays` | `tools/scenes/showcase/showcase.scene.json` | `--camera 0,3.6,-14,35,45` | 太阳位于画面内才有光路 |
| `sun` | `tools/scenes/showcase/showcase.scene.json` | `--camera 0,3.6,-14,-0.5,2.36` | 镜头光晕散景（日盘在 Lighting 天空分支） |
| `rain` | `tools/scenes/weather/weather.scene.json` | - | effects.weather 降水 |
| `snow` | `tools/scenes/weather/snow.scene.json` | - | effects.weather 雪 |
| `lightning` | `tools/scenes/weather/weather.scene.json` | - | effects.weather 闪电 |
| `embers` | `tools/scenes/showcase/showcase.scene.json` | - | 粒子批里的萤火/余烬 |
| `smoke` | `tools/scenes/showcase/showcase.scene.json` | - | 粒子批里的烟 |
| `npr` | `tools/scenes/showcase/showcase.scene.json` | `--set r.render.noWater=true --set r.npr.mode=1` | toon 量化 + 屏幕空间描边 |
| `ssgi` | `tools/scenes/showcase/showcase.scene.json` | - | 间接光色相渗透 |
| `grade` | `tools/scenes/showcase/showcase.scene.json` | - | tonemap / 曝光链 |
| `heightfog` | `tools/scenes/showcase/showcase.scene.json` | - | 地形高度雾 |
| `foganiso` | `tools/scenes/showcase/showcase.scene.json` | - | 各向异性雾 |
| `decals` | `tools/scenes/showcase/a7-decal.scene.json` | - | 贴花盒投影（effects.decal） |
| `contact` | `tools/scenes/probe/a9-contact.scene.json` | - | SSAO 核内的接触阴影采样 |
| `vignette` | `tools/scenes/showcase/showcase.scene.json` | - | Present 暗角 |
| `lenschroma` | `tools/scenes/showcase/showcase.scene.json` | - | Present 色差 |
| `lensdirt` | `tools/scenes/showcase/showcase.scene.json` | - | Present 脏镜头 |
| `atmosphere` | `tools/scenes/showcase/showcase.scene.json` | `--camera 0,3.6,-14,28,135` | 大气 LUT（只改背景像素） |
| `motion` | `tools/scenes/showcase/showcase.scene.json` | `--camera-pan 120` | 运动模糊需要相机移动（TD-39） |
| `lake-valley` | `tools/scenes/showcase/lake-valley.scene.json` | `--camera -40,13.795,52,-0.06109,2.37365 --set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=8` | 展示场景：草坡+湖面波光/反射+植被+云+26 度太阳（缩略图 tools/scenes/showcase/thumbnails/lake-valley.png） |

**已知边界**：

- `motion`（运动模糊）静态机位下是空操作，这一行靠 `--camera-pan 120` 让相机平移（TD-39：它没有静止金标对）。
- `clouds` 依赖 `--cloud-demo`、`godrays` / `sun` 依赖特定机位（太阳要进画面，决策 177），这两类「参数即场景」的行没有独立场景文件。
- 全黑判定用的是抽样均值，只挡「什么都没渲出来」；它不判断效果好看不好看 —— 那由金标（`tools\Golden.ps1`）和人工看负责。
- `--camera` 的 pitch / yaw 单位是**弧度**（`docs/50-validation/cli-reference.md` §3）：上面的固定前缀 `--camera 0,3.6,-14,12,135` 以及 `godrays` / `atmosphere` 两行目前写的是角度（既有 bug，机位不对），要正确取景请照 `sun` / `lake-valley` 两行写弧度（决策 231）。

