---
id: meta/doc-map
title: 代码与文档反查表
type: meta
scope: src/, shaders/, tools/, CMakeLists.txt, main.cpp
read-when: 改动任何源文件 / shader / 脚本之前
size: ~255 行
updated: 2026-12-24
---

# 代码 <-> 文档反查表

**用法**：改代码前扫一眼"源文件"列，找到你的文件，把"必读文档"读一遍；改完按"回写"列更新。

**收录范围**：只列有独立职责、会单独被改的模块；同目录下的私有实现与纯数据结构头文件不单列，改它们按所在层的文档走。

## 1. RHI 层（`src/RHI/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `RenderGraph.h/.cpp` (49KB) | 栅栏推导、子资源状态、buffer 区间、语义校验、跨队列依赖；Pass 的准备 / 录制拆分与耗时统计（`--stats-rendergraph`） | [rendergraph](../10-architecture/rendergraph.md)、[diagnostics](../60-debug-profiling/diagnostics.md) 第 12 节 | rendergraph |
| `Renderer.h/.cpp` | frame slot、timeline、submit/present 顺序、resize | [synchronization](../10-architecture/synchronization.md) | synchronization |
| `Device.h/.cpp` | instance/device/queue/feature/VMA、验证层回调 | [layering](../10-architecture/layering.md)、[diagnostics](../60-debug-profiling/diagnostics.md) | layering、diagnostics |
| `Swapchain.h/.cpp` | 交换链、重建、格式 | [synchronization](../10-architecture/synchronization.md) | synchronization |
| `Pipeline.h/.cpp` | Graphics/Compute pipeline 封装、动态状态 | [pass-order](../20-pipeline/pass-order.md) 的"管线约定"节 | pass-order |
| `GBuffer.h/.cpp` | 5 个附件与格式常量 `GBufferFormat` | [gbuffer](../20-pipeline/gbuffer.md) | gbuffer |
| `Texture.h/.cpp` / `CubemapTexture.*` | 普通纹理 / cubemap 上传 | [ibl](../20-pipeline/ibl.md) | ibl |
| `Texture3D.h/.cpp` | 64³ RGBA8 3D 纹理上传（staging → `VK_IMAGE_TYPE_3D`、REPEAT/LINEAR、无 mip） | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `GpuTimer.h/.cpp` | 每 pass timestamp | [diagnostics](../60-debug-profiling/diagnostics.md) | diagnostics |
| `GpuProfiler.h/.cpp` | Tracy GPU zone | [tools](../60-debug-profiling/tools.md) | tools |
| `ScreenshotCapture.h/.cpp` | 交换链读回写 PNG | [diagnostics](../60-debug-profiling/diagnostics.md) | diagnostics |
| `RenderDocHook.h/.cpp` | in-app 抓帧 | [tools](../60-debug-profiling/tools.md) | tools |
| `CommandUtils.h` / `VmaConfig.h` / `VmaNaming.h` | 命令缓冲单次提交、VMA 配置、分配命名 | [resource-lifetime](../10-architecture/resource-lifetime.md) | resource-lifetime |
| `PipelineCache.h/.cpp` | 管线缓存磁盘头（magic / version / 驱动 UUID / 载荷长度 / FNV-1a）、原子落盘、目录不可写回退 | [decisions](../10-architecture/decisions.md) 决策 24 | decisions |
| `Breadcrumbs.h/.cpp` / `BreadcrumbsReport.cpp` | GPU 侧 4 槽游标 + CPU 名字表；NV checkpoint / AMD marker / updateBuffer 三档降级；崩溃后读 HOST_VISIBLE 映射得 pass 名 | [diagnostics](../60-debug-profiling/diagnostics.md) 第 9 节 | diagnostics |
| `DeviceQuirks.h/.cpp` | 厂商 / 设备类型 / subgroup 支持阶段与操作 / 独立 compute 队列 → 策略位（`asyncComputePost`、`subgroupOpsUsable`），启动打印一行摘要 | [borrowed-techniques](../80-roadmap/borrowed-techniques.md) 决策 25 | decisions |
| `PipelineStats.h/.cpp` | 图形状态字（`GraphicsStateKey`，8 个语义字段 + 管线布局）与建管线计时；`--stats-pipelines` 打印数量 / 耗时 / 状态种类 / 完全相同的管线 | [diagnostics](../60-debug-profiling/diagnostics.md) 第 10 节 | diagnostics |
| `ScratchArena.h/.cpp` | 每帧暂存区：按帧槽轮转、bump 分配、uniform 256 对齐、扩容时旧块进 retired、COHERENT 跳过刷新 | [resource-lifetime](../10-architecture/resource-lifetime.md) 第 8 节 | resource-lifetime |
| `AutoExposurePass.*` / `shaders/exposure_reduce.comp` | 自动曝光：compute 统计平均对数亮度（atomicAdd 进 8 字节 SSBO），CPU 两帧后读回并按 `1-exp(-dt*speed)` 适应；只写 `FrameInfo::exposureOverride` | [pass-order](../20-pipeline/pass-order.md)「自动曝光」、[decisions](../10-architecture/decisions.md) 决策 42 | pass-order |
| `FormatTable.h/.cpp` | 格式名字/字节数/能力位（颜色·深度·采样·存储·blit·线性）与 `--print-formats` | [decisions](../10-architecture/decisions.md) 决策 36 | decisions |
| `TransientProbe.h/.cpp` | 惰性分配两条判据（用法被接受 + 存在 `LAZILY_ALLOCATED` 内存类型）与 `--probe-transient` | [decisions](../10-architecture/decisions.md) 决策 39 | decisions |
| `RenderGraphAlias.h/.cpp` | 资源别名化的只读报告：按 Pass 序号算 `firstWrite` / `lastUse`，线性扫描 best-fit 装箱（格式 / 尺寸 / mip / 层数全同才合并）；区分渲染图持有与导入目标；`--alias-report` | [diagnostics](../60-debug-profiling/diagnostics.md) 第 11 节、[borrowed-techniques](../80-roadmap/borrowed-techniques.md) TM-08 | diagnostics |
| `ShadowPass.*` / `VirtualShadowMap.*` / `shadow_gpu.vert` | 阴影贴图、虚拟阴影图（页表采样，`--no-vsm` 回退） | [shadow](../20-pipeline/shadow.md) | shadow |
| `SSRPass.*` / `ReflectionPass.*` / `GlassPass.*` / `ssr.frag` / `glass.*` | 水面屏幕空间反射、平面反射、玻璃折射与粗糙透射 | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `TAAPass.*` / `TemporalUpscaler.h` | 时域抗锯齿：抖动、速度重投影、历史校验与拒绝 | [pass-order](../20-pipeline/pass-order.md)、[diagnostics](../60-debug-profiling/diagnostics.md) | pass-order |
| `TerrainComputeGenerator.*` / `TerrainGpuMeshBuilder.*` / `TerrainMeshArena.*` / `terrain_height.comp` / `terrain_mesh.comp` | 地形 GPU 生成三段（高度 → 网格 → arena 切分与空闲区间合并） | [terrain](../30-systems/terrain.md) | terrain |
| `GpuScene.*` / `SparsePageAllocator.*` | GPU 场景与稀疏页分配（页表、页存储、回收） | [gpu-driven-submission](../10-architecture/gpu-driven-submission.md) | gpu-driven-submission |
| `FramePayloads.h` | 帧内 payload 结构（Pass 之间传数据，不进 `FrameInfo`） | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `ViewModelPass.*` / `viewmodel.*` / `sky_geometry.*` / `editor_overlay.*` | 第一人称视图模型、天空几何、编辑器选中框叠加 | [viewmodel](../30-systems/viewmodel.md)、[skybox](../30-systems/skybox.md)、[gizmo](../90-editor/gizmo.md) | viewmodel、gizmo |

