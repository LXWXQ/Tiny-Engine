---
id: meta/agent-playbook
title: 多对话项目组运行手册
type: meta
scope: tools/AgentWorktree.ps1, tools/AgentGuard.ps1, tools/AgentHandoff.ps1, tools/agent-ownership.json, docs/70-status/agent-board.md
read-when: 要开一组多角色对话、给某个对话分配角色、合并/打回一个工作分支，或调整协作规则时
size: ~316 行
updated: 2026-11-30
---

# 多对话项目组运行手册

## 0. 这篇解决什么

把「一个对话做所有事」改成「多个固定角色对话 + 共享协议」。读完这一篇，你应该能：

- 判断一个需求能不能拆成并行轨道，以及先切哪个接缝；
- 给一个新对话粘贴角色卡，让它只做该角色的事；
- 用 worktree 开工作分支，用 Guard 检查越界，用 Handoff 交付；
- 按 L0~L3 分级验证，并且知道哪些数字不能并发测；
- 合并、打回、发接缝请求，并保持台账只有一份事实。

不解决：具体功能怎么实现（看对应的 `10-architecture/`、`20-pipeline/`、`30-systems/` 文档），以及替代人的最终取舍。

**30 秒版**：I 在 `main` 切接缝 → W 在自己的 worktree 填实现 → V 按 SHA 复验 → I squash 合并、跑 L1、push。W 永远不碰 `main`、`docs/`、`tools/`、`src/RHI/`、`Application.cpp`、`main.cpp`。

## 1. 六条硬规则

1. **`main` 只由集成者（I）写。** W/V/R 不 commit 到 `main`，不 push `main`。
2. **一个任务 = 一个分支 = 一个 worktree = 一个 owner。** 同一分支不能被两个 worktree 同时 checkout。
3. **接缝先行。** 接缝没落到 `main` 之前，W 不开工；否则两个人会同时改 `Application.cpp`/`main.cpp`。
4. **验证看 SHA。** 任何「通过」必须附 `git rev-parse HEAD` 的 40 位 SHA、命令和原始 PASS 行；分支名和「我这边能跑」不算证据。
5. **越界即停。** `AgentGuard.ps1` 失败、需要改 locked 文件、需要改接口时，停下来发「接缝请求」，不要顺手改。
6. **GPU 是单实例资源。** 同一时刻只允许一个 `TinyEngine.exe`/`TinyEditor.exe` 进程；计时、截图、性能用例由 I 排他调度。

## 2. 角色

| 角色 | 代号 | 拥有 | 不碰 | 主要产出 |
|---|---|---|---|---|
| 集成者 | I | `main`、接缝、任务包、台账、`docs/**`、`tools/**`、合并与 push | 不替 W 写实现 | 可合并的 `main`、board 状态、接缝 SHA |
| 实现者 | W | 自己的 `wt/<name>` 分支与 worktree、任务包 ALLOW 内的文件 | locked 文件、其他轨道、`main` | 实现 commit、L0/L1 证据、handoff |
| 验证者 | V | 只读的 detached worktree、按 SHA 跑 L1~L3 | 不改代码、不合并、不写文档 | 可复现的 PASS/FAIL/FLAKY 报告 |
| 审查者 | R | 只读 diff 与 handoff | 不改代码、不跑长测试 | `MERGE`/`FIX`/`SEAM` 结论 + 最多 5 条问题 |

小团队可以合并角色，但有两条不能破：

- **I 可以兼 R**（都要看 diff），但 I 不能既当 W 又当自己的 V。
- **V 必须独立于 W**：W 不能验证自己的 SHA；没有 V 时由 I 复跑，不能只信 W 的日志。

角色卡在 [agent-roles](agent-roles.md)。每个对话的第一轮必须只做身份确认，不改代码。
## 3. 工作单元：轨道、接缝、任务包

### 3.1 轨道（track）

