---
id: status/agent-board
title: 多角色活动轨道台账
type: status
scope: 空（协作台账，不对应 src/ 代码）
read-when: 每次开工前看有哪些活动轨道；合并/打回前确认状态；每周复盘时统计
size: ~78 行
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
| P6-3-运行时 | dev | W-1 | `wt/p6-3-rt` | `cbd9a78` | S-M4 = `cbd9a78` | `src/Render/MeshletCullPass.{h,cpp}`、`shaders/cluster_cull.comp` | 把簇剔除从 CPU 参考实现接到运行时：GPU 剔除 + 每簇间接命令，`--meshlet-cull` 真生效 | 等 S-M4 冻结 `MeshletCullInputs` | 2026-11-30 |
| P2-摊平 | dev | W-2 | `wt/p2-flatten` | `cbd9a78` | 无接缝（纯文件内优化，`SceneGpuBatch.cpp:1644` 已有 `flattenUs/frame` 判据） | `src/Render/SceneGpuBatch.{h,cpp}` | 砍掉 p6-2m 每帧结构摊平（`flattenUs` 5559 µs → 目标 <1000 µs），画面逐像素不变 | 等 S-M5 冻结 breakdown 计数点 | 2026-11-30 |
| V0 | done | V | — | — | — | `tools/bench.ps1`、`tools/GenerateLargeScene.py` | P5 两条判据裁定 + P6 分母 + 200 万三角形场景 | 已交报告，数字进决策 94 | 2026-11-30 |

> 第二波两条实现轨道已于 2026-11-30 合并（`dfe4711` P6-3、`5247c6d` P3 命令表），接缝为 `c333c9d`（S-M3）与 `a6653ca`（S-M2）；两条都只改了 ALLOW 里的一个 `.cpp`，Guard 在各自 worktree 里 PASS。
> 第三波只开两条实现轨道：W-1 拿 `MeshletCullPass` 的 GPU 路径（与 P3 命令表不重叠文件），W-2 拿 `SceneGpuBatch` 的每帧摊平（热点文件，本波唯一 owner）。
> **`GeometrySystem.cpp` 与 P3 命令表的 GPU 消费端由 I 自己做**：那是装配活，且必须与 P6-3 同帧切换，不能拆给两个 W 抢同一个文件。
## 4. 已完成（最近 20 条）

| id | merged at | main commit | source branch @ sha | note |
|---|---|---|---|---|
| V0 | 2026-11-30 | `6116b24`（交付物） | —（V 只读） | 复验报告 `build/verify-v0/report-06e2112.md`：判据① PASS（mean 0.475 / max 0.487 px / >0.5px 0.00%）、判据② 方差比 1.000000 不可达、P6 分母 1.389/0.574/0.588/0.650 ms、2M 场景 1 draw / 158.65 FPS @600 帧 / flattenUs 5559 µs |
| P6-3 | 2026-11-30 | `dfe4711` | `wt/p6-3 @ 3e9fe166d4ed10339687105978e2b1a9e9e49f5a` | 簇剔除 CPU 参考：视锥（6 平面）/ Hi-Z（CPU 金字塔 + 保守矩形）/ LOD（层级带 + 单调）；`--meshlet-cull-selftest` 18 checks / exit 0 |
| P3-命令表 | 2026-11-30 | `5247c6d` | `wt/p3-draw-list @ ee13e70c1e88f73a7b75983f63dfc5bac1c7d644` | 稳定桶排序（pipeline↑→material↑→depth↓）+ sortKey 写回 + 切换统计；fixture pipelineSwitches 6 → 2；自检 50 checks / exit 0 |
| P6-1 | 2026-11-30 | `74d338f` | `wt/p6-1 @ e4f98c9288afe92b39afb7ff68b7ffac086a6962` | 离线切分 `tools/meshlet/`；teapot 21 簇（16/4/1）、sphere 168 簇；两次运行 SHA256 相同；I 侧逐簇审计 BAD=0 |
| P6-2 | 2026-11-30 | `b74725a` | `wt/p6-2 @ 6bfd2ada6bb015432e2ef21196489ecd499c2414` | 打包往返 `src/Render/MeshletPacking.cpp`；576 往返 + 20 拒绝 = 9861 断言全过；跨轨集成 `ok=21/168 fail=0` |

## 5. 阻塞与等待

| id | blocked on | owner | since | next action |
|---|---|---|---|---|
| P6-3 运行时接线 | 缺 GPU 剔除路径与 `GeometrySystem::render` 里的消费点；`MeshletCullView` 没有深度图绑定（要改冻结头只能走 SEAM REQUEST） | I + W-1 | 2026-11-30 | I 切 S-M4（`MeshletAsset` 装载器 + `MeshletCullInputs` 契约），W-1 填 `shaders/cluster_cull.comp` 与 GPU 路径 |
| p6-2m 每帧摊平 | `flattenUs` 5559 µs/帧占整帧 6.30 ms 的约 88%；`src/Render/SceneGpuBatch.cpp:1616` 累加、`:1701` 有 breakdown 输出 | W-2 | 2026-11-30 | I 切 S-M5 冻结计数点，W-2 先跑 breakdown 定位再砍 |
| P3 GPU 消费端 | 命令表还没有 `GeometrySystem` 里的提交点 | I | 2026-11-30 | 第三波：与 P6-3 同帧把 `vector<MeshDrawCommand>` 落到 `vkCmdDrawIndexedIndirect` |
| P6-4 | 依赖 P6-3 运行时接线 + 命令表消费端 | I | 2026-11-30 | 第三波之后 |
| P6 验收分母 | 已建立（决策 94 四行）；Release 档未测 | V | 2026-11-30 | P6-4 落地后按同口径复测 |
## 6. 协议版本

| 项 | 值 |
|---|---|
| 协议版本 | v1（2026-11-30） |
| 手册 | [agent-playbook](../00-meta/agent-playbook.md) |
| 角色卡 | [agent-roles](../00-meta/agent-roles.md) |
| 所有权 | [`tools/agent-ownership.json`](../../tools/agent-ownership.json) |
| 最近复盘 | 尚未开始（每 20 个合并任务或每月一次） |

> 第三波接缝：`05f92f2`（I 自持 `MeshletAsset` 装载器 + `--meshlet-asset`）、`cbd9a78`（S-M4：冻结 `MeshletCullInputs` 与 `initGpu/recordCull` 签名，三个桩返回 false）。两条轨道都从 `cbd9a78` 开分支。
