---
id: status/tech-debt
title: 当前技术债
type: status
scope: 空
read-when: 决定下一步做什么之前
size: ~150 行
updated: 2026-12-15
---

# 当前技术债

## 1. 已关闭（TD-01 ~ TD-31）

> 编号在 2026-11 前出现过重号，已就地拆分：arena 槽位那条由 TD-24 改为 **TD-30**（TD-24 保留给"异步地形创建"，[terrain](../30-systems/terrain.md) 与 [test-matrix](../50-validation/test-matrix.md) 引用的都是它）；离屏视口那条由 TD-09 改为 **TD-31**（TD-09 保留给 `EngineConfig` 版本迁移）。

| ID | 问题 | 影响 | 修法要点 | 证据 / 回归 |
|---|---|---|---|---|
| TD-01 | 依赖与验证脚本不可复现 | — | `SetupDependencies.ps1` 固定 8 个版本 + `Validate.ps1` 一条命令 | — |
| TD-02 | 跨队列 producer-consumer 缺失 | — | `crossQueue` CONCURRENT + 单向依赖推导 + `--cross-queue-test` | — |
| TD-03 | 窗口缩放 / swapchain 重建缺失 | — | 帧边界原地重建 + RenderGraph 原位 resize + `--resize-test` | — |
| TD-04 | 材质槽位归还用 `vkDeviceWaitIdle` | — | graphics timeline 延迟回收 + `UPDATE_AFTER_BIND` + `--material-stress` | — |
| TD-05 | 语义校验只到整张图 | — | `SubresourceRange` / `BufferRange` 独立跟踪 + 正反例 | — |
| TD-06 | Bloom 关闭仍有 7 个全屏 pass | — | 真跳过 + PresentPass 双布局 + `present_no_bloom.frag` | — |
| TD-07 | ComputeProbe 固定开销 | — | 默认关闭，`--compute-test` 显式启用 | — |
| TD-08 | 遗留代码 / 废弃 shader | — | 删除 + `Validate.ps1` dead-file guard | — |
| TD-09 | `EngineConfig` 无版本迁移 | — | v0->v1->v2 + 备份 + 损坏保护 + `--config-test` | — |
| TD-10 | RenderGraph 同步语义缺口 | — | `LOAD` 补读访问位 + `imageAvailable` 等 `ALL_COMMANDS` | — |
| TD-11 | 地形 GPU mesh 同步 submit + fence wait | — | 4 槽异步 submit/poll + worker picking mirror；257² 主线程 poll 约 1ms | — |
| TD-12 | 组件 public 字段可直写 + 生产销毁入口不一致 + 无区域索引 | — | 字段私有/getter/setPose；XZ region bucket；clearEntities/相机复用走 Scene::destroyEntity | — |
| TD-13 | `RenderGraph::setPassEnabled` 帧间失效（`passes` 每帧重建） | — | `PassSwitchboard` 记住规则 + 注册时重放 + 前缀匹配 + 未命中诊断 + 纯逻辑自检 | — |
| TD-14 | `Pass::writeDepth` 静默把 `depth==0 && stencil==0` 改写成 `{1.0, 0}` | — | 清屏值由调用方显式给出；删掉隐式改写，GeometryPass 本来就显式传 1.0 | — |
| TD-15 | GPU 批每子网格一条间接命令、无全局合并缓冲（原未关闭第 14 条） | — | 合并顶点/索引缓冲 + 单 range/单 counter + 一次 `vkCmdDrawIndexedIndirectCount`；索引不重写，用 `vertexOffset` 施加 `baseVertex` | — |
| TD-16 | GPU 批每组一条命令（instanceCount 恒为 1）+ 无材质排序 + 无遮挡剔除 + 包围盒缓存以裸指针为键 | — | 分组键改为 `(模型, 子网格)` 实现实例化；组按 materialSlot 排序；缓存改用 `Model::getGeometryId()` 并按 600 帧/64 条淘汰；组级遮挡剔除曾用 Hi-Z 金字塔，已于 2026-12-01 整条删除（决策 109，零消费者）；2026-12-15 簇级 HZB 复辟并接到 meshlet 剔除（决策 224） | — |
| TD-17 | GPU 批只有逐模型提交路径、没有屏幕空间误差剔除、粒子/体素无入口 | — | 删掉非合并模式逐模型 bind，合并缓冲成为唯一 GPU 提交路径（`useGpuPath()` 要求 `mergedActive`）；`FrameData` 加 `vec4 screen` 做 SSE 剔除；新增 `ExternalInstance` 与 `setExternalInstances()`，外部实例与 ECS 实例共用分组/合并缓冲/同一条 indirect 命令 | — |
| TD-18 | 地形每个 chunk 一份独立 Model，渲染时逐 chunk `bind` + 逐 chunk `drawIndexedIndirectCount` | 合并贛图与十几次提交，半径 3 就是 49 次绑定 | `TerrainMeshArena`（96 槽，每槽 4096 顶点 / 20480 索引）+ set 3 的 chunk 实例表（64 行 x 224B，复用 `InstanceRecord` 布局），间接命令写 `firstIndex = 子网格基址 + arena 索引基址`、`vertexOffset = arena 顶点基址`、`firstInstance = 实体槽号`；清空 2048 条命令区后只发一条 `vkCmdDrawIndexedIndirect`。实测 `--streaming-world 2` 的 `draw calls 13` 降到 2，两路截图逐像素一致（`max diff = 0`）；任一 chunk adopt 失败则整帧回退到逐 chunk 路径 | — |
| TD-19 | 世界坐标全程是 `float`，相机走远后矩阵/深度抖动；流送世界没有原点概念 | 万米量级地形与阴影都会糊 | 局部坐标 + `Scene::worldOrigin`（double）的浮动原点：超阈值时吸到整块 chunk、平移所有 Transform 与相机平滑状态、重排 chunk 索引与 key 表；地形噪声锚点保持绝对。实测 600 帧 13 次 rebase、chunk 数稳定 35 | — |
| TD-20 | 流送半径上限 8、地形 GPU 选择 64 槽 / 命令区 4096 / arena 96 槽，半径超过 3 就开始回退 CPU 路径；单帧生成无预算 | — | 扩容到半径 12（625 块）：选择 384 槽、命令区 12288、arena 384 槽（2048 顶点 / 12288 索引，约 51 MB），并加每帧 `maxUpdateMs` 预算（默认 2 ms，`--streaming-budget`） | 实测半径 8 = 289 块全量落地、draw calls 2；预算 0.2 ms 时 budgetHits 明显非零 |
| TD-21 | 地形每 chunk 保留全分辨率 CPU picking mirror（33x33 约 38 KB，257x257 约 1.3 MB），由 `std::async` 生成 | — | 取消 mirror：`Scene::raycastTerrain()` 改走 `HeightField` 沿射线步进 + 二分；`TerrainGpuMeshBuilder` 不再调 `buildPickingMirror()`；GPU/同步/流送三条路径都传空 picking 数组 | sculpt / character controller / 编辑器 streamed terrain 自检 picking=OK |
| TD-22 | 浮动原点只在运行时生效，`EngineConfig::save()` 直接写局部坐标 | — | 存档写绝对坐标（局部 + `worldOrigin`），`loadConfig()` 落 Transform 时再减去当前原点；顺带把 `saveToFile()` 打开失败的 `errno`/`strerror` 带进错误串 | 飞行 + rebase 后退出，`config/engine.json` 不再出现 ±chunk 整数倍偏移 |
| TD-23 | 地形每个 chunk 各持一个 `Model` 与自己的 device-local VBO/IBO，生成时各拷贝一次、渲染时逐 chunk 绑定 | 半径 12 的 625 块就是 625 份缓冲对象 + 625 次 bind；与「每 chunk 固定开销」的无限世界目标冲突 | 把 arena 所有权移到 `Scene`（`getTerrainMeshArena()`），网格一落地就 `acquire()` + `copyInto()` + `Model::releaseGpuBuffers()`，Model 只留子网格/包围盒/UV 元数据；实体销毁时归还槽位；抢不到槽位的 chunk 保留自己的 buffer 走旧路径 | — |
| TD-24 | 地形创建同步阻塞整帧（257² 默认档 Debug 实测 105.9 ms） | — | `Scene::createTerrainEntityAsync`：实体当帧建好并置 `generating`，高度场/网格交给已有的 `requestRegenerateTerrain` 后台管线；`CreateTerrainCommand(deferBuild)` 让撤销重做也走异步；主线程提交 0.28 ms（~375×）；自检 `[Scene] async terrain create selfTest PASS` | — |
| TD-25 | 体素世界不进场景 JSON（`captureDescription()` 只序列化地形与普通实体，`buildFromDescription()` 的 `clearEntities()` 会连 chunk 一起清掉） | — | 存 `seed/radiusChunks/baseY` + 每 chunk 的改动差分区（`[x,y,z,block]` 四元组），载入时重建后逐格回放；场景版本 2，老文件缺 `voxelWorlds` 按空处理 | 挖一格 `captureDescription()` 恰好一条 Air 记录、放回清零；`SceneSerializer::roundTrip` 逐字段一致 |
| TD-26 | 体素透明方块（`Glass`/`Leaves`，`opaque = false`）没有逐面排序，依赖实体顺序与深度测试，玻璃叠放观感不稳定 | — | `voxel::buildGlassMesh()` 逐面拆出玻璃（只画邻格为空气的面），`buildMesh` 跳过玻璃；新增 `GlassPass`（Lighting 后、Bloom 前，LOAD HDR/深度、`depthWrite = FALSE`、`LESS_OR_EQUAL`、`SRC_ALPHA/ONE_MINUS_SRC_ALPHA`），CPU 按面质心远→近排序后一次 `vkCmdDrawIndexed`；glass-only chunk 只分配材质槽、不需要 Model | `[Glass] sorted=879 drawcalls=1`、telemetry draw calls +1 / desc binds +1、`[Validation] errors=0 warnings=0`；`f3-voxel-glass` 回归 |
| TD-27 | 体素 chunk 每块一份独立 `Model`（`Scene::createVoxelWorld`），渲染时逐块 bind | — | `Scene::applyVoxelChunkMesh()` 先建临时 `Model` 上传，再 `TerrainMeshArena::acquire/copyInto` 并 `releaseGpuBuffers()`，切片写进 `VoxelChunkComponent`；重建前归还旧切片。`GeometrySystem` 预扫描可见 chunk，填 224B 实例表与 `VkDrawIndexedIndirectCommand`，整批一条 `vkCmdDrawIndexedIndirect`；材质槽池 256→1024 | 半径 12：`chunks=625 arena=625 vertices=725888 indices=1088832`，可见 535 块 `commands=535`，`[Validation] errors=0 warnings=0`；`f3-voxel-arena-625` |
| TD-28 | 渲染功能硬编码在 RenderSettingsPanel/EngineSettings，不能随场景保存或开关，且与组件 UI 形成两套入口 | — | 11 个 `scene.*` 场景组件（scope=Scene）+ 隐藏设置实体 + `syncSceneSettings` 写回 EngineSettings；Render 面板只保留 engine.json 默认值与 GPU 批调试 | Inspector 无选中可添加/启用/调参/移除；场景组件随 v4 `sceneComponents` 存读；`[Scene] ECS component selfTest` 断言 27 描述符与 sync |
| TD-29 | 粒子没有生产方，只有 `ExternalInstance` 数据入口 | — | 实体级 `ParticleEmitterComponent`（16 属性，默认 512/属性上限 4096）+ CPU 发射/模拟系统（Particle 200）+ 独立 `ParticlePass`（Water 后、TAA 前，前向混合 HDR、`depthWrite = FALSE`、按相机距离排序）；不占用 `ExternalInstance` 与 merged buffer | `--particle-demo` 240 帧 `alive=376`、`drawcalls=1`、验证层 0/0；`f6-particles` 回归 |
| TD-30 | arena 按固定槽位（2048 顶点 / 12288 索引）切分，chunk 实际只用约 1620 / 8544，浪费近三成 | 空槽里的剩余空间无法复用；半径 12 的 625 块需要 384 槽 × 136 KB ≈ 51 MB，而实际几何约 36 MB | 改成按实际尺寸的首次适配 + 空闲区间合并（bump allocator）：顶点 1.1M / 索引 5.9M 两块大缓冲，`Slice` 记录 base + count，`release()` 前后合并；实测半径 2 的 25 块只用 25 次分配，飞行 600 帧 `arenaAllocs` 在 305~323 之间回落 | — |
| TD-32 | 场景 JSON 的自定义材质名与 `baseColorFactor` / `metallicFactor` 不参与渲染（原 §2 #27） | — | 根因不是着色器：`FirstApp::initMaterials()` 末尾无条件把「子网格无材质槽位」的实体（全部 OBJ 模型）换成 hero 头盔材质并重写 `materialSetIndex`，冲掉 `SceneDescription` 已按 JSON 建好的材质；改为 `if (materialComp.material && !isPlaceholderMaterial(*materialComp.material)) continue;`（配套 `src/Core/Material.h` 的 `isPlaceholderMaterial`） | 决策 167：`[MaterialDump] RedProbe slot=0 name=M_RedProbe`，探针红像素 0 → 2709；showcase 六球变成可区分材质 |
| TD-35 | 云不写深度，神光与日盘吃不到云遮挡（A18 的「太阳在云后 ≥30%」做不到） | — | 云影覆盖度下沉到消费方：`r.cloud.shadow.occlusion` 只关 `GodRayPass` / `SunFlarePass`，不再连带清零地面云影；两处哑元绑定 + 两处 VUID 见决策 179；**射程**：`cloudShadowWorldSize` 1024 → 8192 m —— 旧值下半边长只有 512 m，太阳仰角低于约 5° 时视线与云层中线的交点必然落在覆盖范围外，遮挡恒为 0（那正是神光最该出现的时刻），见决策 209 | 决策 179 / 209；**决策 232 起** `SunFlarePass` 改读 `hdrScene` 撒散景、不再乘云影，日盘在 `lighting.frag` 天空分支同样不吃云影（云片按 alpha 盖住它），云影的下沉消费方只剩 `GodRayPass` 与 `lighting.frag`；金标 `p7-cloud-sun-occlusion`（默认值改回 1024 → `FAIL mean 1.9770`），2.7 km 交点实测 drop 30–40% |
| TD-36 | 无头截图对面数/可见性依赖较重的模板全黑：`terrain.scene.json`、`water.scene.json` 用自带相机跑 `--screenshot` 输出 mean≈0.1（空白/展示/室内正常出图） | B8 缩略图只有三张真图；模板"打开即出图"这条判据在无头侧无法自证 | **定位完成（决策 207）**：黑 = 没有 skybox 实体时`shaders/lighting.frag` 的天空直通写 G-Buffer `albedo`（恒 0）；缩略图脚本改开 `r.atmosphere.enabled=1` 后背景从 0 → 22（地形/水面），另外三张 99/145/81。"缩略图里有内容"仍未解决 → TD-40 | 决策 207 |
| TD-40 | 模板里的地形/水面在**无头截图路径下根本没进画面**：`terrain.scene.json` 无论机位是 `(0,8,-60)/(0,6,-14)/(0,4,-8)/(0,12,-26)`（俯角 5°~20°），出图都是 std≈0 的纯色（黑 0.00 / 大气 22.3）；`water.scene.json` 同理（0.09 / 24.0） | 模板"打开即出图"的判据仍是空话，缩略图看不出地形与海面 | 待查 Terrain/Water 在 `--hidden --selftest` 下的可见性：日志有 `[Terrain] GPU selection ready | entities=1024`，地形模板 1024 个实体；模板机位已改为 `terrain (0,12,-40,-10,0)` / `water (0,5,30,-7,180)` | 决策 207 |

