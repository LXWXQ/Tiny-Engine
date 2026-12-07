---
id: roadmap/scene-fx-editor-plan
title: 场景效果与编辑器工具补齐计划
type: roadmap
scope: src/Render, src/Scene, src/Editor, shaders, tools/Golden.ps1
read-when: 要决定下一步往场景里加哪个效果或哪个编辑器工具时
size: ~400 行
updated: 2026-12-04
---

# 场景效果与编辑器工具补齐计划

> 本文是「先定方案、后按方案开发」的清单与排序：每个条目都写清落点、判据、开关、金标和工期估算，
> 做完一条就把状态改成 ✅ 并补一条读数。单项技术判定与阶段验收协议沿用
> [ue-borrowing-plan](ue-borrowing-plan.md) 的 §5.1 三道硬闸门，本文不复写。

## 0. 结论先行

**引擎缺的不是渲染能力，是「场景能表达的东西」。**

仓库里已经有 25 个 Pass、44 个着色器（32 个 frag + 12 个 comp）、48 个已注册 CVar、15 条金标；
但场景数据模型里**没有灯**、没有材质实例、没有后处理体积、没有贴花，
`src/Scene/SceneDescription.h:46 EntityDescription` 能写的只有 name / transform / meshPath /
`MaterialDescription`（7 个 PBR 标量 + 3 张贴图路径）/ `components` 元数据组件。
于是「代码改了很多，画面还是同一张脸」——因为画面里可被表达的东西一件都没加。

### 0.1 三档结论

| 档 | 批次 | 项数 | 工期估算 | 一句话 |
|---|---|---|---|---|
| 立刻做 | M1 | 7 | ~18 人日 | 先让效果**可见且可调**：展示场景、光照预设、灯光实体化 + 光照面板、视口显示模式、效果预设与 A/B、色彩分级、材质面板 |
| 接着做 | M2 | 8 | ~22 人日 | 画面质感：高度雾、镜头效果、PCSS、变换工装、组件预设、相机书签、场景模板、粒子预设 |
| 以后 | M3 | 7 | ~26 人日 | 后处理体积、贴花、接触阴影、性能折线图、GTAO、材质实例、体积云多散射 |

M1 验收只看四件事，全部可量化：

1. `tools/Golden.ps1` 从 15 条涨到 **20 条**，其中 4 条是「同一镜头、四套光照预设」；
2. 打开 showcase 场景后，用**一个下拉框**在 4 套光照预设之间切换，全屏像素差 `>8` 比例 ≥ 20%（要肉眼可见地不同）；
3. 视口显示模式 6 种（Lit / Unlit / Wireframe / 法线 / 深度 / AO），切到 Unlit 时 `lighting.frag` 分支跳过且帧时间下降；
4. 材质面板改 `roughnessFactor` 后，**不重新加载场景**，下一帧画面变化（金标 diff 可测）。

### 0.2 为什么不是先做「更炫的后处理」

后处理是**乘数**，场景内容是被乘数。在只有 1 个方向光 + 一块头盔的场景里加暗角、色差、脏镜头，
像素差会集中在 4 个角上，但「场景穷」这件事一点没变。所以顺序是：
**内容与调参（M1）→ 质感（M2）→ 局部精细效果（M3）**。

## 1. 现状盘点

### 1.1 渲染侧：能力过剩

| 类别 | 已有 | 落点 |
|---|---|---|
| G-Buffer 与前向混合 | 几何 / 玻璃 / 水面 / 植被 / 粒子 / 手模 | `src/Render/{GeometryPass,GlassPass,WaterPass,VegetationPass,ParticlePass,ViewModelPass}.cpp` |
| 阴影 | CSM 3 级 + 虚拟阴影图（8192² 图集 / 128² 页 / 4 级 clipmap） | `src/Render/ShadowPass.cpp`、`src/Render/VirtualShadowMap.cpp` |
| 光照 | 延迟光照 + 聚类灯（build/cull 两个 compute） | `src/Render/LightingPass.cpp`、`shaders/cluster_build.comp`、`shaders/cluster_cull.comp` |
| 屏幕空间 | SSAO、SSR、平面反射 | `src/Render/SSAOPass.cpp`、`src/Render/SSRPass.cpp`、`src/Render/ReflectionPass.cpp` |
| 后处理链 | 自动曝光、Bloom、TAA、运动模糊（在 Present）、胶片颗粒扩展 | `src/Render/{AutoExposurePass,BloomPass,TAAPass,PresentPass}.cpp`、`src/Render/Extensions/FilmGrainExtension.cpp` |
| 大气 | 体积云、体积雾、太阳盘与光晕、几何天空 | `src/Render/{CloudPass,FogVolumePass,SunFlarePass}.cpp`、`shaders/sky_geometry.frag` |
| 几何 | meshlet GPU 剔除与替换绘制、GPU 地形 + LOD + 4 槽材质 | `src/Render/MeshletCullPass.cpp`、`src/Render/TerrainComputeGenerator.cpp` |
| P7 光照扩展 | 距离场 / clipmap / 可见度体积 / 天光遮蔽消费 | `src/Render/{DistanceField,DistanceFieldClipmap,SkyOcclusion}.cpp` |

### 1.2 场景数据模型：能力稀缺

- `src/Scene/SceneDescription.h:46 EntityDescription`：`name / translation / rotation / scale / parentIndex /
  meshPath / isSkybox / isGrid / isSkyGeometry / isCamera / isTerrain / isCharacter / material / components`。
- `src/Scene/SceneDescription.h:29 MaterialDescription`：7 个标量 + `albedoMap / normalMap / metallicRoughnessMap`。
- `src/Scene/SceneComponents.h:30-168` 12 个场景级单例组件（Environment / Shadows / Bloom / Ssao / Ssr /
  MotionBlur / Taa / Water / Fog / Clouds / Sun / Vegetation）：**整帧生效，没有空间范围**。
