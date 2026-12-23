---
id: systems/fauna-gameplay
title: 生灵与探索玩法（Fauna / Gameplay）
type: system
scope: src/Gameplay/Fauna.h, src/Gameplay/Fauna.cpp, src/Gameplay/Gameplay.h, src/Gameplay/Gameplay.cpp, src/Render/FaunaAssets.h, src/Render/FaunaAssets.cpp, src/Render/FaunaGenerator.h, src/Render/FaunaGenerator.cpp, src/Render/FaunaPass.h, src/Render/FaunaPass.cpp, shaders/fauna.vert, shaders/fauna.frag, tools/blender/build_fauna.py, src/Core/ApplicationRender.cpp, src/Core/ApplicationCVars.cpp, src/Editor/EditorLayerRuntime.cpp, src/Editor/EditorLayer.cpp
read-when: 增加或调整鱼群、飞鸟、野兔、鹿等环境生灵，修改种类、数量、活动范围，调整自然光点 / 气候带探访 / 生灵图鉴 / 探索完成等玩法，或排查运行模式 HUD、出生点与运行界面
size: ~85 行
updated: 2026-12-22
---

# 生灵与探索玩法（Fauna / Gameplay）

## 1. 这篇解决什么

地图不再只有地形与植被：相机和玩家附近会出现**鱼群、飞鸟、野兔、鹿**（外加气候带里的萤火虫），运行模式下还有一套轻量的探索玩法——**收集自然光点、探访气候带、点亮生灵图鉴、完成探索**，并在左上角用 HUD 显示进度。所有内容都是程序化生成、零外部资产（决策 258）。

## 2. 环境生灵（Fauna）

- `src/Gameplay/Fauna.h/.cpp`（`fauna::Fauna`）：每帧按相机位置决定实例，写入 `instances_` 与按种类的 `KindBatch{firstInstance, instanceCount}`。实例结构 `fauna::Instance`（64 B：`posScale` = 世界位置 + 缩放、`yawPhase` = 朝向 / 动画相位 / 材质与副动作编号、`colorMix` = 色调 + 自发光混合、`anim` = 时间倍率 / 侧倾 / 俯仰 / 动作混合）。
  - 鱼群：相机 `fishRange = 85 m` 内、`radius >= 7 m && depth >= 0.6 m` 的盆地（`pond::findBasins`），最近的至多 `fishSchools = 10` 群、每群 4~8 条，在浅水层沿环形轨迹游动并周期性贴近水面。
  - 飞鸟：`birdRange = 340 m` 内的湖泊上方 `flocks = 4` 群、每群 4~7 只，绕湖心盘旋并带振翅相位。
  - 野兔：每 64 m 格 `rabbitPerCell = 1.0` 只，只在距相机 `landRange = 150 m` 内的陆地生成，原地觅食 + 随机跳跃。
  - 鹿：每 128 m 格 `deerPerCell = 1.4` 只，在草地 / 林间缓慢行走取食。
- `Fauna::buildProbe` 复用 `terrainWorldSignature`（与 `RockPass` / `PondPass` 同一判据）缓存地形与盆地，地形签名不变时不重建。
- **高清模型与动作资产（决策 259）**：`tools/blender/build_fauna.py`（本地 Blender 5.1 headless 运行）用椭球 / 肢管拼体 → 体素 Remesh 融合 → 平滑 → 三角化 → Decimate 到目标顶点数，再离线烘焙顶点色（sRGB 写盘、加载时 `pow(c,2.2)` 转线性）、每物种 8~10 根骨骼的距离衰减权重、每物种 4 段关键帧动作（鱼：巡游 / 冲刺 / 悬停 / 转向；鸟：振翅 / 滑翔 / 快振翅 / 侧滑转向；兔：蹲坐 / 跳跃 / 啃食 / 警戒；鹿：吃草 / 行走 / 警觉 / 奔跑，共 16 段、14 帧/段），导出 `Resources/Fauna/fauna.bin`（magic `FNB1`，顶点数 鱼 2128 / 鸟 1938 / 兔 2102 / 鹿 4578，约 11.35 MB）；同目录留 `.blend` 与预览图。
- `src/Render/FaunaAssets.h/.cpp`：启动时加载 `fauna.bin` 到各物种顶点 / 索引缓冲与 `FaunaClipBuffer`（set 1 binding 0，`STORAGE_BUFFER`、`VERTEX` 阶段：84 字头 + 16 段 clip 表 + 物种包围盒 / 顶点数 + 逐帧 `snorm16` 姿态）；文件缺失或损坏时打印 `[Fauna] high-detail assets unavailable (...), using procedural meshes` 并回退到 `src/Render/FaunaGenerator.h/.cpp` 程序化低模（`buildMeshes(...)` 输出顶点 / 索引与种类分段）。
- `shaders/fauna.vert` / `shaders/fauna.frag`：32 B push（`FaunaPushConstantData`：`timeMode = (clock, 0, kind, 1)`、`fade.x` 鱼 0.92 / 其余 1.0）；顶点着色器按 `yawPhase.z/w` 选主 / 副动作 clip，在 SSBO 中取两帧姿态按 `anim.x` 混合，用物种包围盒反量化位置 / 法线，再按 `yawPhase`（偏航）、`anim.z`（俯仰）、`anim.y`（侧倾）旋转；片元为顶点色 × 实例色调的包裹漫反射 + 天光 + 自发光（`colorMix.a`）+ 70 m 起的地平线雾（`environmentMap`），鱼群按材质编号微调色。HD 资产不可用时走旧的程序化摆尾 / 振翅分支。
- `src/Render/FaunaPass.h/.cpp`：实例化前向 pass（写 `hdrScene` + 深度 `LOAD`，`CULL_NONE`、深度测开写开（闭合网格 + `CULL_NONE`，不写深度时背面三角形会盖住正面，表现为身上一片片三角形色块/破洞）、alpha 混合），实例走 binding 1 的实例缓冲（每帧槽一份，`ensureInstanceCapacity` 动态扩容），另分配 set 1 = 每帧槽一份的 `FaunaClipBuffer` 描述符集（`descriptorManager->allocateSet`，随资产集变化重建）。在 `Application.cpp` 的 `renderPipeline.addPass` 中仍位于 **`PondPass` 之后、`ParticlePass` 之前**（决策 258 / 259）：池水不写深度，鱼按底床深度比较后直接叠在水面颜色上可见；鸟 / 野兔 / 鹿也不会被不透明水面盖住。CVar `r.fauna.enabled`（总开关）、`r.fauna.debug`（打印最近实例位置与动作编号）。

