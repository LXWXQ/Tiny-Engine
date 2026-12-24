---
id: systems/combat
title: 枪战模组（Combat）
type: system
scope: src/Gameplay/Combat.h, src/Gameplay/Combat.cpp, src/Gameplay/Gameplay.h, src/Gameplay/Gameplay.cpp, src/Editor/EditorLayerRuntime.cpp, src/Editor/EditorLayer.cpp, src/Editor/EditorLayer.h, src/Editor/EditorState.h, src/Editor/panels/ViewportPanel.cpp, src/Core/ApplicationRender.cpp, src/Core/ApplicationCVars.cpp, src/Scene/SceneCharacter.cpp, src/Scene/Components.h, src/Scene/SceneInternal.h, src/Scene/SceneSelfTest.cpp, src/Scene/Model.cpp, src/Render/PondGenerator.h, src/Render/PondGenerator.cpp, src/Render/PondPass.cpp
read-when: 修改枪械参数 / 持枪姿态 / 敌兵波次 / 战斗 HUD，排查枪模型握持位置、枪口方向、出生点落在水里、运行模式输入（鼠标捕获 / 切枪 / 换弹）
size: ~237 行
updated: 2026-12-24
---

# 枪战模组（Combat）

## 1. 这篇解决什么

运行模式（F8）从「散步 + 挖放方块」升级为**第一人称枪战**（CF 式持枪，`r.combat.firstPerson=1` 默认；`=0` 回退第三人称越肩）：玩家换成写实高精度人形 `Resources/Models/Character/Hero.glb`（Quaternius Superhero_Male 身体 + Universal Animation Library 1/2 动作，CC0，67 个动画 clip；决策 260 修正十五起；`Soldier.glb` 留给敌兵），右手挂一把高精度 GLB 枪械（`Resources/Models/Weapons/` 6 把），准星对着屏幕中心，左键射击、右键瞄准、R 换弹、1~6 切枪、Tab 释放鼠标；四周成波刷新同样模型的敌兵，玩家有血量、击杀计分、命中标记与受击红框（决策 260）。枪械手感参数取自本机 Source SDK 源码（`D:\HL\HalfLife_Leak\leak\hl2_src\game\server\hl2\weapon_*.cpp` 与 `cstrike` 武器脚本）。

## 2. 入口与每帧流程

- `gameplay::Gameplay` 持有 `Combat combat`（`src/Gameplay/Gameplay.h`），提供 `Combat& combat()` / `const Combat& combat() const` 与 `combatEnabled()` 之类的转发。
- `EditorLayerRuntime.cpp::enterRuntimeMode()`：加载 `Hero.glb`（`scene::attachCharacterModel(entity, "Models/Character/Hero.glb", 1.0f)`，米单位；`Combat::begin` 按骨架节点名识别为 hero 并改写玩家的 clip 名）→ `gameplayPtr->combat().begin(*scene, player, feet, yaw)`；`exitRuntimeMode()` 先 `combat().end(*scene)` 再销毁角色。
- `EditorLayerRuntime.cpp::updateRuntimeMode(dt)`：采集 `gameplay::CombatInput{fireHeld, firePressed, reloadPressed, restartPressed, aimHeld, switchTo}` → `combat.update(scene, player, cameraPos, aimYaw, aimPitch, input, dt)`；`r.combat.demo=1` 时自动瞄准 `nearestLivingEnemy()` 并持续 `fireHeld`（仅截图 / 回归）。
- `EditorLayerRuntime.cpp::applyRuntimeCameraPose()`：枪战时相机改为越肩 `cameraPosition = focus - viewForward * (3.7 - 1.4*aim) + rightAxis * (0.62 - 0.2*aim) + (0,0.10,0)`，并把 `combat.viewRecoilPitchDeg()/viewRecoilYawDeg()` 叠到 `viewPitch/viewYaw`。
- `EditorLayer.cpp`（运行模式绘制）：`drawCombatHud()` 画准星、命中标记、弹药、武器栏、血条、波次 / 击杀 / 得分、横幅与提示、受击红框；`r.combat.enabled=0` 时退回 `drawGameplayHud()` 探索 HUD。
- `src/Core/ApplicationRender.cpp`（约 456 行与 713 行）：每帧把 `combat.appendParticles()` 并入 `ParticlePass` 额外实例、`combat.appendLights()` 并入 `LightSources`。
- `src/Editor/panels/ViewportPanel.cpp`：运行模式且 `state.runtimeCombatActive` 时禁用左键挖 / 右键放体素。

## 3. 枪械参数对照表（`Combat::spec(int index)`）

| # | id | 显示名 | 模型（`Resources/` 下） | HL2 原型 / 出处 | 全长 m | modelYawDeg | 自动 | 伤害 | 射速间隔 s | 散布° / 连射累积°（上限 / 恢复） | 弹匣 / 备弹 | 换弹 s | 射程 m | 后坐力（俯仰 / 偏航 / 恢复） |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | thompson | Thompson M1A1 | `Models/Weapons/thompson_m1a1_fire.glb` | `weapon_smg1`（`weapon_smg1.cpp` + `scripts/weapon_smg.txt`） | 0.81 | -90 | 是 | 8 | 0.08 | 1.6 / +0.30（4.5 / 6.0） | 45 / 225 | 1.6 | 70 | 0.55 / 0.35 / 9.0 |
| 1 | mp40 | MP40 | `Models/Weapons/mp40_fire.glb` | `weapon_smg2`（`weapon_smg2.cpp`） | 0.63 | 0 | 是 | 9 | 0.085 | 1.8 / +0.32（5.0 / 6.5） | 32 / 192 | 1.7 | 60 | 0.60 / 0.40 / 9.5 |
| 2 | kar98k | Kar98k | `Models/Weapons/kar98k_fire.glb` | `weapon_357` 单发高伤害定位 + `weapon_sniperrifle` | 1.11 | -90 | 否 | 85 | 1.15 | 0.35 / +1.2（2.4 / 4.0） | 5 / 30 | 2.4 | 120 | 3.8 / 0.8 / 7.0 |
| 3 | m1garand | M1 Garand | `Models/Weapons/m1garand_fire.glb` | `weapon_ar2`（半自动 + 高单发） | 1.10 | 90 | 否 | 60 | 0.28 | 0.6 / +1.0（3.0 / 5.0） | 8 / 48 | 2.2 | 110 | 2.6 / 0.55 / 8.0 |
| 4 | mosin | Mosin-Nagant | `Models/Weapons/mosin_nagant_fire2.glb` | `weapon_sniperrifle` + `svn-master/cfg/skill.cfg` | 1.23 | -90 | 否 | 95 | 1.30 | 0.3 / +1.2（2.4 / 4.0） | 5 / 25 |2.6 | 130 | 4.2 / 0.9 / 7.0 |
| 5 | tokarev | Tokarev TT-33 | `Models/Weapons/tokarev_fire.glb` | `weapon_pistol`（`PISTOL_FASTEST_REFIRE_TIME`） | 0.20 | 0 | 否 | 14 | 0.10 | 1.2 / +1.5（6.5 / 8.0） | 8 / 48 | 1.5 | 45 | 1.9 / 0.6 / 10.0 |

每把还有 `handRight / handUp / handForward`（握持偏移）、`aimSpreadScale`（瞄准散布倍率，0.35~0.5）、`aimSensitivityScale`（瞄准灵敏度倍率，0.6~0.7）、`flashColor / flashIntensity`（枪口焰）。`pellets` 全为 1（字段留给霰弹枪）。

## 4. 模型归一化与握持（踩过的坑）

### 4.1 第一人称持枪（CF 式，默认；`r.combat.firstPerson=0` 回退越肩）

- **相机**（`applyRuntimeCameraPose`）：第一人称 `cameraPosition = feet + (0, 1.70, 0) + flatForward*0.14`（`flatForward = (sin yaw, 0, cos yaw)`），`camera.setEuler(runtimePitch, runtimeYaw, 0)`。相机抬到 1.70 m 让肩线落到画面下沿之外，否则手臂会以「大手套团」横在画面底部。
- **枪体锚点**（`Combat::update`，全部在相机瞄准系 `aimQuat`：x 右 / y 上 / z 前）：`fpReachK = clamp((muzzleAim.z - 0.10)/0.30, 0, 1)`（手枪 0 → 长枪 1）；`fpX = mix(0.140, 0.130, fpReachK)`、`fpY = mix(-0.125, -0.170, fpReachK)`、`fpZ = mix(0.210, 0.220, fpReachK)`；`r = mix(fpX, 0.045, aimBlend) + handRight*0.5`、`u = mix(fpY, -0.100, aimBlend) + handUp*0.4 - 0.060*reloadPose - 0.160*switchPose`、`f = mix(fpZ + triggerBack, fpZ + triggerBack*0.75, aimBlend) + handForward*0.4 - 0.045*reloadPose`；`gunCenterWorld = cameraPos + aimRightV*r + aimUpV*u + aimFwdV*f`。`triggerBack = clamp(muzzleAim.z*0.30, 0.02, 0.20)`。**`fpZ` 是「扳机手手腕到相机」的距离**：右臂可及只有约 0.22 m，超过就会把手臂拉直、手套被 IK 夹在相机正前方糊成绿团；枪体中心 = 手腕 + triggerBack（长枪扳机离包围盒中心更远，枪身自然更靠前）。
- **双手 IK**：`solvePlayerArms(scene, player, aimQuat, gunCenterWorld, foreFwd, triggerBack, blend)`；`wristR = gunCenter - fwd*triggerBack - up*handDropR`、`wristL = gunCenter + fwd*(foreFwd - 0.02) - up*handDropL`；第一人称 `handDropR = 0.095`、`handDropL = 0.015`、`poleR = right*0.55 - up*0.95 + fwd*0.25`、`poleL = -right*0.45 - up*0.85 + fwd*0.30`（肘部压低并略前送：右前臂从画面右下角进画、不再横切近裁剪面）；手枪（`foreFwd < 0.07`）不做左臂 IK，避免两只手套叠成一团；`foreFwd = clamp(muzzleAim.z*0.36, 0.05, mix(0.05, 0.09, fpReachK))`；身体侧转 `40° + 22°*fpReachK`（手枪 40°、长枪 62°），左肩前送让左手够到护木。
- **补光**：第一人称 `fillLightPos = cameraPos - yawQuat*(0.32, 0, 0) + (0, 0.40, 0) + yawQuat*(0, 0, 0.85)`，`appendLights` 第一人称 `radius 2.6 / intensity 2.2`（第三人称 7.5 / 6.0）；否则枪正对相机的一面背对太阳，会黑成剪影。
- **相机高度 / 俯仰不变**：`aimPitch` 仍由鼠标控制，枪口始终沿准星；`r.combat.demo=1` 时自动瞄准 + 开火 + 开镜。

### 4.2 第三人称（`r.combat.firstPerson=0`）

- **GLB 原点不统一**：下载的枪械 GLB 有的原点在枪托一侧、有的在半空，直接把「模型原点」放到手位会让枪埋进手臂或只露一小截。`loadWeapons` 对每把枪先算「节点变换后的包围盒」（`computeGunBounds`：各节点自己的局部包围盒 `Model::getNodeBounds` × `getNodeWorldMatrix` 后合并；**教训**：旧写法拿「整把枪的合并包围盒」去乘每个子网格的节点矩阵，对多节点、节点带非单位变换的 GLB 会放大 20%~50%——Kar98k 2.45×1.21×0.26 → 真实 2.00×0.33×0.12，导致归一化缩放偏小、锚点偏移）得到 `bmin/bmax`，取最长轴按 `modelLength` 归一化 `scale`，构造 `align = angleAxis(radians(modelYawDeg), Y)` 把枪口转到 +Z；再取 `centerModel = (bmin+bmax)*0.5`、`centerModel = (bmin+bmax)*0.5` 作为**握持锚点**（枪体以包围盒中心对齐手位），`muzzleLocal = (muzzleModel - centerModel) * scale` 为模型空间的枪口偏移、`muzzleAim = align * muzzleLocal` 为对齐后的偏移。日志 `[Combat] weapon loaded | i id | nodeBbox=(..) axis=.. scale=.. centerLocal=(..) muzzleLocal=(..)`（6 把枪 muzzleLocal.z 依次 ≈ 0.405 / 0.315 / 0.555 / 0.55 / 0.615 / 0.1，等于各自半长）。
- **枪口方向**：`modelYawDeg = -90` 表示模型里枪口在 +X（Kar98k / Mosin），`+90` 表示在 -X（M1 Garand），`0` 表示枪已沿 Z（Thompson / Tokarev / **MP40**；MP40 长轴为 Z，一开始误填 -90 导致枪横在手上）。
- **握持锚点与姿态**（`Combat::update`）：`WeaponRuntime::centerLocal / muzzleLocal` 是**模型空间（未对齐）**的包围盒中心与枪口偏移，`muzzleAim = align * muzzleLocal` 才是对齐后（右 / 上 / 前）的枪口偏移。锚点挂在玩家胸前的瞄准坐标系而不是手骨骼上：`gunCenterWorld = playerFeet + (0,1.36,0) + aimRightV*(0.225 + handRight*0.5) + aimUpV*(0.035 + handUp*0.5 - 0.075*reloadPose - 0.18*switchPose) + aimFwdV*(0.190 + handForward*0.5 - 0.045*reloadPose)`（`aimRightV = aimQuat*(1,0,0)`），`foreFwd = clamp(muzzleAim.z*0.42, 0.05, 0.22)` 为左手托枪的前护木距离；`gunPos = gunCenterWorld - mat3_cast(gunRot)*centerLocal`，`muzzleWorld = gunCenterWorld + mat3_cast(gunRot)*muzzleLocal`，`gunRot = aimQuat * angleAxis(5°, Y) * align`（换弹再叠 -52° 右 / +14° 上，开火叠 +3.2° pitch 与 `kickSlide` 后移）。**踩过的坑**：曾把 `align` 烘进 `centerLocal` 而 `gunRot` 又乘了一次 `align`，`R*centerLocal` 被转两次，枪体相对锚点偏移 2×包围盒中心 → 表现为「枪漂到身体左侧、横着拿」。
- **双手持枪（两骨解析 IK，`Combat::solvePlayerArms`）**：右臂 `mixamorig:RightArm → RightForeArm → RightHand` 握扳机（`wristR = gunCenterWorld - fwd*triggerBack - up*0.040`，`triggerBack = clamp(foreFwd*0.45, 0.02, 0.14)`），左臂 `LeftArm → LeftForeArm → LeftHand` 托前护木（`wristL = gunCenterWorld + fwd*(foreFwd-0.02) - up*0.055`）；肘部极点 `poleR = right*0.65 - up*0.85 - fwd*0.20`、`poleL = -right*0.35 - up*0.90 + fwd*0.15`（`right = aimQuat*(1,0,0)`）；余弦定理求肘位 + `rotBetween` 最短旋转，把结果转成局部旋转写回 `Model::mutablePosedSkeletonNodes()` 再 `Model::rebuildSkinnedPose()`（并缓存 `aimArmLocal[4]`，敌兵在播放动画后套用同一组手臂局部旋转 + `syncEnemyWeapon` 把枪对齐到手上枪口）。可达性约束：上臂 0.2315 m + 前臂 0.2415 m = 0.473 m、肩高 y≈1.37、肩距 ±0.20 m，所以枪不能太偏右（否则左手够不到、IK 被拉直）。玩家实体额外侧身 22°（`yaw = aimYaw + kPlayerModelYawOffsetDeg(180) + 22°`）。
- **越肩相机**（`applyRuntimeCameraPose`）：`cameraPosition = focus - viewForward*(3.0 - 1.1*aim) + rightAxis*0.46 + (0, 0.34 + 0.06*aim, 0)`（`rightAxis = aimQuat*(1,0,0)`），腰射 3.0 m、右键瞄准 1.9 m。正后方视角下枪沿视线方向被透视缩短显得小（正常；调试时用相机绕 focus 转 150° 到正面核对过双手持枪姿态自然）。
- **手骨骼**：`Soldier.glb` 骨骼命名左右镜像（名为 `LeftHand` 的 node 13 在解剖学右侧），IK 按解剖学左右使用 `mixamorig:RightArm/RightForeArm/RightHand`（35/36/37）与 `LeftArm/LeftForeArm/LeftHand`（24/25/13），修正了早先绑 `LeftHand` 造成的手位偏差。`Model::applyAnimation` 保存 `posedSkeletonNodes`，`Model::mutablePosedSkeletonNodes()` 允许外部改局部旋转后 `rebuildSkinnedPose()`。`handPos` 仍可用于 `syncEnemyWeapon`：`handPos = playerWorld * model->getPosedNodeWorldMatrix(handNode)`。
- **模型朝向**：`Soldier.glb` 正面朝 -Z，而 `aimYaw` 前向是 +Z，所以敌兵实体 `yaw = aimYaw + 180°`（`kEnemyModelYawOffsetDeg = 180`）；`Hero.glb` 正面朝 +Z，玩家实体 `yaw = aimYaw + playerRig.yawOffsetDeg`（hero 为 0）。两者由 `Combat::begin` 读骨架节点名（`pelvis` + `thigh_l` 为 hero，`mixamorig:*` 为 soldier）判定，写入 `Combat::PlayerRig`。
- **亮度**：`Soldier.glb` 贴图偏暗，`loadModelAsset` 返回后把材质 `baseColorFactor` 乘 2.4（只针对该模型），并加了一盏跟随玩家的补光（`fillLightActive`）；近战 / 敌兵共用同一份 `Model`。