| `RenderGraphInternal.h` / `RenderGraphBarrier.cpp` / `RenderGraphBlackboard.h` | 图的内部结构、屏障批处理、Pass 与系统之间的数据黑板 | [rendergraph](../10-architecture/rendergraph.md) | rendergraph |
| `StateCache.h/.cpp` | 管线 / 描述符 / 布局的冗余设置抑制（同一状态不重复录） | [synchronization](../10-architecture/synchronization.md) | synchronization |
| `RenderTargetPool.*` / `TextureBudget.*` | 渲染目标池与纹理显存预算（超预算降级并记账） | [resource-lifetime](../10-architecture/resource-lifetime.md)、[diagnostics](../60-debug-profiling/diagnostics.md) | resource-lifetime、diagnostics |
| `FrameStats.*` / `QueueStats.*` / `ResourceStats.*` | 每帧 / 每队列 / 每资源的统计聚合，`--stats-*` 的输出源 | [diagnostics](../60-debug-profiling/diagnostics.md) | diagnostics |
| `DescriptorReflect.h` | 反射头里的 set/binding/偏移约定（`SpirvReflect.cpp` 的运行时侧） | [descriptors](../10-architecture/descriptors.md)、[shaders](../20-pipeline/shaders.md) | descriptors、shaders |
| `ShaderReload.h/.cpp` | 轮询 `.spv` 的 mtime 重建管线（`--hot-reload`）；只重建 VkPipeline 与模块 | [build](../40-build/build.md) §3.5 | build |

