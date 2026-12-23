---
id: pipeline/shaders
title: Shader 清单与编译管线
type: pipeline
scope: shaders/, CMakeLists.txt 的 shader 编译段, tools/SpirvReflect.cpp
read-when: 增删 shader、编译报错、改 GLSL 版本或编译选项；或处理 binding / 块布局不一致
size: ~203 行
updated: 2026-12-23
---

# Shader 清单与编译管线

## 1. 清单（74 个文件）

| 文件 | 阶段 | 用途 |
|---|---|---|
| `mrt.vert` / `mrt.frag` | vert/frag | 普通网格 / 地形写 G-Buffer；`terrainMode` 分支采样当前地形材质集 Set2（4 个描述符集，按 `materialSetIndex` 重绑）的八层 albedo/normal/packed heightRoughness：世界米制沙/草/岩/雪分层（水面锚点 + Surface Style 表）+ 草区内按湿度/坡度/海拔切出的泥土/森林/砾石/枯草（`climateMoist/climateMid/climateFine`，权重 `> 0.002` 的 if 守卫采样）、两组各自高度混合、双/三尺度 albedo + 岩石三平面、宏观变化、世界空间法线加权与 footprint 淡出（最坏 45 次采样，近景常见 10~20 次），并在 LOD 过渡帧用 IGN 抖动 mask 混合两级 |
| `glass.vert` / `glass.frag` | vert/frag | 体素玻璃前向着色；采样图集、输出 `SRC_ALPHA/ONE_MINUS_SRC_ALPHA`，不写深度 |
| `water.vert` / `water.frag` | vert/frag | 水面前向混合；相机中心径向网格、4 个大波位移、解析法线、环境反射、厚度吸收与泡沫 |
| `vegetation.vert` / `vegetation.frag` | vert/frag | 植被实例变换 + 逐株连续哈希（拉伸/扭转/倾斜）+ 风摆；写 G-Buffer 四输出；set1 采四张 CC0 贴图（`leafAtlas` / `needleAtlas` / `barkAlbedo` / `grassAtlas`，push `textureParams.x` 守卫）：阔叶/针叶图集 alpha cutout（0.32 / 0.30 discard）、树干树皮贴图、草簇图集 alpha cutout（0.34 discard，2×2 交叉卡片，回退程序化披针形叶片）+ 距离抖动淡出；贴图缺失时回退三层 value noise 裁叶团 / 枝缘裁形 / 树皮噪声；接触圆盘哈希抖动；按 `fragTreeType`（实例色 a：0 针叶/1 阔叶）分支 |
| `vegetation_shadow.vert` | vert | 树实例的 CSM 深度 pass；复用可见 pass 的实例变换、逐株连续哈希与风摆（96 B push：lightVP + timeWind + textureParams），只输出 `lightVP * world` |
| `vegetation_shadow.frag` | frag | 树实例阴影片元：叶簇/针叶图集 alpha cutout（`tex.a < 0.32` discard，按 `fragTreeType` 选图集），`fragShadowDisc > 0.5` 丢弃接触阴影盘；贴图未就绪（`textureParams.x < 0.5`）时不 cutout |
| `particle.vert` / `particle.frag` | vert/frag | 粒子 billboard：6 顶点四边形按相机 right/up 展开；实例带 materialId，frag 从 set1 bindless 数组采 sprite，0xFFFFFFFF 时回退程序化圆形软遮罩；前向 alpha 混合 |
| `ssr.frag` | frag | 半分辨率屏幕空间反射：读 HDR + G-Buffer 世界位置，48 步追踪后用命中置信度与平面反射/IBL 混合 |
| `cloud.frag` | frag | 体积云：读 G-Buffer 世界位置与 64³ 3D 噪声，全屏 raymarch + 4 步太阳自阴影，预乘 alpha 写 HDR；密度 = 低频形状减 7 倍频细节侵蚀（云底权重更强，决策 233），sigma = density*0.026*stepSize |
| `fog_volume.frag` | frag | 局部体积雾：读 G-Buffer 世界位置截断射线，逐盒 slab 相交，盒内高度衰减/边缘淡出/32³ 噪声/HG 相函数累积散射，预乘 alpha 写 HDR |
| `sunflare.frag` | frag | 镜头光晕（决策 232 照 UE `PostProcessLensFlares` 的 gather 写法）：读 `hdrScene`（set1 binding0）与 `gbDepth`（set1 binding1，`NEAREST` 采样，`depth >= 1.0 - 1e-6` 判天空、前景几何遮挡即乘 0），16 抽样黄金角螺旋圆形散景（阈值 = `bloom.threshold`，权重 `(1-t)^2`），整张乘 `DiscMask(ScreenPos)*DiscMask(ScreenPos*0.8)` 收边；纯加色写 `taaOutput` |
| `grid_mrt.vert` / `grid_mrt.frag` | vert/frag | 网格线写 G-Buffer（当前无实体触发） |
| `skybox_mrt.vert` / `skybox_mrt.frag` | vert/frag | 天空盒写 G-Buffer（写 `outNormal=(0,0,0)`） |
| `sky_sphere.frag` | frag | 决策 235 天空球（顶点复用 `skybox_mrt.vert`）：等距柱状 HDRI 天空贴图（`textureGrad` 接缝修复、绕 Y 旋转 / 饱和度 / 亮度）+ 解析日盘（UE `GetLightDiskLuminance` 的 `softEdge`，亮度钳 9.6）+ HG(g=0.8) 前向散射光晕；写 `outAlbedo`、`outPBR.a = 0.5` 标记由 `lighting.frag` 原样透传 |
| `ssao.frag` | frag | SSAO（视图空间遮挡判断）；Normal.w=0 的地形/网格线直接输出 1.0 |
| `ssao_blur.frag` | frag | SSAO 模糊 |
| `lighting.vert` / `lighting.frag` | vert/frag | HDR 光照；天空分支 = 大气 LUT 单次+多重散射（`r.atmosphere.*`）+ 日盘（`AtmoLightDiskLuminance`，UE `GetLightDiskLuminance`，决策 232）；天空射线由 `inUV` 经 `inverse(projectionView)` 反投影 |
| `bloom_bright.frag` | frag | 亮部提取 |
| `bloom_down.frag` | frag | 13 抽样降采样（`uv = inUV`，偏移以源纹素为单位；决策 234） |
| `bloom_up.frag` | frag | 3x3 帐篷升采样（`uv = inUV`；加法混合；决策 234） |
| `present.frag` | frag | tonemap + ImGui 前合成（Bloom 开） |
| `present_no_bloom.frag` | frag | 单输入 tonemap（Bloom 关） |
| `taa.frag` | frag | 时域抗锯齿：反投影上一帧、AABB clamp 历史、写当前颜色与世界半径到双附件 |
| `shadow.vert` / `shadow.frag` | vert/frag | 3 级 CSM 深度渲染，法线偏移 + 斜率 bias |
| `fullscreen.vert` | vert | 全屏三角 |
| `ibl_equirect_to_cube.frag` | frag | 等距柱状 -> cubemap |
| `ibl_irradiance.frag` | frag | 漫反射 irradiance |
| `ibl_prefilter.frag` | frag | 镜面 prefilter |
| `ibl_brdf_lut.frag` | frag | BRDF LUT |
| `ibl_capture.vert` | vert | IBL 面渲染 |
| `compute_probe.comp` | comp | D-5 compute 验收探针 |
| `scene_cull.comp` | comp | F1 场景实例级视锥与屏幕误差剔除：写组级 indirect command、逐实例 rank（binding 7）与压缩 visibleIdList（binding 8 / 9）；Hi-Z 一级已于决策 109 删除 |
| `hiz_build.comp` | comp | P6-3 HZB 金字塔（决策 224 复辟）：mode 0 从深度附件取 level 0、mode 1 由上一级 2×2 取 max；`hzbLevelWidth/Height/Offset` 与 `cluster_cull.comp` 同构，最多 16 级 |
| `terrain_height.comp` | comp | GPU 地形高度场：Perlin/fBm、ridge/detail、island/edge mask、height curve |
| `terrain_lod.comp` | comp | B-03：chunk frustum cull、LOD 滞回/过渡状态、indirect command/count/stats/debug 输出；stateIndex 按 4-int slot 寻址 |
| `terrain_mesh.comp` | comp | B-04：单 chunk 顶点/索引组装；11-float tight Vertex、B-02 transition band、可选裙边 |
| `cross_queue_probe.comp` / `.frag` | comp/frag | TD-02 跨队列探针 |
| `editor_overlay.vert` / `.frag` | vert/frag | 编辑器选中框/辅助线叠加 |