> TD-28 证据：`[Scene] ECS component selfTest PASS | components=27 | systems=8` 覆盖 scope 约束、settings 同步、capture/clear/reset；编辑器自检覆盖 v4 存读往返；全套 77 项 ALL PASS，日志 `build/validation/20261110-140504`；DocCheck PASS（documents=68 lines=12275）。
## 1.1 M1 迁移改造（2026-11-13 ~ 11-17）

不另开编号，集中记一笔改造期间**关掉**与**新开**的条目，避免和 TD-01~TD-29 混在一起。
逐项状态见 [source-migration-plan](../80-roadmap/source-migration-plan.md)。

已关闭：

- tech-debt #2（glTF 层级被烘焙）：M1-B1，`4feb575`。
- tech-debt #4（JobSystem 无 work stealing / 依赖图 / 取消）：M1-C2，`ab1cda3`；偶发挂死
  由 `d0fa6c8` 修掉。
- tech-debt #10（地形雕刻不写场景）：手动地形已解决，M1-B4，`9d2c46d`；流送 chunk 仍丢，
  拆成下面的 B4b。

仍然开放：

- **B4b 流送 chunk 雕刻落盘**：`sculptEdits` 只服务手动地形，流送 chunk 的雕刻仍不落盘。
- **C2 收尾**：`CancelToken` 目前只在 `src/Core/JobSystem.{h,cpp}` 内部存在；地形/体素仍各用自己的 `cancelRequested`。JobSystem 自身的 work stealing / 依赖图 / 取消已随 M1-C2 落地，本项剩下的只是"消费端接线"。
- **A1 / A3 已接线，2026-11-27 核销**：`EntityHandle` 已在 `Scene` 与编辑器使用（`EditorState::pendingTerrainBuild` / `voxelWorld` / `runtimeCharacter`、`EditorContext`、`Gizmo`）；`Scene::traceRay()` 实现于 `src/Scene/Scene.cpp:5979`，消费方是 `ViewportPanel` 的点选与 `EditorLayer::selfTestWithScene`。原文"生产代码 0 处使用 / 未写"已过期。
- **D4 转为决策**：不接 specialization constants，`src/RHI/Pipeline.cpp:105` 与 `:113` 显式 `pSpecializationInfo = nullptr`，理由见决策 85（[decisions](../10-architecture/decisions.md)）。
- **D5 就地改写**：地形 LOD 已有 GPU 选层（`shaders/terrain_lod.comp` + `GeometrySystemGpu.cpp` 的 CPU↔GPU parity 校验），剩余真实边界是"模型没有 LOD 链"，见 §2 第 14 条。