## 2. Render 层（`src/Render/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `RenderPipeline.h` / `IRenderPass.h` | Pass 注册容器 / Pass 抽象（`read`/`writeColor`/`setEnabled`） | [rendergraph](../10-architecture/rendergraph.md) | rendergraph |
| `RenderResources.h` | 帧内资源登记表（句柄集合） | [rendergraph](../10-architecture/rendergraph.md) | rendergraph |
| `GeometryPass.*` / `GeometrySystem.*` / `GeometrySystemGpu.cpp` / `terrain_lod.comp` | GPU terrain selection、indirect count、写 G-Buffer、Set0/1/2 绑定、地形 push 参数 | [pass-order](../20-pipeline/pass-order.md)、[descriptors](../10-architecture/descriptors.md) | pass-order、descriptors |
| `Scene.cpp`（浮动原点）/ `CameraController.*` | F2-c：局部坐标 + double 绝对原点、rebase 时平移 Transform 与相机平滑状态、chunk 索引重排、地形噪声锚点保持绝对 | [world-origin](../10-architecture/world-origin.md)、[terrain](../30-systems/terrain.md) | world-origin、terrain |
| `SceneGpuBatch.*` / `scene_cull.comp` / `VisibleIdList.*` / `HizPyramid.*` / `hiz_build.comp` | F1：实例缓冲摊平、按 (模型, 子网格) 分组实例化、材质排序、compute 逐实例视锥 / 屏幕误差剔除 + visibleIdList 压缩（HizPyramid 只供 meshlet 簇剔除）、合并顶点/索引缓冲、set 3 实例 SSBO、GPU 批统计回读 | [gpu-driven-submission](../10-architecture/gpu-driven-submission.md)、[pass-order](../20-pipeline/pass-order.md) | gpu-driven-submission、pass-order |
| `TerrainMaterial.*` | 优先加载外部 32 张 PNG（8 层），否则生成程序化源纹理；打包 height/roughness 后更新 24-sampler Set 2 | [terrain-materials](../30-systems/terrain-materials.md)、[descriptors](../10-architecture/descriptors.md) | terrain-materials、descriptors |
| `SubMeshCulling.*` | 纯 CPU frustum-AABB、世界 bounds 与地形 LOD 距离选择 | [terrain](../30-systems/terrain.md)、[descriptors](../10-architecture/descriptors.md) | terrain、descriptors |
| `SSAOPass.*` | SSAO 输出 + 模糊 | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `LightingPass.*` / `LightingSystem.*` | HDR 光照输出、导入交换链 | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `LightSources.*` | 点光源数组与压力场（`--light-stress`），两条光照路径的灯来源 | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `ClusteredLighting.*` | 16x9x24 视锥分块：按灯剪枝 + 计数排序建簇表（CPU 路径）、参数块 | [pass-order](../20-pipeline/pass-order.md)、[decisions](../10-architecture/decisions.md) 决策 32 | pass-order |
| `ClusterBuildPass.*` / `shaders/cluster_build.comp` | GPU 建簇：每帧一次 dispatch、定长槽位（`3456 x 256`）；挂在图形流里而非异步 compute | [pass-order](../20-pipeline/pass-order.md)「建簇两条路径」、[decisions](../10-architecture/decisions.md) 决策 40 | pass-order |
| `Fireflies.*` | 区域内 N 个自发光点：确定性布点 + 游走 + 呼吸；样本同时带发光点直径与照亮半径 | [pass-order](../20-pipeline/pass-order.md)、[cli-reference](../50-validation/cli-reference.md) | pass-order |
| `WaterPass.*` / `water.vert` / `water.frag` | 相机中心径向网格、波浪位移、Fresnel/环境反射/厚度吸收/泡沫，HDR 前向混合 | [water](../30-systems/water.md)、[pass-order](../20-pipeline/pass-order.md) | water、pass-order |
| `ClimateZone.h/.cpp` | 局部气候带求值与三套预设（雨夜暴风雨 / 冬日雪湖 / 夏夜萤火虫）、`blendEngineSettings` 按权重混合 `EngineSettings`、`applyWeather`、`evaluateClimateZones` | [climate-zone](../30-systems/climate-zone.md)、[decisions](../10-architecture/decisions.md) 决策 257 | climate-zone、decisions |
| `Fauna.h/.cpp` / `FaunaGenerator.*` / `FaunaPass.*` / `fauna.vert` / `fauna.frag` | 环境生灵（鱼群 / 飞鸟 / 野兔 / 鹿）：围绕相机附近湖泊与地形生成实例、程序化低模 + 实例化前向绘制（Pond 后 / Particle 前） | [fauna-gameplay](../30-systems/fauna-gameplay.md)、[decisions](../10-architecture/decisions.md) 决策 258 | fauna-gameplay、decisions |
| `Gameplay.h/.cpp` / `EditorLayerRuntime.cpp`（HUD、面板收起） | 探索玩法：24 个自然光点、气候带探访、生灵图鉴、完成判定、运行模式 HUD 与全屏视口 | [fauna-gameplay](../30-systems/fauna-gameplay.md)、[decisions](../10-architecture/decisions.md) 决策 258 | fauna-gameplay、decisions |
| `VegetationPass.*` / `vegetation.vert` / `vegetation.frag` | 16 m 分块流送（1.5 ms 预算）+ 生态门控的草/树写 G-Buffer（Geometry 后、SSAO 前），分块视锥剔除 + 草 3 级/树 4 级 LOD + 512 m 远景格常驻静态缓冲；set1 采 `Resources/Texture/Vegetation/` 四张 CC0 图集做 alpha cutout（草簇/叶簇/针叶/树皮，缺失回退程序化裁形） | [vegetation](../30-systems/vegetation.md)、[pass-order](../20-pipeline/pass-order.md) | vegetation、pass-order |
| `ParticlePass.*` / `particle.vert` / `particle.frag` | 每帧 host-visible 粒子实例、billboard、圆形软遮罩，Water 后/TAA 前前向混合 HDR，按相机距离排序 | [particles](../30-systems/particles.md)、[scene-ecs](../30-systems/scene-ecs.md)、[pass-order](../20-pipeline/pass-order.md) | particles、scene-ecs、pass-order |
| `CloudPass.*` / `cloud.frag` | 全屏体积云：读 G-Buffer 世界位置截断 + 64³ 3D 噪声（低频形状 + 7 倍频细节侵蚀，决策 233），4 步太阳自阴影，预乘 alpha 写 HDR；Lighting 后/反射前 | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `FogVolumePass.*` / `fog_volume.frag` | 可摆放局部体积雾：逐实体雾盒（最多 8 个）slab 相交 + 盒内步进，32³ 3D 噪声/高度衰减/边缘淡出/HG 相函数，预乘 alpha 写 HDR；Cloud 后/反射前 | [fog-volume](../30-systems/fog-volume.md)、[pass-order](../20-pipeline/pass-order.md) | fog-volume、pass-order |
| `SunFlarePass.*` / `sunflare.frag` | 镜头光晕（决策 232 照 UE `PostProcessLensFlares`，含 2026-12-23 深度遮挡修正）：读 `hdrScene` + `gbDepth`（只落天空像素，前景遮挡），亮度超过 Bloom 阈值的像素各撒一个 `KernelSize` 的圆形散景斑（16 抽样黄金角螺旋 gather、权重 (1-t)^2），整张乘 `DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)` 收边；TAA 后/Bloom 前纯加色写 HDR。日盘不在这个 Pass，在 `lighting.frag` 的天空分支（`AtmoLightDiskLuminance`） | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `BloomPass.*` | Bright + 3 down + 3 up 金字塔 | [intermediate](../20-pipeline/intermediate.md) | intermediate |
| `PresentPass.*` | 双路径（Bloom/NoBloom）、ACES、ImGui 叠加 | [pass-order](../20-pipeline/pass-order.md) | pass-order |
| `IBLBaker.*` | irradiance / prefilter / BRDF LUT 烘焙 | [ibl](../20-pipeline/ibl.md) | ibl |
| `ComputeProbePass.*` | D-5 compute 验收探针 | [test-matrix](../50-validation/test-matrix.md) | test-matrix |
| `CrossQueueProbePass.*` | TD-02 跨队列双方向探针 | [test-matrix](../50-validation/test-matrix.md) | test-matrix |
| `SubresourceProbePass.*` | TD-05 子资源正/反例探针 | [rendergraph](../10-architecture/rendergraph.md) | rendergraph |


