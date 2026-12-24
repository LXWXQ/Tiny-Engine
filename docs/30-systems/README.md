---
id: systems
title: 运行时系统索引
type: system
scope: src/Scene, src/Core, src/Terrain, src/Vegetation, src/Render
read-when: 修改 ECS/场景、JobSystem、配置、ImGui 面板、程序化地形或局部雾
size: ~85 行
updated: 2026-12-23
---

# 30-systems 运行时系统

| 文档 | 回答的问题 |
|---|---|
| [scene-ecs](scene-ecs.md) | 场景怎么组织？Transform 层级怎么传播？剔除怎么做？ |
| [jobsystem](jobsystem.md) | 线程池怎么用？有什么限制？ |
| [config](config.md) | 哪些参数可调？配置怎么迁移？ |
| [imgui](imgui.md) | 面板怎么加？为什么文字必须 ASCII？ |
| [terrain](terrain.md) | 程序化地形怎么生成、chunk/LOD 怎么选择与遮缝、存读与限制？ |
| [vegetation](vegetation.md) | 草和树怎么放置、为什么长在水下/陡坡上没有、写进 G-Buffer 的哪一步、怎么调参？ |
| [rocks-ponds](rocks-ponds.md) | 岩石和池塘怎么程序化散布、格缓存/包围球怎么算、为什么岩石会被误剔、水陆怎么互斥、怎么调参？ |
| [voxel](voxel.md) | 方块体素怎么存、怎么出网格、怎么挖放、角色怎么站在方块上？ |
| [fog-volume](fog-volume.md) | 局部雾盒怎么摆、雾怎么步进、参数怎么调、为什么雾会穿过墙？ |
| [climate-zone](climate-zone.md) | 局部天气 / 昼夜 / 萤火虫区域怎么摆、权重怎么平滑、`ambientScale` 影响哪些着色？怎么去 test 场景里的三个区域？ |
| [fauna-gameplay](fauna-gameplay.md) | 鱼群 / 飞鸟 / 野兔 / 鹿与萤火虫怎么生成、前向 pass 放在哪、自然光点 / 气候带 / 图鉴 / 完成判定与运行模式 HUD 怎么写、怎么调参与运行？ |
| [character](character.md) | 运行模式角色怎么加载、怎么动、骨骼动画怎么切、为什么全黑/悬空？ |
| [water](water.md) | 水面在哪一步画、径向网格怎么跟随相机、波浪/反射/泡沫怎么算、为什么某些场景没有水？ |
| [combat](combat.md) | 枪战模组的 6 把枪参数对照、GLB 归一化与持枪锚点、第一 / 第三人称共用的 Hero 双手握持手目标与两骨 IK（第一人称已去掉独立 viewmodel 白手）、程序化持枪动作层（含瞄准时动作层衰减）、铁瞄标定表 `kSightTable`、敌兵波次与伤害、运行模式输入与 HUD 怎么写、怎么调参？ |
| [terrain-materials](terrain-materials.md) | Set2 的 24 个 sampler 怎么排？四套材质集怎么加载/回退？八层 PBR（沙/草/岩/雪 + 泥土/森林/砾石/枯草）在 shader 里怎么混？ |
| [asset-pack](asset-pack.md) | 资产怎么打包/挂载、包格式长什么样、哪些加载点已接入？ |
| [particles](particles.md) | 粒子怎么模拟、上限是多少、为什么还没改成 SoA？ |
| [simulation-tick](simulation-tick.md) | 模拟为什么按固定步长跑？卡顿时怎么处理？跳跃为什么会被吞？ |
| [audio](audio.md) | 声音怎么播？声部不够时谁被抢？为什么 addClip 必须在 start 之前？ |
| [replay](replay.md) | 同一串操作跑两遍结果一样吗？怎么录制与回放？为什么只有角色是纯函数？ |
| [viewmodel](viewmodel.md) | 手持物为什么要单独的投影和深度？贴墙为什么不被裁？偏移矩阵乘错了会怎样？ |
| [skybox](skybox.md) | 两套天空怎么切换？3D 天空为什么能锁在相机上又有视差？ |
