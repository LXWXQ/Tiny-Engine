---
id: systems/rocks-ponds
title: 地形岩石与池塘
type: system
scope: src/Render/RockGenerator.{h,cpp}, src/Render/RockPass.{h,cpp}, src/Render/PondGenerator.{h,cpp}, src/Render/PondPass.{h,cpp}, src/Scene/RockCollision.h, src/Scene/SceneRocks.cpp, shaders/rock.{vert,frag}, shaders/pond.{vert,frag}
read-when: 改岩石/池塘的分布、外观、LOD、流送与调参，或排查石头不出现/靠近后消失、石头种类单调、池塘太少/太单调、池塘长在海上、树石长在水里
size: ~140 行
updated: 2026-12-24
---

# 地形岩石与池塘

F6-08 岩石、F6-09 池塘都是**纯程序化散布**，不摆实体：各挂一个 **Scene scope 组件**
（`scene.rocks` / `scene.ponds`），由 `SceneComponents` 同步进 `EngineSettings`，默认关闭
（`rocksEnabled = false` / `pondsEnabled = false`），加进场景组件列表才生效。

## 1. 岩石（RockPass）

`RockPass::addToGraph` 把 `Rocks` pass 接在 **GeometryPass 之后、VegetationPass 之前**：
LOAD G-Buffer 五张颜色（position/normal/albedo/pbr/velocity）+ 深度，写深度开；之后和地形/植被
共用同一套 SSAO、级联阴影、SSGI、延迟光照与雾。

- **网格**：`RockGenerator::buildMeshes` 启动时生成 **12 个变体**（`rock::kRockVariantCount = 12`）
  × 2 级 LOD。LOD0 = 1 次细分的二十面体（42 顶点 / 80 三角形）；LOD1 = 原始二十面体
  （12 顶点 / 20 三角形），切 LOD 距离 `rock::kLod0Distance = 55 m`。
  `specForVariant`（`RockGenerator.cpp:147-164`）给每个变体不同的三轴拉伸/噪声频率/幅度/种子/
  特征开关（`ridges` 竖向棱、`layered` 横向层理、`facet` 噪声量化为台阶形成棱角切面、`lobe` 双峰鼓包）
  与基础色调 `tint`、半径倍率 `scaleMul`：
  0 圆石（灰）、1 卵石（暖褐）、2 扁平板岩（`scaleMul=1.05`）、3 层理石（0.78）、4 棱角碎石、
  5 双峰石、6 长条石（竖直拉伸）、7 尖石/立石（0.80，陡坡多）、8 压顶岩（扁宽）、9 方正切石（褐）、
  10 苔石（偏绿）、11 层叠棱角巨块（0.88）。底部压平到 `y = -0.42`（约 42% 半径埋进土里防悬空），
  顶点色烘焙竖向 AO。
- **贴图**：`Resources/Texture/Rock/rock_a_{albedo,normal}.png`（ambientCG Rock058）与
  `rock_b_*`（Rock030），法线贴图 alpha 存粗糙度；加载失败回退 1×1 白贴图并在日志打印
  `[Rocks] texture load failed`。`variantTextureSet(variant)` 把 12 个变体分到 A/B 两套贴图
  （1/2/4/9/10 → B 套，其余 → A 套）。`shaders/rock.frag` 用世界空间**三平面映射**
  （`kTexScale = 0.55`，每 1.82 m 铺一次）+ whiteout 法线混合。
- **散布**：`RockGenerator::generateCell` 按 64 m 格（`rock::kCellSize = 64`）确定性哈希。
  每格期望数 `expected = density * (64*64/1000)`；`candidates = ceil(expected + 0.5)`，
  每个候选以 `chance = expected / candidates` 的概率保留。逐候选筛选：
  `ground()` 失败（无地形或落在池塘内）丢弃；`gy < waterLevel + 0.2` 丢弃；
  用 4 个 ±1.5 m 邻点求坡度，`slope > 0.80`（悬崖）丢弃。
  变体按加权表抽取（`RockGenerator.cpp:323-338`）：平缓地面 `kFlatWeights` 以圆石 0.16 / 卵石 0.11 /
  棱角碎石 0.10 为主，陡坡（`slope > 0.28`）用 `kSteepWeights` 偏向立石 0.15 / 层理石 0.15 /
  板岩 0.13 / 双峰石 0.11。
  半径 `mix(minScale, maxScale, pow(hash01, 2.0)) * spec.scaleMul` —— 大多数是小石块，偶尔 2~3 m 级大石；
  另有三轴拉伸（x/z 0.86~1.14、y 0.82~1.18）、随机朝向、明暗（0.74~1.06）× 变体色调 `tint` + 冷暖偏移 ±10%；
  变体编号存在实例 `color.a`（打包时按变体/贴图套分桶，着色器不读）。