### 4.3 修正三（2026-12-23，用户 m36043 反馈）：鼠标捕获 / 手部闪烁 / 第三人称重做

- **按 F8 后鼠标不隐藏**：根因不在 ImGui 后端，而在 `src/Scene/CameraController.cpp:85`、`:108-111` 的 `processPCInput` —— 右键瞄准时它把 `cursorCaptured=true` 并设 `GLFW_CURSOR_DISABLED`，松手（`lookDragging` 变 false）或输入被禁用时又写回 `GLFW_CURSOR_NORMAL`，把运行模式刚设好的捕获冲掉。修法：① `CameraController.h:52` 新增 `bool externalCursorControl = false`，`CameraController.cpp:85/108` 的两处 `glfwSetInputMode` 在外部接管时跳过；② `src/Core/ApplicationRender.cpp:1424-1438` 运行模式（`editorLayer->getState().isRuntime()`）一律 `allowCameraInput = false`；③ `src/Editor/EditorLayerRuntime.cpp:74`（`captureRuntimeMouse`）与 `:475`（每帧兜底）在 `runtimeMouseCaptured && !demo` 时重新断言 `GLFW_CURSOR_DISABLED`，Tab 释放时恢复 `GLFW_CURSOR_NORMAL`。
- **第三人称手部闪烁**：根因是 `Model` 的 3 槽动态顶点缓冲环被「同帧多次重建」覆盖——`updateCharacterAnimation` 在固定步长里多次 `applyAnimation`，随后主通道 / 阴影 / 反射又各自 `bind()` 推进槽位，GPU 读到的蒙皮顶点在帧间来回跳。修法（`src/Scene/Model.cpp:575`、`:947`，`Model.h:407`）：`rebuildSkinnedPose()` 只把蒙皮结果记到 CPU 侧「悬挂姿态」，`bind()` 时本帧第一次才上传到动态顶点缓冲环的下一槽位，同帧后续绑定复用该槽位。
- **第三人称持枪重做**（`Combat.cpp:604-634`，`r.combat.firstPerson=0` 时生效）：锚点改用骨架里右肩骨（`mixamorig:RightArm`）世界位置（取不到时回退 `playerFeet + (0,1.39,0) + aimRightV*0.16 - aimFwdV*0.10`）；枪托比右肩关节略后 0.06 m 压进肩窝 → `gunCenterWorld = shoulderR + aimRightV*(0.030 + hRight*0.5) + aimUpV*(0.020 + hUp*0.5 - 0.075*reloadPose - 0.18*switchPose) + aimFwdV*(halfLen - 0.06 + hFwd*0.5 - 0.045*reloadPose)`（`halfLen = 0.5*modelLength`）；第三人称 `foreFwd = clamp(muzzleAim.z*0.15, 0.03, 0.10)`（左手托在枪腹前段）；身体侧转 38°（右肩后移、左肩前送，左臂可及护木）。
- **越肩机位**（`EditorLayerRuntime.cpp:407-410`）：`cameraPosition = focus - viewForward*(3.0 - 0.7*aim) + rightAxis*(0.46 + 0.16*aim) + (0, 0.34 + 0.08*aim, 0)`（常态 3.0 m、瞄准 2.3 m）。
- **验证**：`.tmp/tps_after.png`（右键瞄准实测：角色在画面左侧、右肩前伸枪口指向准星、无手部闪烁）、`.tmp/final_tps.png`、`.tmp/final_fp.png`（第一人称无回归）、`.tmp/flicker_w*.png`（修正三落盘后连拍 3 帧核查手臂无跳变）。

### 4.4 修正四（2026-12-23，用户 m36855 反馈「动作不够自然，瞄准时的动作也不对」）：动作层 + 铁瞄 + 骨骼左右纠正

- **程序化持枪动作层**（`src/Gameplay/Combat.cpp::update` 姿态段，不依赖额外美术资源）：
  - 步伐摆动：`bobPhase` 频率 `6+3.4*min(speed01,1.4)`（`speed01 = planarSpeed/3.2`），横向 `sin(φ)*0.0065`、竖直 `sin(2φ)*0.008*bobAmp`、横滚 `sin(φ)*0.018`、俯仰 `sin(2φ+0.7)*0.010`；`bobAmp = speed01*grounded*(FP?1:0.5)*(1-0.8*aimBlend)`。
  - 落地下沉：脚底竖直速度被地面截住时 `landDipVel -= clamp(-prevFeetVy*0.085, 0.22, 0.80)`，弹簧 `k=130 c=16` 回正；`camDipMetres = cameraBob*(FP?0.85:0.50)` 由 `applyRuntimeCameraPose` 加到相机 y。
  - 呼吸摆动：`swayAtten=(FP?1:1.25)*(1-0.72*aimBlend)`，`swayR/swayU/swayYaw/swayPitch/swayRoll` 随 `poseTime` 正弦叠加。
  - 转头滞后：视角角速度驱动的一阶滞后，`lagK=(FP?0.026:0.040)*(1-0.75*aimBlend)`，上限 `mix(±0.065,±0.030,aimBlend)`（yaw）/ `mix(±0.050,±0.020,aimBlend)`（pitch）rad —— 快速转视角时枪与准星有短暂迟滞（瞄准时收敛）。
  - 后坐 / 拉栓：`kSpecs` 每行新增 `adsFovScale`（Thompson 0.80 / MP40 0.82 / Kar98k 0.60 / Garand 0.62 / Mosin 0.50 / Tokarev 0.88）与 `boltCycle`（Kar98k、Mosin）；开火 `kickSlide` 让枪口上抬 `-3.6°*kickSlide*(FP?1:1.25)`、枪体后移 0.035 m；`fireHoldTimer=1.15` 保持第三人称就绪姿态；栓动枪 `boltTimer/boltDuration`（`max(0.30, min(cycleSeconds*0.82, 0.95))`）期间枪身微抬 7°、右滚 12°、扳机手移到枪体右上方。
  - 换弹：`reloadPose=sin(tπ)`（枪口上抬 20°、左滚 26°、下移 0.070 m）；`reloadLeave = smoothstep(0.06,0.20,t)*(1-smoothstep(0.64,0.84,t))` 时托前手离开护木去弹匣井 `magTarget = center - right*0.045 - up*0.135 + fwd*triggerBack*0.55`；切枪 `switchPose` 下垂 30°、右滚 10°、下移 0.170 m。
  - 冲刺收枪：第一人称且 `speed01 > 1.18` 且未瞄准时 `sprintBlend→1`（枪口下垂 22°、内收 18°、下移 0.070 m）。
  - 第一人称开镜时 FOV 收放：`applyRuntimeCameraPose` 写 `scene->setCameraFovDegrees(runtimeSavedCameraFovDegrees * combat->cameraFovScale())`（`cameraFovScale() = 1 - (1-adsFovScale)*aimBlend*fovBlend` 之类，见 `Combat.cpp`）。
- **第一人称铁瞄（右键 ADS）**：枪体顶面（机械瞄具最高点）抬到视轴下方 4 mm、横向归零：`adsR=0`、`adsU = -(halfAim.y + 0.004)`、`adsF = 0.15 + halfAim.z*0.22`（`halfAim` = 对齐后包围盒经 `|R|*ext` 旋转到瞄准空间）；`.tmp/fp11_ads.png` 前准星柱落在十字准星正下方，无手部遮挡。
- **腰射锚点收近**：`fpX = mix(0.115, 0.110, fpReachK)`、`fpZ = mix(0.085, 0.095, fpReachK)`（原 0.140 / 0.210）。依据：两肩在相机侧后方 ~0.28 m、`Soldier.glb` 臂长 0.473 m，枪体中心放到 0.23 m 时左臂才留有余量（原参数左臂 100% 拉直）。
- **可达性回收**：每次解 IK 前取肩关节蒙皮后世界位置（`playerArmRoots` = `mixamorig:LeftArm` / `mixamorig:RightArm`），4 轮 `excess = max(|wR-SR|-armReachR, |wL-SL|-armReachL)`，超长则把枪体中心与两手腕一起沿 `poseFwd` 回拉 `min(excess, 0.12)`；`armReach = 0.92*(l1+l2)` 由 IK 首次解算回写。`r.combat.debugPose=1` 打印的 `errR/errL` 实测 ~1e-5 m（双手确实握在枪上）。
- **骨骼左右纠正**：`Soldier.glb` 的 `mixamorig:Right*` 链（35/36/37）在解剖学**左**侧、`Left*` 链（11/12/13）在解剖学**右**侧 → 扳机手（右手）用 `kGun* = Left*`，托前手（左手）用 `kSupport* = Right*`；敌兵复用同一份缓存（`aimArmNodes / aimArmLocal`）。
- **手骨朝向**：`Model.h` 新增 `restSkeletonNodes()`；`solveArm(..., handDirWorld)` 把手骨局部旋转设为 `inverse(foNew) * rotBetween(foDir, handDirWorld) * foNew * restNodes[handNode].rotation`（扳机手 `normalize(fwd + up*0.20)`、托前手 `normalize(fwd - up*0.10)`）——否则闲置 / 奔跑片段里的手骨旋转让手套「张开成爪」戳到镜头前（`.tmp/fp10_ads.png`）。
- **第三人称**：身体侧转 38°（瞄准 +8°）；锚点取扳机肩（解剖学右肩）位置，就绪 `ship = (0.030+hRight*0.5, 0.020+hUp*0.5, halfLen-0.06+hFwd*0.5)`、低姿 `low = (0.085, -0.150+hUp*0.5, halfLen*0.60)` 按 `readyBlend` 混合（瞄准或开火后 1.15 s 内举枪）；越肩机位 `cameraPosition = focus - viewForward*(3.0-0.7*aim) + rightAxis*(0.58+0.14*aim) + (0, 0.40+0.10*aim, 0)`。
- **验证**：`.tmp/fp11_hip.png`、`.tmp/fp11_ads.png`、`.tmp/w_sheet_fp.png`（Tokarev / Mosin 腰射 + 铁瞄）、`.tmp/combat_fp_final.png`（demo 开火）、`.tmp/combat_tp_final.png`（越肩回归）；`TinyEngine.exe --selftest 30` 与 `TinyEditor.exe --scene Resources/Scenes/test.scene.json --selftest 30 --hidden` 均 exit 0（`[Validation] errors=0 warnings=0`）。

### 4.5 修正五（2026-12-23，用户 m37194 反馈）：V 切换第一 / 第三人称 + 人物材质关闭镜面反射

- **V 键切换视角**：运行模式（枪战开启）按 `V` 在 CF 式第一人称与第三人称越肩之间即时切换（`EditorLayerRuntime.cpp::updateRuntimeMode`，`!demo && !io.WantTextInput` 时生效；调新增的 `Combat::setFirstPerson(bool)` 写 `firstPersonFlag`）。切换只改这个标志：相机（`applyRuntimeCameraPose` 的 `combat->firstPerson()` 分支）与持枪锚点（`Combat::update` 的 FP / TP 分支）下一帧各自生效，没有过渡动画；`r.combat.firstPerson` 仍决定进入运行模式时的初始视角。HUD 提示与进入提示都加了「V 切换视角」。
- **人物关闭镜面反射（低精度模型哑光）**：
  - 数据链路：`Material` 新增 `float specularFactor{1.0f}`（`src/Core/Material.h`）→ `DescriptorManager::updateMaterialFactors(..., float shaderFlags = 0.0f, float specularFactor = 1.0f)` 写入 `MaterialFactorRecord::metalRough.w`（`src/Core/DescriptorManager.cpp:821`，原本空闲的通道）→ `allocateMaterialSet(const Material&)` 与 `Commands.cpp`（撤销 / 重做材质）都透传 `material.specularFactor`。
  - `Combat::begin` 的 Soldier 提亮块（`src/Gameplay/Combat.cpp`）对 `matSys.findMaterialsContaining("Soldier.glb")` 的 2 个材质置 `specularFactor = 0.0f`（玩家与敌兵共用该材质；武器 GLB 材质不动）。
  - G-Buffer：`shaders/mrt.frag` 的 `outPBR = vec4(metallic, roughness, specularFactor < 0.5 ? 1.0 : 0.0, 1.0)` —— **pbr.b 作为哑光标志**（1 = 关闭镜面；0 = 正常 PBR；其余 pbr 写者原本就写 0.0：地形 `:829`、占位 `:842`、meshlet / rock / vegetation / 天空等）。
  - 光照：`shaders/lighting.frag` 新增文件级 `float gSpecularScale = 1.0`，`main` 里 `gSpecularScale = 1.0 - clamp(pbr.b, 0.0, 1.0)`、哑光时 `metallic = 0.0`；`CalcLightBRDF` 中 `F = fresnelSchlick(...) * gSpecularScale`、`specular = (numerator / denominator) * gSpecularScale`（F0 为 0 时 Fresnel 仍有 `(1-cos)^5` 边缘项，必须显式乘系数），IBL 侧 `F0`、`F_ambient`、`specularIBL` 同乘。结果：哑光材质只剩漫反射（直接光 + irradiance 漫射），掠射角不再有白边 / 塑料高光，kD 保留完整（金属度清零）。
  - 验证：A/B 对比（临时 `r.combat.debugSpec` 开关，已删）——同帧同机位角色区域平均亮度 42.4（哑光）vs 44.0（开镜面）、角色区像素差均值 4.64（同期草地风摆噪声 2.01），确认生效且只作用于人物；`.tmp/final5_tp.png`（越肩 + 哑光人物）、`.tmp/final5_fp.png`（第一人称无回归）。

### 4.6 修正六（2026-12-23，用户 m37432 反馈「走路和发射的时候有点卡顿，而且枪不应该扛在肩膀上，我去 GitHub 上找了一些开源的」）：渲染帧动画重采样 + 第一人称 viewmodel 手臂