## 2. 未关闭（按"何时必须处理"排序）

| # | 内容 | 影响 | 触发条件 |
|---|---|---|---|
| 1 | 跨队列资源走 `CONCURRENT` sharing，未实现 EXCLUSIVE ownership transfer（**已评估：决策 28 判定本结构下不做，保留作记录**） | 不是最优路径（已验证层确认无法在单提交结构内配对 release） | 若将来改成多提交/多队列并行再评估 |
| 2 | glTF 内部节点层级被烘焙掉 | 局部动态物体不可动 | 资产管线升级时 |
| 3 | bindless `normalMaps` 绑了没采样 | 每材质白占 1/4 描述符 | 启用切线空间法线贴图时 |
| 4 | JobSystem 的 work stealing / 依赖图 / `CancelToken` 只存在于 JobSystem 内部，消费端（地形/体素）仍各用 `cancelRequested` | 取消语义分裂成两套，排查"为什么没停"要读两处 | 地形/体素按 profile 需求把 `cancelRequested` 换成 `CancelToken` |
| 5 | 自检开关只覆盖 bloom / ssao | 新 Pass 的可关闭分支是验证盲区 | 加新 Pass 时照 [pitfalls](../60-debug-profiling/pitfalls.md) 坑 14 做 |
| 6 | 长时间运行未验证（回归都在 120 帧内） | 可能存在缓慢泄漏 | 做"长时运行"需求前 |
| 7 | `LightingPass` 兼任"导入交换链" | 职责不对称 | 清理窗口期 |
| 8 | 地形 LOD 全部预生成并常驻显存；B-04 只把单 chunk 顶点/索引组装迁到 GPU（流送 chunk 均为 1×1，仍走 GPU mesh；仅单实体 chunkGrid>1 回退 CPU builder） | 大世界显存仍随层级线性增长；GPU mesh 尚未覆盖多 chunk/流送合批 | 大世界/多 chunk GPU 合批时 |
| 9 | 流送 chunk 的 Model 已只剩元数据（F2-f），但选择/撤销仍以 manager 为单位；GPU selection 已按 entity 输出 indirect count，B-07 笔刷可局部重建单个 chunk | chunk 数量增加后 model bind/上传开销上升；chunk 编辑撤销粒度不足 | 多 chunk 编辑/撤销需求时 |
| 10 | ~~地形雕刻只改运行期 HeightField/Model，不写场景 JSON；CharacterControllerComponent 已序列化但 Play 快照不保存雕刻~~ **已关闭（决策 218，2026-12-14）**：`SceneDescription` 新增 `terrainPaint`（下标→权重），与 `terrainSculpt` 分键写盘；`captureDescription` / `buildFromDescription` 双向搬运并逐条校验，Play 停止的重建也走同一条判据。`--scene-json-selftest` 与夹具 `--scene-roundtrip-check` 进 PreCommit（steps=29 passed=29）。仍开放的是流送 chunk 的雕刻（见 #9 后续行） | 保存重载/Play 停止不再丢雕刻与材质笔刷 | 已关闭 |
| 11 | 地形材质最多 4 个 Set2 set，但渲染按实体顺序遇到变化即重绑，未按材质集排序/合批 | 交替材质会增加 descriptor switch，材质集切换次数不设上限 | 多材质 chunk profiling 时 |
| 12 | 合并缓冲的源数据要 CPU 侧完整顶点/索引副本（`Model::cpuVertices/cpuIndices`），Sponza 约 11MB；地形模型不留 | CPU 内存随可批模型总量线性增长 | 资产规模上去、或改走 GPU 回读重建时 |
| 13 | 外部实例与 ECS 实体共用 `(模型, 子网格)` 分组，同一子网格上不同材质的外部实例会归到同一组、只用第一条记录的材质槽 | 外部实例若同一网格多材质会串色 | 外部实例生产方接入前（当前粒子走独立 Pass，体素走专用 arena） |
| 14 | 模型没有 LOD 链（地形 LOD 已有 GPU 选层与交叉淡化，见 [terrain](../30-systems/terrain.md)） | 模型顶点量上来后只能整组剔除，不能按距离换级 | F4 资产管线产出 LOD 之后 |
| 16 | arena 是两块大缓冲（F2-h 起按流送环尺寸算，半径 24 约 171 MB + 82 MB），不能增长；单块超过剩余容量时该 chunk 退回自有 buffer | 显存随半径平方增长，半径 32 就要 ~400 MB | 需要更大世界时改成分页/多块 arena |
| 17 | 性能结论只有 Release 构建才算数：同一 2401 对象场景 `updateVisibility` 在 Debug 2.08 ms、Release 61 µs（`SpatialIndex::query` 时代差距约 100 倍） | 用 Debug 数字做容量决策会得出完全错误的瓶颈结论（「半径 24 只有 17 FPS」就是这么来的） | 所有性能验收都在 Release 跑（`--update-profile` 分段计时），Debug 只保证功能与验证层 0；文档里的 FPS 一律标注构建类型 |
| 18 | 地形噪声锚点是 `float` 绝对值，1e6 量级量化步长约 0.06 | 极远处地形细节变粗（相邻 chunk 同网格，不会裂缝） | 噪声改 double 或分块重锚定时 |
| 21 | 体素网格化每块一个 job，提交阶段一次建 625 个实体（Release 7.9 ms，Debug 70.7 ms），没有总预算/取消 | 大半径首帧仍有可感停顿 | 体素预算（V-02） |
| 22 | 体素没有 LOD，远距离仍全密网格 | 半径 12 的 triangles 27.6 万，随半径平方增长 | 体素 LOD（V-03） |
| 23 | 体素世界半径上限 12（`Scene::kMaxVoxelRadius`），没有分页/流送 | 无法做更大世界 | 体素分页（V-05） |
| 24 | ~~`r.p7.volumeFollow` 开启后永不重烘~~ **已关闭（决策 212，2026-12-14）**：四个叠加成因（`createResources()` 无条件烘原点体积、启动帧相机在原点探不到几何、探针半径只有 `radius*1.5`、收集失败静默退回装配体）全部修掉，并加了防抖动中心判断。改后三个机位中心随相机走（`(9.00,5.59,6.00)` / `(-15.03,5.64,4.26)` / 远处机位退到场景质心）、`--camera-pan 20 --selftest 240` 下 `bakes=1 recentered=0`、关跟随仍按原点烘装配体、全量 78/78 PASS | — | — |
| 25 | ~~[UE 借鉴改造总纲](../80-roadmap/ue-borrowing-plan.md) 的三处账面漂移~~ **已关闭（2026-12-14）**：(a) §0.4 开头一句话改为「P0~P8 全部落地，P2 仍留一处未结案」；(b) §3 P7 状态行重写为已完成并把被切断的「目标」句子接回；(c) §5.2 验收表 P7 行实测列换成十步的真实读数（距离体积 15/15、GPU 对账 0.132/0.47%、移窗 1.22 ms、随机灯 -38% 等）。另把 §0.4 进度总表的 P7 汇总行同步到「十步全部落地」 | — | — |
| 26 | ~~可见度切片调试图开启时，进程收尾必崩（退出码 `0xC0000005`，崩溃点在 `[PipelineCache] 已保存` 之后；关掉 `r.p7.visibilitySlice` 则正常）~~ **已关闭（决策 171）**：根因是 `SkyOcclusionDebugExtension` 析构漏了 `gpuField.release()`，`DistanceFieldGpu` 在设备销毁后析构会 `vmaDestroyBuffer` → 退出码 `0xC0000005`；补上后四条 p7 金标全部转正，全量 `cases=26 passed=26 failed=0` | — | — |
| 28 | ~~`scene.water.enabled=false` 对水面 pass 完全无效~~ **已关闭（决策 170）**：场景组件现在是渲染设置的唯一权威，关水/关云/关雾都真正生效 | — | — |
| 29 | ~~线框档只覆盖 `GeometrySystem` 的 5 条管线：`MeshletRenderPath` 的手写管线仍是 `VK_POLYGON_MODE_FILL`，`CloudPass` 也不在 eligible 里（云仍是实体）。~~ **已关闭（决策 219，2026-12-15）**：`MeshletRenderPath::recreatePipelines(bool wireframe, std::string& error)` 由 `GeometrySystem::recreatePipelines()` 同一轮调用；`CloudPass::addToGraph` 在 `r.render.wireframeView` 下直接 `active=false`（云影保留）。切档缓存重建（决策 169）与面板「重建管线」按钮（`RenderSettingsPanel`）早已在，本次把缺的两环补齐。 | — | — |
| 30 | p6 五条 meshlet 金标因材质修复而变平：`build-ninja\golden-assets\p6-2m.scene.json` 自己写的 `baseColorFactor [0.62,0.64,0.68,1] / roughness 0.92` 现在真的生效了（以前被 hero 头盔材质覆盖），画面从贴图细节变成平坦灰面 | 平坦材质减弱了这几条金标对 meshlet 接缝 / LOD 跳变（`hole_like` 判据）的检出能力 | 给该 golden 场景补法线贴图或更细的材质参数时一并处理（决策 167 已重基线，判据不变；**#30 已于 2026-12-07 关闭**：决策 168 已给该场景补 UV + `normalMap` + `albedoMap`，PNG 体积 641 KB → 2.3 MB，接缝与纹理细节恢复） |
| 31 | `resources/Texture/normal.jpg` 几乎是纯平面法线（三通道均值 (127.9, 127.8, 255.5)、std≈1.2），加上它几乎看不出表面起伏；p6 的接缝细节实际主要靠 `albedo.jpg`（std≈11~23）补足 | 法线贴图链路虽然已接通（决策 168），但素材本身提供不了高频法线细节，接缝/LOD 跳变类判据仍偏弱 | 需要真实法线细节时换素材或用脚本程序化生成法线图（同时要评估对 p5/p8/p9 金标的影响） |
| 32 | ~~统计面板的 `frame.fps` / `frame.cpuMs` 与编辑器状态栏不同源~~ **已关闭（决策 216，2026-12-14）**：新增 `src/Core/FrameTiming.{h,cpp}` 的 `frametiming::current()`，状态栏 / 面板头部 / 自检读同一份注册表 EMA；注册表关闭时回退 ImGui 帧率。原行里"`--update-profile` 无消费点"是误记 —— 消费点在 `src/Scene/SceneTerrain.cpp:1431`，该参数一直有效 | 面板与状态栏最多差一个刷新周期（250 ms），读数不再分叉 | — |
| 33 | ~~材质预览球（B16）只用 baseColor / metallic / roughness 三个标量，不采样 albedoMap / normalMap / metallicRoughnessMap；且预览由 MaterialPanel 在选中实体后触发，--screenshot 自动化路径选不中实体~~ **已关闭（决策 222，2026-12-15）**：预览球采样三张贴图（球面等距 UV；albedo 乘性 + sRGB→线性、metalRough 按 glTF 的 G/B 口径、normal 用切向基扰动），`Key` 加三条贴图路径（换图即重算），并补早退 CLI `--material-preview-dump <out.png>`（纯 CPU 出图，补上自动化盲区）；自检加五条贴图判据，白 albedo 与无贴图逐像素一致（`whiteMaxDiff=0`） | — | — |
| 34 | ~~任务书 B22 写的是「缩略图离屏渲染缓存到 `.cache/thumbs`」，实际实现是**文字按钮网格**（无缩略图）；收藏文件路径用 `std::filesystem::current_path()` 拼 `config/asset-favorites.json`，编辑器从别的工作目录启动会写到另一处；判据从「100 个资产滚动 ≥ 60 FPS」改成「1000 瓦片布局计算可忽略」 | 资产浏览器能按网格浏览与收藏，但看不出模型长什么样；收藏可能「看起来丢了」；原判据在 8 个模型的仓库里无法执行 | 做真缩略图需要一个离屏渲染 + 磁盘缓存（`PreviewSphere` 已有离屏纹理通路可复用）；等 B16 的离屏管线抽成通用工具后一起做（决策 175 记）**已关闭（决策 213，2026-12-14）**：`AssetThumbnailCache` 真渲染 OBJ/glTF/图片并缓存到 `.cache/thumbs`（轮廓覆盖率 12.7197%、100 瓦片每帧 0.41 ms），收藏路径改仓库根；~~
| 35 | ~~屏幕空间神光（A18）不吃云遮挡：`shaders/godray.frag` 只读 G-Buffer 深度判断「采样点是不是天空」，而云层是不写深度的全屏 raymarch（`shaders/cloud.frag`），所以太阳钻进云里时光路不会自动变弱~~ **已关闭（决策 209，2026-12-14）**：云遮挡本身在决策 179 就接进了 `GodRayPass` / `SunFlarePass`；真缺陷是**射程** —— `cloudShadowWorldSize` 默认 1024 m（半边长 512 m），太阳仰角低于约 5° 时「相机 → 太阳」视线与云层中线的交点落在图外，`CloudPass::ShadowMappingOf` 于是把覆盖度当 1.0（等于没云） | 云景（A27/A20）配低太阳角度时，「太阳在云后亮度下降 ≥ 30%」等于永远做不到，而低角度正是神光最该出现的时刻 | 默认 1024 → 8192 m（半边长 4096 m，覆盖 3° 以上的交点；纹素 16 m，512² 图尺寸与采样成本不变）；`config/engine.json` 里旧引擎保存的 `engineSettings.clouds.shadowWorldSize` 会覆盖默认值，需删掉该键或改成 8192 | 决策 209；探针 `tools/scenes/probe/p7-cloud-sun-occlusion.scene.json`（云 base 600、相机 y=80、太阳 12° → 交点 2.7 km）实测 drop 30.2 / 35.9 / 40.3%（r=8/16/32，`strength=1.0`）；金标 `p7-cloud-sun-occlusion` 在默认值改回 1024 时 `FAIL mean 1.9770` |
| 36 | ~~「天空」判定用固定常数 `kSkyDepth = 0.9999`~~ **已关闭（2026-12-14）**：`shaders/godray.frag:78` 与 `shaders/sunflare.frag` 现为 `const float kSkyDepth = 1.0 - 1e-6;`（决策 206；24 位深度在 1.0 处 ulp ≈ 1.2e-7，等价于「这个像素从没被几何写过」）| 远山/大地形被误判成天空的问题不再存在 | 回归靶子由 TD-41 补齐：`p7-far-geometry` 金标在旧常数下 FAIL `mean 26.50`、新常数下 PASS（抖动 `mean 0.0112`）| 决策 206 |

