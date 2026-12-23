---
id: pipeline/pass-order
title: Pass 顺序与原因
type: pipeline
scope: src/Core/Application.cpp, src/Render/*.cpp
read-when: 调整 Pass 顺序、新增 Pass、排查"某张图为什么是黑的"
size: ~214 行
updated: 2026-12-23
---

# Pass 顺序与原因

## 1. 顺序

```
ShadowPass         F6：3 级 CSM 深度；零附件 pass，自己发屏障管布局；级联剔除在自己的命令里现录（prepareView 视图 2~4），P4-5 起每级联只发一条合并的 drawMergedIndirect（--no-shadow-batch 退回逐子网格）
   |
TerrainGpuSelection  B-03：无附件 pass；compute 选层/剔除，写 indirect command/count
   |
SceneGpuCull        F1：无附件 pass；摊平实例 + 逐实例视锥/屏率剔除，写每组的紧凑 indirect command（P2-5 起不再按组剔除）
   |
GeometryPass      写 G-Buffer 5 张附件（4 颜色 + 深度，全部 CLEAR），消费 GPU 命令
   |
RockPass          F6-08：岩石实例化散布；LOAD G-Buffer 5 张颜色 + 深度，写深度开，4 变体 × 2 LOD 分桶绘制
   |
VegetationPass    F6-07：实例化草/树；LOAD G-Buffer 四颜色 + 深度，深度测试 LESS_OR_EQUAL、写深度开，草叶 alpha-test discard
   |
SSAOPass          读 G-Buffer.Position/Normal -> 写 R8_UNORM 遮蔽图
   |
SSAOBlur          模糊遮蔽图
   |
LightingPass      读 G-Buffer + SSAO + IBL 三件套 + 环境图 -> 写 R16G16B16A16_SFLOAT（线性 HDR）
   |
CloudPass         F6-05：体积云；LOAD HDR；读 G-Buffer.Position + 64³ 噪声，预乘 alpha 混合，无深度
   |
FogVolume         F6-08：局部体积雾；LOAD HDR；读 G-Buffer.Position，逐盒 raymarch，预乘 alpha 混合，无深度
   |
PlanarReflection  低分辨率平面反射（默认 0.35× → 672x378，r.reflection.resolutionScale 0.2–0.5）：镜像相机重画 G-Buffer + 延迟光照 -> 反射色，供水面倒影；默认每 2 帧刷新（r.reflection.interval 1–4，决策 252），跳过帧不注册这两个 Pass，水面沿用上一张反射图；镜面水位跟随相机附近最近的那口池塘（决策 254，PondPass::selectMirrorLevel），池水位不匹配时 Water 自动退回 SSR
   |
SSRPass           半分辨率屏幕空间反射：读 HDR + G-Buffer.Position（世界坐标）-> 近场水面反射色，供 Water 混合
   |
GlassPass         V-01：体素玻璃前向混合；LOAD HDR + 深度，写深度关，按面质心远->近，只画 Glass
   |
WaterPass         水面前向混合：LOAD HDR + 深度，写深度关；径向网格铺到约 4km，逐像素 footprint 过滤波浪 + 距离雾
   |
Ponds.SceneCopy   F6-09：把 hdrScene 等比缩到半分辨率（Ponds.SceneCopy.FrameN），供 Ponds 片元采样湖底与屏幕空间反射；r.ponds.screenReflection=false 或未启用池塘时不注册
   |
PondPass          F6-09：地形洼地池塘（决策 253/254）；LOAD HDR + 深度（深度测开、写关，负深度偏移），前向混合，逐盆地 96B push constants，片元读 G-Buffer.Position + 环境图 + waterNormalMap + 平面反射（binding 12，仅镜面水位匹配的池，push.render.z=1）+ sceneSource（折射湖底 / 体积吸收 / SSR 反射 / 岸线泡沫）
FaunaPass          决策 258 / 259：环境生灵（鱼群 / 飞鸟 / 野兔 / 鹿）实例化前向 pass；优先绘制 `Resources/Fauna/fauna.bin` 的高清蒙皮网格（set 1 binding 0 存储缓冲查表蒙皮 + 两 clip × 两帧混合，顶点阶段），资产缺失时回退 `FaunaGenerator` 程序化低模；LOAD hdrScene + gbDepth（深度测开、写开、alpha 混合；写深度避免背面盖住正面出现三角形伪破洞），排在 PondPass 之后、ParticlePass 之前，不写 G-Buffer、不进入反射 / SSR / 池水场景副本
   |
ParticlePass      F5：粒子前向透明 billboard；LOAD HDR + 深度，写深度关，按相机距离远->近，可选 sprite（set1 bindless 材质），全局上限 16384
   |
TAAPass           时域抗锯齿：读 HDR / G-Buffer.Position / 上一帧 history，写 taaOutput + 新 history
   |
SunFlare          决策 232：镜头光晕散景（UE 式）；LOAD taaOutput 读 hdrScene + gbDepth（只落天空像素），DiscMask 收边，纯加色，不写深度
   |
Bloom.Bright      taaOutput -> level0（1/2 分辨率）
Bloom.Down0/1/2   level0 -> level1 -> level2 -> level3
Bloom.Up2/1/0     level3 -> level2 -> level1 -> level0（加法混合累加）
   |
PresentPass       TAA 输出 + Bloom*intensity -> 曝光 -> ACES -> gamma(1/2.2) -> 交换链，并叠加 ImGui
   |
PresentTransition 只发一个布局转换到 PRESENT_SRC_KHR
```

`TerrainGpuSelection` 与 `SceneGpuCull` 都由 `GeometryPass::addToGraph()` 在 `Geometry` 之前注册（顺序固定为 Terrain -> SceneGpuCull -> Geometry）：两者写的 indirect command 会被 `Geometry` 的 `vkCmdDrawIndexedIndirect` 直接消费。
体素 chunk 走同一份 arena VBO/IBO，但实例表与命令由 `GeometrySystem` 每帧按可见集合写进专用 host-visible 缓冲，整批一条 `vkCmdDrawIndexedIndirect`；这条路径不经过 `SceneGpuCull`，反射视图也不复用它，而是逐块 arena draw。
地形（决策 251）：单块地形改由 `TerrainTileSystem` 按相机到瓦片 AABB 距离做四叉树选层（LOD0 512 m / LOD1 1024 m / LOD2 2048 m 瓦片，边界满分辨率、无缝合），`Geometry`、`PlanarReflection.GBuffer` 与 `Shadow`（3 级 CSM）都逐瓦片 `vkCmdDrawIndexed`，push 的模型矩阵取地形世界矩阵；`terrainTilesActive` 时不再走旧的 `drawTerrainIndirect`，`--terrain-test` 自检时回退旧路径。默认相机实测三角形 2.82M → 0.41M、Geometry 9.6 → 7.5 ms、PlanarReflection.GBuffer 3.3 → 2.5 ms。
`Hiz.Build`：2026-12-15 复辟（决策 224）。排在 `Geometry` 之后（`addGraphicsPass`，compute 流水线），读 `gbDepth[frame]`（`COMPUTE_SHADER_BIT` + `SHADER_SAMPLED_READ`）建 16 级 max 深度金字塔，给**下一帧**的 `SceneGpuCull` 消费（相机 / 分辨率不变且帧号连续才挂）。旧 `HiZBuild`（决策 109 删除）的消费者是 `scene_cull.comp` 的实例级遮挡 —— 那条链没有复辟。
渲染图里注册的 pass 名依次是：
`Shadow`, `TerrainGpuSelection`, `SceneGpuCull`, `Geometry`, `Hiz.Build`, `Vegetation`, `SSAO`, `SSAOBlur`, `Lighting`, `Cloud`, `FogVolume`, `PlanarReflection.GBuffer`, `PlanarReflection.Lighting`, `SSR`, `Glass`, `Water`, `Particle`, `TAA`, `SunFlare`,
`Bloom.Bright`, `Bloom.Down0/1/2`, `Bloom.Up2/1/0`, `Present`,
`PresentTransition`。

`PlanarReflection.GBuffer`、`PlanarReflection.Lighting` 与按需的 `PlanarReflection.Cull` 默认隔帧注册（决策 252）：`r.reflection.interval` 默认 2，跳过帧的渲染图里没有这三个 Pass（执行 pass 数比渲染帧少 2）；`r.reflection.resolutionScale` 默认 0.35。

> `PresentTransition` 不是 `IRenderPass`——它是 `RenderGraph::presentTransition()`
> 临时 `addGraphicsPass` 出来的**没有颜色/深度附件**的 pass。
>
> `TerrainGpuSelection` 同样没有附件，但它是 **graphics queue 上的 pre-render
> compute**：必须放在 dynamic rendering 之外、与 `Geometry` 同一 command buffer，
> 这样 compute 写的 indirect/count buffer 可以直接被后续 draw 消费。不能改成
> `addComputePass` 丢到独立 compute queue，否则需要额外的跨队列所有权/信号量。
>
> `terrain_mesh.comp` **不是** render graph pass：它在场景 Update 阶段由
> `TerrainGpuMeshBuilder` 的 4 个异步 slot 提交到 graphics queue，Scene 每帧
> `poll`；完成后才把 device-local VBO/IBO 安装到 Model。submit 不在渲染线程
> 等待 fence，也不占用 Geometry pass 的 command buffer。

## 2. 为什么是这个顺序

| 约束 | 原因 |
|---|---|
| Shadow **最前**、TerrainGpuSelection/SceneGpuCull **之前** | 3 级 CSM 深度图是本帧光照的输入，必须早于 `Lighting`，但不必晚于任何 Pass：级联剔除是它在自己命令缓冲里用 `SceneGpuBatch::prepareView(视图 2/3/4)` 现录的，实例表与组表来自上一帧的结构上传，所以不依赖本帧 `SceneGpuCull` 的输出；排在最前只是 `addPass` 顺序（`src/Core/Application.cpp:990` 在 `GeometryPass` 之前）。深度图跑完立刻转 `SHADER_READ_ONLY`，由 `Lighting` 的 set 0 binding 11（`sampler2DArray`）采样；本 pass 零附件、自管屏障，不进渲染图的资源表 |
| Vegetation 在 Geometry **之后**、SSAO **之前** | 植被写 G-Buffer 的四张颜色 + 深度（`LOAD`、`LESS_OR_EQUAL`、depthWrite ON），必须排在 SSAO/Lighting 之前，草和树才能接收 SSAO、级联阴影与延迟光照。草叶在片元里 alpha-test `discard`，不按透明物体排序；不透明深度由植被自己写，后面的 SSAO/Lighting 只看到最近表面。植被不参与 `SceneGpuCull`（实例由 CPU 按地形放置）；树由 `VegetationPass::recordShadow()` 投入 CSM，草不投影，二者都不进 PlanarReflection，所以水倒影里没有植被 |
| SSAO 在 Lighting **之前** | SSAO 调制环境光项（`ambient *= ssao`），是光照的输入 |
| Cloud 在 Lighting **之后**、PlanarReflection/SSR/Glass/Water **之前** | 云是叠在已着色 HDR 上的大气层，必须读 Lighting 的输出；放在反射/透明之前，水面、玻璃和 SSR 读到的 HDR 才带云。读 G-Buffer.Position 把射线截到最近不透明表面（天空位置在 10000 处，自然不截断），用预乘 alpha（`src=ONE`、`dst=ONE_MINUS_SRC_ALPHA`）保留 HDR alpha；无深度附件、不写深度，只由 `scene.clouds` 组件启用。PlanarReflection 内部的第二套 Lighting 不跑云，因此倒影里没有云，作为已知边界 |
| FogVolume 在 Cloud **之后**、PlanarReflection/SSR/Glass/Water **之前** | 局部雾盒是叠在已着色 HDR 上的近景大气层，必须读 Lighting（含云）的输出；放在反射/透明之前，水面、玻璃和 SSR 读到的 HDR 才带雾。每个 `effects.fogVolume` 的 `center`/`size`/`rotation` 先组成局部盒体，再乘实体 WorldTransform；逐盒做世界空间 slab 相交，读 G-Buffer.Position 把步进截到最近不透明表面，盒内按高度/边缘/32³ 噪声/HG 相函数累积散射；预乘 alpha（`src=ONE`、`dst=ONE_MINUS_SRC_ALPHA`）保留 HDR alpha，无深度附件、不写深度。没有可渲染的 `effects.fogVolume` 实体时整个 pass 不注册，只打印一次 `[FogVolume] idle`。PlanarReflection 内部的第二套 Lighting 不跑雾，倒影里没有雾，作为已知边界 |
| Glass 在 Lighting **之后**、Bloom **之前** | 玻璃必须混合在已经着色好的 HDR 上（延迟着色只存一个表面，玻璃进 G-Buffer 会把后面的层盖掉）；放在 Bloom 前，玻璃高光也参与辉光。深度 `LOAD` 但 `depthWrite = FALSE`、`compare = LESS_OR_EQUAL`：不透明几何仍挡住玻璃，玻璃之间由 CPU 排序（远->近）决定顺序 |
| SSR 在 PlanarReflection **之后**、Glass/Water **之前** | 屏幕空间反射要读本帧已着色的 HDR 做颜色命中，并把结果留给 Water 混合；放在 Water 之前才能覆盖近场水面。只在水面启用、场景有地形/体素块、且 `ssrEnabled` 时注册；半分辨率 960x540，48 步 DDA 追踪，屏幕外/超过 200m 或无命中时返回 0，Water 再回退到平面反射/IBL。SSR 是纯屏幕空间效果，不写深度、不影响不透明几何 |
| PlanarReflection 在 Lighting **之后**、Glass/Water **之前** | 反射必须用本帧 G-Buffer 和 IBL 重新着色；透明 Pass 之前写完，Water 才能把反射色当输入。只有水面启用、平面反射开启且场景有地形/体素块、或池塘启用且 `r.ponds.planarReflection` 开启时才注册；镜像相机沿水面对称（镜面水位 = 海面水位或相机附近最近的池塘水位，决策 254），用未抖动投影重画 0.35× 的 G-Buffer，再用第二套 Lighting 着色；反射 G-Buffer 绑 `reflectionSets[frame]`（含 binding 22 天空球贴图，决策 255） |
| Fauna 在 Pond **之后**、Particle **之前** | 生灵直接叠在已着色的 HDR 上，不写 G-Buffer、不进入 `PlanarReflection` / `SSR` / `Ponds.SceneCopy`：不增加反射与 SSR 的开销。放在 `PondPass` 之后是因为池水不写深度，鱼按底床深度比较后可直接透出水面；放在 `ParticlePass` 之前，萤火虫与降水粒子按自己的深度排序叠在生灵之上。 |
| Water 在 Glass **之后**、Particle **之前** | 水面要混合进已经着色的 HDR；先于 TAA 才能让水边缘参与时域抗锯齿；先于 Bloom 才能让太阳高光参与辉光。深度 `LOAD`、`depthWrite = FALSE`、`compare = LESS_OR_EQUAL`，不透明几何与玻璃都能挡住它；相机中心径向网格跟随相机，铺到约 4km。片元用 `dFdx/dFdy` 足迹过滤大波，并用 binding14 的 1024x1024 无缝法线贴图两层滚动补细节，未解析能量转成粗糙度/高光展宽；距离雾在 Lighting、Water、Glass 内共用 `fogParams`；Water 同时读平面反射（binding12）、SSR（binding13）与水面法线（binding14），按 Fresnel/置信度混合 |
| Particle 在 Water **之后**、TAA **之前** | 粒子是半透明 billboard，要混在已经着色的 HDR 上；放在 TAA 前让粒子边缘参与时域抗锯齿，放在 Bloom 前让亮粒子参与辉光。深度 `LOAD`、`depthWrite = FALSE`、`compare = LESS_OR_EQUAL`，不透明几何与水面能正确遮挡；粒子之间按相机距离远->近排序，关闭深度写避免互相裁掉。CPU 模拟，每发射器默认 512（属性上限 4096），全局上限 16384。启动时 `ParticlePass` 预加载 `Texture/Particles` 下的 sprite（最多 64 张），为每张分配 bindless 材质槽位；实例带 materialId，set1 只绑一次，空/失效路径回退程序化圆形。粒子不进平面反射/阴影，也不参与 TAA 的运动向量（只有相机运动被补偿），新增贴图需重启 |
| SunFlare 在 TAA **之后**、Bloom **之前** | 镜头光晕是屏幕空间后效（决策 232 起照 UE `PostProcessLensFlares`）：放在 TAA 后，快速摇镜时不会把光斑拖进历史（TAA 反投影只适合不透明表面）；放在 Bloom 前，光晕写进 `taaOutput` 的 HDR 高光才能被辉光放大。`LOAD` 已有 HDR、纯加色（`src=ONE`/`dst=ONE`，alpha `ZERO/ONE` 保留 TAA 的世界半径语义），不写深度；输入是 `hdrScene` 与 `gbDepth` 两张图（`gbDepth` 用 `NEAREST` 采样，与 `GodRayPass` 同一张资源）：亮度超过 Bloom 阈值的像素各撒一个 `KernelSize`（`3% × 宽`）的圆形散景斑（gather 16 抽样黄金角螺旋、权重 `(1-t)^2`、核面积 `π/(4·16)`，无三通道色散、无抖动），整张乘 `DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)` 收边。gather 结果再乘中心像素的深度可见性 `step(1.0 - 1e-6, gbDepth)`（与 `godray.frag:78` 的 `kSkyDepth` 同口径）：只有天空像素（从未被几何写过深度）才落散景，枪械 / 手臂 / 地形 / 建筑 / 植被等任何写 G-Buffer 的前景像素都把它挡住（决策 232 修正，用户 m39172 反馈散景「图层不对」，金色花瓣糊在枪械铁瞄上）。日盘不在这个 pass 里 —— 它画在 `Lighting` 的天空分支（`AtmoLightDiskLuminance` = UE `GetLightDiskLuminance`），所以云吃日盘、日盘进 TAA 都是自然的。`scene.sun` 关闭时整个 pass 不注册 |
| TAA 在 Particle **之后**、SunFlare **之前** | 先把玻璃、水面和粒子混合进 HDR 再做时域解析，透明边缘也能被抗锯齿；Bloom 读到的是已收敛的 HDR，不会把抖动噪声放大成辉光。TAA 用未抖动 VP 把 G-Buffer 世界坐标反投影到上一帧，不需要运动向量（当前只有相机运动）；ImGui 在 Present 内叠加，不参与历史混合 |
| Bloom 在 tonemap **之前** | ACES 最后一步是 `clamp(0,1)`，高光被压到 1.0 后 Bloom 只能"把白涂白" |
| 曝光在 Bloom **之后** | 曝光是 tonemap 的输入缩放；若写在光照里，Bloom 阈值会随曝光漂移，拖滑块时辉光乱跳 |
| ImGui **最后** | 放在 Present 里，以后往 Present 前插任何后效，UI 都自动不被糊掉 |

## 3. 可关闭的 Pass

| 开关 | 关闭时行为 |
|---|---|
| `--no-shadows` | Shadow Pass 仍注册并执行（布局转换照发），但 `settings.shadowEnabled = false` → `ubo.shadowParams.w = 0` → `lighting.frag` 的 `SampleShadow` 第一行 `if (ubo.shadowParams.w < 0.5) return 1.0`；CSM 图仍绑在 set 0 binding 11，所以每帧的布局转换不能省。此时 `--stats-shadow-timing` 打 `frames=0` |
| `--no-shadow-batch` | Shadow Pass 仍执行，但每级联不画合并的 indirect，退回 CPU 逐子网格提交（103 子网格 × 3 级联 = 309 次 draw、零剔除），`[Shadow] first frame` 的 `drawCalls=309` 与它对齐。**不是等价开关**：`setExternalInstances` 灌进来的外部实例（`--cube-field`、粒子、GPU 场景外部实例）只有合并路径画得到，退回后这些实例没有阴影。用途是 A/B 与排障 |
| `--no-ssao` | SSAO Pass 仍执行，但着色器最前面就 `enabled < 0.5 -> 输出 1.0`（连 G-Buffer 采样都省） |
| `--no-bloom` | **真的跳过 7 个 Bloom pass**；Present 走 `present_no_bloom.frag` 单输入管线 |
| `--no-taa` | TAA Pass 仍执行，但 `historyWeight = 0`、jitter = 0，着色器直接输出当前帧；窗口/渲染目标 resize 与重新开启时 `historyValid = false`，首帧不吃旧历史 |
| `--no-water` | Water Pass **完全不注册**，只打印一次 `[Water] disabled`；有地形/体素块时才可能注册。PlanarReflection 与 SSR 也因 `waterEnabled=false` 不注册，全局 Set0 的 binding12/13 回退到环境图 |
| `--no-ssr` | SSR Pass **完全不注册**，只打印一次 `[SSR] disabled`；Water 仍读 binding13，但内容回退为环境图，日志里 `ssr=0`。没有 SSR 时水面只靠平面反射/IBL |
| 太阳光晕 | `r.sun.flare`（0/1，默认 1）；关闭 `scene.sun` 组件或 `engine.json` 的 `sun.enabled` 时 `SunFlarePass` 完全不注册，只打印一次 `[Sun] disabled`。日盘本身在 `Lighting` 的天空分支，只跟 `scene.sun.enabled` 走（`LightingPass` 在太阳关时把 `atmo[0].w` 写 1.0，不出盘；大气关时照样写 `cos(半顶角)`，日盘在黑背景上照出、透过率取 1.0），所以 `r.sun.flare=0` 不影响日盘。`--sun-demo` 只负责创建/启用演示场景 |
| 地形植被 | 没有命令行开关；关闭 `scene.vegetation` 组件或 `engine.json` 的 `vegetation.enabled` 时 `VegetationPass` 仍注册，但 `execute` 直接早退，不产生实例/绘制。`--vegetation-demo` 只负责创建/启用演示场景 |
| 体积云 | 没有命令行开关；关闭 `scene.clouds` 组件或 `engine.json` 的 `clouds.enabled` 时 `CloudPass` 完全不注册，只打印一次 `[Cloud] disabled`。`--cloud-demo` 只负责创建/启用演示场景 |
| 局部体积雾 | 没有命令行开关；场景里没有可渲染的 `effects.fogVolume` 实体（未添加/全部禁用/密度为 0）时 `FogVolumePass` 完全不注册，只打印一次 `[FogVolume] idle | volumes=0`。`--fog-demo` 只负责创建演示雾盒 |
| 距离雾 | 没有命令行开关；只能通过 `config/engine.json` 的 `fog.enabled` 或编辑器/运行时 UI 关闭。它不是 Pass，关闭时着色器按密度 0 跳过混合 |

距离雾不是独立 Pass：`GlobalUbo.fogParams`（x=起始距离、y=密度、z=保留、w=启用）由
`Application` 每帧上传，`lighting.frag` 对不透明几何、`water.frag` 对水面各自在
输出前混合；`glass.frag` 通过自己的 push constant 拿到同一组参数，只淡出颜色而
不改 alpha。雾色统一采样环境图地平线方向（LOD3），所以远景和天空无缝衔接。天空像素
在 `lighting.frag` 提前返回，不会被雾二次染色。

为什么 SSAO 是"Pass 照跑 + 着色器短路"而不是跳过：`lighting.frag` 里 `ambient *= ssao` 是
**无条件**执行的，跳过会让它乘上未定义内容。这是真实踩过的 bug（见
[pitfalls](../60-debug-profiling/pitfalls.md) 坑 14）。

为什么 Bloom 能真跳过：PresentPass 准备了**两套描述符布局**（开：`taaOutput`+`bloomResult`；
关：只有 `taaOutput`），关闭时根本不绑 `bloomResult`，于是语义校验的不变量成立。

为什么 TAA 不能真跳过：Bloom 与 Present 的输入都固定在 `taaOutput` 上，跳过 TAA 会让这张
瞬时图本帧没人写，渲染图的"必须有人写"硬校验会直接抛异常。关闭时让权重与抖动都为 0，
输出等价于未抖动的当前帧；重新开启时 `historyValid = false`，避免把关闭期间的内容拉进历史。

> 这两条差异是刻意的，不是不一致。**新增可关闭 Pass 时先判断它属于哪一类。**

## 4. 管线约定

- 所有图形管线启用 `VK_DYNAMIC_STATE_VIEWPORT` + `VK_DYNAMIC_STATE_SCISSOR`，
  渲染图在 `vkCmdBeginRendering` 之后自动调 `cmdSetFullViewportAndScissor()`。
- **不走渲染图的录制路径**（`IBLBaker::renderFaces` / `renderBrdfLut`）必须自己调。
- ImGui 后端自己设 viewport/scissor，PresentPass 里不用补。
- 颜色附件格式必须与 [gbuffer](gbuffer.md) 的 `GBufferFormat` 常量**完全一致**，
  否则动态渲染管线与渲染目标不匹配。

## 5. 新增 Pass 的步骤

1. 实现 `IRenderPass`（`init` / `addToGraph` / 可选 `resize`）；
2. 在 `Application` 构造的 Pass 注册段按顺序 `renderPipeline.addPass(...)`；
3. 声明全部 `read` / `writeColor` / `writeBuffer`（**漏声明 = 漏同步**）；
4. 如果需要中间目标，在渲染图 `createTexture` 并登记到 `RenderResources`；
5. 如果可关闭，加命令行开关 + 在 `tools/Validate.ps1` 加一项回归；
6. 更新 [shaders](shaders.md) 清单与本文件 §1。

## 点光源的两条路径（TM-13）

光照 Pass 与平面反射的光照各用一份 `lighting.frag`。点光来源由 UBO 尾部的 `clusterParams.x` 决定：

| `clusterParams.x` | 灯从哪里读 | 每片元成本 |
|---|---|---|
| 0（默认） | Set 0 binding 19 的灯缓冲（`lights[]`，P2-6 起从 UBO 搬出），逐盏遍历 | 最多 1024 盏 |
| 1（`--clustered-lighting`） | Set 0 binding 15~18 的簇参数 / ranges / indices / 灯数组 | 所在簇的灯数 |

P2-6（2026-11-25）起，逐灯路径的灯数组不在 UBO 里，而在 Set 0 binding 19 的 `LightBuffer`（容量 `kMaxPointLights = 1024`）；UBO 只剩 `numLights`，所以这一行的「最多 1024 盏」是缓冲容量，改容量只改 `constexpr`。聚簇路径（binding 15~18）不变。

主视角用聚簇时，平面反射通道仍走逐灯（`reflectionUbo.clusterParams.x = 0`）：它的 Set 0 是 `ReflectionPass` 自己建的，簇表按主视角算，复用会读到与屏幕分块不匹配的区间。

### 簇表从哪来：CPU 还是 GPU

簇表（ranges / indices）有两条产出路径，消费者读法完全相同：

| 路径 | 开关 | 谁在算 | 索引排布 |
|---|---|---|---|
| CPU | `--clustered-lighting` | `ClusteredLighting::build`（按灯剪枝 + 计数排序） | 紧凑，总长 = 命中数 |
| GPU | 再加 `--clustered-gpu-build` | `shaders/cluster_build.comp`，每帧一次 dispatch（54 个 workgroup） | 定长槽位，`3456 x 256 x 4B = 3.4 MiB / 帧槽` |

GPU 路径的 dispatch 挂在**图形流**里（`ClusterBuildPass`，`graph.addGraphicsPass("Clusters.Build")`），
不是异步 compute：簇表走每帧暂存区、没在渲染图里登记，跨队列依赖建立不起来（决策 40）。
选 GPU 路径时 CPU 侧不建表，`--stats-clusters` 会直接打「建簇=GPU」而不是一串 0。

压力场（`--light-stress`）不是随便摆几盏灯：它必须铺在**可见几何附近**才有意义。
最初把它铺在相机前方 22 米的半空，结果每个片元到最近一盏灯的中位距离是 66 米，
而单灯半径只有 8 米 —— 截图和「一盏灯都不加」几乎逐像素相同，看起来像灯光没实现。
现在三件事一起做：① 按体素地形高度贴地（抬 1.2 米）；② 中心距离取 `max(22, 铺开半径)`；
③ 单灯半径 12 米、强度 2（强度 20 时红通道直接饱和成硬边橘斑，反而看不出衰减）。

簇表由 `ClusteredLighting` 在 CPU 上每帧构建（16x9x24、每簇上限 256、按灯剪枝 + 计数排序，Release 512 灯约 1.0 ms）。取舍与实测数字见 [decisions](../10-architecture/decisions.md) 决策 32。

## 萤火虫演示（`--fireflies`）

`--fireflies 16|32` 会在视线前方摆一群**看得见本体**的小光源：每个都有直径、颜色和呼吸亮度，
同时按自己的 6~9 米照亮半径参与点光计算。它刻意不复用压力场那套"只往光照里加数"的做法 ——
压测灯在屏幕上没有任何本体，用户看到的是"画面变亮了一点"，而不是"这里有灯"。

| 部分 | 谁做 | 关键点 |
|---|---|---|
| 发光点本体 | `ParticlePass` 的 billboard（`particle.frag` 的程序化圆形遮罩） | 不新写 pass、不新写着色器；白捡深度测试、按距离排序、Bloom |
| 照亮地面 | `LightSources` → 光照 Pass（逐灯或聚簇） | 用 `FireflySample::light`（半径/强度），不是粒子直径 |
| 布点与动画 | `src/Render/Fireflies.*` | splitmix64 确定性布点，游走 + 呼吸只依赖时间；同参数两次运行摆位一致 |

两个坑写在代码注释里：① 粒子着色器会把颜色乘 1.4，喂纯饱和色会被削顶成白点，所以喂之前先乘 0.62；
② 群的中心沿视线摆在相机前方 25 米，不要"猜地面高度"——地形网格与体素世界是两套数据，
按任一套定高都可能把灯埋进山里或浮到海面上（这两条都实测过）。

## 自动曝光（`--auto-exposure`，默认关）

| 环节 | 位置 | 说明 |
|---|---|---|
| 统计 | `AutoExposure.Reduce`（图形流里的一次 compute dispatch，排在 Present 之前） | 采样 HDR，`log2` 亮度量化后 `atomicAdd` 进 8 字节 SSBO；步长 8，约 3.2 万点 |
| 适应 | `src/Core/Application.cpp`（`FrameInfo` 构造之后、`endFrame` 之前） | 读**两帧前**的统计，`target = 0.18 / avgLuma`，对数域按 `1 - exp(-dt*1.5)` 靠近 |
| 使用 | `src/Render/PresentPass.cpp` | `push.exposure = exposureOverride > 0 ? 覆盖值 : 场景设置` |

两个要点：① 曝光值**不写** `SceneSettings::exposure`（会被存进 `config/engine.json`），只走
`FrameInfo::exposureOverride`；② 它是"慢适应"，两帧延迟是设计的一部分，不是补偿。
