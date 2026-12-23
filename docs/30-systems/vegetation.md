---
id: systems/vegetation
title: 地形植被
type: system
scope: src/Vegetation/, src/Render/VegetationPass.{h,cpp}, shaders/vegetation.vert, shaders/vegetation.frag, shaders/vegetation_shadow.vert, shaders/vegetation_shadow.frag
read-when: 改草/树的分布、外观、风摆、阴影、分块流送与 LOD，或排查植被不出现、长在水下/陡坡/雪顶上、修改地形后不更新、帧率骤降
size: ~308 行
updated: 2026-12-23
---

# 地形植被

F6-07 给程序化地形加了一层草与树：**网格仍是程序化生成**（`VegetationGenerator`
生成草簇卡片/针叶/阔叶的网格与实例），**草簇/叶簇/针叶/树皮贴图来自 ambientCG CC0 素材**
（`Resources/Texture/Vegetation/`，`tools/PrepareVegetationTextures.py` 预处理；
缺失时回退程序化裁形），由 `VegetationPass` 在
**Geometry 之后、SSAO 之前**以实例化方式写进同一套 G-Buffer。草和树能接收
SSAO、级联阴影和延迟光照；树通过独立深度 pipeline 投入 CSM，草不投影；两者都不进入平面反射。

植被是**场景级组件** `scene.vegetation`，不是实体组件：它描述「这张场景的地表
植被」，挂在隐藏的场景设置实体上，随场景 v4 的 `sceneComponents` 存读；添加/
启用/调参/移除即功能开关，默认关闭（`EngineSettings::vegetationEnabled = false`）。

2026-12-17 按 UE 植被系统的做法重做了一轮（参考 UE5 的「分块 + LOD + 生态门控 + 形态随机」）：
- 草换成**披针形叶片 + 成簇/斑块生态门控**（12~18 叶簇、近中远 3 级 LOD）；
- 树拆成**针叶（垂枝层叠 + 侧枝 + 树梢）与阔叶（枝干 + 叶团 + 随机朝向卡片）**，后扩为 4 级 LOD（近景 0/1、远景格 2、地平线 3）；2026-12-21 起**近景 3D 树只画到 `treeBillboardDistance`（默认 90 m），之外所有树改用朝向相机的广告牌 impostor**（决策 250），LOD2/LOD3 网格仍生成但不再用于绘制；
- 放置从「整批重排」改为 **16 m 分块流式缓存**，每帧只做视锥剔除 / 距离 LOD / 远环稀疏；
- 形态随机性由**每株连续哈希**给出（高矮、粗细、倾斜、扭转、叶色），可见与阴影 shader 同一公式。

2026-12-18 接入外部贴图资产（第二步）：阔叶叶簇 2×2 图集 `leaf_atlas.png`（ambientCG LeafSet009）、
针叶枝 2×2 图集 `needle_atlas.png`（LeafSet019）、树皮 `bark_albedo.png`（Bark012）走 **set1 采样 +
片元 alpha cutout**（阈值 0.32 / 0.30），阴影 pass 的片元同样做 cutout；贴图加载失败时
`push.textureParams.x = 0`，自动回退到原来的程序化噪声裁形。

2026-12-18 草也接入贴图（第三步）：草从「18 片程序化披针形几何叶片」改成 **交叉卡片簇**
（lod0 4 张 0°/45°/90°/135°、lod1/2 各 2 张，每张 3 排顶点让风摆弯曲），UV 直接烘焙到
`grass_atlas.png` 2×2 草簇图集（ambientCG **Foliage001**，每格 3–5 根实拍草叶），片元
`texture(grassAtlas, fragUV).a < 0.34` cutout；缺失回退为「格内 5 片程序化披针形叶片」。
草网格顶点数从 244 降到 48（三 LOD 合计），同样实例数下草几何开销降到约 1/5。

2026-12-18 性能优化（用户 m21997：草/树观感不变、帧率不能掉，且**可见视线内不做树的距离剔除**）：
- **高度采样器缓存**：`VegetationHeightSampler` 只在首帧或地形签名变化时 `build()`（旧实现每帧重建 32 m 网格，约 14 ms/帧）；
- **流送按时间预算**：`updateStreaming()` 每帧先补最近 1 块，再在 `kStreamBudgetMs = 1.5 ms` 预算内补块（单帧硬上限 `kMaxChunksPerPrepare = 24`），相机瞬移时摊到多帧；
- **远景树层（常驻静态缓冲，广告牌）**：`kFarTreeChunkSize = 512 m` 的格覆盖全岛，`JobSystem` 异步生成（`kMaxFarJobsInFlight = 8`），实例写入独立的 `farTreeInstanceBuffer`（`kMaxFarTreeInstances = 327680`）；每帧只做**格视锥剔除**，整格每类（针叶/阔叶）一次 instanced draw，索引 = 共享的 6 索引 quad（`billboardIndexBuffer = {0,1,2,2,1,3}`），顶点在 VS 里由 `gl_VertexIndex` 生成；落在近景 3D 树半径（`treeBillboardDistance`）内的实例在 VS 折叠掉，与分块 3D 树按距离互补（`d² <= nearR²` 3D，`d² >= nearR²` 广告牌，不重不漏）；颜色来自启动时 CPU 光栅化烘焙的 **impostor 图集**（见 §6.6）；
- **树 4 级 LOD**：近景 LOD0/1、远景格 LOD2（针叶 86 三角 / 阔叶 56 三角）、整格最近点 > `kTreeHorizonDistance = 1400 m` 用 LOD3（针叶 9 三角 / 阔叶 6 三角）；阴影只画 LOD0/1（`kTreeShadowLodCount = 2`）；
- **绘制状态按相机矩阵缓存**：`buildDrawState()` 只在 view/projection 矩阵变化、分块/格变化或参数变化后重建；实例上传按 `packRevision` 去重（`uploadedRevision[kFramesInFlight]`）；
- **远景缓冲写入同步**：`updateFarCells()` 先收集全部完成的作业，再 `vkDeviceWaitIdle()` 一次并批量 `commitFarCell()`（同步分支同样先等待）；
- `kMaxTreeInstances` 8192 → **16384**。