- 点光源不可作者化：`src/Render/LightSources.cpp:7 addPointLight()` 只能程序化调用，
  实际来源是 `src/Core/ApplicationRender.cpp:386-394` 的 Fireflies 采样与 `buildStressField` 压测场。
- 没有 decal、没有 post-process volume、没有材质实例、没有反射探针实体。

### 1.3 编辑器：骨架齐全

- 面板 7 个：Assets / 命令行选项 / Console / Hierarchy / History / Inspector / Render / Viewport（`src/Editor/panels/`）。
- `src/Scene/ComponentRegistry.h` 是 UE 形态的组件元数据表：稳定 id + 显示名 + 分类 + 属性 getter/setter +
  `ComponentScope::Entity | Scene`，配 Add Component 向导（`src/Editor/panels/RenderSettingsPanel.cpp:183-188`）。
- 视口已有拾取、gizmo、拖拽落点生成实体（`src/Editor/panels/ViewportPanel.cpp:152-175`，走命令栈可撤销）。
- 结论：**「加一个能在检查器里改、能存盘、能撤销的组件」成本已经很低**；贵的是效果本身和「视口里看得见」。

### 1.4 五个缺口

| # | 缺口 | 后果 | 由谁补 |
|---|---|---|---|
| 1 | 场景里没有灯 | 夜景 / 室内 / 路灯 / 霓虹全部无法表达 | A1 + B2 |
| 2 | 没有色彩分级与视口可视化 | 效果差别看不出来，调参只能靠猜 | A3 + B1 |
| 3 | 没有展示内容 | 15 条金标全是探针场景，没人看得到「好看的样子」 | A13 + B8 |
| 4 | 效果开关散在 48 个 CVar 里 | 切一组效果要背 5 个参数名 | A2 + B3 |
| 5 | 材质只能改文件 | 改 roughness 要重开场景 | B9 |

## 2. 排序方法

三个特征各自 1~3 分，合成一个优先级分：

**P = 3 × I + 2 × F − 2 × D**

| 特征 | 1 分 | 2 分 | 3 分 |
|---|---|---|---|
| **D 实现难度** | 有现成落点，1~2 人日 | 3~5 人日，要动数据模型或新 Pass | ≥6 人日，新子系统或多 Pass 协作 |
| **I 场景重要性** | 局部点缀（特定机位才可见） | 改变某类物体或某段距离的观感 | 整帧氛围或所有物体 |
| **F 使用频率** | 偶尔用一次 | 常用 | 每次调场景都要动 |

分档：**P ≥ 11 → M1；8~10 → M2；5~7 → M3；≤ 4 → 不做（进 §7）**。
同分时先做 D 小的（先把「能表达」的地基铺好）。

## 3. 特效清单

### 3.1 总表