| 37 | ~~headless 截图里 `--scene` 探针场景（`p6-2m`、`m136-b-sphere1000`）的 G-buffer 法线恒为 0，`shaders/lighting.frag` 的 `if (length(N) < 0.1)` 吃掉全部几何像素，Lit 主路径从未执行~~ **已关闭（2026-12-08，撤销）：是误诊。** ① `p6-2m` 的 G-Buffer 法线一直是好的 —— 同机位 `--set r.debug.view=3` 有 4 万多种颜色，Lit 主路径正常跑（把早退分支改成洋红后，只有天空像素变洋红）。② `m136-b-sphere1000` 的帧确实全空，但原因不是法线写坏，而是**这个探针场景里根本没有几何进 G-Buffer**：它只有一个 `scale = [1000,1000,1000]` 的球，相机默认在 `(-4.65, 5.21, 0.05)`（半径 1000 的球心附近）→ 背面剔除后一个像素都画不出来；把同一个球的 `scale` 改成 1、相机放到 `(0,0,6)`，法线视图立刻有 884 种颜色。③ 当时被误读的「几何被吃掉」其实是天空像素走早退：`p9-showcase` 上早退占比 46.21%，与法线视图全黑像素占比 46.21% 完全相等 —— 早退就是天空/无 G-Buffer 像素的正常出口，把它的 albedo 输出当成「法线丢了」。原判据作废：`--scene` 探针要验证 Lit 效果前，先看 depth / normals 视图是不是单色（单色 = 场景里没有东西进 G-Buffer，见 troubleshooting §4.10）。未坐实的尾巴：`scale=1000` 的球在 900 / 3000 机位也不进 G-Buffer（900 仍在球内；3000 是否被远平面裁掉没逐一查），暂按「该探针场景本身无效」处理，没有单独立项 | — | — |