## 1. 为什么是独立 Pass

- 草/树是**实例化**的：一簇草 48 顶点（三 LOD 合计）、针叶 2389、阔叶 1591，但实例上万；
  走普通 `GeometrySystem` 会把它们塞进场景 ECS 的可见集合，既浪费 CPU 剔除，
  也不方便按地形变化整体重排。
- 草叶/叶团/针叶需要**逐片元 alpha-test**（`discard`），不能写进普通不透明
  G-Buffer 管线；专用管线可以在片元里裁形状，同时保持不透明深度。
- 植被必须写 G-Buffer 才能被 SSAO/阴影/延迟光照正确着色。
- 放在 Geometry 后面可以用 `LOAD` 保留地形已写好的四张颜色和深度，只追加植被，
  不用重画地形；放在 SSAO 前，SSAO 能把草/树的接触阴影算进去。

管线顺序见 [pass-order](../20-pipeline/pass-order.md)：
`Geometry -> Vegetation -> SSAO -> Lighting -> ...`。

## 2. 组件与参数

`scene.vegetation` 有 14 个属性，Inspector 的 Add Scene Component 里分类为「地形」：

| 属性 | 默认 | 作用 |
|---|---|---|
| `enabled` | false（引擎默认）/ true（手动添加时） | 总开关；关闭时 Pass 早退，不放置、不绘制 |
| `grassDensity` | 0.8 | 每平方米草**接受**数；候选间距 = `1 / sqrt(density * 2.8)`，再按生态权重随机接受 |
| `grassDistance` | 50 m | 草的放置/流送半径（围绕相机）；`LOD0 = min(13, 0.26R)`、`LOD1 = min(28, 0.52R)` |
| `grassMaxDistance` | 45 m | 草的**最大绘制半径**（硬上限，≤ `grassDistance`；0 = 跟随 `grassDistance`）；只影响绘制与淡出（`grassR2 = grassMaxDistance²`，淡出段 = 0.84R→R 的 Bayer 网点），流送半径仍按 `grassDistance`，调大 `grassDistance` 不会让草突然铺远 |
| `grassHeight` | 0.55 m | 草簇高度基数；单簇再乘 `(0.50 + 0.80 * shape) * (0.84 + 0.36 * weight)` |
| `treeDensity` | 1.2 | 每 1000 m² 树**接受**数；候选间距 = `sqrt(1000 / (density * 6.0))` |
| `treeDistance` | 120 m | 树的放置/流送半径（远景格覆盖全区）；`LOD0 = min(52, 0.38R)`，`LOD1` 到 `treeBillboardDistance` |
| `treeBillboardDistance` | 90 m | 3D 网格树的最大绘制半径（≤ `treeDistance`；0 = 跟随 `treeDistance`）；之外改用远景格广告牌（每株 2 三角形）。应与 `scene.shadows.distance`（默认 90 m）一起调，超出该半径的树不再进入 CSM 阴影 |
| `treeHeight` | 7 m | 树高基数；实例再乘 0.68–1.38 |
| `windStrength` | 0.6 | 风摆幅度；0 时完全静止 |
| `seed` | 1337 | 确定性种子；换种子会换整片分布与单株形态 |
| `grassColor` | (0.24, 0.36, 0.10) | 草的基础色；每株再作色相/亮度扰动、叶尖偏黄 |
| `treeColor` | (0.12, 0.24, 0.08) | 树冠基础色；每株色相/明度随机 |
| `trunkColor` | (0.22, 0.14, 0.08) | 树干基础色 |

`EngineSettings` 用同名的 `vegetation*` 字段保存这些值，`syncSceneSettings()`
把它们写回；`engine.json` 的顶层 `vegetation` 节点与场景 v4 都按这 14 项存读。
命令行 `--vegetation-demo` 只负责创建/启用组件并摆一个取景位，不改变默认配置。

## 3. 放置规则（分块 + 生态门控）

`VegetationGenerator` 是纯 CPU、确定性的：**每个 16 m 分块的内容只由
`params`/`seed` 与世界坐标决定，与相机无关**。`VegetationPass::updateStreaming()`
每帧按 **1.5 ms 时间预算**补新进入半径的分块（先补最近 1 块、单帧硬上限 24 块），回收超出
`keepR = R + 32 m` 的分块；相机移动只影响补块与每帧的可见集合。

**草（`generateChunk`）**：

- 抖动网格：格距 `1 / sqrt(grassDensity * 2.8)`（2.8 倍过采样），两轴随机抖动；
- 高度由 `TerrainHeightSampler` 在 16 m 分块上采样（只接受 `TerrainComponent`，不落在体素上）；
- 水面以下（`height < waterLevel + 0.05`）跳过；
- **坡度**：分块中心五点估算，`slopeRaw > 0.52` 跳过；
- **生态门**：`biomeWeight(x, z, height, slopeRaw, false)`，候选以 `hash01(h ^ 0x4f1bbcdcU) >= w` 淘汰；
- 根部下沉 `sink = 0.04 + 0.22 * scale * slopeRaw`（陡坡埋得更深）；
- 偏航随机、高度 `0.50~1.30`、宽度随机；`color.a` 存株级哈希（远环保留优先级）。

**树**：

- 候选间距 `sqrt(1000 / (treeDensity * 6.0))`，6 倍过采样后按生态权重接受；
- 水面以下（`waterLevel + 0.10`）跳过；距相机 < 1.5 m 不画（避免树贴镜头）；
- 坡度 `slopeRaw > 0.34`（约 32°）跳过；
- 树根取中心 + 四邻（0.5 m）**最低值**再 `-0.06`，降低坡地悬空；
- `hash01(h ^ 0x0b5e5a7dU) < 0.38` 为阔叶（`color.a = 1`），其余针叶；
- 高 `0.68~1.38`、宽 `0.84~1.16`、偏航/扭转随机。

**生态门 `vegetationBiomeWeight`**（`src/Render/VegetationPass.cpp`，与
`shaders/mrt.frag` 逐字一致：梯度噪声基元 `terrainValueNoise` / `terrainFbm` 三倍频旋转）：

