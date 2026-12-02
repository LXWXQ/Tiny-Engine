---
id: RTR4-KB
title: RTR4 渲染知识库
type: reference
scope: 空（外部参考：RTR4 中文版压缩条目）
read-when: 做渲染效果 / 优化 / 技术选型前，查书中依据、公式与算法时
size: ~84 行
updated: 2026-12-02
---

# RTR4 渲染知识库

> 来源：《Real-Time Rendering, 4th Edition》中文版（903 页 / 26 章 / 191 节）的压缩笔记。
> 实测 7.2 万汉字 / 16.3 万字符 ≈ 11.3 万 tokens，约为原文汉字量的 9.8%。

**定位**：外部理论参考。项目“怎么做、现在是什么状态”以 `docs/` 其他目录为准；本库回答“书上怎么做、为什么、参数怎么取、常见失效模式”。

## 1. 什么时候读

- 新增或改造渲染效果前：按 [MAP-task.md](MAP-task.md) 找到对应节，读机制 / 公式 / 参数 / 坑，再写代码。
- 调画质或性能卡住时：先查对应章，避免重复发明或漏掉已知失效模式。
- 写 shader 要对公式 / 单位 / 坐标约定：查 [REF-formulas.md](REF-formulas.md)。
- 看英文资料或命名 API：查 [REF-terms.md](REF-terms.md)。
- **不要通读全库**。日常一次只需 1–4k tokens。

## 2. 三级下钻

```
INDEX.md（全库入口，约 1.6k tokens）
  └─ <章>/README.md（本章解决什么 / 何时翻 / 取舍主线 / 节表）
       └─ <章>/NN.S-*.md（400–1900 字：机制 / 公式 / 参数 / 实现 / 坑）
```

## 3. 文件地图

| 文件 | 用途 | read-when |
|---|---|---|
| [INDEX.md](INDEX.md) | 章目录、页数、加载预算、已知局限 | 判断“书上有没有、在哪一章” |
| [MAP-task.md](MAP-task.md) | 任务 → 节文件映射（14 类，约 80 条） | 带着具体需求来 |
| [REF-formulas.md](REF-formulas.md) | 公式、常量、单位、约定速查 | 写 shader / 对答案 |
| [REF-terms.md](REF-terms.md) | 中英术语对照 + 易混辨析 | 看英文资料 / 命名 API |
| [MANIFEST.csv](MANIFEST.csv) | 191 节机器可读清单 | 程序化检索 |

## 4. 章目录

| 章 | 目录 | 主题 | 节数 |
|---|---|---|---|
| 1 | [01-intro](01-intro/README.md) | 简介 | 2 |
| 2 | [02-pipeline](02-pipeline/README.md) | 渲染管线 | 6 |
| 3 | [03-gpu](03-gpu/README.md) | GPU 架构 | 10 |
| 4 | [04-transforms](04-transforms/README.md) | 变换 | 7 |
| 5 | [05-shading-basics](05-shading-basics/README.md) | 着色基础 | 6 |
| 6 | [06-texturing](06-texturing/README.md) | 纹理 | 9 |
| 7 | [07-shadows](07-shadows/README.md) | 阴影 | 10 |
| 8 | [08-light-color](08-light-color/README.md) | 光与颜色 | 2 |
| 9 | [09-pbr](09-pbr/README.md) | 基于物理的着色 | 13 |
| 10 | [10-local-illum](10-local-illum/README.md) | 局部光照 | 7 |
| 11 | [11-global-illum](11-global-illum/README.md) | 全局光照 | 7 |
| 12 | [12-image-space](12-image-space/README.md) | 图像空间特效 | 5 |
| 13 | [13-beyond-polygons](13-beyond-polygons/README.md) | 超越多边形 | 10 |
| 14 | [14-volumetric](14-volumetric/README.md) | 体积与半透明渲染 | 8 |
| 15 | [15-npr](15-npr/README.md) | 非真实感渲染 | 5 |
| 16 | [16-polygonal](16-polygonal/README.md) | 多边形技术 | 6 |
| 17 | [17-curves](17-curves/README.md) | 曲线和曲面 | 6 |
| 18 | [18-optimization](18-optimization/README.md) | 管线优化 | 5 |
| 19 | [19-acceleration](19-acceleration/README.md) | 加速算法 | 10 |
| 20 | [20-efficient-shading](20-efficient-shading/README.md) | 高效着色 | 6 |
| 21 | [21-vr-ar](21-vr-ar/README.md) | VR/AR | 4 |
| 22 | [22-intersection](22-intersection/README.md) | 相交测试 | 16 |
| 23 | [23-hardware](23-hardware/README.md) | 图形硬件 | 11 |
| 24 | [24-future](24-future/README.md) | 未来 | 2 |
| 25 | [25-collision](25-collision/README.md) | 碰撞检测 | 11 |
| 26 | [26-raytracing](26-raytracing/README.md) | 实时光线追踪 | 7 |

## 5. 与项目文档的关系

- 本库是**外部参考**：同一事实若与 `10-architecture/`、`20-pipeline/`、`30-systems/` 冲突，以项目文档为准。
- 从本库选出的方案落地前，仍要读对应项目文档确认现有约束（G-Buffer 布局、描述符槽位、Pass 顺序、性能预算）。
- 每篇 front-matter 的 `read-when` 用于判断是否加载；`type` 统一为 `reference`。
- 新增/删除节文件时，必须同步本章 `README.md` 的节表、[INDEX.md](INDEX.md) 的统计与 [MANIFEST.csv](MANIFEST.csv)；`tools/DocCheck.ps1` 会校验父索引与 front-matter。

## 6. 已知局限

- 压缩条目省略了原书推导与图表；需要原书推导时按节末页码（`pp.xxx`）回查。
- 覆盖到第 26 章；第 27 章及以后、以及各章“补充阅读”未收录。