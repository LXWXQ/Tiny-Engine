---
id: status/milestones
title: 里程碑与实测基线
type: status
scope: 空
read-when: 对照历史进度、或需要"已知良好基线数字"
size: ~865 行
updated: 2026-12-15
---

# 里程碑与实测基线
## 1. 已完成阶段
| 阶段 | 内容 | 关键成果 |
|---|---|---|
| baseline | 修改前的原始状态 | — |
| A | Vulkan 正确性修复 | 动态状态、视图空间 SSAO、法线接缝 |
| B-prep | 材质槽位可回收 + Model 子网格 | `kInvalidMaterialSlot` 哨兵 |
| B | 接入 tinygltf，加载 Sponza | 几何烘焙到世界空间 + 逐子网格材质 |
| C | IBL 预过滤（split-sum） | 过曝像素 95.9% -> 7.1% |
| D-1(a) | 引入 EnTT/spdlog、升 Vulkan 1.3、落地线性渲染图 | dynamicRendering + sync2 |
| D-1(b) | 全部 Pass 迁移到动态渲染 + 渲染图 | 删除 `PostProcessPass` |
| D-2 | 线性 HDR + 独立 PresentPass + BloomPass | 9 个新 Pass 没写一行屏障 |
| D-2 补充 | Pass 开关纳入命令行自检 | 四种组合回归 |
| D-2 修复 | 修掉"关闭 SSAO 让环境光乘未定义内容" | 开关下沉到着色器 |
| W1 | 运行时配置持久化（`EngineConfig`） | 顺带修掉析构顺序导致的 VMA 崩溃 |
| W2 | 渲染图语义校验（`validateWriteCoverage`） | 把"没人写"变成启动即报错 |
| D-3 | Bindless 材质描述符 | `desc binds` 104 -> 1，FPS 452 -> 498 |
| D-4 | 多帧并行 + timeline semaphore | 2 帧在飞 |
| D-5 | Compute + 异步计算队列 | `ComputeProbePass` GPU 写 + CPU 读回 |
| D-6 | Job System | worker pool + `parallelFor` |
| D-7 | EnTT ECS + Transform 层级 + 空间索引 | 视锥剔除接入渲染 |
| TD-01~10 | 技术债清理 | 见 [tech-debt](tech-debt.md) |
| P0~P3 | 调试/剖析基础设施 | 验证层结构化、GPU 计时、截图、深度校验、基线 diff、证据包 |
| P4~P6 | 虚拟阴影图 / 成像链 / meshlet 几何 | 阴影 Pass −48~66%；速度缓冲 + TAA（有条件通过）；簇切分/剔除/可见性缓冲已通，Release 分母待建 |
## 2. 当前实测基线
环境：Windows / RTX 2070 / Vulkan 1.4 驱动 / Debug 构建 / Sponza 场景。
**只适合同机相对比较，不可跨机对比。**

| 项 | 值 | 证据来源 |
|---|---|---|
| 回归 | **96 项全 PASS**（`-EnableProfiling` 时 97 项），stderr 全 0 字节 | `tools/Validate.ps1` |
| 验证层 | `errors=0 warnings=0` | 每次运行退出打印 |
| syncval | 0 errors / 0 warnings | `--validation-features sync` |
| 场景 | 103 子网格 + 天空盒；CPU 路径 `draw calls 104`，F1-b 合并模式 `draw calls 2`（1 次 multidraw + 球体仍走旧路径）（相机朝向 Sponza 时；无头自检的默认视角由 `config/engine.json` 决定） | `[Perf]` 行 |
| 三角形 / 顶点 | 270459 / 811377（`vertices` 实际统计的是索引数） | 同上 |
| 描述符绑定 | `desc binds 2`（Set0/1/2 一次 + Set3 实例 SSBO 一次；后者由所有图形管线静态使用，GPU 批关闭时也要绑） | `[SelfTest] telemetry` / `[Perf]` 行 |
| 帧率 | `--selftest 300` 约 240~260 FPS（Debug，随相机/场景内容变化） | 同上 |
| 材质槽位 | `26/256` 占用 | 启动日志 |
| GPU 时间分布 | Geometry ~1.0ms、Present ~1.1ms、SSAO ~0.58ms、其余 < 0.3ms | `--gpu-timing` |
| 流送世界 | 半径 2 -> `chunks=25`、`maxUpdateMs≈0.7`；`--streaming-fly 60` 飞 150 帧 -> `loaded=54 unloaded=19`；Release 半径 24（2401 块）= 208 FPS、`Scene::update()` 约 62 µs/帧（Debug 17 FPS） | `--streaming-world` 自检输出 |
| 地形合批 | arena 半径 12 约 46+22 MB、半径 24 约 171+82 MB；`--streaming-world 2` 的 draw calls 13 -> 2 | F2-b/F2-d/F2-g 记录 |
| GPU 批 | 实例数 ≥ 256 才走 GPU 提交（103 实例默认 CPU 路径）；稳定帧 439µs -> 9µs；当前场景 `hizCulled=0` | F1-a~e / P2 记录 |
| meshlet | `--meshlet-render` 帧内 +1 draw；`--meshlet-cull` 走 GPU 计数（`vkCmdDrawIndexedIndirectCount`）；自检 9 / 9861 / 26 / 15 / 50 checks 全绿；`telemetry.triangles` 不含 meshlet 贡献 | 决策 100~104 |
## 3. 关键性能对照（同机 Debug）
| 对照 | 数字 | 结论 |
|---|---|---|
| Bloom 开 vs 关 | 455 FPS vs 531 FPS（+17%） | TD-06 的关闭路径真的省 GPU |
| compute probe 默认关 vs 开 | 486 FPS vs 455 FPS（-6.5%） | 探针是固定成本，必须默认关 |
| bindless 前 vs 后 | 452 FPS vs 498 FPS（+10%），绑定 104 -> 1 | D-3 有效 |
| IBL 老实现 vs split-sum | 过曝像素 95.9% -> 7.1% | C 阶段质变 |
## 4. 更新基线的规矩
改完影响性能/画面的代码后：

1. 跑 `tools/Baseline.ps1 -Action Diff` 确认无回归；
2. **成对更新**本文件 §2 与根 [`README.md`](../../README.md) §6；
3. 记录测法（帧数、是否剔除预热、构建配置），否则数字无法复现。

## 5. 近期里程碑（2026-11-23 起）

> **更早的阶段记录已归档**：D-25～D-47（地形/流送/GPU 驱动提交一轮轮迭代）、F1～F6、B1、V-01、
> 2026-11-04～11-13 的专题修复，全部移到
> [`milestones-archive.md`](milestones-archive.md)。要查「某个数字当初怎么来的、哪一轮引入的」，去归档页；
> 本页只保留**当前基线**与**仍在影响决策的近期工作**。

## T-10 / T-02：帧级计数器与建簇回到异步 compute（2026-11-23）

按 [UE 借鉴改造总纲](../80-roadmap/ue-borrowing-plan.md) §7 落地前两单。

**T-10 帧级计数器**：新增 `src/RHI/FrameStats.{h,cpp}`（`namespace tiny::framestats`，含 `selfTest`），
在 `RenderGraph::beginFrame/endFrame`、`emitBarrierIfNeeded`、`emitBufferBarrierIfNeeded`、
`Pipeline::bind` / `ComputePipeline::bind` 上挂钩，`--stats-frame` 退出时打三行。
- 基线场景（60 帧，`--clustered-lighting --clustered-gpu-build --validation-features sync`）：
  `passes/frame=21.0`、`barriers/frame=45.2 calls 45.2 entries | skipped: sameState=18.8 crossQueue=0.0`、
  `pipelineBinds/frame=22.5 redundant=10.5 (46.7%)`、87.59 FPS、`errors=0 warnings=0`、stderr 0 字节。
- 512 灯压力场景（追加 `--voxel-world 1 --light-stress 512`）：`passes/frame=27.0`、
  `barriers/frame=61.2`、`sameState=35.8`、`crossQueue=2.0`、`pipelineBinds/frame=39.5`、
  `redundant=19.5 (49.4%)`、38.67 FPS（开 sync 验证层，不可与不验比横比）。
- 两个数字的用途：`barriers/frame` 是 T-03（屏障批处理）要压 25% 的起点；
  `redundant=46.7%~49.4%` 是 T-09（状态缓存）能吃掉的上限。注意 `entries == calls`，
  因为图像屏障按 **mip × layer 逐子资源**各发一条命令，批处理的空间就在这里。

**T-02 建簇回到异步 compute**：`ScratchArena::createSlotBuffer` 在 `hasDedicatedComputeQueue()` 时
改 `VK_SHARING_MODE_CONCURRENT` + `{graphics,compute}`；`ClusterBuildPass` 用 `importBuffer`
把簇表登记成图内句柄（`crossQueue=true`、`desc.size` 取四段最大 `offset+size`），
dispatch 改 `addComputePass("Clusters.Build")`，后跟只声明不执行的 `Clusters.ReadSync`
表达 `FRAGMENT_SHADER` 读；手写两条 `VkBufferMemoryBarrier2` 删除。理由与边界见
[决策 43](../10-architecture/decisions.md)。
- 通路证据：压力场景 `skipped: crossQueue=2.0` —— ranges / indices 两条缓冲屏障被 timeline 信号接管后跳过；
  `--validation-features sync` 下 `errors=0 warnings=0`、stderr 0 字节。
- 收益未被吃掉：120 帧 A/B（`--voxel-world 1 --light-stress 512 --clustered-lighting --screenshot-frame 90`）
  旧代码 GPU 建簇 58.61 / CPU 45.80 FPS，新代码 56.23 / 43.63 FPS，比例仍是 GPU 快约 29%。
  **绝对 FPS 不可跨构建横比**（两次构建之间同一台机的 CPU 侧也一起降了约 5%）。

**顺带修掉的既有缺陷**：`src/RHI/ScreenshotCapture.cpp` 转入 `TRANSFER_SRC_OPTIMAL` 的
`dstAccessMask` 误写成 `TRANSFER_WRITE`，任何 `--screenshot` + `--validation-features sync` 的运行
（与聚簇无关，默认场景同样命中）都会报一条 `SYNC-HAZARD-READ-AFTER-WRITE`。改为 `TRANSFER_READ` 后
150 帧 + 截图 + sync 得 `errors=0 warnings=0`。细节见 [pitfalls 第 39 条](../60-debug-profiling/pitfalls.md)。

**图像一致性说明**：这个场景逐次运行本身就不同（动画相位随帧耗时变化），同二进制两次运行的平均像素差
（每 2 像素采样）已达 0.0087，而 T-02 前后是 0.0090 —— 落在噪声内。`tools/Baseline.ps1` 的
`-MaxMeanDiff 2.0` 远未触及。也就是说：**在本场景里"截图逐像素一致"不能当回归判据**，
`--validation-features sync` 的 0 errors 才是。
## T-03：图像屏障只在 Pass 内按桶合并（2026-11-23）

`emitBarrierIfNeeded` 从"逐子资源各发一次"改成"追加进 `pendingImageBarriers`，由
`flushImageBarriers` 在 Pass 命令之前按 `(srcStage,dstStage,srcAccess,dstAccess,oldLayout,newLayout)`
分桶发射"。第一版按子资源合并，实测零收益（`calls 45.2 → 45.2`）：探针显示 21 个 Pass 的每次访问都只有
1 个 mip / 1 个 layer，桶里永远一个成员。

| 场景 | 屏障调用/帧（前 → 后） | entries | sameState | FPS（同批次 A/B） |
|---|---|---|---|---|
| default | 45.2 → 38.0（-16%） | 45.2 不变 | 18.9 | not measured |
| voxel-world | 61.2 → 47.0（-23%） | 61.2 不变 | 34 | not measured |
| lights-512 | 61.2 → 47.0（-23%） | 61.2 不变 | 36 | 89.62 → 89.71（+0.1%） |

**结论：省下的屏障调用没有换成帧时间。** 47 次 / 帧不是这个场景的瓶颈，瓶颈在 P3 的状态切换
（`redundant=19.5 / 49.4%`）与 P2 的每帧摊平。这一单的结构性价值是屏障发射独立成
`src/RHI/RenderGraphBarrier.cpp`、以及"屏障可以先攒后发"的通路存在（T-07 的 3 提交点需要它）。

`--validation-features sync` 两场景 `errors=0`、stderr 0 字节；150 帧 + `--screenshot build\bench\t03-check.png`
（1920x1080）`errors=0 warnings=0`。帧级有序屏障（跨 Pass 搬运）留到 T-07 之后，理由见
[决策 44](../10-architecture/decisions.md)。
## T-01：外部资源的状态声明与漂移校验（2026-11-23）

| 项 | 值 |
|---|---|
| 新增 API | `RenderGraph::declareExternalTexture` / `declareExternalBuffer`、`struct ExternalState{layout, stage, access}` |
| 状态字段 | `TextureEntry` / `BufferEntry` 各加 `externalDeclared`、`externalUsed`、`externalEnd`、`lastExternalEnd`、`hasLastExternalEnd` |
| 三条不变量 | 每资源每帧一次 / 声明早于第一次使用 / 本帧 `entry == 上一帧 exit` |
| 交回时机 | `endFrame` 尾部（所有 Pass 之后），走 graphics 命令流 |
| 负向验收 | 故意用 `(VERTEX_SHADER, SHADER_READ)` 当入口 → 抛「状态漂移」，打印 `[T01] external buffer drift detection verified` |
| 正向验收 | compute `vkCmdFillBuffer` 填 64 字 → 图形流 `vkCmdCopyBuffer` 拷进 host-visible 回读缓冲 → CPU 逐字比对，打印 `[T01] external buffer verified: ... 64 words` |
| 40 帧 cross-queue + sync | `errors=0 warnings=0`、stderr 0 字节、EXIT 0；`barriers/frame=43.0 calls 50.4 entries`、`crossQueue=1.0` |
| 默认场景 150 帧 + 截图 + sync | `passes/frame=21.0`、`38.0 calls / 45.1 entries`、`sameState=18.9`、`22.5 binds / 46.7% redundant` —— 与 T-03 之后逐位一致 |
| lights-512 60 帧 + sync | `passes/frame=27.0`、`47.0 calls / 61.2 entries`、`sameState=35.8`、`crossQueue=2.0`、`[Clusters] 建簇=GPU`、`errors=0` |
| lights-512 600 帧 × 3 次 | 91.34 FPS / 波动 1.61% / 10.95 ms / 27 passes / 47 barriers |

结论：图外资源从「只有句柄」变成「有入口状态、有交回状态、有漂移检查」。三个既有场景的计数
一格没动，因为声明只在有人调用时才生效；`--cross-queue-test` 里它同时充当 CONCURRENT 创建、
跨队列 timeline 依赖、host 可见回读三条链路的活体证明。

顺带修掉两个问题（都已写进 [pitfalls](../60-debug-profiling/pitfalls.md)）：第 40 条「动态渲染
期间录 `vkCmdCopyBuffer`」（`VUID-vkCmdCopyBuffer-renderpass`，20 条错误 → 0）、第 41 条「用
`frameNumber - kFramesInFlight` 反推写入者，指到不存在的第 0 帧」（回读全 0）。前者是这次改动
引入的，后者是探针的边界假设错了 —— 两条都不是同步错误，`errors` 与 stderr 都不会指向真正的位置。

校验：`tools/DocCheck.ps1` PASS；默认场景与 lights-512 均 `errors=0 warnings=0`、stderr 0 字节。

## 度量批：帧时间 / 创建计数 / 显存 / 剔除汇总（2026-11-23）

`--stats-frame` 从三行扩到七行。判定依据是：T-04 的验收（稳定态每帧 `vkCreateImage` 为 0、显存不增长）
此前根本无法测量；P3 的「最长帧 ≤ 中位帧 3 倍」指标不存在；P2 的 `visible/submitted ≤ 0.6` 只有
每 60 帧一次的行内打印、没有进基线。先补尺子再动工，与 T-03 之前补屏障条数同理。

| 读数 | 实现 | 决定哪条判据 |
|---|---|---|
| `[FrameTime] frames=N \| median=.. p95=.. max=..` | `FrameStats::recordFrameTime` + 0.25 ms 桶直方图（0~250 ms + 溢出桶）+ `percentile()` | P3 首帧 hitch |
| `[Resources] frames=N \| images/frame=.. total=.. peakFrame=.. \| buffers/frame=..` | `ResourceStats`，挂在 `RenderGraph::createOwnedTexture/createOwnedBuffer` 与 `ScratchArena::createSlotBuffer` 之后 | T-04 每帧创建数为 0 |
| `[Memory] heapN used first/last/peak MiB \| allocs ..` | `vmaGetMemoryProperties` + `vmaGetHeapBudgets`，10 Hz 采样 + 退出前补一次 | T-04 显存不增长 |
| `[SceneGpu] cull summary \| frames=.. visibleRatio=.. \| groups/frame=.. visible=.. culled=.. \| instances/frame=.. submitted/frame=.. \| hizCulled/frame=.. screenCulled/frame=..` | `SceneGpuBatch::CullTotals` + `logCullSummary()`，只在 `visible+culled > 0` 的帧算样本 | P2 `visible/submitted ≤ 0.6` |

实测（600 帧 × 3 次，Debug，RTX 2070）：

| 场景 | FPS 中位 | 中位 ms | p95 ms | 最长 ms | images/帧 | heap0 MiB | visibleRatio |
|---|---|---|---|---|---|---|---|
| default | 115.91 | 7.88 | 9.12 | 88.02 | 0.27 | 1220.7 | 0.61 |
| voxel-world | 98.73 | 9.62 | 10.88 | 89.83 | 0.27 | 1220.7 | 1.00 |
| lights-512 | 89.57 | 10.62 | 11.88 | 100.43 | 0.27 | 1220.7 | 1.00 |

顺带发现并修掉的基线缺陷：`default` 场景此前是「1 draw call / 8192 三角形」，原因是相机来自
`config/engine.json`（`(-66.06, 15.92, -76.19)`，站在 Sponza 外 100 米看向天空），103 个几何组全在视锥外。
新增 `--camera <px,py,pz,pitch,yaw>` 覆盖机位，`bench.ps1` 三个场景钉住 `Scene::init` 的 Sponza 默认机位；
钉住后 `default` 是 104 draw calls / 270459 三角形 / `visibleRatio 0.61`，115.91 FPS 与旧版 164.80 不可比。

实现上踩过的两个坑（都已修）：`ResourceStats::beginFrame` 一开始清零本帧计数，导致 `total=0`
——G-Buffer、图自持目标、暂存区都在第一帧 `beginFrame` 之前创建，清掉就再也算不进来；现在清零放在
`endFrame` 累加之后。`ResourceStats::selfTest` 里测「无分配器时空操作」后忘了还原分配器与堆采样，
而 selfTest 在启动链里跑，于是整轮显存采样全死、`[Memory]` 一行都不打。

校验：`tools/DocCheck.ps1` PASS；三场景 `errors=0 warnings=0`、stderr 0 字节；`[Memory]` 的
`first` 与 `last` 相等（1220.7 → 1220.7 MiB），稳态不增长。
## T-04：跨帧 RT 池（默认关）+ 一次尺寸变化到底建多少图（2026-11-23）

T-04 的验收原文是「稳定态每帧 `vkCreateImage` 为 0、显存不增长」。先量：默认场景 600 帧
`images/frame=0.27 total=160 peakFrame=160` —— 稳态每帧 0 张，判据的一半在开工前就成立。

`--resize-test`（60 帧、6 次尺寸变化）暴露真正的成本：`total=424`，即一次尺寸变化约
44 张图，全落在 `vkDeviceWaitIdle` 之后那一帧。

| 配置 | images 总计 | heap0 末值 | hits/misses | 命中率 |
|---|---|---|---|---|
| 池关（`--rt-pool` 缺省） | 424 | 1220.7 MiB | — | — |
| 池开（256 MiB 预算） | 367 | 1476.7 MiB | 57 / 173 | 24.8% |
| 池开（512 MiB 预算） | 360 | 1476.7 MiB | 64 / 166 | 27.8% |

结论三条：池确实能省 13~15% 的创建量；但它要常驻 250 MiB 以上的空闲图，帧时间没有可辨
收益（p95/max 本来就在 39~70 / 85~106 ms 之间漂）；命中只发生在「尺寸切回旧值」，
窗口拖动那串中间尺寸几乎全不命中 —— 所以默认关，留 `--rt-pool` 作开关。

`top creators` 指出下一步：`SSAO.Raw.Frame0/Frame1`、`SSAO.Frame0/Frame1`、
`TAA.History0/History1` 各 6 次，44 张里约一半是 `kFramesInFlight=2` 的复制。
写在本帧读在本帧的目标不必双份，去掉这一层复制省的是常驻显存，比池更划算（见决策 46）。

校验：默认场景与 `--resize-test` 均 `errors=0 warnings=0`、stderr 0 字节；池关时
`images total=424` 与改动前逐位一致（回退可信）。

## T-04b：同帧目标合成一张 + 让 GPU 侧两帧排开（2026-11-23）

T-04 的 `[RTPool] top creators` 全是 `Frame0` / `Frame1` 成对出现。顺着这条线量下去，得到的是两个结论，其中一个和计划里写的不一样。

**第一个结论：`--single-frame-targets` 单独用是错的。** 把 SSAO / HDR / SSR / Bloom / TAA 输出 / 平面反射的图合成一份、不动提交侧，`--validation-features sync` 立刻报 `errors=120` —— 两帧确实在重叠。这条错误本身是有价值的证据：D-4 的双份不是保守，是必需的。

**第二个结论：让两帧排开之后它更快。** `submitGraphics` 多等一次上一帧的 `graphicsTimelineSemaphore` 值，就足以让合并成立，而且帧率上升。

| 配置 | lights-512 FPS | default FPS | 图总数 | heap0 |
|---|---|---|---|---|
| 回退 `--no-single-frame-targets` | 87.77 | 116.93 | 160 | 1220.7 MiB |
| 只加帧间等待 `--serialize-frames` | 91.13 | — | 160 | 1220.7 MiB |
| 合成 + 等待（默认） | 92.50 | 118.90 | 145 | 964.7 MiB |

绝大多数收益来自"排开两帧"（+3.8%），合并只再加 1.5%；但合并顺手少 15 张全屏级目标、堆少 256 MiB。

官方基线重测（`tools/bench.ps1 -Runs 3 -Frames 600`，默认配置）：`default 121.57` / `voxel-world 103.66` / `lights-512 94.56` FPS，`images/帧 0.24`（145 张），`heap0 964.7 MiB`。`--resize-test` 六次尺寸变化：424 → 319 张（每次 resize 44 → 约 17.5）。

校验：`--validation-features sync` 下默认、`--resize-test`、`--cross-queue-test` 三种跑法均 `errors=0 warnings=0`、stderr 0 字节；`--no-single-frame-targets` 时 160 张、与改动前逐位一致。

## T-09：管线绑定缓存，冗余绑定 44.7% → 0（2026-11-23）

`[FrameStats]` 的 `pipelineBinds/frame=23.5 redundant=10.5 (44.7%)` 从 T-10 起就一直挂着。这条线查下去发现冗余集中在几何 Pass 的一个函数里：

`src/Render/GeometrySystem.cpp:1314`（地形合批）→ `:1355`（GPU 场景合批）→ `:1379`（体素合批）三次都调 `geometryPipeline->bind(commandBuffer)`，中间只换了描述符集与顶点缓冲 —— 这些都不影响管线绑定，所以后两次是纯浪费。

做法：新增 `src/RHI/StateCache.h/.cpp`，按 `VkCommandBuffer` 记「当前绑着哪个管线」，`Pipeline::bind` / `ComputePipeline::bind` 是唯一两个入口（全仓只有这两处 `vkCmdBindPipeline`）。

| 场景 | 绑定/帧 | 真正发出 | 省掉 | 比例 |
|---|---|---|---|---|
| default（60 帧） | 23.5 | 13.0 | 10.5 | 44.7% |
| `--resize-test` | 23.3 | 13.0 | 10.3 | 44.3% |
| `--cross-queue-test` | 25.5 | 15.0 | 10.5 | 41.2% |
| lights-512 | 39.5 | 20.0 | 19.5 | 49.4% |