## 3. Core 层（`src/Core/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `Application.h/.cpp` (39KB) | 唯一创建顺序、帧循环、自检入口、resize/交换链重建与 ImGui 纹理重注册 | [layering](../10-architecture/layering.md)、[resource-lifetime](../10-architecture/resource-lifetime.md)、[viewport](../90-editor/viewport.md) | layering、resource-lifetime、viewport |
| `DescriptorManager.h/.cpp` | Set0 全局 + Set1 bindless 材质槽位 + Set2 地形纹理 + 延迟回收 | [descriptors](../10-architecture/descriptors.md) | descriptors |
| `EngineConfig.h/.cpp` | v2 配置、迁移、备份、原子写 | [config](../30-systems/config.md) | config |
| `Diagnostics.h/.cpp` | 验证层结构化计数、JSONL、`--build-info`、自检 | [diagnostics](../60-debug-profiling/diagnostics.md) | diagnostics |
| `JobSystem.h/.cpp` | worker pool、`submit`、`parallelFor` | [jobsystem](../30-systems/jobsystem.md) | jobsystem |
| `TemporaryHashmap.h/.cpp` / `IntrusiveList.h` | 按帧存活的 key→对象表：RingSize 个环 + 固定桶侵入式哈希 + 池；命中老环时必须提升到当前环 | [borrowed-techniques](../80-roadmap/borrowed-techniques.md) 决策 25 | decisions |
| `ObjectPool.h` | 分块对齐分配 + vacants 栈 + placement new；对象必须显式 `destroy()`，池不管生命周期 | [borrowed-techniques](../80-roadmap/borrowed-techniques.md) 决策 25 | decisions |
| `EventBus.h/.cpp` / `AppEvents.h` | latched 事件总线（后订阅者收到补发）+ 两个尺寸事件；交换链重建时订阅者各自跟上 | [decisions](../10-architecture/decisions.md) 决策 38 | decisions |
| `CliCatalog.h/.cpp` | 命令行选项表（分组 / 开关 / 说明）的单一来源；`--help`、`--list-options` 与编辑器「帮助 → 命令行选项」面板都渲染它 | [cli-reference](../50-validation/cli-reference.md) 第 6 节 | cli-reference |
| `AssetPath.h/.cpp` | 运行时资产根探测与 `asset://` / `shader://` / `config://` 解析；构建期路径优先、失效才按锚点回溯 | [decisions](../10-architecture/decisions.md) 决策 37 | decisions |
| `ImGuiSystem.h/.cpp` | 后端初始化（docking）、面板、ASCII 约束、交换链重建时与 PresentPass/UiCompositePass 的指针同步 | [imgui](../30-systems/imgui.md)、[viewport](../90-editor/viewport.md) | imgui、viewport |
| `FrameInfo.h` / `FrameInFlight.h` | 每帧数据总线、`kFramesInFlight` | [synchronization](../10-architecture/synchronization.md) | synchronization |
| `Material.h` / `MaterialSystem.*` / `MaterialSlot.h` | 材质数据、槽位哨兵 `kInvalidMaterialSlot` | [descriptors](../10-architecture/descriptors.md) | descriptors |
| `Profiler.h` | Tracy CPU zone 宏（关闭时展开为 `(void)0`） | [zero-overhead](../60-debug-profiling/zero-overhead.md) | zero-overhead |
| `AssetPack.*` | 资产包读取（清单 + 单文件回退） | [asset-pack](../30-systems/asset-pack.md) | asset-pack |
| `StartupLog.*` | 启动日志落盘（崩溃后仍可看到启动阶段） | [diagnostics](../60-debug-profiling/diagnostics.md) | diagnostics |