| `cluster_build.comp` | comp | TM-13 第二步：把聚簇建簇从 CPU 挪到 GPU |
| `cloudshadow.frag` | frag | A27 云影投射：把体积云积分成俯视透射率图（1 = 太阳照得到）；sampleDensity 与 cloud.frag 同一套（含决策 233 的细节侵蚀） |
| `distance_field_bake.comp` | comp | 决策 157（P7-1b）：GPU 侧距离场烘烤（暴力最近三角形 + 奇偶判定取符号） |
| `distance_field_sky_occlusion.comp` | comp | 决策 160（P7-2）：用距离体积算天空可见度 |
| `exposure_reduce.comp` | comp | F6-02 自动曝光第一步：全屏 HDR 平均对数亮度统计 |
| `film_grain.frag` | frag | P8-3 验收特性：胶片颗粒（决策 148） |
| `godray.frag` | frag | A18 屏幕空间体积光（depth-driven god rays） |
| `meshlet.vert` / `meshlet.frag` | vert/frag | P6-3 簇几何：`TINY_CLUSTER_STATE` 变体读 `state[]` 逐簇绘制（决策 111/115/117/119/120），按槽位写满 Position/Normal/Albedo/PBR/Velocity 五个附件；2026-12-15（决策 228）VS 经 location 5 传簇号，FS 用 set 2 binding 2 的 `indexBase` 求簇内三角形号、经 set 2 binding 3 的 R32_UINT `imageStore` 写可见性图（push 第 31 个 float `visibilityWrite` 管开关） |
| `meshlet_visibility.comp` | comp | P6-5 可见性缓冲的 compute 探针（尚无运行期调用点）；运行期写图由 `meshlet.frag` 直接做（决策 228） |
| `shadow_gpu.vert` | vert | P2 第十四步：阴影的 GPU 批量路径 |
| `sky_geometry.vert` / `sky_geometry.frag` | vert/frag | D3b 3D 天空盒几何：worldPos 由 push.modelMatrix 决定，只写 G-Buffer，光照交给 LightingPass |
| `sky_visibility_slice.frag` | frag | 决策 161（P7-2 第二步）：可见度体积的轴对齐切片全屏图 |
| `ssgi.frag` | frag | A21 屏幕空间间接光：只读 set 0 的 G-Buffer 与 SSAO，无需自带描述符集 |
| `viewmodel.vert` / `viewmodel.frag` | vert/frag | 第一人称手持模型前向着色（顶点色 + UV + push constant） |
| `rock.vert` / `rock.frag` | vert/frag | F6-08 岩石实例（G-Buffer）：三平面贴图采样 + whiteout 法线混合，复用 SSAO/CSM/SSGI/光照/雾 |
| `pond.vert` / `pond.frag` | vert/frag | F6-09 池塘 / 小湖水面（决策 253/254）：三层涟漪法线 + 粗糙度、折射湖底、体积吸收、sRGB 水色解码、平面反射（set0 binding 12，仅镜面水位匹配的池，其余回退环境图 + SSR）、岸线泡沫；96 B push（params/pond/shallow/deep/screen/render），set1 采半分辨率 `sceneSource` |
| `pond_scene_copy.frag` | frag | `Ponds.SceneCopy`：把 `hdrScene` 等比缩到半分辨率，供 `pond.frag` 采样湖底与 SSR |
| `fauna.vert` / `fauna.frag` | vert/frag | 决策 258 环境生灵（鱼 / 鸟 / 野兔 / 鹿）：实例化程序化低模顶点色网格，按实例朝向与动画相位做摆尾、振翅、跳跃、行走；32 B push（含时间），前向不透明写 `hdrScene` + 深度（`PondPass` 后、`ParticlePass` 前） |