| 编号 | 项 | 落点 | D | I | F | P | 批次 |
|---|---|---|---|---|---|---|---|
| A1 | 灯光实体化（LightComponent + 场景序列化 + 编辑器摆灯） | `src/Scene/FeatureComponents.*`、`src/Scene/SceneComponents.cpp`、`src/Render/LightSources.cpp` | 2 | 3 | 3 | 11 | M1 |
| A2 | 光照与天空预设（正午 / 黄金时刻 / 阴天 / 夜晚） | `src/Scene/SceneComponents.cpp`、`config/engine.json` | 1 | 3 | 3 | 13 | M1 |
| A3 | 色调映射与色彩分级（AgX 或 ACES + 白平衡 / 对比 / 饱和度 + 3D LUT） | `shaders/present.frag`、`src/Render/PresentPass.cpp` | 2 | 3 | 3 | 11 | M1 |
| A13 | showcase 展示场景 | `tools/scenes/showcase/*.scene.json` | 1 | 3 | 3 | 13 | M1 |
| A5 | 高度雾 + 局部密度（在现有体积雾上加高度衰减） | `shaders/fog_volume.frag`、`src/Scene/SceneComponents.h` | 2 | 3 | 3 | 11 | M1 |
| A6 | 镜头效果组合（暗角 + 色差 + 脏镜头） | `shaders/present.frag` | 1 | 2 | 2 | 8 | M2 |
| A8 | 粒子预设（雨 / 雪 / 火星 / 烟） | `src/Render/ParticlePass.cpp`、`src/Scene/FeatureComponents.h` | 1 | 2 | 2 | 8 | M2 |
| A10 | 阴影接触硬化（PCSS，即 ue-borrowing P7-3） | `shaders/shadow.frag`、`shaders/lighting.frag` | 2 | 2 | 3 | 8 | 已实现 |
| A4 | 后处理体积（盒内覆盖 bloom / 曝光 / 雾 / 暗角） | 新 `src/Render/PostProcessVolume.{h,cpp}` | 3 | 3 | 2 | 7 | M3 |
| A7 | 贴花（盒投影，走前向混合 Pass） | 新 `src/Render/DecalPass.*` | 2 | 2 | 2 | 6 | M3 |
| A9 | 接触阴影（屏幕空间，与 SSAO 取 max） | `shaders/ssao.frag` | 2 | 2 | 2 | 6 | M3 |
| A16 | GTAO 替换 SSAO 核 | `shaders/ssao.frag`、`src/Render/SSAOPass.cpp` | 2 | 2 | 2 | 6 | M3 |
| A17 | 景深 DOF（半分辨率 CoC + 圆形散景，前景保留） | 新 `src/Render/DofPass.{h,cpp}`、`shaders/dof.frag`、`scene.dof` 组件 | 3 | 3 | 2 | 7 | M2 |
| A18 | 体积光 / 神光（屏幕空间径向模糊，吃太阳与云的可见度） | 新 `src/Render/GodRayPass.{h,cpp}`、`shaders/godray.frag`、`scene.godrays` 组件 | 3 | 3 | 3 | 9 | M2 |
| A19 | 屏幕扭曲（热浪 / 冲击波 / 水下折射，可被粒子驱动） | 新 `src/Render/DistortionPass.{h,cpp}`、`shaders/distortion.frag` | 2 | 2 | 2 | 6 | M2 |
| A22 | 水下与焦散（水下雾 + 水面焦散投影 + 折射偏移） | `shaders/water.frag`、`src/Render/WaterPass.cpp`、`scene.water` 扩字段 | 2 | 2 | 2 | 6 | M2 |
| A20 | 天气系统（雨 / 雪粒子 + 湿地反射 + 闪电补光） | `src/Render/ParticlePass.cpp`、新 `scene.weather` 组件、`shaders/lighting.frag` | 4 | 3 | 2 | 5 | M3 |
| A21 | SSGI 颜色渗透（半分辨率、与 SSAO 复用采样） | 新 `src/Render/SsgiPass.{h,cpp}`、`shaders/ssgi.frag` | 4 | 3 | 2 | 5 | M3 |
| A23 | NPR 描边 / 卡通光照（可选风格档） | `shaders/lighting.frag`、`shaders/mrt.frag`、`src/Render/GeometrySystem.cpp` | 2 | 2 | 2 | 6 | M3 |
| A24 | 后处理质量档（`r.quality.*`：bloom mip / SSAO 核 / 雾云步数 / CSM 级联 / 阴影分辨率） | `src/Core/ApplicationCVars.cpp`、`src/Render/{BloomPass,SSAOPass,CloudPass,FogVolumePass,ShadowPass}.cpp` | 1 | 2 | 3 | 10 | M2 |
| A25 | 曝光一致性（autoExposure ↔ 光照预设 / 曝光组件 / 效果体积联动，避免切换预设时忽明忽暗） | `src/Render/AutoExposurePass.cpp`、`src/Scene/ScenePresets.cpp` | 2 | 2 | 3 | 8 | M2 |
| A27 | 云影投射（云层对地面的移动阴影，可与 A20 天气联动） | `shaders/cloud.frag`、`src/Render/ShadowPass.cpp` | 2 | 3 | 2 | 9 | M2 |
| A14 | 体积云多散射近似 | `shaders/cloud.frag` | 2 | 2 | 1 | 4 | 不做 |
| A11 | 反射探针实体与捕获 | `src/Render/ReflectionPass.cpp` | 3 | 2 | 2 | 4 | 不做 |
| A12 | 表面湿润度 / 雨渍 | `shaders/lighting.frag` | 3 | 1 | 1 | -1 | 不做 |
| A15 | 天光大气 LUT（transmittance + multiscatter） | `shaders/sky_geometry.frag` | 3 | 3 | 2 | 7 | M3（与 ue-borrowing P7-4 合并做） |

### 3.2 关键项拆解

**A1 灯光实体化**（M1，4 人日）

- 新增 `LightComponent`（`src/Scene/FeatureComponents.h` 同一套路：`Point / Spot / Directional` 三种 `type`，
  `color / intensity / radius / range / castShadow`，`enumLabels` 用 Combo），在 `src/Scene/SceneComponents.cpp`
  里注册到 `ComponentRegistry`（`ComponentScope::Entity`）—— 这样**序列化、Inspector、撤销、预制体全部免费**。
- 渲染侧：`src/Core/ApplicationRender.cpp` 每帧遍历带 `LightComponent` 的实体，填 `LightSources::addPointLight`；
  spot 需要给 `GpuPointLight` 加 `direction + cosInner/cosOuter`（`src/Render/LightSources.h:15` 现在是 32 字节，扩到 64 字节）。
- 判据：场景里放 8 盏灯，`lightSources.size()==8` 且光斑落在预期地面位置（截图 + 质心误差 < 1 像素）；
  关掉全部灯后画面退化为「只有方向光」，与改动前 `diff_px(>2)=0`。
- 开关：`r.light.local=0/1`（默认 1）。
- 金标：`p8-lights-8`（新增）。

**A2 光照与天空预设**（M1，2 人日）

- 4 套预设，每套就是一组 `SceneEnvironmentComponent / SceneSunComponent / SceneCloudsComponent /
  SceneFogComponent` 的取值 + 曝光：正午（`lightIntensity 1.0 / sun 12 / clouds 0.45`）、
  黄金时刻（太阳夹角 12°、`sun color (1.0,0.72,0.45)`、clouds 0.55、雾密度 ×2）、
  阴天（`lightIntensity 0.35`、clouds 0.85、`sun intensity 2`）、夜晚（`lightIntensity 0.04`、sun 0.3、曝光 ×3）。
- 落点：`config/presets/lighting/*.json`（新目录）+ `src/Scene/SceneComponents.cpp` 的一个应用函数；
  编辑器侧由 B3 的下拉框调用。
- 判据：四套预设两两全屏 `diff_px(>8)` ≥ 20%，且每套单独跑 15 条金标不回归（预设是纯参数，不应影响几何）。
- 开关：预设本身无开关（它就是参数集合）；每套预设可被手动改回默认。

**A3 色调映射与色彩分级**（M1，4 人日）

- 现状：`shaders/present.frag` 只做运动模糊 + 简单曝光；没有 tonemap 曲线选择，没有白平衡。
- 做：`SceneColorGradingComponent`（`tonemap: 0=Reinhard 1=ACES 2=AgX`、`whiteBalance`、`contrast`、
  `saturation`、`lutPath`）；LUT 走 32³ 3D 纹理（`TextureLibrary` 已有加载路径），没有 LUT 时跳过采样。
