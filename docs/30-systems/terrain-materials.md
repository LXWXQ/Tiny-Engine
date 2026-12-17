---
id: systems/terrain-materials
title: 地形材质与 Set2
type: system
scope: src/Render/TerrainMaterial.*, GeometrySystem::terrainShadingRange, DescriptorManager 的 terrain sets, shaders/mrt.frag 的 terrainMode, Resources/Texture/Terrain/
read-when: 改地形 Set2 纹理布局、材质集加载/回退、八层 PBR 混合、Surface Style 或材质切换统计
size: ~95 行
updated: 2026-12-17
---

# 地形材质与 Set2

## 1. 这篇解决什么

地形不是普通 PBR 材质：它用独立描述符集（Set2）承载八层地表纹理（四层基础 + 四层气候/湿度层），在片元着色器里
按高度/坡度/气候噪声混合。这篇说明 Set2 的固定布局、四套材质集怎么加载和回退、切换材质时
重新绑定的代价，以及着色器地形分支的混合顺序。网格与 LOD 见
[terrain](terrain.md)。

## 2. Set2 布局

地形材质使用独立的 **set 2**，共 24 个固定 `sampler2D`（`DescriptorManager::kTerrainLayerCount = 8`）：

| binding | 内容 |
|---|---|
| 0~7 | 沙地 / 草地 / 岩石 / 雪 / 泥土 / 森林 / 砾石 / 枯草 albedo |
| 8~15 | 同顺序 tangent-space normal |
| 16~23 | 同顺序 packed height(R) + roughness(G) |

`DescriptorManager::createTerrainLayout()` 声明 24 个 binding，全部带
`UPDATE_AFTER_BIND | PARTIALLY_BOUND`，layout 也带 `UPDATE_AFTER_BIND_POOL` ——
编辑器切材质集时会在飞行帧中重写 set，缺任一标志就是
`VUID-vkUpdateDescriptorSets-None-03047`。三组绑定的步长由 `DescriptorManager.cpp`
的三条 static_assert 钉死（`terrainAlbedoDryGrass = terrainAlbedoSand + 7`、normal `+15`、
heightRoughness `+23`）；`updateTerrainTextures(set, albedo[8], normal[8], packed[8])`
一次写 24 个，池的 combined image sampler 配额相应从 `maxMaterials * 4 + 144`
提到 `+ 192`（每套 24 个）。

## 3. 四套材质集与加载 / 回退

`TerrainMaterial` 管理最多 4 个材质 set（`kMaxMaterialSets=4`，`kLayerCount = 8`），每个 set 持有
上述 24 张 GPU 纹理（8 albedo + 8 normal + 8 packed height/roughness）；外部
PNG 是每套 32 张源文件。set 0 在启动时从 `Resources/Texture/Terrain/` 加载——
**仓库自带那 32 张**（ambientCG CC0 1K 扫描：Ground054 沙 / Grass004 草 /
Rock058 岩 / Snow010A 雪 / Ground048 泥土 / Ground020 森林地表 / Gravel041 砾石；
枯草 drygrass 没有对应的 CC0 扫描，由 Grass004 的 albedo 保留草叶亮度细节改染成
枯黄（normal/height/roughness 复用 Grass004），albedo+normal 1024、height+roughness 512，
由 `tools/PrepareTerrainTextures.py` 打包，规矩与来源见 `Resources/Texture/Terrain/README.txt`）；
若该目录 32 张 PNG 不全，则生成 8 层 256² 程序化纹理。set 1~3 按需从
`Resources/Texture/Terrain/setN/` 加载，同样要求 32 张齐全，缺任意一张就整套
回退到程序化纹理，避免层间 UV/风格错配。albedo 按 sRGB 加载；
normal/height/roughness 按线性 UNORM 加载；height 与 roughness 在 CPU 侧打包，
因此同一层两张图尺寸必须一致。文件名 / 素材来源 / 打包转换见
`Resources/Texture/Terrain/README.txt` 与 `tools/PrepareTerrainTextures.py`。