## 3. 探索玩法（Gameplay）

- `src/Gameplay/Gameplay.h/.cpp`（`gameplay::Gameplay`）由 `Application` 持有（`Application.h` 的 `gameplayPtr`），`ApplicationRender.cpp` 每帧调用 `updateAmbient`（生灵 + 光点动画）；运行模式（`EditorLayer::enterRuntimeMode` / `exitRuntimeMode`）调用 `setRuntimeActive`、`resetProgress`，每帧 `updateRuntime`。CVar `r.gameplay.enabled`（bool，默认 true，`ApplicationCVars.cpp`）可整体关闭。
- **自然光点**：`rebuildCollectibles` 从 `fauna.basins()` 中按离当前视点（开局即出生点）的湖心距离排序，取最近 24 个湖，在各自岸边放一颗发光光点（`appendOrbInstances` 生成 `OrbInstance` 交给 `ParticlePass` 的 `extraInstances`，上下浮动 + 呼吸闪烁）。运行时角色（胸口高度 `playerPos + (0, 0.9, 0)`）走近 `kOrbPickupRadius = 2.4 m` 自动收集，提示 `Collected light n/24`。
- **气候带探访**：读取场景里的 `effects.climateZone`（[climate-zone](climate-zone.md)），角色进入盒内记一次探访，提示 `Entered zone: <预设名>`；夏夜萤火虫带同时解锁图鉴「萤火虫」。
- **生灵图鉴**：种类 5 项（鱼群 / 飞鸟 / 野兔 / 鹿 / 萤火虫），前四种在 `kSpeciesReach = {14, 55, 22, 34} m` 内有实例即算观察到，提示 `Spotted: <名字>`。
- **探索完成**：24 个光点全部收集 + 3 个气候带全部探访 + 5 种生灵全部观察到 → 提示 `Exploration complete: the valley is alive!`，HUD 显示「探索完成。」。进度只在本次运行模式会话内有效，退出（F8）再进入会重置。
- **HUD**：`EditorLayer::drawGameplayHud()`（`EditorLayerRuntime.cpp`）只在 `state.isRuntime()` 时由 `EditorLayer::drawUI()` 调用，左上角不可交互窗口。进入运行模式时临时收起除 `Viewport` 外的全部编辑器面板（`EditorLayer.h` 的 `runtimeSavedPanelVisibility`），视口铺满窗口；退出时原样恢复。
- 日志：`[Fauna] instances=.. fish=.. birds=.. rabbits=.. deer=..`、`[Gameplay] collectibles=24 nearest=(x,y,z)`、`[Runtime] spawn=.. onGround=1`。

## 4. 怎么运行与验证

- 运行模式：`TinyEngine.exe --editor --runtime-mode --scene Resources\Scenes\test.scene.json`（WASD 走、Shift 跑、空格跳、中键拖动看、F8 回编辑）。`test.scene.json` 的 `Camera` 实体放在夏夜萤火虫湖畔 `(-1272.4, 275.3, 2542.3)`、rotation `[0.04, 2.061, 0.0]`（弧度），进入后角色出生在 55 号湖畔、已在夏夜气候带内；默认编辑相机（`config/engine.json`）也设为同一机位。
- 实测：`.tmp/play_c.png`、`.tmp/play_orb.png`（走近光点后显示 `自然光点 1 / 24` 与 `Entered zone: 夏夜萤火虫`）、`.tmp/fauna_sky.png`（鱼浮头 + 萤火虫 + 湖面倒影）、`.tmp/fauna_pond_top.png`（俯视见鱼）、`.tmp/play_b.log`（`[Fauna] instances=36 fish=8 birds=20 rabbits=4 deer=4`）。

## 5. 调参与限制

- 数量 / 范围在 `fauna::Params`（`fishSchools=10`、`flocks=4`、`rabbitPerCell=1.0`、`deerPerCell=1.4`、`fishRange=85`、`birdRange=340`、`landRange=150`）；玩法参数在 `src/Gameplay/Gameplay.cpp`（光点数 24、`kOrbPickupRadius=2.4`、`kSpeciesReach`、`kToastSeconds=3.4`）。
- 生灵是程序化低模、无骨骼 / 物理 / 碰撞，也不写阴影贴图；只围绕相机附近生成，远处不保留；光点 / 图鉴 / 探访进度不落盘；`--set` 一次只能传一个参数；`--camera` 的 pitch / yaw 是弧度。