## 2. 编译管线

CMake 对 `shaders/*.{vert,frag,comp}` 逐个：

```
glslangValidator -V --target-env vulkan1.3 <src> -o <build>/shaders/<name>.spv
spirv-val <build>/shaders/<name>.spv        # 静态合法性校验（P0-3）
```

- 输出到 `build/shaders/`，**源目录不允许出现 `.spv`**（`Validate.ps1` 的 TD-08 dead-file guard 会拒绝）。
- `spirv-val` 缺失时只警告并跳过静态校验。
- 新增 shader **不需要重新 configure**（`file(GLOB CONFIGURE_DEPENDS)` + PRE_BUILD），
  但**新增 `.cpp` 需要**。

## 3. `--target-env vulkan1.3` 的两个后果

1. **compute 改用 `LocalSizeId` 执行模式**（SPIR-V 1.6 弃用了 `WorkgroupSize` 内建），
   这避免了 best-practices 每次报 2 条弃用 warning。
2. 但 `LocalSizeId` **要求启用 `maintenance4` 特性**，否则验证层报
   `VUID-RuntimeSpirv-LocalSizeId-06434`。

`maintenance4` 是 Vulkan 1.3 核心特性、属于 `VkPhysicalDeviceVulkan13Features` 的成员：

```cpp
features13.maintenance4 = VK_TRUE;   // 正确
```