一个轨道 = 一次可独立合并的改动 = 一个 owner = 一个分支。大小控制在 0.5~2 人日；超过约 400 行 diff 或 8 个文件就拆。跨层改动必须拆成「接缝 + 一个或多个实现轨道」，不能一个人从 RHI 改到编辑器。

同一时刻最多 3 个活动轨道（含接缝），每个 W 最多 1 个。`src/Scene/Scene.cpp`、`src/Editor/EditorLayer.cpp`、`src/Render/SceneGpuBatch.cpp` 这类热点文件，同一波次只能有一个轨道拥有；由 I 在 board 上分配，Guard 管不了跨轨道冲突。

### 3.2 接缝（seam）

接缝是 I 在 `main` 上的一个**可编译、行为不变、flag 默认关闭**的最小提交，最多约 150 行。它只做五件事：

1. 声明接口：头文件、函数签名、空实现或 `TODO` 桩；
2. 加开关：`main.cpp` 的 CLI flag，或 `config/engine.json` 的默认关闭项（由 I 改 locked 文件）；
3. 加注册点：`src/Core/Application.cpp` 的 pass/系统注册（如果需要）；
4. 加台账：`docs/70-status/agent-board.md` 一行 + 必要时 `backlog`/`decisions` 的 stub；
5. 记录 SHA：接缝提交的 40 位 SHA 写进任务包。

不在接缝里做的事：

- 不写实现主体（W 的工作）；
- 不加会失败的回归用例（`tools/Validate.ps1` 是 locked，且 `$tests` 加进去就会进全量 L2）；
- 不改 `CMakeLists.txt`——普通新增 `.cpp` 由 `CMakeLists.txt:116` 的 `GLOB_RECURSE ... CONFIGURE_DEPENDS "src/*.cpp"` 自动拾取，除非要加新 target/依赖。

接缝提交信息：`seam: <track> <一句话>`。接缝后立刻跑 L0 并 push；W 从该 SHA 开分支。

### 3.3 任务包模板

每个 W 的第一条消息里粘贴完整任务包（不要只说「去做 X」）：

```text
TASK: <短 id，例如 scene-cull>
OWNER: W-<name>
TRACK: <render|scene|editor|audio|voxel|...>
GOAL: <一段话，用户可见的结果>
BASE: <W 分支的起点 SHA，通常等于 SEAM>
SEAM: <main 上的接缝 SHA>
BRANCH: wt/<name>
WORKTREE: ..\tiny-<name>
ALLOW:
  - src/Render/FooPass.*
  - shaders/foo.*
  - src/Render/FooPassTest.cpp
FORBIDDEN: 除 ALLOW 外全部；locked 文件一律不许碰
INTERFACE: <必须遵守的签名/flag/config 键；没有就写 none>
L1: <existing:case-name | direct:完整命令 + 必须出现的 marker>
ACCEPTANCE:
  - L0: build + DocCheck 通过
  - L1: 上面的命令 exit 0、stderr 0 字节、marker 原样出现
  - 人工: <截图/开关行为/边界条件>
EVIDENCE: build\handoffs\handoff-<task>.md
PRIORITY: <P0|P1|P2>
```

`ALLOW` 用 Guard 的 glob 语法：`*` 不跨 `/`，`**` 跨目录。写宽了 Guard 不拦，但 R 会打回；写窄了 Guard 会拦，改任务包要 I 同意。

## 4. 文件所有权

**权威列表是 [`tools/agent-ownership.json`](../../tools/agent-ownership.json)**，Guard 直接读它；下面只解释分组，不复制完整清单。

