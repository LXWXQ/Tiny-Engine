---
id: roadmap
title: 规划层索引
type: roadmap
scope: 空
read-when: 准备开新主功能之前
size: ~30 行
updated: 2026-12-04
---

# 80-roadmap 后续规划

| 文档 | 内容 |
|---|---|
| [roadmap](roadmap.md) | F1~F7 主功能路线、前置条件与验收标准 |
| [source-migration-plan](source-migration-plan.md) | Source 迁移改造（M1）的 A/B/C/D 各项状态、未完成项与不做的理由 |
| [terrain-plan](terrain-plan.md) | 程序化地形：现状审计、取舍、分阶段验收；MVP 1~5 与阶段 6 当前范围已实现；外部 PNG 覆盖接口已开，阶段 7 异步生成、chunk 剔除、LOD、4 槽异步 GPU mesh 与 4 个 Set2 地形材质集已落地 |
| [scene-fx-editor-plan](scene-fx-editor-plan.md) | 场景效果与编辑器工具补齐计划：现状缺口、D/I/F 打分、A1~A27 特效与 B1~B24 工具清单、M1~M4 分批与统一效果/工具系统设计与单项实施模板 |
| [fx-tool-taskbook](fx-tool-taskbook.md) | 特效与工具任务书（执行层）：四层契约、38 项任务卡（A17~A27 / B15~B24 / G1~G4）、17 轮排期、状态看板与每项完成后固定流程 |
| [borrowed-techniques](borrowed-techniques.md) | 可借鉴技术清单（TM-01~TM-19）：现状证据、参考实现、可量化的验收判据与建议顺序 |
| [ue-borrowing-plan](ue-borrowing-plan.md) | UE 5.8.4 借鉴改造总纲：L0~L6 分层、15 类机制清单、P0~P8 阶段、验收协议与第一批工单 T-01~T-10 |

**规划与状态的边界**：

- 已做的、做了一半的 -> [70-status](../70-status/README.md)
- 还没开始的、打算怎么做的 -> 本层

不要把"将来可能"写进 architecture / pipeline / systems 层。