- 气候场：`climateMid = fbm(p * 0.0047)`，`climateMoist = fbm((p + (mid-0.5)*1500) * 0.0011)`，
  `climateFine = fbm((p + (moist-0.5)*420 + (mid-0.5)*160) * 0.0170)`，
  `wetness = moist + (mid-0.5)*0.30 + (fine-0.5)*0.12`；
- 带：`beltWet = smoothStep(0.485, 0.575, wetness)`、`beltDry = smoothStep(0.485, 0.575, 1 - wetness)`；
- 海拔：`altLow = 1 - smoothStep(0.40, 0.66, hRaw)`，`hRaw = (height - minY) / range`（锚点与地形着色同：水面在高度场内时 `minY = waterLevel`）；
- 裸地：`rockW = max(slopeRockW, highRockW, outcropW)`、`sandW`（海滩带）、`dirtShare`（裸土气候），阈值与地形着色同；
- **树**：`(beltWet * altLow * (1 - smoothStep(0.16, 0.34, slopeRaw)) * (1 - bare) * (0.42 + 0.88 * canopy) + beltDry * altLow * (1 - smoothStep(0.14, 0.28, slopeRaw)) * (1 - bare) * (0.05 + 0.30 * (1 - climateFine)) * 0.55) * treeline`，
  `canopy = smoothStep(0.30, 0.62, climateFine + breakLarge * 0.20)`，
  `treeline = 1 - smoothStep(0.60, 0.76, hRaw + breakLarge * 0.10)`；
  即**湿润带成林、干旱带零星散树、林线以上无树、岩石/沙滩/裸土不长**；
- **草**：`sandW > 0.55 | rockW > 0.55 | dirtShare > 0.65` → 0；`alpine = 1 - smoothStep(0.66, 0.86, hRaw + breakLarge * 0.12)` → 0；
  成簇 `clump = smoothStep(0.34, 0.58, patch * 0.62 + climateFine * 0.38)`（`patch = terrainFbm(p * 0.085 + (13.7, -6.1))`，约 12 m 斑块）；
  `lush = mix(0.55, 1.0, beltWet * (0.6 + 0.4 * climateFine))`；`dryThin = mix(1.0, 0.32, beltDry * (0.5 + 0.5 * (1 - climateFine)))`；
  返回 `open * alpine * clump * lush * dryThin`。

实例上限是硬保护：草 **65536**、近景树 **16384**、远景树 **327680**；超限截断（远景树超限告警一次）。

## 4. 程序化网格（`buildMeshes()`）

| 网格 | 组成 | 顶点 / 索引 |
|---|---|---|
| 草 LOD0 | 18 片披针形叶（4 段，中段加宽 `0.72 + 0.42 * sin`，叶宽 `(0.026 + 0.024r) * widthMul`） | 244 / 552 |
| 草 LOD1 | 8 片叶 × 2 段，`widthMul 1.35` | 约半 |
| 草 LOD2 | 4 片叶 × 1 段，`widthMul 2.05` | 最少 |
| 针叶 LOD0 | 3 棱柱树干 + 12 层 V 形中脊垂枝（每层 3~8 根）+ **每主枝 2 根侧枝** + 树梢锥 + 接触圆盘 | 2389 / 6576 |
| 针叶 LOD1 | 7 层、至多 5 根/层、无侧枝 + 树梢 + 圆盘 | 约半 |
| 阔叶 LOD0 | 4 棱柱树干 + 3 根主枝 + 4 根次枝 + 9 叶团 × 34 张四顶点卡片（朝向 = 外+上混合） + 圆盘 | 1591 / 2670 |
| 阔叶 LOD1 | 3 棱柱树干 + 5 叶团 × 10 张卡片 + 圆盘 | 约半 |
| 针叶 LOD2（远景格） | 4 棱柱树干 + 7 层垂枝（每层 ≤5 根、每根 1 截面）+ 树梢，无侧枝/无接触圆盘 | 86 三角 |
| 针叶 LOD3（地平线） | 两层收尖锥（5 + 4 边），无树干 | 9 三角 |
| 阔叶 LOD2（远景格） | 4 棱柱树干 + 5 叶团 × 4 张卡片，无次枝/无接触圆盘 | 56 三角 |
| 阔叶 LOD3（地平线） | 树冠 3 张交叉叶卡（三向水平），无树干 | 6 三角 |

顶点色约定：`color.r` = 植被/树干权重（风摆权重，树冠 1、树干 0），`color.g` = 叶片 shade/竖向明暗，`color.b` = 接触圆盘标记。实例 48 B：`positionScale`(xyz=世界基点, w=高度缩放)、`rotationTint`(x=偏航, y=宽度缩放, z=风相位, w=色相)，`color`(albedo 乘色 + 类型：a=0 针叶 / 1 阔叶 / 草=株哈希)。

接触圆盘是 12 边三角扇（针叶半径 0.10，阔叶 0.11，y=0.012），片元用哈希抖动 alpha 裁成柔和圆斑，只在树根处压暗。

## 5. GPU 路径

`VegetationPass` 构造参数是
`(Device&, RenderGraph&, RenderResources&, VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat, Scene*, DescriptorManager* descriptorManager = nullptr, VkCommandPool commandPool = VK_NULL_HANDLE)`；
`init()` 依次：建网格与实例缓冲 → `createTextures()`（`Texture` 从 `TINY_RESOURCE_DIR "Texture/Vegetation/"` 读四张 PNG，
`leaf_atlas`/`needle_atlas`/`grass_atlas` `tileableMips=false`、`bark_albedo` `tileableMips=true`，失败打印
`[Vegetation] texture load failed, procedural fallback: ...` 并换 1×1 白贴图；成功后 `bakeTreeImpostorAtlas()` 把 LOD0 针叶/阔叶网格光栅化成 512×512 2×1 impostor 图集 `impostorAtlasTexture`（失败打印 `[Vegetation] impostor bake failed: ...` 并换 1×1 白占位，`impostorAtlasReady=false`）→ `createTextureSet()`
（`descriptorManager->createSetLayout` 5 个 `COMBINED_IMAGE_SAMPLER` + `allocateSet`/`writeSet`，fragment stage）→
可见管线 → 阴影管线。贴图来源见 `Resources/Texture/Vegetation/README.txt`。