- **流送 / 剔除**：`RockPass::prepareFrame` 维护相机周围格缓存（`cells` map），每帧最多生成
  `kCellsPerFrame = 48` 格；保留半径 `keepLimit = drawDistance + 2 * kCellSize`，远处旧格丢弃。
  每格包围球取**格中心 + 四角地形高度**的上下界（`cell.center.y = (minY+maxY)/2`，
  `radius = 64*0.7072 + (maxY-minY)/2 + maxScale*2.2 + 1`，`RockPass.cpp:429-431`）—— 不能假定
  `y = 0`，否则高山上的格会被视锥保守剔除误杀（曾导致 138 格只剩 7 块可见石）。
  **视锥平面必须归一化**（`RockPass.cpp:29-37` 在 `makeFrustum` 后逐平面 `plane /= length(xyz)`）：
  Gribb-Hartmann 抽出的左右/上下平面长度是 2~3，未归一化会把近处球误剔除 → 症状是岩石离相机太近
  就整块消失（≈10 m 内）。格先过视锥保守测，实例再过距离（`drawDistance`）与球测（半径
  `scale * 2.0 + 1`）；按 (变体, LOD) 分桶后按帧槽 memcpy 进 host 可见实例缓冲
  （`kMaxInstances = 4096`，`vmaFlushAllocation`），每桶一条 `vkCmdDrawIndexed`，实例缓冲在 binding 1
  （步进 48 字节）。岩石不投入 CSM 阴影、不进平面反射，速度输出 0。
- **日志**：`[Rocks] meshes | verts= indices= variants= lods= maxInstances=`、
  `[Rocks] textures | rock_a=external|fallback ...`、
  `[Rocks] placed | instances=<可见> cells=<缓存格> batches=<桶数> generated=<本帧新格>`。

## 2. 池塘（PondPass + PondGenerator）

`PondPass::addToGraph` 在 `pondsEnabled` 时注册两个 Pass：**`Ponds.SceneCopy`**（把 `hdrScene` 等比缩到
半分辨率 `Ponds.SceneCopy.FrameN`，供片元采样湖底与屏幕空间反射）和 **`Ponds`**（接在 **WaterPass 之后**；
LOAD `hdrScene` + G-Buffer 深度、写深度关，前向混合 SRC_ALPHA / ONE_MINUS_SRC_ALPHA，无剔除）。
`r.ponds.screenReflection`（默认 true）关闭或半分辨率副本不可用时退回「环境图反射 + alpha 混合」；
`r.ponds.planarReflection`（默认 true，决策 254）打开混合反射：`PondPass::selectMirrorLevel()` 在 夜间/暴风雨气候带（决策 257）经 `ambientScale` 压暗水体散射、高光、泡沫与环境反射，并把散射色从青绿拉向冷蓝（`nightness`），所以同一条池塘着色在白天/夜晚表现不同但白天数值不变。
`prepareFrame` 里挑出相机附近（`reach = radius * 1.6 + 70 m`、得分 `dist - radius`、相机须高于水位 0.15 m）
的池塘水位交给 `ReflectionPass::prepareFrame(..., waterLevel)` 当本帧镜面水位；只有
`frameInfo.planarReflectionActive && |frameInfo.planarReflectionLevel - basin.level| < 0.08 m` 的池才在
片元里使用平面反射（`push.render.z = 1`），其余池退回环境图 + SSR（海面在同一帧被池塘占用镜面水位时
也自动退回 SSR）。`pondsEnabled=false` 时日志 `[Ponds] disabled` 且不注册 pass；首帧日志
`[Ponds] first draw | ponds=.. vertices=.. indices=.. rippleStrength=.. sceneCopy=on/off mirrorLevel=.. planarActive=on/off`。