| 38 | ~~水下折射算术已在 present 里（Snell 弯折 + 全内反射 + 波面法线，决策 217），但**从水下看不到水上世界**：水面 pass 从下方是不透明深色，天空像素的 `worldPosTex` 为 0，折射分支命中率 0%，金标无可验证像素（2026-12-14 实测）~~ **已关闭（决策 220，2026-12-15）**：`shaders/water.frag` 加水下 Snell 分支（eta 1.333、48.6 度半角、`alpha = 1 - (1 - R) * exp(-path * 0.055)`），`present.frag` / `present_no_bloom.frag` 的 `ApplyUnderwater` 对 `dot(P, P) < 1e-8` 的天空像素用 `inverse(projectionView)` 补 10 km 远点 | 潜水机位抬头看岸边/天空时水上几何被水面挡住，`r.water.refract` on/off 逐像素相同 | 已修 | 决策 220；`--water-refract-selftest` 第 6 条 `snell=`；探针 `tools/scenes/probe/td38-underwater.scene.json` + 金标 `p9-underwater-snell-on/off`（on/off `mean_abs=9.2222 over8=33.516%`） |
| 39 | ~~运动模糊（`motion`，注册行 `{ "motion", "Motion blur", "scene.motionBlur", "", "", "", "TAA", 0.30f, false }`）没有 ON/OFF 金标对：G1 的自动生成只给带 CVar 的效果出用例，而运动模糊在静止机位上是空操作，`--screenshot` 取不到差异~~ **已关闭（决策 205）**：加了 `r.motion.enabled` 三态通道（-1 跟随组件 / 0 强制关 / 1 强制开），注册表补 `on=1 off=0 extra=--camera-pan 1`，金标用例 `p9-effect-motion-on/off` 已生成并通过（ON 逐像素不重复，over8 1.08% ≤ 2.0 的抖动档；OFF 完全可重复） | — | — |
| TD-41 | ~~没有"几何在 833 m 之外 + 太阳在画面里"的场景，决策 206 的修复测不出差别~~ **已关闭（2026-12-14）**：新增 `tools/scenes/probe/p7-far-geometry.scene.json`（地形 4000×4000 m、去掉所有雾、1° 低角度太阳）与金标 `p7-far-geometry` | 远山/大地形下的神光穿帮现在有回归靶子 | 判别力实测：把 `kSkyDepth` 改回 `0.9999` 金标 FAIL（mean 26.50 ≫ 容差 0.05），改回 `1.0 - 1e-6` PASS（同构建抖动 mean 0.0112，信噪比约 2400×）。机位 `0,120,-900,-0.06,0`（**弧度**）、`Frame = 25`、`r.atmosphere.sunScale=20`、`r.godray.intensity=4`、`r.godray.weight=0.5`、`r.exposure.bias=0.1`、`MaxMean = 0.05`；踩坑见 troubleshooting §4.20 | 决策 206 |