- 判据：同一帧切 ACES / AgX，天空高光区 `>0.95` 像素占比差 ≥ 15%（可见差别），
  且单帧 present 阶段 GPU 时间增加 ≤ 0.15 ms。
- 开关：`r.render.tonemap`（0=旧路径，1=新路径）、`r.render.colorGrading`。
- 金标：`p8-tonemap-aces`、`p8-tonemap-agx`。

**A13 showcase 展示场景**（M1，3 人日）

- 一条场景放「会被看见的东西」：地形 128 m + 水面 + 8 盏灯 + 头盔（现有资产）+ 3 个立方体阵列 +
  植被密度 40 簇/m² + 云层。构图刻意让三件事同框：远处地形（雾 + 大气）、中景水面（反射）、近景材质球。
- 判据：金标 `p8-showcase-*` 四条（对应四套光照预设），任意一条 `max_delta ≤ 1`；
  场景文件 < 40 KB（只存参数，不存网格）。

**A5 高度雾**（M1，3 人日）

- 现状 `SceneFogComponent`（`src/Scene/SceneComponents.h:95`）只有 `start / density` 两个线性参数；
  `shaders/fog_volume.frag` 已有 raymarch。
- 做：加 `heightFalloff / heightBase / anisotropy`，在雾的步进里按高度指数衰减；与云、太阳光晕共存。
- 判据：把相机升到 60 m，地面雾浓度相对 2 m 高度下降 ≥ 80%（读 `--dump-fog-probe`，新增 3×1 探针）；
  帧时间增加 ≤ 0.2 ms。

## 4. 编辑器工具清单

### 4.1 总表

| 编号 | 项 | 落点 | D | I | F | P | 批次 |
|---|---|---|---|---|---|---|---|
| B1 | 视口显示模式（Lit / Unlit / Wireframe / 法线 / 深度 / AO） | 新 `src/Editor/panels/ViewportModeBar.cpp`、`src/Render/PresentPass.cpp` | 1 | 3 | 3 | 13 | M1 |
| B3 | 效果预设下拉 + 一键 A/B（对比关掉全部后处理） | `src/Editor/panels/RenderSettingsPanel.cpp` | 1 | 3 | 3 | 13 | M1 |
| B2 | 光照面板（灯光列表 / 多选 / 参数 / 阴影开关） | 新 `src/Editor/panels/LightingPanel.cpp` | 2 | 3 | 3 | 11 | M1 |
| B9 | 材质面板（PBR 标量 + 贴图槽 + 预览球） | 新 `src/Editor/panels/MaterialPanel.cpp`、`src/Core/MaterialSystem.cpp` | 2 | 3 | 3 | 11 | M1 |
| B4 | 变换工装（吸附：网格 / 15° 角度；世界 / 局部；多选） | `src/Editor/Gizmo.cpp`、`src/Editor/panels/ViewportPanel.cpp` | 2 | 2 | 3 | 8 | M2 |
| B5 | 组件预设与复制粘贴 | `src/Scene/ComponentRegistry.cpp`、`src/Editor/Commands.cpp` | 1 | 2 | 2 | 8 | M2 |
| B6 | 相机书签与截图对比 | `src/Editor/EditorLayer.cpp`、`tools/Screenshot.ps1` | 1 | 2 | 2 | 8 | M2 |
| B8 | 场景模板（空白 / 展示 / 地形 / 水面 / 室内） | `tools/scenes/templates/`、`src/Editor/EditorLayer.cpp` | 1 | 2 | 2 | 8 | M2 |
| B7 | 性能折线图（按 Pass 的 GPU 时间曲线） | `src/Editor/panels/ConsolePanel.cpp`、`src/RHI/StatRegistry.h` | 1 | 1 | 3 | 7 | M3 |
| B10 | 材质实例（per-entity 覆盖，不改共享材质） | `src/Core/MaterialSystem.cpp`、`src/Scene/SceneDescription.h` | 2 | 2 | 2 | 6 | M3 |
| B11 | 资产导入设置（sRGB / mipmap / 压缩） | `src/Scene/GLTFLoader.cpp` | 3 | 2 | 2 | 4 | 不做 |
| B12 | 编辑器内跑金标并显示 diff | `tools/Golden.ps1`、`src/Editor/EditorLayer.cpp` | 2 | 1 | 2 | 3 | 不做 |
| B13 | Sequencer / 时间轴 | 新子系统 | 3 | 1 | 1 | -1 | 不做 |
| B14 | 蓝图 / 可视化脚本 | 新子系统 | 3 | 3 | 2 | 7 | 不做（成本 >> 收益） |
| B19 | 效果面板统一骨架（开关 / 预设 / 参数 / A/B / 性能预算一体） | 新 `src/Editor/panels/EffectPanelBase.h`、各效果面板继承 | 2 | 3 | 3 | 11 | M2 |
| B20 | 效果注册表 + 「开关对」金标自动生成 | 新 `src/Render/EffectRegistry.{h,cpp}`、`tools/Golden.ps1` 扩展 | 3 | 3 | 3 | 9 | M2 |
| B16 | 材质预览球（Inspector / MaterialPanel 内即时预览，含环境光探针） | `src/Editor/panels/MaterialPanel.cpp`、新 `src/Render/PreviewSphere.{h,cpp}` | 1 | 2 | 3 | 10 | M2 |
| B21 | 预设库资产（光照 / 效果 / 材质预设统一成 Preset 资产 + 浏览器面板） | 新 `src/Editor/panels/PresetPanel.*`、`config/presets/*.json` | 切换预设 ≤ 2 次点击，且写进 `.scene.json` |
| B23 | 场景统计与效果预算面板 | 新 `src/Editor/panels/StatsPanel.*` | 逐效果 ms 与预算并在超限时变红 |
| A24 | 后处理质量档 `r.quality.*` | `ApplicationCVars.cpp`、五个 Pass | 低/中/高三档帧率单调递增（读数表） |
| A25 | 曝光一致性（autoExposure ↔ 预设） | `AutoExposurePass.cpp`、`ScenePresets.cpp` | 四套预设切换后整帧均值波动 ≤ 10% |
| A27 | 云影投射 | `shaders/cloud.frag`、`ShadowPass.cpp` | 云影移动可见，关掉后 `diff_px(>8)` ≥ 5% |
| B15 | 粒子编辑器（发射器曲线 / 颜色渐变 / 实时预览 / 预设） | 新 `src/Editor/panels/ParticlePanel.{h,cpp}`、`scene.particle` 组件扩展 | 2 | 2 | 2 | 6 | M4 |
| B17 | 地形画刷补齐（抬升 / 平滑 / 抹平 / 绘材质 / 刷强度曲线） | `src/Editor/Gizmo.cpp`、新 `src/Editor/TerrainBrush.{h,cpp}` | 2 | 3 | 2 | 9 | M4 |
| B18 | 光照 / 反射探头放置与捕获（体积内采样） | 新 `src/Editor/panels/ProbePanel.{h,cpp}`、`src/Render/ReflectionPass.cpp` | 3 | 2 | 1 | 2 | M4 |
| B21 | 预设库资产（光照 / 效果 / 材质预设统一成 Preset 资产 + 浏览器面板） | 新 `src/Editor/panels/PresetPanel.{h,cpp}`、`config/presets/*.json` | 2 | 2 | 3 | 10 | M2 |
| B22 | 资产缩略图与收藏（浏览器网格视图 + 收藏夹） | `src/Editor/panels/AssetBrowserPanel.cpp` | 2 | 1 | 3 | 7 | M4 |
| B23 | 场景统计与效果预算面板（对象数 / 三角形 / 逐效果 ms / 预算超限提示） | 新 `src/Editor/panels/StatsPanel.{h,cpp}`、`src/RHI/StatRegistry.h` | 1 | 2 | 3 | 10 | M2 |
| B24 | 命令面板（Ctrl+K 搜索并执行任何面板命令 / CVar / 场景操作） | 新 `src/Editor/panels/CommandPalettePanel.{h,cpp}` | 1 | 2 | 3 | 10 | M4 |

