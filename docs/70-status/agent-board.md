---
id: status/agent-board
title: 多角色活动轨道台账
type: status
scope: 空（协作台账，不对应 src/ 代码）
read-when: 每次开工前看有哪些活动轨道；合并/打回前确认状态；每周复盘时统计
size: ~80 行
updated: 2026-11-30
---

# 多角色活动轨道台账

## 1. 规则

- **只有集成者（I）写这张表。** W/V/R 只报告，不直接改文件；否则会出现两份事实。
- 一行一个活动轨道；状态变化就更新，不记录讨论过程。
- 任务包全文放在 W 的第一条消息里；这里只存摘要，避免两处维护。
- 合并/打回/取消后，把行移到 §4 或 §5，保留最近 20 条。
- 协议版本写在 §6；换版本时旧对话必须重启或在下一轮确认。

## 2. 状态机

```text
idle -> seam -> dev -> handoff -> verify -> merge -> done
          ^        |         |          |
          |        v         v          v
          +----- blocked <- reject <----+
```

- `seam`：I 正在切接缝，W 还没开工。
- `dev`：W 在自己的 worktree 实现。
- `handoff`：W 已交 SHA + L1 证据，等 I 初检。
- `verify`：V/R 正在按 SHA 复验/审查。
- `merge`：I 正在合并、跑 L1、push。
- `blocked`：缺接缝、缺信息、GPU 排期或环境问题；`next` 必须写清等谁。
- `reject`：打回 W 修，修完回 `handoff`。

## 3. 当前活动轨道

| id | state | owner | branch | base | seam | allow | goal | next | updated |
|---|---|---|---|---|---|---|---|---|---|
| P6-3-装配 | dev | I | main | `be46524` | — | `src/Render/GeometrySystem.*`、`src/Core/Application.*`、`main.cpp`、`src/Render/MeshletRenderPath*`、`shaders/meshlet.vert|.frag` | meshlet 资产装载 + `MeshletCullPass::recordCull` + 整批簇一次 `vkCmdDrawIndexedIndirect` | 已有 `61df1d2`（自检 + 帧内 draw+1、VVL 0）+ 决策 103 的帧内取证（`build\meshlet-on4.png` 茶壶铺满，draw 3 / +1337 三角）；下一步接 `recordCull` 命令表 | 2026-12-01 |
| P6-1v2-法线 | dev | W-1 | `wt/p6-1v2` | `cc8fce1` | 无接缝（格式 v2 在任务包冻结） | `tools/meshlet/**` | `clusters.idx` v2：`fileFlags` bit0 = 带法线段，法线段附在索引段之后 | 交 v2 文件 + v1 逐字节不变 | 2026-12-01 |
| P2-merged-regress | dev | W-2 | `wt/p2-merged-regress` | `4b13feb` | 无接缝 | `src/Render/SceneGpuBatch.{h,cpp}` | 归因「合并批让 default Geometry 由 1.382 → 1.622 ms（+17.2%）」，并把默认档退回到不退化 | 给出机制结论 + default 不慢于 `7e7bdd2`；累计口径两条日志改名 | 2026-12-01 |

> 第三波两条轨道已于 2026-12-01 合并：`92cb80d`（P6-3 GPU 路径，源 `wt/p6-3-rt`）、`be46524`（flattenUs 口径纠偏，源 `wt/p2-flatten`）。
> `--meshlet-cull-selftest` 现在是 **25 checks passed (CPU reference + GPU parity on a live Vulkan device)**，不再有「GPU 不可用就跳过」的软通过。
> 第四波只开两条实现轨道：W-1 拿新文件面的 P6-5，W-2 独占 `SceneGpuBatch.{h,cpp}` 降低 draw 数；`GeometrySystem.cpp` 由 I 独占（装配），谁都不要碰。

## 4. 已完成（最近 20 条）