- **走路 / 开火卡顿（手臂抖动）**：根因是 `Scene::updateCharacterController` 以固定步长多次 `Model::applyAnimation`，渲染帧率高于 / 低于固定步时一帧内可能跑 0 或 2 次，CPU 蒙皮顶点在相邻渲染帧间来回跳（渲染插值不覆盖蒙皮顶点）。修法：`Combat::update` 用成员 `renderAnimTime` 逐渲染帧跟随角色当前片段（`renderAnim->time` 对齐、按 `playbackSpeed*dt` 推进、循环取模），再 `pm.applyAnimation(renderAnim->currentClip, renderAnimTime)` 重采样一次——第三人称与敌兵的手臂 IK 因此始终对应本渲染帧的骨架。
- **第一人称 viewmodel 手臂**（`Resources/Models/Character/arms_wrad.glb`，GitHub 开源 wrad HL1 风格手臂，CC0；872 顶点、50 关节、1 张手部贴图、无动画）：`Combat::begin` 用 `scene.createModelEntity("Combat View Arms", viewArmsModel, ...)` 建独立视图模型实体（`viewArmsScale = 0.095`），每帧 `Combat::solveViewModelArms(poseQuat, cameraPos, wristR, wristL, gunFwd, gunUp)`：两臂侧身 28°（`yawQ = angleAxis(28°, Y)`）、右肩根落到相机系 `(0.205, -0.215, -0.030)`（`originView = rightShoulderTarget - yawQ*(bicepLocal*scale)`，`tf->setTranslation(cameraPos + poseQuat*originView)`、`tf->setOrientation(poseQuat*yawQ)`）；再用两骨解析 IK 把 `wrist.r / wrist.l` 钉到枪的扳机手 / 托前手目标（`bicep.r/l → forearm.r/l → wrist.r/l → socket.r/l`，肘极点 `poleR = right*0.55 - up*0.90 - fwd*0.30`、`poleL` 镜像），手骨按 `socket - wrist` 轴对齐，结果写回 `model.mutablePosedSkeletonNodes()` + `rebuildSkinnedPose()`。第一人称时 `viewArmsFP = firstPersonFlag && viewArmsModel && viewArmsEntity != entt::null` → 跳过 `solvePlayerArms` 与可达性回收，`Soldier.glb` 的手臂不再出现在第一人称画面。
- **无动画蒙皮模型的姿态缓冲**：`Model::initializeSkinning`（`src/Scene/Model.cpp`）原先只在 `applyAnimation` 里给 `posedSkeletonNodes` 赋值，无动画 clip 的 viewmodel 读 `mutablePosedSkeletonNodes()` 越界访问崩溃（0xC0000005）→ 在 `bindSkeletonNodes = builder.skeleton;` 后补 `posedSkeletonNodes = bindSkeletonNodes;`，并在 `solveViewModelArms` 入口保护 `mutablePosedSkeletonNodes().size() != restSkeletonNodes().size()` 返回 false。
- **第一人称枪位前推**：`fpX = mix(0.120, 0.115, fpReachK)`、`fpY = mix(-0.135, -0.175, fpReachK)`、`fpZ = mix(0.135, 0.150, fpReachK)`（原 0.115/0.110、-0.125/-0.170、0.085/0.095）——枪体前推 4~5 cm，前臂从画面下缘入镜、枪不再顶满右下角，同时仍远离近裁剪面。
- **第三人称胸前持枪（取消「扛在肩上」）**：锚点仍是右肩骨世界位置（侧身 38° 不变），但姿态从单点「就绪 / 低姿」改为三点混合：就绪 `hold = (0.020 + hRight*0.5, -0.105 + hUp*0.5, halfLen - 0.02 + hFwd*0.5)`（枪托抵在右肩前下方、枪体横在胸口中部偏右）、瞄准 `aim = (0.030 + hRight*0.5, 0.015 + hUp*0.5, halfLen - 0.06 + hFwd*0.5)`（贴腮高度）、低姿 `low = (0.030, -0.195 + hUp*0.5, halfLen*0.60)`；`readyBlend`（瞄准或开火后 1.15 s 内上升 11/s、否则回落 5/s）在 `low ↔ hold` 间混合，再按 `aimBlend` 混到 `aim`；低姿时枪口下垂 40°、内转 22°、右滚 12°（`holdU` 比旧版低约 12 cm，不再贴肩 / 耳高度）。
- **验证**：`.tmp/vm_hip2.png`（Thompson 腰射：枪身右下指向准星、左前臂自下缘入画托枪）、`.tmp/vm_ads2.png`（铁瞄居中 + 枪口焰 + 爆头 +150）、`.tmp/vm_w2.png`（Kar98k 长枪自右下伸向中心、左手托护木）、`.tmp/vms_sheet.png`（MP40 / M1 Garand / Mosin-Nagant / Tokarev 四联）、`.tmp/vms_tp.png`（`r.combat.firstPerson=0;r.combat.demo=1` 第三人称胸前持枪 + 开火无回归）；`TinyEngine.exe --scene Resources/Scenes/test.scene.json --selftest 30` 与 `TinyEditor.exe --scene Resources/Scenes/test.scene.json --hidden --selftest 30` 均 exit 0（`[Validation] errors=0 warnings=0`）。

### 4.7 修正七（移动时人物绕竖轴旋转抖动，用户 m37897）

- **现象**：第三人称下角色一边移动一边面向准星时，人物朝向绕竖轴来回摆动（截图看不出来，只在连续移动时可见）；站立不动时不抖。
- **根因一（两套朝向写者）**：固定步 `Scene::updateCharacterController`（`src/Scene/SceneCharacter.cpp:417`）在移动时把实体欧拉角写成移动方向，同一渲染帧稍后 `Combat::update`（`src/Gameplay/Combat.cpp:732`）又把欧拉角写成瞄准方向 + 侧身（第三人称 38°+8°·aimBlend，第一人称 40°+22°·fpReachK），两者相差约 180°+；站立时移动方向为零、控制器不写欧拉角，所以不抖。
- **根因二（同 tick 二次刷新覆盖 `previousMatrix`）**：`updateNodeRecursive`（`src/Scene/SceneInternal.h:277`）每次刷新都把 `previousMatrix` 覆盖成「上次刷新」的矩阵；固定步刷新后再由 `refreshTransformsAndVisibility()` 做同 tick 第二次刷新时，`previousMatrix` 变成「本 tick 固定步的移动朝向位姿」，渲染端 `RenderInterpolation`（`src/Scene/RenderInterpolation.cpp:47`）在 (移动朝向, 瞄准朝向) 之间 `slerp` → 每帧绕竖轴摆动；同时位移插值也被抹掉（相机焦点跟着按固定步跳）。
- **修复**：① `CharacterControllerComponent` 新增 `bool faceMovementDirection = true`（`src/Scene/Components.h`），`SceneCharacter.cpp` 仅在它为 true 时按移动方向写欧拉角；`Combat::begin` 对玩家置 false、`Combat::end` 恢复 true——枪战期间朝向完全由 `Combat::update` 决定。② `updateNodeRecursive` 改为：首次生效 `previousMatrix = world`；`changedTick != tick`（新 tick 首次刷新）才 `previousMatrix = matrix`；同 tick 二次刷新保留上一 tick 的 `previousMatrix`，插值从上一 tick 直接过渡到最新位姿（位移 + 朝向都平滑）。
- **自测**：`src/Scene/SceneSelfTest.cpp` 追加「同 tick 二次刷新」断言：`stepSimulation`（yaw 0.30）后同 tick `setEuler(1.10)` + `refreshTransformsAndVisibility()`，要求 `changedTick == simulationTick` 且 `previousMatrix` yaw ≈ 0.30、`matrix` yaw ≈ 1.10。
- **验证**：`.tmp/jit_fp.png`（第一人称开火 + 爆头 +150，无回归）、`.tmp/jit_tp.png`（第三人称越肩 + 击杀 +100，角色正面朝向准星）；双自检 exit 0（`[RenderGraph] executed=31 / 34`、`[Validation] errors=0 warnings=0`）。
- **副作用说明**：枪战期间玩家朝向恒为瞄准方向（横移时没有侧步动画）；退出枪战 / 非枪战玩法仍按移动方向转身。

### 4.8 修正八（第三人称手臂不跟人走 + 移动 / 转视角时枪抖动，用户 m38003）

- **现象**：① 按 `V` 切到第三人称后，角色右前方留着一双「漂浮的手臂」（不跟角色移动）；② 第一 / 第三人称下，移动、上下 / 左右转动视角时手里的枪会相对人物 / 准星抖动。
- **根因一（viewmodel 手臂实体无条件创建）**：`Combat::begin`（`src/Gameplay/Combat.cpp`）先前无条件创建 `viewArmsEntity`（`arms_wrad.glb`），而 `solveViewModelArms` 只在 `viewArmsFP` 为真（第一人称且手臂模型存在）时按相机系摆位；切到第三人称后没有任何路径销毁它，实体就停在最后一次第一人称相机系的世界位置。
- **根因二（渲染帧驱动实体被模拟插值滞后）**：修正七放开了「同 tick 二次刷新保留 `previousMatrix`」，于是所有由 `Combat::update` **每渲染帧**重写局部变换的实体都开始被 `interpolateTransform(previousMatrix, matrix, alpha)` 渲染——玩家手里武器（按 IK 手骨最新姿态摆放）、viewmodel 手臂、敌兵与敌兵枪。它们的模拟 `previousMatrix` 落后约 1 个固定步、`alpha` 又在 0..1 间摆动，于是相对相机 / 蒙皮手骨「慢半拍」→ 移动与转视角时抖动。
- **修复**：
  - ① `WorldTransformComponent`（`src/Scene/Components.h`）新增 `bool renderDriven = false;`；`shouldInterpolateTransform`（`src/Scene/RenderInterpolation.cpp`）在 `renderDriven` 时直接 `return false`（渲染直接用最新世界矩阵，不插值）；`Scene::setRenderDriven(entt::entity, bool)`（`src/Scene/Scene.h` / `src/Scene/Scene.cpp`）负责设置。
  - ② `Combat`：`begin()` 不再创建 viewmodel 手臂；`update()` 里第一人称（`firstPersonFlag`）时按需创建 `Combat View Arms` 并标 `setRenderDriven(true)`，切到第三人称立即销毁并置空（按 `V` 在两种视角间来回切都正确）。手持武器（`equipWeapon`）、敌兵（`spawnEnemy`）与敌兵枪创建后同样标 `setRenderDriven(true)`。
  - ③ `renderInterpolationSelfTest` 新增断言：`renderDriven=true` 的实体即使本 tick 改过也不插值（`cases=10 … render-driven=ok`）。
- **验证**：`.tmp/vm8_fp.png`（第一人称 demo 开火 + 爆头 +150，viewmodel 双臂仍在）、`.tmp/vm8_tp.png`（`r.combat.firstPerson=0;r.combat.demo=1` 第三人称开火命中，无漂浮手臂）、`.tmp/vm8_tp_idle.png`（`r.combat.firstPerson=0` 第三人称站立：角色双手胸前持 Thompson 面向准星，无漂浮手臂）；双自检 exit 0（`executed=31 / 34`、`[Validation] errors=0 warnings=0`）。

### 4.9 修正九（枪相对手抖动，用户 m38132）

- **现象**：第一人称能看到枪相对手在抖；第三人称能看到枪抖动而人不抖动。
- **根因一（无 tick 的渲染帧漏刷世界矩阵）**：运行模式里 `EditorLayerRuntime.cpp` 原先只在 `state.transformRefreshPending` 为真（固定步推进了模拟）时调用 `scene->refreshTransformsAndVisibility()`；而 `Combat::update` 用渲染帧 dt 改写武器 / 手臂 / 敌兵局部变换并推进动画。渲染帧率高于 60 Hz 时，没有 tick 的那一帧世界矩阵不刷新，枪与手停在上一帧、有 tick 的帧再追上 → 枪 / 手抖。第三人称里角色本体按插值矩阵绘制、枪是 `renderDriven` 不插值，于是看起来「人不抖枪抖」。
- **根因二（第三人称基准与画出来的朝向不同步）**：枪 / 双手的基准用原始 `aimYaw`，而角色本体画的是 `slerp(previousRotation, currentRotation, alpha)` 的插值朝向；转身时枪与手相对身体错开半个 tick。
- **根因三（手腕目标不跟随枪身动作层旋转）**：双手腕部落点钉在姿态空间（`poseFwd / poseUp`），枪体却随动作层（后坐 `-3.6°·kickSlide`、步伐横滚、呼吸 / 换弹 / 拉栓 / 切枪 / 冲刺）绕握点自转：后坐 3.6° × 0.12 m 杠杆 ≈ 8 mm，枪在手心里转、手不动。
- **修复**：
  - ① `src/Editor/EditorLayerRuntime.cpp`：`if (state.transformRefreshPending || combat != nullptr) scene->refreshTransformsAndVisibility();`——枪战每渲染帧都刷新（`Combat::update` 改写的实体同样标 dirty；同 tick 二次刷新保留 `previousMatrix`，见 4.7）。
  - ② `Combat::playerRenderWorldMatrix(Scene&, entt::entity)`（`src/Gameplay/Combat.cpp`）：返回玩家「这一帧被画出来的」世界矩阵——`current` = 实体局部变换，`previousMatrix` 有效且 `scene::shouldInterpolateTransform(*wt, alpha, scene.simulationTick())` 为真时 `scene::interpolateTransform(wt->previousMatrix, current, alpha)`，与 `ApplicationRender.cpp` / `SceneGpuBatch` / `GeometrySystem` 的渲染插值同源。第三人称 `poseQuat` 改用 `renderedYaw = atan2(m[2][0], m[0][0])`（插值后的朝向）反推 `aimYawRender = renderedYaw - radians(kPlayerModelYawOffsetDeg + bodyBladeDeg)`；`playerArmRoots` / `solvePlayerArms` 的肩根 `entityWorld`、右肩兜底、调试打印全部改用该矩阵。
  - ③ `swayDelta = gunRot * inverse(poseQuat * gunDef.align)`、`swayM = mat3_cast(swayDelta)`：手腕 / 换弹弹匣井 / 拉栓目标都写成 `gunCenterWorld + swayM * (...)`，握点跟着枪身动作层一起转、手相对枪不再滑移。
  - ④ 手掌朝向改用枪身实际朝向：枪管方向 `gunFwdWorld = normalize(mat3_cast(gunRot) * normalize(muzzleLocal - centerLocal))`、`gunUpWorld = mat3_cast(gunRot) * kUp`（`gunRot * kForward` 不是枪管方向——`align` 把枪管转到了 pose 空间前方，`kForward` 只是模型 Z 轴；用错会让托前手向外撇约 90°），`solvePlayerArms` / `solveViewModelArms` 的手掌方向 `normalize(gunFwdWorld ± gunUpWorld·0.2 / 0.1)` 由此得到。
- **验证**：`.tmp/p9d_fp.png`（第一人称 demo 开火：枪 / 托前手在右下正常握持，击杀 +100）、`.tmp/p9d_tp.png`（`r.combat.firstPerson=0` 越肩：角色持枪命中爆头 +150）；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

### 4.10 修正十（冲刺时枪械轻微滑移抖动，用户 m38330）

- **现象**：按住 Shift 快跑时枪相对手仍有轻微滑移 / 抖动（走路、站立、瞄准都正常）。
- **根因（水平速度按 tick 位置采样 → 冲刺阈值来回跳）**：`Combat::update` 用 `playerFeet = playerTransform->getTranslation()` 的逐渲染帧差分算 `rawSpeed`。固定 60 Hz tick 里角色位移按 tick 跳：冲刺 8.1 m/s 每 tick 走 0.135 m，两次 tick 之间渲染帧的位移是 0 → `rawSpeed` 在 0 与 8.1 m/s 之间交替；9 Hz 平滑后 `planarSpeed` 在 3.72~4.38 m/s 之间摆动，`speed01 = planarSpeed / 3.2` 在 1.16~1.37 之间来回跨过冲刺阈值 1.18 → `wantSprint` / `sprintBlend` 逐帧在 0/1 之间跳。枪身随 `sprintBlend` 下移 0.07 m、前移 0.03 m、下垂 22°、内收 18°，步伐 bob 幅度 `bobAmp = speed01·…` 也跟着变 → 「按 Shift 快跑时枪在滑移抖动」。步行 3.3 m/s 远离阈值（speed01≈1.03）所以走路不抖；第三人称 `sprintBlend` 恒 0 所以只有第一人称出现。
- **修复**（`src/Gameplay/Combat.cpp` / `src/Gameplay/Combat.h`）：
  - 水平速度改按「画出来的」脚底位置采样：`renderedFeet = glm::vec3(playerRenderWorldMatrix(scene, player)[3])`（与相机 `applyRuntimeCameraPose` 同一套插值），`feetDelta = renderedFeet - lastFeetPos` → 每帧位移恒为 `v·dt`，`planarSpeed` 单调收敛到 8.1 m/s。
  - 落地下沉的竖直判定仍用 tick 位置差分：新增 `lastTickFeetPos`，`tickDelta = playerFeet - lastTickFeetPos`、`rawVy = tickDelta.y / sdt`，`begin()` 里同步重置。
  - 冲刺阈值加迟滞：`sprintWanted` 在 `speed01 > 1.18` 置位、`speed01 < 1.10` 复位（步行 3.3 m/s = 1.03 明确低于退出阈值），即使速度采样有残余噪声也不会在阈值上来回跳。
