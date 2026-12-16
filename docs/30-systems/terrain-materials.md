---
id: systems/terrain-materials
title: 地形材质与 Set2
type: system
scope: src/Render/TerrainMaterial.*, GeometrySystem::terrainShadingRange, DescriptorManager 的 terrain sets, shaders/mrt.frag 的 terrainMode, Resources/Texture/Terrain/
read-when: 改地形 Set2 纹理布局、材质集加载/回退、四层 PBR 混合、Surface Style 或材质切换统计
size: ~75 行
updated: 2026-12-16
---

# 地形材质与 Set2

## 1. 这篇解决什么

地形不是普通 PBR 材质：它用独立描述符集（Set2）承载四层地表纹理，在片元着色器里
按高度/坡度混合。这篇说明 Set2 的固定布局、四套材质集怎么加载和回退、切换材质时
重新绑定的代价，以及着色器地形分支的混合顺序。网格与 LOD 见
[terrain](terrain.md)。

## 2. Set2 布局

地形材质使用独立的 **set 2**，共 12 个固定 `sampler2D`：

| binding | 内容 |
|---|---|
| 0~3 | 沙地 / 草地 / 岩石 / 雪 albedo |
| 4~7 | 沙地 / 草地 / 岩石 / 雪 tangent-space normal |
| 8~11 | 沙地 / 草地 / 岩石 / 雪 packed height(R) + roughness(G) |

`DescriptorManager::createTerrainLayout()` 实际声明 16 个 binding：0~11 被
`shaders/mrt.frag` 使用，12~15 预留。16 个 binding 全部带
`UPDATE_AFTER_BIND | PARTIALLY_BOUND`，layout 也带 `UPDATE_AFTER_BIND_POOL` ——
编辑器切材质集时会在飞行帧中重写 set，缺任一标志就是
`VUID-vkUpdateDescriptorSets-None-03047`。

## 3. 四套材质集与加载 / 回退

`TerrainMaterial` 管理最多 4 个材质 set（`kMaxMaterialSets=4`），每个 set 持有
上述 12 张 GPU 纹理（4 albedo + 4 normal + 4 packed height/roughness）；外部
PNG 是每套 16 张源文件。set 0 在启动时从 `Resources/Texture/Terrain/` 加载——
**仓库自带那 16 张**（ambientCG CC0 1K 扫描：Ground054 沙 / Grass004 草 /
Rock058 岩 / Snow010A 雪，albedo+normal 1024、height+roughness 512，共 15.86 MB，
由 `tools/PrepareTerrainTextures.py` 打包，规矩与来源见 `Resources/Texture/Terrain/README.txt`）；
若该目录 16 张 PNG 不全，则生成 4 层 256² 程序化纹理。set 1~3 按需从
`Resources/Texture/Terrain/setN/` 加载，同样要求 16 张齐全，缺任意一张就整套
回退到程序化纹理，避免层间 UV/风格错配。albedo 按 sRGB 加载；
normal/height/roughness 按线性 UNORM 加载；height 与 roughness 在 CPU 侧打包，
因此同一层两张图尺寸必须一致。文件名 / 素材来源 / 打包转换见
`Resources/Texture/Terrain/README.txt` 与 `tools/PrepareTerrainTextures.py`。

四层纹理都以 `tileableMips=true` 上传：CPU 用 2x2 box filter 按纹理尺寸取模生成
完整 mip 链，再整链 `vkCmdCopyBufferToImage`；不再逐级 `vkCmdBlitImage`。blit 在
图像边缘 clamp，会让每个平铺块的 mip 边缘带上不同偏色，远看就是一块块拼布。

## 4. 绑定与切换

`TerrainConfig::materialSetIndex`（0..3）随地形配置写入场景 JSON；仅切换材质
不改变 `geometryEquals()`，不会重建网格。渲染时 Set2 按相邻地形实体的
`materialSetIndex` 变化重新绑定；每帧统计 `terrainMaterialBatches`/
`terrainMaterialSwitches`/`terrainMaterialFallbacks`，非法索引回退 set 0。

## 5. 片元着色器的地形分支

`shaders/mrt.frag` 在真实几何法线写入 G-Buffer 后进入地形分支
（`push.terrainMode != 0`，当前 394~612 行；合批时 `push.terrainBatched != 0`
从 set 3 的实例表读同一组字段）。共 22 次纹理采样/像素。顺序是照 UE
Landscape 的图层栈重排的：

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
   `sandTop = clamp(min(sandTop, tHeightRange * 0.12), 0.12, 3.0)` ——
   起伏只有 0.9 m 的模板地形不会整屏落进沙层，也不会在 1 m 的丘上盖雪。
   **阈值是世界米**（不是归一化 0..1），旧版把 0.06~0.20 当沙、0.78+ 当雪，
   与真实高度范围（lake-valley 距水面 0~31 m）对不上，沙/雪几乎永不出现。