### 4.2 关键项拆解

**B1 视口显示模式**（M1，2 人日）

- 视口左上角一排按钮（快捷键 `1`~`6`，与 UE 一致）：Lit / Unlit / Wireframe / 法线 / 深度 / AO。
- 实现走 P8-3 的扩展点：`IViewExtension` 已有 6 个钩子 + `subscribePostProcess`，
  新增 `PresentPass` 的「输入替换」入口（`r.p7.visibilitySlice` 已经用同一条路，见决策 161）——
  **不新建渲染路径**，只在 present 之前插一个全屏 Pass 画调试 buffer。
- Unlit 走 `r.render.unlit=1`：`lighting.frag` 直接输出 `albedo`，跳过聚类灯循环与阴影采样。
- 判据：切到 Unlit，`lighting` 阶段 GPU 时间下降 ≥ 40%；切 Wireframe 用 `VK_POLYGON_MODE_LINE`
  （需要 `fillModeNonSolid` 特性，`selfTest` 里查一次，不支持则按钮置灰）。

**B3 效果预设下拉 + A/B**（M1，2 人日）

- 下拉框：`自定义 / 全开 / 仅几何 / 仅光照 / 只看后处理`；右侧一个「A/B」开关按住时把
  `r.render.noTaa + noBloom + noSsao + noSsr + noShadows` 全置 1（复用已有 CVar，不新增状态）。
- 判据：切换下拉后 `--stats-frame` 打印的 Pass 数随之变化（全开 11 → 仅几何 6）；
  A/B 按下时 HUD 显示当前生效开关列表。

**B9 材质面板**（M1，4 人日）

- 选中实体 → 面板显示 `MaterialComponent` 的 7 个标量 + 3 个贴图槽（拖拽 `TINY_ASSET_PATH` 即可换图）；
  改动走 `CommandStack` 生成一条可撤销命令，直接改 `Material` 实例的 UBO/描述符集，
  **不写回场景文件**（存盘时由 `SceneSerializer` 决定写不写，见 `docs/90-editor/serialization.md`）。
- 预览球：复用 `IBLBaker` 已生成的 irradiance/prefilter 立方图，用一个 128×128 离屏目标 + 现有 `mrt.frag` 材质。
- 判据：改 `roughnessFactor` 0.15 → 0.9，预览球与视口内实体高光半径同时变化；撤销一次回到原值。

## 5. 分批路线

### M1「让场景能表达、能看得见」（7 项，~18 人日）

顺序（每步都能独立提交）：A13 showcase → A2 预设 → B3 下拉 → A1 灯 + B2 面板 → B1 视口模式 →
A3 色彩分级 → B9 材质面板 → A5 高度雾。

验收：
1. `tools/Golden.ps1` 20 条全绿（新增 5 条：`p8-showcase-noon/golden-hour/overcast/night`、`p8-lights-8`）；
2. 四套预设两两 `diff_px(>8) ≥ 20%`；视口 6 模式可切，Unlit 下降 ≥ 40%；
3. `DocCheck` / `RepoGuards -All` / `PreCommit -Mode Standard` 三道门禁不掉链（步骤数不变，仍是 10 步）；
4. 每条效果都有独立 CVar 回退，关掉后与改动前逐像素 `diff_px(>2) = 0`。


#### M1 落地记录（2026-12-07，决策 166）