- **找盆地**（`PondGenerator::findBasins`）：在地形高度采样器上按约 24 m 粗网格找高于海平面的局部低点候选
  （`score < 0.12` 丢弃，候选池上限 `1200u`）→ 1.5 m 步长沿最陡下降到底得洼底 `h0` → 以「水位 → 放射状
  连通面积」单调函数二分到目标等效半径（`minRadius..maxRadius`，水深上限 `maxDepth`，水位须高于地形
  `waterLevel + 0.55 m`）→ 周围 `kSegments = 56` 条射线求水陆交界半径 `boundary[θ]`；面积不够 / 溢出到
  开放地形 / 太浅的候选丢弃。最多 `kMaxPonds = 192` 个；目标半径
  `targetR = minR + (maxR - minR) * pow(pick, 1.45)`（小池偏多），与已接受盆地的间距
  `need = (basin.radius + targetR) * 1.08 + 7 m`。
- **溢流口（最低岸脊）限制**（决策 256）：水位不能高过洼地的最低岸脊，否则会顺一侧低沟 / 缓坡漫出几十米，
  56 条射线在那侧找到远处谷壁，同心环网格从塘心拉出「像运河」的尖长楔形。`rimHeight(θ)` 沿每条射线以
  1.25 m 步进到 `maxR * 1.44`，记录洼底之上的最高点 `peak`，地形自 `peak` 回落 ≥ 0.35 m（且
  `peak > bottom + 0.25 m`）即判为翻过岸脊并返回该 `peak`（一路不回落返回 `1e30`）；`spill = min(rimHeight(θ))`，
  只要 `spill - 0.08 m` 低于当前水位就把水位压到它以下重解面积 / 岸线（最多 2 次尝试；压完低于 `minLevel`
  或深 < 0.40 m 则丢弃）。没有更低岸脊可压（封闭洼地）时 `aspect = boundaryMax / eqRadius ≤ kHardShoreAspect (2.4)`
  才接受；压过之后仍 `aspect > kMaxShoreAspect (1.9)`（地形本身是长沟）丢弃。默认场景 128 池实测：
  `boundaryMax / radius` 中位 1.50 → 1.40、最大 3.67 → 2.19；岸线紧致度 `4πA / P²` 最小 0.31 → 0.68
  （旧版 10 个 < 0.5 的尖楔消失），个别泄漏池水位被压到溢出点以下后自然收成紧凑池塘。
- **形状/配色多样性**：每个池由 `styleHash` 派生：岸线 2f 不规则项叠加椭圆拉伸 `elong ∈ [0.42, 1]`，
  `shrink = clamp((1 - amp1·wave - amp2·(wave-0.7)) * ell, 0.30, 1)`，叠多次谐波得到非圆、可拉长 /
  带凹岸的轮廓；`boundaryMax = max(boundary[])` 供水陆互斥判定外接范围。9 套配色
  （`kShallowShifts[9]` / `kDeepShifts[9]`）：0 默认青绿、1 湛蓝、2 翠绿、3 幽蓝深潭、4 高原乳黄、
  5 浅碧、6 墨青、7 天青冰川、8 橄榄绿；整体增益 `gain = 0.88 + 0.30·hash`；每池另有
  `rippleScale ∈ [0.55, 1.55]`、`clarityScale ∈ [0.65, 2.0]`。
- **水位抬升**：盆地水位 `basin.level = level + kWaterLift`（`PondGenerator.h`，`kWaterLift = 0.18 m`），
  岸线判定、`depth`、网格顶点高度、片元 `pond.w` 都用抬升后的水位，避免与地形表面共面闪烁，也让极浅水
  提前收窄透出沙泥底。
- **网格**（`buildMesh`）：每个盆地中心 1 点 + `kRings = 6` 圈 × 56 段 = 337 顶点 / 1848 索引；
  最外圈比等值线多伸 `kShoreSkirt = 1.5 m` 埋进岸里，深度测试自然裁出不规则岸线；顶点高度 =
  `basin.level`（`pond.vert` 里再加 `push.render.y` 抬升，当前恒为 0）。一次上传到静态 vb/ib。
- **重建条件**：`prepareFrame` 对 `terrainWorldSignature` 与 `pondSignature(settings)` 做哈希签名，
  变化才 `heightSampler.build` + `rebuildPonds`（`findBasins` + `buildMesh` + `uploadMesh`）；
  水面时间 `timeSeconds += min(max(frameTime, 0), 0.1)` 驱动波纹。