- **验证**：临时环境变量钩子 `TINY_DEMO_SPRINT`（验完已删除）让运行模式自动向前冲刺，逐帧打印 `[SprintDbg]`——修复后 `raw=8.09~8.10` 恒定、`s01=1.5`、`want=1` 全程稳定、`sprintBlend` 0.90 → 1.0 单调收敛不再抖动；`.tmp/sprint1_fp.png` 为冲刺收枪姿态（枪口下垂内收）。回归：`.tmp/p10_fp.png`（第一人称 demo 开火，击杀 +100）、`.tmp/p10_tp.png`（第三人称 demo，击杀 +100）；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

### 4.11 修正十一（铁瞄被近裁剪面剔除 + 准星与铁瞄不一致，用户 m38431）

- **现象**：右键瞄准时机械瞄具被裁掉看不见；屏幕准星与枪的照门 / 准星对不上。
- **根因一（近裁剪面）**：第一人称 ADS 把照门贴到眼前 0.15 m，原 0.1 m 近裁面会把照门 / 准星切掉。修复：运行模式第一人称近裁面降到 0.03 m（`src/Render/ApplicationRender.cpp`、`src/Editor/EditorLayerRuntime.cpp`）。
- **根因二（瞄具定位自动估计不可靠）**：6 把枪 GLB 的照门 / 准星相对包围盒中心各不相同（多数整枪偏向一侧，枪管中心不在 x=0），旧的「沿 |x| ≤ 4 mm 中线取前后两段最高点」会把觇孔环顶 / 护耳 / 枪机当成准星。修复：`src/Gameplay/Combat.cpp:508-515` 新增 `static const SightCalibration kSightTable[]`，按 `s.id` 查表给出瞄准空间 `rear`（贴眼点：觇孔环孔中心或缺口底）与 `front`（准星尖端），查不到才退回自动估计。
- **对准公式（`src/Gameplay/Combat.cpp:566-580`、`:992-1019`）**：`sightVec = front - rear`、`adsPitch = atan(sightVec.y, max(sightVec.z, 1e-3))`、`adsCorr = angleAxis(adsPitch, kRight)`、`eyeDist = mix(0.22, 0.15, clamp((muzzleAim.z - 0.10) / 0.30, 0, 1))`（长枪 0.15 m、手枪 0.22 m）、`adsLocal = (0,0,eyeDist) - adsCorr * rear`；第一人称 `aimRot = slerp(I, adsCorr, aimBlend) * aimRot`，`adsPos = cameraPos + poseQuat * adsLocal`；后坐旋转乘 `1 - 0.65*aimBlend`（瞄准时只留 35%）。日志：`[Combat] ironsights | i id table rear=(…) front=(…) pitchDeg=… eye=… adsLocal=(…)`。
- **初版标定表**：thompson `(0.0044,0.1302,-0.1408)/(0.0044,0.1268,0.3952)`；mp40 `(-0.0028,0.0964,0.0089)/(-0.0028,0.1062,0.2947)`；kar98k `(0.0106,0.0845,0.1115)/(0.0106,0.0773,0.5315)`；m1garand `(0.0120,0.0891,-0.1914)/(0.0120,0.0885,0.5100)`；mosin `(0.0187,0.0716,-0.2296)/(0.0188,0.0751,0.5826)`；tokarev `(-0.0007,0.0643,-0.0660)/(-0.0006,0.0606,0.0895)`。
- **验证**：明亮 `Resources/Scenes/main.scene.json`，`-Sets "r.combat.demoAim=1;r.combat.weapon=w"`（稳态瞄准、不开火）第 150 帧 `.tmp/s_w0..5.png` 与中心放大图；`[Combat] ironsights` 六行日志均为 `table`。

### 4.12 修正十二（铁瞄对齐收尾：两处标定修正 + 瞄准时动作层 / 平移摆动衰减，用户 m38431 后续截图）

- **现象**：稳态瞄准时 MP40 前准星几乎看不见、Mosin 照门不在准星上；拉栓 / 换弹 / 切枪时枪被动作层整个抬偏；走动 / 呼吸时整把枪在准星周围漂 ±15~19 px。
- **根因一（标定表两处取错部位，离线扫描 `mosin_nagant_fire2.glb` / `mp40_fire.glb` 顶点云）**：MP40 的 `front` 取了前准星护圈拱顶 `y=0.1062`，柱尖实际在 `y≈0.0995`；Mosin 的 `rear` 取了 `z=-0.2296` 处机匣顶 `y=0.0716`，真正的后照门是 `Rear-Sight.01/.02` 节点（`z≈-0.041`），V 缺底 `y≈0.0778`。修复：`kSightTable` 改 mp40 → `{ -0.0028f, 0.0990f, 0.0089f } / { -0.0028f, 0.0995f, 0.2947f }`（照门点抬到 0.0990，使眼位（0.15 m 后）略高于缺口底、前柱尖正好落在缺口内）、mosin → `{ 0.0188f, 0.0778f, -0.0410f } / { 0.0190f, 0.0751f, 0.5826f }`。
- **根因二（呼吸 / 步伐平移在 0.15 m 枪眼距下被放大）**：第一人称 ADS 的枪锚点就是后照门，`swayR / swayU` 的 ±1~4 mm 平移到 0.15 m 外就是 ±15~19 px 整枪漂移；`bobAmp` 的 `1 - 0.80*aimBlend` 也让移动中瞄准上下晃。修复（`src/Gameplay/Combat.cpp:779`、`:793-795`）：`swayPosAtten = 1 - 0.94*aimBlend` 乘到 `swayR / swayU`；`bobAmp` 瞄准衰减 0.80 → 0.94；旋转项 `swayYawR / swayPitchR / swayRollR` 绕后照门转（只让前准星晃 2~3 px）保留。
- **根因三（动作层在瞄准时把枪打飞）**：`r.combat.demo=1` 持续开火时栓动枪几乎一直处在拉栓动作（+12° 滚转、-7° 俯仰、下沉 5~6 cm），换弹（+20° / -26°）与切枪（-30° / +10°）同理。修复（`src/Gameplay/Combat.cpp:798`、`:939-942`、`:985-987`、`:1005-1013`）：`actAtten = 1 - 0.90*aimBlend`，第一 / 第三人称的换弹 / 切枪 / 拉栓 / 冲刺位移与旋转全部乘 `actAtten`；第一人称 `kickSlide` 前移乘 `1 - 0.50*aimBlend`。
- **验证**：明亮 `main.scene.json` 稳态六枪 `.tmp/u_w0.png … u_w5.png`（中心 180 px 拼图 `.tmp/u_sheet.png`，480×480 放大 `.tmp/u_z1.png` MP40、`.tmp/u_z4.png` Mosin、`.tmp/u_z5.png` Tokarev）：Thompson 圆环照门内柱尖居中、Kar98k V 缺内护圈 + 柱、M1 Garand 环孔 + 柱、Tokarev 缺口 + 柱尖、Mosin V 缺内前准星护圈拱与柱可见；MP40 改表后 `.tmp/v_w1.png` → `.tmp/v_z1.png` 前柱尖落在缺口内；`-Sets "r.combat.demo=1;r.combat.demoAim=1;r.combat.weapon=w"` 拉栓中第 150 帧 `.tmp/w_a4.png`（Mosin）/ `.tmp/w_a2.png`（Kar98k），放大拼图 `.tmp/w_z2.png`：两枪瞄具仍居中 ✓；腰射回归 `.tmp/w_d4.png`（demo 开火：枪在右下、击杀 +100）。

### 4.13 修正十三（鼠标操控枪械手感，用户 m40810）

- **现象**：运行模式下「鼠标的操控枪械的手感不好，很难受」，说不出具体是哪一步。
- **根因一（未开原始鼠标输入）**：`captureRuntimeMouse`（`src/Editor/EditorLayerRuntime.cpp:67-110`）只设 `GLFW_CURSOR_DISABLED`，位移走 GLFW Win32 的 WM_MOUSEMOVE 路径（`3rdParty/glfw/src/win32_window.c:858-897`，用真实光标坐标差累进虚拟光标）：受 Windows「指针速度」与「提高指针精确度」指针加速影响（非线性：快甩加速、慢移发涩）、按整像素量化；真实光标只在 `_glfwPollEventsWin32` 每帧拉回窗口中心一次，快速甩枪 / 低帧率下贴到屏幕边缘的位移被钳掉。ImGui 的 GLFW 后端本身没有额外回中逻辑（`3rdParty/imgui/backends/imgui_impl_glfw.cpp:920-962`）。
- **根因二（整帧丢弃大位移）**：旧视角积分 `|io.MouseDelta.x| > 220 px → 0`（y 同）；但高 DPI 下一次快速甩枪每帧就有几百计数（800 DPI、1 m/s 已约 525 计数/帧，1600 DPI 上千），甩枪那一整帧被丢掉，表现为「甩不过去 / 一卡一卡」。
- **根因三（灵敏度不可调 + 开镜不按视野缩放）**：硬编码 `0.0022 rad/px` ≈ 0.126°/计数（800 DPI 下 9 cm 转 360°），偏飘且无 CVar；`Combat::aimSensitivityScale()`（`src/Gameplay/Combat.cpp:634-645`）只乘武器倍率 0.6~0.7，未乘视野缩放——莫辛 `adsFovScale=0.50`（2× 变焦）开镜后屏幕灵敏度反而是腰射的 `0.6/0.5 = 1.2` 倍。
- **修复**：
  - **原始鼠标输入**：`src/Editor/EditorLayerRuntime.cpp:67-110` 新增 `combatRawMouseByCvar()`（`r.combat.rawMouse`，默认 true）；`captureRuntimeMouse` / `ensureRuntimeMouseCaptured` 按 GLFW 顺序要求**先** `glfwSetInputMode(GLFW_RAW_MOUSE_MOTION, TRUE)` **再** `GLFW_CURSOR_DISABLED`（`_glfwSetCursorModeWin32` 只在 `window->rawMouseMotion` 已为 TRUE 时注册 WM_INPUT），释放时反向；每帧兜底同时纠正 raw 状态。
  - **只在基线帧丢弃位移**：视角积分（`src/Editor/EditorLayerRuntime.cpp:527-557`）删掉 220 px 阈值；新增 `EditorState::runtimeMouseLookLatched`（`src/Editor/EditorState.h:277-280`，进入 / 退出运行模式 `EditorLayerRuntime.cpp:317`、`:368` 复位），只在「刚捕获 / 窗口刚重新获得焦点（`glfwGetWindowAttrib(window, GLFW_FOCUSED)`）」的第一帧建立基线不转视角；失焦、Tab 释放、演示模式同样复位。
  - **灵敏度 CVar**：`r.combat.sensitivity`（float，默认 0.06 度/计数，范围 0.005~1.0；`src/Core/ApplicationCVars.cpp:798-801`），`sensitivity = glm::radians(degreesPerCount) * combat->aimSensitivityScale()`。
  - **瞄准灵敏度随视野缩放**：`Combat::aimSensitivityScale()`（`src/Gameplay/Combat.cpp:634-645`）`zoomScale = firstPersonFlag ? (1 - (1 - ws.adsFovScale) * aimBlend) : (1 - 0.10 * aimBlend)`，返回 `1 - (1 - ws.aimSensitivityScale * zoomScale) * aimBlend` → 六把枪瞄准时屏幕灵敏度统一为腰射的 0.52~0.62 倍（第三人称 0.59~0.63），不再「倍镜越高越飘」。
