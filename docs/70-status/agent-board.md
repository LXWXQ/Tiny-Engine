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
| P6-3 | seam | W-1（一号） | — | `a6653ca` | `a6653ca` | `src/Render/MeshletCullPass.*`、`src/Render/GeometrySystem.{h,cpp}`、`shaders/cluster_cull.comp` | 簇剔除：视锥 + Hi-Z + LOD 三级否决，CPU 参考与 GPU 逐字段一致 | `--meshlet-cull-selftest` 已绿，等 W-1 进场 | 2026-11-30 |
| P3-命令表 | seam | W-2（二号） | — | `a6653ca` | `a6653ca` | `src/Render/MeshDrawCommandList.*`、`src/Render/GeometryPass.{h,cpp}` | 命令表稳定桶排序 + pipeline/material 切换统计；本波只做数据层，GPU 接线下一波 | `--draw-command-list-selftest` 已绿，等 W-2 进场 | 2026-11-30 |
> 第二波接缝（2026-11-30）：`c333c9d` 冻结 `src/Render/MeshDrawCommandList.h` 与 `--draw-command-list-selftest`（S-M3）；
> `a6653ca` 冻结 `src/Render/MeshletCullPass.h`、`src/Render/GeometrySystem.h` 的 `setMeshletCullEnabled` 与 `--meshlet-cull` / `--meshlet-cull-selftest`（S-M2）。
> 两条轨道都从 `a6653ca` 开分支；`base` 列填的就是它。第二波只开这两条（A 方案），W-3 空转。

## 4. 已完成（最近 20 条）

| id | merged at | main commit | source branch @ sha | note |
|---|---|---|---|---|
| P6-1 | 2026-11-30 | `74d338f` | `wt/p6-1 @ e4f98c9288afe92b39afb7ff68b7ffac086a6962` | 离线切分 `tools/meshlet/`；teapot 21 簇（16/4/1）、sphere 168 簇；两次运行 SHA256 相同；I 侧逐簇审计 BAD=0 |
| P6-2 | 2026-11-30 | `b74725a` | `wt/p6-2 @ 6bfd2ada6bb015432e2ef21196489ecd499c2414` | 打包往返 `src/Render/MeshletPacking.cpp`；576 往返 + 20 拒绝 = 9861 断言全过；跨轨集成 `ok=21/168 fail=0` |

## 5. 阻塞与等待

| id | blocked on | owner | since | next action |
|---|---|---|---|---|
| P6-3 GPU 接线 | 缺 GPU 空档；`src/Render/GeometrySystem.cpp` 那 6 处 vkCmdDraw\* 本波归 W-1，接 indirect 要独占 GPU | W-1 | 2026-11-30 | 等 W-1 把 CPU 参考与自检做完，再排 GPU 接线 |
| P6-4 | 依赖 P6-3 落地（每簇 indirect draw），且 P3 命令表要先有 GPU 侧消费端 | I | 2026-11-30 | 第三波：命令表接进 GeometrySystem，与簇剔除同帧切换 |
| P6 验收分母 | 缺 200 万三角形场景 —— `tools/bench.ps1` 没有，−40% / −60% 判据无分母 | V | 2026-11-30 | V 生成本地大场景 obj 并补 bench 场景，先跑出改造前读数 |
| V0 | 与 P6-1/P6-2 无冲突，可并行 | V | 2026-11-30 | 用 `--velocity-probe` 裁定 P5 两条判据；`tools/bench.ps1` 建 P6 分母 |

## 6. 协议版本

| 项 | 值 |
|---|---|
| 协议版本 | v1（2026-11-30） |
| 手册 | [agent-playbook](../00-meta/agent-playbook.md) |
| 角色卡 | [agent-roles](../00-meta/agent-roles.md) |
| 所有权 | [`tools/agent-ownership.json`](../../tools/agent-ownership.json) |
| 最近复盘 | 尚未开始（每 20 个合并任务或每月一次） |