**缓冲**

- 静态顶点/索引：host-visible + mapped，`init()` 上传一次（草/针叶/阔叶各 2 套 LOD 共享顶点缓冲）；
- 每帧槽位（`kFramesInFlight`）各一组草/树实例缓冲：`65536 × 48 B` 与 `16384 × 48 B`，仅打包内容变化（`packRevision`）时 `memcpy` + `vmaFlushAllocation`；
- 远景树实例缓冲 `farTreeInstanceBuffer`：`327680 × 48 B` host-visible，整张常驻；单格在 `vkDeviceWaitIdle()` 后写入并 `vmaFlushAllocation`（`commitFarCell`）；
- `billboardIndexBuffer`：6 个 `uint32`（`0,1,2,2,1,3`）索引缓冲，供远景广告牌 quad 使用。

**可见管线**

- 4 个颜色附件 = `GBufferFormat::Position/Normal/Albedo/Pbr`，1 个深度附件；
- 无混合；深度测试 `LESS_OR_EQUAL`、深度写 **开**、`cullMode = NONE`；
- 顶点输入 binding 0 = `Vertex`（44 B），binding 1 = 实例（48 B，`INSTANCE`）；
- 描述符 set0 = GlobalUbo；set1 = 植被贴图（bind 0 `leafAtlas`、1 `needleAtlas`、2 `barkAlbedo`、3 `grassAtlas`、4 `treeImpostorAtlas`）；
  push constant 96 B：`timeWind`(x=时间, y=风强, z=模式 0 草 / 1 近景 3D 树 / 2 远景广告牌, w=草淡出半径 / 3D 树半径)；`grassColor/treeColor/trunkColor` 保留（颜色由实例色承载）；
  `textureParams`(x=1 表示四张植被贴图已就绪，走 alpha cutout 路径；0 = 程序化回退；y=1 表示 impostor 图集已烘焙)；
- 每帧 draw 数 = 可见草 LOD 组（≤3）+ 近景树 LOD 组（≤2：针/阔 × LOD0/1）+ 远景格广告牌 draw（每可见格每类 1 个 `FarCellDraw`，共用 6 索引 quad，每株 2 三角形）；打包顺序：草 LOD0→1→2，近景树 `[针叶0][阔叶0][针叶1][阔叶1]`。

**阴影管线**

- `prepareShadow(frameInfo, frame)` 在 `prepareFrame` 后调用，复用同一份树实例缓冲；
- 阴影管线只有 1 个 set layout（与可见管线同一个 set1 贴图集；`recordShadow` 绑 `textureSet`），顶点属性 6 项，
  片元 shader `vegetation_shadow.frag`；
- `recordShadow(cmd, lightVP, frame, drawCalls, triangles)` 每级联每个树 LOD 各画针叶/阔叶（≤4 draw），push constant 96 B（`lightVP` + `timeWind{x=time, y=1, z=1}` + `textureParams`）；
- `recordShadow` 只画树；草不投影。
- `shaders/vegetation_shadow.vert` 与可见 shader 共享每株连续哈希与风摆；`vegetation_shadow.frag` 对叶簇/针叶枝做
  alpha cutout（`tex.a < 0.32` discard，阔叶/针叶按 `fragTreeType` 选图集）并丢弃接触阴影盘（`fragShadowDisc > 0.5`），
  贴图未就绪（`textureParams.x < 0.5`）时不做 cutout。

**图注册**

`addToGraph()` 注册 `Vegetation`，四张颜色和深度全部 `LOAD`；execute 里若
`settings.vegetationEnabled == false` 直接返回，连实例上传都不做。

## 6. 着色

顶点着色器（`shaders/vegetation.vert`）：

- 实例变换 + 每株连续哈希：`cellHash = hash21(xz * 1.37 + (phase * 17.3, phase * 9.1))`；
  高度拉伸 `0.80~1.24`、扭转 `±0.65`、倾斜 `0.02~0.17`；
- 风摆：草整簇摆、树冠摆（权重 = `color.r`，`weight *= color.r²` 防根部漂移），阵风项叠加；
- **远景广告牌分支**（`push.timeWind.z > 1.5`，在 `main()` 最前判断，决策 250）：不读顶点属性，由 `gl_VertexIndex` 取角点 `corner = (idx & 1, (idx >> 1) & 1)`；树高 `treeH = instancePositionScale.w * 1.50`、宽 `treeW = treeH * 0.94`，卡片绕 Y 轴朝向相机（`fwd = normalize(camXZ - baseXZ)`、`right = (fwd.z, 0, -fwd.x)`）；`d² < nearR² || d² < 2.25`（`nearR = push.timeWind.w`）折叠到裁剪外（`gl_Position = vec4(2.0, 2.0, 2.0, 1.0)`）；顶部按与 3D 树相同的风相位摆动（`world.x += sway * 0.10 * wind * max(localY, 0.0) * treeH; world.z += flutter * 0.03 * wind * max(localY, 0.0) * treeH;`）；**裙边**（2026-12-23 修正，修远树悬空）：卡片实际高度 `totalH = treeH * 1.65`、`skirt = treeH * 0.65`，`localY = (cornerY * totalH - skirt) / treeH`，`world.y = cornerY * totalH - skirt`（顶部仍 = `base.y + treeH`，底部多出 `0.65 * treeH` 插到实例基点以下）；`fragUV` 取左格（`u ∈ [0.004, 0.496]`，针叶）或右格（`u ∈ [0.504, 0.996]`，阔叶，由 `instanceColor.a > 0.5` 选），**`v = mix(0.499, 0.004, cornerY)`**（图集内容只在 512 行的上半幅 0..255 行，见 §6.5；修正前错用 `[0.004, 0.996]`，下半张卡片采到空行被裁掉，树高只剩设计值一半、树根悬空），`v = 0.499` 在树根、`v = 0.004` 在树顶；`fragNormal = normalize(vec3(fwd.x, 0.72, fwd.z))`、`fragLocalY = localY`（树根 0 → 树顶 1，裙边段为负）、`fragShade = 1.0`、`fragCanopy = 1.0`、`fragShadowDisc = 0.0`、`fragTreeType = instanceColor.a`；
- **实例级视锥剔除**（决策 248，RTR4 19.7/19.9）：树实例先按其包围球（中心 `instancePositionScale.xyz + (0, 0.70 w, 0)`、半径 `1.00 w`，`w = instancePositionScale.w` 为树高基准）对 `ubo.projectionView` 的六个视锥平面逐一测试，`dot(plane, center) < -radius * length(plane.xyz)` 即球在平面外，置 `gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return;`；只对树（`push.timeWind.z > 0.5`），草按 16 m 分块在 CPU 剔除。**不是距离剔除**：视野内任意距离的树都保留，剔除版与「半径 ×1e5 不剔除」版逐像素 maxdiff = 0；
- 输出 `fragTreeType = instanceColor.a`（树类型/草哈希）。