| 范围 | 归属 | 原因 |
|---|---|---|
| `main.cpp`、`CMakeLists.txt`、`CMakePresets.json`、`src/pch.h` | I | CLI/构建面，所有轨道都会碰 |
| `src/Core/Application.cpp`、`Application.h` | I | 组装根、pass 注册顺序，冲突成本最高 |
| `src/RHI/**` | I | 屏障/资源/描述符的共享不变量 |
| `docs/**`、`tools/**` | I | 台账与验证脚本只能有一个写者 |
| `config/engine.json`、`Resources/**` | I | 运行态/测试夹具；Validate 会从 git 还原 |
| `.gitignore`、`.gitattributes` | I | 仓库级策略 |
| 其余 `src/**`、`shaders/**` | 按任务包 ALLOW | 一个文件同一波次只能有一个 owner |

Guard 用法：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/AgentGuard.ps1 `
  -Allow "src/Render/FooPass.*,shaders/foo.*" -Base main
```

- 默认只检查 `main...HEAD` 的已提交改动；交付前加 `-IncludeUncommitted` 把工作区也算进去。
- 判定顺序：先看 locked（`LOCKED`），再看 ALLOW（`OUTSIDE`）；两者都报时以 locked 为准。
- Guard 看不到别的轨道；跨轨道冲突靠 board 的 owner 列和 I 的分配。
- **在 worktree 里必须跑该 worktree 自己的 `tools/AgentGuard.ps1`。** 脚本用 `$PSScriptRoot\..` 定位仓库根，调用 main 的那份副本时审计的是 main，会把 main 上别人的 `docs/**` 提交误报成 `LOCKED`（W-1 交付时踩过）。

## 5. 工作树与分支

不要复制整个仓库。worktree 共享同一个 `.git`，分支、对象、远端配置都只有一份。

```powershell
# I：从 main 开一个工作树（默认建在仓库同级的 ..\tiny-<name>）
tools\AgentWorktree.ps1 -Action New -Name scene-cull -Base main

# W：进入自己的工作树，构建到自己的 build 目录
cd ..\tiny-scene-cull
tools\build.ps1 -BuildDir build-wt-scene-cull -Config Debug

# 查看/清理
tools\AgentWorktree.ps1 -Action List
tools\AgentWorktree.ps1 -Action Remove -Name scene-cull -DeleteBranch
```

规则：

- 分支名固定 `wt/<name>`；一个分支只做一个任务，不把两个任务叠在一个分支上。
- **不要共享 build 目录**：每个 worktree 用 `build-wt-<name>`。共享 build 会随机假失败，且会把别人的中间产物链接进来。
- `3rdParty/` 由脚本建 junction 指向主仓库；它被 `.gitignore` 忽略，不要提交。
- 工作分支只做 rebase，不做 merge；每天开工先 `git rebase main`，冲突在自己的分支解决。
- 默认不 push 工作分支：worktree 共享 `.git`，I 可以直接在本地 merge。需要远端备份时才显式 `git push origin wt/<name>`；W 永远不 push `main`。
- 合并完成后再删 worktree/branch；`-Force` 只用于确认没有未提交内容的废弃分支。
- 首次启用前，先把本手册、角色卡、board 与 `tools/Agent*.ps1` 提交到 `main`；worktree 从 `main` 开出，未提交的脚本不会跟过去。

## 6. 验证分级

| 级别 | 谁跑 | 命令 | 通过判据 | 典型耗时 |
|---|---|---|---|---|
| L0 | W，每次 commit | `tools\build.ps1 -BuildDir build-wt-<name> -Config Debug` + `tools\DocCheck.ps1` | 退出码 0；DocCheck PASS | 增量 2~15s |
| L1-W | W，交付前 | 已存在用例：`tools\Validate.ps1 -Only <case> -NoBuild -BuildDir build-wt-<name> -Config Debug -SkipSetup`；新功能：直接跑 exe + marker | 退出码 0、stderr 0 字节、`[validate] PASS <case>` 或 marker 原样出现 | 1~30s |
| L1-I | I，合并前 | 同上（在 `main` 或 detached SHA 上） | 同上，且 SHA 对得上 | 1~30s |
| L2 | I，每晚/高风险合并前 | `tools\Validate.ps1 -Incremental -SkipSetup -BuildDir build` | 全量 `ALL PASS`，`[Validation] errors=0 warnings=0` | 分钟级 |
| L3 | I 调度、V 执行 | `Baseline.ps1` / `Screenshot.ps1` / `Profile.ps1` | 3 次取中位数，与 baseline 的偏差在阈值内 | 分钟级，独占 GPU |