**帧时间没有可辨变化。** lights-512 600 帧 × 3 次两批：95.01（spread 1.09%）与 96.30（spread 2.39%），基线 94.56 —— 差值落在波动内，不宣称涨帧率。省掉的是 10~20 条驱动调用，本来就不是瓶颈。

**过程中修掉的一个记账错误。** 第一版把 `statecache::beginFrame` 放在 `Renderer::beginFrame`，`[StateCache] bindCalls` 比 `[FrameStats] pipelineBinds` 每帧多 1.5 —— 启动期的 IBL / 纹理上传发生在第一帧之前，只进了总数不进任何一帧。改成与 `framestats::beginFrame` 同一行开窗、并在第一帧清零总数之后，两表逐位相同。这条等式现在是缓存的唯一自检手段。

校验：default / `--resize-test` / `--cross-queue-test` / lights-512 / 150 帧 + 截图 五种跑法均 `errors=0 warnings=0`、stderr 0 字节。

### 第一次回归为什么崩（已修）

第一版缓存对**所有** `VkCommandBuffer` 记账。地形构建（`src/Render/TerrainComputeGenerator.cpp`、`src/Render/TerrainGpuMeshBuilder.cpp`）、纹理上传（`src/RHI/Texture.cpp`、`src/RHI/Texture3D.cpp`）用的是自己的一次性命令缓冲：每帧 `vkResetCommandBuffer` 重录，句柄不变。缓存因此以为"管线还绑着"，整段派发一条管线都没绑，`tools/Validate.ps1` 里 35 个地形/流式用例直接 `exit code -1073741819 (0xC0000005)`（`terrain-render`、`f2-streaming-world`、`f2-streaming-fly`、`f2b-terrain-batch`、`f2b-terrain-batch-off`、`f2c-origin-rebase`、`f2c-origin-off`、`f2d-streaming-radius`）。

修法是"只对登记过的缓冲记账"：`statecache::trackCommandBuffer(cb)` 在 `vkBeginCommandBuffer` 之后调用，引擎两条主缓冲由 `beginFrame` 自动登记，上面四处一次性缓冲各补一行；没登记的缓冲一律照发，并计入 `unmanaged`。修完 `unmanaged=0`、五个场景两表逐位相同、地形与流式用例全部恢复。

### 回退与验证

`--no-pipeline-cache` 是整体回退开关（关掉后每次绑定都照发）。五个场景（default / voxel-world / lights-512 / `--resize-test` / `--cross-queue-test`）均 `errors=0 warnings=0`、stderr 0 字节；同批次交替 A/B（lights-512，600 帧 × 3）中位数 93.92 对 91.76 FPS（+2.4%）。
## T-05：Pass 剔除（默认关，实测没有可剔的对象）（2026-11-23）

`RenderGraph::cullDeadPasses()` 在图内做「输出无人读」的剔除：先定根（纯声明 Pass / 无访问声明 / 最后一个 / 写 persistent 纹理 / 写 host-visible 缓冲 / 图上没写东西 / 写导入资源），再从根反向闭包找最近的重叠写者。

| 配置 | `passes/frame` | `culled/frame` | `[Validation]` |
|---|---|---|---|
| 默认 | 21.0 | 0.0 | errors=0 warnings=0 |
| `--pass-cull` | 21.0 | 0.0 | errors=0 |
| `--pass-cull --no-bloom` | 14.0 | 0.0 | errors=0 |
| `--pass-cull --validation-features sync --screenshot --screenshot-frame 35` | 21.0 | 0.0 | errors=0 |

结论：**一条都没剔掉**。本引擎的 Pass 在特性关闭时根本不进图（`BloomPass::addToGraph` 先看 `bloomEnabled`），计划里那条「`--no-bloom` 时图内 Pass 数减 7」在开工前就成立（21 → 14），但不是剔除的功劳。因此默认关，只留 `--pass-cull` 当兜底。

实现过程中被实测撞到三次：

1. **LOAD 附件是读**。`writeColor(..., LOAD_OP_LOAD)` 的访问位含 `COLOR_ATTACHMENT_READ`，按「无写位才算读」判会把它的上游整条判死 —— 第一版把 `Glass` / `Geometry` / `Lighting` / `SSAO` 都剔了。
2. **导入资源与「图上没写东西」的 Pass 必须是根**。`Present` 写的是 `importTexture(..., VK_IMAGE_LAYOUT_UNDEFINED)` 导入的交换链图（`persistent` 为假，只能靠 `owned=false` 认出来），`HiZBuild` 在图上只声明了读、输出落在 `SceneGpuBatch` 的自持图像里。漏了这两条，Bloom 整链 + `Present` + `HiZBuild` 全被判死。
3. **开关必须在 `renderGraph` 创建之后设**。一开始写在 `renderer` 初始化旁边，四次运行全部 `0xC0000005`、stderr 0 字节、日志停在 `[Renderer] D-4/D-5 active`。

校验：`tools/DocCheck.ps1` PASS；`tools/Validate.ps1 -Incremental -SkipSetup` ALL PASS（96 项、FAIL 0、stderr 0 字节）。
## T-07：队列窗口时间戳 + 图形拆成两段提交（2026-11-24）

### 第一步：先给队列装尺子（`--stats-queue`，提交 `f9397bd`）

每条命令缓冲头尾各写一枚 timestamp，两条队列各管自己的一对 query。第一次量 512 灯场景（`--clustered-gpu-build`，sync 验证层）：

| 指标 | 值 |
|---|---|
| makespan | 8.65 ms |
| graphics busy | 8.36 ms (96.7%) |
| compute busy | 0.25 ms (2.8%) |
| overlap | 0.00 ms (0.0% of compute) |

计算队列每帧只忙 0.25 ms，而且与图形零重叠：同帧 c2g 依赖 + 每帧只提交一次图形命令，整条图形流都在等 compute。

### 第二步：图形拆成 `G0 -> C0 -> G1`（本次）

| 配置 | makespan | graphics busy | compute busy | overlap |
|---|---|---|---|---|
| `--no-async-split` | 10.06 ms | 9.73 ms (96.8%) | 0.27 ms (2.7%) | 0.00 ms (0%) |
| 默认（拆分） | 9.03 ms | 9.03 ms (100.0%) | 0.51 ms (5.7%) | 0.51 ms (100%) |

无验证层、600 帧 × 3 轮交替：开 101.79 / 100.95 / 103.25，关 100.55 / 101.43 / 100.83 → 均值 **102.00 对 100.94（+1.05%）**。

三条保守规则：拆点是第 0 个 graphics Pass 时不拆；`--no-async-split` 整体退回单次提交；没有 compute 写时提交路径与改造前逐位一致（默认场景 `passes/frame=16.0`、截图差异落在噪声内：`mean=0.0262` 对同二进制噪声地板 `mean=0.0173`）。

校验：默认场景 150 帧 + sync + 截图 `errors=0`；`--cross-queue-test` 的 `[TD02]` 两向与 `[T01]` 两条断言全绿、`overlap=0.10 ms (41.8%)`（g2c 帧不拆，符合设计）。
## cube-field：P2 的入场尺子（2026-11-24）

用户选 A（先量再动）之后的第一个改动：引擎里终于有了一万个实例。
做法不是建一万个实体——材质槽上限 256（`DescriptorManager::init(Device&, uint32_t maxMaterials = 256)`），
一万个实体各持一个槽位直接撞墙；走的是既有的外部实例注入路径（`SceneGpuBatch::ExternalInstance`），
一万个立方体共享一个材质槽、一个模板模型（`Resources/Models/debug_cube.obj`）。

- `--cube-field <n>`：`Scene::loadCubeFieldTemplate()` 加载模板，`SceneGpuBatch::setCubeField(...)` 只登记参数，
  真正铺开在第一次构建时做（`refreshCubeFieldInstances`），数量不变就不再重建。
- 阵列中心在构建时按本帧 `viewMatrix` 的逆算：启动期相机的视图矩阵还没被 `update()` 刷过，在 `Application` 里算会拿到单位矩阵
  （踩过两次：先算出 (0,0,-14) 把阵列铺在原点，再按错的方向铺到相机背后，被视锥整组剔掉）。
- 读数（`--cube-field 10000`，300 帧 × 3 次）：`106.57 FPS`、`flattenUs 18871`（**每帧 18.9 ms 花在摊平一万个实例上**）、
  `instances/frame 10063`、`visible 0.62`、`heap0 964.7 MiB`、`errors=0`。
- `tools/bench.ps1` 新增 `cube-field` 场景与 `instances` / `flattenUs` 两列；`[SceneGpu] cull summary` 也带上 `flattenUs/frame`。
- 一个必须记住的口径：`visible = 0.62` 还是**组级**的。一万个立方体合并成一个组，组级剔除只能全剔或全留，
  所以 P2 的「visible/submitted ≤ 0.6」在实例级剔除落地之前不会因为这个场景而改善。

## T-06：帧间交接改走图级黑板（2026-11-24）

`FrameInfo` 上八个"只有一个生产者、消费者三四个"的交接字段搬进 `RenderGraph` 的黑板，
`FrameInfo.h` 从 470 行降到 441 行。

| 项 | 之前 | 之后 |
|---|---|---|
| `FrameInfo` 交接字段 | 8 个（`renderAlpha` / `renderTick` / `exposureOverride` / `editorSelection` / `onSaveConfig` / `onLoadConfig` / `onBuildEditorUI` / `isEditorMode`） | 1 个句柄 `tiny::RenderGraphBlackboard* blackboard` |
| 交接点定义位置 | `FrameInfo.h`（聚合初始化，插中间会让后续字段错位） | `src/Render/FramePayloads.h`（四个载荷类型） |
| ImGui 读载荷的时机 | `prepareDrawData` 在 `beginFrame` 之前（读不到） | 挪到黑板填好之后 |
| 默认场景 `passes/frame` | 16.0（T-07 后） | 16.0（不变） |

读数（默认 40 帧 + `sync`）：`[FrameTime] median=13.12ms p95=41.62ms max=95.70ms`、
`[Resources] total=145 peakFrame=145`、`[SceneGpu] visibleRatio=0.61`、`errors=0`、`stderr 0` 字节。
`--cube-field 10000` 120 帧：`85.45 FPS`、`median=8.62ms p95=29.88ms max=132.36ms`、
`instances/frame=10063`、`visibleRatio=0.62`、`errors=0`。
`--cross-queue-test`：`[TD02]` 两向 + `[T01]` 两条断言全绿。

三处实现要点：

- 黑板键是 `std::type_index`，值是 `Entry{void*, void(*)(void*)}` —— 析构函数在创建时按 `T` 记下来。
- `beginFrame()` 第一件事是 `blackboard.clear()`，所以载荷**严格一帧**；跨帧状态留在各 Pass 自己的成员里。
- `ImGuiSystem` 不持有 `RenderGraph`，靠 `FrameInfo::blackboard` 句柄取载荷。

一次崩在 `0xC0000005` 的经历值得记：第一次一次性改完九个文件，编译过但启动即崩（`EXIT=-1073741819`、
`stderr 0` 字节、日志停在自检开始）。回退后分四步重做，根因是 `ImGuiSystem::renderConfigPanel` 里
`callbacks` 的四行声明被插到了 `if (!ImGui::CollapsingHeader(...))` 与它那句 `return;` **之间** ——
等于把 `return` 挪到了声明之后，Save/Reload 随后读到未初始化的指针。
## T-08：实例与图元的跨帧编号（只读骨架，2026-11-24）

P2 的三条验收要「visible/submitted ≤ 0.6」「摊平 CPU 时间 −70%」，但 GPU 侧的实例编号原来每帧随结构重建而漂移，任何"按实例记忆"的优化都没有立足点。这一步只补地基，不改渲染路径。

| 读数 | `--no-gpu-scene-persist` | 默认开 |
|---|---|---|
| `--cube-field 10000`：primitives / instances | 0 / 0 | 104 / 10103 |
| `--cube-field 10000`：dirtyFrames | 0.0% | 1 帧（首帧建结构） |
| `--cube-field 10000`：upload | 0.0 KB/frame，0 次 | 35.6 KB/frame（摊到 40 帧），1 次 |
| `--cube-field 10000`：resizes | 0 | 2（0.5 → 2.2 MiB） |
| 默认场景（Sponza）：primitives / instances | — | 103 / 103，`dirtyFrames=1/120`，`upload=0.2 KB/frame` |
| 渲染结果 | 一致 | 一致（`errors=0 warnings=0`，`--validation-features sync`） |

三条结论：

1. **静态场景的结构只上传一次**。Sponza 120 帧里 `dirtyFrames` 只占 1 帧、`upload` 摊薄到 0.2 KB/frame —— 持久缓冲的稳态成本接近零，这与 T-04 那次"池化只在尺寸换回旧值时命中"是同一种形态：真正的收益要看后续消费者。
2. **键必须来自内容和来源，不能来自本帧顺序**。图元键取 `(模型指针, 子网格)`，实例键再混组内序号；同一物体在下一帧拿回同一个编号，才谈得上"记住上次结果"。
3. **开关的位置比开关的值更容易出错**。`SceneGpuBatch` 在 `GeometryPass::init()` 里才被创建，把 `setEnabled` 写在 `initAll()` 之前就是空指针解引用（`0xC0000005`、stderr 0 字节、日志停在 `[Tiny] 材质就绪`）。判据：凡是往"Pass 内部成员"上落开关，先确认那个成员是哪一步构造出来的。

校验：四场景（default 120 帧 + sync、cube-field 40 帧 + sync、`--cross-queue-test`、`--no-gpu-scene-persist`）全部 `EXIT=0`、`errors=0 warnings=0`、stderr 0 字节；`--cross-queue-test` 的两条 `[TD02]` 与两条 `[T01]` 断言照旧通过。
## P2 第一步：实例 AABB 用中心/半长，子网格包围盒加载期预热（2026-11-24）

| 场景 | flatten 改前 | 改后 | 稳态帧率 |
|---|---|---|---|
| default（Sponza 103 子网格） | 33.55 ms | 9.75~10.94 ms | 不变 |
| `--cube-field 10000` | 56.52 ms | 34.31 ms | 88.75 → 88.20 FPS（噪声内） |
| `--cube-field 30000` | 116.99 ms | 72.05 ms | 不变 |

- 世界 AABB：8 个角点各一次 `mat4 * vec4` → 中心/半长（`worldHalf = |basis[i]| · half`），对仿射变换精确。
- `subMeshBoundsFor()` 首次索引扫描（默认场景 16.6 ms）从第一帧挪到加载期，启动打 `[SceneGpu] prewarm | models=2`。
- 两者都只影响**结构重建帧**，所以帧率不动；`[FrameTime] max` 从 90 ms 量级降到 76.5 ms。
- 验证：default / 10000 / 30000 三组 `--validation-features sync` 均 `errors=0 warnings=0`、EXIT=0、stderr 0 字节；A/B 用 `git stash` 反构建三次取中位。
## P2 第二步：镜像改 opt-in，摊平成本分摊到循环体（2026-11-24）

- `diag::Options::gpuScenePersist`（默认 `false`）+ `--gpu-scene-persist`；`--no-gpu-scene-persist` 保留为显式回退。
- 镜像整段包进 `if (gpuScene.isEnabled())`；`structureSamples` 挪到判断之外（否则关掉后 `flatten breakdown` 一行不打）。
- 外部循环新增 `extRecord` / `extPush` 两段计时。
- 读数：`mirror` 三档归零；30k `total 59.79 → 57.60 ms`、`external 40.9 → 43.9`（运行间 ±3 ms）；`extPush 4.9`、`extRecord 0.6`、`extAabb 0.2`，其余约 38 ms 在循环体。
- 结论：P2 的 −70% 不能靠 AABB 上 GPU，要靠「持久缓冲变权威 + 直写映射内存 + 去掉组查表」。
- 校验：三档 `--validation-features sync` 全部 `EXIT=0`、`errors=0 warnings=0`、stderr 0 字节。

## P2 第三步：把尺子换成 Release，回退一次负收益改动（2026-11-24）

- 实测 Release：30k `total 14.67 ms`（`external 9.0`、`merged 4.5`）、10k `7.83`、default `4.55`（`merged` 占 98.7%）；FPS `100.45 / 119.26 / 198.53`。
- Debug 与 Release 的逐实例成本差 4 倍（1.27 µs → 0.30 µs）。
- 试做「预分配 `instanceScratch` + 逐条写入」：`assemble 1.2 → 3.2 ms`、`total 57.60 → 58.78`（Debug 30k），**负收益**，已 `git checkout --` 回退。原因是 `vector::insert` 对 POD 走 `memmove`，比逐条赋值快，且稳态下 `buckets` 容量保留、本来就不扩容。
- 结论：P2 的大头是 `merged`（合并网格），逐实例那条线在 Release 下已不是瓶颈；后续 P2 判据一律看 Release + 稳态重建帧。
- 校验：三档 `--validation-features sync` 全部 `EXIT=0`、`errors=0 warnings=0`、stderr 0 字节（回退后复测同前）。

## P2 第四步：稳态样本——摊平几乎为零，合并网格是首帧假象（2026-11-24）

- 新增 `--rebuild-structure <n>`（默认 0 关）与 `CullTotals::mergedBuildSamples`，`flatten breakdown` 末尾多打 `mergedBuild=`。
- Release 稳态（40 帧，每 10 帧强制重建）：default `total 0.11 ms`、10k `3.80`、30k `10.08`；`merged=0.0`、`mergedBuild=0`。
- 一次性成本对照：default 首重建 4.55、10k 7.83、30k 14.67 —— 差额是合并网格构建（192496 顶点 / 786801 索引的上传）+ `buckets` 首次扩容 + 预热前的包围盒扫描。
- 结论：摊平只在结构签名变化时发生；P2 的 −70% 要按「每次重建」计，不能按帧数平均。「合并网格持久化」不需要做（已按签名复用），真要再压只能做按需增量重建。
- 校验：`--rebuild-structure` 三档 `EXIT=0`、`errors=0 warnings=0`（Debug/release 各自跑过）。

## P2 第五步：外部实例记录缓存（2026-11-24）

- `SceneGpuBatch::ExternalRecordCache` 按「模型 + 子网格 + 材质槽 + 变换 memcmp」复用逐实例记录，`flatten breakdown` 多打 `extReused=`。
- Release 30k 一次重建 10.08 → **8.91 ms**（`external` 9.4 → 7.0）；Debug 30k 57.60 → **35.32**（`external` 40.9 → 27.6）、Debug 10k 26.46 → 14.11。
- 第一版用逐浮点 FNV 哈希做键，30k 下哈希本身比 `memcmp` 贵一个数量级，换成 64 字节 `memcmp` 才拿到收益。
- 剩余成本：`extPush` 3.2 ms（Release 30k）。要再压只能让持久缓冲直接当剔除输入，不再每帧重建 `buckets`。

## P2 第六步：剔除统计缓冲扩到 4 个 uvec4（布局验证，2026-11-25）

- `shaders/scene_cull.comp` 的 `uvec4 stats[3]` → `stats[4]`（第 4 组是实例级剔除的保留槽）；`SceneGpuBatch::Stats` 13 → 16 个 `uint32_t`（`reserved[3]`），stats 缓冲改按 `sizeof(Stats)` 分配，尺寸只有一个来源。
- 布局锁进编译期：`static_assert(sizeof(Stats) == 16u * sizeof(uint32_t))`，外加 include 生成的 `scene_cull.comp.reflect.h` 后断言 `kStatsBufferBlockSize == sizeof(Stats)`、`kStatsBufferStatsCount == 4`（反射头实测 `kStatsBufferBlockSize = 64`）。
- 验收：三档 120 帧前后 `cull stats` / `cull summary` 的整数读数逐位相同（default `103/63/40`、10k `instances=10063`、30k `30063`；`instFrustum=6756/10000`、`11157/30000`；`visibleRatio 0.61/0.62/0.62`），只有计时列不同；`--validation-features sync` `errors=0 warnings=0`、stderr 0 字节。
- 全套回归 **96 项** ALL PASS（含 `f1d-sync-validation`、`f3v-water-off`），stderr 全 0，验证日志 `build/validation/20261125-103927`；DocCheck PASS（documents=81 lines=18000）。
- 边界：`Stats` 字段顺序与 GPU 字序不同（`groups`/`drawCalls` 占 words[6..7]，与 GPU 的 `occlusionTests`/`occlusionCulled` 重叠），`readStats` 只能按名字逐字读，不能整块 memcpy。

## P2 第七步：实例级视锥统计上 GPU（2026-11-25）

- `shaders/scene_cull.comp` 加 binding 5（`readonly buffer InstanceBuffer{InstanceRecord[]}`，与 C++ 侧 224 字节的 `InstanceRecord` 同构），push constant 16 → 32 字节（`uvec4 more`：`x = count`、`y = mode`）；同一命令缓冲里两遍 dispatch：`mode = 0` 跑原组剔除，`mode = 1` 跑 `countInstanceVisibility()`（一个 invocation 一个实例，`(count + 63) / 64` 个工作组）。
- 计数写 `stats[3]`：`x` = 测过实例数、`y` = 可见实例数；`Stats` 的 `reserved[3]` 换成 `instanceTests` / `instanceVisible` / `reserved`（仍 16 个 uint，`readStats` 读 words[12]/[13]），`CullTotals` 加 `gpuInstanceTested` / `gpuInstanceVisible`，日志多一行 `[SceneGpu] instance summary | frames=118 gpuInst=0.67 (804288/1192154) | tested/frame=10103.0`。
- 口径：测**整条**实例缓冲，不是只测可见组 —— CPU 的 `instFrustum` 度量本来就是全量，同口径才谈得上对照；组门控要的「实例 → 组」表留到第三步压缩索引时一起建。两遍之间不加屏障（写集合不重叠，第二遍之后原有的全屏障已覆盖）。
- 验收（120 帧固定机位）：10k `gpuInst=0.6747` 对 CPU `0.6756`（差 0.09 个百分点）、30k `0.3726` 对 `0.3719`（差 0.07），default `0.58 (7080/12154)`；三档 `errors=0 warnings=0`、stderr 0 字节，`--validation-features sync`（10k）同。
- 代价：cube-field 30k 600 帧 × 3 轮交替 A/B，开启 `4.696/4.715/4.725 s` 对关掉这条 dispatch 的 `4.687/4.694/4.707 s`，median 帧时间同为 7.62 ms —— ≤0.5%，落在噪声内。
- 全套回归 **96 项** ALL PASS（stderr 全 0），验证日志 `build/validation/20261125-111243`；DocCheck PASS（documents=81 lines=18077）。
- 踩坑：GLSL 的 `half` 是保留字（局部变量改名 `worldHalf`）；`Copy-Item` 覆盖源码带回旧 mtime，MSBuild 跳过重编、读数全 0（实际在跑旧二进制）。
- 本步不裁剪：indirect 的 `instanceCount` 与 `visibleRatio` 仍是组级，第三步才换成 remap 后的数量。

## P2 第八步：实例级剔除落地（紧凑索引 + remap）（2026-11-25）