七项全部落地（A1 提前到 A13 之前执行），验收口径与偏差如下：

| 项 | 状态 | 落点 | 备注 |
|---|---|---|---|
| A13 showcase 场景 | ✅ | `tools/scenes/showcase/showcase.scene.json` | 14 实体 / 12 场景组件；另留 `lights8.scene.json` 探针 |
| A2 光照预设 | ✅ | `src/Scene/ScenePresets.{h,cpp}` + `r.scene.lightPreset` | 四套 × 9 属性；**缺省 -1 = 不覆盖场景** |
| B3 预设下拉 + A/B | ✅ | `RenderSettingsPanel::drawPresets` | 下拉 + 记录/切回/丢弃快照 |
| A1 灯 + B2 面板 | ✅ | `light.point` 组件 + `LightingPanel` | `r.light.local`(1)；`applied=5` 实测 |
| B1 视口显示模式 | ✅ 五档接通 | `RenderSettingsPanel::drawViewModes` | Lit / Wireframe / Depth / Normals / Unlit 全部可用（决策 167 把线框真正接上 `VK_POLYGON_MODE_LINE`，并补 Unlit + Normals） |
| A3 色彩分级 | ✅ | `PresentPass`(32→64 B) + 两个 present 着色器 | AgX / Reinhard / ACES + 饱和度 / 对比度 / gamma / 白平衡；11 条 `r.grade.*` |
| B9 材质面板 | ✅ | `src/Editor/panels/MaterialPanel.{h,cpp}` | PBR 标量 + 五张贴图槽（只读）+ materialSetIndex |
| A5 高度雾 | ❌ 不在七项内 | — | 仍留在 M1 清单里未开工 |

验收对照：

1. 金标：实际 18 条，**14 PASS**，4 条 p7 `CAPTURE-FAIL` 为既有缺陷（TD-26）；新增的是 `p9-showcase` / `p9-lights-off` / `p9-grade` 三条，而不是原计划的五条（四套预设 + `p8-lights-8`）。
2. 「四套预设两两 `diff_px(>8) ≥ 20%`」未量化：预设会覆盖 `fog.density`/`clouds.coverage`，两两差异明显，但本轮没有逐对出图统计；要做的话补四条 `p9-preset-*` 金标即可。
3. Unlit 未做 ⇒ 「Unlit 下降 ≥ 40%」无法量。
4. 三道门禁不掉链：`DocCheck` / `RepoGuards -All` / `PreCommit -Mode Standard`（仍是 10 步）全过。
5. 「每条效果都有独立 CVar 回退」：A1 `r.light.local`、A2 `r.scene.lightPreset`、A3 `r.grade.*`、B1 `r.render.wireframeView` / `r.render.wireframeNoFill`、B9 无 CVar（只改材质实例，回退靠撤销）。

**留给用户决定**：①要不要给四套预设各补一条金标；②Unlit 要不要做（需要新增无光照通道）；③`Normals` 要不要接 G-Buffer 法线附件；④Spot/Directional 要不要真参与着色（`GpuLight` 需 32 → 64 字节）。

#### M1 修整记录（2026-12-07，决策 167）

| 项 | 结论 | 读数 |
|---|---|---|
| 线框（B1）真接通 | `fillModeNonSolid` 特性 + `wireframeEligible` + 建管线时换 `VK_POLYGON_MODE_LINE` | 亮像素 11317 → 7736 |
| 材质（TD-27） | 根因是 `FirstApp::initMaterials()` 的 hero 材质覆盖，与着色器无关 | 探针红像素 0 → 2709；showcase 与旧金标差 15.76% |
| Unlit | `GlobalUbo.debugFlags.x` + `r.render.unlit` | mean (105.7, 121.6, 94.2) |
| Normals | present pass 新 binding 绑 `gbNormal` | mean (68.2, 116.5, 48.6) |
| 四套预设 + 光方向 | 预设包含 `lightDirection`（否则阴影朝向不随预设变化） | 两两 `mean 2.37~9.30` / `over8 4.67~51.28%` |
| 金标 | 26 条：22 PASS + 4 条 p7 `CAPTURE-FAIL`（TD-26） | `p9-preset-*` ×4、`p9-view-*` ×4 新增 |
| 仍待决 | Spot/Directional 着色；线框不覆盖 `MeshletRenderPath` 与 CloudPass；p6 金标因材质变平而接缝检出下降 | — |

### M2「真新增特效 + 效果系统」（7 项，~24 人日）

> 2026-12-07 重切：原 M2 的 A10（PCSS）经核实**仓库里早已实现**（`shaders/lighting.frag:213 SampleShadowPCSS`，
> `scene.shadows.filterMode` 0=PCF / 1=PCSS 可直接切），已从清单移除；A5 / A6 / A8 降级为「打磨」并入 M3。
> 重切后 M2 只放「仓库里完全不存在、且能一眼看出来」的效果与系统。

| 项 | 内容 | 落点 | 验收 |
|---|---|---|---|
| B19 | 效果面板统一骨架 `EffectPanelBase`（开关 / 预设 / 参数 / A/B / 性能预算） | 新 `src/Editor/panels/EffectPanelBase.h` | 新效果面板继承后 ≤ 40 行即可接入 |
| B20 | 效果注册表 `EffectRegistry` + 「开关对」金标自动生成 | 新 `src/Render/EffectRegistry.{h,cpp}`、`tools/Golden.ps1` | 注册一个效果即自动得到 on/off 两条金标 |
| A17 | 景深 DOF（半分辨率 CoC + 圆形散景） | 新 `src/Render/DofPass.*`、`shaders/dof.frag` | 开/关 `diff_px(>8)` ≥ 8%，近景对焦锐利 |
| A18 | 体积光 / 神光（屏幕空间径向，吃太阳与云可见度） | 新 `src/Render/GodRayPass.*`、`shaders/godray.frag` | 太阳被云遮挡时强度自动下降（探针读数） |
| A19 | 屏幕扭曲（热浪 / 冲击波 / 水下折射，可被粒子驱动） | 新 `src/Render/DistortionPass.*`、`shaders/distortion.frag` | 扭曲中心位移 ≥ 3 px，边缘为 0 |
| A22 | 水下与焦散（水下雾 + 水面焦散投影 + 折射偏移） | `shaders/water.frag`、`src/Render/WaterPass.cpp`、`scene.water` | 水下相机画面整体色偏 + 焦散条纹可数 |
| B16 | 材质预览球（含环境光探针，Inspector 内即时预览） | `src/Editor/panels/MaterialPanel.cpp`、新 `src/Render/PreviewSphere.*` | 改 `baseColorFactor` 预览球同帧变化 |