关键细节：

- **`-Only` 只筛用例，不跳过 DocCheck/M1-A2 门禁**；未知用例名会立即报错并列出全部合法名字，不会静默跑 0 项。
- **`-NoBuild` 不会删除或重配 build 目录**。W 必须先用 `build.ps1` 构建自己的 Ninja 目录，再跑 `-NoBuild`；不要用 `Validate.ps1` 的默认 VS 生成器去覆盖同一个目录。
- **Validate 会 `git checkout --` 还原 `Resources/Scenes/main.scene.json` 与 `config/engine.json`。** 跑之前先 commit；这两个文件也是 locked，W 不应改它们。
- 直接跑 exe 的 L1 同样会把相机位姿写回 `config/engine.json`；跑完执行 `git checkout -- config/engine.json Resources/Scenes/main.scene.json`，否则 handoff 会出现脏文件。
- **计时/截图/性能数字不能并发测**：同一时刻只允许一个 engine 进程；记录 GPU 型号、驱动、分辨率、构建配置和 SHA。跨机器/跨次运行的绝对值不可直接比。
- 新功能的正式回归用例由 **I** 加进 `tools/Validate.ps1` 的 `$tests`（该文件 locked）；W 交付时只提供「合并后应加的用例定义」。I 在合并提交里加用例并跑一次 `-Only`，失败就不合并。

证据格式（贴进 handoff/评论，不要只写「通过了」）：

```text
SHA: <40 hex>
CMD: tools\Validate.ps1 -Only jobtest -NoBuild -BuildDir build-wt-scene-cull -Config Debug -SkipSetup
EXIT: 0
PASS: [validate] PASS jobtest (stderr=0 bytes, exit=0)
LOG: build-wt-scene-cull\validation\20261130-112513
```
## 7. 一次任务的生命周期

0. **I 选轨道**：在 board 上建一行 `seam`，写目标、ALLOW 草案、L1 方案；确认没有第二个轨道碰同一个热点文件。
1. **I 切接缝**：改 locked 文件（flag/注册）、加接口桩、跑 L0、commit `seam: ...`、push、记录 SHA；board → `dev`。
2. **I 开 worktree**：`AgentWorktree.ps1 -Action New -Name <name> -Base main`；把任务包发给 W。
3. **W 确认身份**：第一轮只读 playbook/角色卡/任务包，回复 `ROLE/TASK/BASE/SEAM/ALLOW/PLAN`，不改代码。
4. **W 实现**：只改 ALLOW；小步 commit；每次 commit 跑 L0；每天 `git rebase main`；需要接口变更就发 SEAM REQUEST。
5. **W 交付**：最终 SHA 跑 L1；`git add` + commit（不要留未提交改动）；跑 `AgentHandoff.ps1`；board → `handoff`（由 I 更新，W 只报告）。
6. **I 初检**：Guard PASS、文件在 ALLOW 内、L1 证据的 SHA 与 HEAD 一致、diff 没有顺手重构；board → `verify`。
7. **V 复验**：在 detached worktree 按同一个 SHA 重跑 L1；高风险改动加 L2/L3；只报告，不修。
8. **R 审查**（可选）：按 packet 检查 scope、接口、错误处理、资源生命周期、测试充分性；给 `MERGE`/`FIX`/`SEAM`。
9. **I 决策**：合并（squash）→ 在 `main` 跑 L1 → push → board `done`；或打回；或补接缝。
10. **收尾**：删除 worktree/branch；I 把 W 的 doc delta 写进 docs；需要时更新 decisions/backlog。

## 8. 合并、打回、接缝请求

### 8.1 合并（I）

