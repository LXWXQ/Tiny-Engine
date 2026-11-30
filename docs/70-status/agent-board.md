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
| P6-3 | idle | W-3 | — | — | — | — | 第二波候选：P7-1 距离场（有 GPU 活）或 P6-3 簇剔除 | 等 I 定第二波 | 2026-11-30 |

> 接缝 S-M1 = `5aa0612ba1648ccc919bd6e3e9b4ea9783546e3c`，由三个提交组成：
> `a48e1c5` 冻结 `src/Render/Meshlet.h` 与 `clusters.idx` v1 格式、`eb80354` 加 `src/Render/MeshletPacking.cpp` 桩与 `--meshlet-selftest`、`5aa0612` 给 `tools/meshlet/**` 开 ownership 例外（v2）。
> W-1/W-2 都从 `5aa0612` 开分支；`base` 列填的就是它。

## 4. 已完成（最近 20 条）

| id | merged at | main commit | source branch @ sha | note |
|---|---|---|---|---|
| P6-1 | 2026-11-30 | `74d338f` | `wt/p6-1 @ e4f98c9288afe92b39afb7ff68b7ffac086a6962` | 离线切分 `tools/meshlet/`；teapot 21 簇（16/4/1）、sphere 168 簇；两次运行 SHA256 相同；I 侧逐簇审计 BAD=0 |
| P6-2 | 2026-11-30 | `b74725a` | `wt/p6-2 @ 6bfd2ada6bb015432e2ef21196489ecd499c2414` | 打包往返 `src/Render/MeshletPacking.cpp`；576 往返 + 20 拒绝 = 9861 断言全过；跨轨集成 `ok=21/168 fail=0` |

## 5. 阻塞与等待

| id | blocked on | owner | since | next action |
|---|---|---|---|---|
| P6-3 | 第一波已合并（`74d338f`、`b74725a`），缺 GPU 空档 | I | 2026-11-30 | 定第二波：P7-1 距离场（GPU）或 P6-3 簇剔除（先补 Hi-Z 消费者） |
| V0 | 与 P6-1/P6-2 无冲突，可并行 | V | 2026-11-30 | 用 `--velocity-probe` 裁定 P5 两条判据；`tools/bench.ps1` 建 P6 分母 |

## 6. 协议版本

| 项 | 值 |
|---|---|
| 协议版本 | v1（2026-11-30） |
| 手册 | [agent-playbook](../00-meta/agent-playbook.md) |
| 角色卡 | [agent-roles](../00-meta/agent-roles.md) |
| 所有权 | [`tools/agent-ownership.json`](../../tools/agent-ownership.json) |
| 最近复盘 | 尚未开始（每 20 个合并任务或每月一次） |