验收：金标 26 + 新增 ≥ 10 条（M2 结束 ≥ 36 条）；每条新效果都有「开关对」；`TinyEditor` 与 `TinyEngine` 双目标重建通过。

### M3「质感与天气」（9 项，~26 人日）

原 M2 的 A5 / A6 / A8 与原 M3 的 A4 / A7 / A9 / A16 / A15 合并，并新增天气、SSGI、NPR 三项真特效。

| 项 | 内容 | 落点 |
|---|---|---|
| A20 | 天气系统（雨 / 雪粒子 + 湿地反射 + 闪电补光） | `src/Render/ParticlePass.cpp`、新 `scene.weather` |
| A21 | SSGI 颜色渗透（半分辨率，复用 SSAO 采样） | 新 `src/Render/SsgiPass.*`、`shaders/ssgi.frag` |
| A23 | NPR 描边 / 卡通光照（可选风格档） | `shaders/lighting.frag`、`shaders/mrt.frag` |
| A4 | 后处理体积（盒内覆盖 bloom / 曝光 / 雾 / 暗角） | 新 `src/Render/PostProcessVolume.*` |
| A7 | 贴花（盒投影，前向混合 Pass） | 新 `src/Render/DecalPass.*` |
| A9 | 接触阴影（屏幕空间，与 SSAO 取 max） | `shaders/ssao.frag` |
| A16 | GTAO 替换 SSAO 核 | `shaders/ssao.frag`、`src/Render/SSAOPass.cpp` |
| A5 | 高度雾各向异性（打磨） | `shaders/fog_volume.frag`、`scene.fog` 扩字段 |
| A6 / A8 | 镜头效果（暗角 / 色差 / 脏镜头）+ 粒子预设（打磨） | `shaders/present.frag`、`src/Render/ParticlePass.cpp` |

验收：单条效果都有「开 / 关」金标对（同一镜头两次截图，`diff_px(>2)` 落在预期区域 bbox 内）；PCSS 软阴影半径随距离变化已在 M1 阶段实现，不再重复立项。

### M4「工具系统」（8 项，~20 人日）

| 项 | 内容 |
|---|---|
| B15 | 粒子编辑器（发射器曲线 / 颜色渐变 / 实时预览 / 预设） |
| B17 | 地形画刷补齐（抬升 / 平滑 / 抹平 / 绘材质 / 强度曲线） |
| B18 | 光照 / 反射探头放置与捕获 |
| B4 | 变换工装（吸附：网格 / 15° 角度；世界 / 局部；多选） |
| B5 | 组件预设与复制粘贴 |
| B6 | 相机书签与截图对比 |
| B8 | 场景模板（空白 / 展示 / 地形 / 水面 / 室内） |
| B7 / B10 | 性能折线图 + 材质实例（per-entity 覆盖） |
| B22 | 资产缩略图与收藏 |
| B24 | 命令面板（Ctrl+K） |

验收：每个工具都要有「不改 JSON 也能做出同样结果」的对照记录（操作前后 `.scene.json` 等价）。

### 5.5 统一效果与工具系统（设计草案，待讨论）

**四层结构**

1. **内核层（Pass 契约）**：每个效果 = 一个 `RenderGraph` Pass + 一句 `pass.read(...)` 的显式依赖 + 一个统计项（`StatRegistry`）。
   硬约束：不许读别人没声明过的资源（[decisions 决策 45]）、不许在 Pass 里读 CVar（参数一律从 `GlobalUbo` / push constant 传入）。
2. **描述层（谁说了算）**：效果参数只有两个来源 —— **场景组件（权威）+ CVar（覆盖）**，二者语义在决策 170 已定：
   组件值写进设置 → 设置写进 UBO；CVar 只做临时覆盖（`--set` 与面板用）。
   新增「效果体积」（A4）后，叠加顺序固定为：全局组件 → 体积覆盖 → CVar 覆盖，顺序写进文档，不允许各处自行决定。
3. **编辑层（面板骨架）**：`EffectPanelBase` 提供 开关 / 预设下拉 / 参数区 / A/B 快照 / 效果预算读数 五件套，
   子类只声明「组件类型 + 参数列表」；所有写操作走 `CommandStack`（撤销栈统一，解决当前的缺口）。
4. **验证层（金标与预算）**：`EffectRegistry` 登记 `id / 组件 / CVar / Pass / 面板 / 金标用例 / 帧预算(ms)`；
   `tools/Golden.ps1` 按注册表自动生成「开/关」两条用例；`PreCommit` 新增「注册过的效果必须至少有 on/off 两条金标」。

**两个注册表**

| 注册表 | 内容 | 落点 |
|---|---|---|
| `EffectRegistry` | 效果 id、显示名、所属 Pass、组件类型、CVar 前缀、默认开/关、帧预算、金标用例名 | 新 `src/Render/EffectRegistry.{h,cpp}` |
| `ToolRegistry` | 工具 id、面板类、快捷键、是否需要选中、是否可撤销 | 新 `src/Editor/ToolRegistry.{h,cpp}` |