```powershell
cd "C:\Users\Admin\Desktop\Vs code Demo"
git fetch origin
git status -sb
git merge --squash wt/scene-cull
git commit -m "feat(render): <一句话> (task scene-cull, wt/scene-cull @ <worker-sha>)"
tools\Validate.ps1 -Only <case> -NoBuild -BuildDir build -Config Debug -SkipSetup
git push origin main
```

- 合并前先让 W `git rebase main` 并重跑 L1；如果 `main` 在 handoff 之后又动了，必须重验。
- 用 **squash**：一个任务在 `main` 上只留一个提交，回滚是一行 `git revert`。分支上的细节在删除前仍可查，提交信息里记录源 SHA。
- 合并提交里可以包含 I 新增的 `$tests` 用例和 doc 更新；W 的实现文件和 I 的用例必须在同一个提交里，保证「代码 + 验收」原子。
- push 失败时保留本地 commit，原样报告 `fatal:` 行；不 force push、不改历史。

### 8.2 打回（I/V/R）

```text
REJECT <task> @ <sha>
Reason: <一句话，指向验收项>
Failing: <命令> -> <原始错误行/Guard 行>
Scope: <file:line 或 LOCKED/OUTSIDE 路径>
Fix: <只写要改什么，不展开设计辩论>
Re-handoff: commit <new-sha> 后重跑 L1 + handoff
```

一次只打回一个原因；不要「顺便把命名也改了」。W 修完在新 SHA 重新 handoff，不能 force push 覆盖旧提交。

### 8.3 接缝请求（W → I）

W 发现必须改 locked 文件或接口时，停手并发：

```text
SEAM REQUEST <task> @ <sha>
Need: <签名/flag/注册点>
Why: <被什么行为阻塞>
Files: <需要 I 改的 locked 路径>
Risk: <构建/行为/兼容性>
```

I 在 `main` 落新接缝、push、给新 base SHA；W `git rebase main` 后继续。**不要**为了本地跑通先改 locked 文件再「之后删掉」——实验分支也必须可丢弃。

## 9. 台账与文档

- **只有 I 写 `docs/**` 和 `tools/**`。** W 在 handoff 里写 `DOC DELTA`（哪篇文档的哪一节需要改），I 在合并提交里落盘。
- [`docs/70-status/agent-board.md`](../70-status/agent-board.md) 是唯一的活动台账；不要另建第二份表格或在自己的对话里维护「我的状态」。
- board 一行一个轨道，字段：`id | state | owner | branch | base | seam | allow | goal | next | updated`；状态每次变化就更新，不写讨论过程。
- 状态机：`idle -> seam -> dev -> handoff -> verify -> merge -> done`；任何状态可进 `blocked`，打回则回到 `dev`。
- 任务包全文放在 W 的第一条消息里；board 只存摘要和 `next`，避免两处事实。
- `decisions.md`、`milestones.md`、`backlog.md` 也只能由 I 改；一个任务如果推翻某条决策，I 在合并提交里同时改决策文档，不能只改代码。
- 文档改动必须过 `tools/DocCheck.ps1`；新增/改名/改职责时同步父 README、`docs/README.md` §2/§5、根 README §4。
## 10. 节奏与容量

- **试点**：I + 1 W 先做 2 个任务，确认接缝大小、L1 时间、合并冲突都可控，再加到 2 W。
- **稳定态**：I + 2 W；最多 3 个活动轨道；每个 W 同时只做 1 个任务。
- **每日**：W 开工先 rebase；交付前跑 L1；I 设两个合并窗口（例如 11:30 / 17:30），其他时间不打断 W。
- **每晚**：I 跑一次 L2 全量；L2 期间不做 L3，不合并高风险改动。
- **加第 3 个 W 的条件**：连续两周合并队列 < 1 天、L1 等待 < 30 分钟、打回率 < 20%。任一不满足，先修瓶颈，不加人。
- **加 V 的条件**：每天 > 2 个 handoff，或同一 SHA 出现两次不一致结果。**加 R 的条件**：diff > 400 行，或跨两个以上层。
- **缩容**：合并队列 > 2 天、GPU 争用导致 L3 等待 > 30%、打回率 > 30% 时，减到 1 W 并先修接缝/验证。