**不能**再单独挂一个 `VkPhysicalDeviceMaintenance4Features` 结构体——那会违反
`VUID-VkDeviceCreateInfo-pNext-06532`（当 pNext 链里已有 `Vulkan13Features` 时，
不允许再出现 `Maintenance4Features` 等被提升的结构体）。

## 4. 文件编码（重要）

**shader 文件必须是 UTF-8 无 BOM。** 带 BOM 会让 `glslangValidator` 把前 3 个字节
当成非法 token，报 `'#' : unexpected token` 或
`ES shaders for SPIR-V require version 310 or higher`（因为 `#version` 没被识别）。

用 PowerShell 的 `Set-Content` / `Out-File` 写文件会按 ANSI 或加 BOM，
**不要用它们改 shader 或源码**（见 [pitfalls](../60-debug-profiling/pitfalls.md)）。

快速检查：

```powershell
Get-ChildItem shaders -File | ForEach-Object {
    $b = [System.IO.File]::ReadAllBytes($_.FullName)[0..2]
    if ($b[0] -eq 0xEF -and $b[1] -eq 0xBB -and $b[2] -eq 0xBF) { "BOM: $($_.Name)" }
}
```

## 5. 改 shader 后的验证

```powershell
# 1) 构建（隐含 glslangValidator + spirv-val）
cmake --build build --config Debug

# 2) 四种 Pass 组合，stderr 必须 0 字节
.\\build\\Debug\\TinyEngine.exe --selftest 120
.\\build\\Debug\\TinyEngine.exe --selftest 120 --no-bloom
.\\build\\Debug\\TinyEngine.exe --selftest 120 --no-ssao
.\\build\\Debug\\TinyEngine.exe --selftest 120 --no-bloom --no-ssao
```

改画面相关 shader 时，还要按 [acceptance](../50-validation/acceptance.md) 做截图对比。

## 6. 构建期反射（TM-12）

binding 号、set 号、UBO / push constant 的成员偏移不再靠手抄，而是构建期从 `.spv` 里读出来生成头文件，C++ 侧用 `static_assert` 对齐。

### 6.1 流程

```
shaders/ssao.frag --(glslangValidator)--> build/shaders/ssao.frag.spv
                  --(spirv-val)--------> 静态校验
                  --(SpirvReflect)-----> build/shaders/ssao.frag.reflect.h
```

`tools/SpirvReflect.cpp` 是自己解析 SPIR-V 字节码的宿主工具，**不依赖 spirv-reflect / spirv-cross 的输出格式**：它们会按自己的口径补齐块（例如把 push constant 补到 16 字节），而 `static_assert` 比的是 C++ 的 `sizeof`，口径必须是我们自己的。CLI 是 `SpirvReflect <in.spv> <out.reflect.h> <name>`。