## 4. Scene 层（`src/Scene/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `Scene.h/.cpp` | `entt::registry`、setParent、世界变换传播、visibleEntities、地形异步请求/回线程上传 | [scene-ecs](../30-systems/scene-ecs.md)、[terrain](../30-systems/terrain.md) | scene-ecs、terrain |
| `Components.h` | 全部 component 定义（含 `TerrainComponent::generating` / `isTerrain`） | [scene-ecs](../30-systems/scene-ecs.md)、[terrain](../30-systems/terrain.md) | scene-ecs、terrain |
| `ComponentTypes.h` / `ComponentRegistry.h` | 属性值、`ComponentDescriptor`、`PropertyDescriptor.enumLabels` / `withEnumOptions()` 元数据 | [scene-ecs](../30-systems/scene-ecs.md) | scene-ecs |
| `FeatureComponents.*` / `SceneComponents.*` | 实体组件与系统（`effects.*`，含 Particle 200）、24 个 `scene.*` 场景组件（含 Vegetation、`shadows.filterMode`、godrays/ssgi/gtao/contact/npr/grade/lens/dof/distort/atmosphere/sky）与 `syncSceneSettings` | [scene-ecs](../30-systems/scene-ecs.md)、[vegetation](../30-systems/vegetation.md) | scene-ecs |
| `SpatialIndex.h/.cpp` | 均匀网格 broad phase，entity cell 记录与增量 upsert/remove | [scene-ecs](../30-systems/scene-ecs.md) | scene-ecs |
| `GLTFLoader.h/.cpp` | glTF 导入（几何烘焙到世界空间） | [scene-ecs](../30-systems/scene-ecs.md)、[known-limits](../70-status/known-limits.md) | scene-ecs |
| `Model.h/.cpp` | 顶点/索引上传、子网格、OBJ | [scene-ecs](../30-systems/scene-ecs.md) | scene-ecs |
| `Camera*` / `CameraController.*` | 相机与输入 | [scene-ecs](../30-systems/scene-ecs.md) | scene-ecs |
| `EntityHandle.h/.cpp` | 实体句柄（index + version 薄包装，非第二套存储）+ `--handle-test` | [scene-ecs](../30-systems/scene-ecs.md) | scene-ecs |
| `Trace.h/.cpp` / `Scene::traceRay` | 统一拾取入口：请求 → 结果（地形 / 体素 / 模型 / 散石后端） | [scene-ecs](../30-systems/scene-ecs.md)、[gizmo](../90-editor/gizmo.md) | scene-ecs |
| `RockCollision.h` / `SceneRocks.cpp` | 散石（`scene.rocks`）世界 AABB 收集与射线求交（决策 261） | [rocks-ponds](../30-systems/rocks-ponds.md)、[character](../30-systems/character.md) | rocks-ponds |
| `NativeComponents.*` / `SystemScheduler.*` | 原生组件表与系统调度顺序（决定每帧谁先跑） | [scene-ecs](../30-systems/scene-ecs.md)、[simulation-tick](../30-systems/simulation-tick.md) | scene-ecs、simulation-tick |
| `SimulationClock.*` / `SimulationReplay.*` / `RenderInterpolation.*` | 固定步长时钟、输入回放、渲染帧插值 | [simulation-tick](../30-systems/simulation-tick.md)、[replay](../30-systems/replay.md) | simulation-tick、replay |
| `CharacterCollision.*` / `CharacterSimulation.*` | 角色胶囊碰撞与运动求解 | [character](../30-systems/character.md) | character |
| `SkyCamera.*` / `ViewModel.*` | 天空相机的时间/朝向状态、视图模型姿态 | [skybox](../30-systems/skybox.md)、[viewmodel](../30-systems/viewmodel.md) | skybox、viewmodel |

| `EntityHandle.h/.cpp` | 实体句柄（index + version 薄包装，不是第二套存储）+ `--handle-test` | [scene-ecs](../30-systems/scene-ecs.md) | scene-ecs |

### Terrain 层（`src/Terrain/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `TerrainConfig.h` | 纯数据参数与校验 | [terrain](../30-systems/terrain.md) | terrain |
| `TerrainNoise.*` | 确定性 2D Perlin + fBm | [terrain](../30-systems/terrain.md) | terrain |
| `TerrainHeightField.*` | 规则高度场、世界采样、边缘衰减 | [terrain](../30-systems/terrain.md) | terrain |
| `TerrainMeshBuilder.*` | 顶点/索引/法线/UV/顶点色 | [terrain](../30-systems/terrain.md) | terrain |
| `TerrainTextureGenerator.*` | 确定性可平铺 8 层 albedo/normal/height/roughness 纹素 | [terrain-materials](../30-systems/terrain-materials.md) | terrain-materials |
| `TerrainSelfTest.*` | 高度场/网格/纹理缓冲不变量自检 | [terrain](../30-systems/terrain.md) | terrain |
| `TerrainBrush.*` / `TerrainSculptDelta.*` | 笔刷（半径/强度/衰减）与雕刻增量（判据 + 落盘） | [terrain](../30-systems/terrain.md) | terrain |


### Vegetation 层（`src/Vegetation/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `VegetationGenerator.*` | 纯 CPU：16 m 分块放置 + 生态门控回调、树根邻点最低高度、草（3 级 LOD，贴图卡片簇）/针叶（垂枝 + 侧枝，4 级 LOD）/阔叶（枝 + 叶团随机卡片，4 级 LOD）网格 | [vegetation](../30-systems/vegetation.md) | vegetation |