- `shaders/scene_cull.comp` 加 binding 6（`uvec4 cullGroups[]`：每组可见实例数 + remap 起点）与 binding 7（`uint scratch[]`：前一半 remap、后一半名次），binding 1（命令缓冲）去掉 `writeonly`；push constant 的 `more` 扩成「count / mode / 实例容量」三用，阶段 `0` 组剔除、`1` 测视锥 + 领名次、`2` 组前缀和 + 改命令、`3` 搬 remap、`4` 恒等 remap。
- `shaders/mrt.vert` 加 set 3 binding 1（`InstanceRemapBuffer`）：`instanceIndex = push.gpuScene != 0 ? instanceRemap[gl_InstanceIndex] : uint(gl_InstanceIndex)`，取矩阵与 `fragInstanceIndex` 都用它；地形批处理不过 remap。
- `src/Render/SceneGpuBatch.h/.cpp`：`FrameResources` 加 `cullGroups` / `instanceRemap`，compute 描述符从 6 槽扩到 8 槽、池 7×帧槽，图形 set 3 从 1 槽扩到 2 槽、池 2×帧槽；`prepare()` 每帧清零 `cullGroups`，按 `instanceCullEnabled && instanceCount > 0` 决定跑四段还是只跑恒等段，段间挂 compute → compute 屏障。
- 实例 → 组用 shader 内二分：CPU 按 `stable_sort(order)` 顺序拼实例缓冲，组区间按 `firstInstance` 升序连续；组级被剔除的组由 `commands[base + 1] == 0` 跳过，不复活。
- 语义变化：`cull summary` 的 `instances/frame` 与 `stats[0].w` 从「可见组的实例数之和」变成「紧凑后真正提交的实例数」，`instance summary` 多打 `submit/frame` 与 `cull=on/off`；`gpuInst` 口径不变。
- 回退开关 `--no-instance-cull`（`src/Core/Diagnostics.h` → `main.cpp` → `src/Core/CliCatalog.cpp` → `src/Core/Application.cpp` 调 `setInstanceCullEnabled(false)`）：GPU 写恒等 remap，命令不再改写 —— 顶点着色器走的还是同一段取下标代码。
- 验收（120 帧固定机位）：10k 提交 `6815.0/帧`（第二步 10063.0）、30k `11216.0/帧`（30063.0）、default `59.0`（63.0），`gpuInst` 与第二步逐位相同；开关两版截图 832 个差异像素全部落在 HUD「Performance」面板内，面板外 0 差异。
- 全量回归 **96 项 ALL PASS**（`build/validation/20261125-121228`，stderr 全 0），DocCheck PASS。
- 验证（必须用 **Debug**，Release 的 `enableValidationLayers` 在 `NDEBUG` 下是 `false`，`errors=0` 是空话）：三档 + `--no-instance-cull` + `--voxel-world 1/12` + `--validation-features sync`（10k）+ `--cube-field-motion 500 --rebuild-structure 7` 全部 `errors=0 warnings=0`、stderr 0 字节。
- 收益：30k 600 帧 × 3 轮 A/B，开 `142.19/142.86/142.08 FPS`（median 6.88 ms、p95 7.62）、关 `125.86/126.09/125.66 FPS`（median 7.88 ms）—— +13.1% FPS、median −1.00 ms；default 场景开 202.55/203.82 对关 204.81/204.65（−0.6~1.1%，实例太少时四段 dispatch 是纯开销）。
- 边界：**两处**用这套实例布局的池都要 ×2 并写满两个 binding —— 地形 chunk 实例表（`ensureTerrainChunkInstances`）与体素 chunk 实例表（`ensureVoxelBatchResources`），binding 1 都指向同一块实例缓冲（这两条路径不过 remap，内容不被读）；漏掉体素那处会让 `f3-voxel*` / `f3v-taa` / `f3v-water` / `f3v-ssr` 共 9 项回归因 `VUID-vkCmdDrawIndexedIndirect-None-08114` 变红。
- 不做并行前缀和、不改 `shadow.vert`、不改 `Stats` 布局。

## P2 第九步：逐实例 Hi-Z 遮挡的收益测量（否决，2026-11-25）

- 目的：P2 验收还差 `visible/submitted ≤ 0.6`（10k 现为 0.68），组级 `hizCulled` 恒为 0，先量逐实例 Hi-Z 的潜在收益。
- 做法：模式 1 里对通过视锥的实例算世界 AABB 并调 `occludedByHiZ`，命中写 `stats[3].z`；**只统计不裁**，画面与提交量不变；`instance summary` 增 `occInst=`。
- 读数：参考机位 `--cube-field 10000` 120 帧执行 790656 次、判定被遮挡 **0**；平视三个机位（eye y=1.2、pitch 0/−0.05/−0.15）分别 376264 / 391384 / 409416 次，仍全 0；`--voxel-world 1` 5768 次全 0。探针（`occludedByHiZ` 临时 `return true`）能让 `occInst` 跳到 0.66，证明链路没断。
- 原因：① 金字塔来自上一帧、被测试实例自己的深度就在里面（自遮挡），静止场景里比较必然为假；② 背景写 `kFarDepth = 1e9`，按屏幕尺寸选的 mip 一旦擦到天空就必然失败；③ 俯视平地上的 100×100 阵列在屏幕上不重叠，`0.68` 是视锥覆盖的几何事实。
- 结论：收益为 0，整段代码回退（工作树与 `f5ad4f3` 一致）。A/B 显示探针成本也在噪声内（cf30k 600 帧 144.3~146.6 vs 回退后 147.0/146.5/146.8 FPS），所以否决纯粹因为没收益。
- 不做：不含实例的第二份静态遮挡金字塔（要额外深度 pass，当前场景无收益）；逐实例屏幕尺寸剔除（真会少画东西，留给 P6 LOD）。

## P2 第十步：灯数据搬出 UBO 进灯缓冲，上限 100 → 1024（P2-6，2026-11-25）

- `src/Core/FrameInfo.h`：删 `pointLights[MAX_POINT_LIGHTS]` 与 `struct PointLight`，新增 `constexpr uint32_t kMaxPointLights = 1024;`；`previousProjectionView` 显式 `alignas(16)`（以前靠 `pointLights` 的 alignas 顶到 144，数组搬走后必须自己写）；`sizeof(GlobalUbo)` 3680 → 480。
- 灯缓冲在 **set 0 binding 19**（`layout(set = 0, binding = 19) readonly buffer LightBuffer { PointLight lights[]; }`），`lighting.frag` 逐灯循环改读 `lights[i]`；`present.frag` / `present_no_bloom.frag` / `taa.frag` 删掉各自的 `PointLight pointLights[100]` 声明（不读，但占 std140 的 3200 字节）。
- `src/Core/DescriptorManager.h/.cpp`：每帧槽一块 32 KiB 常驻映射灯缓冲（`CPU_TO_GPU` + `MAPPED`），`uploadLights()` 做 `memcpy` + 整块 flush、描述符每帧槽只写一次；全局 set 布局 19 → 20 条 binding、池 SSBO 占位循环扩到 `i <= 19`；新增 `applyLightBinding(set)` 并让 `writeLightBinding()` 供两个调用点复用。
- `src/Core/Application.cpp`：「逐盏写 UBO」换成一次 `uploadLights()` + `[Lights] lightBuffer | applied=… requested=… capacity=1024`（数量变化才打）；`src/Render/ReflectionPass.cpp` 自建 set 0 末尾补 `applyLightBinding()`（否则每帧一条 `VUID-vkCmdDrawIndexedIndirect-None-08114`）。
- 容量解除读数：`--light-stress 100/512/1024/1500` → `applied=100/512/1024/1024`（1500 夹取到容量），默认场景 `0`。
- 画面证据（截图 1920×1080 第 30 帧、固定机位、半径 12）：0 vs 100 盏 118,653 像素不同（≥8 的 311）、**100 vs 512 盏 208,703（≥8 的 2,446）**；逐灯 512 vs 聚簇 512 只差 9,785（0.47%），而「只上 100 盏」对聚簇 512 差 182,807（9.5%）。
- 验证（**必须 Debug**）：`--light-stress 512`、`512 --clustered-lighting`、`512 --clustered-lighting --clustered-gpu-build`、`1024`、默认场景、`--voxel-world 1 --light-stress 200` 六组全部 `errors=0 warnings=0`、stderr 0 字节。
- 全量回归 **96 项 ALL PASS**（`build/validation/20261125-132707`，stderr 全 0）；DocCheck PASS（documents=81 lines=18290）。
- 不做：灯脏区增量上传、16 bit `lightId`、簇表布局改动、`--light-stress` 默认半径调整。

## P2 第十一步：退役组级剔除（P2-5，2026-11-25）

- `src/Render/SceneGpuBatch.h`：`GroupRecord` 64 → 32 字节，只剩 `uvec4 draw` 与 `uvec4 counts`；组 AABB 留在 CPU 侧给 `gpuScene.ensurePrimitive`，不再上传。
- `shaders/scene_cull.comp`（395 → 325 行）：模式 0 改名 `kModeCommandSetup`，只写基线命令；删 `frustumVisible` / 组级 `tooSmallOnScreen` / `occludedByHiZ` / `kOcclusionBias` / `sampler2D hizPyramid`；新增 `instanceWorldBounds` / `instanceInFrustum(center, worldHalf)` / `tooSmallOnScreen(center, worldHalf)`；模式 1 一次判定视锥 + 屏率，模式 2 成为唯一裁决策（`stats[0].y/z` 与可见三角形/顶点都在这里累加）。
- 屏率误差剔除从组粒度降到实例粒度，公式不变；`--gpu-scene-min-px` 与 Validate 的 `f1e-screen-space` 保留。
- 读数：default `visible 63→60 / culled 40→43`、`instances 59→60`、`submit 59→60`、`visibleRatio 0.61→0.58`；10k `6815→6816`、0.62→0.59；30k `11216→11217`、0.62→0.59；三档 `gpuInst` 逐位不变（0.58 / 0.6747 / 0.3726）。
- **提交量第一次等于逐实例可见数**（60 = 7080/118、6816 = 804288/118、11217 = 1323606/118）—— 旧组级判定每帧误杀 1 个可见实例（`radius = length(extent)` 少乘了平面模长）。
- 画面：default 面板外 0 像素差异；10k 面板外 9,425 像素变化全在左下角 `(0,1000)-(151,1079)`，即被误杀的那条实例现在画出来了。
- 坑：`projectionMatrix[1][1]` 为负（`src/Scene/Camera.cpp:15`），屏率公式必须 `abs(frame.screen.z)`，否则 `--gpu-scene-min-px > 0` 一律剔光（这个 bug 从组级版本就在）。
- 验证（必须 Debug）：三档 + `--no-instance-cull` + `--gpu-scene-min-px 8/60` + `--no-hiz` + `--voxel-world 1` + `--validation-features sync` 共 9 组 `errors=0 warnings=0`、stderr 0 字节；全量回归 **96 项 ALL PASS**（`build/validation/20261125-140206`）；DocCheck PASS（documents=81 lines=18387）。
- 遗留：Hi-Z 金字塔仍在建但无消费者（`stats.occlusionTests/Culled` 恒 0），待复活或整条拆除；`--no-instance-cull` 语义改为「完全不剔除」。

## P2 第十二步：实例记录补上上一帧世界矩阵（P2-2 收尾，2026-11-26）

- `InstanceRecord` 224 → 288 字节（尾部 `glm::mat4 previousModel`，offset 224 由 `static_assert` 锁住）；`src/Render/GpuScene.h` 的 `Instance` 144 → 208（`previousTransform`）；`shaders/scene_cull.comp` 与 `shaders/mrt.vert` 的镜像结构同步加字段（本步不读，只为 stride 一致）。
- 填值：实体用 `worldTransform.previousMatrix * nodeMatrix`，外部缓存命中用 `external.transform`、未命中但同绑定用 `cache.transform`、首次出现用当前帧；`historyInstances` / `historyMoved` 每次重建统计，`logCullSummary()` 打 `[SceneGpu] instance history | instances=… moved=… (last rebuild)`。
- 读数（Release，120 帧，固定机位）：default `103/0`、10k `10103/0`、30k `30103/0`、`--cube-field-motion 500` `10103/10000`；三档 `instances/frame` 60 / 6816 / 11217 与 `gpuInst` 0.58 / 0.6747 / 0.3726 与 P2-5 逐位相同。
- 验证（必须 Debug）：default / cf10k / motion / `--no-instance-cull` / `--voxel-world 1` 五组 `errors=0 warnings=0`、stderr 0 字节；全量回归 **96 项 ALL PASS**（`build/validation/20261126-092708`）；DocCheck PASS（documents=81 lines=18673）。
- 两套构建对照：MSBuild（`build`）与 Ninja（`build-ninja`）各跑一遍三档 + motion，读数一致。
- 坑：shader 少声明 `previousModel` 不报错、只把第 1 个之后的实例读成错位数据（靠读数逐位不变才证明 stride 对齐）；`tools/Validate.ps1` 的 configure 写死 `-G "Visual Studio 17 2022"`，不能指到 `build-ninja`（报 `generator ... Does not match the generator used previously`）；运行引擎会改 `config/engine.json` 的相机位姿，提交前要 `git checkout --`。
- 边界：本步没有消费者（P5-1 的 velocity 才读它）；`--rebuild-structure n` 时「上一帧」退化成「上次重建」，velocity 会算成 n 帧位移；30k 场景实例缓冲 20.2 → 26.0 MB。

> 收尾补丁（2026-11-26）：`shaders/mrt.frag` 的 `InstanceRecord` 补 `previousModel`；`kTerrainChunkInstanceStride` / `kVoxelBatchInstanceStride` 从 224 改 288（行内布局不变，多出的 64 字节保持 0）。漏改的后果是片元侧材质与地形/体素合批除第 0 行外全部读错位 —— 验证层抓不到，只能靠像素 A/B（`--streaming-world 2` 合批地形修前/修后 59.4% 像素不同）。补丁后 Debug 四组 `errors=0`、全量回归 **96 项 ALL PASS**（`build/validation/20261126-094557`）。

## P2 第十三步：反射视图自己的剔除与紧凑命令（A2 上半，2026-11-26）

- `SceneGpuBatch` 新增视图层：`kMaxViews = 2`、`ViewResources`（命令 / 帧数据 / 统计 / 组计数 / remap + 两个描述符集），`FrameResources` 只留两视图共享的实例与组表。
- `prepare` / `recordDraw` 变 view 0 薄包装，新增 `prepareView` / `recordDrawView`；结构上传只由 view 0 做（`uploadStructure = viewIndex == 0u && …`），反射只读同一份。
- 描述符池与写入按 `kFramesInFlight * kMaxViews` 扩；graphics set 的 binding 0 共享实例缓冲，binding 1 各指自己的 remap。
- 反射的 compute 剔除放进独立的无附件 pass `PlanarReflection.Cull`：塞进 G-Buffer pass 会报 `VUID-vkCmdDispatch-renderpass` 与 `VUID-vkCmdPipelineBarrier-shaderTileImageColorReadAccess-08718`（12 帧 96 条）。
- 门槛与主视图同一判据 `useGpuPath && hasInstances`；小场景反射继续走 CPU 逐实体。
- 读水：`[SceneGpu] reflection view | groups=103 instances=503 cull=on`；主视图 `gpuInst=0.91 (26680/29174)`、`submit/frame=460`。
- 逐像素：与 HEAD（反射走 CPU）比 1920×1080 差异 347 像素，HUD 外 8 个像素、差值 1/255。
- Debug 六组 `errors=0 warnings=0`、stderr 0；全量回归 **96 项** ALL PASS（`build/validation/20261126-102435`）。
- 坑：`config/engine.json` 被写回相机，`terrain-render` 会因相机沉到水下而缺 `GPU selection selfTest PASS` marker；跑回归前先还原该文件。
- 遗留：阴影视图未接（A2 下半）、反射视图的 stats 不回读。
## P2 第十四步：阴影视图自己的剔除与紧凑命令（A2 下半，2026-11-26）

- `SceneGpuBatch::kMaxViews` 2 → 5：0 主视图、1 平面反射、2/3/4 三个级联；`prepareView` 增加 `screenSpaceTest` 形参（级联关掉屏幕误差剔除），合并网格的间接绘制抽成公开的 `drawMergedIndirect`。
- 新 `shaders/shadow_gpu.vert`：从 set 3 的实例表 + remap 取模型矩阵，push constant 只留 `mat4 lightViewProjection`（64 字节）。
- `ShadowPass` 并存两条管线（逐模型 0 个描述符集 / GPU 批 set 3 + 64 字节 push），`Application::initAll()` 之后 `setSceneGpuBatch()` 注入。
- 三个级联的 `prepareView` 在进入渲染通道之前派发；渲染里每个级联一条 indirect，随后切回逐模型管线画地形/体素/动态物体。
- 验收：Debug 四组 `errors=0 warnings=0`、stderr 0；阴影 A/B 第 40 帧差 77,254 像素、δ≥8 仅 2,681（0.13%）且全在阴影边缘（纹素级舍入）；全量回归 **96 项** ALL PASS（`build/validation/20261126-111338`）。
- 坑：一条管线不能同时服务两条路径（`VUID-VkGraphicsPipelineCreateInfo-layout-07988`）；合并网格重建要按帧槽退役旧缓冲（否则 `InvalidCommandBuffer-VkBuffer`）。
- 边界：阴影视图用上一帧的组/实例表（视图 0 的 `prepare` 更晚），每帧重建的场景滞后一帧；地形/体素/动态物体仍走逐模型路径。
## P5-1：运动矢量进 G-Buffer（2026-11-26）

- `GBufferFormat::Velocity = VK_FORMAT_R16G16_SFLOAT`，G-Buffer 第 6 张附件（带 `TRANSFER_SRC`），单位是 UV 增量（NDC 的一半）。
- `GeometrySystem` / `VegetationPass` 的管线扩到 5 个颜色附件；`mrt.vert` 输出当前/上一帧裁剪位置，`mrt.frag` 写 `location = 4`；天空盒/网格/几何天空/植被显式写 0。
- `mrt.vert` 的 `GlobalUbo` 尾部补 `numLights` / `exposure` / `previousProjectionView`：std140 下后者必须落在偏移 144。
- 上一帧模型矩阵取自 `InstanceRecord::previousModel`（决策 64 铺的数据），其余路径恒等于当前矩阵。
- 验收：Debug 三组 `errors=0 warnings=0`；补齐反射 G-Buffer 的第 5 张后，`VUID-vkCmdDrawIndexed-Indirect-colorAttachmentCount-06179` 归零。
- 遗留：本步没有消费者，逐像素与「差分 < 0.5 像素」的判据留到 P5-2。
- 全量回归 96 项 ALL PASS（`build/validation/20261126-114143`），stderr 全 0。
- 反射视图的帧级统计：`readStats(frame, 1)` 累加到独立的 `reflectionTotals`，`logCullSummary()` 多打一行 `[SceneGpu] reflection summary | …`（实测 31/103 组、430 实例/帧、gpuInst 0.85）。
## P5-2：TAA 改读速度图 + YCoCg 方差夹制（2026-11-26）

- 重投影改为优先读 `velocityTex`（`previousUv = uv - velocity + previousJitterUv`），速度为 0 的像素（天空盒/网格/几何天空/植被）回退到矩阵重投影。
- 3×3 邻域在 YCoCg 里同时算 AABB 与 `mean ± 1.25σ`，两者取交集后夹历史；邻域同色时兜 1/255 最小宽度。
- TAA 的 set 1 扩到 4 个采样器（`binding = 3` = 速度图），`pass.read(gbVelocity)` 进图。
- 验收：Debug 两组 `errors=0 warnings=0`；运动场景离 GT 更近（mean 4.831 → 4.775，>16 像素 6.77% → 6.61%）；静态场景两版互差 mean 0.572。
- 待补：`--velocity-probe`（velocity vs CPU NDC < 0.5 像素）与时域方差统计两条量化判据。
- 全量回归 96 项 ALL PASS（`build/validation/20261126-122409`）。
## P5-2 验收补实：速度探针与两个开关（2026-11-26）

- `--velocity-probe`：TAA 片元阶段按 8×8 抽一格，把「速度图 vs 上一帧矩阵」的差以 1/32 像素累积进 16 字节 SSBO，CPU 每 30 帧读回并打印 `[Velocity] probe | pixels= meanDiff= maxDiff= | sampled=1/64 >0.5px=`。
- `--taa-matrix-reprojection`：强制回到矩阵重投影，兼作 A/B 与回退开关；`Push` 的两个 pad 槽因此变成 `reprojectionMode` / `probeEnabled`（结构体仍 32 字节）。
- 静态场景 maxDiff 0.487 px、`>0.5 px` 0.00% —— 判据达标，且这 0.48 px 是 `R16G16_SFLOAT` 的量化下限（半精度 × 1920 宽）。
- 运动场景 meanDiff 1.2 px、76%~80% 采样点 > 0.5 px；但离 GT 只改善 1.2% / 2.4%，因为矩阵路径已经在用 `previousModel`。
- 「静态区域时域方差 −30%」**未达成**：第 40/44 帧整帧时域差 2.395（速度）vs 2.370（矩阵），被运动立方体主导；机理记在决策 68 的补测段。
- Debug 三组（静态 / 回退 / 运动 + 探针）`errors=0 warnings=0`、stderr 0 字节。

- 全量回归（2026-11-26，Debug）**96 项 ALL PASS**（`build/validation/20261126-125624`），stderr 全 0 字节；DocCheck PASS（documents=82 lines=19016）。

## P5-3：薄几何/去遮挡检测（邻域按世界半径过滤，2026-11-26）

- 邻域从 3×3 全收换成 5×5 十字 13 抽头；每抽头读 G-Buffer 世界位置，半径超出容差的抽头直接丢弃。
- 只用有效抽头算 `AABB ∩ (mean ± 1.0σ)`（σ 系数从 1.25 收到 1.0）；覆盖率 `validTaps/taps` 线性地把历史权重压到 0.45~1.0 倍。
- `--taa-classic-kernel` 是回退开关；`Push` 的两个 float 槽合并成 `uint taaFlags`（1 矩阵 / 2 探针 / 4 经典），结构体仍 32 字节。
- 读数：植被薄几何 mean 1.339 → 1.300（−2.9%）、`>16` 1.64% → 1.44%（−12.2%）；静态与运动立方体 mean 略差 0.8%~1.1%、`>16` 略好 1.1%~3.0%。
- Debug 四组 `errors=0 warnings=0`、stderr 0 字节。

- 全量回归（2026-11-26，Debug）**96 项 ALL PASS**（`build/validation/20261126-131220`），stderr 全 0 字节；DocCheck PASS（documents=82 lines=19076）。
## P5-5：`ITemporalUpscaler` 接口，TAA 接入（2026-11-26）

- 新增 `src/Render/TemporalUpscaler.h`：`TemporalUpscalerInputs` 声明输入（颜色/世界位置/历史/速度/深度），`ITemporalUpscaler` 定义 `upscalerName` / `isTemporal` / `getInputs` / `prepareFrame` / `getOutput` / `resize`。
- `TAAPass` 同时继承 `IRenderPass` 与 `ITemporalUpscaler`；`prepareFrame`、`resize` 签名本来就一致，加 `override` 即可，`getOutput` 返回 `resources.taaOutput[frame]`。
- `Application` 新增 `ITemporalUpscaler* temporalUpscaler`，初始化时指向 TAA 并打一行 `[Temporal] upscaler=taa temporal=1 inputs=color+worldPos+history+velocity`；每帧取抖动改走接口。
- A/B（`taa.enabled=true`，第 35 帧）：改前 HEAD 二进制 vs 新二进制，1920×1080 只有 155 个像素不同、全在 HUD 的 FPS 文字里，HUD 外 0 个像素。
- Debug 三组（默认 / `--no-taa` / 运动立方体）`errors=0 warnings=0`、stderr 0 字节。

- 全量回归（2026-11-26，Debug）**96 项 ALL PASS**（`build/validation/build/validation/20261126-133227`），stderr 全 0 字节；DocCheck PASS（documents=82 lines=19133）。

## P5-4：运动模糊改读速度图（2026-11-26）

- `PresentPass` 的 bloom / no-bloom 两个 set 1 布局各加一个速度图采样器（binding 3 / 2，最近邻），并 `pass.read(resources.gbVelocity[frame])` 进图。
- `present.frag` / `present_no_bloom.frag` 的 `CameraMotionVector` 换成 `MotionVector`：速度图非零就用它，为零的像素（天空盒/网格/几何天空/植被）回退到上一帧 VP 的相机重投影。
- 回退开关 `--motion-blur-matrix`（`Push.pad` 改名 `motionBlurMatrix`）退回 P5-4 之前的全屏相机速度。
- 读数：静态场景两条路径逐像素一致（HUD 外 0 个像素差异）；运动立方体场景 270,179 像素不同（13.029%）、δ≥8 的 2.261%，差异集中在旋转立方体轮廓与塔楼细栏杆上。
- Debug 四组（默认 / 运动 / 运动 + 回退 / `--no-bloom`）`errors=0 warnings=0`、stderr 0 字节。

- 全量回归（2026-11-26，Debug）**96 项 ALL PASS**（`build/validation/build/validation/20261126-135254`），stderr 全 0 字节；DocCheck PASS（documents=82 lines=19198）。

## P3 第零步：hitch 尺子与 P3 基线（2026-11-26）