片元着色器（`shaders/vegetation.frag`）写 G-Buffer 四输出：

- `outPosition = vec4(worldPos, 1)`；`outNormal = vec4(normal, 1)`（草法线向 +Y 混 62%、树冠 30%，`outNormal.a = ssaoMask`）；
- `outAlbedo = vec4(albedo, 1)`；`outPBR = vec4(0, roughness, 0, 1)`（草 0.86、阔叶 0.82、针叶 0.84、树干 0.92，metallic 0）；
- `ssaoMask`（`outNormal.a`）：草、接触圆盘 = 0；树的干/冠在相机 150 m 内 = 1，**150 m 外写 0**（决策 248：GTAO 半径 `r.ssaoRadius` 默认 0.5 m，150 m 外 AO 足迹不足 1 像素；`shaders/ssao.frag` 对 `normalSample.w < 0.5` 直接返回 1.0 并跳过 6×6 采样；`shaders/ssgi.frag` 只看 `length(normalSample.xyz)`、不看 `.w`，所以 SSGI 不受影响）；
- **广告牌树**（`push.timeWind.z > 1.5`，最先判断，决策 250）：法线向 +Y 混 40%；`textureParams.y > 0.5`（impostor 图集已烘焙）时 `h = clamp(fragLocalY, 0.0, 1.0)`、`atlasUV = vec2(fragUV.x, mix(0.499, 0.004, h))`，采 `treeImpostorAtlas(atlasUV)`，`tex.a < 0.40 discard`（裙边段 `h = 0` 恒取图集最底行 = 树干基像素，向下拉成树干柱补粗 LOD 缝隙）、`shade = mix(0.78, 1.06, smoothstep(0.0, 0.60, h))`、`back = pow(clamp(dot(viewDir, -sunDir), 0.0, 1.0), 2.0)`、`albedo = tex.rgb * shade * (0.94 + 0.24 * back)`（图集已含烘焙的冠层明暗/朝上项与树皮，无每株色偏）；图集未就绪时程序化剪影（`cx = fract(fragUV.x * 2.0) - 0.5`，针叶宽 `0.42 * (1 - h) + 0.03`、阔叶 `0.46 * sin(...)`，`h < 0.18` 或越过轮廓 `discard`）；`roughness = 0.86`、`ssaoMask = 0`；
- **草**：贴图就绪时采 `grassAtlas(fragUV)`，`tex.a < 0.34 discard`，`t = fragLocalY`（0 叶根 → 1 叶尖），
  `albedo = tex.rgb * mix(vec3(1.0), hue, 0.45) * ao * 1.10`（`hue = fragTint / luma` 只做色相偏移、`ao = mix(0.46, 1.0, smoothstep(0, 0.42, t))`），
  叶尖偏黄 + 逆光 `back = pow(dot(viewDir, -sunDir), 3)`，法线向 +Y 混 35%、`ssaoMask = 0`；
  缺失时回退「格内 5 片程序化披针形叶片」裁形（`localU = fract(fragUV.x * 2)` 内按列哈希定宽窄/弯向）；
  距离淡出：2×2 抖动 + 距离淡出（`fadeStart = push.timeWind.w * 0.84`）；
- **阔叶**：贴图就绪时采 `leafAtlas(fragUV)`，`tex.a < 0.32 discard`，
  `albedo = tex.rgb * shade * mix(0.55, 1.05, up) * (0.90 + 0.42 * back) * mix(vec3(1.0), tintNorm, 0.30)`
  （主色来自真实叶片照片，实例随机色只做 30% 偏色）；缺失时回退 `wq = xz + (y * 0.71, -y * 0.53)` 的
  3 层 value noise（频率 9/23/47）裁形 `sil = r + (0.5-n1)*0.80 + (0.5-n2)*0.40 + (0.5-n3)*0.22 > 0.68 discard`；
- **针叶**：贴图就绪时采 `needleAtlas(fragUV)`，`tex.a < 0.30 discard`，
  `albedo = tex.rgb * shade * mix(0.55, 1.05, up) * (0.88 + 0.40 * back) * mix(vec3(1.0), tintNorm, 0.25)`；
  缺失时回退 `edgeDist < 0.10 + needleEdge * 0.38` 的程序化枝缘裁形；
- **树干**：贴图就绪时 `buv = (fragUV.x * 2.0, fragLocalY * 5.0)` 采 `barkAlbedo`（`fragUV.x` 沿几何周向，
  避开 `atan` 的 ±π 接缝），`albedo = tex.rgb * mix(vec3(0.55), vec3(1.0), trunkNorm) * (0.78 + 0.28 * up)`
  再乘根部压暗；缺失时回退周向树皮噪声；
- **接触圆盘**：`if (fall * 0.62 < dither) discard`，`dither = hash21(gl_FragCoord.xy + phase * 31)`，`albedo = tint * 0.22`。

## 6.5 贴图资产（`Resources/Texture/Vegetation/`）

| 文件 | 尺寸 | 来源（CC0，ambientCG） | 用法 |
|---|---|---|---|
| `leaf_atlas.png` | 1024² RGBA sRGB | LeafSet009（6 片单叶裁出后拼成 4 格变体） | 阔叶叶团卡片，2×2 图集每格 512 |
| `needle_atlas.png` | 1024² RGBA sRGB | LeafSet019（3 根针叶枝 + 1 张镜像） | 针叶枝，枝根在格底 v=0、枝梢在格顶 v=1 |
| `bark_albedo.png` | 512² RGB sRGB | Bark012 | 树干与枝（`buv = (uv.x*2, localY*5)`，平铺） |
| `grass_atlas.png` | 1024² RGBA sRGB | Foliage001（9 根草叶列投影切开，每格拼 3–5 根扇面草簇） | 草卡片簇，2×2 图集每格 512，叶根在格底 v=0 |