| id | merged at | main commit | source branch @ sha | note |
|---|---|---|---|---|
| P6-1-规模化 | 2026-12-01 | `cc8fce1` | `wt/p6-1-scale @ b22a12bd038d9ef38e330774cc6930074d87ee93` | 200 万三角形：2,705,313 顶点 / 7,489,971 索引 / 42,347 簇 / 41,986,415 B / 切分 27 s / 377 MB；修全局 vertexCount 误用 14 位检查；teapot、sphere 产物 SHA256 不变 |
| P2-drawcount | 2026-12-01 | `47b3443` | `wt/p2-drawcount @ 1b4a72953083b827172ad53eff95ae33c7465694` | draw calls 104 → 2（kMergedBatchMinGroups=16）；但 Geometry pass 3184 → 3152 µs（−1%），证伪「draw 数是瓶颈」；遥测 triangles 口径改为「提交给 GPU 的三角形数」 |
| P6-5-可见性验证 | 2026-12-01 | `8856c56` | `wt/p6-5-vis @ 8a5d48645cf57274051a97898ad281d2eceb66d3` | R32_UINT 编解码 + resolvePixels + 真设备往返；15 checks 全过、stub 行消失、冻结头未改；S-1 别名不可达不改、S-2 留到 P6-4 加重载、S-4 靠本机 `build/meshlet/teapot.idx` 才 26 checks |
| P6-3-运行时 | 2026-12-01 | `92cb80d` | `wt/p6-3-rt @ 20cf2a1a38d7c61f4a000e1d92089b98be26b7f3` | GPU 剔除真跑：`shaders/cluster_cull.comp` 477 行（视锥 + Hi-Z + LOD）、`MeshletCullPass.cpp` +1174 行（资源、dispatch、读回、逐命令比对）；自检 18 → **25 checks**，含 live device 上 GPU/CPU 逐命令一致 |
| P2-摊平 | 2026-12-01 | `be46524` | `wt/p2-flatten @ 1a05d2c1293ec6cd0cb32f316116b32b4e5c9fe6` | 指标纠偏：`structureMicros` 是 60 帧窗口累计，`readStats` 每帧累加它把整窗成本重复计 → p6-2m 报表 5559 µs/frame 是假值，真实 `flattenUs=922 / 10 µs`；累加改到 `prepare()` 用本帧增量 |
| 合并批判据脆弱点 | `kMergedBatchMinGroups` 判 `modelGroups.size()`，组未建好的帧会误判回 CPU（退化不报错）或画空一帧（断言仍绿） | W-2 | 2026-12-01 | 随「自检进默认回归」加一条组数 0 的用例 |
| Hi-Z 接入 | `MeshletCullView` 不带深度金字塔绑定，生产帧遮挡否决恒跳过 | I | 2026-12-01 | 与 P6-4/P6-5 一并决定是否真用 Hi-Z |
| V0 | 2026-11-30 | `6116b24`（交付物） | —（V 只读） | 复验报告 `build/verify-v0/report-06e2112.md`：判据① PASS（mean 0.475 / max 0.487 px / >0.5px 0.00%）、判据② 方差比 1.000000 不可达、P6 分母 1.389/0.574/0.588/0.650 ms、2M 场景 1 draw / 158.65 FPS @600 帧 / flattenUs 5559 µs |
| P6-3 | 2026-11-30 | `dfe4711` | `wt/p6-3 @ 3e9fe166d4ed10339687105978e2b1a9e9e49f5a` | 簇剔除 CPU 参考：视锥（6 平面）/ Hi-Z（CPU 金字塔 + 保守矩形）/ LOD（层级带 + 单调）；`--meshlet-cull-selftest` 18 checks / exit 0 |
| P3-命令表 | 2026-11-30 | `5247c6d` | `wt/p3-draw-list @ ee13e70c1e88f73a7b75983f63dfc5bac1c7d644` | 稳定桶排序（pipeline↑→material↑→depth↓）+ sortKey 写回 + 切换统计；fixture pipelineSwitches 6 → 2；自检 50 checks / exit 0 |
| P6-1 | 2026-11-30 | `74d338f` | `wt/p6-1 @ e4f98c9288afe92b39afb7ff68b7ffac086a6962` | 离线切分 `tools/meshlet/`；teapot 21 簇（16/4/1）、sphere 168 簇；两次运行 SHA256 相同；I 侧逐簇审计 BAD=0 |
| P6-2 | 2026-11-30 | `b74725a` | `wt/p6-2 @ 6bfd2ada6bb015432e2ef21196489ecd499c2414` | 打包往返 `src/Render/MeshletPacking.cpp`；576 往返 + 20 拒绝 = 9861 断言全过；跨轨集成 `ok=21/168 fail=0` |

## 5. 阻塞与等待
- **装配阻塞（审查者，`dc1bda2` 预审）**：`firstInstance=clusterIndex` 需要 `drawIndirectFirstInstance`（`src/RHI/Device.cpp:446-465` 未启用）；u8 索引必须由装配扩成 u16/u32；compute→draw 缺 `DRAW_INDIRECT` barrier；兜底缓冲缺 `INDIRECT_BUFFER` usage 且只够 `viewCount==1`；`initGpu` 未上传 positions/indices。
- **P6-5 后续**：染色 pass 尚未接（`recordCull` 之后要接 `meshlet_visibility.comp`），`PixelRecords` 必须每帧初始化。

| id | blocked on | owner | since | next action |
|---|---|---|---|---|
| P6-4 | 依赖 P6-3 装配：`GeometrySystem::render` 已能整批簇画进 G-Buffer 且帧内可见（决策 103），仍缺 `recordCull` 的 GPU 命令表消费与 `COMPUTE → DRAW_INDIRECT` barrier | I | 2026-12-01 | 命令表接上后与 p6-2m 一并实测 |
| draw 数下降的判据 | 需要同一台机、同一构建下的前后 telemetry `draw calls` 与 GPU pass 中位数；FPS 不作判据 | W-2 | 2026-12-01 | 前后各跑 2 次 `--selftest 120 --gpu-timing-csv` |
| P6 验收分母 | 已建立（决策 94）；Release 档仍未测 | V | 2026-12-01 | 第四波合并后按同口径复测 Release |
| 合并批判据脆弱点 | `kMergedBatchMinGroups` 判 `modelGroups.size()`，组未建好的帧会误判回 CPU（退化不报错）或画空一帧（断言仍绿） | W-2 | 2026-12-01 | 随「自检进默认回归」加一条组数 0 的用例 |
| Hi-Z 接入 | `MeshletCullView` 不带深度金字塔绑定，生产帧遮挡否决恒跳过 | I | 2026-12-01 | 与 P6-4/P6-5 一并决定是否真用 Hi-Z |
| V0 | 第三波复测待开工：p6-2m 600 帧 bench + 修正后的 `flattenUs` 对照 | V | 2026-12-01 | 等第四波两轨交回，一次跑完 |
## 6. 协议版本

| 项 | 值 |
|---|---|
| 协议版本 | v1（2026-11-30） |
| 手册 | [agent-playbook](../00-meta/agent-playbook.md) |
| 角色卡 | [agent-roles](../00-meta/agent-roles.md) |
| 所有权 | [`tools/agent-ownership.json`](../../tools/agent-ownership.json) |
| 最近复盘 | 尚未开始（每 20 个合并任务或每月一次） |

> 第三波接缝：`05f92f2`（I 自持 `MeshletAsset` 装载器 + `--meshlet-asset`）、`cbd9a78`（S-M4：冻结 `MeshletCullInputs` 与 `initGpu/recordCull` 签名，三个桩返回 false）。两条轨道都从 `cbd9a78` 开分支。