- `src/RHI/FrameStats.cpp` 增加 60 帧 hitch 窗口：「最长 / 中位」超过 3 倍记一次违规；`report()` 多打 `[FrameTime] hitch | window=60 limit=3.00x windows= violations= worst= (max= median=)`。
- `selfTest()` 覆盖两个窗口：第 40 帧慢 4 倍 → 1 窗 1 违规、worst∈[3.9,4.1]；第二窗全等 → 窗口数 2、违规仍 1、最差不被覆盖。
- 基线（Release，`--cube-field 10000`，240 帧）：`pipelineBinds/frame=27.5 redundant=9.5 (34.5%)`、`[StateCache] saved=34.5%`、`barriers 37.1 calls / 27.0 entries`、median 6.62 ms / p95 8.38 / max 19.80、**hitch windows=4 violations=0 worst=2.54x**。
- 结论：P3 第二条验收现在就达标；第一条「状态切换 −40%」的 34.5% 已被 T-09 的 `StateCache` 吃掉，剩余冗余是跨 pass 与顶点/索引缓冲两类，排序消不掉。
- 结论：P3-4 的「首用即建」不成立 —— 管线都在 `initAll()` 建好，PSO 预热只影响启动时间。
- Debug 同场景 `hitch violations=1 worst=12.32x (max=112.18ms)`，是首帧冷启动，判据只在 Release 上用。

## P3 第二步：StateCache 覆盖顶点/索引缓冲（P3-2，2026-11-26）

- `src/RHI/StateCache.{h,cpp}`：`Slot` 增加顶点/索引缓冲的「上次绑的是谁」，新增 `bindVertexBuffer` / `bindIndexBuffer`，规则与管线一致（未登记的命令缓冲照发、`--no-pipeline-cache` 整体回退）。
- `Stats` 增加六个计数，`report()` 多打 `[StateCache] buffers | vertexBinds/frame= issued= skipped= (..%) | indexBinds/frame= ...`。
- 接入四处：`src/Scene/Model.cpp` 的 `Model::bind()`、`src/Render/GeometrySystem.cpp` 的 arena 绑定（3 处）、`src/Render/SceneGpuBatch.cpp` 的合并网格绑定（2 处）、`src/Render/ShadowPass.cpp` 的地形 arena 顶点绑定（2 处）。
- 读数（Release）：地形流式场景顶点 binds 31.5 → 12.9（省 59.0%）、索引 28.5 → 8.0（省 72.1%）；cube-field 与默认场景都是 5.0 → 3.0（省 40%）。
- 画面：默认 vs `--no-pipeline-cache` 第 60 帧 1920×1080 只差 274 像素，全在 HUD 的 FPS 文字上，面板外 0。
- 验证：Debug 五组 `errors=0 warnings=0`、stderr 0 字节；全量回归 96 项 ALL PASS（`build/validation/20261126-142524`）；DocCheck PASS（documents=82 lines=19346）。
- 未接入：`ShadowPass` 的地形 arena 索引绑定（收益小，留给需要时）。

## P3 第五步：参数块与绑定号交给构建期反射（P3-5，2026-11-26）

- 几何 pass 的 `SimplePushConstantData`（224 字节）改由 `mrt.vert.reflect.h` / `mrt.frag.reflect.h` 锁：3 条块大小 + 21 条成员偏移；管线布局与 6 处 `vkCmdPushConstants` 的大小直接用 `kPushBlockSize`。
- 光照 pass 的 set 0 改由 `lighting.frag.reflect.h` 锁：`sizeof(GlobalUbo) == 480` + 14 条成员偏移；`bindings[0]/[10]/[11]/[19]` 取 `kUboBinding` / `kMaterialFactorsBinding` / `kShadowMapsBinding` / `kBinding19Binding`，贴图 1~9 与聚簇 15~18 用「起点 + 连续性断言」驱动循环。
- 只改这两处：set 0 布局与 `GlobalUbo` 全引擎各一份，几何 push 结构体也只有一个 —— 逐 Pass 复制断言只会把「手写第二份真值」换个形状。
- 验收：编译期全绿；Debug 四组（流式 / 运动立方体 / 体素 / 300 盏灯）`errors=0 warnings=0`、stderr 0；读数与 P3 第二步逐位一致（`pipelineBinds 18.5 / redundant 35.1%`、顶点与索引各 40.0% 命中）；全量回归 96 项 ALL PASS；DocCheck PASS（documents=82 lines=19441）。
- 边界：描述符类型/数量仍手写（反射头有 `k<Name>Count`，留给下一步）；`kBinding16`~`kBinding19` 是无名绑定，只锁数字不加语义。

## P3 第六步：描述符类型与数量交给反射（P3-5 第二步，2026-11-26）

- `tools/SpirvReflect.cpp` 在每个 `k<Id>Count` 之后多生成一行 `k<Id>Kind`，把描述符种类编码成整数（`sampler 1 / combinedImageSampler 2 / image 3 / uniformBuffer 4 / storageBuffer 5 / unknown 6`，`0` 是「未映射」哨兵）。
- 新增 `src/RHI/DescriptorReflect.h`：`kKind*` 常量 + `constexpr VkDescriptorType descriptorTypeOf(uint32_t)` + `template <uint32_t Kind> kDescriptorType`。未映射映射到 `VK_DESCRIPTOR_TYPE_MAX_ENUM`，所以认不出的种类不会悄悄变成 `UNIFORM_BUFFER`。
- 三处调用点改成「类型 + 数量都取自反射」：`DescriptorManager::createGlobalLayout()`（set 0/1/2）、`SceneGpuBatch` 的计算布局（binding 0~3、5、6~7）与 set 3 实例布局（binding 0/1）。
- 断言网：set 0 的 8 条 `kDescriptorType<…Kind> == VK_DESCRIPTOR_TYPE_*` + 5 条数量；计算侧 7 条类型 + 编号断言（0/1/2/3/5/6/7，4 号留给已退役的 Hi-Z）；set 3 的 2 条类型 + 2 条数量 + `kBinding0Binding == 0 && kBinding1Binding == 1`。
- 验证：Release 2.1 s / Debug 2.6 s 构建通过；Debug 5 组（流式、运动立方体、体素、300 盏灯、300 盏灯 + 聚簇）全部 `errors=0 warnings=0`、stderr 0 字节；Release 读数与 P3 第二步逐位一致（管线 18.5/35.1%、顶点与索引各 40.0%）；全量回归 96 项 ALL PASS（`build/validation/20261126-151226`）。
- 留下的唯一手写量：set 1 的 4 个 bindless 材质数组按运行期 `capacity` 申请（反射侧 `Count = 0`，因为 shader 声明的是运行期数组）。

## P4 第零步：给阴影 Pass 立一把「每级联 GPU 时间」的尺子（P4，2026-11-26）

- P4 的验收有两条是时间比值（静态「阴影 Pass 的 GPU 时间下降 ≥ 60%」、动态「≤ CSM 的 1.5 倍」），但引擎现成的 `GpuTimer` 只按 pass 打一对时间戳，一整条 Shadow pass 只给一个总数 —— 三级联里某一级塌了会被平均掉。因此 `src/Render/ShadowPass.{h,cpp}` 自带最小计时：每帧槽 3 级联 × 2 个 `VK_QUERY_TYPE_TIMESTAMP`（池 `kFramesInFlight × 6 = 12`），`kTimingReportInterval = 60`。
- 落点：进 `VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT`、出 `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT`；读回放在**下一轮同帧槽**的开头（先 `vkGetQueryPoolResults(… 64_BIT | WAIT_BIT)` 再 `vkCmdResetQueryPool`，顺序反了读数恒为 0）。每 60 帧一行 `[Shadow] timing | cascade0=…ms cascade1=…ms cascade2=…ms total=…ms | avg(60 frames)`；退出时 `reportTimingSummary()` 先 `vkDeviceWaitIdle` 再打 `[Shadow] timing summary | frames=N | … | min=… max=…`。
- 开关 `--stats-shadow-timing`（`src/Core/Diagnostics.h` 的 `Options::statsShadowTiming` + `main.cpp` 解析 + `src/Core/CliCatalog.cpp` 一条「剖析」），沿用 `TINY_ENABLE_GPU_TIMING` 编译期门控；不开时不建池，`timingQueryCount()` 计进 P0-6 的零开销守卫，`[Diag] zero-overhead guard` 多一列 `shadowQueries=`。
- CSM 基线（Release，`--selftest 300 --stats-shadow-timing --hidden`，三次重复逐位一致）：静态 Sponza（逐模型路径 309 draw）`0.041 / 0.029 / 0.040 → total=0.110ms`（min 0.098 / max 0.129）；`--cube-field 500`（GPU 合并间接）`0.014 / 0.018 / 0.011 → 0.043ms`；`--cube-field 500 --cube-field-motion 2000` `0.015 / 0.019 / 0.012 → 0.045ms`；标定 `--cube-field 4000` → `0.077ms`。整帧 4.29ms（233 FPS）。
- 读数带来三个结论：阴影只占整帧约 2.5%（「−60%」在 0.1ms 的基数上是 0.07ms 绝对量，验收需要更重的基准场景）；同一场景 GPU 合并路径比逐模型 309 draw 快 2.5 倍而三角形数相同（基线大头是提交/驱动开销，不是像素带宽）；动态与静态立方体同值（CSM 每帧全量重画，与「场景静态」这个标签无关）。
- 验证：Debug 六组（默认 / `--cube-field 10000 --cube-field-motion 500` / `--streaming-world 2 --gpu-scene-external 400` / `--voxel-world 1` / `--light-stress 300` / `--streaming-world 2 --streaming-fly 60`）全部 `errors=0 warnings=0`、stderr 0 字节；`--no-shadows` 降级为 `frames=0`；守卫关时 `PASS | shadowQueries=0`、开时 `SKIP | shadowQueries=12`。全量回归 96 项 ALL PASS；DocCheck PASS。

## P4-1：CSM 提到 4096 重立基线 + 稀疏页分配器（P4-1，2026-11-26）

- 第零步把验收架在 0.043~0.110 ms 的基数上（整帧 4.29 ms 的 2.5%），「−60%」只有 0.03~0.07 ms 的绝对量。用户裁决（2026-11-26）：先试网上的重型场景，拿不到就把 CSM 分辨率 2048 → 4096。实测 curl 能出网但候选全落空（Crytek Sponza 包与 Sun Temple 都 404，Khronos 新仓库里唯一的重型场景就是引擎已内置的 Sponza），Bistro / San Miguel 是 0.4~3 GB 的 OBJ 包还要手写场景 json → 走 4096（决策 77）。
- 4096 基线（Release，`--stats-shadow-timing`，每场景三次重复逐位一致）：静态 Sponza `0.058 / 0.063 / 0.083 → 0.204 ms`（min 0.190 / max 0.242）、`--cube-field 500` 0.076、`--cube-field 4000` 0.135、`--cube-field 20000` 0.381、动态 `--cube-field 20000 --cube-field-motion 2000` 0.442。像素数涨 4 倍、读数只涨 1.8 倍 —— 与第零步第二个结论一致（大头是提交/驱动，不是像素带宽）。
- P4-1 本体：新增 `src/Render/SparsePageAllocator.{h,cpp}`（101 + 386 行）。单图集、定长 128² 页、页号即物理索引、uint 环形空闲队列（FIFO 复用、O(1) 不扫描）、每页版本号（0 = 从未分发，复用时自增，页表靠它判内容失效）、脏位图 + 标记顺序列表（去重）、`validate()` 校验全部不变式（队列长度 + 活跃页数 = 总页数、队列无重复、活跃页不出现在队列里、位图与计数一致）。
- 两套自检：`selfTest()` 每次启动跑（64 页、线性分配 / FIFO 复用 / 版本号 / 双重释放 / 脏页去重 / 无泄漏六个确定性场景）；`stressTest()` 由 `--page-alloc-selftest` 触发（20 万次随机操作，释放概率 = 当前占用率让活跃页数在容量一半附近无界游走，再压一段「几乎全满 + 每 97 次释放一个」；与一份独立数组口径逐项对账，收尾先全释放再全分配，证明无泄漏、无重叠）。
- 读数：Release `ops=200000 pages=4096 alloc+free=8.3 ns/op`、`peak=4096`、`reuse=99050`、`exhausted=5996`；Debug 43.2~47.5 ns/op。4096 页全量重分配约 34 µs，所以 CPU 侧分配够用，GPU 侧 `page_alloc.comp` 推迟到 P4-4（那时才有消费者，现在写就是无法验证的死代码）。
- 验证：Debug 六组（默认 / `--page-alloc-selftest` / `--cube-field 4000` / `--streaming-world 2` / `--voxel-world 1` / `--no-shadows`）全部 `errors=0 warnings=0`、stderr 0 字节、exit=0；不带开关时启动自检静默通过。全量回归 96 项 ALL PASS（build/validation/20261126-161321，日志 201 行，FAIL=0）；DocCheck PASS。

## P4-5：阴影复用合并网格的可见实例表（P4-5，2026-11-26）

- 阴影 Pass 此前 CPU 逐实体 × 逐子网格提交：Sponza 一个实体 103 个子网格 × 3 级联 = 309 次 draw、零剔除。P2 第六步已经把静态几何合并成一块缓冲、每帧 compute 剔出紧凑间接命令，视图槽 2/3/4 一直空着 —— 这次把它们接上。
- 新判据 `SceneGpuBatch::isShadowBatchReady()`（`available && mergedActive && mergedMesh.valid && !instanceScratch.empty()`），**故意不吃** `gpuSceneMinInstances` 门槛（默认 256，Sponza 只有 103）：主视图在小场景逐子网格更省，但阴影是每级联重画一遍，门槛不成立。逐模型路径的跳过判据改成 `isEntityBatched()`，与 `buildInstances` 的 collectView 资格逐条同源。
- `ShadowPass::recordCascade` 每级联 `prepareView(视图 kShadowViewBase + cascade)` → 绑实例表 → push 64 字节 → 一条 `drawMergedIndirect`；`static_assert(kShadowViewBase + kCascadeCount <= kMaxViews)` 锁视图槽。回退开关 `--no-shadow-batch`（`FrameInfo::Settings::shadowGpuBatch`）。
- **顺手修掉一个老 bug**：逐模型阴影路径整轮只 push 一次 `world->matrix`，漏了 glTF 节点矩阵。Sponza 子网格顶点活在节点局部空间（0.008 缩放、原始坐标 449~541），于是被放大 125 倍画到离光源相机约 700 单位处、糊满整张 4096²（落盘读数 `mean=0.795`、覆盖 9,023,488 texel）。合并路径（`SceneGpuBatch.cpp:1266`）与主视图 F4（`GeometrySystem.cpp:1241-1255`）都乘过节点矩阵，只有这里漏了 → 此前记的「0.204 ms」是画错地图的开销，真实基线是 0.087 ms。
- 读数（Release 300 帧，三次一致）：静态 Sponza 0.087 → 0.063~0.066 ms（−24~28%）；`--terrain-test` 0.183 → 0.135；`--voxel-world 1` 0.083 → 0.066；`--light-stress 300` 0.087 → 0.063；`--streaming-world 2` 0.249 → 0.244（地形主导）。验收门槛②「静态 −60%」未达成 —— 基数修正后只到 −28%，要拿到 60% 得靠 P4-3/P4-4 的页标记跳过。
- 像素等价：`--terrain-test --no-water --no-ssr --no-taa` 第 40 帧 A/B 差 162 像素、Sponza 差 233 像素，bbox 全是 FPS 文字框 `(109,119)-(157,129)`。Debug 七组 `errors=0 warnings=0`、stderr 0 字节；守卫不带开关 PASS；全量回归 96 项 ALL PASS；DocCheck PASS。
- 顺带记录一个场景问题：默认相机在 `(-182.5, 6.69, 52.63)`、Sponza 世界中心在 `(-0.48, 5.21, -0.31)`，相距约 190 单位、远超 90 m 阴影距离 → 该场景的级联阴影本来就是空的（历史遗留，待收拾）。

## P4-2：虚拟阴影图先立资源形状（P4-2，2026-11-26）

- 新增 `src/Render/VirtualShadowMap.{h,cpp}`：一张 8192² 图集切 4096 张 128² 页、每帧槽一块 12 KiB 页表（3 个 clipmap × 32² entry）、每页瓦片里横排 7 级 HZB（64+32+16+8+4+2+1 = 127/128 texel）。
- 布局算术全部做成 `static` 函数 + 启动自检八项整数断言（图集坐标 / 页表索引 / HZB 连续性 / 3072 页预算 / stride 12288），把「布局错」与「P4-3/P4-4 的剔除、标记错」分开 —— 这两类错误的症状都是「阴影缺一块」。
- 显存只在 `--dump-vsm-resources` 时才建：depth D32 256.0 MiB + hzb RG16F 256.0 MiB = 512.0 MiB，页表 24.0 KiB。默认只建 CPU 侧（页分配器 + 页表镜像），因为 P4-2 之后还没有采样方，建满 512 MiB 既验证不了正确性，又会在 96 个进程的回归里反复分配。零开销守卫新增 `| vsm=<bytes>B` 一列，开关关着必须是 0 B。
- 为什么横排不进 mip 链：VSM 的 HZB 按页重算（脏页粒度是页），必须让一页的七级落在同一块连续 texel 里；mip 链既多 8/7 的显存，又没法独立寻址 128² 瓦片。
- 两个坑：①带开关跑完进程以 `0xC0000005` 收场 —— `Application::run()` 在 `:1450` 就 `vulkanDevice.reset()`，成员的析构晚于它，得在 `vulkanDevice.reset()` 之前显式 `virtualShadowMap->destroy()`；②`main.cpp(531): fatal error C1061: 编译器限制: 块嵌套太深` —— 参数解析那条 `else if` 链已顶到 MSVC 上限，启动型开关要写成链前的早退块。
- 验证：Debug 六组（默认 / `--dump-vsm-resources` / `--page-alloc-selftest` / `--cube-field 4000` / `--terrain-test` / `--no-shadows`）全部 `errors=0 warnings=0`、stderr 0 字节；全量回归 96 项 ALL PASS（build/validation/20261126-175133，日志 202 行，FAIL=0）；DocCheck PASS（documents=82 lines=19893）。读数不变（本步不进帧循环）。

## P4-3：三级 clipmap 与页对齐滚动（P4-3，2026-11-26）

- **尺度**：级比 4，三级覆盖 4.8 / 19.2 / 76.8 米，每级 32 x 32 页 = 4096 texel。
  第 0 级 853.3 texel/m，对 CSM 的 103.3 texel/m 是 **8.26 倍**，正好压住验收①的 8 倍门槛。
- **页网格**：每页 128 texel，所以 pageWorldSize = 0.150 / 0.60 / 2.40 m。相机位置拆到光空间
  两条直角轴上分别吸附到 pageWorldSize 整数倍（`snapToPageGrid()`），级中心只会整页跳。
- **矩阵**：`computeClipmapLevel()` 手写正交投影，深度 `z_ndc = (-z_view - r) / (2r)`，
  与 `ShadowPass::buildCascade()` 同一套约定；r 取外接球半径，斜着看也不裁。
- **证据**：静态 130 帧 `scrolls=0 aligned=1`；`--streaming-fly 60` 的 200 帧里每 60 帧
  `scrolls` 增 180（三级 x 60 帧，每帧都跨页）且始终 `aligned=1` —— 位移严格是页边长的整数倍。
- **零开销**：只有 `--dump-vsm-resources`（真的建了图集）才算 clipmap；默认路径输出与 P4-2 一致，
  守卫仍是 `vsm=0B`。
- **读数**：不变（`total=0.065ms`，改前 0.064）。这一步不画任何东西，与预期一致。

## P4-4：页标记（三条失效条件换一张脏页位图）（P4-4，2026-11-26）

- 形状：脏页位图每级 16 个 `uint64` = 1024 位，三级共 384 B，每帧清零重算，纯 CPU。
- 三条失效条件：光源方向变（全脏）/ 级中心整页滚动（整级脏）/ 投影者 `version` 变（只脏它盖住的页）。`version` = 变换矩阵 16 个 float 的 FNV 哈希 ^ `alphaMasked` ^ `alphaCutoff`。
- 页范围换算 `pageRangeForBounds()`：世界 AABB 投到光空间两条轴，除页边长后 `floor` 再裁到 `0..31`；整块在级外返回 false。
- 投影者采集 `ShadowPass::markVirtualShadowPages()`：逐子网格取局部包围盒（`subMesh.hasBounds` / `getNodeBounds` / 模型整体），8 个角过 `world->matrix * getNodeWorldMatrix(node)`；103 个子网格 = 103 个投影者。
- 读数：静态 130 帧稳态 `dirty=0/3072`（这是 P4-4b 跳过绘制、拿下验收②60% 的来源）；临时探针下单个小投影者每帧变身份 `dirty=6~8/3072`、光方向每帧转 0.002 rad `dirty=3072 light=1`、飞行 `scroll=3 dirty=3072`。
- 门控与验证：只在 `--dump-vsm-resources` 下执行（默认路径 `[VSM]` 行 0 条、守卫 `vsm=0B`）；Debug 七组 `errors=0 warnings=0`、stderr 0 字节；全量回归与 DocCheck 见决策 82 的验收表。

## P4-4b：把脏页画进图集（P4-4b，2026-11-27）

- 图集布局改成按级分块：8192² = 2 x 2 块 4096²，前 3 块给三级 clipmap、第 4 块空着；全局页号 = 级号 x 1024 + 级内页号。这样一整级在图上是一块连续矩形。
- `ShadowPass::recordVirtualShadowPages()` 三档执行：0 脏页 → 一条命令不发；某一级 1024 页全脏 → 一条全级绘制（`level.lightViewProjection` + 4096² viewport）；否则逐脏页（CSR 分桶 + 每页 viewport/scissor + `pageViewProjection`）。
- 投影者采集与页标记共用一次遍历，`PageCaster` 与 `CasterBounds` 按下标对齐；一次 `vkCmdBeginRendering` 覆盖整张图集，`loadOp` 在全脏时 `CLEAR`、否则 `LOAD`。
- 读数：飞行场景逐页路径 225,982 / 27,310 / 20,238 draws，整级一条后 309 / 184 / 93；地形场景 frame=1 `draws=15` 之后 `dirty=0` 一条命令不发；静态 Sponza 因相机离几何 190 m 而 `draws=0`（几何不在 clipmap 里）。
- 验证：Debug 七组 `errors=0 warnings=0`、stderr 0 字节；守卫两态；全量回归与 DocCheck 见决策 83 的验收表。
- 已知缺口：外部实例（`--cube-field`、粒子）不在 `MeshComponent` 里，标不到也画不到；图集内容还没有采样者（P4-6 才接）。

## P4-6：页表采样接进着色器（P4-6，2026-11-27）

- `shaders/lighting.frag` 新增 `SampleVirtualShadow(fragPosWorld, N, NdotL)`：`vsmParams.x < 0.5` 返回 -1（回退 CSM），否则按「能覆盖且最细」选级、查页表 entry、3 x 3 tap 返回 `lit / 9.0`；`CalcDirectionalLight` 里 `if (vsm >= 0.0) shadow = vsm;` 直接顶替 CSM 的 `SampleShadow`。`GlobalUbo` 尾部加 `vsmMatrices[3]` / `vsmLevels[3]` / `vsmParams`，`sizeof == 736` 由四条 `static_assert` 钉住。
- 描述符 set 0 新增 binding 20（8192^2 D32 图集，`COMBINED_IMAGE_SAMPLER`）与 21（每帧槽 12 KiB 页表，`STORAGE_BUFFER`）；未启用 VSM 时绑 2D 白替身 + 材质因子缓冲。
- 两处结构性修正：1）每级光相机沿光线退 90 m、近平面贴相机（`z_ndc = t/depthRange`），否则第 0 级只有 8.3 m 厚的深度壳，沿光线挡住它的屋顶全被近平面裁掉、整片判受光；2）bias 从固定 0.001 换成「按级 texel 世界尺寸 x 1.5~4」，`depthRange` 由合并 VP 的 z 行长度反解 1/D，不加 UBO 字段。
- 三个坑：构造里就建好的全局描述符把 binding 20 绑成 CSM 的**比较采样器**（sampler2D 采样恒 1.0 → 整幅无阴影，`vsm-nosh` 只剩 214 px 的文字框差）；回退路径把 `2D_ARRAY` 视图写进 sampler2D（`VUID-vkCmdDraw-viewType-07752`）；`ReflectionPass` 自建的 global set 没写 20/21（开 SSR 才 `VUID-vkCmdDraw-None-08114`）。
- 验收：texel 密度 8.26 倍不变；图集有 caster 剪影、覆盖 96.2%、页表无 `0xFFFFFFFF`、未覆盖 0 px；VSM 与 CSM 分类 1,619,707 px 对 1,619,707 px（`csm-only=0` / `vsm-only=0`）；Debug 七组 `errors=0 warnings=0`、stderr 0 字节；全量回归 97 项 ALL PASS（build/validation/20261127-150426）；DocCheck PASS。
- **本场景量不出像素级阴影差**：方向光只占画面约 4%（清零 83.18 -> 79.46），Sponza 是封闭室内、可见表面 100% 判阴影，所以 `vsm-csm` 恒为 0 是正确结果。基于像素差的判据在这种场景下不适用，替代证据见决策 84。
- 已知缺口不变：外部实例不进图集（P4-4c）；76.8~90 m 由 CSM 兜底；图集跨帧槽共用。

