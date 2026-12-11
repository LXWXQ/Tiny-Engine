---
id: validation
title: 验证层索引
type: validation
scope: tools/Validate.ps1, main.cpp 的 CLI
read-when: 加回归项、判断改动是否算"改坏"、写自动化脚本
size: ~60 行
updated: 2026-12-11
---

# 50-validation 验证与回归

| 文档 | 回答的问题 |
|---|---|
| [cli-reference](cli-reference.md) | 全部命令行参数是什么？怎么组合？ |
| [test-matrix](test-matrix.md) | 96 项回归各测什么？判据是什么？ |
| [acceptance](acceptance.md) | 什么算"通过"？测量本身怎么保证可信？ |
| [effect-budgets](effect-budgets.md) | 每个 Pass/效果花多少 GPU 毫秒？现在比基线慢了吗？（`tools\EffectBudgetCheck.ps1`） |
| [scene-demos](scene-demos.md) | 某个效果现在长什么样？用哪条命令复现？（`tools\SceneDemos.ps1`，26 个效果） |

## 唯一权威入口

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/Validate.ps1
```

**任何"改好了"的结论都必须以它为准**，不能只看单次 `--selftest`。