> 编号 15 / 19 / 20 / 27 为空号（原条目已并入 §1；#27 于 2026-12-07 关闭，见 TD-32），编号保持不变，因为其他文档用「tech-debt #N」引用这些行。

## 3. 明确"不打算做"的

以下**不是债**，是刻意的取舍（理由见 [decisions](../10-architecture/decisions.md)）：

- 完整 DAG 渲染图（决策 2）
- 渲染图管采样器（决策 4）
- 用日志库替换 `std::cout`（决策 18，spdlog 已就位但未接）
- 持久化"场景/资源"状态（决策 19）
- 多套画质预设
- 接 Vulkan specialization constants（决策 85：统一用 push constant + 反射偏移，不为每个变体再开一条通道）

## 4. 处理顺序建议

1. 先看 [roadmap](../80-roadmap/roadmap.md) 的下一阶段，确认哪些债是该阶段的前置；
2. 修一项就补一项回归（[test-matrix](../50-validation/test-matrix.md)）；
3. 修完在本文件 §1 加一行、从 §2 删一行，并更新 `updated`。

## 附：离屏视口原始分析（TD-31，已完成）

> 已实现，见 [editor/viewport](../90-editor/viewport.md)。以下保留原始分析作为背景。


- **现状**：3D 画面直接铺满交换链，面板浮在它上面。`EditorState` 里已经算好
  "未被遮挡的中央矩形"（`viewportX/Y/Width/Height`），但没有离屏目标。
- **影响**：面板无法真正"嵌入"视口区；截图会带上 UI；不能做多视口。
- **为什么先这样**：离屏视口要求渲染图的最终目标从交换链换成一个纹理，
  再把该纹理作为 `ImGui::Image` 的描述符 —— 属于对渲染图输出契约的改动，
  不是编辑器层能独立完成的。先把手写布局这条路走通，避免一次改两层。
- **解决方向**：`PresentPass` 增加"输出到指定 image"的模式；
  `EngineServices` 增加 `requestViewportTarget(w,h)`。