- 预处理脚本 `tools/PrepareVegetationTextures.py`（`--source` 里放四份 ambientCG `*_1K-JPG.zip`，
  输出字节一致）；颜色向透明区外扩 48 px 防 mip 黑边，裁到 alpha 包围盒再居中；只取 albedo，
  没有 normal/roughness 贴图。
- 图集格选与翻转：`VegetationGenerator` 用簇/枝哈希 `atlasCellOrigin()` 选 2×2 中的一格（`kAtlasCell = 0.5`），
  阔叶卡片再随机翻转 U/V，针叶枝横向只占格宽中间 `kNeedleAtlasStrip = 0.38` 并随机镜像 U。
- **impostor 图集**（`tree_impostor_atlas`，启动时由 `bakeTreeImpostorAtlas()` CPU 光栅化烘焙，不落盘）：512×512 RGBA sRGB，**内容只占上半幅**（行 0..255，等价于 512×256 的 2×1 图集；行 256..511 为空）：左半 256² 为针叶 LOD0 网格、右半 256² 为阔叶 LOD0 网格；广告牌只采 `v ∈ [0.004, 0.499]`（2026-12-23 修正；此前按整幅 512 行映射，见 §6 广告牌分支的裙边说明）；正交投影，世界窗口 `y ∈ [1.5, 0]`（顶→底）、`x ∈ [-0.75, 0.75]`；逐三角光栅化 LOD0 顶点色 `color.rgb × shade(y) × up = clamp(n.y*0.5+0.5)`（与片元叶团/针叶 `shade/up` 项同近似），透明像素做 6 轮颜色扩散填补（防 mip 黑边）；写入 set1 binding 4 `treeImpostorAtlas`，`textureParams.y = 1`。烘焙失败（网格为空/缓冲分配失败）打印 `[Vegetation] impostor bake failed: ...`，图集退回 1×1 白占位、`impostorAtlasReady=false`，广告牌走程序化剪影；
- 缺失回退：`createTextures()` 任一失败 → 四张 1×1 白贴图 + `textureParams.x = 0`，shader 走程序化分支。

## 7. 流送、剔除与性能

`prepareFrame()` 每帧（同一帧号只做一次）：

1. 从 `FrameInfo::settings` 取 `vegetation*` 14 项 + `waterEnabled/waterLevel` 组成 `Params`，并挂生态门 `vegetationBiomeWeight`；
2. `terrainSignature(registry)` 或参数变化时：`waitFarJobs()` → `resetFarCells()` → `chunks.clear()`，地形变化时再作废高度采样器；
   签名 = `terrain.revision` + `terrain.generated` + 地形实体 `WorldTransformComponent::matrix` 的 16 个 float 位模式，
   因此**浮动原点 rebase**（整场景平移，`WorldTransformComponent` 随之更新）或编辑器移动地形都会触发重建（非首帧时打一行
   `[Vegetation] terrain moved | rebuild sampler/chunks/far cells | count=<n>`）；自检在 `originRebaseCount > 0` 且植被开启时要求
   `getTerrainReloadCount() >= originRebaseCount`（决策 247）；
3. 高度采样器只在首帧或地形变化后 `build()` 一次，之后复用；
4. `updateStreaming()`：半径 `max(grassDistance, treeDistance)`，每帧按 **1.5 ms 时间预算**补新进入半径的 16 m 分块（先补最近 1 块，单帧最多 24 块），回收超出 `keepR = R + 32 m` 的分块；
5. `updateFarCells()`：回收已完成作业（收集后一次 `vkDeviceWaitIdle()` 再 `commitFarCell`），最多 8 个在飞作业；`JobSystem` 为空（自检）时每帧同步生成一格；整张远景格队列按距相机由近到远排一次（`buildFarQueue()`）；
6. `buildDrawState()`：仅在 view/projection 矩阵变化、分块/远景格变化或参数变化后重建：
   - 草：**分块球体视锥剔除** + `d² > grassCut²` 剔除（`grassCut = grassMaxDistance > 0 ? grassMaxDistance : grassDistance`）+ 距离分 3 级 LOD（分档仍按 `grassDistance`）+ 远环 `instance.color.a >= keep`（`keep = mix(1.0, 0.22, t)`，t 为 LOD1 边界到 grassDistance 的归一化）；`grassFadeRadius = grassCut` 传给 shader 做 0.84R→R 的 Bayer 网点淡出（流送半径仍是 `grassDistance`，`grassMaxDistance` 只截绘制与淡出）；
   - 近景树：`nearTreeR = min(treeR, treeBillboardDistance > 0 ? treeBillboardDistance : treeR)`，`d² <= nearTreeR²` 的分块树距离分 2 级 LOD（LOD0/1）+ **单株球体视锥剔除**（中心 `y + 0.55 * h`，半径 `0.72 * h`）；不再从远景格挑树进近景缓冲；
   - 远景格（决策 250）：整格视锥剔除后每可见格推 2 个 `FarCellDraw{first, count, kTreeFarLod}`（针叶、阔叶各一，索引缓冲为共享 6 索引 quad，每株 2 三角形）；格内距离 `< nearTreeR` 的实例由 VS 折叠（`push.timeWind.w = nearTreeRadius`），与近景 3D 树按半径互补；`farBillboards` = 广告牌实例数、`farTris = farBillboards × 2`；
7. `uploadInstances(frame)`：仅当 `uploadedRevision[frame] != packRevision` 时 `memcpy` + `vmaFlushAllocation`。

地形高度查询由 `VegetationHeightSampler` 提供（`src/Render/VegetationPass.h`）：`build()` 快照所有
`TerrainComponent + WorldTransformComponent`（world/inverse/halfExtent/HeightField），
用 **32 m 世界网格**索引分块，查询只检查覆盖该格的 1~4 个分块。