八层纹理都以 `tileableMips=true` 上传：CPU 用 2x2 box filter 按纹理尺寸取模生成
完整 mip 链，再整链 `vkCmdCopyBufferToImage`；不再逐级 `vkCmdBlitImage`。blit 在
图像边缘 clamp，会让每个平铺块的 mip 边缘带上不同偏色，远看就是一块块拼布。

## 4. 绑定与切换

`TerrainConfig::materialSetIndex`（0..3）随地形配置写入场景 JSON；仅切换材质
不改变 `geometryEquals()`，不会重建网格。渲染时 Set2 按相邻地形实体的
`materialSetIndex` 变化重新绑定；每帧统计 `terrainMaterialBatches`/
`terrainMaterialSwitches`/`terrainMaterialFallbacks`，非法索引回退 set 0。

## 5. 片元着色器的地形分支

`shaders/mrt.frag` 在真实几何法线写入 G-Buffer 后进入地形分支
（`push.terrainMode != 0`，当前 394~822 行；合批时 `push.terrainBatched != 0`
从 set 3 的实例表读同一组字段）。最坏 42 处 `texture()`（旧四层 25 处）—— 八层
每个采样都由 `layerWeight > 0.002` 的 if 守卫，只看到一两种层的像素不会多付。
顺序是照 UE Landscape 的图层栈重排的：

1. **归一化**：`hRaw = clamp((fragPosLocal.y - tMinY) / max(tHeightRange, 1e-4), 0, 1)`、
   `slopeRaw = clamp(1.0 - worldNormal.y, 0, 1)`。`tMinY` / `tHeightRange` 来自
   `GeometrySystem::terrainShadingRange`（锚在水面，见 [terrain](terrain.md) §7.1）；
   **不要**用每个 chunk 的 `BoundsComponent` 局部范围，否则同一世界高度在 chunk
   边界两侧得到不同权重，出现矩形沙/雪色块。再加两条 fbm 扰动
   （`breakLarge` 43 m 级、`breakSmall` 5 m 级）让层边界离开等高线。
2. **Style 表**（`surfaceStyle`）：每档给 `sandTop`（岸线以上多宽是沙，米）、
   `snowLine`（雪线，米）、`styleRock`、`styleBias`（四层权重偏置）、
   `styleTint`、`styleRoughness`、`styleNormalScale`。Natural 1.1/18、
   Arid 2.4/40、Alpine 0.8/12、Lush 1.0/26。两条兜底：
   `snowLine = max(snowLine, tHeightRange * snowLineFrac)`（分档比例：Natural 0.72、
   Arid 0.90、Alpine 0.60、Lush 0.80；700 m 起伏的 8 km 大世界下 18 m 世界阈值会把
   半张地图盖白，故每档再以高度范围占比封顶）、
   `sandTop = clamp(max(min(sandTop, tHeightRange * 0.12), tHeightRange * 0.008), 0.12, 16.0)` ——
   大起伏（8 km 岛 ~470 m 高差）海滩带约 3.8 m（0.016 的旧值会把沿海低地大范围染成
   沙、远景发白）；小起伏地形仍先按 `min(style, 0.12 * 高差)` 收窄（showcase 200 m /
   3 m 起伏 → 0.36 m；直接取 style 的 1.1 m 会把低地整片染成沙），
   也不会在 1 m 的丘上盖雪。
   **阈值是世界米**（不是归一化 0..1），旧版把 0.06~0.20 当沙、0.78+ 当雪，
   与真实高度范围（lake-valley 距水面 0~31 m）对不上，沙/雪几乎永不出现。