## P4 验收②：VSM 替代 CSM 的阴影 Pass 时间（2026-11-30）

- 新增 `--no-csm`（`FrameInfo::Settings::csmEnabled` 默认 true + `FirstApp::setCsmEnabled(bool)` + `ShadowPass::recordCascade()` 开头早退 + CLI 剖析组一行）：只停 CSM 级联绘制、VSM 照跑，用来量「VSM 替代 CSM 之后」的阴影 Pass。只用于计时，画面不正确（76.8 m 外与外部实例没有阴影）。
- 读数（Release，`--selftest 120 --hidden --no-taa`，跳过前 5 帧、3 次中位数）：静态 Sponza CSM 0.1316 ms → `--vsm --no-csm` 0.0693 ms（−47.3%）；`--terrain-test` CSM 0.2090 ms → 0.0727 ms（−65.2%）；`--no-shadows` 0.0000 ms。分级联口径（`--stats-shadow-timing`）CSM `total=0.070ms`（0.020 / 0.028 / 0.022）→ `--vsm --no-csm` 全 0.000 ms。
- 结论：绘制部分下降约 100%；端到端地形 −65.2% 达标、静态 Sponza −47.3% 未达 60%，缺口是 pass 边界上约 0.069 ms 的固定开销（CSM 与 VSM 全停时读数不变），静态 Sponza 理论上限 −47.6%。详见决策 86。
- 附带结论：当前 `--vsm` 是叠加而不是替换（VSM 多花 0.0004 ms，CSM 一分没省），退役 CSM 还卡在 P4-4c 外部实例与 76.8 m 外远场。

## P4-4c：外部实例进入 VSM 页标记与绘制（P4-4c，2026-11-30）

- 现象：`--cube-field 4000 --cube-field-motion 200 --vsm` 的页绘制计数是 `draws=0` —— `SceneGpuBatch` 的外部实例不在实体树里，页标记与页绘制都遍历不到；CSM 却能画出它们的阴影，A/B 于是不是「等价画面更省」。
- 做法：`SceneGpuBatch` 暴露 `getExternalInstances()`；`ShadowPass` 在 ECS 循环之后追加一遍外部实例（跳过空模型 / 空子网格 / 地形块，包围盒按模型级或节点级取，实例矩阵乘节点变换），投影者 id 用 `kExternalCasterIdBase = 0x80000000u` + 实例下标，与 ECS 的「实体号 x 64 + 子网格号」分家；`PageCaster::model` 改 `const Model*`。
- 读数：4000 立方体从 `casters=103 draws=0` 变成 `casters=4000 dirty=259/3072 draws=15020`（`frame=121` 是 15,102、`fast=0`）；qa 场景 + 800 立方体 `casters=800 dirty=12/3072 draws=1216`。
- 覆盖：VSM 的阴影像素随立方体数从 7,536 px 增到 53,011 px，CSM 停在 19,269 px；CSM 逐模型慢路径只有 3,557 px，说明缺口在 CSM 的粗图与 bias，不在 P4-5 的合并批次。
- 验证：八组全部 `errors=0 warnings=0`、全量回归 96 项全过（`build/validation/20261130-102845`）、DocCheck PASS（决策 87）。

## P4-4d：第 4 级 clipmap 接住远场（P4-4d，2026-11-30）

- 三级 clipmap 只到 76.8 米，比 CSM 的 90 米阴影距离短 13.2 米，远场归属一直是 CSM 退役不了的原因。这一步把 `kClipmapLevels` 从 3 改成 4，第 4 级 307.2 米（±153.6 米）把 CSM 的整个距离包住。
- 图集不扩建：8192² 的 2 x 2 块里第 4 块本来就空着，这一级正好落进去，显存仍是 512.0 MiB；页表从 12 KiB 涨到 16 KiB / 帧槽，`sizeof(GlobalUbo)` 736 → 816。
- 自检从「3072 用 + 1024 空」改成「4096 全填满」，新增 307.2 米与级比断言；`[VSM] pages` / `clipmap` / `draw` 三行改成按级循环打印，`clipmap=4 levels x 32x32 pages = 4096 used / 0 spare`。
- 远场等价：`--vsm` 与 `--vsm --no-csm` 在 7 块板与三面墙两个场景里只差 FPS 数字框的 222 px；三面墙场景里 CSM 在 90 米外一块影子都画不出（0 块，而 VSM 有 3 块）。
- Debug 九组 + 全量回归 + DocCheck 全绿（决策 88）。

## P4-4e：VSM 接管方向光阴影（P4-4e，2026-11-30）

- 默认值反转：`EngineSettings::vsmEnabled` 默认 `true`、`csmEnabled` 默认 `false`；`DiagnosticsOptions::vsm` 与 `main.cpp` 同步成默认真，`--no-vsm` 是回退。两者在 `FirstApp::setVsmEnabled` 里绑成互斥（`settings.csmEnabled = !enabled`），不会出现两条路径都不画、或都画一遍的中间态。
- 着色器侧用 `shadowFilterParams.y`（原本的保留位）判定本帧是否画了 CSM：CSM 关掉时那三张级联图这一帧没有被渲染，`SampleShadow` 整条跳过、直接用 VSM 的结果。
- HZB 图集默认不建（`VirtualShadowMap::init(bool allocateResources, bool allocateHzb = false)`，只有 `--dump-vsm-resources` 才分配）：它至今没有消费者，却一直占 256 MiB。默认显存 512.0 → 256.0 MiB。
- 零开销守卫不再把 VSM 当调试资源：默认配置打出 `zero-overhead guard PASS` 与 `vsm=268468224B`；`--no-vsm` 下 `vsm=0B`。
- 读数（Release，跳前 5 帧、三次取中位数）：阴影 Pass 静态 Sponza 0.1303 → **0.0677 ms（−48.1%）**、`--terrain-test` 0.2004 → **0.0683 ms（−65.9%）**；`--no-shadows` 0.0000 ms。
- 画面等价：Sponza 中庭默认 vs `--no-vsm` 差 >8 只有 78 / 518400（0.015%）；`qa-farfield` 差 0.25%（掉的是 CSM 90 米外本来就没有的那部分影子）；`qa-shadow` 差 0.03%。
- 十组验证全绿（新增第 10 组 `--no-vsm` 回退）+ 全量回归 96 项 ALL PASS + DocCheck PASS。见决策 89。

## P6 启动：先冻结格式，再谈几何（P6，2026-11-30，决策 91~93）

- P6 拆三波：第一波只交 P6-1（离线切分）+ P6-2（打包往返）；第二波同时开 P6-3（簇剔除）与 P3 命令表；第三波才接运行时。理由是格式是别人写代码的依据，先改格式后改消费端，返工成本全落在集成侧。
- 交付物：`tools/meshlet/`（切分）与 `src/Render/Meshlet.{h}`、`MeshletAsset.{h,cpp}`、`MeshletPacking.cpp`（格式与往返）。`clusters.idx` v1 冻结为 32 B 文件头（magic `0x4C43534D` / version 1 / clusterCount / vertexCount / indexCount / lodCount / sourceTriangles / fileFlags）+ 48 B x 簇 + 12 B x 顶点 + u8 x 索引。
- teapot 资产 21 簇 / 17,927 B；`--meshlet-asset` 打印装载统计（clusters / vertices / indices / lods / sourceTriangles）。

## P6-2：打包位域往返 9861 条断言（P6-2，2026-11-30）

- `--meshlet-selftest`：v1 往返 576/576 用例通过、拒绝路径 13/13 pack + 7/7 unpack，checks 9861 failures 0（纯 CPU，不建设备）。
- 位域口径是这一阶段最容易错的一处：14 位是**簇内**顶点数/三角形数的宽度，文件头的 `vertexCount` 是 u32。把两者当同一件事，teapot（21 簇）与 sphere（268 簇）上永远正确，只有规模化输入才暴露（决策 100 的「同名不同宽度」）。

## P6-1 规模化：200 万三角形切得动（2026-12-01，决策 100）

- 输入 200 万三角形：切分 27.0 s、峰值 377 MB，产物 `build/meshlet/p6-2m.idx` 41,986,415 B（42,347 簇 / 2,705,313 顶点 / 7,489,971 索引 / 3 级 LOD）。
- 这一项的价值不只是「切得动」，而是它成为唯一能抓「小用例全绿」类 bug 的测试面；P6 后面的每一个判据都要在这个输入上复测一遍。
- 产物不入库（在 `build/` 下且被 gitignore），复现要跑一次切分。

## P6-3：簇剔除（CPU 参考 -> GPU 路径）（P6-3，2026-12-01，决策 93/96/98/99）

- `src/Render/MeshletCullPass.{h,cpp}`（95 KB）+ `shaders/cluster_cull.comp`：视锥 6 平面、屏幕覆盖判据、LOD 带（`kLodBaseRadiusPixels = 64`）、Hi-Z 遮挡否决（`hzbBuffer == VK_NULL_HANDLE` 时整段跳过）、无原子确定性紧凑追加。
- `--meshlet-cull-selftest`：26 checks（CPU 参考 + 活设备上的 GPU parity）；第 26 条依赖本机 `build/meshlet/teapot.idx`，CI 退回 25，欠账是「clusters.idx 作 fixture 或回归脚本现场切分」。
- 第三波的判据不是「帧时间下降」，而是 **GPU/CPU 逐命令一致** —— 这是后面所有接线步骤唯一能用的判据，理由见决策 104 教训 2。
- 口径纠偏两次：`flattenUs` 的 5559 µs 是 60 帧累计不是单帧（决策 96），「p6-2m 是 CPU 摊平受限」作废；随后决策 99 又把「draw 数是瓶颈」否掉 —— default 0.3184 -> 0.3152 ms（-1.0%），而提交三角形数 270459 -> 48731。**P6 的收益在三角形数，不在 draw 数。**

## P6-5：可见性缓冲（15 位簇 + 16 位三角形 + present 位）（P6-5，2026-12-01，决策 101）

- `src/Render/VisibilityBuffer.{h,cpp}`（50 KB）+ `shaders/meshlet_visibility.comp`：15 位簇索引 + 16 位三角形索引 + bit31 present，空像素写 0。
- `--visibility-buffer-selftest`：15 checks、0 failures（CPU resolve + GPU round trip，含「resolve 失败时统计字节不变」的哨兵检查）。
- 位宽改过一次：12 位在 teapot / sphere 上永远正确，只有规模化资产才暴露（与 P6-2 同一类错误）。
- 2026-12-15 接进 G-Buffer（决策 228）：`meshlet.frag` 在 Geometry pass 里 imageStore 写图（set 2 binding 3），`--meshlet-visibility` / `r.meshlet.visibility` 开，诊断行 `[visbuf]`；`meshlet_visibility.comp` 那条 compute 探针仍未接。

## P6-3 装配：茶壶第一次在帧里出现（2026-12-01，决策 102/103）

- `src/Render/MeshletRenderPath.{h,cpp}` + `MeshletRenderPathBuffers.cpp` / `Headless.cpp` / `Internal.h` / `SelfTest.cpp`：顶点 float3、索引 u8 -> u16、每簇一条 `VkDrawIndexedIndirectCommand`；不依赖 `drawIndirectFirstInstance` 与 `VK_EXT_index_type_uint8`。
- 装配没有自己的渲染目标：它画在几何 pass 的 dynamic-rendering 作用域里，管线必须与 `GeometrySystem::createPipelines` 的 5 个颜色附件逐项对齐（`Position` RGBA32F / `Normal` RGBA16F / `Albedo` RGBA16F / `Pbr` RGBA8 / `Velocity` RG16F + D32）。附件数不一致时 VVL 只报 `VUID-vkCmdDrawIndexedIndirect-colorAttachmentCount-06179`，画面空而退出码正常。
- 摆位三条：视图空间是 **+Z 朝前**（`clip.w = z_view`，取相机朝向不能加负号，否则整颗几何落到相机背后被裁剪器整批丢弃）；资产顶点是原始模型坐标，模型矩阵必须是 `T(placement) · S(scale) · T(-boundsCenter)`；取证参数 `previewDistance = 50`、`fillRatio = 0.8`（`previewScale = 0.8 · tan(30°) · 50 / radius`）。
- 读数：`--meshlet-render-selftest` 9 checks / 0 failures，`pixels covered=35828 exact=35828 of 65536 (54.7%)`；帧内 draw calls 2 -> 3、triangles 48731 -> 50068、vertices 146193 -> 147266；`errors=0 warnings=0`。

## P6-3 装配第二步：GPU 命令表真正进帧（2026-12-01，决策 104）

- `recordCull` 移到 `SceneGpuCull`（无渲染作用域）—— 录在 dynamic-rendering 里报 720 条 VVL。消费者换 `vkCmdDrawIndexedIndirectCount`（`maxCommands = clusterCount`），计数由 GPU 写、CPU 不回读；屏障 `COMPUTE_SHADER_WRITE -> DRAW_INDIRECT | INDIRECT_COMMAND_READ`；描述符集与命令/计数缓冲按 `kFramesInFlight` 分槽（单套时 40 帧 120 条 `VUID-vkUpdateDescriptorSets-None-03047`）。
- `bab88a8`：`GeometrySystem::recordMeshletCull(VkCommandBuffer, FrameInfo&, VkExtent2D viewportExtent)`，由 `GeometryPass.cpp:114` 传当前 G-Buffer 的 extent —— 此前 `cullView.viewportWidth/Height` 恒为 0，剔除「在跑」但只做视锥。
- 验证：40 帧 exit 0、`errors=0 warnings=0`、截图 `build/p63-cull.png` 茶壶可见；CPU/GPU parity mean abs diff 0.038171/255、ROI 0.004660；五个自检（9 / 9861 / 26 / 15 / 50 checks）全 exit 0。
- 待办：`[SelfTest] telemetry` 的 `triangles` 已不含 meshlet 贡献（50068 -> 48731）；HZB 级仍空转；Release 分母未建。
## P6 分母：先造读数，再谈判据（2026-12-01）

计划书给 P6 的判据是「200 万三角形场景几何阶段 −40%、VS 调用 −60%」，但在此之前分子分母都不可测：`bench.ps1` 只给 FPS，`--gpu-timing-csv` 只有 per-pass 时间，而 `[SelfTest] telemetry` 数不到 GPU 命令表驱动的 meshlet 那一笔（决策 104）。

新增 `tools\PassMedian.ps1`：一条命令 = 场景 × N 次运行 × 剔前若干帧的**池化中位**，同时输出 exit / stderr / FPS / telemetry / 验证层计数 / `[SceneGpu] cull stats` / `[meshlet] submitted ...`。并打开分子：`MeshletRenderPath::lastBatchCounts` 读常驻映射的计数缓冲与命令表（不做 staging 拷贝），`Application` 打印 `[meshlet] submitted clusters <n> | triangles <n> | vertex slots <n*64>`。

Release / RTX 2070 / 1920×1080 / 120 帧 × 2 次 / 剔前 10 帧：

| 臂 | Geometry ms | SceneGpuCull ms | 提交三角形 | 提交 VS 槽 |
| --- | --- | --- | --- | --- |
| `p6-2m` 单网格（分母） | 0.6557 | — | 2,000,000 | 6,000,000 |
| `default`（Sponza） | 1.6343 | 0.0322 | 203,296 | 609,888 |
| `meshlet-teapot-cull` | 1.6351 | 0.0554 | 1,006（13/21 簇） | 832 |
| `meshlet-2m`（全提交） | 5.4067 | 0.0318 | 2,699,953 | 3,315,201 |
| `meshlet-2m-cull` | 2.2774 | 4.3891 | 421,794（8,066/42,347 簇） | 516,224 |

三条读法：① 分母 = 0.6557 ms，−40% 门槛 0.393 ms、−60% VS 门槛 2.4M 槽；② 203k 三角形的 `default` 比 2M 那档慢 2.5 倍，几何耗时不由三角形数决定；③ **剔除 pass 是串行瓶颈** —— `stageCompact()` 由单个 invocation 顺序扫簇，两点拟合 ≈102.4 ns/簇，42,347 簇花 4.3891 ms，比它省下的 3.13 ms 几何还贵。掉三角形的主因是层级 LOD（42,347 → 8,066），不是剔除，所以报收益必须同时报 emitted clusters / triangles / vertexSlots。

## P6-4 重排：串行压缩变确定性并行（2026-12-01）

决策 105 量出剔除 pass 的压缩段是单 invocation 顺序扫簇（≈102.4 ns/簇，42,347 簇 4.3891 ms），这一节记它被换成 stage 5..9 的三段扫描后的读数。

| 场景 | SceneGpuCull ms 前 → 后 | Geometry ms 前 → 后 | GPU frame ms | FPS |
| --- | --- | --- | --- | --- |
| `meshlet-2m-cull`（42,347 簇 → 发 8,066） | 4.3891 → **0.3313**（−92.5%） | 2.2774 → 2.2898 | 8.835 → 4.669 | 88.3 → 140.3 |
| `meshlet-teapot-cull`（21 簇 → 发 13） | 0.0554 → 0.0636（+14.8%） | 1.6351 → 1.6307 | 3.723 → 3.713 | 172.3 |

块宽 64 簇、超块宽 64 块（4,096 簇）；命令写入位置 = 超块基址 + 块内前序，**全程无原子**，顺序由簇索引升序唯一决定。串行版本（stage 3）保留在着色器里，`--meshlet-cull-selftest` 把同一输入两条路各跑一遍再逐字节比对：26 checks 全过，8 条 parity case 都带 `serial=same`，两档构建都验证；Release 帧内 `--meshlet-cull` 跑 40 帧 `[Validation] errors=0 warnings=0`。

两条读法：① 小分母要单报 —— 同一改动让 21 簇 +14.8%、42k 簇 −92.5%，因为压缩现在由 5 次 dispatch 的固定成本主导；② 修完压缩，`meshlet-2m-cull` 的 Geometry 仍是分母（0.6557）的 3.5 倍、plain 路径（1.6343）的 1.4 倍，而它提交的顶点槽更少（516,224 vs 609,888）——**瓶颈已经移到几何阶段本身**，即每簇/每三角形的固定开销与簇内顶点无复用，P6 的收益要继续靠这个方向去挖。
## P6 分叉实验：89 ns 是每条命令的成本（2026-12-01）

同内容 A/B 里 meshlet 臂「提交的三角形更少却慢一倍」，卡在一个分叉上：优化顶点布局（3~5 人日）还是换提交模型（8~10 人日）。判据是同一簇数下把每条命令的 `instanceCount` 从 1 改到 N。

| instanceCount | Geometry ms | SceneGpuCull ms | 每簇顶点工作 |
|---|---|---|---|
| 1 | 1.3721 | 0.3077 | 1× |
| 2 | 1.3468 | 0.3033 | 2× |
| 4 | 1.3230 | 0.3099 | 4× |
| 8 | 1.4471 | 0.3081 | 8× |

读法：① 顶点工作翻 8 倍、Geometry 无趋势 → 成本是**每条 indirect 命令约 89 ns** 的固定开销，与顶点/三角形数无关（决策 107）；② 105/106 的「每顶点 1.39 ns」作废，那是拿簇数当分母除出来的；③ 探针要有自证（`[meshlet] … | instances <n>`），否则「耗时不变」与「探针没生效」分不开；④ 本组照不到片元段（N 份实例重合，被早深度测试否掉）。

## Hi-Z 金字塔退役：删掉没人读的那一步（2026-12-01）

做完 P2 提交路径的否证式排查（决策 108）之后，顺手核了那条「Hi-Z 仍在建但没有消费者」的遗留：
`shaders/scene_cull.comp` 里只剩一行注释提到 Hi-Z，**没有任何 HZB 采样**；`MeshletCullView` 也不带
深度内容。也就是说 `GeometryPass` 每帧那次 `buildHiZ` 生产的是没人读的金字塔，代价 0.063 ms 一帧
（默认帧 4.67 ms 的 1.3%），外加它自己的屏障。

裁定：整条拆掉，不接给 meshlet。依据决策 107 —— 成本在「每条 indirect 命令 89 ns」上，而簇数已被
层级 LOD 选择压到 19%（42,347 → 8,066），遮挡剔除最多再省一小部分命令，收益上限压不过这条链的代价。

本次落地的是**第一步**：删掉 `src/Render/GeometryPass.cpp` 里 `HiZBuild` 那个图 pass 的注册
（原第 130~139 行，含 `hizPass.read(gbPosition)` 与 `buildHiZ` 调用），换成一段说明为什么退役的注释。
读数：`PassMedian -Scenario default`（Release，120 帧 × 2，剔前 10）的 pass 表里 **`HiZBuild` 这一行
消失了**（此前 0.063 ms）；Geometry 1.6357 ms 不变（该 pass 本来不在 Geometry 计时里）；
GPU frame 4.3942 / 3.5671 ms 在噪声内，0.06 ms 在这一档噪声（±10%）下量不出来，所以判据取「pass 表
少一行 + 截图逐像素一致」而不是帧时间。截图对比：`meanAbsDiffPerChannel 0.008/255`、差异 >8 的像素
182 / 2,073,600；`--validation-jsonl` 一次 60 帧 `errors=0 warnings=0`、stderr 0 字节。

剩余待摘（第二步，未做）：`SceneGpuBatch::buildHiZ`、`hizBuildPipeline`、`HiZFrame` 资源与
`FrameData::params.z` 那一路（现在恒为 0），以及 `RenderSettingsPanel` 的「Hi-Z 遮挡剔除」勾选与
`--no-hiz`。它们现在是不可达分支，留着不影响正确性，但别再往上加东西。

## Hi-Z 第二步：实现层也拆掉（2026-12-01，决策 109）

第一步只摘了 `GeometryPass` 的 `HiZBuild` pass（每帧 0.0635 ms 停掉），实现层还留在 `SceneGpuBatch` 里。
第二步把实现也删干净：`ensureHiZ` / `destroyHiZ` / `writeHiZDescriptors` / `setHiZSource` / `buildHiZ`
五个函数（约 295 行）、两条 compute 管线与它们的描述符布局/池、采样器、剔除描述符集的 binding 4、
`HiZFrame` 结构与相关成员，以及 `shaders/hiz_build.comp`、`shaders/hiz_downsample.comp` 两个文件。
面板的勾选框改成「已退役（决策 109）」，`--no-hiz` 留成兼容 no-op。

| 项 | 删除前 | 删除后 |
|---|---|---|
| `src/Render/SceneGpuBatch.cpp` | 2360 行 | 1953 行 |
| `src/Render/SceneGpuBatch.h` | 486 行 | 451 行 |
| 每帧 Hi-Z 相关 dispatch | 2（build + 逐级降采样） | 0 |
| `[SceneGpu] cull stats` 列 | 含 `hiz=` / `hizLevels=` / `hizEnabled=` | 只剩 `hizTests=` / `hizCulled=`（恒 0） |

验证：Debug / Release 各 110 目标重建通过；60 帧 `--validation-jsonl` 一次 `errors=0 warnings=0`；
截图逐像素 `meanAbsDiffPerChannel 0.0104/255`（差异 >8 的像素 238 / 2,073,600）；五个几何自检全 exit 0；
`PassMedian -Scenario default` 里 `HiZBuild` 行已不存在，Geometry 1.6342 ms、FPS 168.8。