- **绘制**：每个盆地一次 `vkCmdPushConstants`（96 字节 `PushConstantData`，与 `shaders/pond.frag` /
  `shaders/pond.vert` 的 `PondPush` 块一致：`params(time, rippleStrength, fogStart, fogDensity)` /
  `pond(centerX, centerZ, radius, level)` / `shallow(rgb, clarity)` / `deep(rgb, 0)` /
  `screen(1/copyW, 1/copyH, sceneCopyReady, maxReflectDist)` / `render(waveScale, waterLift, planarReady, 0)`；
  shallow/deep 已乘配色位移与 gain，`clarity = shallowColor.a * clarityScale`，
  `waveScale = clamp(radius * 0.022, 0.45, 1.6)`，`maxReflectDist = clamp(radius * 4.5 + 30, 55, 320)`）+
  `vkCmdDrawIndexed`。管线开负向深度偏移（`depthBiasConstantFactor = -8`、`depthBiasSlopeFactor = -1`），
  掠射角下也稳定压过底床。
- **片元**（`shaders/pond.frag`，set0 binding0 GlobalUbo / 1 environmentMap / 2 inPosition / 12 reflectionMap /
  14 waterNormalMap；set1 binding0 sceneSource）：
  1. **涟漪法线**：三层 `waterNormalMap`（长涌 22 m / 中波 8.5 m / 风纹 3.1 m，按 `waveScale` 缩放）叠加
     `gradient * amp`（`amp = 0.17 * ripple * detailFade * gust`，`detailFade` 在 90–420 m 淡出），
     `N = normalize(vec3(g.x, 1, g.y))`；
     1b. **粗糙度**（决策 254）：`textureQueryLod(waterNormalMap, uvA/B/C)` 取各级实际 mip，丢失的坡度能量
     `lostSlope = smoothstep(2.2, 5.5, lodCoarse) * 0.75 + smoothstep(2.8, 6.5, lodFine) * 0.25`，
     `roughness = clamp(sqrt(lostSlope^2 * 0.006) * 7 + smoothstep(80, 900, dist) * 0.22 + 0.018 + 0.010 * ripple,
     0.02, 0.42)`、`roughNorm = smoothstep(0.03, 0.55, roughness)`，只用于反射模糊、SSR 衰减与高光展宽；
  2. **厚度**：`thickness = bedDistance - waterDistance`（`inPosition` 底床沿视线距离，无底床时 64 m），
     `clarity = clamp(shallow.a, 0.05, 4)`，`depthFactor = 1 - exp(-thickness * clarity * 0.62)`；
  3. **散射与吸收**：配置里的水色是显示色（sRGB），先解码再乘散射增益
     `shallowLin = pow(shallow, 2.2) * 0.60`、`deepLin = pow(deep, 2.2) * 5.5`（对齐海面 `water.frag` 的线性
     水体亮度 `≈(0.05, 0.16, 0.17)` / `≈(0.016, 0.06, 0.075)`，决策 254）；
     `scatterColor = mix(litDeep, litShallow, exp(-thickness * clarity * 0.72))`
     （`litDeep = deepLin * (0.55 + 0.45 sunUp)`，`litShallow = shallowLin * (0.55 + 0.45 sunUp)`，
     `sunUp = clamp(L.y, 0, 1)`）；
     `kAbsorb = vec3(2.40, 1.05, 0.70) * clarity` → `transmittance = exp(-thickness * kAbsorb)`；
  4. **折射湖底**（`sceneCopy` 可用时）：`refract(-V, N, 1/1.333)` 与底床平面 `min(scenePos.y, level - 0.06)`
     求交投影回屏幕，偏移限 ±3.5% 并随 `smoothstep(0, 0.45, thickness)` 淡出；候选采样点须满足
     `probe.y < level - 0.03 && probeDistance > waterDistance + 0.01`（水面以上的岸 / 树不采）；
     `sceneSource` 三次旋转偏移平均柔化；湿湖底 `mix(vec3(bedLum), bedSample, 0.25) * (0.60, 0.65, 0.62)`，
     极浅水（`shallowTint = 1 - smoothstep(0.12, 0.60, thickness)`）按 `0.72 * shallowTint` 混入沙泥色
     `(0.40, 0.36, 0.28) * (0.55 + 0.85 bedLum)`，再 `mix(..., scatterColor * 0.90, 0.32)`；
     `through = bedColor * transmittance + scatterColor * (1 - transmittance)`；
  5. **反射**：`R = normalize(max(reflect(-V, N).y, 0.02))`；环境图按粗糙度梯度模糊
     （`reflectionBlur = 1 + roughness * 14`）采 `environmentMap` 得 `envReflection`；
     **平面反射**（`planarOn = push.render.z > 0.5`，决策 254）：与海面同一套法线扰动
     `reflectionUV = clamp(screenUV + N.xz * (0.0015 + roughness * 0.006), 0.001, 0.999)`，以
     `1 + roughness * 16` 倍屏幕足迹梯度采 binding 12 `reflectionMap`（映出天空、云、岸树、山）；
     否则（`hasSceneCopy` 时）走**屏幕空间反射**：沿 `R` 最多 32 步（`tRay` 从 0.30 起、步长
     `max(0.45, tRay * 0.155)`、上限 `maxReflectDist`，起点 `origin = fragWorldPos + N * 0.05`），每步投影到
     屏幕采 `inPosition` 得 `delta = rayDist - hitDist`；**过零检测**（`prevDelta <= 0 && delta > 0`，或首个
     采样点 `delta < thick`）即判命中，在两采样 UV 间线性插值，
     `ssrWeight = edgeFade(hitUV) * (1 - smoothstep(maxDist * 0.62, maxDist, tRay)) * (1 - smoothstep(0.20, 0.55, roughness))`，
     `sceneSource` 命中点周围 4 点（±1.6 texel）平均柔化 → `reflection = mix(envReflection, ssrColor, ssrWeight)`；
     两种来源都做**暗反射提亮** `reflection = mix(reflection, envReflection, 0.34 * (1 - smoothstep(0.04, 0.22, luma)))`；
     `color = mix(through, reflection, fresnel)`，`fresnel = clamp(0.02 + 0.98 (1 - NdotV)^5, 0, 1)`；
  6. **高光 / 闪烁 / 泡沫**：紧致高光 `pow(NdotH, mix(900, 28, softness)) * mix(5.0, 0.6, softness)` +
     宽光晕 `pow(NdotH, mix(120, 8, softness)) * mix(0.055, 0.28, softness)`（`softness = roughNorm`，决策 254
     让高光随粗糙度展宽）；闪烁
     `smoothstep(0.76, 0.92, sparkleNoise) * pow(NdotH, 28) * ripple * (1 - smoothstep(25, 110, dist))`；
     岸线泡沫 `1 - smoothstep(0, 0.34, thickness)` 叠噪声 + `thickness < 0.07 m` 白边，40–140 m 淡出；
     距离雾与海面同公式（颜色取环境图地平线）；水下相机（`camPos.y < level - 0.02`）退化为带吸收的深色玻璃；
  7. **alpha**：`sceneCopy` 可用时 `smoothstep(0, 0.07, thickness)`（岸线 7 cm 内硬件混合抗锯齿），
     否则旧式 `mix(0.40, 0.95, depthFactor) + fresnel * 0.45`（≤0.985）；最后 `max(alpha, foam * 0.88)`。