**一次接入的固定 8 步**（与 §6 模板对齐）：注册 → 组件字段 → 设置/Ubo 通路 → Pass → 开关 CVar → 面板继承骨架 → on/off 金标 → 文档与预算读数。

**分期**：B19 + B20 在 M2 第一步落地（先有骨架，后面每个效果都省一半工作量）；M3 每项按骨架接入；M4 的工具复用 `ToolRegistry` 与 `EffectPanelBase` 的 A/B / 预设能力。

### M1 补充记录（2026-12-07，决策 168）

| 项 | 结果 |
|---|---|
| A1 灯光三类型 | `GpuPointLight` 扩到 64 字节（`direction.w` 存类型、`coneParams.xy` 存余弦锥角），Point/Spot 进灯表、Directional 写回 `ubo.lightDirection/lightColor` 复用方向光通道；LightingPanel 的 Type 下拉至此三档都真生效 |
| p6 接缝检出 | 走「补法线贴图」路线：生成器补 UV（平铺 8×8）+ `normalMap` + `albedoMap`；法线贴图开关是 `Material::shaderFlags` bit1（按材质 opt-in）；p6 五条金标已重基线，TD-30 关闭 |
| 编辑器可用性 | 重新编译 `TinyEditor.exe`（旧二进制与着色器不匹配导致白屏），并纳入「改着色器后要重建两个目标」的习惯 |
| 遗留 | `Texture/normal.jpg` 近似平面（std≈1.2），法线细节主要靠 albedo（TD-31）；`MeshletRenderPath` 线框仍不生效（TD-29）；Directional 只取第一盏（面板未提示） |

## 6. 单项实施模板

任何一项开工前先把这 8 步写进当轮计划，缺一步就不开工（这是本清单的准入条件）：

1. **数据**：新增字段落在哪个组件、是否进 `SceneDescription`（进则 `version` 是否要加）；
2. **落点**：改哪些文件（本文每项已给），是否需要新 Pass / 新 shader；
3. **开关**：一个 CVar（`r.<域>.<名>`），默认值写进 `src/Core/ApplicationCVars.cpp` 的注册表；
4. **判据**：至少一个数字（ms / 像素比例 / 计数），写清怎么量（探针 / `--stats-frame` / `image_diff.py`）；
5. **金标**：一条新金标进 `tools/Golden.ps1` 的用例表，跑 `-Update` 后**只提交新增那张图**；
6. **回退**：开关关掉后与改动前逐像素 `diff_px(>2)=0`；
7. **文档**：`docs/60-debug-profiling/pitfalls.md` 记录本轮踩的坑，`docs/70-status/baseline.md` 记读数；
8. **门禁**：`DocCheck` + `RepoGuards -All` + `PreCommit -Mode Standard`，再 `git push`。

## 7. 明确不做

| 项 | 不做的理由 |
|---|---|
| Sequencer / 时间轴 | 没有动画与过场需求；先把静态画面做好 |
| 蓝图 / 可视化脚本 | 引擎逻辑都在 C++ 的 `SystemScheduler` 里，加一层脚本等于重写调度；成本 >> 收益 |
| 关卡流送 / 世界分区 | 当前最大场景 2401 对象、地形半径 1 chunk；没有大世界需求（另见 tech-debt #6 长时运行未验证） |
| 资产导入设置界面 | glTF 导入是「一次成型」的，没有美术工作流；真要做应在上游改资产，而不是在编辑器里点 |
| 反射探针实体 | 平面反射已覆盖当前构图；探针要解决的是「室内多处反射」，M3 之后再评估 |
| 深度学习超分（DLSS / TSR CNN） | 需要训练与额外依赖；`ITemporalUpscaler` 接口已留缝（P5-5） |

## 8. 风险

| 风险 | 触发条件 | 缓解 |
|---|---|---|
| 效果越加越慢 | 任意一项让 1080p 帧时间 +>1 ms | 每项都必须报「增量 ms」，超预算就换低成本的近似（如 PCSS 用 8 采样而非 32） |
| 金标变成噪声 | 金标数 > 30 后跑一轮 > 2 分钟 | 按批次拆 `tools/golden/<phase>/`，`Golden.ps1` 支持 `-Phase` 只跑一批 |
| 组件爆炸 | `ComponentRegistry` 里条目 > 40 | 组件按 `分类` 折叠；对象组件与场景单例分开目录（现在已分开） |
| 预设与手动改冲突 | 用户改完参数再切预设 | 预设只写自己那几个字段，并在 HUD 标「已偏离预设」 |
| 已知债拖累 | 修 TD-24（跟随不重烘）之前做「体积常驻 GPU」 | 顺序写死：TD-24 → 体积常驻 GPU → 其余 |

## 9. 维护规则

- 一项做完：本文表里 `P` 列保留、批次列改 ✅，并在该项小节末尾加一行「实测」；同时更新
  `docs/70-status/baseline.md`（读数）与 `docs/70-status/milestones.md`（叙述）。
- 新增项：先给 D/I/F 三分数（写清理由），P ≥ 11 才能插进当前批次；插队必须改本文并说明原因。
- 与 [ue-borrowing-plan](ue-borrowing-plan.md) 的边界：那篇是「引擎机制」（RDG / GPUScene / VSM / meshlet），
  本篇是「场景内容与编辑器」；重叠项（A10 = P7-3、A15 = P7-4）在本文只写「与 P7-x 合并」，不重复判据。
- 相关：`docs/70-status/tech-debt.md`（TD-24 跟随、TD-25 总纲漂移）、`docs/90-editor/panels.md`（加面板规则）。