## 几何管线 split：discard 拖累的是整条管线（2026-12-01，决策 110）

| 方案 | GPU 臂 Geometry | 逐模型臂 Geometry | 画面瑕疵（>8 的像素） |
| 改前 | 1.6291 ms | 1.3961 ms | — |
| 只加 `early_fragment_tests` | 1.2997 | 1.1397 | **12,374** |
| 两条管线 + 合并批分桶 | **1.2868** | **1.1426** | 282 |

- 一个 `discard` 让整条几何管线失去 early-Z，与「哪个材质真丢弃了像素」无关；所以只能拆管线，不能只改一处。
- 合并批靠「组表不透明在前 + 命令槽等于组下标」在组边界切两次 indirect，不需要给压缩段再加一套前缀和。
- 分桶后 telemetry 曾把可见集合记两遍（三角形 398,400），判据脚本应核对数字而不只看退出码。


## ④ 单命令提交：命令开销 38 ns/条，片元 0.36 ms 是地板（2026-12-01，决策 111）

| 臂 | Geometry | 净成本 |
| 逐簇间接命令（P6-3 对照，8,066 条） | 1.3621 ms | 0.708 ms |
| 全索引单命令 + VS 读 `state[]` 退化 | **1.2347 ms** | **0.580 ms** |
| 单命令 + 临时全部退化（归因，已回退） | 0.8642 ms | 0.210 ms |

- 命令数从 8,066 压到 1 只省下 0.135 ms，说明决策 107 的「89 ns/条」是把片元成本也算进命令头上了；实测 ≈38 ns/条。
- 0.36 ms 是 421,794 个可见三角形自己的片元账，任何提交方式都去不掉 → 净成本地板 ≈0.40 ms。
- 下一步（④ 第二步）：cull 的 compute 里紧凑出可见簇的全局索引表 + 一条 `vkCmdDrawIndexedIndirect`（`indexCount` GPU 写），预估 0.39 ms。
- 坑：展开表放 host-visible 会让 Geometry 窜到 6.5 ms（PCIe 取数），必须 staging 到 device-local。

## ④ 第二步：紧凑索引单命令把几何净成本压到 0.09 ms，但紧凑自己还没让开关键路径（2026-12-01，决策 112）

`p6-2m` 场景，Release / 440 样本中位数：

| 臂 | Geometry | SceneGpuCull | Geometry 净成本 |
| --- | --- | --- | --- |
| plain | 0.6555 ms | 0.0116 ms | — |
| P6-3 逐簇命令表 | 1.3623 ms | 0.2841 ms | 0.707 ms |
| 决策 111 全索引单命令（修正后） | 0.9211 ms | 0.2827 ms | 0.266 ms |
| 决策 112 紧凑单命令 | **0.7453 ms** | 0.5218 ms | **0.090 ms** |

- cull 的 compute 里顺手扫三角形数并拷紧凑索引（stage 10..14），`indexCount` 由 GPU 写，
  单条 `vkCmdDrawIndexedIndirect` 画完；与 P6-3 臂**逐像素相同**（0 差异）。
- 代价：紧凑占 5 个 dispatch + 1.27M 索引（5.07 MB）拷贝 → SceneGpuCull +0.245 ms，
  比 Geometry 省下的 0.174 ms 还多 0.07 ms，端到端目前是平的。
- 验收线「Geometry < 0.4 ms」按净成本口径已经达标（0.090 ms）；按整条 pass 口径不可能达到，
  因为 plain 场景自己就要 0.6555 ms，meshlet 是第二条 draw。
- 顺手修掉决策 111 臂的谓词错误（只测 `visible`，应测 `visible & emitted`）：
  该臂 1.2370 → 0.9211 ms，截图差异 63,415 像素 → 0。
- 下一步：紧凑表双缓冲、用上一帧的剔除结果画本帧（把 0.245 ms 挪出关键路径）；
  其次按 cull 的 `stable` 计数在可见集合不变时跳过重拷。

## ④ 第三步：不拷索引，run 合并把提交侧开销真正归零（2026-12-01，决策 113）

- `SceneGpuCull`：逐线程拷贝 0.5218 → 合并访存拷贝 0.4474 → **run 合并 0.3792**（无紧凑基线 0.2786）。
- `Geometry`：紧凑 0.7434 / run 合并 0.7482 / plain 0.6553 ⇒ **净成本 0.088 → 0.093 ms**，停在同一个地板上。
- 命令：8,066 → 1；索引搬运 5 MB → 0；`--meshlet-run-commands` 与逐簇臂截图 **0 像素差**。
- 结论：提交侧不再是瓶颈，剩下的 +0.10 ms 在 cull 骨架、0.093 ms 在顶点取数/片元本身。

## ④ 收口：run 合并臂转默认，读数换成真值（2026-12-01，决策 114）

- 缺省臂 = run 合并命令：Geometry **0.7475** / SceneGpuCull **0.3514** ⇒ 净成本 **0.0947 ms**（plain 0.6528）。
- 对照臂：逐簇 1.3650 / 0.2780（净 0.7122），全索引 0.9221 / 0.2766（净 0.2693）。
- run 模式下不再跑逐簇命令表（stage 5..9）：cull 0.3792 → 0.3514。
- 决策 112 的紧凑拷贝路径整段删除（shader 绑定 11 → 8、stage 10..14 消失、两个探针开关下线）。
- telemetry 改真读数：`draw commands 1 | visible clusters 8066 | triangles 421794 | vertex slots 1265382 | instances 1`
  —— 旧口径 `clusters=1 vertexSlots=64` 是「命令数」和「命令数×64」冒充的，作废。
- 结论：④ 提交侧收口完成，剩下的两块是 run 扫描 6 趟（≈0.073 ms）与 cull 本体（0.278 ms）。
## ④ 第五步：簇表离开 PCIe，剔除 0.351 → 0.083 ms；meshlet 替换绘制比 plain 便宜 4 倍（2026-12-01，决策 115）

- run 臂 stagerun 的 64× 冗余线程（`gl_WorkGroupID.x` + 按 clusterCount 派发）修掉：0.3514 → 0.2746。
- 金字塔 stage 1/2 按层真实大小派发：0.2746 → 0.2708（噪声级，说明瓶颈不在这些趟）。
- 簇表（42,347 × 48 B = 2 MB）从 host-visible 改 device-local（`createDeviceBuffer`），逐簇臂的
  顶点表（6M × 12 B）与索引表一起搬：0.2708 → **0.0824**；逐簇臂 Geometry 1.3650 → 0.7490。
- 单命令臂顶点 16 B → 8 B（`R16G16B16A16_UINT`，包围盒量化 + uint16 簇号）：性能无变化，内存减半。
- 新增空场景臂：meshlet 画 421,794 面 0.0828 ms（0.196 ns/面）vs plain 画 2,000,000 面 0.6230 ms
  （0.312 ns/面），按物体算 meshlet 一路便宜 4.0×；基准表里的「+0.093」是叠加绘制造成的。

## ④ 第六步：meshlet 替换普通绘制，单物体 −30.5%、多物体 −29.7%（2026-12-01，决策 116）

- 场景里那颗 2M 网格退出合并批次，由 meshlet 用它的世界矩阵画：Geometry 0.6499 → 0.4516（单物体）、0.6913 → 0.4862（+512 立方体混合帧）。
- 三角形提交 2,000,000 → 491,538，VS 调用 6,000,000 → 1,474,614。
- LOD 过渡量出来了：最细层占比 95.9% → 0%，Geometry 0.588 → 0.102（×1 → ×64），但切换点在 32× 附近，第三层全程没被选中。
- 仍未结：探针着色（橙色、无雾）、贴地相机下的球-近平面挖洞、编辑器模式解析不生效。

## ④ 第七步：材质与雾接进 meshlet，替换臂与普通绘制同色（2026-12-01，决策 117）

- 雾本来就在延迟光照里按 G-Buffer 算，meshlet 侧不需要复制；缺的只是材质与法线。
- meshlet 管线改成两 set：set 0 = 渲染器全局集（材质因子表 binding 10），set 1 = 剔除 state；`init` 传空布局时自造替代布局 + 恒零表，自检因此仍可跑。
- 法线用 `cross(dFdx, dFdy)` 的逐面导数（资产 v1 无法线段），退化时退回常量法线。
- 读数：`p6-2m-meshlet-replace` 0.4465 / cull 0.0860（plain 0.6492 ⇒ **−31.2%**），`p6-multi-meshlet-replace` 0.4809（**−25.9%**）。
- 未结：球-近平面剔除黑带、法线段（资产 v2）、贴图 bindless 进 meshlet。

## ④ 第八步：黑带是父簇连坐，不是近平面判错（2026-12-02，决策 118）

- 贴地相机下那条贯穿画面的黑带，先拿掉视锥剔除就消失（31,268 簇全画），再把 `stageSelect` 里 dead 条件中的 `!visible` 去掉也消失（8,037 簇）—— 真因是父簇被判不可见时标 `kStateDead`，子层读 `parentDead` 后整棵子树都不画，而粗层包围球对细层顶点并不保守。
- 修复：`kStateDead` 收窄为「这条谱系已经有人画了」（`if (emit || parentDead)`），CPU 参考 `selectNode()` 同步改成不可见也继续下探。
- 自测 26 → 30 checks：新增 `culled parent does not suppress its visible leaves`、`sphere containing the camera is not frustum culled` 及对应 GPU 一致性 case。
- 读数：0.4465 → 0.4530（+57 簇 / +3,534 面 / +0.0065 ms），相对 plain −30.2%；逐簇臂 0.4522 与 run 臂齐平。
- 未结：贴图 bindless、资产 v2 法线段、LOD 包围球保守重算。

## ④ 第九步：材质贴图接进 meshlet，替换臂与普通绘制同色（2026-12-02，决策 119）

- 描述符集重排：set 0 全局（材质因子表）、set 1 材质贴图（4 个 bindless 数组）、set 2 剔除状态；管线布局 3 个 set。
- 顶点表 8 → 12 字节：加 2×uint16 UV（资产 v1 没有 UV 段，按包围盒 XZ 投影）；顶点属性 loc 1 = `VK_FORMAT_R16G16_UNORM`。
- 采样口径照抄 `mrt.frag`（albedo × 因子、metallic 取 B、roughness 取 G），`normalMaps` 与 plain 一样先不接。
- 读数：0.4547 / 0.0857（决策 118 是 0.4530 / 0.0863）⇒ 贴图几乎不要钱；相对 plain −30.4%。
- 逐像素验证挑了「口径应该一样」的对照臂：`--meshlet-per-cluster`（`vUv` 恒 0）对 plain = 0.155% 差异。
- 未结：UV 仍是包围盒平面投影（资产 v2 真 UV 到位后把 `TINY_MESHLET_UV_TILING` 改回 1.0）、单材质槽位。

## ④ 第十步：资产 v2 把法线和 UV 写进文件，LOD 包围球改成保守球（2026-12-02，决策 120）

- `clusters.idx` 仍是 version 1，属性段靠 `fileFlags` 判定：法线 `int8 ×4`、UV `uint16 ×2`，`--meshlet-render-selftest` 与
  三个自测全绿；`p6-2m.idx` 41.99 MB → 63.63 MB。
- 几何读数 0.4479 vs plain 0.6482（**−30.9%**）、`SceneGpuCull` 0.0852，比 v1 版本（0.4547 / 0.0857）不掉速。
- 父层包围球改成「子层顶点并集」的保守球，`--verify` 的包含判据换成逐顶点检查；决策 118 的连坐根因在格式层被堵死。
- 未结：UV 接缝未处理、LOD 第三层选不中、阴影未接 meshlet（可见性缓冲 2026-12-15 已接，决策 228）。

## ④ 第十一步：LOD 阈值标定 —— 缺省 64 在空转，抬到 192 省 63% 三角形但会裂（2026-12-02，决策 121）

- 新增常备探针：`--meshlet-lod-base <px>`（LOD 0 的屏幕半径，走推常量 `lodBasePixels`）与 `--meshlet-lod-debug`
  （CPU 侧复刻 `leafTarget()`，打印像素半径分位数与层级直方图）。
- 基准机位：叶子簇屏幕半径 median 30.43 px / p90 153.05 px，缺省阈值 64 下 L0 占 96.4%、L2 占 0% ⇒ LOD 空转。
- 抬阈值确实省：base 192 时三角形 495,008 → 184,897（−63%）、Geometry 0.4484 → 0.3878（−13.5%）。
- 但画面裂：对全 L0 参考，base 128 / 192 / 强制全 L2 分别差 6.38% / 11.67% / 38.39% 像素，地形上是大片黑洞；
  真因是切分器的 `simplifyUnion()` 没有边界锁定（不是阈值、也不是跨层 T-junction 单独造成的）。
- 结论：缺省阈值保持 64；先修资产（边界锁定 + 层间缝合）再谈用 LOD 的收益。

## ④ 第十二步：边界锁定不可行 —— 4:1 分组装不下组边界（2026-12-02，决策 122）

- 按决策 121 的归因给切分器加了边界锁定（组外共享位置不许坍缩），并把上限从 64/124 抬到 256/255、
  叶子改成重心优先生长 + Morton 排序。
- 结果：teapot 在 128 上限下 0 回退；但网格类资产 p6-2m 在 128 上限下 4,021/5,254 组回退，
  第二层组锁定顶点 236~341 已超过 256 —— 抬到格式极限也装不下。
- 机制是级联：锁定后只能丢内部顶点，父簇变「壳」（顶点数 +90%），下一层边界占比更高，上限却是固定的。
- 结论：本格式下此路不通；仓库回退 `bbecf02`，LOD 缺省阈值保持 64。下一手：裙边，或四叉树/group partition 重构。

## ④ 第十二步补：LOD 粗层是「缩水」不是「裂」，体检脚本进库（2026-12-02，决策 123）

抬高 LOD 阈值后的大片黑缝，两版裙边都盖不住。写了 `tools/meshlet/analyze_asset.py` 直接量资产：level 1 面积只剩参考层的 0.443×、level 2 只剩 0.135×，有向面积比 0.99（没有折叠）、非流形边 0 —— 粗层不是「相邻补丁对不上」，是这一层根本没盖住：4:1 分组约 248 顶点撑起的轮廓被 `--max-vertices 64` 压成 52 三角形/簇。`--meshlet-lod-base` 保持 64，方向改为「父层顶点预算 + 只锁轮廓 + QEM」。

## ④ 第十四步：父层预算是次要变量，坍缩式简化天生丢面积（2026-12-02，决策 124）

簇上限放开到 128 / 255 并把父层预算参数化后，`level 1` 面积从 0.443 升到 0.647、`level 2` 从 0.135 升到 0.212；但 2:1 分组（预算完全没绑）也只有 0.689，说明缺的不是预算而是机制 —— 顶点坍缩每删一条边就丢掉两个三角形的面积，邻居不会长大补位。轮廓锁定在 4:1 下 4,961/8,066 组回退（不可行），网格聚类更差（0.355）已移除。运行时 base 128 拿到 −30% 三角形 / −8% Geometry，但地平线仍可见裂缝，缺省阈值保持 64。

## ④ 第十五步：QEM 把粗层面积从 0.647 拉回 1.000，LOD 第一次真正可用（2026-12-02，决策 125）

换成二次误差度量后，`level 1/2` 面积比 0.647/0.212 → **1.000/1.001**，`analyze_asset.py` 首次 0 WARN；LOD 直方图从「base 64 时 96.4% 都在 L0」变成 64.8/33.9/1.3，缺省阈值提到 128 后为 38.3/26.5/35.2。base 128 对全 L0 只差 0.56% 像素，却少提交 24.6% 三角形、Geometry 0.4547 → 0.4214（替换臂相对 plain −35.1%）。代价：切分 79 → 95 s、资产 +0.2 MB；自测 check 9 显式钉住 64 px 基。

## ④ 第十六步：差的 6.43% 里只有 0.09% 是缝，边界缝合不做了（2026-12-02，决策 126）

逐像素普查把差异拆成「洞」与「着色差」：全 L2 对全 L0 的 133,336 px（6.43%）里，A 侧近黑的洞只有 1,920 px（0.093%），缺省 128 下是 781 px（0.038%），放大看是单像素针孔而不是黑块；其余都是粗层该有的法线/曲率差。裙边要 L1 +2.05M、L2 +516k 三角形（+212%/+267%），账面不成立 ⇒ 不做。`--lock-boundary` 在 2:1 分组下 8,064/8,066 组回退、`err` 全 0，锁定这条支路一并封死。下一步把时间投到 cull 的 11 趟 dispatch（0.0835 ms）与 Geometry 0.4214 ms。

## ④ 第十七步：Geometry 的账拆开了 —— 顶点 0.105、光栅+附件写 0.316、片元着色 ≈0（2026-12-02，决策 127）

用 `--render-scale` 扫描拟合出 `0.105 + 0.316·s²`，再用常量片元探针（`--meshlet-cheap-frag`）证明片元着色（3 次贴图采样 + 导数法线 + 材质混合）只要 −0.01 ms；三角形 −33% 只换 −4% 时间，说明这个 pass 是**像素吞吐**受限，0.316 ms 全在光栅与 6 个 target 的附件写上（≈39 G target-write/s，ROP 打满）。所以 meshlet 自己的开销只剩 0.105 ms（plain 几何的 16%），继续优化 meshlet shader 收益为零；要再降只能动全渲染器的 G-Buffer 格式。

## ④ 第十八步：替换体终于有速度，运动模糊与 TAA 不再拖影（2026-12-02，决策 128）

`shaders/meshlet.frag` 的 velocity 从决策 117 起一直是 0。这次把 set 2 的 UBO 扩到两块矩阵（法线 + 上一帧 MVP）、
VS 输出本帧/上一帧裁剪位置、FS 做差；运动场景下逐像素速度场与相机速度场只差 0.008%，静态场景对基准图差 0.014%。
阴影侧经查没有缺口（`recordCascade` 的逐模型回退会画被排除的模型），所以 ①「meshlet 功能补齐」到此为止。

## ④ 第十九步：CVar 注册表落地，加开关从五处降到两处（2026-12-02，决策 129）

`src/Core/CVar.{h,cpp}` 提供「名字 / 类型 / 默认值 / 范围 / 说明」一张表，`--set name=value` 是通用入口，
解析阶段就校验（坏值 exit 2，不建窗口）。先迁 `r.meshlet.lodBase` / `cheapFrag` / `lodDebug` 验证：
与专用开关读数逐项一致，`PassMedian -CVar` 让脚本从此不必为每个开关加参数。

## ④ 第二十步：meshlet 七个专用开关迁进 CVar，PassMedian 的 -Meshlet* 参数整体删除（2026-12-03，决策 130）

旧命令行入口保留，内部统一走注册表；替换绘制、逐簇臂、成本探针三条都做了与旧开关的逐字段对照。
PassMedian 只剩 `-CVar "name=value"`。

## ④ 第二十一步：视觉回归工具升级 —— 全分辨率比对能分清「着色差」和「洞」（2026-12-03，决策 131）

`tools/image_diff.py` 用全分辨率比对替代 1/4 采样，输出 `mean` / `mean_diff` / `diff_px` / `over8` /
`hole_like` / `bbox` 与 8 倍放大差图，口径自证与决策 126 的手算逐位一致（6.430% / 0.093%）；
`tools/Screenshot.ps1` 重写成 8 个命名预设 + `-Mode viewport`（`--editor --screenshot-viewport`，
两次运行 0 像素差）/ `-Mode runtime`（含 ImGui FPS 文本，噪声 0.022%），`-Golden` 走新工具；
`tools/Validate.ps1` 增加 `p8-golden-diff`（阈值 mean ≤ 0.5、over8 ≤ 0.5%，金标
`tools/golden/p6-2m-replace.png`）；`tools/Baseline.ps1` 的 `Get-ImageMeanDiff` 优先调新工具
（`visual: mean diff = 0.01` → `DIFF PASS`），无 Python 时回退旧采样。

## ④ 第二十二步：金标从 1 张变 4 张，视觉账带上「洞」与包围盒（2026-12-03，决策 132）

四条臂（`p6-2m-replace` / `p6-2m-plain` / `p6-multi-replace` / `p6-empty-teapot`）全部用
`-Mode viewport`（`--editor --screenshot-viewport`）出金标，两次运行 `diff_px 0`；
`Validate.ps1 -Only p8-golden-diff` 表驱动跑完 4/4 PASS；`Baseline.ps1` 新增
`Get-ImageDiffRecord` 与 `-MaxHoleLike` 门，`diff.json` 记 `visual {source, diffPx, over8, holeLike, bbox}`。
顺带修掉 `p6-multi-replace` 预设指向不存在场景文件的错误。

## ④ 第二十三步：LOD 进金标，截图先自证可复现（2026-12-03，决策 133）

金标从 4 张扩到 6 张（新增强制全 L2 与全 L0 两档），`Validate.ps1` 增加 `p8-golden-selftest`
—— 同一预设连拍两张、零容差互比，把「工具坏了」与「渲染坏了」分成两种红灯；
顺带修掉 `p6-2m-lod2` 预设里 `lodBase=100000` 超出 `0..8192` 导致 exit 2 的旧错。

## ④ 第二十四步：金标改采运行时截图，LOD 与替换绘制才真的进了护栏（2026-12-03，决策 134）

旧金标用 editor 视口采，采到的是「场景没装上时的预览臂」：`lodBase` 128 与 8192 出图字节相同。
新增 `r.ui.panels` 后，运行时窗口截图既走真实替换绘制、又逐位可复现 ⇒ 六张金标改按 1920×1080 重生成，
判别力从 0 提升到 79%~83%。

## ④ 第二十五步：P3 收口 —— 剩余两项都没收益，首帧 hitch 定位到第 1 帧（2026-12-03，决策 135）

计划书上的 P3-3 / P3-4 逐条去量：管线 32 条里**完全相同 0 条**（PSO 缓存命中率恒为 0）、光照是**一条全屏 draw**
（没有逐对象 descriptor 要搬），所以两项都不做。顺带给 hitch 判据补上帧号：卡顿发生在**第 1 帧**
（cube 1.57×、default 2.78×，都 PASS 但 default 只剩 8% 余量）；StateCache 省下 28.5% 的状态切换，
帧时间变化在噪声内（3.62 vs 3.62 ms）。

## ④ 第二十六步：velocity 验收第一次有数 —— 地形 0.197 px 通过，默认场景 26 px 不通过（2026-12-03，决策 136）

**P5 速度验收的隔离实验（2026-12-03，决策 136 复核修正二）**：造了五个最小场景（空 / 普通实体球半径 1000 / 普通实体球半径 100 / 同球加 `skybox: true` / 同球加 `skyGeometry: true`），
静态相机下读数分别是 0.476 / 0.000 / 0.000 / 30.7~34.2 / 49.6~53.2 px —— 同一份几何，只有管线绑定不同，证明 25~50 px 的假速度与几何无关、与 `skyboxPipeline` / `skyGeometryPipeline` 绑定相关。
`colorWriteMask = 0` 的修法（让这两条管线不写速度附件）实测无效，已回退。同时修掉 meshlet 首帧 `上一帧 MVP = 单位阵` 的 bug：替换臂 41.451 px / 2.02% 饱和 →
**0.476 px / 0.00%**（`vel=0.000`），探针底噪 0.476 px 与 0.5 px 验收线的余量只剩 0.024 px。

## ④ 第二十七步：速度图里有「没人写」的像素，TAA 自己判废（2026-12-03，决策 137）

> **本节结论已撤回（决策 139）。** 当时判定的「五条 G-Buffer pass 缺 `location = 4`」不成立：`CloudPass` /
> `WaterPass` / `GlassPass` / `ParticlePass` / `ViewModelPass` 都是 `attachmentCount = 1` 的 HDR pass，不写 G-Buffer；
> 25~50 像素的读数来自 `--scene` 载入失败后的默认场景回退与 `build/assets` 被清空。保留原文只为记录探针过程。

P5 第一条验收在静止场景报 25~30 像素，三轮探针后归因（结论已撤回）：五条 pass 的片元着色器缺少
`location = 4` 输出，速度附件在它们覆盖的像素上未定义。TAA 侧按「远场 + 幅度离谱」判废后，五个静止
场景全部 ≤0.476 像素（验收线 0.5）。