CMake 里每个 shader 是**两条** custom command：一条产出 `.spv`，一条依赖 `.spv` 产出 `.reflect.h`。拆开的原因很实际 —— Visual Studio 生成器对"一条规则多个 OUTPUT"的增量判断不可靠，`.spv` 已存在而 `.h` 缺失时不会重跑。`build/shaders` 同时被加进 `tiny_core` 的 include 目录，并且 `add_dependencies(tiny_core TinyShaders)`，否则编译源码时头文件还没生成。

### 6.2 生成物长什么样

```cpp
namespace tiny::reflect::ssao_frag {
inline constexpr uint32_t kStage = 16;                       // VK_SHADER_STAGE_FRAGMENT_BIT
inline constexpr const char* kEntryPoint[] = { "main" };

// ---- set = 0 ----
inline constexpr uint32_t kTexPositionSet = 0;               // combinedImageSampler
inline constexpr uint32_t kTexPositionBinding = 2;
inline constexpr uint32_t kTexPositionCount = 1;
// ---- set = 1 ----
inline constexpr uint32_t kUboSet = 1;                       // uniformBuffer
inline constexpr uint32_t kUboBinding = 0;
inline constexpr uint32_t kUboBlockSize = 1168;              // 成员到末尾，按自然对齐取整
inline constexpr uint32_t kUboProjectionOffset = 0;          // mat4
inline constexpr uint32_t kUboViewOffset = 64;               // mat4
inline constexpr uint32_t kUboSamplesOffset = 128;           // float4[64] samples
inline constexpr uint32_t kUboSamplesCount = 64;
inline constexpr uint32_t kUboKernelSizeOffset = 1152;       // int
} // namespace
```

运行期数组的块不报 `BlockSize`（值给 0，另有 `k<Name>VariableSized = true`）—— 那种块的布局由着色器在运行时决定，编译期没有可比的东西。

### 6.3 怎么用

```cpp
#include "ssao.frag.reflect.h"
namespace ssaoReflect = tiny::reflect::ssao_frag;

static_assert(sizeof(SSAOUbo) == ssaoReflect::kUboBlockSize, "块大小与 ssao.frag 不一致");
static_assert(offsetof(SSAOUbo, samples) == ssaoReflect::kUboSamplesOffset, "samples 偏移漂移");
static_assert(ssaoReflect::kUboSet == 1, "参数块必须留在 set 1");

binding.binding = ssaoReflect::kUboBinding;   // 不再写 0、1 这种数字
```

漂移实验（真的跑过）：在 `shaders/ssao.frag` 的 `view` 之后临时插一行 `vec4 dbgMargin;`，构建立刻停在

```
SSAOPass.cpp(15,31): error C2338: static_assert failed: 'SSAOUbo 与 ssao.frag 里的 SSAOUbo 块大小不一致'
SSAOPass.cpp(19,42): error C2338: static_assert failed: 'samples 偏移漂移'
```

共 6 条断言同时炸出来（块大小 + samples / kernelSize / radius / bias / enabled 偏移）。改回 GLSL 后一次通过。

### 6.4 已知边界

- **std140 尾部填充**：如果块最后一个成员是 `vec3`，驱动的 std140 会让块大小进位到 16 的倍数，而 C++ `sizeof` 未必 —— 那时 `BlockSize` 用的是"末尾对齐到块自然对齐"，要在 C++ 侧显式补 padding。当前所有块都是 `vec4` / `mat4` / 标量收尾，没碰到。
- **只覆盖局部 set**：全局 set 0 的 15 个 binding 仍由 `DescriptorManager` 单点定义（[descriptors](../10-architecture/descriptors.md) 第 1 节），生成的头里虽然有它们的常量，但没接进那份定义。
- **变长数组块**：`BlockSize` 为 0，只能拿到偏移与绑定号，不能静态断言大小。
- **改 shader 就要重新构建**：`.reflect.h` 是 `.spv` 的下游，改 GLSL 后忘记构建会用到旧头 —— 与 `.spv` 一样的规则，`tools/Validate.ps1` 的构建阶段会重跑。