3. **层权重**：`elev = hRaw * tHeightRange` 是离水面的真实米数；
   `elevNoisy = elev + breakLarge * min(3.0, tHeightRange * 0.12) + breakSmall * 0.30`、
   `sandW = 1 - smoothstep(sandTop * 0.25, sandTop, elevNoisy + breakLarge * sandTop * 0.60)`、
   `wetShore = 1 - smoothstep(sandTop * 0.10, sandTop * 0.80, elevNoisy)`（水线以上的湿岸带：
   albedo 向 0.62 压暗、roughness 乘 0.55 且不低于 0.22）、
   `snowBand = max(1.4, tHeightRange * 0.045)`、
   `snowW = smoothstep(snowLine, snowLine + snowBand, elevNoisy) *
   (1 - 0.55 * smoothstep(0.14, 0.42, slopeRaw)) * (1 - smoothstep(0.50, 0.85, slopeRaw))`
   （太陡挂不住雪）、`slopeRockW = smoothstep(0.075, 0.25, slopeRaw + breakSmall * 0.12) * styleRock`
   （约 24° 起裸岩）、`highRockW = smoothstep(0.55, 0.88, hRaw + breakLarge * 0.15) * 0.65`、
   岩露头 `outcropW = smoothstep(0.64, 0.80, climateFine * 0.55 + climateMid * 0.45) *
   smoothstep(0.05, 0.16, slopeRaw + breakSmall * 0.06) * 0.90`（中等坡度上的裸岩斑块；
   climate 三条声明因此排在 rock 之前）、
   `rockW = clamp(max(max(slopeRockW, highRockW), outcropW), 0, 1)`、
   `grassArea = clamp(1 - sandW - rockW - snowW, 0, 1)`。
   **噪声基元**：`terrainValueNoise` 是 Perlin 式梯度噪声（每角 1 次 `terrainHash21` 取角度
   `h * 6.2831853`，`cos/sin` 求单位梯度，quintic fade 插值，输出 `clamp(0.567 + n * 0.95, 0, 1)`
   对齐旧值噪声的均值 0.567 / 标准差 0.12，所以下面所有阈值覆盖度不变）；`terrainFbm` = 三倍频
   0.50 / 0.30 / 0.20（后两频旋转 36.87°/126.87°）。旧的四角值噪声带轴向平台，阈值切过去会画出
   带直边的矩形群落块，梯度噪声的等值线是有机的曲线（决策 242）。
   **第二组（只从 `grassArea` 里切，不碰沙/岩/雪）** 由三条带域扭曲的慢噪声决定：
   `climateMid = terrainFbm(worldXZ * 0.0047 + vec2(-4.1, 9.2))`（~200 m）、
   `climateMoist = terrainFbm((worldXZ + (climateMid - 0.5) * 1500) * 0.0011 + vec2(7.3, -2.9))`（~900 m 湿度带，被 mid 扭曲）、
   `climateFine = terrainFbm((worldXZ + (climateMoist - 0.5) * 420 + (climateMid - 0.5) * 160) * 0.0170 + vec2(3.6, 1.4))`
   （~60 m，被 moist/mid 扭曲）、
   `wetness = climateMoist + (climateMid - 0.5) * 0.30 + (climateFine - 0.5) * 0.12`、
   `beltWet = smoothstep(0.485, 0.575, wetness)`、`beltDry = smoothstep(0.485, 0.575, 1 - wetness)`、
   `altLow = 1 - smoothstep(0.40, 0.66, hRaw)`（林线/高山带以下），
   四个 share（相对 `grassArea` = 1；`styleBias2`：Arid 1.25/0.45/1.25/1.45、Alpine 0.85/0.55/1.20/1.05、Lush 0.70/1.35/0.75/0.60）：
   `forestShare = beltWet * altLow * (1 - smoothstep(0.20, 0.38, slopeRaw)) * (0.30 + 1.05 * climateFine) * 1.55`（湿带缓坡林地）、
   `dryShare = beltDry * altLow * (0.30 + 1.05 * (1 - climateFine)) * 1.15`（干带枯草）、
   `dirtShare = smoothstep(0.56, 0.72, climateFine * 0.55 + climateMid * 0.45 + slopeRaw * 1.20) * (1 - smoothstep(0.55, 0.80, hRaw)) * 1.15`（裸土）、
   `gravelShare = smoothstep(0.40, 0.66, hRaw) * (1 - smoothstep(0.78, 0.90, hRaw)) * smoothstep(0.30, 0.55, climateFine * 0.75 + (climateMid - 0.5) * 0.40) * 1.15`（约 40% 起伏以上的碎石带）。
   份额和超过 1 时按 `shareScale = min(1 / shareSum, 1)` 等比缩回，剩 `grassRemain = 1 - shareSum * shareScale` 归草：
   `layerWeightA = vec4(sandW, grassArea * grassRemain, rockW, snowW) * styleBias`、
   `layerWeightB = grassArea * shareB * shareScale`，两组一起归一化
   （`layerSum = dot(layerWeightA, 1) + dot(layerWeightB, 1)`）。