## ④ 第二十八步：velocity 验收第 1 条按生产场景通过，天空区域的未定义值仍未定位（2026-12-03，决策 138）

`p6-2m`（预览臂与替换臂）与默认场景都是 `0.476 px / >0.5px 0.00%`，低于 0.5 px 的验收线；只画天空的最小场景读到 31~55 px 且每次运行不同。六个假设（缺输出、天空着色器写入、渲染图别名、TAA 帧槽、三个回退开关、清屏值）已逐一排除，覆盖者身份仍不明 —— 唯一一次能定位的路径是 RenderDoc 抓帧看 G-Buffer 写入时序，或按 pass 二分加附件回读。

## ④ 第二十九步：先把「量得到」证明掉 —— 天空假速度撤回，meshlet 抖动补齐（2026-12-03，决策 139/140）

上一轮「天空区域的附件内容被未知绘制覆盖」的整条结论撤回：两个环境原因（`--scene` 载入失败静默回退默认场景、`build/assets` 与 `build/meshlet` 被清空）让所有「最小隔离场景」实际量的是默认场景 + 天空机位。
修成硬失败并把场景搬进 `tools/scenes/probe/`、资产用脚本重建后，默认场景天空机位连跑 5 次恒定 `0.000 px`，五个隔离场景全部 `0.000`，`center=(0.850,0.850)` 不再出现；`skybox: true` 实体不写 G-Buffer 一说同时撤回。
同轮修掉真缺陷：meshlet 用未抖动投影绘制 ⇒ 替换模式下它是整屏唯一不抖的几何、速度恒 0（`vel=0.000` 对矩阵侧 `0.128`）。补上 `FrameInfo::renderProjectionMatrix` 后替换臂 `meanDiff 0.128 → 0.000`、`vel 0.126 = matrix 0.126`，与 plain 臂逐位同口径。

## ④ 第三十步：静态区时域方差判过 48.16%，测量做成工具（2026-12-03，决策 141）

P5 第 2 条验收「静态区域时域方差 -30%」第一次被量到：固定机位 + 逐帧抖动，同一套参数只把 TAA 的累积打开/关掉，
`lit_mean_std` 从 3.6511 降到 1.8927，**reduction 48.16%**，判过 30% 的线；`lit_p99_std` 50.37 → 16.36（-67.5%），
说明改善集中在中高频边缘而不是压平大块平面。对照臂（TAA 关）十张截图逐字节相同，证明仪器不会凭空造出方差。
仪器 `tools/temporal_variance.py` 进库，两条踩坑记进 backlog：`sceneComponents` 不覆盖 `config/engine.json`、
场景里的 `camera: true` 实体不驱动渲染相机（必须用 `--camera`）。
判据的另一半「1 像素/帧平移下无可见鬼影」仍未量 —— CLI 缺匀速平移驱动。

## ④ 第三十一步：P5 判据两半都量完，「1 像素/帧摇镜」判过（2026-12-03，决策 142）

P5 验收的后半条「相机 1 像素/帧位移下无可见鬼影」第一次被量到。做法是给相机加一个可控的匀速机位
`--camera-pan <px>`：每帧绕 Y 轴摇 N 个屏幕像素，而不是平移 —— 旋转的屏幕位移与深度无关，
整幅画面位移才是同一个数量级，「1 像素/帧」才有确定含义。

三条读数：位移相位相关整帧 1.04 像素/帧（整数峰 1 像素）；`accum` 与无历史真值同帧对齐 (0,0)、与上一帧 (1,0)，
说明历史按当帧位置重投影、没有一帧滞后；同帧「累积 vs 真值」的差异在 1 像素/帧下是 7.105%（静止 7.626%）、
`over8` 1.722%（静止 1.878%）、`hole_like` 0.027%（静止 0.026%）—— 运动不比静止差，判据通过。

两个坑记进 backlog：欧拉角在本项目里是弧度，第一版加 `glm::degrees` 导致 52 像素/帧；
`main.cpp` 的 if/else-if 长链已到 MSVC `C1061`（块嵌套太深）上限，新开关必须走早退块，下一步该改表驱动。
运动场景下别用「跨帧方差」当抗锯齿质量指标 —— 1 像素/帧时 `lit_mean_std` 只降 20.7%，被运动本身主导。

## ④ 第三十二步：P2 提交顺序实验否证，差距收窄到 12.7%（2026-12-03，决策 143）

在 `SceneGpuBatch::buildInstances` 里加了 CVar `r.gpuscene.depthSort`（0 材质桶序 / 1 组级
前到后 / 2 组级 + 实例前到后，缺省 0），三种模式都能在日志里自证读到
（`[SceneGpu] depth sort mode = N`）。读数：1.2817 / 1.3372 / 1.3370 ms，逐模型臂 1.1368 ms
⇒ 前到后深度序比材质桶序**慢 4.3%**，候选 ① 否证；GPU 臂对 CPU 臂的差距由 +17.5% 收窄到
+12.7%（决策 110 的 early-Z 变体吃掉了前面一截），仍未收口。下一步按材质切分 draw。

## ④ 第三十三步：P2 残余差距定位到 fill 侧（2026-12-03，决策 144）

P2 那 12.7% 的差距先被两个探针拆开。第一步把 `shaders/mrt.frag` 临时改成「写满 5 个附件后
return」的廉价片元：两条臂只各快 0.04 ms，差距从 +12.7% 变成 +14.5% ⇒ 与片元着色无关。第二步
按分辨率标定（同时临时跳过天空盒创建）：1.0× 是 +0.1158 ms、0.5× 是 +0.0312 ms、0.25× 是
−0.0030 ms ⇒ 差距随像素数线性消失，是每像素的固定功能（光栅/深度/ROP）而不是命令或顶点。

本轮还撤回了一条中途结论：先前用 `--scene` 配 `--no-merged-buffers` 量到「两臂完全相同」，
真实原因是这个命令行开关在带 `--scene` 时被场景重建丢掉（`main.cpp:1076` 的 setter 早于场景
装配）。修法同 `meshletPerClusterRequested` 那套「记请求值 + 装配段补落一次」，修好后无天空盒
场景仍差 +12.6%，天空盒被排除。

结论：P2 提交侧的最优化空间已经用尽（七类假设全否证），要再往下需要硬件计数或片段计数探针。

## ④ 第三十四步：P8-1 第二步 —— 旧命令行开关改走别名表（2026-12-04，决策 145）

`src/Core/LegacyFlags.{h,cpp}` 引入一张 `{flag, cvar, value, note}` 别名表：旧 `--no-xxx` 参数
只是往 CVar 注册表写值，与 `--set` 完全同路。本轮迁移 9 个参数（`--no-merged-buffers`、
`--gpu-scene`、`--no-gpu-scene`、`--pass-cull`、`--no-pass-cull`、`--pass-cull-dry-run`、
`--no-async-split`、`--single-frame-targets`、`--no-single-frame-targets`）到 7 个 CVar。

连带删掉决策 144 出过事故的那条转发链：`main.cpp` 的 9 条 `else if`、`Application.h` 的两个
Requested 字段、`Diagnostics.h` 的六个字段；读侧只剩「注册表 + 少数使用点」。`applyEngineCVars()`
与装配后的注入块每次都按注册表落一次，场景重建再也打不回缺省值。

自检新增别名表一项（`--cvar-selftest` 输出 `[legacy] 别名表 PASS | aliases=9 failures=0`），
自检给每个表项单独造注册表，避免「同一 CVar 两条相反表项」互相掩盖。性能无回归：`default`
基准合并缓冲臂 `1.2788 ms`、逐模型臂 `1.1387 ms`，与决策 143 一致。

## ④ 第三十五步：P8-2 第一步 —— 统计注册表（2026-12-04，决策 146）

- 新文件 `src/RHI/StatRegistry.{h,cpp}`（`tiny::stats`）：条目 = 名字 + 分组 + 单位 + 类型 + 上一帧值 + EMA + 峰值 + 帧数；`accumulate()` 热路径首次调用自动登记，`observe()` 每帧一次且显式给 kind；`r.stats.registry` 是总开关。
- `GpuTimer::setSampleSink()` 把「Pass 名 + 毫秒数」转给注册表（在 `collectSlot()` 换算完 query 之后回调）⇒ **新增 Pass 不需要任何登记代码**，`--gpu-timing` 下直接出现 15 条 `gpu.*`。
- `framestats` 新增 `FrameCounts currentFrame()` 只读快照；render 末尾 `pushFrameStatsToRegistry()` 把提交 / 剔除 / 渲染图 / 帧四组共 16 条推进注册表。
- HUD：`ImGuiSystem::renderStatPanel()`（`r.ui.statPanel` 门控，首次自动展开），分组表格显示项 / 上一帧 / 均值 / 峰值 / 单位；面板不认识任何具体数字。
- 命令行：`--stats-registry` 退出导出整表、`--stats-registry-selftest` 纯逻辑 8 checks。
- 取舍记录：面板显示「上一帧」而非「本帧」—— 面板在 `prepareDrawData()` 构建时本帧计数尚未产生；第一版全 0 的截图留在 `build-ninja/passtime/arm146/statpanel.png`。
- 开销：`r.stats.registry` 开/关的 `Geometry` 差 0.0022 ms（噪声内）；不带 `--gpu-timing` 时 `zero-overhead guard PASS | queryPool=0` 不变。

## ④ 第三十五步：P8-3 第一步 —— 视图扩展点（6 钩子 + 注册期订阅）（2026-12-04，决策 147）

`src/Render/ViewExtension.{h,cpp}` 落地：`IViewExtension` 6 个只读观察钩子（`setupView`/`beginFrame`/`prePass`/`postPass`/`prePostProcess`/`endFrame`）+ `subscribePostProcess` 注册期订阅（4 个 `Stage` 映射到 `Lighting/TAA/Present` 三个锚点的前/后）。`RenderGraph` 多一个 `setPassObserver` 只读回调，`RenderPipeline::registerAll` 在每段前后调 `beforePass/afterPass`，`r.ext.enabled` 一键关闭。

验证：`--viewext-selftest` 8 组 16 条断言 PASS；真实帧循环 `prePass=450 / postPass=450 / prePostProcess=30`（30 帧）；`--viewext-trace` 插的 `ExtProbe` 落在 `SunFlare` 与 `Present` 之间且真的被录制；开销在噪声内；`Validation 0/0`。

没做完的：P8-3 第二步（胶片颗粒，验收 ≤ 2 文件）卡在资源 —— `hdrScene`/`taaOutput`/`taaHistory` 全被占用，同 Pass 读写同一纹理是非法 feedback loop，需要扩展自建 RT + Present 输入置换（或先做不落像素的扩展演示）。

## ④ 第三十六步：P8-3 第二步 —— 胶片颗粒验收扩展点（决策 148）

`PresentPass` 加了输入置换点（`viewext::PresentSourceOverride`），`FilmGrainExtension` 自建目标/管线、
在 `BeforePresent` 插 `ExtFilmGrain`（0.0655 ms），扩展关闭时走与旧版完全相同的分支。
plan 的 P8 验收「新增一个后处理特性」达成：特性本身 2 个 C++ 文件 + 1 个 shader。

## ④ 第三十七步：P8-4 第一步 —— 分阶段金标回归（2026-12-04，决策 149）

P8-4 要的是「每阶段一条命令生成 `build/golden/<phase>/` 并出 diff」，落成 `tools/Golden.ps1`：用例表内嵌（11 条：p6 六条 meshlet/LOD 预设 + p5 两条相机/探针 + p8 三条扩展与调试视图），采集走 `Screenshot.ps1`（预设的唯一来源）、比对走 `image_diff.py`（全分辨率、洞与着色分开数），金标按阶段分目录，`-Update` 重生成、缺省 diff、逐案 PASS/FAIL、有失败退出码 1。

实测 11/11 PASS 且全部 `mean=0.0000`（逐位可复现），全量 37 s；负测试可证伪（冒充金标 → FAIL + 退出码 1）。`Validate.ps1` 的 `p8-golden-diff` 改为调用它，不再各存一份用例表。

顺带清掉四个长期潜伏的工具 bug：`Screenshot.ps1` 的 `-ExtraArgs` 从未转发、`powershell -File` 把数组参数打散（`Unknown preset 'r.ext.grain=false'`）、`$ErrorActionPreference=Stop` 把 `image_diff.py` 的 stderr 变成异常导致退出码误判为 2、`-BuildDir` 绝对路径被拼重。生成资产从 `build/`（会被 `Validate.ps1` 清空，本轮真被删过一次）搬到 `build-ninja/golden-assets/`，由 `tools/PrepareGoldenAssets.ps1` 统一生产。

## ④ 第三十八步：P8-4 第二步 —— 门禁接进提交、推送与 CI（2026-12-04，决策 150）

P8-4 第一步让金标「一条命令能跑」，第二步让它在**该跑的时候自己跑**。`tools/PreCommit.ps1` 分三档：Fast（文档 + 仓库守卫，1.5 s）挂 `pre-commit`，Standard（+5 个引擎自检，3.6 s）挂 `pre-push`，Full（+11 条金标）留给发版/写决策前；`-InstallHooks` 一次设好 `core.hooksPath`。

新增 `tools/RepoGuards.ps1` 三道不需要 GPU 的静态守卫 —— 探针残留（规则表注明每个标记来自哪个决策）、混合换行、BOM 漂移；上线第一分钟就抓到守卫脚本自己 CR 翻倍、三个 python 文件混行、以及 `Start-Process` 在含空格路径上切参数。CI 只跑 DocCheck + RepoGuards，头注释写明「金标要真 Vulkan 设备，托管 runner 没有」，不做假绿的覆盖面。

## ④ 第三十九步：P8-2 剩余两条 —— 控制台命令源与 ini 持久化（2026-12-04，决策 151）

P8-2 第一步只解决「读数出去」，这一步补上「配置进来」的两条通道。新增 `src/Core/CVarConsole.{h,cpp}`，把命令语法（8 条命令）与文件格式从注册表里分出来，纯逻辑、可自检；`main.cpp` 用五个早退块接进命令行（那条 else-if 链已经顶到 C1061），编辑器 Console 面板底部加一行命令输入（Enter 执行、上下翻历史），执行结果逐行进日志，因此过滤/搜索/复制对它同样生效。

ini 只写「与注册默认值不同的项」——写全表会让下次改默认值时旧文件里全是隐性覆盖；读回时未知名字只警告（前向兼容），已知名字赋值失败才算失败。自检 25 条，顺手补掉 `cli-reference.md` 通篇缺 `--set` 的文档缺口。

这一步还暴露一个环境事实：**本机沙箱只允许写工作区**，`%TEMP%` 与 `C:\` 下的绝对路径一律打不开，自检差点被误判成代码坏了 —— 于是自检改成逐目录试写。

## ④ 第四十步：命令行长链搬成表驱动，14 个渲染开关改由 CVar 承载（2026-12-04，决策 152）

`main.cpp` 那条顶到 `C1061` 的 `if/else-if` 长链终于搬走了：解析部分进 `src/Core/CliParser.{h,cpp}`，**147 条分支里 29 条进 `kLocalFlags`、36 条诊断开关进 `kDiagFlags`、14 个渲染开关进别名表**，其余 68 条需要取参数的改成顺序早退块（不再嵌套）。`main.cpp` 从 1,249 行降到 582 行。

14 个开关的迁移是这次最危险的部分：搬完第一次跑，所有自检全绿、验证层 0 error，**只有金标看出来不对劲** —— `p5-helmet-still` 与 `p6-multi-replace` 的副面甲反射边缘多了 0.379% 的弱差。查法是 `git stash` 掉工作区、重建上一个提交、同一场景截图与金标比对，结论是「逐位相同」⇒ 差异由本轮改动引入；再逐个核对快照与 `Options` 缺省值，才发现 `diag::Options::vsm` 缺省就是 `true`（`--vsm` 只是冗余确认，`--no-vsm` 才是关），快照方向写反等于把 VSM 静默关掉。改对之后金标回到 11/11 逐位相同。

教训：迁移字段不能照参数名的字面意思推断缺省值；金标能抓到单元自检抓不到的「功能静默消失」。
## 4 第四十一步：拆 `EditorLayer.cpp`（5,394 行 → 4 个 TU + 1 个支持头）

`src/Editor/EditorLayer.cpp` 长到 5,394 行。按 `EditorLayer::<函数名>` 的边界机械切分：UI 壳留在 `EditorLayer.cpp`（1,305 行），场景读写与文档动作进 `EditorLayerDocuments.cpp`（652 行），编辑器/运行时模式与播放控制进 `EditorLayerRuntime.cpp`（299 行），两个自检进 `EditorLayerSelfTest.cpp`（2,398 行，原来占原文件一半），匿名名字空间里的 22 个助手连同快捷键表、示例表、工具栏常量提升到 `EditorLayerSupport.h` 的 `editor::detail` 并全部 `inline`。`EditorLayer.h` 一字未改，逻辑一行未动。

两个坑：一是助手块的花括号边界切错时，错误会漂到链接期（脚本现在对每个输出文件断言 `{` 数等于 `}` 数）；二是 `float toolbarHeight() { … }` 这类一行函数没被 inline 正则覆盖，四个 TU 各一份定义给了 `LNK2005`——头文件里的自由函数应当无条件 `inline`。

验证：引擎自检 30 帧 exit 0、验证层 0/0；编辑器自检 30 帧 exit 0 且 13 条 `[Editor] … selfTest PASS`；金标 11/11 `mean=0.0000`；编辑器界面截图 `build-ninja/passtime/arm153/editor-ui.png` 面板齐全。最大文件从 5,394 行降到 2,398 行（自检），日常改动落在 1,305 行以内。同类大件还有 `src/Scene/Scene.cpp`（6,295 行）与 `src/Core/Application.cpp`（3,824 行）。
## 4 第四十二步：拆 `Application.cpp`（4,229 行 → 5 个 TU + 1 个内部头）

先量函数级行数：`FirstApp::FirstApp` 1,439 行、`render()` 501、`runHeadlessSelfTest()` 387，再加 49 个只写一行 CVar 的 setter——文件大是这几处撑起来的，不是函数多。于是把 62 个成员函数按职责整体搬走，函数体一字未改：CVar setter 与配置读写进 `ApplicationCVars.cpp`（527 行），`run`/`render`/`update` 进 `ApplicationRender.cpp`（751 行），自检与诊断进 `ApplicationDiagnostics.cpp`（613 行），编辑器集成进 `ApplicationEditor.cpp`（386 行）；构造函数等启动序列留在 `Application.cpp`（1,903 行），因为初始化顺序有语义。

两个坑：文件头的 `#define STB_IMAGE_IMPLEMENTATION` 不能跟着 include 列表复制到四个新 TU（会重复定义 stb 实现），所以新 TU 只拿前 91 行；匿名名字空间助手要按调用点决定「带走」还是「提到 `ApplicationInternal.h`」——`kViewportSettleFrames` 被 `update` 与 `initEditor` 同时用到，留在文档里的匿名名字空间就直接 `C2065`。

验证：构建全过；引擎自检 30 帧 exit 0、验证层 0/0；编辑器自检 30 帧 exit 0、13 条 `[Editor] … selfTest PASS`；金标 11/11 PASS。

## 4 第四十三步：拆 `Scene.cpp`（6,928 行 → 6 个 TU + 1 个内部头）

`Scene::selfTest()` 995 行、`processTerrainGeneration()` 420、`voxelSelfTest()` 320——和 `Application.cpp` 一样，是被几个巨型函数撑大的。按职责切成六块：生命周期与组件留在 `Scene.cpp`（809 行），场景描述与预制体进 `SceneDescription.cpp`（950），体素进 `SceneVoxel.cpp`（1,020），地形与流式生成进 `SceneTerrain.cpp`（1,926），角色与拾取进 `SceneCharacter.cpp`（627），`selfTest()` 单独进 `SceneSelfTest.cpp`（1,028）；原文件匿名名字空间的助手与 `Scene::PendingTerrainBuild` 集中进 `SceneInternal.h`（752 行），刻意保持匿名名字空间——每个 TU 各拿一份内部链接副本，换的是「零改名、函数体一字不改」。

三个坑都是机械切分的典型事故：脚本第二次运行时把已经切过的 `Scene.cpp` 当输入，产出六个空壳（靠「输入行数 > 6,900」的断言才发现）；夹在两个成员函数之间的助手块（`updateCharacterAnimation`、`raycastHeightField`）既留在角色段里又搬进了头文件，`C2084 函数已有主体`；提取内层正文时把匿名名字空间的 `{` 一起带走，导致后面的一切（含 `Scene::selfTest`）掉进匿名名字空间，`C2888 不能在命名空间 anonymous-namespace 内定义符号`。

验证：构建全过；引擎自检 30 帧 exit 0（`[Scene] ECS/spatial selfTest PASS`、`[Scene] ECS component selfTest PASS`、验证层 0/0）；编辑器自检 30 帧 exit 0；金标 11/11 PASS。至此这条线上的大件（`EditorLayer.cpp` 5,394、`Application.cpp` 4,229、`Scene.cpp` 6,928）都已落地。

## 4 第四十四步：P7-1a 距离场地基（决策 156）

P7 一直标着「未开工」，第一步先把最容易错的东西钉死：距离本身。新增 `src/Render/DistanceField.{h,cpp}`，用 CPU 把三角形集合烤成 96³ 有符号距离体积——体素化（半体素取样，薄墙不漏）→ 从六面泛洪取符号 → Felzenszwalb 可分离平方欧氏距离变换 → 三线性采样与中心差分梯度。选 CPU 是为了能写死期望值：球心 -0.906、球面外 0.5 处 0.526、梯度 z 分量 0.999996；盒心 -0.477、面外 0.5 处 0.513、角点 0.889；单层薄墙前方 0.526、背后 0.474（没有假内部）。`--distance-field-selftest` 15 条全过，0.1 s，已接进 `PreCommit`（10 步 4.0 s）。

第一次失败很有代表性：padding 只留了两个体素，于是「球面 +0.5」的查询点落在体积外，读到 4.000（饱和值）。距离场的消费者会沿法线走出去一段，体积边界必须按查询距离留白——改成 `min(0.75 × 对角线, maxDistance)` 后同时把分辨率提到 96³ 才把体素尺寸压回 0.053。

GPU 侧的 3 级 clipmap、页 8³ 与 P4-1 页分配器复用归 P7-1b，天空遮蔽归 P7-2；本步的收获是给它们留了一套「球/盒/薄墙 + 采样与梯度」的验收判据。

## 4 第四十五步：P7-1b 第一步——GPU 烘烤对账（决策 157）

决策 156 之后 CPU 侧的距离场已经有判据，接下来要证明 GPU 也能算出同一张场。新增 `shaders/distance_field_bake.comp`（暴力最近三角形 + 固定 +X 射线奇偶取符号）与 `src/Render/DistanceFieldGpu.{h,cpp}`（三角形表 + 体素表两条 SSBO、32 字节 push constant、device-local 输出 + 回读），并挂在 `runHeadlessSelfTest()` 里，因此 `--selftest` 与 `PreCommit` 自动覆盖。

读数：球 2,304 三角形、64³、27.5 ms，最大误差 0.132（容差 0.198 = 2.5 体素），符号不一致 0.47%（限 3%）；单层薄墙 2 三角形、0.43 ms、误差 0.109。`[distfield-gpu] PASS | checks=4 failures=0`，金标 11/11，`PreCommit` 10 步 4.0 s。

两个口径问题值得记：GPU 原先用 `length(extent)` 当饱和值而 CPU 用 `2 × 最大范围`；以及不封闭的薄墙「符号」本身没有定义，GPU 说内、CPU 说外，一个符号翻转就把 `|cpu - gpu|` 从 0.1 抬到 3.06。修法是开曲面只比 `||cpu| - |gpu||`，符号检查单独开关。最大误差体素恰好是「中心落在表面」的那一格：CPU 把表面变厚半个体素给 0，GPU 给精确 0.132 —— 这不是算错，而是参考本身的系统偏差。

下一步是把整表重烤换成「按页只重烤脏页」的 3 级 clipmap（页 8³、复用 P4-1 页分配器、异步化），把 27 ms 压到亚毫秒。