## 5. 音频层（`src/Audio/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `AudioDevice.*` / `AudioService.*` | 设备打开/关闭、对外服务与错误降级（没有音频设备时静默） | [audio](../30-systems/audio.md) | audio |
| `AudioClip.*` / `AudioMixer.*` / `AudioSpatial.*` | 剪辑解码、混音总线、3D 空间化与距离衰减 | [audio](../30-systems/audio.md) | audio |

## 6. 体素层（`src/Voxel/`）

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `VoxelTypes.*` / `VoxelChunk.*` | 体素数据类型、chunk 生成与网格化 | [voxel](../30-systems/voxel.md) | voxel |

## 7. Shader（`shaders/`）

| 文件 | 用途 | 必读文档 |
|---|---|---|
| `mrt.vert/.frag`、`grid_mrt.*`、`skybox_mrt.*`、`sky_sphere.frag` | 写 G-Buffer 的几何路径（`sky_sphere.frag` = 决策 235 天空球：HDRI 天空 + 解析日盘/光晕）；`mrt.*` 含地形八层 PBR 纹理（世界米制分层 / 草区湿度-坡度-海拔四层 / 高度混合 / 岩石三平面 / 远景第三尺度）、Surface Style、Set2 法线与 Normal.w SSAO mask | [gbuffer](../20-pipeline/gbuffer.md)、[terrain-materials](../30-systems/terrain-materials.md) |
| `ssao.frag`、`ssao_blur.frag` | SSAO 与模糊 | [pass-order](../20-pipeline/pass-order.md) |
| `lighting.frag/.vert` | HDR 光照、5x5 PCF / blocker-search PCSS 阴影滤波分派 | [pass-order](../20-pipeline/pass-order.md)、[shadow](../20-pipeline/shadow.md) |
| `ssr.frag` | 半分辨率水面屏幕空间反射 | [pass-order](../20-pipeline/pass-order.md) |
| `cloud.frag` | 全屏体积云 raymarch（64³ 噪声 + 7 倍频细节侵蚀 + 4 步太阳自阴影，决策 233） | [pass-order](../20-pipeline/pass-order.md) |
| `fog_volume.frag` | 局部雾盒 raymarch：读 G-Buffer 位置截断、逐盒 slab、32³ 噪声、高度衰减与 HG 相函数 | [fog-volume](../30-systems/fog-volume.md)、[pass-order](../20-pipeline/pass-order.md) |
| `sunflare.frag` | 镜头光晕：读 `hdrScene` + `gbDepth`（只落天空像素，前景几何遮挡）在 `KernelSize` 圆盘上取 16 个黄金角螺旋样本做散景（阈值 = Bloom 阈值，权重 (1-t)^2）+ `DiscMask` 收边 | [pass-order](../20-pipeline/pass-order.md) |
| `vegetation.vert/.frag` | 植被实例变换、逐株连续哈希、风摆、set1 叶簇/针叶图集 alpha cutout、树皮贴图（缺失回退程序化裁形）、接触圆盘、G-Buffer 四输出 | [vegetation](../30-systems/vegetation.md)、[pass-order](../20-pipeline/pass-order.md) |
| `vegetation_shadow.vert` / `vegetation_shadow.frag` | 树木深度-only 阴影；复用实例变换、连续哈希与风公式，只输出 `lightVP * world`，片元做叶簇/针叶 alpha cutout | [shadow](../20-pipeline/shadow.md)、[vegetation](../30-systems/vegetation.md) |
| `particle.vert` / `particle.frag` | 粒子 billboard 与圆形软遮罩、前向透明混合 | [pass-order](../20-pipeline/pass-order.md) |
| `bloom_bright/down/up.frag` | Bloom 金字塔 | [intermediate](../20-pipeline/intermediate.md) |
| `present.frag`、`present_no_bloom.frag` | tonemap + ImGui 前合成 | [pass-order](../20-pipeline/pass-order.md) |
| `ibl_*.frag/.vert` | IBL 烘焙 | [ibl](../20-pipeline/ibl.md) |
| `fullscreen.vert` | 全屏三角 | [shaders](../20-pipeline/shaders.md) |
| `compute_probe.comp`、`cross_queue_probe.*` | 测试探针 | [test-matrix](../50-validation/test-matrix.md) |
| `terrain_height.comp`、`terrain_mesh.comp` | GPU 地形：高度采样与网格生成（写进 arena） | [terrain](../30-systems/terrain.md) |
| `shadow_gpu.vert` | 阴影深度-only 顶点路径（与 `mrt.vert` 共用变换约定） | [shadow](../20-pipeline/shadow.md) |

任何 shader 增删都要回写 [shaders.md](../20-pipeline/shaders.md) 的清单表。


## 8. 构建与脚本