经验上限：2 个 W 约 1.6~1.8 倍，3 个 W 约 1.8~2.2 倍；第 4 个 W 的产出通常被合并队列、GPU 排队和人的 review 吃掉。

## 11. 度量与复盘

每周 15 分钟，只看 board + `git log --oneline --since="7 days ago"`：

| 指标 | 目标 | 数据来源 |
|---|---|---|
| 接缝到合并的 lead time | 中位数 < 2 天 | board 的 `seam`/`done` 时间 |
| handoff 打回率 | < 20% | REJECT 条数 / handoff 条数 |
| L1 同 SHA 复跑不一致率 | < 5% | V 的报告 |
| 合并队列等待 | < 1 天 | board `handoff` 到 `done` |
| 合并后 7 天内返工 | < 10% 行数 | `git log` + revert/fix 提交 |
| 文档漂移 | DocCheck 失败 = 0 | `DocCheck.ps1` |
| GPU 争用 | L3 被推迟 < 20% | I 的排期记录 |

一次复盘只改一条规则，写进 §12 的版本表；不要一次改五条，否则无法判断哪条有效。

## 12. 协议自身的维护

| 版本 | 日期 | 变更 | 作者 |
|---|---|---|---|
| v1 | 2026-11-30 | 初版：I/W/V/R、接缝、worktree、L0~L3、Guard/Handoff | I |

- 改本手册、[agent-roles](agent-roles.md) 或 [`agent-ownership.json`](../../tools/agent-ownership.json) 只能由 I 做；改完跑 DocCheck，commit `docs/agent: ...`，并在 board 的「协议版本」列记录。
- locked 列表变化时，`agent-ownership.json` 的 `version` 加 1，并跑一次 Guard 的正反例（一个 locked、一个 ALLOW 外）。
- 每 20 个合并任务或每月复盘一次；连续两次没人执行的规则，要么删掉，要么写进脚本强制执行。
- 角色卡变更后，旧对话不会自动更新；在 board 上写清新版本，旧对话要么重启，要么明确告知按新卡执行。

## 13. 禁止事项

- W 直接 commit/push `main`，或在自己的分支上 merge `main`（只允许 rebase）。
- 改 `docs/**`、`tools/**`、`src/RHI/**`、`Application.cpp`、`main.cpp`、`CMakeLists.txt` 而不发接缝请求。
- 共享 build 目录；用 `Validate.ps1` 默认 VS 生成器覆盖 W 的 Ninja build 目录。
- 并发跑计时/截图/性能用例，或拿不同机器/不同分辨率的数字直接对比。
- 合并前不看 SHA、只看「W 说通过了」；或把 W 的日志当 V 的复验。
- 顺手重构、改命名、格式化整个文件——diff 里出现 ALLOW 以外的行就应打回。
- 为了通过测试改 `config/engine.json`、`Resources/**` 或放宽测试判据。
- force push、rebase `main`、amend 已推送的提交。
- 在 W 的对话里维护第二份 board/backlog/决策记录。
- 接缝没切就并行开工，或一个分支叠两个任务。

## 14. 相关

- 角色卡：[agent-roles](agent-roles.md)
- 活动台账：[agent-board](../70-status/agent-board.md)
- 任务阅读路径：[reading-paths](reading-paths.md)
- 提交/推送：[git-workflow](../40-build/git-workflow.md)
- 验证脚本：[Validate.ps1](../../tools/Validate.ps1)、[test-matrix](../50-validation/test-matrix.md)、[acceptance](../50-validation/acceptance.md)
- 文档规则：[doc-rules](doc-rules.md)、[doc-map](doc-map.md)