- **未改**：腰射「转头滞后」（`lagYawLimit = mix(0.065, 0.004, aimBlend)`，第一人称腰射 ±3.7°、16 Hz 一阶弹簧，`src/Gameplay/Combat.cpp:821-833`）是有意的枪身拖尾手感，保留原样。
- **验证**：`cmd /c ".tmp\build-release.bat"` 通过；`TinyEngine.exe --selftest 30 --hidden` exit 0、`TinyEngine.exe --trace-test` PASS（cases=5）、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --selftest 30 --hidden` exit 0，均 `[Validation] errors=0 warnings=0`；`.tmp/m13_a.png`（`-Sets "r.combat.demo=1;r.combat.sensitivity=0.08"` 第 150 帧）、`.tmp/m13_b.png`（`-Sets "r.combat.demoAim=1;r.combat.rawMouse=0"` 第 90 帧）均 `screenshot written`、stderr 0 字节、无未知 CVar / GLFW 报错、`[Runtime] combat=1 model=1 mouseCaptured=1`。手感本身需真机鼠标体验；无头截图窗口不聚焦，latch 只建基线不转视角，画面不受影响。
- **代价**：raw 输入下灵敏度单位是「度 / 鼠标计数」，换 DPI 需自行调 `r.combat.sensitivity`；若运行环境不支持 raw 输入（部分远程桌面 / 虚拟机），`--set r.combat.rawMouse=0` 回退 WM_MOUSEMOVE 像素路径（仍保留无丢帧与视野缩放修正）。

### 4.14 修正十四（第三人称跳跃姿态与物理手感，用户 m40973）

- **现象**：第三人称看人物跳跃「很奇怪，不符合现实情况，连跳会有飘在空中的感觉，不自然」。
- **根因一（模型没有跳跃 clip）**：`Resources/Models/Character/Soldier.glb` 只有 `Idle / Run / TPose / Walk`，没有 `Jump / Jump_Idle / Jump_Land`；`updateCharacterAnimation()`（`src/Scene/SceneInternal.h:509-590`）找不到 clip 时直接 `return` 保持上一 clip，腾空瞬间姿态定格在起跳前的跑姿，落地也没有缓冲动作。
- **根因二（跳跃参数「飘」）**：`CharacterControllerComponent` 默认 `jumpSpeed 6.0`、`gravity 18` → 跳高 1.0 m、滞空 0.67 s 且上升 / 下落对称。
- **根因三（相机竖直锚点直接贴脚底）**：第三人称相机竖直位置直接取脚底高度，起跳 / 落地整幅画面跟着瞬移，人物相对画面反而没有「升起—落下」的位移，连跳时看起来像画面在抖而人飘着。
- **根因四（落地没有身体反馈）**：落地只有第一人称可见的 `landDip` 弹簧，第三人称的骨盆 / 膝盖完全不动，落地是直着身体贴上去。
- **修复**：
  - **不对称重力**：`CharacterSettings` 新增 `fallGravityScale = 1.6f`（`src/Scene/CharacterSimulation.h:39`）；`src/Scene/CharacterSimulation.cpp:52-54` `stepCharacter()` 下落段（`vy < 0`）重力再乘它：`verticalVelocity -= settings.gravity * gravityScale * dt`（上升慢、下落快）。
  - **跳跃默认值改「脆」**：`src/Scene/Components.h` `CharacterControllerComponent` 与 `src/Scene/SceneDescription.h` 统一 `jumpSpeed 6.0 → 5.2`、`gravity 18.0 → 20.0` → 跳高约 0.68 m、上升 0.26 s、下落 0.21 s、滞空约 0.47 s。
  - **缺 clip 回退**：`updateCharacterAnimation()` 找不到目标 clip 时不再直接返回：离地按水平速度回退 Run / Walk / Idle，着地回退 Walk / Idle，`clipLoops = true`，人物保持循环而不是定格。
  - **第三人称腾空 / 落地程序化姿态层**：`src/Gameplay/Combat.h` 新增 `bool applyPlayerAirPose(Model& model, bool grounded, float verticalVelocity, float sdt);` 与 `airBlend / airRise / airFall / landPose` 权重；`src/Gameplay/Combat.cpp:1570-1650` 在 `applyAnimation` 之后往骨骼局部旋转叠加（绕局部 +X 正角 = 腿后摆 / 躯干前倾，负角 = 屈髋）：
    - 上升（`airRise = clamp(vy / 5.2, 0, 1)`）：屈髋 `-48°`（左腿 `×1.12`、右腿 `×0.55` + 右膝 `+16°` 抬膝）、屈膝 `+68°`（左 `×1.05`、右 `×0.70`）、左脚勾脚 `-10°`、右脚 `-4°`、脊柱前倾 `4°`；
    - 下落（`airFall = clamp(-vy / 4.6, 0, 1)`）：屈髋 `-8°`、屈膝 `+14°`、双脚绷脚尖 `+18° / +22°`、脊柱 `3°`；
    - 落地（`landPose = clamp(-landDip / 0.085, 0, 1)`）：屈髋 `-34°`、屈膝 `+70°`、脊柱前倾 `8°`（Spine1 ×0.8、Spine2 ×0.6）、头 `-0.9×` 保持平视；并按大腿 43.35 cm / 小腿 44.29 cm 的骨骼长度把 `Hips` 局部 `translation.z`（父节点 "Character" 局部 +Z = 世界向上）下压 `shortenCm = (大腿 + 小腿) - (大腿·cos θ髋 + 小腿·cos(θ髋 − θ膝))`（蹲下去不悬空）；
    - 权重指数趋近：`airBlend` 上升 24/s、回落 16/s；`airRise / airFall / landPose` 16/s（`landPose` 34/s 跟随落地弹簧）。
  - **落地冲击加大**：`src/Gameplay/Combat.cpp:782-790` `landDipVel -= glm::clamp(-prevFeetVy * 0.16f, 0.30f, 1.15f)`（原 `0.085 / 0.22 / 0.80`）：6 m/s 落地弹簧峰约 4 cm、`landPose` 峰约 0.5（原 2.1 cm / 0.25）。
  - **第三人称相机竖直阻尼**：`src/Editor/EditorState.h` 新增 `runtimeCameraFeetY / runtimeCameraFeetYInit`（注释「相机竖直方向跟的是平滑后的脚底高度，起跳 / 落地时人物在画面里真的升起再落下」）；`src/Editor/EditorLayerRuntime.cpp` `state.runtimeCameraFeetY += (feetY - state.runtimeCameraFeetY) * (1.0f - std::exp(-20.0f * std::min(dt, 0.1f)))`（τ ≈ 1/20 s）。
  - **回归 CVar**：`r.combat.demoJump`（bool，默认 false）：固定 1/60 s 步进（`--screenshot-frame N` 即第 N 个 tick），每 36 tick 在 tick 12 自动起跳并打印 `[Combat] demoJump | tick=N`。
- **验证**：构建通过；`TinyEngine.exe --selftest 30` exit 0、`--trace-test` PASS（cases=5）、`--replay-test` PASS（`characterSimulation … frame-rates=60/144 combined=0x7a58ed6c25d022ae`、`replaySelfTest … match=ok`）、`--tick-test` PASS（`jump-latch=ok`）、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` exit 0，均 `[Validation] errors=0 warnings=0`；实测轨迹（临时 `[Combat] jumpDiag` 日志，已删）：起跳 tick 12 `feetY 1.47994 → 2.11327`（+0.633 m，顶点 tick 26），着地 tick 39，滞空 27 tick = 0.45 s，着地前 `vy ≈ -6.0`，`landPose` 峰值 0.455 @ tick 45（`camDipMetres` 峰 −0.009）；第三人称 `-Sets "r.combat.demoJump=1;r.combat.firstPerson=0"` 截图 `.tmp/j2_26.png`（tick 18 上升抬膝）、`.tmp/j2_29.png`（tick 21）、`.tmp/j2_36.png`（tick 28 顶点）、`.tmp/j2_44.png`（tick 36 下落伸腿绷脚）、`.tmp/j2_47.png`（tick 39 着地）、`.tmp/j2_53.png`（tick 45 落地压膝峰值；拼图 `.tmp/jump_sheet2.png`、`.tmp/jump_sheet3.png`）；最终无诊断构建 `.tmp/jf_45.png / jf_45_z.png`（frame 53 → tick 45 下蹲姿态正确）。
- **代价**：落地后原地静止时着地那一 tick 会因水平位移抖动闪 1 tick 的 `Walk` 再回 `Idle`（接受）；跳跃无输入缓冲（空中按 Space 不排队）；腾空 / 落地是骨旋转叠加，不是手工 K 的动作 clip。

### 4.15 修正十五（主角换成 Hero.glb，2026-12-24，用户 m41427「这个角色模型还是太单调了，能不能给我再找找动作跟丰富，更细腻的模型作为主角，至于 Soldier.glb 就作为小怪敌人吧」）

- **资产选择**：
  - 身体：Quaternius `Superhero_Male_FullBody.gltf`（CC0，14,318 三角、8,483 顶点，7 张 2K 贴图：BaseColor / Normal / Roughness + 眼 / 发；休息姿态 1.81 m，正面朝 +Z，T-pose 沿 X，`_l` 在 +X）。
  - 动作：Quaternius Universal Animation Library 1（`UAL1_Standard.glb`）+ Universal Animation Library 2（`UAL2_Standard.glb`），同一套 65 关节 UE 命名骨架（root / pelvis / spine_01..03 / neck_01 / Head / clavicle / upperarm / lowerarm / hand / fingers / thigh / calf / foot / ball），各 43 个 clip（共 86，按名去重后 67 个），CC0。
  - 离线合并成 `Resources/Models/Character/Hero.glb`（21.3 MB，67 个 clip、65 关节、3 网格、3 材质、7 张 2K 贴图，`Resources/Models/Character/README.md` 记录了来源 / SHA256）：把身体 glTF 的 skin 关节按骨名映射并入 UAL 骨架（骨名一致的直接复用，身体特有的少量辅助骨并入），再把 UAL1/2 的 67 个动画原样写入（不重定向，关节一一对应）；根节点 `Armature` 缩放 1（米），`Hips` 高约 0.98 m，脚底 y ≈ 0。
  - 运行时使用的 clip：`Idle_Loop`（待机）、`Walk_Loop`（走）、`Sprint_Loop`（冲刺）、`Jump_Start` → `Jump_Loop` → `Jump_Land`（起跳 / 滞空 / 落地，长 0.667 / 1.0 / 0.667 s）；其余 61 个（近战 / 攀爬 / 表情 / 舞蹈 / 手枪等）留在资产里供后续扩展。
- **不硬编码骨架名**：`src/Gameplay/Combat.h` 新增 `struct PlayerRig { bool hero; float yawOffsetDeg; const char* gunArm/gunForeArm/gunHand; supportArm/…; hips; thighLead/thighRear; calfLead/calfRear; footLead/footRear; spine0/1/2; head; float thighLen/shinLen; bool hasJumpClips; bool useAirPose; }` 与成员 `PlayerRig playerRig`；`Combat::begin` 读玩家 `CharacterAnimationComponent.model` 的节点：含 `pelvis` + `thigh_l` 判为 hero（`yawOffsetDeg=0`、`upperarm_l/lowerarm_l/hand_l` 扳机手、`upperarm_r/lowerarm_r/hand_r` 托前手（修正十六改正：镜像空间里原先绑反了，见 4.16）、`thigh_l/r`、`calf_l/r`、`foot_l/r`、`spine_01/02/03`、`Head`、腿长取 rest 姿态实测 0.4288 / 0.4588 m），否则 soldier（`mixamorig:*`、`yawOffsetDeg=180`、`thighLen 43.35 / shinLen 44.29` cm）。原 `kPlayerModelYawOffsetDeg` 删除，只留 `kEnemyModelYawOffsetDeg = 180`。
- **玩家 clip 名随模型走**：`Combat::begin` 给玩家的 `CharacterAnimationComponent` 写 `idleClip="Idle_Loop" / walkClip="Walk_Loop" / runClip="Sprint_Loop" / jumpClip="Jump_Start" / jumpIdleClip="Jump_Loop" / jumpLandClip="Jump_Land"`、`runSpeedThreshold`（Hero 4.0，冲刺 4.8 m/s 才播 Sprint；`src/Scene/Components.h:399-400` 新增字段，`src/Scene/SceneInternal.h:542` 由硬编码 `> 5.0f` 改为 `> animation->runSpeedThreshold`）；`hasJumpClips` 为真时 `useAirPose=false`，程序化腾空 / 落地姿态层停用，交给真实 clip。
- **敌兵手臂重定向通用化**：`Combat` 把玩家当帧解出的 6 根手臂骨世界朝向缓存在 `aimArmPose[6]`（姿态空间，`solveArm` 输出），`updateEnemies` 里给每个敌兵按 `wantWorld = normalize(R_y(180°) * aimArmPose[k])`（敌兵实体 yaw 比瞄准方向多 180°，与模型正面朝 -Z 抵消）求 `local = inverse(parentWorld) * wantWorld` 写进 `enemyArmNodes[0..5]`，再 `rebuildSkinnedPose()`；敌兵不再需要自己的手臂 IK 求解。
- **第三人称相机**：`r.combat.firstPerson=0` 时对 `playerRig.yawOffsetDeg` 求渲染朝向（`aimYawRender = renderedYaw - radians(yawOffsetDeg + bodyBladeDeg)`），`bodyBladeDeg`（腰射 38° / 开镜 46°）、后坐、枪口、IK 全部不变。
- **自检适配**：`src/Editor/EditorLayerSelfTest.cpp:2387-2406` 不再假设 clip 叫 `Idle/Walk/Run`，改为按 `CharacterAnimationComponent` 上配置的 `idleClip/walkClip/runClip/…` 去模型里 `findAnimation`，并断言 `currentClip == idleClip && currentClipName == idleClip`（验证「配置 ↔ 资产」一致），PASS 日志打印实际 clip 名。
- **验证**：构建通过；`TinyEngine.exe --selftest 30` exit 0（`[Validation] errors=0 warnings=0`）、`--trace-test` PASS（cases=5）、`--replay-test` PASS、`--tick-test` PASS（jump-latch=ok）、`TinyEditor.exe --scene Resources/Scenes/test.scene.json --editor --selftest 30` exit 0；运行截图：`.tmp/hero_tp.png`（第三人称待机，`[Runtime] clip=Idle_Loop`）、`.tmp/hero_tp2.png`（第三人称 ADS，铁瞄贴脸，`[CombatPose]` errR/errL ≈ 1e-6）、`.tmp/hero_fp.png`（第一人称铁瞄回归）、`.tmp/hero_jump_sheet.png`（`r.combat.demoJump=1`：起跳 / 滞空 `Jump_Loop` 收腿 / 落地 `Jump_Land` 深蹲）、`.tmp/hero_dusk.png`（`test.scene.json` 黄昏，玩家 Hero 第三人称 + 远处敌兵 Soldier）。
- **代价**：Hero.glb 21 MB（比 Soldier.glb 2.2 MB 大 10 倍），首帧加载 / 蒙皮略慢；只有一套男性体型，没有女性 / 换装；GLB 里保留 61 个未用 clip 增加内存占用；敌兵仍是 Soldier.glb（49 骨、4 clip），两套骨架不能互换动画。

### 4.16 修正十六（Hero 第三人称持枪左右手绑反 + 锚点 / 可达性 / 枪管方向，2026-12-24，用户 m41908 反馈「这个人的手有问题，太奇怪了不像人。」）

- **根因**：① Hero.glb 是右手系 glTF 原样导入左手系引擎后镜像渲染——画面右侧（`+poseRight` 侧）是 `_l` 链的肩 / 臂，画面左侧是 `_r` 链；修正十五按骨名把 `_r` 当扳机手，于是画面左手扣扳机、支撑手横跨胸口，而锚点与肘部极点都以 `+poseRight` 的 `_l` 肩为基准，两只手互相矛盾、肘部反折。② Hero 臂长 0.251 + 0.244 → `armReach 0.455 m`，旧低姿 / 就绪锚点下支撑手离肩 0.61 m，旧「任一手够不到就把枪沿 `poseFwd` 后拉」循环把 Thompson 拖到胸前 0.08 m，双手埋进躯干；手腕目标又用瞄准系坐标轴而不是枪身朝向，低姿时手与枪错开约 9 cm。③ `barrelModelDir = normalize(muzzleLocal - centerLocal)` 多减了 `centerLocal`（`muzzleLocal` 已是相对包围盒中心的偏移），枪管方向偏 8°~20°（kar98k 19.7°、tokarev 17.8°）。
- **修复**（`src/Gameplay/Combat.cpp`）：① `PlayerRig`：hero 扳机手 = `upperarm_l / lowerarm_l / hand_l`，托前手 = `upperarm_r / lowerarm_r / hand_r`（敌兵仍 `_r` 扳机手）。② `barrelModelDir = normalize(gunDef.muzzleLocal)`；新增 `gunRightWorld = normalize(cross(gunUpWorld, gunFwdWorld))`，第三人称 `wristR / wristL`、`magTarget`（换弹）、`boltTarget`（拉栓）改按枪身实际朝向偏移，第一人称保持 `swayM` 写法。③ 可达性循环只约束扳机手（沿 `gunFwdWorld` 回收整把枪）；支撑手够不到时只把该手腕夹到臂展球面。④ 锚点以扳机侧肩关节为基准（负 = 朝身体中线）：`lowR -0.020 / lowU -0.115 / lowF halfLen-0.05`、`holdR -0.070 / holdU -0.085 / holdF halfLen-0.02`、`aimR -0.040 / aimU 0.015 / aimF halfLen`；低姿收枪角 40°/−22°/12° → 18°/−10°/6°。
- **验证**：见 §7「修正十六」一行；截图 `.tmp/hp1_hero.png`（修前）、`.tmp/hp2_aim0.png` / `.tmp/hp2_aim4.png`（ADS）、`.tmp/fin_low_c.png`（待机低姿）、`.tmp/hp3_w5_c.png`（手枪双手持）、`.tmp/fin_fp_low.png`（第一人称回归）。

### 4.17 修正十七（第三人称上半身随视线，2026-12-24，用户 m42455 反馈「第三人称人的实现和头部及手握枪的姿势应该向人一样倾向视线正前方，这样才符合人体运动的自然动作，而不是现在这样只有右手向上移动」）

- **根因**：第三人称实体朝向只带偏航（`aimYaw + yawOffsetDeg + bodyBladeDeg`），`aimPitch` 只作用在枪的 `poseQuat` 上——抬头 / 低头时躯干、颈、头不动，只有手臂抬枪；且侧身站姿胸口朝右前 38°（瞄准 46°），头跟着胸口看，视线偏离准星。
- **修复**（`src/Gameplay/Combat.cpp` `applyPlayerUpperAimPose` + `update()` 在 `poseFwd` 之后、`playerArmRoots` 之前调用，`src/Gameplay/Combat.h` 新增 `PlayerRig::neck` 与函数声明）：在动画采样（与 Soldier 专用 `applyPlayerAirPose`）之后，对已摆好的姿态按局部旋转右乘叠加一层「上半身随视线」：
  - 俯仰：`trackK = mix(0.68, 1.0, aimBlend)`；脊柱总量低头 `min(p*0.50, 36°)`、抬头 `max(p*0.38, -22°)`（`p = degrees(aimPitch)`，低头为正），分配 `spine_01 22% / spine_02 36% / spine_03 42%`；`remaining = p*0.95*trackK - spineTotal` 给颈（45%，夹 −34°~42°）与头（55%，夹 −42°~50°）。
  - 偏航回正：`yawComp = -bodyBladeDeg * mix(0.80, 1.0, aimBlend)`（待机抵消 80%、瞄准 100% 的侧身角），颈 45% / 头 55%；绕模型竖直轴：`localYaw = inverse(parentRot) * R_y(θ) * parentRot`，`parentRot` 由 `posedWorldRot(model, I, parent)` 取。
  - 符号约定（Soldier / Hero 一致，见 §4.14 与 `.tmp/hero_spine_ax.py` 实测）：脊柱 / 颈 / 头局部 +X = 角色左侧、+Y 沿骨向上、+Z 朝前；右乘 `angleAxis(+θ, 局部 X)` = 前倾 / 点头。
  - 肩部自动跟随：`playerArmRoots` 读的是改写后的骨架世界位置，胸椎一倾，枪的肩部锚点与肘部极点一起动，IK 仍然把枪口对准准星；重建蒙皮条件改为 `(airPoseApplied || upperAimPoseApplied) && !viewArmsFP`。