| 文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `CMakeLists.txt` | 依赖检查、shader 编译 + `spirv-val`、`TINY_ENABLE_*` 开关；三个目标（`tiny_core` 对象库 + `TinyEngine` / `TinyEditor`）+ `TinyShaders` | [build](../40-build/build.md)、[dependencies](../40-build/dependencies.md)、[compile-speed](../40-build/compile-speed.md) | build、dependencies、compile-speed |
| `cmake/AssetPaths.h.in` | 资源绝对路径注入 | [build](../40-build/build.md) | build |
| `main.cpp` | 唯一被编译两次的文件（`TinyEngine` / `TinyEditor`，`TINY_DEFAULT_EDITOR` 决定默认模式）；全部 CLI 参数解析 | [cli-reference](../50-validation/cli-reference.md)、[build](../40-build/build.md) | cli-reference、build |
| `tools/Validate.ps1` | 主回归（96 项 + 文档检查，可 `-Only` 定向） | [test-matrix](../50-validation/test-matrix.md) | test-matrix |
| `tools/SetupDependencies.ps1` | 8 个依赖的固定版本安装 | [dependencies](../40-build/dependencies.md) | dependencies |
| `tools/DocCheck.ps1` | 本文档系统的自动校验 | [doc-rules](doc-rules.md) | doc-rules |
| `tools/SpirvReflect.cpp` | 构建期解析 `.spv`，生成 `build/shaders/<name>.reflect.h`（set / binding / 块大小与成员偏移） | [shaders](../20-pipeline/shaders.md) 第 6 节 | shaders |
| `tools/Baseline.ps1` / `DebugBundle.ps1` / `DeepValidation.ps1` / `Screenshot.ps1` / `Golden.ps1` / `PrepareGoldenAssets.ps1` / `PreCommit.ps1` / `RepoGuards.ps1` / `Capture.ps1` / `Profile.ps1` | 剖析、证据收集与提交门禁 | [tools](../60-debug-profiling/tools.md) | tools |
| `config/engine.json` | 运行时配置（version 2） | [config](../30-systems/config.md) | config |

## 9. 编辑器层（`src/Editor/`）

> 编辑器是 `--editor` 才启用的独立层。关掉时这条路径完全不存在。

| 源文件 | 内容 | 必读文档 | 回写 |
|---|---|---|---|
| `EditorContext.h` | `EngineServices` / `Selection` / `PlayState` —— 编辑器与引擎的唯一接缝 | [editor/architecture](../90-editor/architecture.md) | architecture |
| `EditorState.h` | 选中、命令栈、日志、文档路径、播放快照 | [editor/architecture](../90-editor/architecture.md) | architecture |
| `EditorLayer.h/.cpp` | 菜单栏、DockSpace/DockBuilder 布局、快捷键、播放状态机、场景存读、启动恢复/退出自动保存/重命名 | [editor/architecture](../90-editor/architecture.md)、[editor/panels](../90-editor/panels.md)、[serialization](../90-editor/serialization.md) | architecture、panels、serialization |
| `CommandStack.h/.cpp` | 撤销/重做栈、合并窗口、历史上限 | [editor/commands](../90-editor/commands.md) | commands |
| `Commands.h/.cpp` | 变换 / 重命名 / 删除 / 创建网格 / 创建带组件对象 / 地形三命令 | [editor/commands](../90-editor/commands.md)、[terrain](../30-systems/terrain.md) | commands、terrain |
| `SceneSerializer.h/.cpp` | `SceneDescription` <-> JSON | [editor/serialization](../90-editor/serialization.md) | serialization |
| `panels/HierarchyPanel.*` | 实体树、拖拽重挂、右键删除 | [editor/panels](../90-editor/panels.md) | panels |
| `panels/InspectorPanel.*` | 组件编辑；变换/地形参数走命令栈，Generate 走 JobSystem，成功回调入重建命令；属性控件复用 `ComponentWidgets.h` | [editor/panels](../90-editor/panels.md)、[editor/commands](../90-editor/commands.md)、[terrain](../30-systems/terrain.md) | panels、commands、terrain |
| `panels/ConsolePanel.*` | 日志过滤 | [editor/panels](../90-editor/panels.md) | panels |
| `panels/ViewportPanel.*` | 3D 视口：离屏纹理 + 射线拾取 | [editor/viewport](../90-editor/viewport.md)、[editor/gizmo](../90-editor/gizmo.md) | viewport、gizmo |
| `Gizmo.h/.cpp` | 三轴手柄：投影、命中测试、拖拽换算 | [editor/gizmo](../90-editor/gizmo.md) | gizmo |
| `src/Render/EditorOverlayPass.*` | 选中包围盒 OBB 的 3D 线框（复用 G-Buffer 深度做遮挡） | [editor/gizmo](../90-editor/gizmo.md) | gizmo |
| `shaders/mrt.frag` 棋盘格 | 无 albedo 贴图时的占位着色（完整 UV 走 2D 棋盘，否则 3D 棋盘） | [editor/materials](../90-editor/materials.md) | materials |
| `panels/AssetBrowserPanel.*` | 扫描 Models 目录，双击创建实体（走命令栈） | [editor/panels](../90-editor/panels.md) | panels |
| `panels/RenderSettingsPanel.*` | 组件目录（12 单一性 / 15 对象 / 1 系统天空盒）、创建向导、engine.json 默认值 | [editor/panels](../90-editor/panels.md)、[scene-ecs](../30-systems/scene-ecs.md) | panels、scene-ecs |
| `ComponentWidgets.h` | Inspector 与 Render 向导共用的属性控件（含 Int 枚举 Combo） | [scene-ecs](../30-systems/scene-ecs.md)、[editor/panels](../90-editor/panels.md) | scene-ecs、panels |
| `EditorPanel.h` | 面板基类契约与绘制顺序约定 | [editor/panels](../90-editor/panels.md) | panels |
| `EditorPreferences.*` | 编辑器偏好存读（面板显隐、上次布局、启动场景） | [editor/architecture](../90-editor/architecture.md) | architecture |
| `EditorSceneQuery.*` | 场景查询：拾取候选、框选、按名/按类型查找 | [editor/viewport](../90-editor/viewport.md)、[scene-ecs](../30-systems/scene-ecs.md) | viewport、scene-ecs |
| `Prefab.*` | 预制体存读（子树捕获 / 实例化 / 引用重写） | [editor/prefabs](../90-editor/prefabs.md)、[serialization](../90-editor/serialization.md) | prefabs、serialization |
| `TextureLibrary.*` | 纹理库与缩略图缓存（资产面板、材质面板共用） | [editor/materials](../90-editor/materials.md) | materials |
| `panels/HistoryPanel.*` | 撤销/重做历史列表（与 `CommandStack` 同源） | [editor/commands](../90-editor/commands.md) | commands |
| `panels/CliReferencePanel.*` | 「帮助 → 命令行选项」面板，渲染 `CliCatalog` | [cli-reference](../50-validation/cli-reference.md) | cli-reference |

