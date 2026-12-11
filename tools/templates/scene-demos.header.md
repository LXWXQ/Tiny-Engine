---
id: validation/scene-demos
title: 效果演示场景包
type: validation
scope: tools/SceneDemos.ps1, tools/templates/scene-demos.csv
read-when: 想「看一眼某个效果」、给美术/评审演示、或怀疑某个效果没了
size: ~__SIZE__ 行
updated: __DATE__
---

# 效果演示场景包（G4）

> 由 `tools\SceneDemos.ps1 -Update` 生成（__GENERATED__），表格来源 `tools/templates/scene-demos.csv`。
> 每一行的「一条命令」都是 `TinyEngine.exe --scene <场景> --camera 0,3.6,-14,12,135 <额外参数> --set r.ui.panels=false --selftest 40 --screenshot <out.png>`。

**为什么不是「一个效果一个新场景文件」**：26 个效果里大部分只是 CVar 开关，在 showcase 上就能看；
为它们各复制一份场景，等于「同一份 showcase 换一个开关」，很快就会和 showcase 脱节。
真正需要独立场景的只有「靠组件承载参数」的那几个 —— 雾盒（`a5-fog`）、贴花（`a7-decal`）、
接触阴影探针（`a9-contact`）、天气（`weather` / `snow`），它们本来就是人能在编辑器里打开的场景。

**怎么验**：`tools\SceneDemos.ps1` 逐行跑一遍，断言退出码为 0、截图写出来了、且不是全黑（32×32 抽样均值 ≥ 2.0）。
`-List` 只打印命令行，`-Effect <id>` 只跑一条，`-Markdown` 输出下面的表。

| 效果 | 场景 | 额外参数 | 看什么 |
|---|---|---|---|