## 3. 水陆互斥（植被 / 岩石避水）

`pond::insidePond(basins, x, z, groundY, margin)`：`reach = max(basin.boundaryMax, basin.radius) + margin`，
距离在 `reach` 内时按扇区（`slot = round(angle / (2π/56)) % 56`）取 `boundary[slot] + margin` 作为该方向
水陆交界半径，`dist <= limit` 即在水体内。`groundY` 仅为签名保留：判定不再看地面高度 —— 岸线等值线
来自同一高度场，贴着岸线的树 / 草 / 石若按「地面高于水位」豁免就会长进水里，所以统一按水平轮廓排除。
`VegetationPass` 在 `prepareFrame` 用与 PondPass 相同的 `pond::findBasins` 结果填充 `pondBasins`，
近处草块 / 近景树生成、远景格异步 job、`sampleVegetationGround` 都套这一判定；`RockPass` 的 `ground`
lambda 同样排除池塘内的点。

## 4. 调参（场景组件）

| 组件 | 属性（默认值） |
|---|---|
| `scene.rocks` | `enabled=true` / `density=2.0`（每 1000 m² 岩石数）/ `drawDistance=320` m / `minScale=0.32` m / `maxScale=3.2` m / `seed=7919` |
| `scene.ponds` | `enabled=true` / `count=128`（0..192）/ `minRadius=6` m / `maxRadius=85` m / `maxDepth=6` m / `rippleStrength=1.0` / `seed=7919` / `shallowColor=(0.30, 0.52, 0.45, 1)` / `deepColor=(0.05, 0.16, 0.17, 1)` |