实测（`Resources/Scenes/test.scene.json`，`--set r.ui.panels=false --selftest 300`）：优化前 30.9 FPS（32.3 ms）→ 缓存采样器/流送预算/远景静态格后 45.2 FPS → 加 LOD3 后 **52.3 FPS（19.1 ms）**；GPU 总 17.0 ms（Geometry 6.18 / Vegetation 2.15 / PlanarReflection.GBuffer 2.29 / SSAO 1.76 / SSGI 1.66 / Cloud 1.06），每帧三角形 12.65M → 4.87M。无植被基线 64.6 FPS。

第二轮（决策 248，RTR4-KB 19.7 遮挡/视锥剔除 + 19.9 实例 LOD 批量）：GPU 计时拆出植被增量主要在 `Vegetation`（远景树在视锥内也是逐株顶点处理）与 `SSAO`（树冠像素全屏跑 6×6 GTAO，`r.gtao.directions=6 / r.gtao.steps=6`），草只约 +0.5 ms。加入顶点着色器实例级球体视锥剔除 + 150 m 外树退出 SSAO 后（`--selftest 200`，`--gpu-timing-csv`，同批对照关闭植被）：
- 视点 B `-5400,120,-500,0.15,0.9`：关植被 57.56 FPS / 15.20 ms → 开植被 48.41 FPS / 18.01 ms（+2.81 ms：Vegetation 0.99、SSAO 1.16、SSGI +0.08）；
- 视点 D `-5400,75,-700,0.04,0.9`（林内）：关植被 63.48 FPS / 13.60 ms → 开植被 52.33 FPS / 16.63 ms（+3.03 ms：Vegetation 1.44、SSAO 1.53）；
- 改前同脚本测得全开比关植被多约 +6.56 ms（B：Vegetation 3.20、SSAO ~3.3）。→ 植被净增量约减半到 ~2.8–3.0 ms，帧率损失从 ~35–40% 降到 ~15–19%。
- 曾试把 SSAO 阈值收到 90 m：B 视点 SSAO 1.16→0.99 ms、D 视点基本不变（林内 90 m 内已占满屏），而画面与 150 m 版差 1.2–1.5 万像素（max 34–41）→ 回退到 150 m。
- 金标全量 82/82 PASS（未重录）。

第三轮（决策 250，2026-12-21，用户 m26175「草只渲染离玩家/相机一定距离内的草，树用广告牌代替」）：
- `Resources/Scenes/test.scene.json`（`grassDistance=60`、`treeDistance=180`；新属性 `grassMaxDistance=42`、`treeBillboardDistance=90`）。近景 3D 树只画到 90 m（= `scene.shadows.distance` 默认值，90 m 外本来就没有 CSM 阴影），之外全部是 512 m 远景格上的广告牌；草绘制半径 42 m（流送半径仍 60 m，不会出现「走近才突然长草」的边界空窗）。
- 对照口径：`--set` 不能改场景组件属性，故用 `.tmp/scene_oldveg.scene.json`（把 `treeBillboardDistance` 改 180、`grassMaxDistance` 改 60，其余同）作「旧绘制范围」对照；注意新代码远景格始终是广告牌，所以与决策 248 及更早基线的差别主要在远景网格三角形（~39 万 → ~8.6 万）。
  - 玩家默认相机（`engine.json` 相机 `-395.799,342.825,199.572`，`--selftest 140 --gpu-timing-csv`）：新 47.39 FPS / 2,344,252 三角 / GPU 16.74 ms（Geometry 9.45、PlanarReflection.GBuffer 3.35、Cloud 0.87、Vegetation **0.13**）；旧口径（140 帧）47.18 FPS / 2,352,710 三角 / GPU 16.81 ms（Vegetation 0.12）。`[SelfTest] performance: 200 frames in 4.31717 s (46.3266 FPS)`（决策 248 时同场景 200 帧 4.60 s / 43.43 FPS）。该视角视野内仅 5 棵近景树、0 丛草（`placed | grass=0 trees=5 farTrees=169809 farCells=189 farDraws=112 grassRadius=60 grassFade=42 treeRadius=180 nearTreeRadius=90 seed=2024 chunks=441`）。
  - 林区俯瞰 `-472,290,316,0.14,-0.5796`：新 47.39 FPS / 2,421,858 三角 / GPU 16.47 ms（Geometry 8.16、Refl.GBuffer 2.85、Cloud 2.44、Vegetation 0.18），`drawmix | grassInst=649 grassTris=5192 nearLod1=14 nearTris=5158 farBillboards=77388 farTris=154776`；旧口径 47.54 FPS / 2,446,792 三角 / GPU 16.46 ms（Vegetation 0.19，`nearLod1=107 nearTris=24316`）。差异约 −1% 三角、±0.02 ms GPU（噪声级）。
  - 其他机位：`-520,300,420,0.1,-0.3`（6 树 0 草）45.2 FPS；`-450,300,260,0.08,-0.5`（8 树）49.3 FPS；`-472,290,316,0.05,-0.5796`（203 草 14 树）47.2 FPS。
  - **结论：植被不是当前帧时间的瓶颈**（`Vegetation` GPU 0.12–0.19 ms，较决策 248 的 0.27–0.99 ms 再降；远景树三角降约 78%）。同视角 GPU 大头是 `Geometry`（单块地形 LOD0，8.2–9.5 ms）与 `PlanarReflection.GBuffer`（重画同一地形，2.9–3.4 ms），其次 `Cloud`（0.9–2.4 ms）。参考（同一 exe、玩家默认相机、`--set r.terrain.singleChunkLodRatio=X`）：40（默认）47.93 FPS / GPU 16.53 ms（Geometry 9.29、Refl.GBuffer 3.30）→ 20：55.45 FPS / 13.03 ms（6.74 / 2.39）→ 16：55.43 FPS / 13.12 ms → 14：57.73 FPS / 12.29 ms（6.29 / 2.11）→ 10：60.62 FPS / 11.61 ms；`.tmp/cmp_B.png` 目检三档地形几乎无差别。该 CVar 默认值本次**未改**（决策 249 约定 40），需要时用 `--set r.terrain.singleChunkLodRatio=14` 或改默认。
