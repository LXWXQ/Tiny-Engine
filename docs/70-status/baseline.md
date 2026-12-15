---
id: status/baseline
title: 三场景性能基线
type: status
scope: tools/bench.ps1, src/RHI/FrameStats.h, src/RHI/FrameStats.cpp, src/RHI/ResourceStats.h, src/RHI/ResourceStats.cpp, src/RHI/RenderGraph.cpp, src/RHI/Pipeline.cpp, src/Render/SceneGpuBatch.cpp
read-when: 改渲染图 / 屏障 / 管线绑定之前要一份可对比的数字，或怀疑性能回退时
size: ~323 行
updated: 2026-12-15
---

# 三场景性能基线

## 怎么跑

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\bench.ps1
```

默认 3 场景 × 3 次 × 600 帧，输出 `build/bench/<yyyyMMdd-HHmmss>/baseline.md`，
路径同时写入 `build/bench/latest.txt`。单场景快跑用
`-Scenario lights-512 -Runs 1 -Frames 120`。

判定分两层：exit 码、stderr 字节数、`[Validation] errors/warnings` 是**硬失败**；
FPS 波动超 `-MaxVariancePct` 只是**警告**，加 `-Strict` 才升级成失败——因为波动先反映机器忙，不先反映代码坏了（见下节实测）。

## 相机是固定的

每个场景都带 `--camera -4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765`（`Scene::init` 里 Sponza 的默认机位）。
不这么做的话相机来自 `config/engine.json`，也就是"最后谁动过就听谁的"：同一份代码两次跑出的截图不同，
剔除读数也不同。加上 `--camera` 之前，本机 config 里存的是 `(-66.06, 15.92, -76.19)`——站在 Sponza 外面 100 米看向天空，
于是 `default` 场景实测只有 1 draw call / 8192 三角形，`visibleRatio = 0.00`，那种基线测不到任何几何。

## 四个场景

| 场景 | 附加开关 | 压的是什么 |
|---|---|---|
| `default` | 固定机位 | 104 draw calls / 270459 三角形，Sponza 庭院内视角，测几何 + 后处理 |
| `voxel-world` | `--voxel-world 1` | 106 draw calls / 336889 三角形，几何与提交压力 |
| `lights-512` | `--voxel-world 1 --light-stress 512 --clustered-lighting --clustered-gpu-build` | 512 盏点光 + GPU 建簇，光照压力 |
| `cube-field` | `--cube-field 10000` | 1 万个立方体走外部实例注入，压「每帧摊平 + 剔除」这条 CPU 路径（P2 的尺子） |

与 [ue-borrowing-plan](../80-roadmap/ue-borrowing-plan.md) P0-1 的口径偏差：本版之前 `cube-field`
（1 万立方体）在引擎里没有生成器，那一轮用 `--voxel-world 1` 当几何压力场景；2026-11-24 起 `--cube-field 10000` 已落地，几何压力改由它承担，`voxel-world` 保留给体素/地形路径；`editor-default`
用 `--selftest` 的 `default` 代替（编辑器面板不在 selftest 路径上）。两处偏差要以这份表和脚本里的场景表为准。

## 基线（2026-11-23 15:29，Debug，RTX 2070，600 帧 × 3 次；T-04b 默认生效）

| 场景 | FPS（中位） | 波动 % | 帧 ms | passes/帧 | 屏障调用/帧 | sameState | crossQueue | 绑定/帧 | 冗余 % | draw calls | desc binds | 三角形 | 中位 ms | p95 ms | 最长 ms | images/帧 | heap0 MiB | visible |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| default | 121.57 | 2.57 | 8.23 | 21 | 38 | 19 | 0 | 23.5 | 44.7 | 104 | 2 | 270459 | 7.62 | 8.88 | 94.17 | 0.24 | 964.7 | 0.61 |
| voxel-world | 103.66 | 2.81 | 9.65 | 25 | 47 | 34 | 0 | 38.5 | 50.6 | 106 | 4 | 336889 | 8.88 | 10.12 | 97.83 | 0.24 | 964.7 | 1.00 |
| lights-512 | 94.56 | 3.77 | 10.58 | 27 | 47 | 36 | 2 | 39.5 | 49.4 | 106 | 4 | 336889 | 10.12 | 11.88 | 101.23 | 0.24 | 964.7 | 1.00 |

`cube-field` 场景的基线（2026-11-24 10:44，Debug，300 帧 × 3 次）：
`106.57 FPS / 波动 2.89% / 9.38 ms / 16 passes / 27 屏障调用 / 18.9 绑定 / 35.1% 冗余 / 2 draw calls / 333144 三角形 / 中位 9.38 ms / p95 9.62 ms / 最长 137.65 ms / heap0 964.7 MiB / visible 0.62 / instances 10063 / flattenUs 18871`。
`passes = 16` 比 `default` 的 21 少，是因为这个场景不带 `--clustered-lighting`（聚簇的三个 Pass 不进图）。
`flattenUs = 18871` 是每帧把一万个实例摊平成 GPU 记录的时间——这就是 P2 要砍掉 70% 的那一段；
它是 Debug 构建下的数字，和发布构建不可比，但改造前后用同一个构建比就有意义。
注意 `visible = 0.62` 仍是**组级**读数：一万个立方体合并成一个组，组级剔除只能全剔或全留，
P2 要把粒度换成实例级，届时这个数才会真的变化。
上一版（T-04b 之前）是 115.91 / 98.73 / 89.57，`heap0` 1220.7 MiB、`images/frame` 0.27（160 张）。
T-04b 把「只在本帧内读写」的目标合成一张并把 GPU 侧两帧排开，三行分别涨 +4.9% / +5.0% / +5.6%，图少 15 张、堆少 256 MiB。
`default` 的 115.91 仍不能和更早的 164.80 比：那一版相机在场景外，只有天空盒（1 draw call）。
列的含义：

- `屏障调用/帧`：`vkCmdPipelineBarrier2` 的调用次数。T-03 之前它恒等于 `entries`（每个 mip × layer 各发一条）；T-03 之后同一个 Pass 内同键的屏障合进一次调用，于是 `calls < entries`（38 / 47 对 45.2 / 61.2）。
- `entries`：追加的屏障条数（`--stats-frame` 的第二列），是正确性度量——批处理前后不变。
- `sameState`：状态本来就相同、且是读访问，因此跳过的次数（不发屏障是对的）。
- `instances` / `flattenUs`：`[SceneGpu] cull summary` 里的每帧实例数与**结构摊平**耗时（微秒）。`flattenUs` 是 P2 的直接判据：一万个实例现在每帧要摊平近 19 ms，P2 要求降 ≥ 70%。
- `crossQueue`：跨队列资源交给 timeline 信号后跳过的次数。`lights-512` 的 2 是簇表 ranges / indices 两段，也是 T-02 通路是否走通的判据。
- `绑定/帧` 与 `冗余 %`：管线绑定次数，以及"与上一次绑的是同一条管线"的占比。冗余占比是 T-09 状态缓存能消掉的上限，不是它的目标值。
- `中位 / p95 / 最长 ms`：`[FrameTime]` 的桶直方图（0.25 ms 一格，0~250 ms，溢出桶单列）。最长帧出现在启动那几帧（建管线、上传纹理），所以它衡量的是首帧 hitch，不是稳态抖动。
- `images/帧`：`[Resources]` 的资源创建计数，是**全程平均**（145 张图在启动期创建，摊到 600 帧就是 0.24；稳态每帧是 0）。`--no-single-frame-targets` 回退时是 160 张。
- `heap0 MiB`：`[Memory]` 的堆用量最后一次采样（`vmaGetHeapBudgets`，10 Hz）。本机 heap0 是设备本地堆，现在是 964.7 MiB（T-04b 之前 1220.7）；`first` 与 `last` 相等说明稳态不增长。
- `visible`：`[SceneGpu] cull summary` 的 `visibleRatio`（可见组 / 提交组）。P2 的目标是 `visible/submitted ≤ 0.6`；`default` 的 0.61 已经贴着这条线，因为它只有一个房间的视角。

## 同帧目标合成一张（T-04b，默认开）

`--selftest` 默认走「同帧目标合成一张 + 本帧图形工作等上一帧」（`g_singleFrameTargets = true`）。
合并的是只在本帧内写、也只在本帧内读的目标：SSAO.Raw / SSAO / HDR.Scene / SSR / TAA.Output / Bloom 四级 /
平面反射的 4 张 G-Buffer + 深度 + 颜色 / 编辑器离屏视口。G-Buffer 与 TAA 历史保持每帧一份 —— 前者被上一帧的 Hi-Z 读，后者本来就是历史。

| 配置 | lights-512 FPS | default FPS | 图总数 | heap0 |
|---|---|---|---|---|
| 回退（`--no-single-frame-targets`） | 87.77 | 116.93 | 160 | 1220.7 MiB |
| 只开帧间等待（`--serialize-frames`） | 91.13 | — | 160 | 1220.7 MiB |
| 合成一张 + 等待（默认） | 92.50 | 118.90 | 145 | 964.7 MiB |

三行是同批次 600 帧 × 3 次的中位数。**绝大部分收益来自「本帧等上一帧」而不是合并**（87.77 → 91.13），
合并只再加 1.5%，但它顺手把 15 张全屏级目标（含 HDR 与 TAA 输出各 16.6 MB）变成一份，堆少 256 MiB。
`--resize-test` 六次尺寸变化：回退 424 张，默认 319 张（每次 resize 44 → 约 17.5）。

## 波动与判据

同一台机器、同一二进制，只改运行窗口，波动差一个量级：

| 窗口 | default | voxel-world | lights-512 |
|---|---|---|---|
| 120 帧（0.9~1.6 s） | 13.65% | 2.90% | 6.53% |
| 600 帧（3.7~6.8 s），批次 A | 0.91% | 1.21% | 1.88% |
| 600 帧，批次 B | 2.78% | 1.18% | 6.42% |
| 600 帧，本表批次 | 2.30% | 1.55% | 1.83% |
| 600 帧，T-04b 批（本表之上） | 2.57% | 2.81% | 3.77% |

同一场景的**跨批次**中位数也差约 4%（default 166.85 vs 160.82 FPS）。所以：

- 判据用**同批次 A/B 比例**，不用绝对 FPS，也不用跨批次中位数。
- 计划里"三次波动 < 2%"这条，在本机只有 600 帧窗口且机器空闲时才成立；它是机器属性，不是代码属性。
- 想拿"机器是否空闲"的证据时加 `-Strict`，平时不加，否则噪声会误伤提交。

## 什么时候重跑

改渲染图、屏障发射、管线绑定这三处之前跑一次留底；改完再跑一次同批次对比。
两次的数字并排算比例，结论与偏差写进 [milestones](milestones.md)。

## 摊平成本分解（2026-11-24，P2 入场）

`[SceneGpu] flatten breakdown` 只在重建结构的那一帧有样本，所以 `samples` 通常为 1。三组读数（Debug，30 帧自检）：

| 场景 | total | entities | external | merged | mirror | 备注 |
|---|---|---|---|---|---|---|
| default（Sponza，1 实体 824 子网格） | 33.55 ms | 17.9 ms（其中 `bounds` 17.3） | 0.0 | 15.4 ms | 0.1 ms | `bounds` 是一次性索引扫描 |
| `--cube-field 10000` | 56.52 ms | 17.6 ms | 23.3 ms | 8.6 ms | 5.6 ms | 每实例 ≈ 2.3 µs |
| `--cube-field 30000` | 126.25 ms | 17.2 ms | 74.6 ms | 12.7 ms | 17.0 ms | 每实例 ≈ 2.5 µs，线性 |

三条结论：

- 摊平的大头是**逐实例**的，不是排序或拼接（`sort` + `assemble` 合计 < 2%）。P2 的「摊平 CPU 时间 −70%」必须打在逐实例构造上，靠在 `buckets` 里做搬家省不出来。
- `bounds` 的 17 ms 是**一次性**的：`subMeshBoundsFor()` 首次调用要按索引扫整个模型，之后按 `geometryId` 缓存。它让"首帧摊平"看起来比稳态贵一倍多，正确做法是在加载期预热而不是留到第一帧。
- `mirror`（T-08 骨架的持久场景镜像）与实例数线性：10k → 5.6 ms、30k → 17.0 ms。等 P2 让持久缓冲变成权威数据，这笔钱从"额外成本"变成"构建成本"，届时 `flattenUs` 的口径要一起改。

复现：`TinyEngine.exe --selftest 30 --stats-frame --cube-field 10000 --camera -4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765`。
## P2 第一步：实例 AABB 走中心/半长，子网格包围盒在加载期预热（2026-11-24）

两处改动，目标是 flatten 里最贵的两项。

**1. 世界 AABB 不再变换 8 个角点。** 原来每个实例对包围盒的 8 个角点各做一次 `mat4 * vec4`，再逐点取 min/max；现在用中心 + 半长：

```
localCenter = (min + max) * 0.5;  localHalf = (max - min) * 0.5;
worldCenter = instanceMatrix * vec4(localCenter, 1);
worldHalf   = abs(basis[0]) * localHalf.x + abs(basis[1]) * localHalf.y + abs(basis[2]) * localHalf.z;
```

对仿射变换这是**精确解**（不是保守近似），代价是 9 次乘法 + 一次 `mat4 * vec4`。`--cube-field 30000` 的 `external` 段因此从 69.2 ms 降到 40.2 ms。

**2. `subMeshBoundsFor()` 提前到加载期。** 它第一次被调用要按索引扫整个模型算每个子网格的包围盒，默认场景（Sponza，103 个子网格、几十万索引）要 16~17 ms，而这段成本原来落在**第一帧**的摊平里。现在 `SceneGpuBatch::prewarmModelBounds()` 在 `Application` 里按 `view<MeshComponent>` 去重预热，启动日志打 `[SceneGpu] prewarm | models=N`。默认场景 `bounds` 段从 16.6 ms 变成 0.0 ms。

摊平总时间（Debug，30 帧，`--camera -4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765`）：

| 场景 | 改前 | 改后 | 变化 |
|---|---|---|---|
| default（Sponza） | 33.55 ms | 9.75~10.94 ms | −68% |
| `--cube-field 10000` | 56.52 ms | 34.31 ms | −39% |
| `--cube-field 30000` | 116.99 ms | 72.05 ms | −38% |

**帧率没有变化**（cube-field 10000，120 帧 × 3 轮：改前中位 88.75 FPS，改后 88.20 FPS，在噪声内）。原因是摊平只在**结构重建的那一帧**发生，稳态帧不跑这段：省下来的是首帧/结构变化帧的 hitch，不是每帧的固定成本。`[FrameTime] max` 因此从 90 ms 量级降到 76.5 ms。

剩下的大头（改后）：`merged`（`ensureMergedMesh`，9~13 ms，模型集合变化才跑）、`external`（逐实例 1.3 µs，30000 时 40 ms）、`mirror`（T-08 骨架，与实例数线性）。
## 摊平的真正成本（P2 第二步，2026-11-24）

`[SceneGpu] flatten breakdown` 的七段之外，又细分了外部实例循环里的 `extRecord` / `extPush`。3 万实例（`--cube-field 30000`，Debug，30 帧）：

| total | merged | external | extPush | extRecord | extAabb | mirror |
| --- | --- | --- | --- | --- | --- | --- |
| 57.60 ms | 9.2 | 43.9 | 4.9 | 0.6 | 0.2 | 0.00 |

`external` 段里只有约 6 ms 被细分计时认领，剩下约 38 ms（每实例 1.27 µs）在循环体其余部分：`std::map` 组查表、`std::vector<std::vector>` 的 `push_back` 扩容拷贝、Debug 构建下每次迭代 4 次 `steady_clock` 采样。

同日把 T-08 持久镜像改成 opt-in（`--gpu-scene-persist`，默认关）：`mirror` 三档全部归零，`[GpuScene]` 在默认配置下打 `primitives=0 instances=0`。这一列从此是「打开镜像时的额外成本」，不是常驻成本。

## Release 下的摊平（P2 第三步，2026-11-24）

同一份代码 `--config Release`（30 帧，相机固定）：

| 场景 | total | merged | external | extPush | FPS |
| --- | --- | --- | --- | --- | --- |
| default | 4.55 ms | 4.5（98.7%） | 0.0 | 0.0 | 198.53 |
| cube-field 10k | 7.83 | 4.5 | 2.9 | 0.9 | 119.26 |
| cube-field 30k | 14.67 | 4.5 | 9.0 | 2.9 | 100.45 |

与 Debug 对照（同场景 30k）：`total 57.6~60.2 → 14.67`、`external 43.9 → 9.0`、每实例 `1.27 µs → 0.30 µs`。**Debug 把逐实例成本放大 4 倍**，按 Debug 数字做 P2 的优化决策会高估收益约 4 倍。

`default` 场景 98.7% 的摊平在 `merged` —— 合并网格的固定开销，与实例数无关。三档的 `merged` 都是 4.5 ms，正是这条线的证据。

P2 的验收口径因此定为：**Release 构建 + 稳态重建帧**（首帧含 `buckets` 扩容，不是稳态）。

## 稳态摊平（P2 第四步，2026-11-24）

`--rebuild-structure 10` 强制每 10 帧重建一次结构，Release，40 帧，取稳态样本（`mergedBuild=0` 表示这批样本没有重建合并网格）：

| 场景 | samples | total | merged | external | extPush |
| --- | --- | --- | --- | --- | --- |
| default | 4 | 0.11 ms | 0.0 | 0.0 | 0.0 |
| cube-field 10k | 4 | 3.80 | 0.0 | 3.5 | 1.3 |
| cube-field 30k | 4 | 10.08 | 0.0 | 9.4 | 3.2 |

对照首重建（同一 Release 构建、不带 `--rebuild-structure`）：default 4.55、10k 7.83、30k 14.67。差额就是一次性成本（合并网格构建 4.5 ms、`buckets` 首次扩容、`subMeshBoundsFor` 预热前的扫描）。

**读法**：摊平只在结构签名变化时发生（实体增删、`WorldTransformComponent::sourceRevision` 变化、材质换绑）。静态场景的稳态摊平是 0.11 ms/次重建，几乎可忽略；P2 的 −70% 只能按「每次重建」计，不能按帧数平均。合并网格已按签名复用（`mergedBuild=0`），不再是大头。

## P6 几何分母（Release，2026-12-01）

`tools\PassMedian.ps1` 一条命令跑完（`-Config Release -Frames 120 -Runs 2`，剔前 10 帧，池化中位）。场景与命令见决策 105。

| 臂 | Geometry ms | SceneGpuCull ms | draws | 提交三角形 | 提交 VS 槽 | GPU frame ms | FPS |
|---|---|---|---|---|---|---|---|
| `p6-2m` 单网格（分母） | 0.6557 | — | 1 | 2,000,000 | 6,000,000 | 2.747 | 200 |
| `default`（Sponza 合并批） | 1.6343 | 0.0322 | 2 | 203,296 | 609,888 | 3.698 | ~170 |
| `meshlet-teapot-cull`（21 簇） | 1.6351 | 0.0554 | 3 | 1,006（13 簇） | 832 | 3.723 | 170.1 |
| `meshlet-2m`（全提交 42,347 簇） | 5.4067 | 0.0318 | 3 | 2,699,953 | 3,315,201 | 7.469 | 103.8 |
| `meshlet-2m-cull` | 2.2774 | 4.3891 | 3 | 421,794（8,066 簇） | 516,224 | 8.835 | 88.3 |

**读法**：

- `p6-2m` 是 P6 判据的**分母**（单网格直画 200 万三角形）：几何阶段 −40% 门槛 `0.393 ms`，VS 调用 −60% 门槛 `2,400,000` 个顶点槽。
- `default` 的 203,296 个三角形比 2M 那档慢 2.5 倍 —— 几何时间不由三角形数决定（决策 99、105）。
- meshlet 臂的三角形/槽数取自 `[meshlet] submitted ...`，不是 `[SelfTest] telemetry`（后者数不到 GPU 命令表那一笔，见决策 104）。
- `meshlet-2m-cull` 的 `SceneGpuCull` 4.3891 ms 是串行压缩的代价（≈102.4 ns/簇）。该段已改成并行（决策 106），上表的 4.3891 只作历史对照，现行数字见下一节。

## P6-4 并行压缩后（Release，2026-12-01）

| 场景 | Geometry ms | SceneGpuCull ms | draws | 提交三角形 | 提交 VS 槽 | GPU frame ms | FPS |
|---|---|---|---|---|---|---|---|
| `meshlet-2m-cull` | 2.2898 | 0.3313 | 3 | 421,794（8,066/42,347 簇） | 516,224 | 4.669 | 140.3 |
| `meshlet-teapot-cull` | 1.6307 | 0.0636 | 3 | 1,006（13/21 簇） | 832 | 3.713 | 172.3 |

读法：压缩段从 4.3891 降到 0.3313 ms（−92.5%），提交量一格未变；串行循环只剩 `numSupers` 次迭代（42k 簇 = 11 次），剩下的 0.33 ms 由 5 次 dispatch 的固定开销与簇表重复遍历决定。teapot 一档反而 +0.0082 ms，固定成本在小分母上要单报。

## P6 几何耗时按簇计（Release，2026-12-01）

同内容 A/B：`build\assets\p6-2m.scene.json` 的单个 200 万三角形网格直画，与同一份网格切出的 `build\meshlet\p6-2m.idx` 叠着画 —— 两臂画面内容相同，只有提交方式不同（120 帧 × 2 次 / 剔前 10 帧 / 池化中位）。

| 臂 | 提交簇 | 提交三角形（plain + meshlet） | Geometry ms | meshlet 净耗时 | 每簇 |
|---|---|---|---|---|---|
| `p6-2m`（仅 plain） | — | 2,000,000 + 0 | 0.6557 | — | — |
| `p6-2m-meshlet-cull` | 8,066 | 2,000,000 + 421,794 | 1.3642 | 0.7085 | 87.8 ns |
| `p6-2m-meshlet`（全提交） | 42,347 | 2,000,000 + 2,496,657 | 4.4931 | 3.8374 | 90.6 ns |

读法：① **meshlet 几何耗时 ≈ 89 ns × 提交簇数，截距 ≈ 0** —— 簇数涨 5.25 倍、耗时涨 5.42 倍；② 每顶点 1.39 ns（meshlet）对 0.11 ns（plain，6,000,000 槽 / 0.6557 ms），差 12.7 倍；③ 拿 `[meshlet] submitted` 与 `[SelfTest] telemetry` 直接对照是错的，两者分开计数，meshlet 臂的真实提交量是两者之和；④ 这两臂里每簇的三角形数（52）与顶点数（64）固定，所以「每簇 / 每三角形 / 每顶点」三种说法在这组数据上等价，还分不出是每次 indirect 绘制的固定开销还是簇内解包的每顶点成本。
## P6 分叉实验：每命令 89 ns（Release，2026-12-01）

判据：同簇数下把每条 meshlet 命令的 `instanceCount` 从 1 改成 N（`--meshlet-instances <n>`）。每簇顶点/图元工作翻 N 倍、命令数不变 —— 耗时随 N 涨是每顶点成本，不涨是每命令固定成本。`p6-2m-meshlet-cull`，8,066 簇，其余口径同上节。

| instanceCount | Geometry ms | SceneGpuCull ms | 提交三角形 | 每簇顶点工作 | `[meshlet] … instances` |
|---|---|---|---|---|---|
| 1 | 1.3721 | 0.3077 | 421,794 | 1× | 1 |
| 2 | 1.3468 | 0.3033 | 421,794 | 2× | 2 |
| 4 | 1.3230 | 0.3099 | 421,794 | 4× | 4 |
| 8 | 1.4471 | 0.3081 | 421,794 | 8× | 8 |

读法：① 顶点工作翻 8 倍、Geometry 只在 1.32~1.45 ms 之间来回（±4% 噪声），**没有趋势** → 成本挂在「每条命令」上，不挂在顶点/三角形上；② 上一节的「每顶点 1.39 ns」是拿簇数当分母除出来的假象，作废；③ 本组数据照不到片元段（N 份实例完全重合，被早深度测试否掉）；④ 探针自证靠 `instances <n>` 一列：没有它，「耗时不变」与「探针没生效」分不开。

## Hi-Z 退役后（Release，2026-12-01）

删掉 `GeometryPass` 的 `HiZBuild` 图 pass 之后重测（`tools\PassMedian.ps1 -Config Release -Scenario default`，
120 帧 × 2，剔前 10，池化中位）：

| pass | 中位 ms | 占帧 |
|---|---|---|
| Geometry | 1.6357 | 45.6% |
| SSAO | 0.5361 | 15.0% |
| SunFlare | 0.4449 | 12.4% |
| Lighting | 0.2849 | 7.9% |
| SSAOBlur | 0.2171 | 6.1% |
| TAA | 0.1705 | 4.8% |
| Shadow | 0.1120 | 3.1% |
| Cloud | 0.0818 | 2.3% |
| Present | 0.0573 | 1.6% |
| SceneGpuCull | 0.0319 | 0.9% |

读法：① 与上一张表逐行比，**少了 `HiZBuild` 一行（原 0.0635 ms）**，其余 pass 在噪声内不变；
② Geometry 仍是 1.6357 ms（决策 108 的那 17.5% 还在，本次没动它）；③ `[SceneGpu] cull stats` 里的
`hiz*` 字段现在恒为 0（不再有人建金字塔）；④ 帧时间差（0.06 ms）小于这一档 ±10% 的噪声，别拿它当性能结论。

## Hi-Z 实现层删除后（Release，2026-12-01）

第二步把 `SceneGpuBatch` 里的实现层也删干净（决策 109）之后再测一遍同一条命令
（`tools\PassMedian.ps1 -Config Release -Scenario default`，120 帧 × 2，剔前 10，池化中位）：

| pass | 中位 ms | 占帧 |
|---|---|---|
| Geometry | 1.6342 | 45.6% |
| SSAO | 0.5388 | 15.0% |
| SunFlare | 0.4475 | 12.5% |
| Lighting | 0.2867 | 8.0% |
| SSAOBlur | 0.2177 | 6.1% |
| TAA | 0.1706 | 4.8% |
| Shadow | 0.1125 | 3.1% |
| Cloud | 0.0817 | 2.3% |
| Present | 0.0573 | 1.6% |
| SceneGpuCull | 0.0319 | 0.9% |

GPU frame 3.583 / 3.5898 ms，FPS 168.779 / 168.898。

读法：① 与上一张表基本重合 —— 实现层删除**不省 GPU 时间**（金字塔已经没人建了），省的是代码、
描述符与显存；② 但 `[SceneGpu] cull stats` 行短了三列（`hiz=` / `hizLevels=` / `hizEnabled=`），
按这行做断言的回归要看 `hizTests=`；③ 60 帧 VVL `errors=0 warnings=0`、截图逐像素
`meanAbsDiffPerChannel 0.0104/255`（差异 >8 的像素 238 / 2,073,600）—— 删的确实是死链。

## 几何管线 split 后（Release，2026-12-01，决策 110）

`default`（Sponza）场景，120 帧 × 2 次、剔前 10 帧、池化中位：

| 臂 | Geometry ms | draws | triangles | vertices | 画面（vs 改动前基线） |
| 默认（合并批） | 1.2868 | 2 | 203,296 | 609,888 | `mean 0.0116/255`，282 像素 >8 |
| `--no-merged-buffers` | 1.1426 | 104 | 270,459 | 811,377 | 同上量级 |

读法：
- 与决策 109 那版基线（1.6342）相比各省 0.21~0.35 ms，收益全部来自 early-Z 恢复，与 draw 数无关。
- 两臂之间的差距从 +16.7% 缩到 **+12.6%**，剩余部分仍与视图深度复杂度相关（render-scale 0.25 与正对墙机位都会让它消失）。
- 两条臂的 `[Validation] errors=0 warnings=0`。

### 干净 A/B：`--voxel-world 1`（两臂三角形/顶点完全一致：336,889 / 857,644）

| 臂 | 拆分前 Geometry | 拆分后 Geometry |
| GPU 提交路径（4 draws） | 0.7352 ms | **0.3727 ms** |
| 逐模型路径（106 draws） | 0.5795 ms | **0.3772 ms** |
| 相对差 | **+27%（GPU 更慢）** | **−1.2%（GPU 略快）** |

结论：P2 那条「GPU 提交路径比逐模型路径慢 17~27%」的回归，主因是 `discard` 让整条管线失去 early-Z（决策 110），
不是提交方式；拆完管线后在干净 A/B 上已经反号。Sponza 上残留的 +12.6% 属于单条 draw 内多材质 bindless
采样叠加深度复杂度的每片元成本，按已知限制记录。


### ④ 第一步：全索引单命令 vs 逐簇命令（2026-12-01，决策 111）

`tools/PassMedian.ps1 -Config Release -Scenario p6-2m-meshlet-cull` 与同一条加 `-CVar "r.meshlet.perCluster=true"`（决策 130 后；旧的 `-MeshletPerCluster` 已删）
（后者 = P6-3 的逐簇命令表）。Release / 120 帧 / 剔前 10 帧 / 2 run 中位：

| 臂 | Geometry | 净成本（减 plain） | FPS |
| plain `p6-2m`（不画 meshlet） | 0.6542 ms | — | 201.9 / 203.3 |
| `--meshlet-per-cluster`（8,066 条间接命令） | 1.3621 ms | 0.708 ms | 141.3 / 169.3 |
| 全索引单命令（`-DTINY_CLUSTER_STATE` + 退化） | **1.2347 ms** | **0.580 ms** | 168.3 / 171.6 |
| 单命令 + 临时全部退化（归因探针，已回退） | 0.8642 ms | 0.210 ms | 174.8 / 181.1 |

拆账：命令侧 (0.135 + 0.17) / 8,066 ≈ **38 ns/条**（决策 107 的 89 ns 高估约 2 倍）；
**0.36 ms 是 421,794 个可见三角形自己的片元成本**，是净成本的地板；0.21 ms 是把 7.49M 个索引全过一遍的成本。

- 两臂 `[Validation] errors=0 warnings=0`；截图 A/B `meanAbsDiffPerChannel 0.0104/255`，>8 的像素 243 / 2,073,600。
- 展开表 40 MB + 索引 30 MB 必须 device-local：host-visible 版本 Geometry 6.5154 ms（PCIe 取数），别拿那个读数做判断。

### ④ 第二步：紧凑索引单命令（2026-12-01，决策 112）

Release / 120 帧 / 丢 10 帧 / Runs 4 / 440 样本中位数，`p6-2m` 场景，相机
`-4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765`：

| 臂 | Geometry | SceneGpuCull | Geometry 净成本 | 说明 |
| --- | --- | --- | --- | --- |
| plain（`p6-2m`） | 0.6555 ms | 0.0116 ms | — | 1 draw / 2M 三角 |
| `--meshlet-per-cluster`（P6-3） | 1.3623 ms | 0.2841 ms | 0.707 ms | 8,066 条间接命令 |
| `--meshlet-full-index`（决策 111） | 0.9211 ms | 0.2827 ms | 0.266 ms | 1 条命令 / 7.49M 索引 |
| 缺省（决策 112 紧凑单命令） | 0.7453 ms | 0.5218 ms | **0.090 ms** | 1 条命令 / 1.27M 紧凑索引 |

- 紧凑臂重复一轮：Geometry 0.7475 / SceneGpuCull 0.5378（Geometry 抖动 ≈0.3%，cull ≈3%）。
- `gpuFrame` 的 run 间漂移 ±0.3 ms（3.23 / 3.54 都出现过），帧时间层面的 ±0.07 ms 差异不作结论。
- 截图 A/B（`--screenshot-frame 40 --screenshot-viewport`，1135×756）：紧凑臂 vs P6-3 臂
  **0 像素**超阈值；决策 111 臂在谓词修正后同样是 0 像素（修正前差 63,415 像素）。
- 三条臂 `[Validation] errors=0 warnings=0`，`TinyEngine --meshlet-selftest / --meshlet-cull-selftest /
  --meshlet-render-selftest build\meshlet\p6-2m.idx` 全 PASS。

**对决策 111 读数的修正**：111 记的 Geometry 1.2347 ms / 净 0.580 ms 是在
`meshlet.vert` 只测 `kStateVisible` 的谓词下测的，等于把「可见但未发射」的父级 LOD 也画了一遍；
改成 `visible & emitted` 之后是 0.9211 ms / 净 0.266 ms。结论方向不变，绝对值以本节为准。

### ④ 第三步：不拷索引 —— run 合并命令（2026-12-01，决策 113）

Release / 120 帧 / 丢 10 帧 / 取中位；p6-2m 场景，同一构建同一会话。

| 臂 | Geometry | SceneGpuCull | FPS | 备注 |
| --- | --- | --- | --- | --- |
| plain `p6-2m` | 0.6553 | 0.0112 | 159.7–207.1 | 1 draw，2M tri |
| `--meshlet-per-cluster` | 1.3599 | 0.2786 | 141–169 | 8,066 条命令 |
| `--meshlet-full-index` | 0.9172 | 0.2787 | — | 1 条命令，过 7.49M 索引 |
| 紧凑索引（决策 112 默认，合并访存拷贝） | 0.7434 | 0.4474 | 179.98–184.01 | 拷 5 MB |
| `--meshlet-run-commands` | 0.7482 | 0.3792 | 182.05–187.26 | 0 拷贝，1 条命令 |

归因（上一会话的三臂探针）：跳过拷贝 0.6761 / 0.3098，只空转 dispatch 0.6756 / 0.3299
⇒ 5 MB 索引拷贝 ≈0.12 ms（≈42 GB/s），空转 42,347 个 workgroup 只要 ≈0.02 ms。
合并访存后拷贝从 24 GB/s 提到 ≈68 GB/s（cull −0.0744），run 合并把拷贝整个去掉（再 −0.0682）。

命令内容（p6-2m，可见集合正好一段 run）：`count=1`，`firstIndex=6000000`，
`indexCount=1265382 = 421,794 × 3`，`instanceCount=1`。

图像：`--meshlet-run-commands` / 紧凑臂 与 `--meshlet-per-cluster` 40 帧截图 **0 像素差**（1135×756，5389 色）。
自测：`--meshlet-selftest` 9861 checks / 0 failures；`--meshlet-cull-selftest` 26 checks PASS；
`--meshlet-render-selftest` 9 checks PASS；`[Validation] errors=0 warnings=0`，各臂 exit 0。

### ④ 收口：run 合并臂转默认 + 删紧凑路径 + telemetry 改真读数（2026-12-01，决策 114）

| 臂 | Geometry | SceneGpuCull | 净几何成本 | 备注 |
| --- | --- | --- | --- | --- |
| plain `p6-2m`（无 meshlet） | 0.6528 | 0.0113 | — | 1 draw call |
| **缺省（run 合并）** | **0.7475** | **0.3514** | **0.0947** | 1 条命令，0 拷贝 |
| `--meshlet-per-cluster` | 1.3650 | 0.2780 | 0.7122 | 8,066 条命令 |
| `--meshlet-full-index` | 0.9221 | 0.2766 | 0.2693 | 过全表 7.49M 索引 |

- run 臂 cull 0.3792（决策 113）→ **0.3514**：run 模式下跳过 stage 5..9 的逐簇命令表扫描+写入
  （那张表随后被 run 命令覆盖、没人读），值 0.028 ms。与 0.2780 的差 0.0734 = run 自己的 6 趟扫描（10..15）。
- telemetry 口径修正：
  - 旧 `[meshlet] submitted clusters 1 | triangles 421794 | vertex slots 64 | instances 1`
  - 新 `[meshlet] draw commands 1 | visible clusters 8066 | triangles 421794 | vertex slots 1265382 | instances 1`
  - `vertex slots = ΣindexCount`（顶点着色器真实调用数，1265382 = 421794 × 3）；`visible clusters`
    从 `state[]` 的 emitted 位现数（host 读回），与逐簇臂的 8,066 条命令一致。
  - **决策 111/112/113 表里的 vertex slots 列作废**（那是「命令数 × 64」的猜值）。
- 代码收口：`shaders/cluster_cull.comp` 绑定 11 → 8（0..6 + 7 IndexBase），stage 10..14 删除、
  run 阶段重编号 10..15；`MeshletRenderPath` 的 `compactIndices` / `singleCommand` /
  `recordSingleCompact()` 删除；`--meshlet-run-commands`、`--meshlet-skip-index-copy` 两个开关下线。
- 图像：三臂各截一帧（`build-ninja\passtime\arm114-shots\{run,percluster,fullindex}.png`，1135×756），
  run / full-index 对逐簇臂 **0 像素差**（5389 色）。
- 自测：`--meshlet-selftest` 9861 checks / 0 failures；`--meshlet-cull-selftest` PASS；
  `--meshlet-render-selftest` 9 checks PASS；`[Validation] errors=0 warnings=0`，exit 0。
### ④ 第五步：cull 访存摆正 + 「替换绘制」验收读数（2026-12-01，决策 115）

同构建、Release / 120 帧 / 丢 10 / 中位。缺省臂（run 合并）逐阶段：

| 阶段 | Geometry | SceneGpuCull |
| 决策 114 缺省臂 | 0.7475 | 0.3514 |
| run 臂去掉 64× 冗余线程 | 0.7448 | 0.2746 |
| 金字塔按层派发 | 0.7448 | 0.2708 |
| 簇表 / 顶点表 / 索引表 device-local | 0.7448 | **0.0824** |
| 8 字节量化顶点（最终形态） | 0.7460 | 0.0827 |

三臂对照（三条臂的表一起搬走了，所以逐簇臂的价格也被改写）：

| 臂 | Geometry | SceneGpuCull | 净几何 |
| plain `p6-2m` | 0.6528 | 0.0114 | — |
| 缺省（run 合并） | 0.7460 | 0.0827 | 0.0932 |
| `--meshlet-per-cluster` | 0.7490 | 0.0841 | 0.0962 |
| `--meshlet-full-index` | 0.9154 | 0.0842 | 0.2626 |

空场景三臂（本轮新增 `p6-empty` / `p6-empty-meshlet`）：

| 场景 | Geometry | SceneGpuCull |
| `p6-empty`（相机 + 全屏 pass 底价） | 0.0298 | 0 |
| `p6-empty-meshlet`（底价 + 只画 meshlet） | 0.1126 | 0.0730 |
| `p6-2m`（plain 2,000,000 面） | 0.6528 | 0.0114 |
| `p6-2m-meshlet-cull`（2,000,000 面 + meshlet 再画一遍） | 0.7460 | 0.0827 |

⇒ meshlet 画 421,794 面 0.0828 ms（0.196 ns/面）；plain 画 2,000,000 面 0.6230 ms（0.312 ns/面）。
按物体算：meshlet 一路 0.156 ms（几何 0.0828 + 剔除 0.0730）对 plain 一路 0.623 ms，**4.0× 便宜**。
基准表里它显示为「多花 0.093 ms」，因为 meshlet 臂是叠加绘制、把同一颗网格又画了一遍。

口径修正：决策 107 的 89 ns/条、决策 111 的 38 ns/条都混进了 PCIe 取簇表的成本；簇表搬到
显存后，逐簇命令表与单命令的差只有 0.003 ms / 8,066 条 ≈ 0.4 ns/条。

验证：三自测（`--meshlet-selftest` / `--meshlet-cull-selftest` / `--meshlet-render-selftest`）全 PASS；
`[Validation] errors=0 warnings=0`；8 字节量化顶点与 16 字节版本的截图差 468/858,060 像素（0.055%，
均值 0.03/通道），截图在 `build-ninja/passtime/arm115-shots/run.png`。


### ④ 第六步：meshlet 替换绘制 + 多物体 + LOD 过渡（2026-12-01，决策 116）

Release / 120 帧 / 丢 10 / 中位 / Runs 4 / p6-2m：

| 臂 | Geometry | SceneGpuCull | draw calls | 三角形提交 |
| plain `p6-2m` | 0.6499 | 0.0113 | 1 | 2,000,000 |
| `p6-2m-meshlet-replace` | 0.4516 | 0.0853 | 1 | 491,538 |
| `p6-multi`（+512 立方体） | 0.6913 | 0.0117 | 1 | 2,004,716 |
| `p6-multi-meshlet-replace` | 0.4862 | 0.0952 | 2 | 4,716 + 491,538 |

- 单物体 −30.5%、多物体 −29.7%；三角形提交与 VS 调用都降到原来的四分之一。
- 替换位姿下可见集合被切成 591 个 run（预览姿态只有 1 个）。

LOD 过渡（相机沿视线等比推远，TinyEngine / 120 帧 / 中位）：

| 距离 | Geometry | emitted（L0/L1/L2） | 三角形 |
| ×1 | 0.5876 | 7,649 / 331 / 0 | 491,538 |
| ×4 | 0.5602 | 7,725 / 692 / 0 | 515,053 |
| ×16 | 0.5152 | 5,767 / 2,299 / 0 | 477,857 |
| ×32 | 0.1896 | 29 / 4,416 / 0 | 232,783 |
| ×64 | 0.1024 | 0 / 5,034 / 0 | 263,044 |

- 切换点很晚（16× → 32× 之间整层换掉）；第三层在 0~64× 全程没被选中。
- 截图：`build-ninja\passtime\arm116-shots\{engine-plain,engine-replace,engine-replace-high}.png`。替换臂画面为探针着色（橙色、无雾），贴地相机下有一条黑带（球-近平面剔除挖洞），抬高到 y=20 后消失。
- 自测：`--meshlet-selftest` / `--meshlet-cull-selftest` / `--meshlet-render-selftest build\meshlet\p6-2m.idx` 全 PASS；`[Validation] errors=0 warnings=0`。

### ④ 第七步：材质与雾接进 meshlet（2026-12-01，决策 117）

雾不在几何 pass（`lighting.frag:460-463` 按 G-Buffer 世界位置混），所以这一步只补材质：meshlet 管线让出 set 0 给渲染器全局集（材质因子表 binding 10），剔除 state 挪到 set 1；frag 用法线导数代替资产缺失的法线。

| 臂 | Geometry | SceneGpuCull | draw calls | 面 / VS 调用 |
| --- | --- | --- | --- | --- |
| plain `p6-2m` | 0.6492 | 0.0113 | 1 | 2,000,000 / 6,000,000 |
| `p6-2m-meshlet-replace` | **0.4465** | 0.0860 | 1 | 491,538 / 1,474,614 |
| `p6-multi-meshlet-replace` | 0.4809 | 0.0952 | 2 | 4,716 + 491,538 |

- 相对 plain：单物体 **−31.2%**、多物体 **−25.9%**；与决策 116（0.4516 / 0.4862）持平，材质查表没有可测成本。
- 截图 `build-ninja\passtime\arm117-shots\replace.png`：铜橙探针色消失，表面与 plain 同色系、地平线雾带回归；`[Validation] errors=0 warnings=0`；`[meshlet] draw commands 591 | visible clusters 7980 | triangles 491538 | vertex slots 1474614 | instances 1`。
- 自测：`--meshlet-render-selftest`（9 checks / 0 failures，走自造替代 set 0 的路径）、`--meshlet-cull-selftest`（26 checks PASS）。
- 未结：贴地相机的球-近平面黑带、逐面法线比 plain 更「刻」、贴图未接。

### ④ 第八步：球-近平面黑带的真因是父簇连坐（2026-12-02，决策 118）

| 臂 | Geometry (ms) | SceneGpuCull (ms) | 命令数 | 可见簇 / 三角形 |
| --- | --- | --- | --- | --- |
| plain `p6-2m` | 0.6492 | 0.0113 | 1 | 2,000,000 / 6,000,000 |
| 修复前 `p6-2m-meshlet-replace`（决策 117） | 0.4465 | 0.0860 | 591 | 7,980 / 491,538 |
| 修复后 `p6-2m-meshlet-replace`（缺省 run 臂） | **0.4530** | 0.0863 | 596 | 8,037 / 495,072 |
| 修复后 `--meshlet-per-cluster` | 0.4522 | 0.0805 | 8,037 | 8,037 / 495,072 |
| 修复后 `--meshlet-full-index` | 0.5796 | 0.0798 | 1 | 8,037 / 495,072 |
| 预览臂 `p6-2m-meshlet-cull` | 0.7491 | 0.0832 | 8,066 | 8,066 / 421,794 |

- 真因：`stageSelect()` 里 `kStateDead` 同时表示「不可见」和「谱系已画过」，父簇被视锥判掉就把它标 dead，子层读 `parentDead` 后整棵子树跳过；而粗层包围球对细层顶点并不保守。黑带宽度处粗层球滑到近平面后侧、细层仍在画面，于是留下空洞。决策 116 记的「球-近平面剔除失败」作废，`sphereOutsideFrustum` 本身是对的。
- 探针：只拿掉 `kCullViewFlagFrustum` → 黑带消失、31,268 簇 / 1,935,392 面；只把 `stageSelect` 的 `!visible` 从 dead 条件里去掉（frustum 恢复）→ 黑带消失、8,037 簇 / 495,072 面。
- 修复：`if (emit || parentDead) bits |= kStateDead;` + CPU 参考 `selectNode()` 同步下探；自测 26 → **30 checks**（新增 CPU check 17/18、GPU parity case H/I），`--meshlet-cull-selftest` PASS。
- 截图 `build-ninja\passtime\arm118-shots\replace-fixed.png`（1920×1080，`[Validation] errors=0 warnings=0`）：黑带消失；与 `arm117-shots\nofrustum.png` 比 mean 0.0741 / >8 521 像素，与 `arm117-shots\replace.png` 比 mean 4.7653 / >8 22,839 像素。
- 其余自测：`--meshlet-selftest`（9,861 checks / 0 failures）、`--meshlet-render-selftest build\meshlet\p6-2m.idx`（9 checks / 0 failures）。
- 代价：+57 簇 / +3,534 面 / +0.0065 ms，相对 plain 从 −31.2% 变为 **−30.2%**。
- 未结：贴图（set 1 bindless）未接、法线仍是逐面导数（资产 v2 缺法线段）、LOD 包围球未按子层保守重算。

### ④ 第九步：材质贴图接进 meshlet（2026-12-02，决策 119）

| 臂 | Geometry | SceneGpuCull | 备注 |
| --- | --- | --- | --- |
| plain `p6-2m` | 0.6533 | 0.0113 | 2,000,000 面 |
| **缺省 run + 贴图** | **0.4547** | **0.0857** | 495,072 面 / 596 命令 / −30.4% |
| `--meshlet-per-cluster` | 0.4680 | 0.0817 | `vUv` 恒 0（对照臂） |
| `--meshlet-full-index` | 0.5980 | 0.0801 | 1,485,216 次 VS |
| `p6-multi-meshlet-replace` | 0.4878 | 0.0961 | 多物体 |

- 结构变化：set 0 全局（因子表）/ set 1 材质贴图（4 个 bindless）/ set 2 剔除状态；`PackedVertex` 8 → 12 字节（含 2×uint16 UV）。
- 口径验证：`--meshlet-per-cluster`（`vUv` 恒 0）对 plain = mean 0.3953 / >8 3,217 像素（0.155%）⇒ 贴图采样与因子乘法与普通绘制一致。
- 贴图成本：run 臂 +0.0017、逐簇 +0.0158（噪声内），full-index +0.018（每帧多拉 6 MB 顶点）。
- 未结：UV 是包围盒平面投影（需资产 v2 真 UV）、normalMap 与 plain 一同关着、单材质槽位、emissive/AO 未接。

### ④ 第十步：资产 v2 —— 法线 / UV 进文件，LOD 包围球改保守球（2026-12-02，决策 120）

| 项 | 决策 119（v1） | 决策 120（v2） |
|---|---|---|
| `p6-2m.idx` | 41,986,415 B | 63,628,919 B |
| 顶点 stride | 12 B | 16 B（pos 3×u16 + 簇 u16 + uv 2×u16 + 法线 4×i8） |
| plain `p6-2m` Geometry | 0.6533 | 0.6482 |
| `p6-2m-meshlet-replace` Geometry | 0.4547 | **0.4479**（相对 plain −30.9%） |
| `SceneGpuCull` | 0.0857 | 0.0852 |
| GPU frame | — | 2.4686（plain 2.6316） |
| 三角形 / 簇 / 命令 | 495,072 / 8,037 / 596 | 495,008 / 8,036 / 595 |

- 属性段：法线 `int8 ×4`（w 为填充）、UV `uint16 ×2`，都在 indices 之后；`fileFlags & kFileFlagVertexAttributes` 判定，v1 资产照读。
- UV 量化前折回 `[0,1)`（采样器 REPEAT，`src/RHI/Texture.cpp:536`）；文件 `vt` 的 `v` 按 `src/Scene/Model.cpp:955-960` 取 `1 - v`。
- 父层包围球改成「子层顶点并集」的球（`buildAll` 在 `simplifyUnion` 之前算），`--verify` 改成逐顶点包含判定。
- 与 plain 逐像素差 59.8%：`p6-2m.obj` 没有 `vt`，普通绘制走 `uv = (0,0)`（`src/Scene/Model.cpp:962-965`）采样单 texel，
  meshlet 用的是真平面投影 UV —— 预期差异，不是回归。
- 法线口径对照（临时关掉插值法线）：1,426 像素 / 0.069% 差异。
- 截图：`build-ninja\passtime\arm120-shots\replace-v2.png`、`replace-v2-deriv.png`、`plain.png`、`teapot-empty.png`。
- 向后兼容：`teapot.idx` / `t_recheck.idx`（`fileFlags = 0`，v1）在 v2 二进制下 `--meshlet-render-selftest` 仍 9 checks / 0 failures。
- 自测：`--meshlet-selftest` 9,861 / 0、`--meshlet-cull-selftest` 30 checks、`--meshlet-render-selftest`（p6-2m 与 teapot_v2）9 checks / 0。
- 未结：UV 接缝（焊接键仍只有位置，一个顶点只留第一个角的 UV）、LOD 第三层 32x 之外选不中、阴影未接 meshlet（可见性缓冲 2026-12-15 已接，决策 228）。

### ④ 第十一步：LOD 阈值标定 —— 缺省 64 是在空转，抬上去却会裂（2026-12-02，决策 121）

| base | 命令 | 可见簇 | 三角形 | Geometry | SceneGpuCull | 对全 L0 参考的差异 |
|---|---|---|---|---|---|---|
| 8（全 L0 参考） | — | 8,995 | 557,491 | — | — | 基准 |
| **64（缺省）** | 595 | 8,036 | 495,008 | **0.4484** | 0.0846 | 0.14% |
| 128 | 439 | 4,136 | 237,168 | 0.3917 | 0.0845 | 0.94% |
| 192 | 449 | 3,355 | 184,897 | 0.3878 | 0.0878 | 1.89% |
| 256 | 446 | 3,147 | 170,553 | — | — | 2.99% |

- `--meshlet-lod-debug` 输入分布：`clusters/level: L0 32264 L1 8066 L2 2017`、`leaf pixelRadius px: med 30.43 p90 153.05`、
  `base 64: L0 96.4% L1 3.6% L2 0.0%` ⇒ 缺省阈值下 LOD 基本空转。
- 地形视角（`--camera -4.6485233,20,0.0523994,0.3507974,-17.3302765`）逐像素对全 L0 参考：
  base 128 = 6.38%、base 192 = 11.67%、**强制全 L2 = 38.39%**，且都是黑色缝隙/碎块。
- 真因在资产侧：`tools/meshlet/meshlet_split.cpp:703 simplifyUnion()` 只做最短边坍缩、没有边界锁定，
  相邻组各简化共享边 ⇒ 粗层之间对不上。跨层 T-junction 只是叠加项。
- 新探针：`--meshlet-lod-base <px>`（推常量 `lodBasePixels`，116 → 120 字节）与 `--meshlet-lod-debug`；
  缺省仍是 64，因为抬上去的画面是坏的。
- 截图：`build-ninja\passtime\arm121-shots\{base8,base64,base128,base192,base256}.png`、
  `terrain{8,128,192,L2only}.png`、`cmp8-vs-128.png`、`cmp-terrain.png`、`cmp-L2only.png`。
- 未结：切分器边界锁定 → 层内无缝；层间 T-junction 需裙边或缝合；两件都做完再重新扫阈值。

### ④ 第十二步：边界锁定试验（负结果）（2026-12-02，决策 122）

| 资产 | 上限（顶点/三角形） | 叶子聚类 | 回退组数 | 锁定/并集顶点（典型） |
|---|---|---|---|---|
| teapot | 64 / 124 | 下标顺序 | 3 / 8 | 65 ~ 77 / 197 ~ 256 |
| teapot | 128 / 124 | 重心优先 | **0 / 8** | ≤ 128 |
| 60×60 高度场 | 128 / 124 | 重心 + Morton | 7 / 39 | 108 ~ 162 / 180 ~ 342 |
| 同网格 | 256 / 255 | 同上 | 4 / 39 | 236 ~ 341 / 383 ~ 483 |
| p6-2m（2M 面） | 128 / 124 | 重心优先 | **4,021 / 5,254** | 第二层 236 ~ 341 > 256 |

- 机制：锁定后简化只能丢内部顶点 ⇒ 父簇变「壳」（124 面的父簇顶点 81 → 155），下一层边界占比继续升高，
  而顶点上限固定 ⇒ 单调恶化。4:1 分组时父簇外边界 ≈ 2 × 子簇外边界，任何「父簇上限 ≤ 子簇上限」的格式都不成立。
- 结论：本格式（≤256 顶点、4:1 分组）下边界锁定不可行；仓库回退到 `bbecf02`，资产按旧规则重生成并 `PASS`。
- 正解候选：① 裙边（不动上限与分组，同时盖裂缝与 T-junction）；② 四叉树 / group partition 重构聚类。
- 探针（已删）：`buildKeySpans()` / `markLockedPositions()` / `simplifyUnion(..., const std::vector<uint8_t>& locked, ...)`、
  重心优先叶子生长、Morton 排序、回退计数打印。

### ④ 第十二步补：LOD 粗层是「缩水」不是「裂」（2026-12-02，决策 123）

| 层 | 簇 | 三角形 | 面积和 | 面积/参考层 | 有向/绝对 |
| --- | --- | --- | --- | --- | --- |
| 0 | 32,264 | 2,000,000 | 160,685.3 | 1.000 | 0.996 |
| 1 | 8,066 | 421,794 | 71,229.7 | 0.443 | 0.994 |
| 2 | 2,017 | 74,863 | 21,767.0 | 0.135 | 0.984 |

- 读法：`python tools\meshlet\analyze_asset.py build\meshlet\p6-2m.idx`（退出码 0 = 无告警；本次返回 1，两条 `WARN level N: area is …x the reference level`）。
- 裙边两版（沿法线反向下挤 / 切平面 flange）对全 L2 像素差 19.14% / 20.23%，都盖不住 —— 因为缝不是边界错位，是粗层面积只剩 44% / 13.5%。
- link 条件 + 翻折守卫把 L1 面积比从 0.443 改到 0.446（三角形 421,794 → 421,547），几乎无效 ⇒ 原路子的坍缩本来就基本是流形的；真因是 `--max-vertices 64` 装不下 4:1 分组约 248 顶点支撑的轮廓。
- `--meshlet-lod-base` 保持 64；资产按旧规则重生成（`p6-2m.idx` 63,628,919 B、`teapot_v2.idx` 26,511 B，均 `PASS`）；工作树只留体检脚本 + README 小节。

### ④ 第十四步：父层预算不是瓶颈，坍缩式简化天生丢面积（2026-12-02，决策 124）

格式上限 `kMaxClusterVertices` 64 → 128、`kMaxClusterTriangles` 124 → 255；切分器新增 `--group-size` / `--parent-max-vertices` / `--parent-max-triangles` / `--lock-boundary`（轮廓锁定 + link 条件 + 翻折守卫 + 按组回退计数），坍缩保留顶点改到边中点。

| 资产 / 配置 | L1 面积比 | L2 面积比 | L1 三角形 | 资产字节 |
| 叶子 64/124，父层 64/124（决策 123） | 0.443 | 0.135 | 421,794 | 63,628,919 |
| 叶子 64/124，父层 128/255，4:1（采用） | **0.647** | 0.212 | 931,194 | 78,382,193 |
| 叶子 64/124，父层 128/255，3:1 | 0.688 | 0.408 | — | 84,788,825 |
| 叶子 64/124，父层 128/255，2:1 | 0.689 | 0.489 | — | 88,237,285 |
| 叶子 128/124，父层 128/255，4:1 | 0.412 | 0.114 | 434,705 | 61,819,326 |
| `--lock-boundary`，4:1，128/255 | 0.647 | 0.212 | 931,194 | （4,961 / 8,066 组回退） |

- 逐簇：父簇面积 / 子簇面积 = 0.648，包围盒逐位相同 ⇒ 轮廓在、面积在内部丢；机制是「删一条边 = 直接去掉两个三角形，邻居不长大」，被删三角形面积即损失。
- 运行时（`p6-2m-meshlet-replace`，Release / 120 帧 / 中位 / 2 run）：缺省 `--meshlet-lod-base 64`：Geometry **0.4532** / cull 0.0851 / 515,850 三角形；`--meshlet-lod-base 128`：Geometry **0.4171（−8%）** / cull 0.0850 / **363,392 三角形（−30%）**。
- 视觉（俯视 `y=20`，对全 L0 参考逐像素）：base 128 = **4.37%**（地平线一带仍有可见裂缝）、强制全 L2 = 28.17%（决策 123 时为 20.23% / 38.39%，量化口径不同不可直接比）。
- 自测：`--meshlet-selftest` 9,858 checks / 0 failures（自测向量改成 `kMaxClusterVertices ± 1`）、`--meshlet-cull-selftest` 30 checks PASS、`--meshlet-render-selftest build\meshlet\p6-2m.idx` 与 `teapot_v2.idx` 均 PASS。
- 未结：QEM + 顶点重定位 + 四叉树分组（让「边界顶点数 ≤ 上限/2」成为构造不变式），L1 面积 ≥ 0.9 后再扫阈值。

### ④ 第十五步：QEM 简化让粗层面积回到 1.000（2026-12-02，决策 125）

`simplifyUnion()` 从「最短边坍缩」换成二次误差度量（QEM，面积加权面二次型 + 边界约束平面 + 最优点位移 + link 条件 + 翻折守卫 + 惰性优先队列），`--verify` 的父层包围球改成「子层并集 ∪ 简化后切片」的外接球。

| 指标 | 最短边（决策 124） | QEM（决策 125） |
| `level 1` 面积比 | 0.647 | **1.000** |
| `level 2` 面积比 | 0.212 | **1.001** |
| `level 1` 三角形 | 931,194 | 967,744 |
| `analyze_asset.py` | 2 WARN / suspicious | **0 WARN / ok** |
| 资产 | 78,382,193 B | 78,614,544 B |
| 切分耗时 | 79 s | 95 s |

- LOD 直方图（`--meshlet-lod-debug`，QEM 资产）：base 64 → L0 64.8% / L1 33.9% / L2 1.3%；base 128 → 38.3% / 26.5% / 35.2%（决策 121 时 base 64 是 96.4% L0，LOD 基本空转）。
- 视觉（俯视 `y=20`，对全 L0 逐像素）：base 64 0.03%、**128 0.56%（新缺省）**、192 1.24%、256 2.20%、全 L2 6.43%（QEM 前 28.17%）。
- 运行时（`p6-2m-meshlet-replace`，Release / 120 帧 / 中位 / 4 run）：base 64 0.4547 / 0.0860 / 525,884 三角；**base 128（新缺省）0.4214 / 0.0835 / 389,834 三角**；plain 0.6512 ⇒ 替换臂 **−35.1%**。
- 自测：`--meshlet-selftest` 9,858 checks / 0 failures、`--meshlet-cull-selftest` 30 checks PASS（check 9 显式钉 `lodBasePixels = 64`）、`--meshlet-render-selftest` `p6-2m.idx` 与 `teapot_v2.idx` PASS。
- 未结：同层相邻簇边界不逐位一致 ⇒ 单像素针孔（全 L2 0.093%、缺省 0.038%；决策 126 已定量并判定不值得缝合）。

### 裂缝普查：洞 vs 着色差（2026-12-02，决策 126）

| 对照 | 总差异 | 其中「洞」（A 侧近黑） | 洞占比 |
| 全 L2 vs 全 L0 | 133,336 px（6.430%） | 1,920 px | 0.093% |
| 缺省 128 px vs 全 L0 | 11,477 px（0.553%） | 781 px | 0.038% |

- 差异像素平均最大通道：L2 148.8 vs L0 149.2（亮度相当，非整片漏底）；放大 160×160 确认洞是单像素针孔/T-junction，不是黑块。
- 裙边成本：L1 边界边 1,024,538 → +2.05M 三角形（+212%）；L2 258,096 → +516k（+267%）⇒ 不做。
- `--lock-boundary` 在 2:1 分组下 8,064 / 8,066 组回退、`level 1 err[min=0 max=0]`（一个顶点都没坍缩）⇒ 这条支路封死。
- 结论：剩余 0.04%~0.09% 针孔接受；下一步把时间投到 cull 的 11 趟 dispatch（0.0835 ms）与 Geometry 0.4214 ms。

### 几何耗时归因：顶点 0.105 / 光栅+附件写 0.316 / 片元着色 ≈0（2026-12-02，决策 127）

| 配置（`p6-2m-meshlet-replace`） | Geometry |
| 完整片元，`--render-scale 1.0` | 0.4210 |
| 完整片元，`--render-scale 0.25` | 0.1247 |
| 常量片元（`--meshlet-cheap-frag`），1.0 | 0.4256 |
| 常量片元，0.25 | 0.1184 |

- 线性拟合：完整 `0.105 + 0.316·s²`；常量片元 `0.098 + 0.328·s²` ⇒ **片元着色 ≈ 0**（−0.01 ms，噪声内）。
- 三角形数扫描（scale 1.0）：557,492 面 0.4632；389,834 面 0.4474；375,142 面 0.4439 ⇒ 三角形 −33% 只换 −4% 时间，**像素吞吐受限**。
- G-Buffer 写：2.07M 像素 × 6 target ≈ 12.4M target-write / 0.316 ms ≈ 39 G/s ⇒ ROP 吞吐打满（8 ROP @ 1.7 GHz）。
- 结论：meshlet 自身开销只有 0.105 ms（plain 0.65 的 16%），其余 0.32 是延迟渲染固有的 5 附件写成本；优化 meshlet shader 收益为零。
- 探针开关：`--meshlet-cheap-frag`（`-DTINY_CHEAP_FRAG` 编 `meshlet_cheap.frag.spv`，缺省关闭）。

### ④ 第十八步：meshlet 替换体补上逐像素速度（2026-12-02，决策 128）

| 项目 | 数值 |
| 静态场景 vs 决策 125 基准图 | diff>8 293 / 2,073,600 = 0.014%，mean 0.0358 |
| 运动场景：关模糊 vs 逐像素模糊 | 19,957 px（0.962%），mean 1.6928 |
| 运动场景：关模糊 vs 相机速度场 | 19,901 px（0.960%），mean 1.6848 |
| 运动场景：逐像素 vs 相机速度场 | 158 px（0.008%），mean 0.0238 |
| Geometry / SceneGpuCull（Runs 4） | 0.4254 / 0.0831（决策 125：0.4214 / 0.0835） |

- 数据通路：set 2 binding 1 的 UBO 64 → 128 B（`normalMatrix` + `prevViewProjectionModel`），VS 输出 `vCurrClip`/`vPrevClip`，
  FS 取半分辨率 NDC 差，与 `mrt.frag:558-561` 同口径；`GeometrySystem` 缓存上一帧的 `projection * view` 与 model。
- 运动截图需临时把 `config/engine.json` 的 `motionBlur.enabled` / `taa.enabled` 打开（默认 false），测完必须还原。
- 自测：`--meshlet-selftest` 9858 checks / 0 failures、`--meshlet-cull-selftest` 30 checks、`--meshlet-render-selftest` PASS。
- 未结：上一帧 MVP 用 CPU 缓存，与 TAA 的 `previousProjectionView` 可能差一帧；逐簇臂速度仍为 0（不替换绘制）。

### ④ 第十九步：CVar 注册表（2026-12-02，决策 129）

| 项目 | 结果 |
| `--cvar-selftest` | 26 checks / 0 failures |
| `--set r.meshlet.lodBase=192` vs `--meshlet-lod-base 192` | 327 命令 / 3,654 簇 / 385,234 三角（完全一致） |
| `--set r.meshlet.cheapFrag=true` vs legacy | 图差 431 px（0.021%），对贴图版差 61.5% |
| 坏值 / 未知名 | `[cvar] …` + exit 2（窗口、设备、JobSystem 都未创建） |
| PassMedian `-CVar` | `- engine args: … --set r.meshlet.lodBase=192`；Geometry 0.4207 / cull 0.0849 |

- 收入 `src/Core/CVar.{h,cpp}`（注册表 + 唯一赋值入口），`main.cpp` 的 `--set` / `--cvar-list` / `--cvar-selftest`，
  `Application::registerEngineCVars()` / `applyEngineCVars()`，`tools/PassMedian.ps1` 的 `-CVar`。
- 已迁 3 项：`r.meshlet.lodBase`、`r.meshlet.cheapFrag`、`r.meshlet.lodDebug`；其余开关仍是各自五处。
- 未结：控制台命令、ini 持久化、其余 meshlet 开关迁移。

### ④ 第二十步：meshlet 专用开关全部迁进 CVar（2026-12-03，决策 130）

| 项目 | 结果 |
|---|---|
| 替换绘制 `--meshlet-replace` vs `--set r.meshlet.replace=true` | 同为 `replace draw \| key p6-2m`，`draw commands 325 \| triangles 395700` |
| 逐簇臂 `--meshlet-per-cluster` vs `--set r.meshlet.perCluster=true` | 同为 `command arm: per-cluster` |
| 成本探针 `--set r.meshlet.instances=3` | 遥测 `instances 3`，簇与三角不变 |
| `PassMedian -CVar "r.meshlet.lodBase=192"` | Geometry 0.4201（2 run）/ 0.4195（1 run） |
| 自测 | `--cvar-selftest` 26 / 0；`--meshlet-cull-selftest` PASS；`--meshlet-selftest` 9858 / 0 |

- `main.cpp` 删除七个 meshlet 本地开关变量；`Application::registerEngineCVars()` 新增 4 项，`applyEngineCVars()` 统一注入。
- `tools/PassMedian.ps1` 删除 `-MeshletInstances / -MeshletLodBase / -MeshletCheapFrag / -MeshletLodDebug / -MeshletFullIndex / -MeshletReplace / -MeshletPerCluster`，只留 `-CVar`（破坏性删除，已同步文档）。
- 未结：控制台接入、ini 持久化、非 meshlet 开关迁移。

#### 复核修正（2026-12-03）

- 旧专用参数不再静默吞掉 `set()` 的错误：`--meshlet-instances 0` / `--meshlet-lod-base abc` 现在 exit 2 并打印 `[cvar] …`。
- `r.meshlet.instances` 范围 1..64 → 1..1024；`r.meshlet.lodBase` 下限 8.0 → 0.0（0 = 用缺省 128，保留旧哨兵语义）。
- 删除死代码 `FirstApp::setCVar()` 与 `main.cpp` 的 `cvarAssignments`；const `find()` 去掉 `const_cast`；`selfTest` 的恒真式断言换成真实的 resetAll 检查（27 checks）。
- 复验：`--cvar-selftest` 27/0、三个 meshlet 自测全绿、`--meshlet-replace --set r.meshlet.instances=3` 遥测 `instances 3`。

### ④ 第二十一步：视觉回归工具升级（2026-12-03，决策 131）

| 项 | 结果 |
| 口径自证（决策 126 存档图） | `q-base8 vs q-base100000` over8 133,336（6.430%）、hole_like 1,920（0.093%）；`q-base8 vs q-default` 11,477（0.553%）/ 781（0.038%） |
| `-Mode viewport` 可复现性 | 1135×756，两次 `diff_px 0`、`mean 0.0000` |
| `-Mode runtime` 噪声 | 1920×1080，两次 `diff_px 466（0.022%）`，全部在 ImGui Performance 面板 bbox |
| 金标通过 | `-Golden … -MaxMeanDiff 0.1` → PASS，exit 0 |
| 回归拦截 | `p6-2m-plain` vs `p6-2m-replace` 金标 → mean 23.5594 / 10.544% → exit 1 |
| `Validate -Only p8-golden-diff` | PASS |
| `Baseline -Action Diff`（新路径） | `visual: mean diff = 0.01 (limit 2)` → `DIFF PASS` |

- 工具：`tools/image_diff.py`（全分辨率、`hole_like` 分类、差图、`--json`）、`tools/Screenshot.ps1`
  8 个预设 + `-Mode viewport|runtime` + `-Golden`、`tools/Validate.ps1` 的 `p8-golden-diff`、
  `tools/golden/p6-2m-replace.png`（1135×756）。
- 旧口径作废：`Screenshot.ps1` 原先的 `step = 2` 采样 `pct_pixels_over_8` 不再代表整帧比例。

### ④ 第二十二步：视觉回归补齐四条臂（2026-12-03，决策 132）

| 项 | 结果 |
| 金标（`-Mode viewport`，1135×756） | `p6-2m-replace`（已有）/ `p6-2m-plain` / `p6-multi-replace` / `p6-empty-teapot` |
| 四张金标复跑 | 全部 `diff_px 0`、`mean 0.0000` |
| `Validate -Only p8-golden-diff` | 4/4 PASS |
| `Baseline -Action Diff` | `mean diff = 0.0062 / diff_px=159 / over8=145 / hole_like=45 / bbox=(109,119)-(157,129)`（窗口截图，FPS 文本计入 hole_like） |
| `diff.json` | 新增 `visual { source, diffPx, over8, holeLike, bbox }` 与 `-MaxHoleLike` 门（缺省 -1 关闭） |

- 预设修正：`p6-multi-replace` 原先指向不存在的 `build\assets\p6-multi.scene.json`，改为 `p6-2m` 场景 + `--cube-field 512`（与 PassMedian 的 `p6-multi` 一致）。

### ④ 第二十三步：LOD 进金标 + 截图可复现性自检（2026-12-03，决策 133）

| 项 | 结果 |
| 金标 | 6 张：`p6-2m-replace` / `p6-2m-plain` / `p6-multi-replace` / `p6-empty-teapot` / `p6-2m-lod2`（`lodBase=8192`，强制全 L2）/ `p6-2m-lodbase8`（全 L0 参考） |
| `Validate -Only p8-golden-diff` | 6/6 PASS |
| `Validate -Only p8-golden-selftest` | 同预设连拍两张，零容差 → PASS（0 像素差） |
| 预设修复 | `p6-2m-lod2` 的 `--set r.meshlet.lodBase=100000` 超出决策 130 定下的 `0..8192`，此前直接 exit 2；改成 `8192` |

- 语义提醒：`p6-2m-lod2` 是「强制全 L2」的极端参考，不是缺省 LOD；缺省 LOD 由 `p6-2m-replace` 覆盖。

### ④ 第二十四步：金标改采运行时截图（2026-12-03，决策 134）

| 项目 | editor 视口（旧） | 运行时 + `r.ui.panels=false`（新） |
| --- | --- | --- |
| 尺寸 | 1135×756 | 1920×1080 |
| 遥测 | `draw commands 1 / 8,066 / 967,744` | `draw commands 353 / 4,282 / 389,834` |
| `lodBase` 128 vs 8192 | 0 像素差 | 83.187%（mean 38.2121，hole_like 7.364%） |
| 重复两跑 | 0 像素差 | 0 像素差 |

六张金标全部重生成（312,857 B ~ 2,423,890 B）；`Validate -Only p8-golden-diff` 6/6 PASS、
`p8-golden-selftest` PASS（two captures, 0 pixel diff）。决策 132/133 的旧金标作废。

### ④ 第二十五步：P3 收口与首帧 hitch 定位（2026-12-03，决策 135）

| 判据 | 目标 | 实测 |
| --- | --- | --- |
| 状态切换下降 | ≥ 40% | cube-field 512 **−28.5%**（14.0 → 10.0 条/帧，冗余 4.0）；default −26.6% |
| 首帧 hitch | ≤ 3.00× | cube-field **1.57×**（7.03 ms @frame 1 / 4.49 ms）；default **2.78×**（9.96 / 3.58） |
| cube FPS | ≥ −2% | 中位帧 3.62 ms（开缓存）vs 3.62 ms（`--no-pipeline-cache`）⇒ 0% |
| PSO 去重 | — | 图形 32 条 / 状态 27 种 / 完全相同 0 条 / 建管线 8.0 ms ⇒ 收益 0，P3-4 不做 |
| LightingPass 命令表 | — | 1 条全屏 draw、`unmanaged=0.0` ⇒ P3-3 不适用 |

`FrameStats` 新增 `@frame N` 定位与 `[FrameTime] hitch first | … verdict=PASS/FAIL` 一行。

### ④ 第二十六步：velocity 验收第一次有数（2026-12-03，决策 136）

| 场景（静态相机，1/64 采样，30 帧累加） | `vel=` | `matrix=` | 差值 | >0.5px |
|---|---|---|---|---|
| `p6-empty` | 0.000 | 0.476 | 0.476 | 0.00% |
| `p6-2m`（地形） | 0.279 | 0.476 | **0.197** | **0.00%** |
| 默认 Sponza | 26.396 | 0.476 | 26.729 | 30.89% |
| Sponza `--no-merged-buffers` | 8.934 | 0.000 | 8.934 | 27.72% |
| cube-field 512（静态） | 27.155 | 0.476 | 27.489 | 30.92% |
| cube-field + motion 2000 | 27.603 | 0.476 | 27.879 | 36.38% |
| Sponza + `--streaming-fly 6` | 23.144 | 5.346 | 18.793 | 74.08% |

- 探针改动：`shaders/taa.frag` 的 ProbeBuffer 4 → 6 个 uint，新增 `probeVelUnits` / `probeMatrixUnits`；`src/Render/TAAPass.cpp` 缓冲 24 B、`readProbe()` 打印 `vel=` / `matrix=`。
- 顺带修：`src/Render/SceneGpuBatch.cpp:1222-1228` 静态实体不再继承陈旧的 `previousMatrix`（读数未变，属隐患清理）。
- 结论：第一条验收在地形内容上通过（0.197 px），默认场景/cube-field 不通过（26~28 px，矩阵侧恒 0.476 px ⇒ 错在速度图）；`--no-merged-buffers` 把 26.4 → 8.9 px，主体在实例/合并路径，另有 8.9 px 残留未定位。
- TAA 在 `config/engine.json` 默认关闭，测量时临时开启并已还原。
- 未结：第二条验收（静态区时域方差 -30%）需要多帧连拍 + 抖动与 TAA 解耦，仍缺基础设施。

### ④ 第二十七步：velocity 验收的隔离实验与首帧修复（2026-12-03，决策 136 复核修正二）

| 场景 | `meanDiff` | `vel=` | `matrix=` | >0.5px |
| 空场景 | 0.476 | 0.000 | 0.476 | 0.00% |
| 普通实体球（半径 1000 / 100） | 0.000 | 0.000 | 0.000 | 0.00% |
| 球 + `skybox: true` | 30.7~34.2 | 33.9 | 0.476 | 29.0% |
| 球 + `skyGeometry: true` | 49.6~53.2 | 49.5 | 0.476 | 94.5% |
| `p6-2m-meshlet-replace`（修首帧前） | 41.451 | 40.983 | 0.476 | 2.02% |
| `p6-2m-meshlet-replace`（修首帧后） | **0.476** | 0.000 | 0.476 | 0.00% |

- 异常只与管线绑定相关（同一几何走普通管线为 0）；`colorWriteMask = 0` 的修法实测无效并已回退。
- 探针底噪 0.476 px（`projectionView` vs `previousProjectionView` 的抖动偏差），验收线 0.5 px 只剩 0.024 px 余量。
- 未定位：`skyboxPipeline` / `skyGeometryPipeline` 为何把 25~50 px 写进速度附件；P5 第二条验收（静态区时域方差 −30%）未做。

#### 复核修正（三）：速度附件里不是速度（2026-12-03）

| 场景 | `vel=` | `center=`（附件中心纹素原样值） |
| 空场景 | 0.000 | (0.000, 0.000) |
| 普通实体球 | 0.476 | (-0.000, -0.000) |
| 球 + `skybox: true` | 31.1~33.5 | (82.125, -47.188) 等，每次运行不同 |
| 球 + `skyGeometry: true` | 38.6~43.6 | (1489.000, -503.500) / (0.030, 0.030) |
| `p6-2m-meshlet-replace` | 0.476 | (-0.000, -0.000) |

- 改 `sky_geometry.frag` 的 `outVelocity`（0 → 0.25 → 0.0625）读数完全不变；清屏色实验（临时改 `(0.5, 0.25)`）证明空场景读到清屏值、天空场景被别的绘制覆盖 ⇒ 天空实体被画两次，第二次走普通几何管线且 `previousModel` 读到无效数据。

### ④ 第二十七步：速度图的「没人写」像素（2026-12-03，决策 137）

TAA 临时打开、静态相机、`--selftest 40 --velocity-probe`：

| 场景 | meanDiff | vel | matrix | `>0.5px` | 判废占比 |
| --- | --- | --- | --- | --- | --- |
| `p6-empty` | 0.476 | 0.000 | 0.476 | 0.00% | 0.00% |
| 默认场景 | 0.000 | 0.476 | 0.476 | 0.00% | 0.00% |
| `--cube-field 512` | 0.000 | 0.476 | 0.476 | 0.00% | 0.00% |
| `p6-2m` 预览臂 | 0.099 | 0.377 | 0.476 | 0.00% | 0.00% |
| `p6-2m` 替换臂 | 0.476 | 0.000 | 0.476 | 0.00% | 0.00% |
| `m136-e-skygeom` | 4.368 | 3.894 | 0.476 | 0.05% | 94.34% |

- 真因：`cloud` / `water` / `glass` / `particle` / `viewmodel` 五条 G-Buffer pass 的片元着色器
  没有 `location = 4` 输出，而管线声明了 5 个颜色附件 ⇒ 速度附件内容未定义。
- 兜底：`shaders/taa.frag` 按「相机距离 > 500 且幅度 > 4 px」判废速度并退回矩阵重投影。
- 未结：默认场景 `--streaming-fly 6` 仍 30.212 像素（未定性）；`skybox: true` 实体的 position /
  normal 也未定义；P5 第二条（静态区时域方差 −30%）仍缺时序采集工具。

### ④ 第二十八步：velocity 验收第 1 条的判定（2026-12-03，决策 138）

| 场景 | meanDiff | vel | matrix | >0.5px | 判定 |
| --- | --- | --- | --- | --- | --- |
| `p6-2m` meshlet 预览臂 | 0.476 | 0.000 | 0.476 | 0.00% | 通过 |
| `p6-2m` meshlet 替换臂 | 0.476 | 0.000 | 0.476 | 0.00% | 通过 |
| 默认场景（相机看几何） | 0.476 | 0.000 | 0.476 | 0.00% | 通过 |
| `m136-a-empty`（只有天空） | 31.2~35.2 | 31.2~35.2 | 0.476 | 94.1% | 未定位 |
| `m136-d-skybox` | 30.7~34.2 | 33.9 | 0.476 | 29.0% | 未定位 |
| `m136-e-skygeom` | 28.4~53.2 | 49.5 | 0.476 | 94.5% | 未定位 |

- 验收线 0.5 px，探针底噪（`matrix` 一侧恒差）0.476 px ⇒ **余量 0.024 px**，记为风险。
- 被排除的六个假设：五条 G-Buffer 管线缺输出（附件数=1 的 HDR pass）、两条天空着色器的写入（哨兵 7.0 与品红 albedo 都不出现）、渲染图别名复用（`RenderGraph` 无 aliasing）、TAA 帧槽/描述符（同 handle 同 frame）、单帧目标/异步拆分/pass 剔除（三个回退开关无影响）、只是清屏没落地（清屏改 `(0.5,0.25)` 后天空区仍读到 `0.850`）。
- 同族现象：附件中心纹素原样值在运行间给出 `(0.850,0.850)`、`(0.030,0.030)`、`(0.030,104.062)`、`(0.030,96.000)` —— 分量恒相等、数值无界。
- 临时探针全部回退；`config/engine.json` 从 `config/engine.json.bak138` 还原（`taa.enabled = false`）。
- 验收第 2 条（静态区时域方差 −30%）仍未量。

### ④ 第二十九步：撤回天空假速度，补上 meshlet 的抖动投影（2026-12-03，决策 139/140）

| 场景 | 修前 meanDiff | 修后 meanDiff | vel | matrix | >0.5px |
| --- | --- | --- | --- | --- | --- |
| `p6-2m-meshlet-replace` | 0.128 | **0.000** | 0.126 | 0.126 | 0.00% |
| `p6-2m-meshlet-cull` | — | 0.006 | 0.132 | 0.126 | 0.00% |
| `p6-2m` plain | — | 0.000 | 0.126 | 0.126 | 0.00% |
| 默认场景（天空机位，连跑 5 次） | 28.310（每次不同） | **0.000（恒定）** | 0.485 | 0.485 | 0.00% |
| `tools/scenes/probe/m136-a-empty` | 31.2~35.2 | **0.000** | 0.000 | 0.000 | 0.00% |
| `m136-b-sphere1000` / `m136-c-sphere100` | 0.000 | 0.000 | 0.000 | 0.000 | 0.00% |
| `m136-d-skybox` | 30.7~34.2 | **0.000** | 0.000 | 0.000 | 0.00% |
| `m136-e-skygeom` | 28.4~53.2 | **0.000** | 0.000 | 0.000 | 0.00% |

- 两个环境原因（不是引擎缺陷，但会毁掉测量）：`--scene` 载入失败静默回退默认场景（已改成 `throw`，`src/Core/Application.cpp:225-242`，验证 exit=1 + `startup-error.log`）；`build/assets/` 与 `build/meshlet/` 被清空（已用 `tools\GenerateLargeScene.py --tris 2000000` 与 `tools\meshlet\meshlet_split.exe --verify` 重建，p6-2m 现为 20,843 簇 / L0 15,880 / L1 3,970 / L2 993）。
- 真缺陷（决策 140）：meshlet 绘制矩阵用 `frameInfo.projectionMatrix`（未抖动）⇒ 替换模式下它是整屏唯一不抖的几何，速度恒 0。修法 `FrameInfo::renderProjectionMatrix` + `src/Render/GeometrySystem.cpp` 的 render 路径；剔除侧仍用未抖动矩阵。
- 性能（新资产）：`p6-2m-meshlet-replace` Geometry 0.4591 / SceneGpuCull 0.0752；抖动只改 UBO 里 8 字节，无新增绑定。
- 自测：`--cvar-selftest` 27/0、`--meshlet-cull-selftest` 30/0、30 帧渲染无验证层报错。
- 仍未量：P5 第 2 条（静态区域时域方差 −30%）。

### ④ 第三十步：P5 第 2 条判过 48.16%，方差测量做成工具（2026-12-03，决策 141）

| 臂 | TAA | `blend` | `mean_std` | `lit_mean_std` | `lit_p99_std` | `lit_frac_over1` |
| --- | --- | --- | --- | --- | --- | --- |
| `nohistory`（基准） | 开 | 0.0 | 0.3823 | **3.6511** | 50.37 | 48.39% |
| `accum`（累积） | 开 | 0.9 | 0.1982 | **1.8927** | 16.36 | 39.71% |
| `taaoff`（对照） | 关 | — | 0.0000 | **0.0000** | 0.00 | 0.00% |

- 判据「静态区时域方差 -30%」：**reduction 48.16%，PASS**（10 帧 / 1920x1080 / `lit` 掩码 10.47%）。
- 仪器：`tools/temporal_variance.py`（`--dir` 量一臂、`--baseline/--current` 比两臂；退出码 0/1/2 都验过）。
- 场景与机位：`tools/scenes/probe/m141-temporal-{accum,nohistory,taaoff}.scene.json` + `--camera "0,1,4.2,0,210"`；三臂只差 `config/engine.json` 的 `engineSettings.taa`。
- 未覆盖：判据原文的「1 像素/帧平移下无鬼影」——CLI 没有匀速平移驱动，backlog 未结。
- 踩坑：`sceneComponents` 不是渲染设置权威来源（第一版三臂哈希全同，0.2293 全是动画云）；场景 `camera: true` 实体不驱动渲染相机（不传 `--camera` 时 `draw calls 0`、全黑）。

### ④ 第三十一步：P5 判据两半都量完，「1 像素/帧摇镜」判过（2026-12-03，决策 142）

- 新开关 `--camera-pan <px>`：每帧绕 Y 轴匀速摇 N 个屏幕像素（旋转的屏幕位移与深度无关，平移做不到）；0 = 不作动，缺省行为不变。
- 位移校验：相位相关整帧 **1.04 像素/帧**、整数峰 1 像素；`accum` 与 `taaoff` 同帧对齐 **(0,0)**、与上一帧 **(1,0)** ⇒ 重投影无滞后。
- 鬼影校验（同帧「累积 vs 无历史真值」）：静止 `diff_px 7.626% / over8 1.878% / hole_like 0.026%`；1 像素/帧 `7.105% / 1.722% / 0.027%` ⇒ 运动不劣化，**PASS**。
- 运动下 `lit_mean_std` 只作参考：`nohistory 16.21` → `accum 12.85`（-20.7%），被运动主导，不是判据。
- 构建踩坑：往 `main.cpp` 的 if/else-if 链里加分支直接 `C1061: 块嵌套太深`，改早退块才过。

### ④ 第三十二步：P2 的提交顺序实验（否证），差距收窄到 12.7%（2026-12-03，决策 143）

同一构建、`-Scenario default -Runs 4` 的 Geometry 中位：

| 提交顺序 | Geometry (ms) | telemetry |
|---|---|---|
| 材质桶序（缺省） | 1.2817 | 2 draws / 203,296 tri |
| 组级前到后（`r.gpuscene.depthSort=1`） | 1.3372 | 2 draws / 203,296 tri |
| 组级 + 实例前到后（`=2`） | 1.3370 | 2 draws / 203,296 tri |
| 逐模型臂 `--no-merged-buffers` | 1.1368 | 104 draws / 270,459 tri |

⇒ 深度序慢 4.3%（否证）；GPU 臂对 CPU 臂的差距由决策 108 的 +17.5% 收窄到 **+12.7%**，
仍未收口。下一个候选：按材质切分 draw（`MeshDrawCommandList`）。

### ④ 第三十三步：P2 残余差距定位到 fill 侧，提交侧无解（2026-12-03，决策 144）

| 探针 | 合并缓冲臂 | 逐模型臂 | 结论 |
| --- | --- | --- | --- |
| 完整片元 1.0× | 1.2817 | 1.1368 | +12.7% |
| 廉价片元 1.0×（无取数/采样） | 1.2405 | 1.0834 | +14.5% ⇒ 不是片元着色 |
| 1.0×（无天空盒） | 1.0335 | 0.9177 | +12.6% |
| 0.5×（无天空盒） | 0.3796 | 0.3484 | +9.0% |
| 0.25×（无天空盒） | 0.1466 | 0.1496 | −2.0% ⇒ 随像素消失，是每像素固定功能 |

⇒ P2 剩余差距在 fill 侧；命令数、缓冲重建、剔除阈值、顶点数、着色器参数、深度序、片元着色
七类假设全部否证。顺带修掉 `--no-merged-buffers` / `--gpu-scene-force` 与 `--scene` 同用时的
开关失效（`src/Core/Application.{h,cpp}` 的 `*Requested` 补落）。

### ④ 第三十四步：P8-1 第二步 —— 9 个旧参数迁到别名表，开关只剩注册表一个来源（2026-12-04，决策 145）

| 项 | 读数 / 结果 |
| --- | --- |
| 迁移范围 | 9 个旧参数 → 7 个 CVar（`r.gpuscene.enabled/force/noMergedBuffers`、`r.render.passCull/passCullDryRun/noAsyncSplit/noSingleFrameTargets`） |
| 删除的转发链 | `main.cpp` 9 条 `else if`、`Application.h` 2 个 Requested 字段、`Diagnostics.h` 6 个字段 |
| 自检 | `cvar: 27 checks, 0 failures` + `[legacy] 别名表 PASS \| aliases=9 failures=0` |
| 开关生效 | 默认打印 `[SceneGpu] merged buffers built`；`--no-merged-buffers` 与 `--set r.gpuscene.noMergedBuffers=true` 都不打印，读数一致（4 draws / 137,024 tri） |
| 性能回归 | `-Scenario default -Runs 4`：合并缓冲臂 `Geometry 1.2788 ms`、逐模型臂 `1.1387 ms`（决策 143 为 1.2817 / 1.1368，噪声内），差距仍 +12.3% |
| 自测 | `--meshlet-cull-selftest` PASS；`--selftest 30` → `Validation errors=0 warnings=0` |

⇒ 「加一个开关要改四处」降到「表里加一行」；`main.cpp` 的长链仍剩一百多条分支，表驱动改造仍在 backlog。

### ④ 第三十五步：P8-2 第一步 —— 统计注册表 + Pass 自动计时 + HUD 计数器（2026-12-04，决策 146）

| 项 | 结果 |
| --- | --- |
| 注册表 | `src/RHI/StatRegistry.{h,cpp}`（`tiny::stats`）：`accumulate` 热路径自动登记、`observe` 显式 kind、`beginFrame`/`endFrame` 结算 EMA/峰值、开关 `r.stats.registry` |
| Pass 自动计时 | `GpuTimer::setSampleSink` 在 `collectSlot()` 回调 pass 名 → `gpu.<Pass>`；新增 Pass 零登记代码；`--gpu-timing` 下拿到 15 条 |
| 计数器进 HUD | render 末尾 `pushFrameStatsToRegistry` 一次推 16 条；`framestats` 新增 `FrameCounts currentFrame()` 只读快照 |
| HUD | `r.ui.statPanel` 门控的 `renderStatPanel()`：分组表格（项 / 上一帧 / 均值 / 峰值 / 单位），无计时条目时给提示 |
| 命令行 | `--stats-registry`（退出导出整表）、`--stats-registry-selftest`（8 checks，纯逻辑） |
| 读数 | `entries=16`（无计时）/ `31`（`--gpu-timing`）；`draw.calls 2`、`pass.recorded 15`、`barrier.calls 25`、`pipeline.redundant 4`、`Cloud 1.178 ms` |
| 开销 | `r.stats.registry=0` → `Geometry 1.2860`；`=1` → `1.2882`（+0.17%，噪声内） |
| 自检 | `[statreg] PASS \| checks=8`、`cvar 27/0`、`legacy aliases=9`、`meshlet-cull 30 checks`、`--selftest 30` → `errors=0 warnings=0`、`zero-overhead guard PASS \| queryPool=0` |
| 截图 | `build-ninja/passtime/arm146/statpanel4.png`（面板展开、真实数值；`statpanel.png`/`statpanel2.png` 是折叠与全 0 的两版失败记录） |

⇒ 「加一个数字」从「改结构体 + 改面板 + 改自检」降到「一行 observe/accumulate」。

### ④ 第三十五步：P8-3 第一步 —— 视图扩展点（6 钩子 + 注册期订阅）（2026-12-04，决策 147）

| 项 | 结果 |
|------|------|
| 自检 | `--viewext-selftest` → `[viewext] PASS \| checks=8`（8 组 16 条断言） |
| 真实帧循环 | `[viewext] hooks setupView=30 beginFrame=30 prePass=450 postPass=450 prePostProcess=30 endFrame=30`（450 = 15 Pass × 30 帧） |
| 注册期插入 | `--viewext-trace` 在 `BeforePresent` 插 `ExtProbe`，遍历顺序 `TAA → SunFlare → ExtProbe → Present → PresentTransition`，`prePass ExtProbe` 真的出现在录制里 |
| 开关 | CVar `r.ext.enabled`（缺省 true），关掉后 6 个钩子与订阅全部不派发 |
| 开销 | `r.ext.enabled=0` Geometry `1.2923 ms` vs `=1` `1.2895 ms`（噪声内） |
| 回归 | `--cvar-selftest` 27/0、`[legacy] aliases=9` PASS、`--meshlet-cull-selftest` PASS、`--selftest 30` → `Validation errors=0 warnings=0` |
| 未做 | P8-3 第二步（胶片颗粒 ≤ 2 文件）卡在「没有空闲 HDR 目标」，需扩展自建 RT + Present 输入置换，已记 backlog |

### ④ 第三十六步：P8-3 第二步 —— 胶片颗粒验收扩展点（2026-12-04，决策 148）

| 项目 | 读数 |
|---|---|
| 扩展 Pass | `ExtFilmGrain` 0.0655 ms（1.9%） |
| Geometry（关/开） | 1.2882 / 1.2903 ms |
| 视觉差异（强度 0.09） | `mean_diff 19.54`、`over8 41.98%` |
| 插入顺序 | `TAA → SunFlare → ExtFilmGrain → Present → PresentTransition` |
| 特性改动文件数 | 2 个 C++ 文件 + 1 个 shader（一次性置换点已在本决策付出） |
| 自检 | `viewext 16 条断言 PASS`、`Validation errors=0 warnings=0` |

### ④ 第三十七步：P8-4 第一步 —— 分阶段金标回归，一条命令锁一个阶段的画（2026-12-04，决策 149）

| 项目 | 读数 |
|---|---|
| 新工具 | `tools/Golden.ps1`（`-Phase p5,p6,p8` / `-Update` / `-Only` / `-PrepareAssets`）、`tools/PrepareGoldenAssets.ps1` |
| 金标布局 | `tools/golden/{p5,p6,p8}/<case>.png`（原六张 `git mv` 进 `p6/`） |
| 用例数 | 11（p6 六条预设、p5 静止与 1 px 摇镜、p8 颗粒关/开与速度差视图） |
| 全量结果 | `mode=diff cases=11 updated=0 passed=11 failed=0`，37 s，全部 `mean=0.0000` |
| 负测试 | 冒充金标 → `FAIL mean 23.8415 > 1.0000` + 退出码 1；恢复后 PASS |
| 集成 | `Validate.ps1 -Only p8-golden-diff -NoBuild -Incremental` → `PASS p8-golden-diff (all phases)` |
| 生成资产 | `build-ninja/golden-assets/`（116 MB；`Validate.ps1` 清 `build/` 不再影响金标） |
| 修掉的旧 bug | `Screenshot.ps1` 的 `-ExtraArgs` 从未转发、`-File` 传数组被打散、`-BuildDir` 绝对路径拼重、`$ErrorActionPreference` 吞掉比对退出码 |

### ④ 第三十八步：P8-4 第二步 —— 门禁接进提交、推送与 CI（2026-12-04，决策 150）

| 项目 | 读数 |
|---|---|
| 入口 | `tools/PreCommit.ps1 -Mode Fast|Standard|Full`（`-Build` / `-Golden` / `-ListSteps` / `-InstallHooks`） |
| Fast | 文档系统 + 仓库守卫，**1.5 s**，2/2 PASS（提交前） |
| Standard | +5 个引擎自检（cvar/statreg/viewext/meshlet-cull/selftest），**3.6 s**，7/7 PASS（推送前） |
| Full | + 分阶段金标 11 用例，约 40 s（决策 149） |
| 静态守卫 | `tools/RepoGuards.ps1`：探针残留 / 混合换行 / BOM 漂移；`-All` 扫 417 文件 PASS |
| 负测试 | 注入 `TEMPDEBUG` → `FAIL probe residue` + 整体退出码 1；还原后 PASS |
| 钩子 | `.githooks/{pre-commit,pre-push}`，`-InstallHooks` 设 `core.hooksPath`；`TINY_PRECOMMIT_FULL=1` 升 Full |
| CI | `.github/workflows/static-gates.yml`（DocCheck + RepoGuards -All）；`gpu-smoke.yml` = 无窗口 GPU 冒烟与长跑（决策 227：`vars.GPU_RUNNER=true` 门控，push/PR 跑 `Soak -Minutes 1 -ChunkSeconds 20`，nightly 跑 30 分钟、`-ChunkSeconds 300`） |
| 长跑 | `tools/Soak.ps1`：分块独立进程跑 `--selftest N --hidden --stats-frame`，判据 退出码 0 / stderr 0 / validation 0-0 / images ≤ +10% / heap0 ≤ +64 MiB / 末块 FPS ≥ 首块 90%；trial 2 块 × 2340 帧 PASS（heap0 1604.7 MiB 不涨、images 150 不变）；**30 分钟整跑**（2026-12-15，`-Minutes 30 -ChunkSeconds 300`）6 块 × 49,269 帧 = 295,614 帧 PASS：首/末块 fps 176.555 / 176.315（漂移 −0.14%）、heap0 1604.7 → 1604.7 MiB、images 150 → 150、每块 exit 0 / stderr 0 / errors 0 warnings 0、median 5.12 ms p95 6.12 ms |
| 同批次 A/B | `tools/AbBa.ps1`（每轮 A,B,B,A，配对差抵消批内漂移）：P1 barrier 合并 39 vs 58 calls，三轮同号快 0.83%（中位 92.49 vs 92.26 FPS）；P2 合并缓冲 vs `--no-merged-buffers` 分不开（−1.7% / +0.46% / −0.9%，均值 −0.71%，决策 226）。**同进程**（决策 229，`--abba-cvar`）：P1 `r.render.barrierBatch` 6 轮均值 −0.11% 分不开；P2 `r.gpuscene.noMergedBuffers` 4 轮 × 150 帧均值 −1.16% 四轮同号 → 关合并缓冲快 ≈1% |
| 上线即刻抓到的 | 守卫脚本自身 CR 翻倍、3 个 python 文件混行、`Start-Process -ArgumentList` 空格切参数 |

### ④ 第三十九步：P8-2 剩余两条 —— 控制台命令源与 ini 持久化（2026-12-04，决策 151）

| 项目 | 读数 |
|---|---|
| 新入口 | `--cvar-load <path>` / `--cvar-save <path> [all]` / `--exec <命令>` / `--exec-file <path>` / `--cvar-console-selftest` |
| 命令集 | `set / get / list [前缀] / reset <名字>|all / save [路径] [all] / load [路径] / exec <文件> / help`，命令行、编辑器 Console 面板、脚本文件共用同一套解析 |
| 自检 | `[cvarconsole] PASS | checks=25 failures=0`（范围拒绝、含空格字符串、save→reset→load 往返、未知名、越界、脚本失败、历史去重） |
| ini | `config/cvars.ini` 为缺省路径；只写与默认值不同的项（尾注 `# default: …`）；未知名字只警告，已知名字赋值失败才算失败 |
| 控制台面板 | 输入行钉在滚动区下方，`Enter` 执行、上/下翻 60 条历史，输出走 `pushLog`（级别过滤/搜索/复制同样适用） |
| 面板自检 | `[Editor] console command selfTest PASS \| echo + get + unknown-command error`；截图 `build-ninja/passtime/arm151/editor-console2.png`（第一版输入行被 `BeginChild(0,0)` 挤成 0 高度，只有截图能看出来） |
| 坏参数 | `--exec "get nope.cvar"` → `未注册的 CVar：nope.cvar`，退出码 2 |
| 门禁 | `PreCommit.ps1` Standard 档新增 `cvar-console` 一步，8 步全过 |
| 环境坑 | 本机只允许写工作区：绝对路径 `%TEMP%`/`C:\` 一律写不进 ⇒ 自检改为逐目录试写（`TINY_SELFTEST_TEMP` → `build-ninja` → `build` → 系统临时目录 → `.`） |
| 文档缺口修掉 | `docs/50-validation/cli-reference.md` 此前通篇没有 `--set`/`--cvar-list`/`--cvar-selftest`，本轮补 §3.2 |

### ④ 第四十步：命令行长链搬成表驱动，14 个渲染开关改由 CVar 承载（2026-12-04，决策 152）

| 项 | 读数 |
|---|---|
| `main.cpp` 行数 | 1,249 → **582**（解析部分搬进 `src/Core/CliParser.{h,cpp}`） |
| 链的分支数 | 147 → 133（29 条进 `kLocalFlags`、14 条进别名表、4 条删除） |
| 表规模 | `kLocalFlags` 29 条 / `kDiagFlags` 36 条（自检断言这两个数） |
| `--cli-parser-selftest` | `[cli] PASS · checks=262 failures=0`（含「每个表项都要出现在 `CliCatalog` 帮助表里」） |
| 别名表 | 9 → **23** 条：`[legacy] 别名表 PASS · aliases=23 failures=0` |
| 主路径 | `--selftest 30 --hidden` → `errors=0 warnings=0`，exit 0 |
| 视觉金标 | `Golden.ps1 -Phase p5,p6,p8` → 11/11 PASS，全部 `mean=0.0000 diff_px=0` |
| 门禁 | `PreCommit.ps1 -Mode Standard` 9 步全过（新增 `cli-parser`），4.0 s |
| 抓到的真问题 | `diag::Options::vsm` 缺省 `true`，快照写成 `getBool("r.render.vsm")` 会静默关掉 VSM ⇒ 金标 `p5-helmet-still` 出现 0.379% 反射边缘差（`max=45`），已改成 `!getBool("r.render.noVsm") \|\| getBool("r.render.vsm")` |
### 4 第四十一步：拆 `EditorLayer.cpp`（5,394 行 → 4 个 TU + 1 个支持头）

| 项 | 结果 |
|---|---|
| 切分 | `EditorLayer.cpp` 1,305 / `EditorLayerDocuments.cpp` 652 / `EditorLayerRuntime.cpp` 299 / `EditorLayerSelfTest.cpp` 2,398 / `EditorLayerSupport.h` 345 |
| 助手提升 | 22 个匿名名字空间函数 + 快捷键表/示例表/工具栏常量 → `editor::detail`，全部 `inline` |
| 逻辑改动 | 零（只搬函数体，`EditorLayer.h` 未动） |
| 引擎自检 | `TinyEngine.exe --selftest 30` exit 0、`[Validation] errors=0 warnings=0` |
| 编辑器自检 | `TinyEditor.exe --selftest 30` exit 0、13 条 `[Editor] … selfTest PASS` |
| 金标 | `Golden.ps1 -Phase p5,p6,p8` → 11/11 PASS，`mean=0.0000` |
| 界面 | `build-ninja/passtime/arm153/editor-ui.png` |
| 踩坑 | 一行函数漏 `inline` → `LNK2005` 四条；助手块花括号多删一个只在链接期暴露 |
### 4 第四十二步：拆 `Application.cpp`（4,229 行 → 5 个 TU + 1 个内部头）

| 项 | 结果 |
|---|---|
| 切分 | `Application.cpp` 1,903 / `ApplicationCVars.cpp` 527 / `ApplicationRender.cpp` 751 / `ApplicationDiagnostics.cpp` 613 / `ApplicationEditor.cpp` 386 / `ApplicationInternal.h` 8 |
| 搬走 | 62 个成员函数（49 个 setter + CVar 注册应用 + run/render/update + 自检与诊断 + 编辑器集成） |
| 保留 | 构造函数（1,439 行初始化序列）、析构、窗口/交换链/描述符/材质装载 |
| 逻辑改动 | 零 |
| 引擎自检 | exit 0、`[Validation] errors=0 warnings=0` |
| 编辑器自检 | exit 0、13 条 `[Editor] … selfTest PASS` |
| 金标 | `Golden.ps1 -Phase p5,p6,p8` → 11/11 PASS |
| 踩坑 | stb 实现定义只能留一份；`kViewportSettleFrames` 被两个 TU 用到需提到 `ApplicationInternal.h`；按花括号深度切函数边界 |

### 4 第四十三步：拆 `Scene.cpp`（6,928 行 → 6 个 TU + 1 个内部头）

| 项 | 结果 |
|---|---|
| 切分 | `Scene.cpp` 809 / `SceneDescription.cpp` 950 / `SceneVoxel.cpp` 1,020 / `SceneTerrain.cpp` 1,926 / `SceneCharacter.cpp` 627 / `SceneSelfTest.cpp` 1,028 / `SceneInternal.h` 752 |
| 搬走 | 104 个成员定义（生命周期保留在 `Scene.cpp`），函数体一字未改 |
| 大型函数 | `selfTest()` 995 行进 `SceneSelfTest.cpp`、`processTerrainGeneration` 一族 420 行进 `SceneTerrain.cpp` |
| 逻辑改动 | 零 |
| 引擎自检 | exit 0，`[Scene] ECS/spatial selfTest PASS`、`[Scene] ECS component selfTest PASS`、`[Validation] errors=0 warnings=0` |
| 编辑器自检 | exit 0，13 条 `[Editor] … selfTest PASS` |
| 金标 | `Golden.ps1 -Phase p5,p6,p8` → 11/11 PASS |
| 踩坑 | 脚本重跑读到已切过的源 → 六个空壳；夹在成员之间的助手块重复定义（C2084/C2011）；匿名名字空间的 `{` 被一起提取 → 后续全部掉进匿名名字空间（C2888/C2911） |

### 4 第四十四步：P7-1a 距离场地基（决策 156）

| 项 | 结果 |
|---|---|
| 新增 | `src/Render/DistanceField.{h,cpp}`（CPU 烘烤 96³ 有符号距离体积 + 三线性采样 + 梯度） |
| 自检 | `--distance-field-selftest` → `[distfield] PASS \| checks=15 failures=0`，三个形状合计 0.1 s |
| 读数 | 球心 -0.906、球面+0.5 → 0.526、梯度 z 0.999996；盒心 -0.477、面+0.5 → 0.513、角 0.889；薄墙前后 0.526 / 0.474 |
| 门禁 | `PreCommit -Mode Standard` 10 步 4.0 s（新增 `distfield`） |
| 端到端 | 引擎自检 30 帧 exit 0、验证层 0/0；编辑器自检 exit 0；金标 11/11 PASS |
| 未做 | GPU clipmap（3 级 64³ + 页 8³ + 复用 P4-1 分配器）与光照消费（P7-2）归 P7-1b/P7-2 |

### 4 第四十五步：P7-1b 第一步 GPU 距离烘烤与 CPU 对账（决策 157）

| 项 | 结果 |
|---|---|
| 新增 | `shaders/distance_field_bake.comp`（暴力最近三角形 + 奇偶取符号）、`src/Render/DistanceFieldGpu.{h,cpp}` |
| 挂点 | `runHeadlessSelfTest()` 里（`--selftest` 自动跑，`PreCommit` 自动覆盖） |
| 读数 | 球 2,304 三角形 / 64³ / 27.5 ms / 最大误差 **0.132**（容差 0.198）/ 符号不一致 0.47%；薄墙 2 三角形 / 0.43 ms / 0.109 |
| 自检 | `[distfield-gpu] PASS \| checks=4 failures=0` |
| 门禁 | `PreCommit -Mode Standard` 10 步 4.0 s；金标 11/11 PASS `mean=0.0000` |
| 未做 | 3 级 clipmap、页 8³ 页式更新、复用 P4-1 页分配器、异步化（现在仍是整表重烤 + `vkQueueWaitIdle`） |

### ④ 第四十六步：P7-1b 第二步 —— 3 级 clipmap + 页 8³ 增量重烤（2026-12-04，决策 158）

| 项目 | 读数 | 说明 |
|---|---|---|
| 自检 | `[distfield-clipmap] PASS \| checks=5 failures=0` | 32³ / 页 8 / 三级，球 2,304 三角形 |
| 页模式确定性 | `max_delta=0.000000`，192 页 | 同参数重烤两次逐体素相同 |
| 整级重烤 | 4.59 ms（192 页全脏） | 一次提交连烤多页 + 一次回拷 |
| 脏区增量 | 2.47 ms，`marginal=12.6 us/page`、`fixed=2.16 ms` | 24 页脏（三级各 8 页） |
| 未脏页保持 | 区域外变化体素 **0** | 干净页内容不动 |
| 关键发现 | 页间 compute WAW 屏障 57.5 ms → 4.30 ms（13 倍） | 页写区间不重叠，屏障可省 |
| 门禁 | `PreCommit -Mode Standard` 10 步 6.7 s；金标 11/11 PASS `mean=0.0000` | `Validation errors=0 warnings=0` |
| 未做 | 相机移窗仍整级重烤；按世界页原点缓存跨帧复用；异步化 | 固定开销 2.16 ms 与脏页数无关 |

### ④ 第四十七步：P7-1b 第三步 —— 页缓存，移窗只烤新暴露的页（2026-12-04，决策 159）

| 项目 | 读数 | 说明 |
|---|---|---|
| 自检 | `[distfield-clipmap] PASS \| checks=7 failures=0` | 32³ / 页 8 / 三级 |
| 移窗一页 | 烤 16 / 恢复 176，**1.22 ms** | 整级 4.72 ms ⇒ 只剩 26% |
| 缓存正确性 | 缓存 vs 全新烘烤 `max_delta=0.000000` | 复用不改变结果 |
| 几何变化 | 烤 192 / 恢复 0 | `setTriangles` 清缓存 |
| 脏区（清缓存） | 24 页 2.24 ms，`marginal=14.7 us/page` | 与决策 158 同量级 |
| 门禁 | PreCommit / 金标 11/11 / DocCheck | 见下 |
| 未做 | 异步化、GPU 侧持久页表、零拷贝页更新 | 仍需整卷上传（1 MB） |
### ④ 第四十八步：P7-2 第一步 天空可见度体积（决策 160）

| 项目 | 读数 |
|---|---|
| 平面之上 0.30 / 之下 0.60 | 1.000000 / 0.062500 |
| 球心 / 球外 1.6 | 0.000000 / 1.000000 |
| 墙背后 / 侧上方 | 0.590278 / 0.937500 |
| GPU 对 CPU | mean_error 0.000000、大偏差 0.00% |
| dispatch 成本（32³） | 0.58 / 1.01 / 0.96 ms（平面 / 墙 / 球） |
| 自检 | `[skyocc] PASS | checks=8 failures=0` |
| 门禁 | `PreCommit -Mode Standard` 10 步全过；金标 p5/p6/p8 PASS |
### ④ 第四十九步：P7-2 第二步 可见度体积上屏（决策 161）

| 项目 | 读数 |
|---|---|
| 体积 | `resolution=48 voxel=0.2979 triangles=1154 visibility=[0.000, 1.000]` |
| X / Y / Z 切片（灰度探针） | std 52.68 / 0（整片 1.0，符合几何）/ 56.76 |
| 开关 | `r.p7.visibilitySlice` 0=关、1/2/3=X/Y/Z；0 时不插 Pass |
| 金标 | 新增 `p7/p7-visibility-x`，全量 `p5,p6,p7,p8` 12 条 PASS |
| 自检 | `--selftest` 全过、`Validation errors=0 warnings=0` |
### ④ 第五十步：光照开始消费天光可见度（决策 162）

| 项目 | 读数 |
|---|---|
| 描述符 | `LightingPass` 自持 set 1（binding 0 = 可见度 SSBO），不碰全局 set 0 |
| 推送 | 32 B push（origin + voxelSize + 分辨率 + 启用位 + 强度） |
| 关/开差异 | `diff_px 8.393%`，bbox 恰为头盔；头盔区亮度 91.35 → 45.32 |
| 空间分布 | 差视图显示下部整片、顶盖几乎不变（符合"下部被地面/墙遮挡"） |
| 开关 | `r.p7.skyOcclusion`（缺省关）+ `r.p7.skyOcclusionStrength`（1.0） |
| 金标 | `p7/p7-sky-occlusion` 新增，全量 13 条 PASS |

### ④ 第五十步：天空可见度的输入换成真实场景（2026-12-04，决策 163）

| 项 | 读数 |
|---|---|
| 场景三角形 | 15,452（1 个实体，`outside_region=0`、`truncated=0`，半径 6.0） |
| 体积 | 48³ / 体素 0.1330（装配体为 0.2979） |
| 可见度 | [0, 1]，切片里遮挡区 = 头盔内部轮廓 |
| 光照差异 | `mean_diff 41.49`、`diff_px 8.345%`、`hole_like 2.561%`，bbox 恰为头盔 |
| 金标 | 新增 `p7-visibility-scene`，全量 **14 条 PASS**（`mean=0.0000`） |
| 门禁 | `PreCommit -Mode Standard` 10/10、`DocCheck PASS`、`RepoGuards -All PASS` |
### ④ 第五十一步：可见度体积跟随相机（2026-12-04，决策 164）

| 项 | 读数 |
|---|---|
| 相机位置 | `VulkanCamera` 记录 `position`（`setViewYXZ` 唯一写入点），`getPosition()` 暴露 |
| 体积槽 | 按 frame slot 各一份（`visibilityBuffer(frameSlot)`），两槽可持不同中心的体积 |
| 球心 | `眼睛 + 朝 256 三角形质心方向 × min(半径×0.5, 距离)`，阈值 0.5 半径、节流 8 帧 |
| 烘烤耗时 | 84.02 → **7.02 ms**（collect 0.47 / build 3.27 / integrate 2.66，GPU 积分） |
| GPU/CPU 对账 | `diff_px(>2)=0.000%`、`max_delta=1`（z=4.2）/ `0`（z=8） |
| 跟随证据 | z=8：`recentered center=(-0.22,0.47,5.05)`，14,358 三角形 / voxel 0.1276；z=12 不搬；z=4.2 未过阈值 |
| 开关 | `r.p7.volumeFollow`(缺省 0) / `r.p7.volumeFollowInterval`(8) / `r.p7.volumeFollowForward`(0.5) / `r.p7.volumeIntegrate`(1) |
| 金标 | 新增 `p7-volume-follow`；全量 **15 条 PASS**（p7 四条 `diff_px=0`） |

### ④ 第五十二步：可见度体积的 SDF 构建搬上 GPU（2026-12-04，决策 165）

决策 164 之后一次重烘 7.02 ms 里 3.27 ms 是 CPU 建场，于是把决策 157 的 `DistanceFieldGpu` 接到可见度这条链上（`r.p7.volumeBuild`，缺省 1，失败回退 CPU）。

| 项 | 读数 |
|---|---|
| build | CPU 27.85 ~ 31.33 → **GPU 15.56 ~ 24.92 ms**（wall，含 submit + `vkQueueWaitIdle` + 442 KB 回读）；空队列会话 5.79 / 5.85 ms |
| 整条 bake | CPU 32.60 ~ 36.56 → **GPU 23.27 ~ 32.37 ms** |
| 逐体素对账 | `originDelta=(0,0,0)`、`voxelDelta=0.000000`、`meanErr=0.0839`（≈0.28 体素）、`signFlip=1077 (0.974%)`、`errGTvoxel=4622` |
| GPU/CPU 像素 | 金标 15/15 PASS（p7 三条 `mean=0.0000`）；手写 A/B 残差全在底部状态栏 |
| 开关 | `r.p7.volumeBuild`(1) / `r.p7.volumeBuildCompare`(0，离线对账用) |
| 日志 | `path=` 四态（`gpu/gpu` 等）+ `gpuBake=` / `cpuBuild=` 两个分项 |
| 待修 | `r.p7.volumeFollow` 在启动帧 `cameraPosition=(0,0,0)` 时探不到几何 → `desired=volumeCenter` → 永不重烘，`p7-volume-follow` 金标因此是空洞的 |

### ④ 第五十三步：M1 场景表达与编辑器工具（2026-12-07，决策 166）

| 项 | 读数 |
| 灯光实体化 | `scene::LightComponent` + `light.point` 注册；`[Lights] scene \| applied=5`、`lightBuffer applied=5 requested=5 capacity=1024`；门控 `r.light.local`(1) |
| 展示场景 | `tools/scenes/showcase/showcase.scene.json`（14 实体 / 12 场景组件）；`lights8.scene.json` 灯光探针 |
| 光照预设 | 四套（正午 / 黄金时刻 / 阴天 / 夜晚）× 9 个属性；`r.scene.lightPreset` 缺省 -1（不覆盖场景） |
| 编辑器 | 新面板 `Lighting`（B2）与 `Material`（B9，缺省隐藏）；`Render` 面板加预设下拉 + A/B 快照 + 视口五档 |
| 色彩分级 | `PresentPush` 32 → 64 字节；AgX / Reinhard / ACES 三选 + 饱和度 / 对比度 / gamma / 白平衡（temp 2000~12000、tint）；11 条 `r.grade.*` |
| 整帧成本 | showcase 60 帧三跑中位数：分级关 106.5 FPS（9.39 ms）/ 开 111.3 FPS（8.99 ms），差异在噪声内 |
| 金标 | 18 条：14 PASS + 4 条 p7 既有 `CAPTURE-FAIL`；新增 `p9-showcase`(0 diff) / `p9-lights-off`(0 diff) / `p9-grade`(mean 0.0109) |
| 顺手修 | `src/Core/Application.cpp` 不再用 engine.json 默认值覆盖场景文件作者化的场景组件 |
| 待定 | Unlit 模式、Normals 接通、A5 高度雾、四套预设金标、Spot/Directional 着色（见决策 166 末节） |

### ④ 第五十四步：M1 修整 —— 两处「假接通」改成真接通 + Unlit / Normals（2026-12-07，决策 167）

| 项 | 读数 |
|---|---|
| 线框（B1） | `PipelineConfigInfo::wireframeEligible` + `Device::supportsFillModeNonSolid()` + 建管线时读 `r.render.wireframeView` 换 `VK_POLYGON_MODE_LINE`；showcase 亮像素 11317 → 7736（−31.7%），图像确认是真三角形线框 |
| 材质（TD-27 关闭） | 根因不是着色器：`FirstApp::initMaterials()` 用 hero 材质覆盖全部 OBJ 实体；跳过非占位材质后 `[MaterialDump] RedProbe slot=0 name=M_RedProbe`，探针红像素 0 → 2709，showcase 六个材质球变成可区分材质 |
| Unlit | `GlobalUbo.debugFlags.x` + `lighting.frag` 直出 albedo + `r.render.unlit`；showcase mean (105.7, 121.6, 94.2) |
| Normals | present pass 第 5/4 个 binding 绑 `gbNormal`，法线档 `clamp(n * 0.5 + 0.5)`；mean (68.2, 116.5, 48.6)；顺带修 `push.debugView` 被布尔化导致该档永远不可达 |
| 预设光方向 | 四套预设补 `scene.environment.lightDirection`；两两 `mean 2.37~9.30`、`over8 4.67~51.28%` |
| 金标 | 26 条：22 PASS + 4 条 p7 `CAPTURE-FAIL`（TD-26）；p6 五条与 p9 三条重基线，p5/p8 已回滚（仅 PNG 重编码噪声，像素 `max = 1`） |
| 遗留 | 线框不覆盖 `MeshletRenderPath` 手写管线与 CloudPass；p6 金标因材质变平面化而接缝检出能力下降；Spot/Directional 仍未着色 |


### ④ 第五十五步：64 字节灯结构 + 聚光/方向光着色 + 法线贴图按材质启用（2026-12-07，决策 168）

| 项 | 读数 |
|---|---|
| 灯结构 | `GpuPointLight` 32 → 64 字节（`positionRadius / colorIntensity / direction / coneParams`，`direction.w` 存类型、`coneParams.xy` 存内外锥角余弦）；`static_assert(sizeof == 64)`；`DescriptorManager` 缓冲步长两处 `* 2u` → `* 4u`；`lighting.frag` 与 `cluster_build.comp` 的结构体同宽 |
| 聚光着色 | 两盏聚光（35° / 20°）暖色像素 129456 vs 103937（锥角越小光斑越小，方向正确）；`[Lights] scene \| applied=2 (point=0 spot=2) directional=0` |
| 方向光着色 | 不进灯表，写 `ubo.lightDirection = vec4(-axis, 0)` 走既有方向光通道与 CSM/VSM 阴影；整帧均值 (93.9, 117.3, 88.0) → (105.5, 126.4, 96.1)，`applied=0 (point=0 spot=0) directional=1` |
| 法线贴图 | `shaderFlags` bit1 作为「有法线贴图」开关，`mrt.frag` 判定后调 `getNormalFromMap(matId, N)`（签名补几何法线，修掉零顶点法线导致的 NaN）；p6 只加 normalMap 时 `mean=10.908 / over8=68.89%` |
| p6 资产 | `tools/GenerateLargeScene.py` 每顶点写 `vt`（平铺 8×8）+ 四段式面 + `normalMap` + `albedoMap`；资产用 `PrepareGoldenAssets.ps1 -Force` 重建（≈160 MB） |
| 金标 | 26 条 `passed=22 failed=4`（4 条为 TD-26 的 p7 CAPTURE-FAIL）；p5/p6/p8/p9 因法线贴图全局生效而重基线，p7 用 `git checkout --` 保住 |
| 编辑器 | `TinyEditor.exe` 重建（5212672 字节 / 14:46:50），白屏消失；截图确认完整 UI（菜单、工具条、Create、Assets 8 个模型、视口、Inspector+Render、Console、命令栏），状态栏 `377 FPS · 2.65 ms`，自检全 PASS |

### ④ 第五十七步：场景组件成为渲染设置的唯一权威（2026-12-07，决策 170）

| 项 | 读数 |
|---|---|
| 根因 | `buildFromDescription()` 按文件写了组件并 `syncSceneSettings()`，但紧接着 `Application.cpp:347 scene->getSettings() = loadedSettings;` 把设置整段覆盖回 `engine.json`；且 `syncSceneSettings()` 只有 `enabled == true` 分支，关不掉功能 |
| 修法 | `Application.cpp` 在「文件写过组件」分支补 `else { scene->syncSceneSettings(); }`；`SceneComponents.cpp` 末尾补 11 条显式关闭分支（shadows/bloom/ssao/ssr/motionBlur/taa/water/fog/clouds/sun/vegetation） |
| 证据 | 展示场景（`scene.water.enabled=false` + `scene.clouds.enabled=false`）修后不再打印 `[Cloud] first draw` / `[Water] first draw`；PNG 3 241 715 B → 1 537 042 B；与水/云在画时的差 `mean 65.20 / >8 75.60%` |
| 向后兼容 | `--set r.render.noWater=true` 仍然有效（旧 CVar 保留），只是不再是唯一途径 |
| 金标 | 重基线 13 条（p9 七 + p5 两 + p8 三 + p6 一），因为这些场景文件本来就写着「云关 / 雾关」；重基线后 `cases=26 passed=22 failed=4`（4 条为 TD-26 的 p7 CAPTURE-FAIL） |
| 债务 | 关闭 TD-28（`scene.water.enabled=false` 无效） |

### ④ 第五十八步：p7 金标转正（2026-12-07，决策 171）

| 项 | 内容 |
|---|---|
| 现象 | 4 条 p7 金标长期 `CAPTURE-FAIL`，其余 22 条绿；截图与自检其实都成功，异常只在退出码 `0xC0000005` |
| 二分 | `--selftest 5` / `+--scene` / `+--screenshot` 全 exit 0；加 `--set r.p7.visibilitySlice=1` 立刻崩 |
| 根因 | `SkyOcclusionDebugExtension` 析构漏 `gpuField.release()`，`DistanceFieldGpu` 在设备销毁后析构 → `vmaDestroyBuffer` 打空 |
| 修法 | 析构补 `(void)gpuField.release();`（同一套「比设备活得久、不碰 Vulkan」约定） |
| 证据 | 四种触发条件全部 exit 0 |
| 金标 | p7 四条重基线（决策 170 的云关生效导致画面变化）；全量 `cases=26 passed=26 failed=0` |
| 债务 | 关闭 TD-26 |

### ④ 第五十九步：效果面板骨架 + 效果注册表（2026-12-07，决策 172）

| 项 | 内容 |
|---|---|
| 目标 | R1：B19 面板骨架 + B20 效果注册表 —— 特效工具系统的 W0 地基 |
| 新增 | `src/Render/EffectRegistry.{h,cpp}`（10 条内置效果）、`src/Editor/panels/EffectPanelBase.h`、`tools/CheckEffectGoldens.ps1` |
| 改造 | `MaterialPanel` 派生骨架 + `SetMaterialCommand`；CLI `--dump-effects` / `--dump-effects-selftest`；`Golden.ps1 -AutoEffectCases`；`PreCommit` 增加 `effects` / `effect-golden` |
| 读数 | `[effects] selfTest PASS | effects=10`；注册表导出 10 行（exit 0） |
| 金标 | 26 → **38** 条（p9 新增 12 条 on/off，全部由注册表生成；运动模糊无 CVar 故不生成） |
| 门禁 | `PreCommit -Mode Standard` steps 10 → 12 |
| 下一步 | R2：B23 统计与预算面板（读同一份注册表的 `budgetMs`） |

### ④ 第六十步：场景统计与效果预算面板（2026-12-07，决策 173）

| 项 | 内容 |
|---|---|
| 目标 | R2：B23 —— 一屏看清帧/绘制/逐效果 ms 与预算超限 |
| 新增 | `src/Editor/panels/StatsPanel.{h,cpp}`；逐 Pass 计时发布在 `src/RHI/RenderGraph.cpp` |
| 数据 | 只读 `tiny::stats::Registry` + `tiny::EffectRegistry`；刷新 ≤ 4 Hz |
| 读数 | `statreg` 16 → 31 条（+15 条 `<Pass>.cpuMs`）；面板 `Frame: 60.0 FPS | 16.667 ms | draws 0 | triangles 0` |
| 效果表 | ssao `0.007 / 0.044 ms`（预算 0.25）、sun `0.002 / 0.005`（预算 0.12）、clouds/water/fog `n/a` |
| 金标 | p9 23 条 0 差（计时不影响像素） |
| 债务 | 新增 TD-32（`--update-profile` 无消费点；面板与状态栏读数不同源） |
| 下一步 | R3：B16 材质预览球（`MaterialPreviewPass` + 面板复用预览纹理） |

### ④ 第六十一步：材质预览球（2026-12-07，决策 174）

| 项 | 内容 |
|---|---|
| 目标 | R3：B16 —— 材质面板里即时预览球 |
| 新增 | `src/Render/PreviewSphere.{h,cpp}`；`EngineServices::materialPreview`；`--dump-preview-selftest` |
| 做法 | CPU 逐像素 GGX（128²，仅参数变化时重算）+ 现有 `Texture` 上传 + `ImGui_ImplVulkan_AddTexture` |
| 读数 | `[preview] PASS | red=(r 100.5 b 86.0) blue=(r 78.6 b 107.7) mirror=81.89 rough=79.38 peak=(mirror 254 rough 249.0) roughness_shift=-2.51` |
| 门禁 | `PreCommit -Mode Standard` 13 步全过（新增 `preview-sphere`） |
| 金标 | 不变（预览球无 CVar，自动用例跳过） |
| 债务 | 新增 TD-33（预览不采样贴图；面板交互无法自动化截图） |
| 下一步 | R4：B21 预设库 + B22 资产缩略图 |

### ④ 第六十二步：预设库资产 + 资产网格视图与收藏夹（2026-12-07，决策 175）

| 项目 | 改动前 | 改动后 |
| --- | --- | --- |
| 预设 | 写死在 `src/Scene/ScenePresets.cpp` 的四张调整表 | `config/presets/*.json` 文件资产 + `PresetPanel` 列表/应用/保存 |
| 应用方式 | 直接改组件 | 逐组件一条 `SetComponentRecordCommand`（可撤销） |
| 序列化 | `.scene.json` 专用 | `SceneSerializer::writeComponentRecordsJson` / `readComponentRecordsJson` 共用同一套记录读写 |
| 资产浏览器 | 单列文字列表 | 网格视图（按宽度算列）+ 收藏夹（`config/asset-favorites.json`） |
| 自检 | — | `--dump-presets-selftest`、`--dump-assets-selftest` |
| 门禁 | 13 步 | 15 步（+ presets / assets） |
| 金标 | 38 | 38（无新增，预设与收藏不产生画面差异） |

### ④ 第六十三步：A18 体积光真正出画面（2026-12-07，决策 176/177）

| 项 | 内容 |
|---|---|
| 目标 | R5 / A18 —— 屏幕空间神光从「通道在、画面没有」变成可见且可回归 |
| 根因 | `shaders/godray.frag` 的 `layout(binding = 0) uniform sampler2D depthTex;` 缺 `set = 1`，采到全局 set 的 binding 0（UBO），深度恒 0，`accum` 恒 0；`shaders/sunflare.frag:20` 写的是 `layout(set = 1, binding = 0) ...` |
| 修复 | 补 `set = 1`；`r.godray.intensity` 默认 0.0 → 0.6；注册表 `EffectDescriptor` 加可选 `camera` 字段（godrays 钉 `0,3.6,-14,-0.35,2.36`），`enabledByDefault` false → true |
| 新增参数 | `r.godray.falloff` 默认 4.0，aspect 校正的屏幕距离高斯衰减，复用 `params1.w` |
| 守卫 | 太阳在相机背后（原有）或 `sunUV ∉ [0,1]`，整条 Pass 不注册 |
| 读数 | 开/关 1080p：mean=13.395、`diff_px(>8)`=66.38%、max=29（判据 ≥ 6%） |
| 金标 | 40 条；`p9-effect-godrays-on/off` 重基线；p9 26/26 绿，7 条 probe 金标 0 漂移 |
| 债务 | 新增 TD-35（云不写深度，神光不受云遮挡，「云后 ≥ 30%」未做到） |
| 下一步 | A27 云影，顺带给 CloudPass 输出云覆盖率纹理，TD-35 一起解决 |

### ④ 第六十四步：P2 的两个候选实测（两个都否证），顺手拿流水线统计（2026-12-15，决策 221）

| 臂 | Geometry ms | FS invocations | IA primitives |
|---|---|---|---|
| 合并臂基线 | 1.3167 | 7.906M | 203,296 |
| 合并臂全 early-Z（`r.probe.geometryPipeline=1`） | 1.3065 | 7.870M | 203,296 |
| 合并臂全普通管线（`=2`） | 1.6704 | 9.660M | 203,296 |
| 合并臂材质槽全 0（`r.probe.uniformMaterial=true`） | 1.3139 | — | — |
| 逐模型臂（`r.gpuscene.noMergedBuffers=true`） | 1.1612 | 6.549M | 270,459 |

- 读数命令：`TinyEngine.exe --selftest 40 --stats-frame --camera "-4.6485233,5.2119632,0.0523994,0.3507974,-17.3302765" --set r.probe.pipelineStats=true`（Release）。
- ① 否证：切分无代价；关掉 early-Z 贵 0.354 ms（early-Z 是收益）。② 否证：材质槽全 0 无差。
- 新发现：两臂提交的片元工作量不同（FS 7.906M vs 6.549M，IA 203,296 vs 270,459，clipping 同为 136,252），逐模型臂的 Shadow pass 为 0.0000 ms ⇒ `--no-merged-buffers` 不是干净 A/B，残留 0.155 ms 不可归因；`r.gpuscene.depthSort=1` 不改变 FS 调用量（7.839M）。
- 工具：`src/RHI/PassQueryStats.{h,cpp}` + `r.probe.pipelineStats`（默认关）；`Device.cpp` 打开 `pipelineStatisticsQuery`。

### ④ 第六十五步：材质预览球补贴图采样 + 自动化出图（2026-12-15，决策 222，TD#33）

| 项 | 内容 |
|---|---|
| 目标 | 预览球采样 albedo / normal / metalRough，并让自动化路径能出图验证 |
| 新增 | `PreviewImage` / `TextureSet` / `Key.{albedoPath,normalPath,metallicRoughnessPath}`；`decodeImage()`（带缓存）；`dumpPreviewPng(key, out, report)`；早退 CLI `--material-preview-dump <out.png>`；面板 `Preview maps:` 行 |
| 自检 | `--dump-preview-selftest` PASS：`albedoShift=-18.0669 whiteMaxDiff=0 flatNormalDelta=0.0530846 normalShift=0.656604 mrShift=15.7816 texOk=1`（前四项标量判据同决策 174） |
| 出图 | `--material-preview-dump .tmp/td33-preview.png` → `PASS | albedo=ok normal=ok mr=ok size=128x128 meanLuma=97.8868`（肉眼：白底锈斑球面） |
| 门禁 | `PreCommit -Mode Standard` 30/30（`preview-sphere` 步已换成贴图版判据）；金标不变（预览球无 CVar，自动用例跳过） |
| 债务 | 关闭 tech-debt #33 |
| 顺手修 | `tools/Golden.ps1` 在 TD#38 被写成 UTF-8 无 BOM，PS 5.1 读中文注释直接 8 处 ParseError（全量金标跑不起来）→ 恢复 UTF-16 LE + BOM（`0450b7e`）；`RepoGuards` 规则 3 增加 encoding drift 判据（以后整份转码会被拦住） |

### ④ 第六十六步：展示场景 Lake Valley（2026-12-15，决策 231）

| 项 | 读数 |
|---|---|
| 场景 | `tools/scenes/showcase/lake-valley.scene.json`（579 行）：程序化地形（seed 15838 / size 240 / Lush）+ 2.0 密草 + 4.0 树 + 湖面（平面反射）+ 云 + 低角度太阳 + 高度雾 |
| 一条命令 | `TinyEngine.exe --scene tools/scenes/showcase/lake-valley.scene.json --camera -40,13.795,52,-0.06109,2.37365 --set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=20 --set r.ui.panels=false --selftest 90 --screenshot out.png --screenshot-frame 80` |
| 画面读数 | 1920x1080 PNG 3665877 B、mean\|dx\| 2.621（糊图对照 0.052）；`telemetry draw calls 8 \| triangles 335100 \| vertices 718445`；`[GodRay] first draw`、`[RenderGraph] executed=30 skipped=0`、`[Validation] errors=0 warnings=0` |
| 缩略图 | `tools/scenes/showcase/thumbnails/lake-valley.png`（3855404 B）由 `tools\SceneThumbnails.ps1 -Config Release` 出；模板 5 张随之重生成（相机单位 bug 修复后机位才对） |
| 登记 | `tools/templates/scene-demos.csv` 加 `lake-valley` 行 → `SceneDemos.ps1 -Update` 生成 `docs/50-validation/scene-demos.md`（27 行）；`-Effect lake-valley` → `mean=123.18` PASS |
| 踩坑 | `--camera` 的 pitch / yaw 是**弧度**（传角度会得到朝下看的糊图，不是渲染回归）；`clouds.coverage 0.58` + 低太阳 → 整片黑云；`flareIntensity 4 / flareGhosts 8` → 大白光斑；`SceneThumbnails.ps1` 必须 `-Config Release`（Debug exe 一跑就 0xC0000005） |
| 遗留 | 无外部自然资产 → 程序化近似（地形平绿、近景草叶块状）；`scene-demos.csv` 的 `godrays` / `atmosphere` 行与 `SceneDemos.ps1` 默认前缀的 `--camera` 仍写角度（既有 bug，未修） |
### ④ 第六十七步：太阳与光晕照 UE 重做 + Lake Valley 定稿（2026-12-15，决策 232）

| 项 | 读数 |
|---|---|
| 用户请求 | 缩略图里太阳周围「一圈故障感的光晕/扩散」→「按 UE 的实现重新做太阳和光晕」（参考 `docs/RTR4-KB/12-image-space/12.3-镜头光晕和泛光.md`） |
| 拆法 | 照 UE 5.8.4 三处：日盘 `GetLightDiskLuminance` → `lighting.frag` 天空分支的 `AtmoLightDiskLuminance`（亮度 = `AtmoSampleTransmittance(0.013, sunDir.y)` × `min(sunScale/太阳立体角, 9.6)`，盘边 `softEdge`）；辉光交给 Bloom；镜头光晕重写成 `PostProcessLensFlares` 的散景 gather（读 `hdrScene`、16 抽样、阈值 = `bloomThreshold`、`DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)` 收边） |
| 顺手修的真 bug | `AtmosphereSky()` 原来把 `inUV` 当视角射线（Present 后的显示 UV，Y 已翻、无相机旋转），只有相机朝某个方向才对 —— y1/c3 天空灰米黄的根因；天空分支改用 `inverse(ubo.projectionView)` 反投影世界射线 |
| 自检 | `--selftest 30 --empty-scene --sun-demo` → `[Sun] initialized \| lensFlare=UE AddLensFlaresPass bokehPercent=3`、`[Sun] first draw \| lensFlare=1 bokehPercent=3 kernelSize=57.6 threshold=1.1 flare=0.9 angular=0.9`、`[RenderGraph] pass bookkeeping selfTest PASS \| executed=26 skipped=0`、`[Validation] errors=0 warnings=0` |
| 场景重调 | 仰角 14° → **26°**（`lightDirection (-0.2326221646, -0.4383711468, 0.8681694336)`）、`r.atmosphere.sunScale` 20 → **8**；扫 el 18/22/26/30 × sunScale 8/12/16 后选 el26+sc8（天空带 0.69/0.71/0.72 不过曝，日盘带软边光晕落在右上） |
| 一条命令 | `TinyEngine.exe --scene tools/scenes/showcase/lake-valley.scene.json --camera -40,13.795,52,-0.06109,2.37365 --set r.atmosphere.enabled=1 --set r.atmosphere.sunScale=8 --set r.ui.panels=false --selftest 90 --screenshot out.png --screenshot-frame 80` |
| 缩略图 | `tools/scenes/showcase/thumbnails/lake-valley.png`（3682840 B，1920x1080，mean RGB 0.451/0.554/0.442，天空带 0.692/0.714/0.723，`sat>=0.985` 2497 px）；`SceneThumbnails.ps1` 现在读 `scene-demos.csv` 该行 args 再拼参数，缩略图与登记命令看到同一张图 |
| 登记 | `scene-demos.csv` lake-valley 行 `sunScale=20` → `8`、note 改 26 度太阳；`SceneDemos.ps1 -Update` 重生 `docs/50-validation/scene-demos.md`；`-Effect lake-valley` → `mean=122.85` PASS |
| 边界 | 天空仍是 16 步单次 + 多重散射 LUT 近似（太阳 ≲20° 偏灰）；日盘在 TAA 前（快摇有残影）；散景不做能量归一化；`sun.angularRadius` 是半顶角、`flareGhosts` 已不起作用；云片按 alpha 盖住日盘但不吃云影；`r.atmosphere.enabled=0` 时也在黑背景上出盘（透过率取 1）；不进平面反射/SSR |