- **效果**：`aimBlend=0`（待机 / 低姿）跟随镜头俯仰 68%、`aimBlend=1`（ADS）跟随 95%；`aimPitch = -54°` 待机时脊柱后仰约 −11°、颈 −11°、头 −12°；`+66°` 时脊柱前倾 22°，头随之下俯，后脑勺 / 头顶朝上可见。

### 4.18 修正十八（自由视角 / 角色观察相机，2026-12-24，用户 m42664 反馈「给我添加一个自由视角，让我可以全方位好好观察这个玩家角色的各个动作，以此来做进一步的优化。」）

- **开关**：运行模式按 `C` 开 / 关（`src/Editor/EditorLayerRuntime.cpp` `updateRuntimeMode` → `toggleFreeCamera`），日志 `[Combat] freeCamera | on/off`，HUD 信息面板显示橙色「自由视角 · 鼠标环绕角色 · 滚轮缩放 · C 退出」并隐藏准星 / 换弹条；也可用 CVar 强制开启。
- **相机**（`applyRuntimeCameraPose` 自由视角分支）：绕玩家胸口 `orbitFocus = feetPosition + (0, 1.05, 0)` 轨道环绕，`freeYaw = runtimeYaw + runtimeFreeYawOffset`（0 = 正后方、π = 正对面）、`freePitch = clamp(runtimePitch + runtimeFreePitchOffset, ±85°)`，`cameraPosition = orbitFocus - orbitForward × distance`，Y 下限 `feetPosition.y + 0.15`；焦点取未阻尼的脚底高度（跳跃时角色真离地）；FOV 用 `runtimeSavedCameraFovDegrees` 不收窄，近裁 0.05 m。
- **控制**：鼠标捕获时移动鼠标改环绕偏移（灵敏度 `r.combat.sensitivity`，不乘瞄准缩放）；未捕获时按住中键拖拽改偏移；滚轮缩放 `distance *= exp(-wheel × 0.12)`，夹在 0.5~14 m；自由视角下滚轮不切枪、`V` 禁用，但 WASD 移动 / Space 跳 / 右键瞄准 / 左键开火 / R 换弹 / 1-6 换枪照常（瞄准与朝向仍按玩家自身 `runtimeYaw / aimPitch`）。
- **与战斗解耦**：抽出 `thirdPersonRigPosition(state, combat, feetPosition)`（原第三人称越肩机位公式），自由视角下 Combat 仍收到这个越肩机位作为 `cameraPos`（子弹射线从玩家相机而不是观察机位发出）。
- **视角切换**：从第一人称开启自由视角会暂切第三人称并记 `runtimeFreeRestoreFirstPerson`，关闭时恢复；进入 / 退出运行模式复位自由视角字段；`enterRuntimeMode` 提示加「C 自由视角」；`r.combat.freeCamera=1` 强制开启时同样自动切第三人称。
- **验证**：见 §7 修正十八。

### 4.19 修正十九（第三人称持枪不穿模 + 手部握持 + 头部视线跟随，2026-12-24，用户 m42852 反馈「枪械和人体存在穿模的现象，人物头部没有事先的问题。这两个问题，枪械穿模可以解决，而人的视线可以通过在人头可以合理旋转的范围内偏转头部的脸的朝向来模拟视线。这样在感受上要好的多。」）

- **根因**：枪体锚点 = 包围盒中心摆在肩关节前方「半枪长 + 侧移」，枪托跟着瞄准轴而不是躯干走，低姿 / 侧身时枪托插进右肩胸背；第三人称手腕落点是「枪中心 + 一个固定偏移」，手掌朝向沿用「前臂 → handDir」，手根本没有包住握把 / 护木，看起来像手漂在枪旁边或被机匣 / 弹匣穿过；`applyPlayerUpperAimPose`（4.17）里俯仰只按固定比例（待机 68%、脊柱低头上限 36° / 抬头 −22°），偏航用 `−bodyBladeDeg` 固定值回正，头脸朝向与准星差 10°~20°。
- **枪体握持几何**（`src/Gameplay/Combat.cpp:159+` 匿名命名空间 `struct GunHoldPoint { butt, grip, fore, hasStock }` + `GunHoldPoint gunHoldPoint(int weaponIndex)`）：6 把枪在「瞄准空间」（枪口 +Z、+Y 上、+X 枪右侧，原点 = 包围盒中心）下的实测点——托底点 `butt` / 握把右面点 `grip` / 前托底点 `fore`（`.tmp/gun_geo.py` 对 GLB 顶点切片；数值见决策 260 修正十九）。Tokarev `hasStock=false`。
- **锚点**：有托枪 `gunCenterWorld = pocket − gunAimRot × butt`（枪托底板贴肩窝口袋点）；无托手枪 `gunCenterWorld = palmP − gunAimRot × grip`。口袋点在躯干系（`bodyRight / kUp / bodyFwd`，含侧身角）里按低姿 / 就绪 / 瞄准三档混合：有托 `pocketLow = shoulderR + bodyRight×−0.100 + kUp×−0.020 + bodyFwd×0.080`、`pocketHold = pocketAim = shoulderR + bodyRight×−0.080 + kUp×+0.010 + bodyFwd×0.080`；无托 `palmLow = (−0.140, −0.040, 0.100)`、`palmHold = (−0.100, 0.040, 0.060)`、`palmAim = (−0.100, 0.020, 0.060)`。口袋点 / 低姿旋转由 `.tmp/iksim2.py` 网格搜索确定（6 武器 × 就绪 / 瞄准：最坏手腕到肩 0.432 m < 臂长上限 0.455 m，枪托底板不进入躯干表面）。
- **侧身角**：`bodyBladeDeg = firstPersonFlag ? (40 + 22×fpReachK) : (44 + 18×max(aimBlend, readyBlend))`（低姿 44° → 就绪 / 瞄准 62°，修正十七是 38° / 46°）。
- **低姿枪身旋转**：`lowRotK = 1 − max(readyBlend, aimBlend)`，`aimRot = R(32°·lowRotK, kRight) × R(−26°·lowRotK, kUp) × R(6°·lowRotK, kForward) × aimRot`（枪在腰前斜垂、枪口内收；进入就绪 / 瞄准后衰减为 0）。
- **手部目标**（`src/Gameplay/Combat.h` `struct HandTarget { wrist, rot, curl, trigger, oriented }`，`solvePlayerArms` 改收两个 `HandTarget`）：第三人称 `oriented=true`，手骨朝向按枪身实际朝向构造——扳机手（Hero `hand_l`，局部 +X 掌心法线 / +Y 指尖 / +Z 拇指侧）掌心朝 `−gunRightWorld`、指根顺枪管抬 12°，`handRotR = quat(mat3(pT, fT, pT×fT))`；支撑手（`hand_r`，−X 镜像）掌心朝 `+gunUpWorld` 从下方托护木、指根顺枪管偏右 8°，`handRotL = quat(mat3(−pS, fS, −pS×fS))`；`wrist = gunCenterWorld + gunM × contact − handRot × palmLocal`（`palmR = (0.0304, 0.055, −0.005)`、`palmL = (−0.0304, 0.055, −0.005)`，`contact = grip / fore`）。`solveArm` 在 `target.oriented` 时直接写手骨世界朝向，否则沿用旧「前臂 → handDir」求解；第一人称仍走 viewmodel 手臂。
- **支撑手滑动**：手腕超出 `armReachL × 0.97` 时沿枪轴 `slideDir = gunM × kForward` 往枪托方向滑（解二次方程取近根），下限 `min((grip.z + 0.05) − fore.z, 0)`。
- **换弹 / 拉栓 / 切枪**：换弹时支撑手去弹匣井 `grip + (−0.008, −0.075, +0.055)` 并 `curl × (1 − 0.55×reloadLeave)` 松开；拉栓时扳机手去 `grip + (+0.004, +0.080, +0.090)` 并 `curl × (1 − 0.65×boltPose)`；切枪沿用既有位移层。
- **手指握持**（`solvePlayerArms` 尾部，仅 Hero 骨架）：`index / middle / ring / pinky / thumb` 的 `_01 / _02 / _03` + `_l`（扳机手）/ `_r`（支撑手）后缀，局部 +X 屈曲，三节基础角 `{52,68,36} / {56,74,40} / {58,76,40} / {60,76,38} / {14,15,11}`；扳机手食指 `dose=0.42`、拇指 `0.55`，支撑手四指全握、拇指 `0.55`；`curl` 按 `boltPose / reloadLeave` 衰减，`curl=0` 回到 rest。
- **头部视线**（`applyPlayerUpperAimPose`）：`trackK = mix(0.72, 1.0, aimBlend)`；脊柱总量 `clamp(pitchDeg × 0.45, −18°, +30°) × trackK`（`spine_01 22% / spine_02 36% / spine_03 42%`）；`remaining = pitchDeg × trackK − spineTotal` 给颈（`×0.45`，夹 ±35°）与头（`×0.55`，抬头 ≤25° / 低头 ≤30°）；偏航目标 = 当前头部朝向与「模型正前方沿瞄准水平方向」的差值 `yawComp`（`atan2` 归一化后夹 ±55°），颈 45% / 头 55%，绕模型竖直轴 `localYaw = inverse(parentRot) × R_y × parentRot` 叠加。三段合计低头 95° / 抬头 78°，覆盖 ±85° 俯仰钳制。
- **调试**：`[CombatPose]` 行新增 `rl= bl= sw=` 字段（`r.combat.debugPose=1`，每 30 帧，永久保留）。

### 4.20 修正十九·二（手部握持接触点反解 + 握紧剂量，2026-12-24，用户 m43593 反馈「这个手没有握着枪，应该是右手扣在枪的板机处，左手握紧枪的前把才对……」）

- **根因**：4.19 的手腕落点把「掌心点」直接对到「握把 / 前托的**底面**」点（`contact = grip / fore`），于是手掌心压在枪的下面、四指（中 / 无名 / 小指）在握把下方垂着、拇指悬在扳机护圈上——侧面看就是「手托着枪底」而不是「握住」。接触点应取在**扳机 / 握把右面 / 护木顶面**上，再由掌心偏移反推手腕；另外手指只有一组固定基础角（扳机手 42%~60%、支撑手全握），对 MP40 这类细握把卷过头、对长枪护木卷不够。
- **离线工具**：`.tmp/handframe.py`（Hero 手指静止几何：`hand_l` 指尖 +Y、掌心 +X、拇指 +Z；指根离掌心上移约 0.062 m，三节长 0.045 / 0.032 / 0.022 m）、`.tmp/gt2.py`（把 `.tmp/gun_xs.txt` 的 6 枪顶点切片表与手骨静止几何做 FK，求「接触点 → 掌心点」偏移与卷曲剂量）、`.tmp/grip_tune.py`（多枪并排出图 / 网格 / 放大裁切调参）。
- **扳机手**：`const glm::vec3 fT = glm::normalize(gunFwdWorld - pT * glm::dot(gunFwdWorld, pT));`（去掉旧的「顺枪管抬 12°」）、`pT = -gunRightWorld`、`palmR = (0.0304, 0.090, 0.025)`；`contactR = gunCenterWorld + gunM * holdPoint.triggerContact`、`targetR.wrist = contactR - handRotR * palmR`；食指 `dose = 0.50`（搭在扳机护圈里的扳机上）、中指 / 无名指 / 小指 `dose = 1.0`（全卷包住握把右面 → 绕过前缘）、拇指 `dose = 0.55`（扣住握把左侧）。
- **支撑手**：`pS0 = holdPoint.supportPalmRight ? gunRightWorld : gunUpWorld`、`fS0 = holdPoint.supportPalmRight ? gunFwdWorld : normalize(gunFwdWorld + gunRightWorld * 0.08f)`、`contactL0 = gunCenterWorld + gunM * holdPoint.supportContact`、`palmL = (-0.0304, 0.055, -0.005)`；四指屈曲按枪型标定 `supportCurl`（`HandTarget` 新增字段 `dose`，`targetL.dose = holdPoint.supportCurl`）：Thompson 0.55（宽护木轻握）、M1 Garand 1.05、Mosin 1.15、Kar98k 1.20、MP40 1.30（细握把要卷更多）、Tokarev 0.45（掌心朝右贴握把左侧、指尖从前缘卷回来，`supportPalmRight = true`）。
- **`applyCurl`**：`if (f == 4) dose = 0.55f; else if (target.trigger) dose = (f == 0) ? 0.50f : 1.0f; else dose = target.dose;`，`deg = kFingerDeg[f][j] * dose * amount`（`amount` 仍 clamp 0..1，`dose` 可 >1 以补偿基础角偏小）。
- **`GunHoldPoint`**（`src/Gameplay/Combat.cpp:159+`）新增 `triggerContact / supportContact / supportCurl / supportPalmRight`；表值（瞄准空间：枪口 +Z、+Y 上、+X 枪右侧，原点 = 包围盒中心）：

| 枪 | `triggerContact` | `supportContact` | `supportCurl` | `supportPalmRight` |
|---|---|---|---|---|
| 0 Thompson | (0.030, 0.025, -0.041) | (0.0045, 0.064, 0.190) | 0.55 | false |
| 1 MP40 | (0.017, 0.017, -0.139) | (-0.003, 0.065, 0.190) | 1.30 | false |
| 2 Kar98k | (0.033, -0.003, -0.279) | (0.010, 0.046, 0.300) | 1.20 | false |
| 3 M1 Garand | (0.035, -0.003, -0.269) | (0.012, 0.033, 0.300) | 1.05 | false |
| 4 Mosin | (0.040, -0.005, -0.314) | (0.019, 0.035, 0.300) | 1.15 | false |
| 5 Tokarev | (0.017, 0.005, -0.084) | (-0.014, -0.020, -0.085) | 0.45 | true |

- **未改动**：口袋点 / 枪体锚点 / 低姿旋转 / 侧身角（4.19 保持不变）；支撑手可达性滑动（下限改为 `min((triggerContact.z + 0.050) - supportContact.z, 0)`）；换弹 / 拉栓 / 切枪的 `curl` 衰减；第一人称 viewmodel。

### 4.21 修正十九·三 / ·四（扳机手食指对扳机 + 支撑手「四指成环包护木」，2026-12-24，用户 m44102 反馈「我感觉你的握枪姿势还是不够自然，你看看我在网上找到的握枪的图，学习一下然后优化一下」）