4. **UV 按米铺**：`sandFreq = uvTiling / 1.5`、`grassFreq = uvTiling / 1.9`、
   `rockFreq = uvTiling / 1.3`、`snowFreq = uvTiling / 2.2`；第二组 `dirtFreq / 2.6`、
   `forestFreq / 3.1`、`gravelFreq / 1.15`、`dryFreq / 2.0`（各自带不同的 UV 相位偏移；
   1K 扫描在 1.3~3.1 m/铺时才读得出材质，`uvTiling` 整体缩放）。
5. **高度混合**（UE Height Blend）：两组各自乘
   `mix(vec4(0.72, 0.48, 0.48, 0.80), vec4(1.28, 1.52, 1.52, 1.20), layerHeightA)` 与
   `mix(vec4(0.62, 0.50, 0.70, 0.60), vec4(1.38, 1.50, 1.30, 1.40), layerHeightB)` 后归一化。
   **沙/雪幅度比草/岩小**：雪吃满幅时位移图会把雪帽打散成白斑（像喷漆），
   草/岩满幅才出自然的斑驳边界。
6. **albedo**：沙/草/雪以及第二组的泥土/森林/砾石/枯草都是同一套双尺度
   （第二尺度 `terrainRotUv(uv) * 0.41 + 偏移`，34° 旋转，权重 = patch mask 由
   `terrainFbm(worldXZ * 0.19)` 调），再叠第三尺度 `uv * 0.10`
   （`farMix = mix(0.16, 0.42, 1 - detailFade)`）—— 1.9 m 的铺法到 60~150 m 已平均成
   一片平色，远景靠它破地毯感，近景权重低不糊细节。岩石是 XZ 平面双尺度 + X/Y 两个
   侧面投影，权重 `triN = pow(|N|, 4)` 归一化，陡坡不拉伸。
    各层再乘自己的色调：`grassTint = mix(vec3(1.12,1.02,0.72), vec3(0.88,1.04,0.76), smoothstep(0.42,0.62,wetness))`
    （干带偏麦秆、湿带偏深绿）、`forestTint = vec3(0.58,0.80,0.50)`、`dryTint = vec3(1.04,1.06,1.40)`、
    `dirtTint = vec3(0.92,0.84,0.76)`、`gravelTint = vec3(0.90,0.92,0.96)`；
    岩石再乘 `rockTint = mix(vec3(0.80,0.84,0.92), vec3(1.16,1.06,0.92), strata)`，
    `strata = terrainFbm(vec2(worldXZ.x * 0.012 + worldXZ.y * 0.008, fragPosWorld.y * 0.060) + vec2(1.7, 5.3))`
    是世界高度上的水平岩层带（UE Landscape strata 输入）；
    草甸再叠 `meadowDry = smoothstep(0.56, 0.70, terrainFbm(worldXZ * 0.033 + vec2(-8.3, 4.9)))`
    把草色推向枯黄（`grassTone = mix(grassTint, dryTint, meadowDry * 0.75)`）。