## ④ 第四十六步：P7-1b 第二步 —— 3 级 clipmap + 页 8³（2026-12-04，决策 158）

距离场从「一份体积整卷重烤」变成「三级 clipmap，每级切成 8³ 的页，只重烤脏页」。着色器用 push constant 的 `params.w` 在整表模式与单页模式之间切换，`DistanceFieldGpu::runPages` 在一条 command buffer 里连烤多页、末尾只回拷一次，三角形表按哈希跳过重传。

自检（32³ / 页 8 / 三级）给出四组读数：192 页全脏 4.59 ms；24 页脏 2.47 ms，边际 12.6 µs/页、固定 2.16 ms；干净页区域外变化体素 0；三级体素 0.125 / 0.25 / 0.5 且原点吸附到页网格。

这一轮最贵的教训是「屏障不是免费的」：第一版在相邻页之间插了一条 compute 写屏障，整级重烤 57.5 ms；去掉后同一份代码 4.30 ms。页写的是互不重叠的体素区间，屏障本来就不需要。

边界仍然清楚：相机移窗仍按整级重烤，按世界页原点缓存跨帧复用与异步化留给下一步。

## ④ 第四十七步：P7-1b 第三步 —— 页缓存（2026-12-04，决策 159）

clipmap 的页内容只取决于世界位置与几何，与窗口在哪无关。这一轮给每级加了一份按「世界页原点 / 页边长」索引的页缓存：移窗时重叠的页直接从缓存恢复，只有新暴露的页才真的去 GPU 烤。

自检读数：移窗一页后「烤 16 / 恢复 176」、1.22 ms，相当于整级重烤（4.72 ms）的 26%；缓存结果与全新烘烤逐体素比较 `max_delta=0`；几何一变，`setTriangles` 清空缓存，重新烤满 192 页。因为 1、2 级的页更大，同样的位移在它们那里吸附后原点没动，两级整级走缓存 —— 也说明分级的页边长本身就在帮高层省成本。

坑有三个：期望值必须按「每级吸附后是否真的移动」逐级推；缓存填满后会把「纯 GPU 成本」的测量污染成恢复成本（要 `clearCache`）；PowerShell 写中间文件会带 BOM，混进源码后编译报 `C4430`。

还没做：异步提交、GPU 侧持久页表、零拷贝页更新。
## ④ 第四十八步：距离场终于开始产生「光」—— P7-2 第一步（2026-12-04，决策 160）

P7-1 那四步（156~159）解决的是「距离对不对」：CPU 体积、GPU 面向账、clipmap、页缓存。今天这一步换了问题：给定一张正确的距离体积，能不能算出「这个体素能看到多少天空」。

做法是最朴素的一种：12 个上半球方向、余弦加权、球体追踪。朴素的好处是**能用解析形状钉死**——平面上方必须全开（1.0），平面下方必须几乎全黑（有限平面留下的 0.0625 是一条射线的边缘漏光），实心球内部必须是 0，球外必须接近 1。这四条一旦不成立，后面的光照合成根本不用看。

两处判据是我自己写错的：把半球积分当成整球积分（平面上方写了 0.5），以及把有限平面当成无限平面（下方写了严格 0）。这类错误不会让程序崩，只会让自检「通过」一个错误的世界观，所以判据要写成成对的方向性断言，而不是单点阈值。

积分器与同公式 CPU 参考逐体素一致（平均误差 0.000000），说明 GPU 侧的移植没有偏。32³ 的 dispatch 是 0.6~1.0 ms（含同步提交与回抄），下一步接光照消费时要先看 64³ 与三级的成本曲线。
## ④ 第四十九步：让体积第一次出现在屏幕上（2026-12-04，决策 161）

前一步（决策 160）产出的可见度体积只活在一份 `std::vector` 里：判据全绿、和 CPU 参考逐体素一致，但从未经过 GPU 的采样路径。今天把它搬上 GPU，用一张切片视图证明「按体素坐标采得到」。

选择 P8-3 的扩展点而不是直接改 `lighting.frag`，是有意的：扩展点自带描述符集与管线池，完全不动全局描述符集，能把「绑定/过渡/采样」这条路径单独验掉；等光照片段真要乘可见度时，出问题就只剩「合成」这一种可能。

两个坑都出在「全屏三角」这件事上：`fullscreen.vert` 的 `outUV` 覆盖 [0,2]（它拿 `outUV*2-1` 当裁剪空间坐标），第一版忘了乘 0.5，等于大半屏采同一个角体素，画出来是一片均匀色；等值线按 0.1 整格判定，切到几乎全 1.0 的那片时整屏变蓝。

排错顺序也留了个可复用的做法：先用纯红常量输出确认 Pass 与 Present 置换生效，再怀疑数据 —— 否则会在「管线没跑」和「数据不对」之间来回猜。
## ④ 第五十步：可见度接进光照（2026-12-04，决策 162）

前两步做出了一份可信的可见度体积，但它只出现在调试图里。今天把 `ambient` 乘以它 —— 这是 P7-2 第一次真正改变画面。

选择另开一个描述符集（set 1）而不是往全局 set 0 加 binding：全局集合被二十多个 shader 共用，还带 7 条编译期断言，动它等于给所有 Pass 增加回归面；而这一步只要求光照采得到体积。

读数上最值得记的是**空间分布**而不是那个"减半"：差视图里头盔下缘整片变化、顶盖几乎不动 —— 因为体积是摆在原点的合成装配（地面 + 墙 + 球），下部被地面和墙遮住，顶盖朝天。这也提醒了一件必须在文档里写清的事：体积还不是从这个场景烘出来的，所以"环境项减半"是这套装配的结果，不是这个场景该有的天光遮蔽。

## ④ 第五十步：天空可见度的输入换成真实场景（决策 163）

P7-2 前四步的可见度体积一直来自人工装配体（8x8 地面 + 2x2 墙 + 球），只能证明公式对。这一步补上
`collectSceneTriangles`：遍历场景里的 `mesh + worldTransform` 实体、跳过天空盒/天空几何/网格地面、把三角形搬到世界空间
并按兴趣区裁剪，再由 `r.p7.volumeSource` 决定用场景还是装配体。

实测同一机位：装配体 1,154 三角形 / 体素 0.2979，场景源 15,452 / 0.1330；切片里遮挡区呈头盔内部轮廓；开着色时两版差异
`diff_px 8.345%` 且 bbox 恰好等于头盔 —— 差异只落在被遮挡物体的像素上，是这一步正确性的最强证据。

余下的缺口是「体积跟着相机走」（clipmap 分级接入光照），`VulkanCamera` 目前不暴露世界位置，留到那一步一起解决。
## ④ 第五十一步：体积开始跟着相机走（2026-12-04，决策 164）

决策 163 留下的缺口是「体积钉在世界原点」。这一步先给相机补上世界位置（`setViewYXZ` 里记一行，不从矩阵反解），
再把体积改成按帧槽各一份、每帧按相机位置决定球心：拿眼睛周围 1.5 倍半径内的 256 个三角形质心当「看得见的几何」，
球心朝它挪半个半径，飘出半个半径才重烘、8 帧节流。

真正的收获是顺手量出来的成本结构：一次重烘 84 ms 里有 79.65 ms 是 CPU 积分（12 方向 × 24 步 × 110,592 体素）。
把这一步换成现成的 `SkyOcclusion::compute`（同一个核、GPU 侧跑）后总耗时 84.02 → 7.02 ms，瓶颈换成 3.27 ms 的有符号距离构建，
于是「GPU 建 SDF + 体积常驻 GPU」成了下一步的目标清单。

四个错法都记进了决策 164：包围盒角点当中心（39 帧 39 次重烘）、float 计时（分项和小于总数）、球心放眼睛（相机退到 z=8 就把模型整块排除，
静默退回装配体体积）、从视图矩阵解前向（两次方向都错）。共同教训是**错误不一定崩溃，可能只是静默换了一份旧数据**，
所以回退路径必须打印，日志里要带 `triangles/outside_region` 这种能自证的数字。

决策 165 把距离场的构建也搬上 GPU：`DistanceFieldGpu` 本来就有（决策 157 为 clipmap 写的），缺的只是把它接到可见度链条上，并保证 `origin` / `voxelSize` 与 CPU 版逐字一致（`padding = min(0.75 * maxExtent, maxDistance)`、`voxel = (maxExtent + 2 * padding) / (res - 1)`）——否则同一份三角形会烘出略微错位的体积。对齐后逐体素 `originDelta` / `voxelDelta` 全为 0，剩下的差只有符号：0.974% 体素翻符号、meanErr 0.28 体素，这是「暴力最近三角形 + 奇偶取符号」在三角形边界附近的固有抖动，提分辨率比改公式有效。

读数也顺手纠了一个报数习惯的错：GPU 建场的 wall 是 15.6 ~ 24.9 ms，但那是「submit + 等帧内已提交的 GPU 工作 + 回读」的口径，空队列会话里同一个核只要 5.79 ms，与决策 157 的 64³ × 2304 三角形按 (48/64)³ × (1154/2304) 缩放完全吻合。**同一个数字换个口径能差四倍**，所以写文档必须标明是 wall 还是核。

这一步还暴露出一类更危险的问题：`p7-volume-follow` 金标 15/15 PASS，看起来把「体积在 z=8 重新居中」锁住了，但打开 `r.p7.volumeFollow=true` 的日志会发现启动帧 `cameraPosition` 还是 `(0,0,0)`，探几何失败后 `desired` 直接取 `volumeCenter`，于是 `drifted` 永远为假、`--selftest 120` 一次都不打印 `volume recentered`——两次烘焙都来自装配体，金标锁的其实是另一条分支。**金标 PASS 只说明画面没变，不说明它覆盖了你以为的那条路径**；以后加金标要连分支一起验。

决策 166 把「场景表达」这一层真正补上了。A1 让灯变成可以摆的实体：`scene::LightComponent` 注册进组件表后，编辑器里点一下就能加一盏点光，渲染侧每帧把它转成 `lightSources` 里的一个 32 字节点光，`[Lights] scene | applied=5` 成为这件事的日志证据。这一步最贵的坑不是渲染，而是类型：`getInt` 读 Bool 类型的 CVar 会静默返回 0，灯一开始「加了但不亮」，改 `getBool` 立刻通了；另一处是 `SceneSelfTest.cpp` 里写死的 `componentCount != 34`，多一个组件启动就 `Scene ECS/spatial selfTest failed`。

A13 展示场景之前一直摆不成，根因有两个都不在渲染：`sphere.obj` 的半径是 1000 单位（`scale 3` 的球半径 3000，相机等于在球内部），以及 `main.scene.json` 里叫「Skybox」的实体其实是一个半径 100 的球，从内侧看到的是默认棋盘材质。定位清之后，用「地形 + 相机 + 头盔 + 六球 + 五灯」的 14 实体场景，配 `--camera "0,3.6,-14,0,0"` 就能稳定出一张像样的图。

A3 色彩分级把 present 阶段从「ACES 硬编码」变成「三档 tonemap + 白平衡 + 饱和度/对比度/gamma」，代价是 push constant 从 32 字节涨到 64 字节，以及必须同步 `static_assert`、`present.frag`、`present_no_bloom.frag` 三处。读数上它几乎免费：showcase 60 帧三跑中位数，分级关 106.5 FPS、开 111.3 FPS，差异落在 ±10% 的帧间噪声里 —— 这也是一个教训：present 阶段的十几条 ALU 在 9 ms 的帧里根本测不出来，报告要写中位数和跑数，不能拿单次读数说话。

本轮最值得记的教训是「新开关的缺省值就是金标的兼容性契约」。A2 预设最初缺省为 0（正午），启动即覆盖场景自带光照，p5/p8 金标当场从 0 差跳到 `mean 51.44 > 1.0`；把缺省改成 -1（不覆盖）并让下拉多一项 `None (keep scene values)` 之后，p5/p6/p8 全部回到 `mean=0.0000`。另外 4 条 p7 `CAPTURE-FAIL` 花了一些时间才证伪：把整个 `src/` 回退到上一提交仍然复现、崩溃点在 `[PipelineCache] 已保存` 之后、退出码 `0xC0000005`，说明是可见度切片资源在设备销毁前没有释放（TD-26），不是本轮引入。

决策 167 是一次「回头补课」：决策 166 交上来的 M1 里有两个开关其实没接上——B1 面板切线框写错了 CVar 名（少一个 `View`，`set` 失败被丢弃），材质占位判定又把「没有 albedo 贴图」当成「没有材质」，于是任何没贴图的自定义材质都被判成占位。用户复核时把这两处叫「假接通」，并要求先修它们再谈新功能，因为验收表建立在这两个开关之上。

修线框要动三层：`Device` 查 `fillModeNonSolid` 特性、`PipelineConfigInfo` 加一个 `wireframeEligible`（present 与全屏三角形必须留在 FILL，否则黑屏）、`Pipeline::create` 在命中开关时把光栅化状态换成本地副本再改 `polygonMode`。改完 showcase 的亮像素从 11317 掉到 7736，画面是真三角形线框——这才是「线框可用」的证据，而不是「面板能点」。

材质那条更曲折：一路假设「描述符槽位错」「`materialFactors` 没上传」「shader 只读贴图」，最后用一次性 dump 打出真相——`[MaterialDump] RedProbe slot=2 name=DamagedHelmet`，场景写的 `M_RedProbe` 根本没进渲染。根因在 `FirstApp::initMaterials()`：它无条件把所有没有子网格材质槽位的实体（也就是全部 OBJ 模型）换成 hero 头盔材质，把 `SceneDescription` 刚按 JSON 建好的材质和槽位一起丢掉。加一行「已有非占位材质就跳过」之后，探针红像素从 0 变成 2709，showcase 的六个球终于看得出铬/金/粉陶/白/蓝/铜。代价是旧金标 `p9-showcase` 立刻差 15.76%——它锁的一直是「材质全错」的画面，这条又一次证明：金标只证明「和上次一样」。

顺带把 B1 补到五档：Unlit 走 `GlobalUbo.debugFlags.x`（一个 UBO 位），Normals 走 present pass 新增的一个 binding（`gbNormal`），两者共用一次 `present.frag` 改动。这里踩到一个只有出图才能发现的坑——`push.debugView` 早就被写成 `getInt("r.debug.view) == 2 ? 1.0f : 0.0f` 的布尔值，于是法线档的 `> 2.5` 分支永远不可达；把值原样传下去才看得见彩色世界法线。

**2026-12-07（决策 168）：灯结构扩到 64 字节，聚光与方向光真正着色**。`GpuPointLight` 从两个 `vec4` 扩成四个（`positionRadius / colorIntensity / direction / coneParams`），`direction.w` 存类型、`coneParams.xy` 存内外锥角余弦，`static_assert` 把「结构体宽度 = 缓冲步长 = 着色器结构体」这条跨语言契约钉死；上传步长、`lighting.frag` 与 `cluster_build.comp` 三处必须同一次改动里一起改——漏掉簇着色这条隐式依赖，簇内灯索引就会错位成乱光。场景灯由此分成三条路径：Point 进灯表、Spot 带锥角进灯表（朝向取世界矩阵第三列）、Directional **不进灯表**而是写回 `ubo.lightDirection/lightColor` 复用既有方向光通道与 CSM/VSM 阴影。实测两盏聚光（35° / 20°）的暖色像素 129456 vs 103937，方向光让整帧均值从 (93.9, 117.3, 88.0) 抬到 (105.5, 126.4, 96.1)。

**同日：法线贴图从「有意关闭」改成按材质 opt-in**。`shaderFlags` 的 bit1 表示该材质带法线贴图，`mrt.frag` 判定后调用一直存在却从未被调用过的 `getNormalFromMap`；顺手修掉它用零顶点法线算切线基导致整片 NaN 的老 bug（签名改成 `getNormalFromMap(matId, N)`，几何法线由屏幕导数重建后传入；调用点必须用 `push.material.x`，因为 `outNormal` 写在 `matId` 定义之前）。p6 的资产因此补上 UV 与 `normalMap`/`albedoMap`：只加法线时 `mean=10.908 / over8=68.89%`，但画面偏平坦，补上 albedo 后出现锈斑与纹理，PNG 体积从 641 KB 涨到 2.3~2.4 MB——体积本身就是「细节回来了」的信号。代价是法线贴图对所有带 normalMap 的材质生效（含 DamagedHelmet），p5/p8/p9 全部需要重基线；金标 26 条 `passed=22 failed=4`（4 条仍是 TD-26 的 p7 CAPTURE-FAIL）。

**同日：`TinyEditor.exe` 重建**。用户报的白屏根因是二进制停留在 12/4、与 12/7 的着色器对不上；重建 `TinyEditor` 目标（5212672 字节，14:46:50）后截图确认完整 UI 与自检全 PASS，状态栏 `377 FPS · 2.65 ms`。教训是「旧二进制配新着色器」这类白屏先看产物时间戳，别先怀疑渲染管线。

## 第五十七步：场景组件成为权威（决策 170）

「场景文件改了画面不变」被彻底关掉：`buildFromDescription()` 写好的组件虽然正确，但 `Application.cpp` 随后用 `getSettings() = loadedSettings` 把设置覆盖回 `engine.json`，同时 `syncSceneSettings()` 只在 `enabled == true` 时改设置 —— 两层叠加让「关掉水/云/雾」永远无效。补上「文件写过组件时按组件重推一次设置」与 11 条显式关闭分支后，展示场景不再打印 `[Cloud] first draw`/`[Water] first draw`，PNG 体积从 3.24 MB 降到 1.54 MB。代价是 13 条金标要重基线：它们锁的本来就是「忽略文件、用配置默认」的错误画面。TD-28 随之关闭。

## 第五十八步：金标全绿（决策 171）

p7 那 4 条「稳定失败」其实不是拍不到图，而是拍到了图、进程却以 `0xC0000005` 退出——`Screenshot.ps1` 只看退出码，于是截图成功也判失败。二分到「只要烘过可见度体积就崩」之后，根因是 `SkyOcclusionDebugExtension` 的析构漏释放了决策 165 新增的 `DistanceFieldGpu`：这个扩展按约定比设备活得久，成员析构发生在 VMA allocator 销毁之后，`vmaDestroyBuffer` 直接打空。补一行 `(void)gpuField.release();` 之后，四种触发条件全部 exit 0，p7 四条金标重基线后全量 `cases=26 passed=26 failed=0`——项目第一次金标全绿。

### 第五十九步：效果系统的第一层地基（2026-12-07，决策 172）

R1 没有加任何新画面效果，它做的是「以后加效果不用再改三处」。效果注册表把 id、组件、CVar（含反向开关的 on/off 值）、Pass 名、1080p 预算、金标名收成一张表：`--dump-effects` 导出这张表，`Golden.ps1 -AutoEffectCases` 按它生成 on/off 金标用例（26 → 38 条），`PreCommit` 的 `effect-golden` 步骤再回来核对「注册过就必须有金标」——第一次运行就抓出注册表里一条不存在的 CVar（运动模糊）。

编辑器侧，`EffectPanelBase` 提供开关 / 预算 / 预设入口 / A-B / 重置五件套，`MaterialPanel` 先改成派生它并把参数修改包成 `SetMaterialCommand`，撤销栈第一次能看见面板操作。预算行直接读统计注册表里同名 Pass 的均值与峰值，为后面的 B23（统计与预算面板）留好了数据通路。

### 第六十步：把预算和实测摆到同一屏上（2026-12-07，决策 173）

R1 往注册表里写下了每个效果的 1080p 预算，R2 让这份预算第一次和真实耗时并排出现。做法很轻：`RenderGraph` 的串行录制循环里给每个 Pass 前后各取一次 `steady_clock`，把 `<Pass>.cpuMs` 发进统计注册表（15 条，全部自动获得，新增 Pass 不用改统计代码）；`StatsPanel` 只做两件事 —— 每 0.25 秒读一次注册表快照，然后把「效果 / Pass / 均值 / 峰值 / 预算」排成一张会变色的表。

面板打开时会顺手把 `r.stats.registry` 打开（默认关着，关着时 observe 全是空操作，一屏 0 比没有面板更误导）。这一轮还顺手修掉了 `EffectPanelBase` 在没有注册表条目时打印「No effect bound」的噪声行。

留下两个明确的坑：任务书里「与 `--update-profile` 对账」执行不了（那条 CLI 只有解析没有消费点），面板的 `frame.fps` 与状态栏读数不同源，都记在 TD-32。

### 第六十一步：改参数时终于能看见球（2026-12-07，决策 174）

B9 面板一直有个尴尬：改完 metallic 只能靠记性判断区别。R3 在参数上方塞了一颗 128² 的预览球 —— 单位球、两盏固定灯、一条天空/地面渐变当 IBL 替身，CPU 逐像素 GGX 算完直接上传成纹理，参数一变就重算（不到 1 ms），面板里的 ImGui::Image 立刻换图。

刻意没做离屏 GPU Pass：预览球只有三个标量，Pass 要付出管线、描述符、命令缓冲三套生命周期，收益是几毫秒。理由和升级入口（静态 renderPixels()）都写进了决策 174，免得后人以为是偷懒。

自检最后落在均值方向而不是峰值上：镜面档与粗糙档的峰值都被 Reinhard 压到 254/249，饱和之后峰值不携带任何信息。

### 第六十二步：把「预设」变成资产（决策 175）

R4 做的是**可用性**而不是画面。预设从代码里的四张表变成 `config/presets/*.json`：存的是 `ComponentRecord` 列表，和 `.scene.json` 里场景组件的写法一模一样，因此「场景能读的东西预设也能读」。应用时逐组件压命令，撤销栈里能看到「Apply Preset」这一条 —— 之前的 A2 预设是直接改组件，撤销栈里空空如也。

资产浏览器补了网格视图与收藏夹。判据原本写「100 个资产滚动 ≥ 60 FPS」，但仓库只有 8 个模型，这条判据不可执行；改成「1000 个瓦片的布局计算开销可忽略」并把「真缩略图」记成 TD-34 的偏离，是这一轮最值得记住的判断：判据要能量得出来，否则只是纸面达标。

两处自检（`--dump-presets-selftest`、`--dump-assets-selftest`）都接进了 PreCommit，门禁从 13 步变 15 步，金标保持 38/38。

### 第六十三步：光「存在」但画面里没有（2026-12-07，决策 176/177）

A18 体积光的通道、CVar、注册表条目、on/off 金标在上一提交里全齐，判据「开/关 diff ≥ 6%」也有金标守着 —— 问题是开与关**逐字节相同**：Pass 执行了、写了图，写进去的值恒为 0。根因只有七个字符：`shaders/godray.frag` 的 `layout(binding = 0) uniform sampler2D depthTex;` 少了 `set = 1`，采样器掉到全局 set 的 binding 0（相机 UBO）上，深度恒读 0。邻座的 `sunflare.frag` 写对了，所以日盘一直正常。

定位手法是三步缩小范围：打日志确认 Pass 在执行 → 输出整屏洋红确认写入链路 → 输出原始深度，截图与「关闭神光」**哈希相同**，证明读到的就是 0。

修好之后两个决定定了观感：① 默认强度 0 → 0.6（不然 on/off 金标永远测不到东西）；② 太阳不在画面内就整条 Pass 不注册 —— 屏幕空间径向 march 的 clamp 采样会在太阳出画时把光糊在屏幕边缘，7 条与体积光毫无关系的既有金标（p5/p7/p8 的 m141-temporal-accum 机位）因此集体漂移 mean≈11。加守卫后全部 0 漂移，26/26 复绿。另外加了 `r.godray.falloff` 的径向衰减：只数「天空掩码」的累计值在无遮挡天空上处处相等，不加衰减的画面是整屏一层灰（intensity=2 时 mean=248、99.8% 像素差 > 8），而不是绕太阳的光晕。

金标 38 → 40（godrays on/off 这对在本轮才第一次有意义）：注册表新增可选 `camera` 字段，把 godrays 的 on/off 钉在看得见太阳的 `0,3.6,-14,-0.35,2.36`；p9 默认机位朝 +Z、太阳在背后，原来那对图只差 TAA 噪声。当前读数：开/关 mean=13.395、**over8=66.4%**（判据 ≥ 6%）。

留了个明确的洞：云不写深度，所以「太阳钻进云里光路变弱」做不到，记成了 TD-35。