- **根因**：4.20 的扳机手仍上抬 12°、掌心朝 −gunRight，食指够不到实测扳机点；支撑手用「掌心朝上托护木 + 单一剂量卷指」，四指只搭在护木右上侧、不形成环抱，斜视像悬空。
- **扳机手（·三）**：`pT = normalize(-gunRightWorld)`、`fT = normalize(gunFwdWorld - pT * dot(gunFwdWorld, pT))`（去掉 12° 上抬）、`palmR = (0.0304, 0.090, 0.025)`；`triggerContact` 由离线手部骨架模型（`gt2.py`：食指 DIP 落在实测扳机点）重解：Thompson (0.030, 0.025, -0.041)、MP40 (0.017, 0.017, -0.139)、Kar98k (0.033, -0.003, -0.279)、M1 Garand (0.035, -0.003, -0.269)、Mosin (0.040, -0.005, -0.314)、Tokarev (0.017, 0.005, -0.084)。
- **支撑手（·四）**：「指环包住护木管轴」模型——`pS = gunUpWorld`、`fS = normalize(cross(pS, gunFwdWorld))`、`grip = mat3(-pS, fS, -cross(pS, fS)) * mat3_cast(rotBetween(normalize(supportAxis), kForward))`、`wristL = gunCenterWorld + gunM * supportCenter - grip * supportCage`；`GunHoldPoint` 改字段 `supportCenter / supportCage / supportAxis / supportDose / supportThumb`（`supportPalmRight = true` 的 Tokarev 仍走掌心贴握把左侧旧路径，`targetL.dose = 0.45`）。
- **逐指剂量与拇指**：`HandTarget` 新增 `glm::vec4 fingerDose` 与 `glm::vec3 thumbDir`；`applyCurl(target, suffix, thumbRestDir)` 中支撑手长枪 `dose = fingerDose[f]`、拇指用 `thumbFix = rotBetween(thumbRestDir, thumbDir)` 修正 `thumb_01` 再保留默认弯曲；hand_r / hand_l 拇指 rest 方向 `(∓0.0364, 0.0590, 0.0285)`。
- **验证**：构建通过；实拍 `.tmp/r4_z2.png / r4_z3.png / r4_z5.png / r4_z7.png / r4_z8.png / r4_side300.png`、`r4_l_sheet.png`（五枪低姿）、`r5_sheet.png`（第一人称无回归）；`--selftest 30 / --trace-test / --replay-test / --tick-test` 与编辑器自检全部 PASS。详见决策 260 修正十九·三 / ·四。

### 4.22 修正二十（第一人称去掉独立 viewmodel 白手，改用 Hero.glb 自己的手，2026-12-24，用户 m44681 / m44682 反馈「我看第一人称还是有这个手，这个手不是我的模型的，我们模型现在的握持姿势已经很棒了，把这个白手的模型给我干掉，用我们角色模型自己手」）

- **根因**：第一人称自 4.6 起使用独立 viewmodel 手臂 `arms_wrad.glb`（`Combat::solveViewModelArms`，HL1 风格「白手」），与 `Hero.glb` 不同模；4.19~4.21 改进的是 Hero 自己的手握持（第三人称），第一人称仍是白手。
- **改动**（`src/Gameplay/Combat.cpp`、`src/Gameplay/Combat.h`）：
  - 删除 `Combat::solveViewModelArms`（原 ~120 行）与 `viewArmsModel / viewArmsEntity / viewArmsScale`；`Combat::begin` 不再加载 `arms_wrad.glb`，`update` 不再按需创建 / 销毁 `Combat View Arms` 实体；删除 wrad 专用量 `foreFwd / handDropR / handDropL / swayDelta / swayM`。
  - 第一 / 第三人称共用同一套握持手目标（扳机手 `pT = −gunRightWorld`、`fT`、`palmR = (0.0304, 0.090, 0.025)`、`triggerContact`；支撑手 `pS = gunUpWorld`、`fS = cross(pS, gunFwdWorld)`、`grip = mat3(−pS, fS, −cross(pS, fS)) · rotBetween(supportAxis, +Z)`、`supportCenter / supportCage`）并统一调用 `solvePlayerArms(scene, player, poseQuat, targetR, targetL, true, gunFwdWorld, gunUpWorld)`（`Combat.cpp:1326`），`haveRoots` 不再有 `!viewArmsFP` 条件（`:1281`）；`targetR.curl = 1 − 0.65·boltPose`、`targetL.curl = 1 − 0.55·reloadLeave`。
  - `firstPersonFlag` 在 IK 里只决定肘极点 `poleR = right*0.55 − up*0.95 + fwd*0.25` / `poleL = −right*0.45 − up*0.85 + fwd*0.30`（`Combat.cpp:1956`）与支撑手可达性（第一人称沿护木轴滑动，不把枪往身体拉）；重建蒙皮条件 `(airPoseApplied || upperAimPoseApplied) && playerPosedModel != nullptr`。
  - **铁瞄手部动作衰减**：`handActK = firstPersonFlag ? (1 − 0.92·aimBlend) : 1`，`reloadHand = reloadLeave·handActK`、`boltHand = boltPose·handActK`（`Combat.cpp:1263-1274`）——第一人称 ADS 时枪体贴眼（照门距眼 0.15~0.22 m），换弹 / 拉栓若照常把前手移到弹匣井、扳机手移到机匣，整只手与前臂会横在镜头前铺满屏幕（实测 MP40 换弹、Kar98k / Mosin 拉栓）。
- **验证**：`rtshot5.ps1`：`.tmp/p3_fp{0..5}_ads.png`（帧 150，`demo=1;demoAim=1;firstPerson=1`，拼图 `.tmp/p3_sheet.png`）、`.tmp/p3_fp{0..5}_hip.png`（帧 120，`demoAim=0`，拼图 `.tmp/p3_hip_sheet.png`）：白手消失、Hero 自己的手握住枪，6 枪 ADS 铁瞄准线干净；第三人称回归 `.tmp/p6_tp{0..5}.png`（`firstPerson=0`，帧 150，拼图 `.tmp/p6_tp_sheet.png`）与修改前一致；`--selftest 30 / --trace-test / --replay-test / --tick-test`、编辑器 `--selftest 30` 全 PASS。

## 5. 弹道、命中与伤害

- 开火方向 = 相机朝向（准星）；`shoot()` 按 `currentSpreadDeg()`（基础散布 + 连射 bloom，瞄准时 × `aimSpreadScale`）在锥内随机偏转，每颗弹丸调 `fireRay(scene, cameraPos, dir, ws.damage, muzzleWorld, tracerColor, fromEnemy)`。
- `fireRay`：先对敌兵做头 / 胸 / 腿三个球体求交（头 ×2.5 `kHeadshotMultiplier`），再 `Scene::traceRay`（`Terrain | Voxel`）取最近命中；命中敌兵扣血、产生血雾与受击方向，命中世界产生尘土 / 火花，更新 `hitMarkerTimer / hitMarkerKillFlag`；曳光 `addTracer(muzzleWorld, endPoint, ...)`。
- 敌兵：`spawnEnemy()` 从玩家四周 16 m 外（`kEngageRange`）找 `isDryGroundAt`（`!pond::isInPondWater(x, z)`）且地形高度接近的位置刷新，`hp = 55 + waveIndex*7`；`updateEnemies`：推进（`kEnemyAdvanceSpeed = 2.6` m/s）→ 进入 16 m 停步 → 每 1.35~2.05 s 攻击一次，命中率 `clamp(0.55 - dist*0.012 - waveIndex*0.02, 0.18, 0.5)`，命中扣玩家 8~14 血并触发受击红框；死亡播放倒地后 `removeEnemy`。`kMaxEnemies = 10`，击杀 100 分（爆头 150）、下一波随击杀推进。

## 6. CVar

| 名称 | 默认 | 说明 |
|---|---|---|
| `r.combat.enabled` | true | 总开关；关闭后运行模式退回探索玩法 |
| `r.combat.demo` | false | 自动瞄准最近敌兵并持续开火（截图 / 回归） |
| `r.combat.weapon` | 0 | 进入枪战时手持的武器编号 0~5（Thompson / MP40 / Kar98k / M1 Garand / Mosin / Tokarev） |
| `r.combat.firstPerson` | 1 | 进入运行模式时的初始视角：1 = 第一人称 CF 式持枪（默认）；0 = 第三人称越肩。运行中按 `V` 可随时切换 |
| `r.combat.demoAim` | false | 配合 `demo`：强制按住右键瞄准（铁瞄截图 / 回归） |
| `r.combat.debugPose` | false | 每 30 帧打印 `[CombatPose]`（肩 / 腕世界坐标、臂长、IK 误差、FOV） |
| `r.combat.sensitivity` | 0.06 | 鼠标视角灵敏度（度 / 鼠标计数；raw 输入下 1 计数 = 鼠标移动 1/DPI 英寸，默认 ≈ 800 DPI 下 19 cm 转 360°）。瞄准时再乘 `aimSensitivityScale × 视野缩放` |
| `r.combat.rawMouse` | true | 运行模式鼠标视角用 GLFW 原始鼠标输入（WM_INPUT 相对计数，绕过 Windows 指针加速 / 指针速度、不被屏幕边缘截断）；`0` 回退 WM_MOUSEMOVE 像素位移 |
| `r.combat.demoJump` | false | 仅截图 / 回归用：固定 1/60 s 步进，每 36 tick 在 tick 12 自动起跳一次（日志 `[Combat] demoJump | tick=N`），用来拍第三人称腾空 / 落地相位 |
| `r.combat.freeCamera` | false | 自由视角（角色观察相机）强制开关：`1` 时运行模式一进入就开启轨道环绕视角（会先切第三人称），`C` 键仍可切换 |
| `r.combat.freeCameraYaw` | 0 | 自由视角水平环绕角（度，±360）：0 = 角色正后方，180 = 正前方（面对面），90 = 右侧 |
| `r.combat.freeCameraPitch` | 0 | 自由视角俯仰角（度，±85）：正面为正 = 从上往下看，负 = 从下往上看 |
| `r.combat.freeCameraDistance` | 3.0 | 自由视角环绕距离（米，0.5~14）；运行中滚轮缩放只改临时距离 |

## 7. 验证

- `--editor --runtime-mode --set r.combat.demo=true`（`test.scene.json`）：日志 `[Combat] begin | weapons=6 enemyModel=1 enemyHandNode=37 enemyClips=0/1 nodes=68`、`[Combat] equip | 1 thompson clip=45 reserve=225`、`[Runtime] combat=1 model=1`；`.tmp/combat_demo8/9/10.png` 可见准星、命中标记、血雾、枪口焰、HUD「枪战模组 · 第 1 波 / 敌兵 N · 击杀 N · 得分 N / 生命 N」与受击红框。
- 6 把枪逐一 `--set r.combat.weapon=1..5`：`.tmp/wpn1/2/3/5.png` 武器名与弹药正确（MP40 32/192、M1 Garand 8/48、Tokarev 8/48）。
- 双手持枪 IK：`.tmp/ik8_zoom.png`（临时把相机绕 focus 转 150° 到正面，调试块已删）显示士兵在肩高双手持 Thompson、枪管水平指向准星；`.tmp/ik11_zoom.png / ik12_zoom.png / ik13_zoom.png` 为越肩视角（腰射 3.0 m / 瞄准 1.9 m）；`.tmp/ik14_tok_z.png`（Tokarev 0.20 m 手枪，双手并拢）、`.tmp/ik14_mp40_z.png`（MP40 0.63 m，枪身清晰握于右手）均正常；日志无 `[CombatIK]` 残留。
- 出生点避水：`[Runtime] spawn relocated off water (late) | spawn=37.7795,274.72,15.2524`。
- 自检：\uild-ninja/Release/TinyEngine.exe --selftest 30 --hidden\ 与 \TinyEditor.exe --selftest 30 --hidden\ 均 exit 0、\[Validation] errors=0 warnings=0\（编辑器自检里场景组件数、往返计数与运行模式角色 clip 校验已按决策 260 改为动态断言；\Resources/Scenes/test.scene.json\ 里旧自检残留的 \Runtime Player\ 实体已清掉）。
- 第一人称持枪（定稿）：`r.combat.weapon=0..5` 6 把枪截图 `.tmp/v7_w0..5.png`（汇总 `.tmp/v7_sheet.png`）与 `.tmp/final_thomp.png / final_garand.png / final_demo.png`：长枪枪身在画面右下角指向准星、左手托护木、右手套落在画面外；`r.combat.demo=1`（`.tmp/v7_demo.png / v7_demo2.png`）第一人称开火：枪口焰、命中 / 击杀日志（`[Combat] kill | wave=1 kills=1 score=150 headshot`）、「装填完成」提示均正常。

- 修正四（持枪动作 / 铁瞄，2026-12-23）：`.tmp/fp11_hip.png`（Thompson 腰射：枪在右下、双手入画无「爪子」）、`.tmp/fp11_ads.png`（铁瞄：前准星柱正对十字、无遮挡）、`.tmp/w_sheet_fp.png`（Tokarev 手枪双手右下 / 铁瞄居中、Mosin 长枪同）、`.tmp/combat_fp_final.png`（demo 开火：枪口焰在准星下方）、`.tmp/combat_tp_final.png`（`r.combat.firstPerson=0` 越肩瞄准）；`r.combat.debugPose=1` 日志 `[CombatPose] fp=1 aim=1 ... errR=1.25e-5 errL=3.92e-5`；`TinyEngine.exe --selftest 30` exit 0（executed=20）、`TinyEditor.exe --scene Resources/Scenes/test.scene.json --selftest 30 --hidden` exit 0（executed=34）。

- 修正七（移动时朝向抖动，2026-12-23）：`SceneSelfTest` 新增同 tick 二次刷新断言通过；`.tmp/jit_fp.png / jit_tp.png` 运行截图无回归；`TinyEngine.exe --scene Resources/Scenes/test.scene.json --selftest 30` exit 0（executed=31）、`TinyEditor.exe --scene Resources/Scenes/test.scene.json --selftest 30` exit 0（executed=34）、`[Validation] errors=0 warnings=0`。

- 修正六（viewmodel 手臂 / 第三人称胸前持枪 / 动画重采样，2026-12-23）：`.tmp/vm_hip2.png`、`.tmp/vm_ads2.png`、`.tmp/vm_w2.png`、`.tmp/vms_sheet.png`（6 把枪第一人称）、`.tmp/vms_tp.png`（第三人称回归）；`git diff --stat` 为 `src/Gameplay/Combat.cpp`、`src/Gameplay/Combat.h`、`src/Scene/Model.cpp` + 新增 `Resources/Models/Character/arms_wrad.glb`；`TinyEngine.exe --scene Resources/Scenes/test.scene.json --selftest 30` exit 0（executed=31）、`TinyEditor.exe --scene Resources/Scenes/test.scene.json --hidden --selftest 30` exit 0（executed=34）、`[Validation] errors=0 warnings=0`。

- 修正八（第三人称漂浮手臂 + 武器渲染插值抖动，2026-12-23）：`RenderInterpolation` 自测 `cases=10 … render-driven=ok`；`.tmp/vm8_fp.png / vm8_tp.png / vm8_tp_idle.png` 运行截图确认第一人称 viewmodel 仍在、第三人称无漂浮手臂且角色在胸前持枪；`TinyEngine.exe --scene Resources/Scenes/test.scene.json --selftest 30` exit 0（executed=31）、`TinyEditor.exe --scene Resources/Scenes/test.scene.json --selftest 30` exit 0（executed=34）、`[Validation] errors=0 warnings=0`。

- 修正九（枪相对手抖动，2026-12-23）：`.tmp/p9d_fp.png`（第一人称 demo 开火，托前手仍握在护木上）、`.tmp/p9d_tp.png`（第三人称越肩 demo 爆头 +150）；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

- 修正十（冲刺滑移抖动，2026-12-23）：`TINY_DEMO_SPRINT` 钩子日志 `raw=8.10 / planar=8.04~8.10 / want=1 恒定 / sprintBlend→1`；`.tmp/sprint1_fp.png / p10_fp.png / p10_tp.png`；双自检 exit 0（executed=31 / 34、`[Validation] errors=0 warnings=0`）。

