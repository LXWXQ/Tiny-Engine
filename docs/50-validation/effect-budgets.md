---
id: validation/effect-budgets
title: 逐效果 GPU 预算表
type: validation
scope: 空
read-when: 怀疑某个效果变慢、或改动 Pass 提交顺序 / 分辨率缩放之后
size: ~24 行
updated: 2026-12-17
---

# 逐效果 GPU 预算表

> 由 `tools\EffectBudgetCheck.ps1 -Update` 生成（2026-12-17 15:24，Release）。
> 预算取自 `src/Render/EffectRegistry.cpp` 的 `budgetMs`：**目标值**，不是硬上限；
> 门禁比对的是「实测 vs 基线」的 25%，机器差异由基线吸收。

| 效果 | Pass | 预算 ms | 实测 ms | 实测/预算 |
|---|---|---|---|---|
| atmosphere, decals | Lighting | 1.80 | 0.497 | 28% |
| ssao, contact | SSAO | 0.25 | 0.059 | 24% |
| ssao | SSAOBlur | 0.25 | 0.217 | 87% |
| ssgi | SSGI | 1.50 | 2.542 | 169% |
| sun | SunFlare | 0.12 | 0.291 | 243% |
| taa | TAA | 0.20 | 0.453 | 227% |
| vignette, lenschroma, lensdirt | Present | 0.60 | 0.076 | 13% |
| - | PresentTransition | 0.10 | 0.000 | 0% |
| - | Geometry | 3.00 | 3.680 | 123% |
| - | Shadow | 2.00 | 0.017 | 1% |
| - | Vegetation | 0.80 | 0.002 | 0% |
| rain, snow, embers, smoke, lightning | Particle | 0.35 | 0.001 | 0% |
| - | Glass | 0.30 | 0.001 | 0% |
| - | SceneGpuCull | 0.60 | 0.011 | 2% |
| - | TerrainGpuSelection | 0.40 | 0.011 | 3% |

读法：`实测/预算 ≤ 100%` 说明该效果在本机达标；超过 100% 只是预算偏乐观，
真正会让门禁失败的是「比基线慢 25% 以上」。同一效果映射到同一个 Pass 时（如 `ssao` 与 `contact`）
两边读数相同，因为接触阴影是 SSAO 核里的附加采样，不新增 Pass。
