---
id: validation/effect-budgets
title: 逐效果 GPU 预算表
type: validation
scope: 空
read-when: 怀疑某个效果变慢、或改动 Pass 提交顺序 / 分辨率缩放之后
size: ~24 行
updated: __DATE__
---

# 逐效果 GPU 预算表

> 由 `tools\EffectBudgetCheck.ps1 -Update` 生成（__GENERATED__，__CONFIG__）。
> 预算取自 `src/Render/EffectRegistry.cpp` 的 `budgetMs`：**目标值**，不是硬上限；
> 门禁比对的是「实测 vs 基线」的 25%，机器差异由基线吸收。

| 效果 | Pass | 预算 ms | 实测 ms | 实测/预算 |
|---|---|---|---|---|