3. **层权重**：`elev = hRaw * tHeightRange` 是离水面的真实米数；
   `sandW = 1 - smoothstep(sandTop * 0.25, sandTop, elevNoisy + breakLarge * sandTop * 0.60)`、
   `snowBand = max(1.4, tHeightRange * 0.045)`、
   `snowW = smoothstep(snowLine, snowLine + snowBand, elevNoisy) *
   (1 - 0.55 * smoothstep(0.14, 0.42, slopeRaw)) * (1 - smoothstep(0.50, 0.85, slopeRaw))`
   （太陡挂不住雪）、`slopeRockW = smoothstep(0.075, 0.25, slopeRaw + breakSmall * 0.12) * styleRock`
   （约 24° 起裸岩）、`highRockW = smoothstep(0.55, 0.88, hRaw + breakLarge * 0.15) * 0.65`、
   `grassW = clamp(1 - sandW - rockW - snowW, 0, 1)`。
4. **UV 按米铺**：`sandFreq = uvTiling / 1.5`、`grassFreq = uvTiling / 1.9`、
   `rockFreq = uvTiling / 1.3`、`snowFreq = uvTiling / 2.2`（1K 扫描在
   1.3~2.2 m/铺时才读得出材质，`uvTiling` 整体缩放）。
5. **高度混合**（UE Height Blend）：`layerWeight *= mix(vec4(0.72, 0.48, 0.48, 0.80),
   vec4(1.28, 1.52, 1.52, 1.20), layerHeight)` 后归一化。**沙/雪幅度比草/岩小**：
   雪吃满幅时位移图会把雪帽打散成白斑（像喷漆），草/岩满幅才出自然的斑驳边界。
6. **albedo**：沙/草/雪双尺度（第二尺度 `terrainRotUv(uv) * 0.41 + 偏移`，
   34° 旋转，权重 = patch mask 由 `terrainFbm(worldXZ * 0.19)` 调），
   再叠第三尺度 `uv * 0.10`（`farMix = mix(0.16, 0.42, 1 - detailFade)`）——
   1.9 m 的铺法到 60~150 m 已平均成一片平色，远景靠它破地毯感，近景权重低不糊细节。
   岩石是 XZ 平面双尺度 + X/Y 两个侧面投影，权重 `triN = pow(|N|, 4)` 归一化，
   陡坡不拉伸。
7. **宏观变化**：`macroLarge`（52 m 波长）调 `macroTint`、`macroMid`（14 m）调亮度，
   `dryPatch = smoothstep(0.52, 0.80, macroMid)` 给草地加枯黄斑；幅度随
   `materialDetailStrength` 放大。再叠公里级色偏：`macroHuge = terrainFbm(worldXZ * 0.00085 + vec2(3.1, 7.7))`
   （~1.2 km 波长，`albedo *= mix(vec3(1), mix(vec3(0.86,0.90,0.80), vec3(1.12,1.07,0.92), macroHuge), 0.55)`）
   与 `macroHuge2 = terrainFbm(worldXZ * 0.0042 + vec2(-2.4, 5.9))`（~240 m，幅度 0.30）——
   8 km 远景从空中看不再是一片单色（决策 238）。
8. **法线**：层法线解码 → 切线基（XZ 平面上 `tangentX` 由几何法线构造）→ 世界空间
   按权重混合；`normalStrength = materialDetailStrength * mix(0.55, 1.0, detailFade)
   * mix(0.80, 1.25, rockN) * styleNormalScale`（远端保底 0.55，不再降到 0.30，
   远景仍有起伏明暗）；岩石两侧投影按 `.zyx` / `.xyz` swizzle 后进同一个混合。
9. **输出**：`roughness = clamp(dot(layerW, layerRoughness) + styleRoughness +
   (macroMid - 0.5) * 0.08, 0.35, 1.0)`、metallic 固定 0、
   `outAlbedo = vec4(albedo, 1)`、`outPBR = vec4(0, roughness, 0, 1)`、
   `outNormal.w = 0` 保持 SSAO policy mask（地形继续跳过 SSAO）。

## 6. Surface Style 与"不改几何"的字段

Surface Style 是 shader-only 变体：Arid 提高沙地、压低雪和草；Alpine 提高
岩石/雪并加强法线；Lush 提高草、压低岩石和沙。切换在下一帧生效，无需 Generate。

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