- 视觉：`.tmp/perf_a.png`（默认俯瞰）、`.tmp/bb_a.png`（林区）、裁剪 `.tmp/crop_bb_right.png` / `.tmp/crop_bb_mid.png`：近景 3D 针叶/阔叶细腻，中远景广告牌树有干有冠、色系接近、过渡无跳变（impostor 略亮一点，可接受）；日志 `[Vegetation] textures | leaf_atlas=external needle_atlas=external bark=external grass_atlas=external impostor=baked`。

日志：`[Vegetation] meshes | grassVerts=... coniferVerts=... broadleafVerts=... grassLods=3 treeLods=4 maxGrass=65536 maxTrees=16384 maxFarTrees=327680`、
`[Vegetation] treeLod N | coniferTris=... broadleafTris=...`（每级 LOD）、
`[Vegetation] textures | leaf_atlas=... needle_atlas=... bark=... grass_atlas=... impostor=baked|fallback`、
`[Vegetation] placed | grass=... trees=... farTrees=... farCells=... farDraws=... grassRadius=... grassFade=... treeRadius=... nearTreeRadius=... seed=... chunks=...`、
`[Vegetation] first draw | grass=... conifers=... broadleaf=... draws=... farTrees=... farDraws=...`、
`[Vegetation] drawmix | grassInst=... grassTris=... nearLod0=... nearLod1=... nearTris=... farBillboards=... farTris=...`（绘制构成变化时打印：草 / 近景 3D 树 LOD0-1 / 远景广告牌的实例与三角形数，决策 248/250）；`[Vegetation] impostor bake failed: ...`（烘焙失败回退）。
`[Vegetation] terrain moved | rebuild sampler/chunks/far cells | count=<n>`（地形实体世界矩阵变化：rebase / 编辑器移动地形，决策 247）。

## 8. 已知边界

- 树投 CSM（每级联 4 draw），草不投影；树根接触圆盘是近似兜底。
- 不进入 **PlanarReflection**：水面倒影里没有植被。
- 网格仍是程序化生成（无外部模型）；贴图只有四张 albedo 图集（草簇 / 叶片 / 针叶 / 树皮，无 normal/roughness）；
  草卡片是竖平面（4 张交叉），低角度斜看会露片；alpha cutout 是 1-bit 硬边，无 alpha-to-coverage、无透光贴图；
  贴图缺失时整体回退程序化裁形。
- 无 alpha-to-coverage、无虚拟纹理/风场贴图；风是正弦 + 阵风项。
- 草/树的颜色是实例色 × 组件颜色，生态门控只做「长/不长 + 概率」，没有物种谱系。
- 只长在 `TerrainComponent` 上；体素世界的地面不会自动长草/树。
- 分块按参数/种子生成，切 `seed` 或调密度会重生成所有分块（当帧一次峰值）；相机快速
  移动时按 1.5 ms 预算补块，边界处可能出现若干帧的植被空窗。
- 近景树（< 150 m）仍全量跑 6×6 GTAO（决策 248 保留近景 AO 观感）；未做 HZB 遮挡剔除、屏幕误差 LOD 阈值、限时 LOD；
- 远景树全部是广告牌（决策 250）：固定竖立、绕 Y 轴朝相机（俯视时仍是竖片，不随俯仰倾斜）；只有顶部小幅风摆、无逐株色偏；无 CSM 阴影（`treeBillboardDistance` 之外的树不进阴影，`recordShadow` 只画近景 3D 树 LOD0/1）、不进平面反射；impostor 图集启动时由 LOD0 网格烘焙一次（512²，每格 256²，正交正面单图，无视角变化/无 mip 链细节层次，靠图集自身 mip）；烘焙失败回退程序化剪影；广告牌带 `0.65 × treeH` 的向下裙边（恒采图集最底行树干基像素、向下拉成树干柱），只用来补 `treeBillboardDistance` 之外粗 LOD 地形削低山脊造成的缝隙（≤3.5 m / ≤6.7 m），平地与山坡被地形深度遮挡（2026-12-23 修正）；
- 草 `grassMaxDistance` 截断表现为 0.84R→R 的 Bayer 网点淡出，若把 `grassMaxDistance` 调到明显小于 `grassDistance`，淡出带会变窄、远端草更硬（仍在 R 处彻底消失）；
- 远景格粒度 512 m：格内全树同一广告牌，视锥剔除按整格做；全岛远景树静态缓冲上限 327680 株（当前场景约 17.7 万株，约占 54%），VS 仍逐株跑一次折叠判断；
- 树网格 LOD2/LOD3 仍生成并上传，但已不用于绘制（保留给自检/日志）；

## 9. 相关文件

- `src/Vegetation/VegetationGenerator.{h,cpp}`：分块放置、生态门控回调接口、草/针叶/阔叶三套网格与 LOD；
- `src/Render/VegetationPass.{h,cpp}`：分块流送、视锥剔除/LOD 打包、可见/阴影管线、地形采样与生态门实现；
- `shaders/vegetation.vert/.frag`：实例变换、逐株连续哈希、风摆、叶片/叶团/针叶裁形、G-Buffer 输出；远景广告牌 quad 生成（vert）与 impostor 采样（frag）（决策 250）；
- `shaders/vegetation_shadow.vert` / `shaders/vegetation_shadow.frag`：树实例 CSM 深度 pass（与可见 shader 同形态随机；片元 alpha cutout + 接触盘剔除）；
- `tools/PrepareVegetationTextures.py` + `Resources/Texture/Vegetation/{leaf_atlas,needle_atlas,bark_albedo,grass_atlas}.png`：CC0 贴图预处理与入库；
- `src/Render/ShadowPass.{h,cpp}`：调用 `prepareShadow`/`recordShadow`；
- `src/Scene/SceneComponents.{h,cpp}`：`scene.vegetation` 的注册/同步/存读；
- `src/Scene/Scene.{h,cpp}`：`sampleTerrainOnlyGroundHeightWorld()`；
- `src/Core/FrameInfo.h`：`EngineSettings::vegetation*` 14 个字段（含 `vegetationGrassMaxDistance`、`vegetationTreeBillboardDistance`）。