配套的引擎侧改动（改这些要同时看编辑器文档）：

| 源文件 | 改动 | 必读文档 |
|---|---|---|
| `src/Core/FrameInfo.h` | `onBuildEditorUI` / `isEditorMode` 两个回调 | [editor/architecture](../90-editor/architecture.md) |
| `src/Core/ImGuiSystem.cpp` | 编辑器模式下跳过内置面板；`io.IniFilename` 指向 `config/imgui.ini` | [editor/panels](../90-editor/panels.md) |
| `src/Scene/SceneDescription.h` | 纯数据场景描述（序列化边界） | [editor/serialization](../90-editor/serialization.md) |
| `src/Scene/Scene.cpp` `captureDescription/buildFromDescription` | registry <-> 描述 | [editor/serialization](../90-editor/serialization.md) |
| `src/Render/UiCompositePass.*` | 编辑器模式最后一步：只画 ImGui 到交换链；交换链重建后必须 `setImGuiSystem(new)` | [editor/viewport](../90-editor/viewport.md)、[imgui](../30-systems/imgui.md) |
| `src/Render/PresentPass.*` | 输出目标二选一（视口纹理 / 交换链）；重建后同样更新 `ImGuiSystem*` | [editor/viewport](../90-editor/viewport.md)、[imgui](../30-systems/imgui.md) |
| `src/Core/ImGuiSystem.cpp` 描述符池 | 容量 64，供 `AddTexture` 注册视口纹理 | [editor/viewport](../90-editor/viewport.md) |
| `src/Scene/Components.h` `NameComponent` | 实体名（层级面板 + 序列化） | [scene-ecs](../30-systems/scene-ecs.md)、[editor/serialization](../90-editor/serialization.md) |


## 10. 渲染效果 / 优化 → RTR4-KB

本表只回答“书上哪一章能回答”；项目实现仍以对应 pipeline / systems 文档为准。

| 要做的事 | 书上先查 |
|---|---|
| 阴影质量 / 软阴影 / 级联 / 漏光 | [第7章 阴影](../RTR4-KB/07-shadows/README.md) · [shadow](../20-pipeline/shadow.md) |
| PBR 材质 / BRDF / GGX / 能量守恒 | [第9章 PBR](../RTR4-KB/09-pbr/README.md) |
| IBL / 环境光 / SH / 面光源 | [第10章 局部光照](../RTR4-KB/10-local-illum/README.md) · [ibl](../20-pipeline/ibl.md) |
| AO / GI / SSR | [第11章 全局光照](../RTR4-KB/11-global-illum/README.md) |
| Bloom / DoF / 运动模糊 / TAA | [第12章 图像空间](../RTR4-KB/12-image-space/README.md) · [pass-order](../20-pipeline/pass-order.md) |
| 雾 / 云 / 体积 / 半透明 / SSS | [第14章 体积](../RTR4-KB/14-volumetric/README.md) |
| 延迟 / 分块 / 聚类着色 | [第20章 高效着色](../RTR4-KB/20-efficient-shading/README.md) |
| 剔除 / LOD / 大场景 | [第19章 加速](../RTR4-KB/19-acceleration/README.md) |
| 带宽 / 占用率 / TBDR / 光追硬件 | [第23章 图形硬件](../RTR4-KB/23-hardware/README.md) |
| 射线 / 包围体 / 拾取 | [第22章 相交](../RTR4-KB/22-intersection/README.md) |
| 光线追踪 / 降噪 | [第26章 实时 RT](../RTR4-KB/26-raytracing/README.md) |
| 术语 / 公式对不上 | [REF-terms](../RTR4-KB/REF-terms.md) · [REF-formulas](../RTR4-KB/REF-formulas.md) |

完整任务映射见 [RTR4 MAP-task](../RTR4-KB/MAP-task.md)。

## 11. 新会话最短路径

1. 读根 [`README.md`](../../README.md)（201 行）——知道项目是什么、怎么跑。
2. 读 [`reading-paths.md`](reading-paths.md)，按任务选 1~3 篇。
3. 只读选中那几篇的 front-matter + 正文，不要去读整个 `docs/`。

**不要**在没有具体任务时通读 `10-architecture/` 全部文档——那是 4,100+ 行，
只有做架构级改动时才需要。