7. **宏观变化**：`macroLarge`（52 m 波长）调 `macroTint = mix(vec3(0.76,0.86,0.70), vec3(1.20,1.12,0.94), macroLarge)`、
   `macroMid`（14 m）调亮度（0.90–1.08），幅度 = `0.55 + materialDetailStrength * 0.35` 与
   `0.40 + materialDetailStrength * 0.30`；`mesoTint = terrainFbm(worldXZ * 0.16 + vec2(-3.1, 6.4))`（~6 m）
   以 `mix(vec3(0.86,0.92,0.80), vec3(1.14,1.08,0.94), mesoTint)` 混 0.30–0.60，让 5~30 m 尺度
   在贴图细节平均掉之后仍有斑驳；`dryPatch = smoothstep(0.52, 0.80, macroMid)` 给草地加枯黄斑。再叠公里级色偏：`macroHuge = terrainFbm(worldXZ * 0.00085 + vec2(3.1, 7.7))`
   （~1.2 km 波长，`albedo *= mix(vec3(1), mix(vec3(0.86,0.90,0.80), vec3(1.12,1.07,0.92), macroHuge), 0.55)`）
   与 `macroHuge2 = terrainFbm(worldXZ * 0.0042 + vec2(-2.4, 5.9))`（~240 m，幅度 0.30）——
   8 km 远景从空中看不再是一片单色（决策 238）。
8. **法线**：层法线解码 → 切线基（XZ 平面上 `tangentX` 由几何法线构造）→ 世界空间
   按权重混合；`normalStrength = materialDetailStrength * mix(0.55, 1.0, detailFade)
   * mix(0.80, 1.25, clamp(rockN + gravelN * 0.5, 0, 1)) * styleNormalScale`（远端保底 0.55，
   不再降到 0.30，远景仍有起伏明暗）；岩石两侧投影按 `.zyx` / `.xyz` swizzle 后进同一个混合。
9. **输出**：`roughness = clamp(dot(layerW, layerRoughness) + styleRoughness +
   (macroMid - 0.5) * 0.08, 0.35, 1.0)`，再 `mix(roughness, max(roughness * 0.55, 0.22), wetShore)`、
   metallic 固定 0、
   `outAlbedo = vec4(albedo, 1)`、`outPBR = vec4(0, roughness, 0, 1)`、
   `outNormal.w = 0` 保持 SSAO policy mask（地形继续跳过 SSAO）。

## 6. Surface Style 与"不改几何"的字段

Surface Style 是 shader-only 变体：Arid 提高沙地和泥土/枯草（`styleBias2 = 1.25/0.45/1.25/1.45`）、
压低雪和草；Alpine 提高岩石/雪与砾石（`0.85/0.55/1.20/1.05`）并加强法线；
Lush 提高草和森林（`0.70/1.35/0.75/0.60`）、压低岩石和沙。切换在下一帧生效，无需 Generate。

`uvTiling`、`materialDetailStrength`、`surfaceStyle` 和 `lodDistanceScale` 不改变
网格；`geometryEquals()` 排除这四个字段。`lodLevelCount` 和 `skirtsEnabled`
改变预生成的网格内容，属于几何参数，需要 Generate。

## 7. 验证与金标

- 读数（`build-ninja\Release`，1920x1080）：lake-valley 全图 mean (0.646, 0.714, 0.675)、
  `draw calls 9 | triangles 671888`、`[Validation] errors=0 warnings=0`；模板地形
  （`tools/scenes/templates/terrain.scene.json`，起伏 0.94 m）mean (0.245, 0.268, 0.168)、
  nonblack 0.3916。
- 金标：决策 236 换贴图后 `p7-far-geometry` / `p7-cloud-sun-occlusion` 已按新地形重录；
  p9 七条望向地面的手写用例（showcase / lights-off / 四个光照预设 / view-unlit）与 `taa`
  的 over8 阈值放宽到 1.5%（`motion` 5.0%），全量 `Golden.ps1 -Diff` 82/82 PASS（决策 237）。
- 噪声：同 exe 两次独立进程，仰望天空的机位 0.000%，望向地面（`0,3.6,-14,0,0`）over8
  0.43~0.57%；根因是地形高度场/网格并行构建的 float 末位差被 1024² 扫描贴图放大
  （临时改回 256² 程序化贴图只有 0.0019%）。地形生成逐位确定性未做。
- GPU 成本：`EffectBudgetCheck.ps1 -Config Release` 的 `Geometry` 实测 0.958~0.965 ms（旧基线 0.393 ms，×2.45；预算 3.0 ms 的 32%），基线已重取，见决策 237。
