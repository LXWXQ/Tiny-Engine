---
id: status/agent-board
title: 多角色活动轨道台账
type: status
scope: 空（协作台账，不对应 src/ 代码）
read-when: 每次开工前看有哪些活动轨道；合并/打回前确认状态；每周复盘时统计
size: ~70 行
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
| V0 | verify | V | — | — | — | `tools/bench.ps1`、`tools/GenerateLargeScene.py`（未提交） | P5 两条判据裁定 + P6 的 −40%/−60% 分母 | 跑大场景基线，交原始输出 | 2026-11-30 |

> 第二波两条实现轨道已于 2026-11-30 合并（`dfe4711` P6-3、`5247c6d` P3 命令表），接缝为 `c333c9d`（S-M3）与 `a6653ca`（S-M2）。
> 两条轨道都只改了 ALLOW 里的一个 `.cpp`：`src/Render/MeshletCullPass.cpp`（+1051/−19）、`src/Render/MeshDrawCommandList.cpp`（+433/−18）；Guard 在各自 worktree 里 PASS。
> **P6-3 本波只交 CPU 参考实现**：`GeometrySystem::meshletCullEnabled` 目前写入后无人读取，`MeshletCullPass` 只在 `--meshlet-cull-selftest` 里被构造 —— 运行时还没接上，第三波第一件事就是接这条线。

## 4. 已完成（最近 20 条）

| id | merged at | main commit | source branch @ sha | note |
|---|---|---|---|---|
| P6-3 | 2026-11-30 | `dfe4711` | `wt/p6-3 @ 3e9fe166d4ed10339687105978e2b1a9e9e49f5a` | 簇剔除 CPU 参考：视锥（6 平面）/ Hi-Z（CPU 金字塔 + 保守矩形）/ LOD（层级带 + 单调）；`--meshlet-cull-selftest` 18 checks / exit 0 |
| P3-命令表 | 2026-11-30 | `5247c6d` | `wt/p3-draw-list @ ee13e70c1e88f73a7b75983f63dfc5bac1c7d644` | 稳定桶排序（pipeline↑→material↑→depth↓）+ sortKey 写回 + 切换统计；fixture pipelineSwitches 6 → 2；自检 50 checks / exit 0 |
| P6-1 | 2026-11-30 | `74d338f` | `wt/p6-1 @ e4f98c9288afe92b39afb7ff68b7ffac086a6962` | 离线切分 `tools/meshlet/`；teapot 21 簇（16/4/1）、sphere 168 簇；两次运行 SHA256 相同；I 侧逐簇审计 BAD=0 |
| P6-2 | 2026-11-30 | `b74725a` | `wt/p6-2 @ 6bfd2ada6bb015432e2ef21196489ecd499c2414` | 打包往返 `src/Render/MeshletPacking.cpp`；576 往返 + 20 拒绝 = 9861 断言全过；跨轨集成 `ok=21/168 fail=0` |

## 5. 阻塞与等待

| id | blocked on | owner | since | next action |
|---|---|---|---|---|
| P6-3 运行时接线 | `meshletCullEnabled` 无消费者；`MeshletCullPass` 没有 GPU 资源与 `GeometrySystem.cpp` 的吊销点 | I | 2026-11-30 | 第三波：先在 `GeometrySystem::render` 里读这个开关 + 每簇间接命令，再谈 `shaders/cluster_cull.comp` |
| P3 GPU 消费端 | 命令表还没有 `GeometrySystem` 里的提交点；本波刻意只做数据层 | I | 2026-11-30 | 第三波：把 `vector<MeshDrawCommand>` 落到间接命令缓冲，与 P6-3 同帧切换 |
| P6-4 | 依赖 P6-3 运行时接线 + 命令表消费端 | I | 2026-11-30 | 第三波之后 |
| P6 验收分母 | 缺 200 万三角形场景；V 的 `tools/GenerateLargeScene.py` 还在工作区未提交 | V | 2026-11-30 | V 跑完交原始读数，我审过再合并 `tools/**`（locked） |
| V0 | 进行中，尚未 handoff | V | 2026-11-30 | 交 `--velocity-probe` 两行原始输出 + bench 三档中位数 |


## 6. 协议版本

| 项 | 值 |
|---|---|
| 协议版本 | v1（2026-11-30） |
| 手册 | [agent-playbook](../00-meta/agent-playbook.md) |
| 角色卡 | [agent-roles](../00-meta/agent-roles.md) |
| 所有权 | [`tools/agent-ownership.json`](../../tools/agent-ownership.json) |
| 最近复盘 | 尚未开始（每 20 个合并任务或每月一次） |