- 修正十一（铁瞄近裁 + 标定表，2026-12-23）：明亮 `main.scene.json` 六枪稳态 ADS `.tmp/s_w0..5.png`；日志 `[Combat] ironsights | 0..5 … table rear=(…) front=(…) pitchDeg=… adsLocal=(…)`；双自检 exit 0（`[Validation] errors=0 warnings=0`）。
- 修正十三（鼠标操控枪械手感，2026-12-24）：`.tmp/m13_a.png`（demo 开火，`r.combat.sensitivity=0.08`）、`.tmp/m13_b.png`（demoAim 稳态瞄准，`r.combat.rawMouse=0`）；日志 `[Runtime] combat=1 model=1 mouseCaptured=1`、stderr 0 字节；`--selftest 30`（引擎 + 编辑器）与 `--trace-test` 全 PASS。
- 修正十四（第三人称跳跃姿态与物理手感，2026-12-24）：`.tmp/j2_26/29/36/44/47/53.png`（`r.combat.demoJump=1;r.combat.firstPerson=0` 上升抬膝 / 顶点 / 下落绷脚 / 落地压膝，拼图 `.tmp/jump_sheet2.png / jump_sheet3.png`）、最终无诊断构建 `.tmp/jf_45.png → jf_45_z.png`；`--selftest 30`、`--trace-test`、`--replay-test`、`--tick-test` 与 `TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` 全部 exit 0、`[Validation] errors=0 warnings=0`。
- 修正十二（铁瞄对齐收尾，2026-12-23）：`.tmp/u_w0..5.png → u_sheet.png / u_z1.png (MP40) / u_z4.png (Mosin) / u_z5.png (Tokarev)`、`.tmp/v_w1.png → v_z1.png`（MP40 改表后）、拉栓中 `.tmp/w_a4.png / w_a2.png → w_z2.png`、腰射回归 `.tmp/w_d4.png`；`[Combat] ironsights | 1 mp40 … rear=(-0.0028,0.099,0.0089) front=(-0.0028,0.0995,0.2947)`、`| 4 mosin … rear=(0.0188,0.0778,-0.041) front=(0.019,0.0751,0.5826) pitchDeg=-0.248072 adsLocal=(-0.0188,-0.0776218,0.191336)`；双自检 exit 0（`TinyEngine.exe --selftest 30 --hidden` executed=20、`TinyEditor.exe --scene Resources/Scenes/test.scene.json --selftest 30 --hidden` executed=34，`[Validation] errors=0 warnings=0`）；`tools/RepoGuards.ps1` PASS（files=6、sourceFiles=437、sourceLines=131183、decisions=111）、`tools/DocCheck.ps1` PASS（documents=315）。

- 修正十五（主角换成 Hero.glb，2026-12-24）：`.tmp/hero_tp.png`（待机 `clip=Idle_Loop`）、`.tmp/hero_tp2.png`（第三人称 ADS，errR/errL≈1e-6）、`.tmp/hero_fp.png`（第一人称铁瞄回归）、`.tmp/hero_jump_sheet.png`（`r.combat.demoJump=1`：`Jump_Loop` 收腿滞空 / `Jump_Land` 落地深蹲）、`.tmp/hero_dusk.png`（`test.scene.json` 黄昏实机）；`--selftest 30`、`--trace-test`、`--replay-test`、`--tick-test`、`TinyEditor --scene test.scene.json --editor --selftest 30` 全 exit 0。
- 修正十六（Hero 第三人称持枪，2026-12-24）：`.tmp/fin_low_c.png`（待机低姿 Thompson 贴右肩）、`.tmp/hp3_w5_c.png`（Tokarev 双手胸前持枪）、`.tmp/fin_aim_c.png` / `.tmp/hp2_aim4.png`（ADS Thompson / Mosin 抵肩）、`.tmp/fin_demo.png`（自动开火）、`.tmp/fin_fp_low.png`（第一人称回归）；`--selftest 30`、`--trace-test`、`--replay-test`、`--tick-test`、`TinyEditor --scene test.scene.json --editor --selftest 30` 全 exit 0。

- 修正十七（第三人称上半身随视线，2026-12-24）：A/B 截图 `.tmp/u3_base_before.png`（修前头朝右前）vs `.tmp/u4_base.png`（修后后脑勺朝镜头、脸朝准星），拼图 `.tmp/sbs4_head.png`；抬头 54° 临时场景 `.tmp/test_up.scene.json`：`.tmp/pitch_up.png`（修前）vs `.tmp/u3_up.png`（修后），拼图 `.tmp/sbs3_up.png`；低头 66° `.tmp/test_dn.scene.json`：`.tmp/sbs3_dn.png`；ADS `.tmp/u4_aim.png`、自动开火 `.tmp/u4_fire.png`、跳跃 `.tmp/u4_jump.png`、第一人称回归 `.tmp/u4_fp.png`。`TinyEngine.exe --selftest 30` exit 0（errors=0 warnings=0）、`--trace-test` PASS（cases=5）、`--replay-test` PASS（combined=0x7a58ed6c25d022ae / hash=0xf3977db79b8518cb）、`--tick-test` PASS（jump-latch=ok）、`TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` exit 0（executed=34、errors=0 warnings=0）。

- 自由视角 / 修正十八（角色观察相机，2026-12-24）：`.tmp/fc_y0.png`（背后 yaw=0 距离 3.0）、`.tmp/fc_y180.png`（正面 yaw=180 距离 2.4）、`.tmp/fc_y90.png`（侧面 yaw=90 距离 2.6），拼图 `.tmp/fc_sheet1.png`；`.tmp/fc_adm_front.png`（`demoAim=1` 正面 3/4 瞄准）、`.tmp/fc_fire.png`（`demo=1` 开火）、`.tmp/fc_jump.png`（`demoJump=1` 侧视腾空），拼图 `.tmp/fc_sheet2.png`；`.tmp/fc_hud_crop.png` 确认自由视角提示与准星隐藏；回归 `.tmp/fc_reg_tp.png`（普通第三人称越肩）、`.tmp/fc_reg_fp.png`（第一人称）拼图 `.tmp/fc_reg_sheet.png`。`C` 键交互路径在无头环境无法用按键注入验证（WScript SendKeys / `keybd_event` 均未让 ImGui 收到），只验证了 `r.combat.freeCamera=1` 强制路径与代码同构性。

- 修正十九（第三人称持枪不穿模 + 手部握持 + 头部视线跟随，2026-12-24）：自由视角实拍 `.tmp/fc19_th_low_f.png`（Thompson 低姿正面，双手包住握把 / 前握把、枪托贴右肩）、`.tmp/fc19_th_low_f_hand.png`（手部特写）、`.tmp/fc19_th_low_side.png`、`.tmp/fc19_mos_low_s.png`、`.tmp/fc19_m1_low_s.png`、`.tmp/fc19_mp40_low_s.png`（低姿侧面）、`.tmp/fc19_th_aim_f.png` / `.tmp/fc19_k98_aim_f.png` / `.tmp/fc19_tok_aim_f.png`（瞄准）、`.tmp/fc19_tok_low_f.png`（手枪低姿）、`.tmp/fc19_mos_aim_s.png` / `.tmp/fc19_m1_aim_s.png` / `.tmp/fc19_mp40_aim_s.png`（长枪抵肩）；回归 `.tmp/fc19_th_low_tp.png`（第一人称）、`.tmp/fc19_fp_ads.png`（第一人称铁瞄）、`.tmp/fc19_jump.png`（腾空）、`.tmp/fc19_tp_th_low.png` / `.tmp/fc19_tp_th_aim.png` / `.tmp/fc19_tp_mp40_aim.png` / `.tmp/fc19_tp_mos_aim.png`（越肩）。日志（`r.combat.debugPose=1`，`test.scene.json`，帧 140）：低姿 `ready=0 aim=0 reachR=0.427/0.455 reachL=0.346~0.352/0.455 errR≈1e-5 errL≈1e-5`、瞄准 `aim=1 ready=1 reachR=0.416 reachL=0.364`、跳跃 `reachR=0.434 reachL=0.377`。

- 修正二十（第一人称改用 Hero 自己的手，2026-12-24）：`.tmp/p3_sheet.png`（6 枪 ADS，`.tmp/p3_fp{0..5}_ads.png`，帧 150）与 `.tmp/p3_hip_sheet.png`（6 枪腰射，`.tmp/p3_fp{0..5}_hip.png`，帧 120）白手消失、Hero 双手握枪；第三人称回归 `.tmp/p6_tp_sheet.png`（`.tmp/p6_tp{0..5}.png`）；`--selftest 30`、`--trace-test`（cases=5）、`--replay-test`（`match=ok`）、`--tick-test`（`cases=9`）、编辑器 `--selftest 30` 全部 PASS。

## 8. 限制

- 枪战运行模式下玩家朝向恒为瞄准方向 + 轻微侧身（`faceMovementDirection=false`），横移 / 后退时没有侧步或倒退动画；角色移动动画只按水平速度在 Idle / Walk / Run 间切换。
- 视角切换（`V`）与第一 / 第三人称之间的相机、持枪锚点切换都是瞬时的，没有过渡动画；敌兵模型（`Soldier.glb` 的 2 个材质）已关闭镜面反射（哑光），只走漫反射；玩家 `Hero.glb`（7 张贴图，含法线 / 粗糙度）走 PBR。
- 玩家模型 `Hero.glb` 有真实跳跃 clip（`Jump_Start` 起跳 / `Jump_Loop` 滞空 / `Jump_Land` 落地），腾空 / 落地造型由 clip 播放，`Combat::applyPlayerAirPose` 程序化层自动停用（`playerRig.useAirPose=false`）；`Soldier.glb` 没有跳跃 clip，若玩家换成 soldier 骨架仍退回程序化层。跳跃无输入缓冲（空中按 Space 不排队）。
- 第一人称已改用玩家 `Hero.glb` 自己的双臂（4.22）：与第三人称共用握持手目标与 `solvePlayerArms` 两骨 IK，只显示双臂与枪（相机在眼位，看不到角色躯干 / 腿）；`Resources/Models/Character/arms_wrad.glb` 资产仍在仓库但已无代码引用（闲置）；第一人称腰射时长枪（Kar98k / M1 / Mosin）枪身偏远、扳机手在画面下缘外（相机系腕目标 z < 0），第一人称 ADS 时换弹 / 拉栓的手部动作收到 8%（`handActK`）以免遮住铁瞄。
- 持枪动作全部是程序化动画层（步伐 / 呼吸 / 转头滞后 / 后坐 / 拉栓 / 换弹 / 切枪 / 冲刺收枪，见 4.4），没有关键帧美术动画：换弹时托前手只做「离开护木 → 回护木」的位移，不会真正抽插弹匣；拉栓时扳机手只是移到枪体右上方做提拉姿态，手指不开合。
- 玩家用 `Hero.glb`（65 关节 UAL 骨架，67 个 clip，米单位），敌兵共用 `Soldier.glb`（49 骨骼 mixamorig，厘米单位 ×0.01）；敌方手臂按玩家当帧解出的 6 根手臂骨世界朝向（`aimArmPose`）重定向（`R_y(180°)` 抵消朝向差），每帧在 `updateEnemies` 里写回骨骼并重建蒙皮（不单独瞄准 / 换弹）；第三人称的手臂只按骨骼旋转不缩骨，枪体位置受臂长（hero 上臂 0.28 m + 前臂 0.25 m）约束由可达性回收自动回拉；第三人称越肩在正后方视角枪仍被透视缩短（正常）。
- 没有物理弹丸、穿透、后坐力抛壳碰撞；命中判定是球体 + 地形 / 体素 / 散石（岩石世界 AABB，`TraceSurface::Rock`，决策 261）射线，不含植被与模型网格。
- 第三人称上半身随视线（4.17）只做脊柱三段 + 颈 + 头的俯仰与偏航回正（脊柱低头 ≤30°、抬头 ≤−18°，颈夹 ±35°、头抬头 ≤25° / 低头 ≤30°），没有侧倾 / 横移倾身，也没有手 K 的 aim offset；极端俯仰（±85°）时头略落后于相机 2~5°；第一人称（`r.combat.firstPerson=1`）同样执行上半身姿态层（手部由 IK 定位），但相机在眼位，看不到躯干。
- 自由视角（4.18）是定距轨道环绕，没有碰撞检测（相机可穿进地形 / 模型内部，只做了 Y 下限 `feetPosition.y+0.15`），焦点固定在胸口 1.05 m；自由视角下强制第三人称，第一人称 viewmodel 与铁瞄不显示；`C` 键开关在测试环境中未能做自动化按键验证。
- 没有音效 / 音乐；击杀计分与波次只在本次运行模式会话内有效，不落盘。
- 枪械 GLB 自带的 bolt / trigger 节点动画未播放（只播放整体位移 / 旋转姿态）。
- Hero 臂长 0.495 m，长枪（Kar98k / M1 / Mosin）低姿时支撑手够不到前护木，只能落在机匣 / 中段（离线估算差 4~22 cm）；肘部极点是固定向量，没有手臂自碰撞。

- 修正十九·二（手部握持接触点反解，2026-12-24）：自由视角正面实拍 `.tmp/g4_mp40_front.png` + 放大 `.tmp/g4_mp40_zoom.png`（MP40：扳机手四指包住握把右面、食指搭在扳机上，支撑手四指从前方卷住握把、拇指在左侧）；`.tmp/g5_sheet.png`（Thompson / Kar98k / M1 / Mosin / Tokarev 正面拼图，依序左上→下）、`.tmp/g5_zoom.png` / `.tmp/g5_tok.png`（Kar98k 枪托颈被扳机手包住、Tokarev 双手聚拢持握）、`.tmp/g6_sheet.png`（MP40 / Tokarev 左右侧视）、`.tmp/g8_low_k98_z.png`（Kar98k 低姿双手仍在握把 / 前托上）、`.tmp/g7_sheet.png`（第一人称 4 枪无回归）；`TinyEngine.exe --selftest 30` / `--trace-test` / `--replay-test` / `--tick-test` 与 `TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` 全部 PASS、`[Validation] errors=0 warnings=0`。

- 修正十九·三 / ·四（扳机手食指对扳机 + 支撑手环抱护木，2026-12-24）：`.tmp/r4_z2.png / r4_z3.png / r4_z5.png`（MP40 瞄准 / 低姿四指成环）、`.tmp/r4_l_sheet.png`（Thompson / Kar98k / M1 / Mosin / Tokarev 低姿对照）、`.tmp/r4_z7.png`（Kar98k 特写）、`.tmp/r4_side300.png / r4_z8.png`（MP40 枪左侧拇指贴管）、`.tmp/r5_sheet.png`（第一人称 4 枪无回归）；`TinyEngine.exe --selftest 30 / --trace-test / --replay-test / --tick-test` 与 `TinyEditor.exe --scene Resources\Scenes\test.scene.json --editor --selftest 30` 全部 PASS、`[Validation] errors=0 warnings=0`。

- 修正十九（4.19）的第三人称手部 IK 与手指握持仍是程序化层：手指只有一个整体握紧参数 `curl`（扳机手食指搭扳机 42%、拇指 55%、支撑手全握），不能逐指造型；`GunHoldPoint` 与口袋点 / 低姿旋转是离线网格搜索后写死的 6 枪数值，新增武器必须补表；手枪握持时支撑手从下方托住握把前缘；头部视线靠转颈 / 头（无眼球骨），偏航补偿上限 ±55°，极端低头 + 侧身时脸仍可能落后准星几度。
- 修正十九·二后每只手仍只有一个握紧剂量（`dose` / `supportCurl`），不是逐指关键帧；扳机手食指只是搭在扳机位置，不随开火扣动；拇指与支撑手掌心的接触由离线 FK 近似，MP40（细握把）与 Tokarev（小握把）从极端角度仍可见指尖轻微穿进枪身或离面悬空。
- 修正十九·三 / ·四后支撑手改为逐指剂量 `fingerDose` + 拇指方向 `thumbDir`（长枪），但仍是整体弯曲剂量而不是逐指关键帧；护木按圆管近似拟合，方托（Kar98k / M1 / Mosin）四指回卷略偏直；Tokarev 支撑手仍走旧路径（`supportPalmRight`），极端角度可见「断指」状穿插（既有问题，未修）。
