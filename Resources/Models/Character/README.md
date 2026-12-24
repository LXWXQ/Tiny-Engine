# Character

运行模式使用的第三人称角色模型。

- 文件：`Character.glb`
- 来源：Quaternius，Platformer Game Pack
  - 资产页：https://quaternius.com/packs/platformergame.html
  - 展示/下载页：https://quaternius.com/
- 许可：CC0 1.0 Universal（公共领域，可商用，无需署名；这里保留来源说明便于追溯）
  - https://quaternius.com/license.html
- 内容：4 个蒙皮网格、29 根骨骼、18 个动画；运行时使用 Idle / Walk / Run / Jump / Jump_Idle / Jump_Land。
- 绑定姿态高约 3.55m，引擎里通过实体缩放 0.5 显示为约 1.78m 高的角色。
- 文件 SHA256：`140d72d10993ebe83815170fc0a061a9190b499e41b63ded0e10c8c4ec876108`

## 枪战模组角色（决策 260；修正十五起玩家侧）

- `Hero.glb`（21,317,868 字节）：玩家模型，写实肌肉男性（Vanguard 风格短裤男性），米单位、正面朝 +Z、绑定姿态高约 1.81 m。
  - 身体：Quaternius，Ultimate Modular Men 中的 `Superhero_Male_FullBody.gltf`（CC0 1.0）——3 个蒙皮网格、3 个材质、7 张 2K 贴图（BaseColor / Normal / Roughness + 眼 / 发）。
  - 骨架与动作：Quaternius Universal Animation Library 1 / 2（CC0 1.0）的 65 关节 UE 命名骨架（`root / pelvis / spine_01..03 / neck_01 / Head / clavicle / upperarm / lowerarm / hand / thigh / calf / foot / ball`），把身体网格绑定到该骨架后写入 UAL1 + UAL2 去重后的 67 个 clip。
  - 运行时使用：`Idle_Loop`（待机）、`Walk_Loop`（走）、`Sprint_Loop`（冲刺）、`Jump_Start` / `Jump_Loop` / `Jump_Land`（起跳 / 滞空 / 落地）；其余 61 个 clip（近战 / 攀爬 / 表情 / 舞蹈等）留在文件里备用。
  - 资产页：https://quaternius.com/packs/ultimatemodularmen.html 、https://quaternius.com/packs/universalanimationlibrary.html 、https://quaternius.com/packs/universalanimationlibrary2.html
  - 许可：https://quaternius.com/license.html （CC0 1.0，与上面 Platformer 包一致）
  - 文件 SHA256：`beff7451aaccb3e2354a363200c41118dc3410038fedc7ed225a1699e51505c0`
- `Soldier.glb`（2,160,468 字节）：敌兵模型（Vanguard 装甲，49 骨骼 mixamorig，厘米单位，缩放 0.01；clip：Idle / Run / TPose / Walk）。
- `arms_wrad.glb`：第一人称持枪 viewmodel 手臂（开源 wrad HL1 风格手臂，CC0；872 顶点、50 关节、1 张贴图、无动画）。