以上为 `FrameInfo.h` 默认值，`Resources/Scenes/test.scene.json` 的 `scene.rocks` / `scene.ponds` 与之相同。
`count` 只是上限：实际数量受地形洼地质量与间距约束（`test.scene.json` 当前 128 个全部落位，半径
4~46 m，深度 0.4~6 m）。`findBasins` 在 128 个池塘时启动多耗约 1.5 s。

## 4.5 碰撞与射线（决策 261）

散石不是实体，但玩家看得见的每块石头都有碰撞与命中判定（2026-12-24，决策 261）：

- **同一个散布**：`src/Scene/SceneRocks.cpp` 的 `RockCollisionField` 调 `rock::generateCell(cx, cz, rock::Params, ground, instances)`，
  参数（密度 / 尺度 / 种子）与 `RockPass` 逐字相同，地面回调同样用高度场 + 避水，所以碰撞石与渲染石一一对应（`test.scene.json` 实测 169 块）。
- **每块一个世界 AABB**：`RockGenerator` 给每个变体记 LOD0 压平后的 `Bounds`（`rock::variantBounds(variant)`），
  乘实例 `scale` 与拉伸 `(rotationTint.y, z, w)`、绕 Y 旋转 `rotationTint.x` 后取轴对齐盒；顶面高出地面不足
  `0.10 m` 的石头（`kMinExposedHeight`）不产生碰撞盒，避免碎石卡脚。
- **格缓存**：按 64 m 格惰性生成，LRU 上限 `192` 格（`kMaxCachedCells`）；地形签名或
  `scene.rocks` / `scene.ponds` 参数签名变化时整体重建（含池塘盆地，用于避水）。
- **查询**：`Scene::collectRockBoxes` 供角色 `collectCollisionBoxes` 收集（胶囊被石头挡住、可站到石顶）；
  `Scene::raycastRocks` 用 XZ 平面 2D DDA 逐格做 slab（最多 64 格），由 `Scene::traceRay` 在模型分支前调用，
  表面位 `TraceSurface::Rock = 1u << 3`（`Combat::fireRay` 已包含）。
- **限制**：每块石头只有一个 AABB，没有逐三角形 / OBB 碰撞，斜看时会比外形略早挡住，可站立的顶面是平的；
  LOD 切换不影响碰撞（永远用 LOD0 包围盒）；敌兵不受石头阻挡（只挡玩家与子弹射线）。

## 5. 已知限制

- 岩石不进 CSM 阴影贴图、不进平面反射、velocity = 0（TAA 不感知运动）；LOD 切换无过渡。
- 平面反射同一时刻只有一张（一个镜面水位，跟随相机附近最近的那口池塘，决策 254）：同屏其余池塘走
  环境图 + SSR（半分辨率场景副本、最多 32 步、无 mip 链，靠 4 点邻域平均柔化；屏幕外内容不在倒影里）；
  镜面水位切换时该池可能沿用上一帧反射图直到下一帧刷新（0.08 m 容差门控保证不错贴）。
- 平面反射图 0.35× 分辨率、每 2 帧刷新（决策 252/254），近看掠射角倒影偏软、快速转头滞后 1 帧；反射模糊靠
  `textureGrad` 梯度偏移（反射色目标无 mip 链），高粗糙度远处细节仍偏锐。
- 水色按显示色解码（`pow(c, 2.2)`）后乘经验散射增益（`shallowLin * 0.60`、`deepLin * 5.5`，决策 254），
  不是物理单位；要调亮/调暗改这两处或 §4 的场景组件配色。
- 折射只在半分辨率副本上偏移 ±3.5%，底床判定依赖 G-Buffer 位置缓冲。
- 水体网格高度固定为盆地水位 + `kWaterLift`；岸线等值线按 CPU 高度场采样，与渲染地形（瓦片 / LOD 网格）
  有约一个采样步长的差异，极陡岸或瓦片 LOD 切换时岸线可能有细微偏移（重建签名含地形签名）。
- 池塘 / 岩石只在有地形（`TerrainComponent`）时工作；无地形时直接返回。
- 调试截图注意：`--camera px,py,pz,pitch,yaw` 的 pitch/yaw 为**弧度**、且 **pitch 为正才是向下看**；
  不传 `--camera` 会沿用 `config/engine.json` 里保存的上次相机位姿。
