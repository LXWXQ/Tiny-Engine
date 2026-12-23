#pragma once
#include <vulkan/vulkan.h>
#include "Scene/Components.h"
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <cstddef>   // offsetof
#include <string>    // EngineSettings::windowTitle
#include <functional>  // FrameInfo 的配置回调
#include "Core/FrameInFlight.h"

// P2-6：点光源上限不再由 UBO 里的固定数组决定，而是由灯缓冲的容量决定。
// 1024 条 × 32 字节 = 32 KiB / 帧槽，三帧槽共 96 KiB。
constexpr uint32_t kMaxPointLights = 1024;
#define WIDTH 1920
#define HEIGHT 1080

class DescriptorManager;
class CameraController;
namespace tiny { class RenderGraphBlackboard; }

struct GlobalUbo
{
	glm::mat4 projectionView{ 1.f };

	alignas(16) glm::vec4 ambientLightColor{ 1.f, 1.f, 1.f, .05f };
	alignas(16) glm::vec4 lightDirection{ 1.f, 1.f, 1.f, 0.f };
	alignas(16) glm::vec4 lightColor{ 1.f, 1.f, 1.f, 1.f };
	alignas(16) glm::vec4 cameraPos{ 0.f };

	alignas(16) int numLights = 0;
	float exposure = 1.0f;   // D-2 起光照着色器不再读它，保留字段是为了不动 UBO 布局
	// P2-6：灯数组搬出 UBO，放到 set 0 binding 19 的 SSBO（lighting.frag 的
	// `LightBuffer`）。这里只剩上面的 numLights —— 上限从「UBO 里 100 条固定数组」
	// 变成「缓冲能装多少」（kMaxPointLights）。搬家理由：灯是每帧整体重写的流数据，
	// 占着 UBO 的 3.2 KB 只会把其他每帧参数挤出去，也让 100 盏变成硬编码上限。

	// Previous rendered frame's projection * view. Present uses it to
	// reproject each pixel's world position into screen space and derive a
	// camera motion vector for motion blur.
	// std140 里 mat4 的起点必须 16 字节对齐。P2-6 之前这个偏移是被上面
	// pointLights 数组的 alignas(16) 顶到 144 的；数组搬走后前面的 float 只到
	// 136，所以这里显式写上 alignas，宁可多 8 字节空洞也不让 C++ 与 GLSL 错位。
	alignas(16) glm::mat4 previousProjectionView{ 1.f };

	// F6：3 级联阴影。矩阵放在 UBO 尾部而不是单独的 SSBO —— 光照着色器本来
	// 每帧就要读这个 block，多 3 个 mat4 比多一次描述符绑定便宜。
	glm::mat4 shadowMatrices[3]{ glm::mat4(1.f), glm::mat4(1.f), glm::mat4(1.f) };
	// xyz = 每级联覆盖的最远视深度（用来选级），w = 实际启用的级联数
	alignas(16) glm::vec4 shadowCascadeSplits{ 0.f, 0.f, 0.f, 3.f };
	// x = 1/分辨率（纹素尺寸）, y = 强度, z = PCF 半径（纹素）, w = 是否启用
	alignas(16) glm::vec4 shadowParams{ 1.f / 2048.f, 0.65f, 1.5f, 1.f };

	// B：全场景距离雾。x = 起始距离(m), y = 密度(1/m), z = 保留,
	// w = 是否启用。放在 UBO 尾部而不是新开 uniform，避免多一次绑定。
	alignas(16) glm::vec4 fogParams{ 80.f, 0.00045f, 0.f, 1.f };

	// x = 阴影滤波模式：0 = PCF，1 = PCSS。其它分量保留。
	// 单独开一个 vec4 而不是复用 fogParams.z，避免雾/阴影参数互相污染。
	alignas(16) glm::vec4 shadowFilterParams{ 0.f, 0.f, 0.f, 0.f };

	// TM-13：x = 是否按簇取灯（0 = 逐灯遍历）, y = near, z = far, w 保留。
	// 放在 UBO 尾部：四个旧着色器只声明到 previousProjectionView，加在末尾不动已有偏移。
	alignas(16) glm::vec4 clusterParams{ 0.f, 0.1f, 5000.f, 0.f };

	// P4-6：虚拟阴影图。四级 clipmap 的矩阵与级参数接在 UBO 尾部；页表不进
	// UBO（4096 条 32 位 = 16 KiB，会把每帧参数撑大），走 set 0 binding 21 的
	// SSBO —— 它只是「页 -> 图集瓦片」的查表。
	glm::mat4 vsmMatrices[4]{ glm::mat4(1.f), glm::mat4(1.f), glm::mat4(1.f), glm::mat4(1.f) };
	// xyz = 级中心（世界空间），w = halfExtent（该级覆盖半边长，米）。
	alignas(16) glm::vec4 vsmLevels[4]{};
	// x = 是否启用（0 = 整条走 CSM），y = 页边长（纹素），z = 图集分辨率，
	// w = 每边页数。着色器用后三个把 uv 拆成「页 + 页内偏移」再拼图集 uv。
	alignas(16) glm::vec4 vsmParams{ 0.f, 128.f, 8192.f, 32.f };

	// B1（决策 167）：视口显示模式的全局开关位。x > 0.5 = Unlit
	// （lighting.frag 直接输出 albedo，跳过直接光/间接光/雾/天光遮蔽）。
	alignas(16) glm::vec4 debugFlags{ 0.f, 0.f, 0.f, 0.f };

	// A5：距离雾的高度衰减与相函数各向异性。x = 高度衰减系数(1/m，0 = 均匀雾，
	// 保持旧行为), y = Henyey-Greenstein 各向异性 g（0 = 各向同性）, z = 高度参考面
	// （世界 y = 0，米，暂不暴露）, w 保留。接在 UBO 尾部，不动已有偏移。
	alignas(16) glm::vec4 fogParams2{ 0.f, 0.f, 0.f, 0.f };

	// P7-5：逐像素随机灯采样。x = 是否启用（0 = 遍历簇内全部灯）, y = 每像素抽几盏,
	// z = 触发阈值（灯数超过它才采样，计划要求 256）, w = 帧序号（逐帧抖动，供 TAA 时域累积）。
	// 接在 UBO 尾部：不动已有偏移，四个旧着色器只声明到自己需要的最后一个成员。
	alignas(16) glm::vec4 stochasticLightParams{ 0.f, 8.f, 256.f, 0.f };

	// 决策 235：天空球（sky_sphere.frag，借鉴 UE 的天空与太阳盘实现）。接在 UBO 尾部。
	// skyParams: x = 贴图亮度倍率, y = 贴图朝向（弧度）, z = 饱和度, w = 光晕强度
	// skyDisk:   x = cos(太阳半顶角)（>= 1 = 不出日盘）, y = 日盘亮度缩放,
	//            z = 光晕锐度（1 = UE 的 HG 原形）, w = 地平线以下收敛强度
	alignas(16) glm::vec4 skyParams{ 1.f, 0.f, 1.f, 0.5f };
	alignas(16) glm::vec4 skyDisk{ 1.f, 8.f, 1.f, 1.f };
};

// ---------------------------------------------------------------------------
// 编译期校验 C++ 结构与 GLSL std140 布局严格一致。
// 偏移值必须和 shaders/*.vert|frag 中 GlobalUbo 的声明一一对应；
// 一旦有人调整成员顺序或类型，这里会直接编译失败，而不是等到运行时画面错乱。
// ---------------------------------------------------------------------------
static_assert(offsetof(GlobalUbo, projectionView)    == 0,   "GlobalUbo.projectionView 偏移错误");
static_assert(offsetof(GlobalUbo, ambientLightColor) == 64,  "GlobalUbo.ambientLightColor 偏移错误");
static_assert(offsetof(GlobalUbo, lightDirection)    == 80,  "GlobalUbo.lightDirection 偏移错误");
static_assert(offsetof(GlobalUbo, lightColor)        == 96,  "GlobalUbo.lightColor 偏移错误");
static_assert(offsetof(GlobalUbo, cameraPos)         == 112, "GlobalUbo.cameraPos 偏移错误");
static_assert(offsetof(GlobalUbo, numLights)         == 128, "GlobalUbo.numLights 偏移错误");
static_assert(offsetof(GlobalUbo, exposure)          == 132, "GlobalUbo.exposure 偏移错误");
static_assert(offsetof(GlobalUbo, previousProjectionView) == 144,
	"GlobalUbo.previousProjectionView offset mismatch");
static_assert(offsetof(GlobalUbo, shadowMatrices) == 208,
	"GlobalUbo.shadowMatrices offset mismatch");
static_assert(offsetof(GlobalUbo, shadowCascadeSplits) == 208 + 3 * sizeof(glm::mat4),
	"GlobalUbo.shadowCascadeSplits offset mismatch");
static_assert(offsetof(GlobalUbo, shadowParams) == 208 + 3 * sizeof(glm::mat4) + sizeof(glm::vec4),
	"GlobalUbo.shadowParams offset mismatch");
static_assert(offsetof(GlobalUbo, fogParams) == 208 + 3 * sizeof(glm::mat4) + 2 * sizeof(glm::vec4),
	"GlobalUbo.fogParams offset mismatch");
static_assert(offsetof(GlobalUbo, shadowFilterParams) == 208 + 3 * sizeof(glm::mat4) + 3 * sizeof(glm::vec4),
	"GlobalUbo.shadowFilterParams offset mismatch");
static_assert(offsetof(GlobalUbo, clusterParams) == 208 + 3 * sizeof(glm::mat4) + 4 * sizeof(glm::vec4),
	"GlobalUbo.clusterParams offset mismatch");
static_assert(offsetof(GlobalUbo, vsmMatrices) == 208 + 3 * sizeof(glm::mat4) + 5 * sizeof(glm::vec4),
	"GlobalUbo.vsmMatrices offset mismatch");
static_assert(offsetof(GlobalUbo, vsmLevels) == 208 + 7 * sizeof(glm::mat4) + 5 * sizeof(glm::vec4),
	"GlobalUbo.vsmLevels offset mismatch");
static_assert(offsetof(GlobalUbo, vsmParams) == 208 + 7 * sizeof(glm::mat4) + 9 * sizeof(glm::vec4),
	"GlobalUbo.vsmParams offset mismatch");
static_assert(offsetof(GlobalUbo, debugFlags) == 208 + 7 * sizeof(glm::mat4) + 10 * sizeof(glm::vec4),
	"GlobalUbo.debugFlags offset mismatch");
static_assert(offsetof(GlobalUbo, stochasticLightParams) == 208 + 7 * sizeof(glm::mat4) + 12 * sizeof(glm::vec4),
	"GlobalUbo.stochasticLightParams offset mismatch");
static_assert(offsetof(GlobalUbo, fogParams2) == 208 + 7 * sizeof(glm::mat4) + 11 * sizeof(glm::vec4),
	"GlobalUbo.fogParams2 offset mismatch");
static_assert(offsetof(GlobalUbo, skyParams) == 208 + 7 * sizeof(glm::mat4) + 13 * sizeof(glm::vec4),
	"GlobalUbo.skyParams offset mismatch");
static_assert(offsetof(GlobalUbo, skyDisk) == 208 + 7 * sizeof(glm::mat4) + 14 * sizeof(glm::vec4),
	"GlobalUbo.skyDisk offset mismatch");
static_assert(sizeof(GlobalUbo) == 208 + 7 * sizeof(glm::mat4) + 15 * sizeof(glm::vec4),
	"GlobalUbo size mismatch");

struct SimplePushConstantData
{
	glm::mat4 modelMatrix{ 1.f };
	glm::mat4 normalMatrix{ 1.f };

	// D-3 bindless：材质下标 + 是否有效，替代原来"每换材质重绑一次描述符集"。
	//
	// 用两个 uint32 而不是一个（+padding），是为了让内存布局和 GLSL 里的
	// `uvec2 material` 精确对上 —— std430 下 uvec2 占 8 字节、对齐 8，
	// 而 C++ 的 [mat4][mat4][uvec2] 恰好也是 128 + 8 = 136，两边一致。
	// 用 uint 而不是 int：着色器里直接拿去索引数组，省一次转换。
	uint32_t materialId = 0;      // 材质槽位下标（kInvalidMaterialSlot 时取 0）
	uint32_t materialValid = 0;   // 0 = 天空盒/网格这类不需要材质的物体
	float alphaCutoff = 0.5f;
	uint32_t alphaMasked = 0;

	// 1 = 材质没有 albedo 贴图，着色器改画程序化棋盘格。
	// 为什么需要它：编辑器里新建的实体用的是占位材质（没有任何贴图），
	// 采样默认白纹理会渲染成一团纯白，看不出形状与朝向。
	uint32_t albedoFallback = 0;

// 棋盘格密度：把局部坐标乘以它，使"最大尺寸上正好 N 格"。
// 必须由 CPU 按模型包围盒算出来 —— 不同模型的局部尺寸能差上百倍，
// 写死一个常数会导致大模型糊成一片灰、小模型只有一格。
float checkerScale = 1.0f;

	// 有 UV 时的 UV 归一化：p = (uv - zw) * xy。
	// 不同模型的 UV 可能只占 [0,1] 的一小块（Quad-Sphere 是 0.05~0.43），
	// 不归一化的话 8 格棋盘在球上只会显示两三个大格子。
	//
	// alignas(16)：GLSL std430 的 vec4 必须 16 字节对齐；而 C++ 的 glm::vec4
	// 默认只有 4 字节对齐。不加这个会悄悄错开 8 字节，材质字段全乱。
	alignas(16) glm::vec4 checkerUvTransform{ 1.0f, 1.0f, 0.0f, 0.0f };

	// 1 = 顶点色程序化地形。该分支在 G-Buffer 法线写入之后、材质采样之前生效。
	uint32_t terrainMode = 0;

	// Stage 6 terrain material parameters fill the 32-byte aligned tail.
	float terrainMinY = 0.0f;
	float terrainHeightRange = 1.0f;
	float terrainDetailStrength = 0.65f;
	float terrainUvTiling = 1.0f;
	uint32_t terrainMaterialStyle = 0;
	// Dither-based LOD transition: blend is incoming coverage. Mode 0 = off,
	// 1 = outgoing LOD, 2 = incoming LOD.
	float terrainLodBlend = 1.0f;
	uint32_t terrainLodBlendMode = 0;

	// F1：非 0 表示这帧的几何由 SceneGpuBatch 的间接命令提交，
	// 顶点/片元着色器据此改用实例缓冲里的矩阵与材质参数。
	uint32_t gpuScene = 0;
	// F2-b：地形 chunk 走 arena 批量提交时非 0，顶点着色器从 set 3 的
	// chunk 实例表里按 gl_InstanceIndex 取模型矩阵。
	uint32_t terrainBatched = 0;

	// C1：平面反射第二遍几何。clipMode 非 0 时丢弃世界坐标 y < clipY 的片元。
	// 反射相机在水面下方，若保留水下湖底会挡住水面之上的反射内容。
	// 主视角固定 clipMode = 0，因此这两个字段对正常渲染没有影响。
	float clipY = 0.0f;
	uint32_t clipMode = 0;

	// 偏移必须在编译期钉死，否则"某个字段悄悄移位"会导致材质错乱，
	// 而且这类错乱看起来像"贴图加载错了"，极难往回追。
	static constexpr size_t kMaterialOffset = 2 * sizeof(glm::mat4);
};
static_assert(offsetof(SimplePushConstantData, materialId)    == SimplePushConstantData::kMaterialOffset,     "materialId 偏移必须紧跟两个 mat4");
static_assert(offsetof(SimplePushConstantData, materialValid) == SimplePushConstantData::kMaterialOffset + 4, "materialValid 必须紧跟 materialId");
static_assert(offsetof(SimplePushConstantData, alphaCutoff) == SimplePushConstantData::kMaterialOffset + 8,
	"alphaCutoff must follow the material uvec2");
static_assert(offsetof(SimplePushConstantData, alphaMasked) == SimplePushConstantData::kMaterialOffset + 12,
	"alphaMasked must follow alphaCutoff");
static_assert(offsetof(SimplePushConstantData, albedoFallback) == SimplePushConstantData::kMaterialOffset + 16,
	"albedoFallback must follow alphaMasked");
static_assert(offsetof(SimplePushConstantData, checkerScale) == SimplePushConstantData::kMaterialOffset + 20,
"checkerScale must follow albedoFallback");
static_assert(offsetof(SimplePushConstantData, checkerUvTransform) == SimplePushConstantData::kMaterialOffset + 32,
	"checkerUvTransform must be 16-byte aligned after checkerScale");
static_assert(offsetof(SimplePushConstantData, terrainMode) == SimplePushConstantData::kMaterialOffset + 48,
"terrainMode must be at the end of the material push block");
static_assert(offsetof(SimplePushConstantData, terrainMinY) == SimplePushConstantData::kMaterialOffset + 52,
"terrainMinY must follow terrainMode");
static_assert(offsetof(SimplePushConstantData, terrainHeightRange) == SimplePushConstantData::kMaterialOffset + 56,
"terrainHeightRange must follow terrainMinY");
static_assert(offsetof(SimplePushConstantData, terrainDetailStrength) == SimplePushConstantData::kMaterialOffset + 60,
"terrainDetailStrength must follow terrainHeightRange");
static_assert(offsetof(SimplePushConstantData, terrainUvTiling) == SimplePushConstantData::kMaterialOffset + 64,
"terrainUvTiling must follow terrainDetailStrength");
static_assert(offsetof(SimplePushConstantData, terrainMaterialStyle) == SimplePushConstantData::kMaterialOffset + 68,
"terrainMaterialStyle must follow terrainUvTiling");
static_assert(offsetof(SimplePushConstantData, terrainLodBlend) == SimplePushConstantData::kMaterialOffset + 72,
"terrainLodBlend must follow terrainMaterialStyle");
static_assert(offsetof(SimplePushConstantData, terrainLodBlendMode) == SimplePushConstantData::kMaterialOffset + 76,
"terrainLodBlendMode must follow terrainLodBlend");
static_assert(offsetof(SimplePushConstantData, terrainBatched) == SimplePushConstantData::kMaterialOffset + 84,
	"terrainBatched must follow gpuScene");
static_assert(offsetof(SimplePushConstantData, gpuScene) == SimplePushConstantData::kMaterialOffset + 80,
	"gpuScene must follow terrainLodBlendMode");
static_assert(offsetof(SimplePushConstantData, clipY) == SimplePushConstantData::kMaterialOffset + 88,
	"clipY must follow terrainBatched");
static_assert(offsetof(SimplePushConstantData, clipMode) == SimplePushConstantData::kMaterialOffset + 92,
	"clipMode must follow clipY");
// 结构体按 glm::mat4 的 16 字节对齐补齐：GLSL 侧块是 212 字节，C++ 侧 sizeof 是 224。
// push range 用 sizeof 是合法的，多出的 12 字节着色器不读。
static_assert(sizeof(SimplePushConstantData) == SimplePushConstantData::kMaterialOffset + 96,
	"push constant size must match GLSL layout (with padding)");

struct EngineSettings
{
	// W1：窗口标题进了配置。把它放在这里是刻意的 —— 调试时经常要按场景/质量档
	// 起好几个实例同时看，标题是区分它们唯一的可见标识，而它又必须能改。
	std::string windowTitle = "Tiny Engine";

	// F1：GPU 驱动提交（实例缓冲 + compute 剔除 + indirect draw）。
	// 关掉退回 CPU 逐实体逐子网格的旧路径，用来对比与排查。
	bool gpuSceneEnabled = true;
	// F2-b：地形 chunk 合并进共享网格缓冲 + 一条 indirect draw。关掉回到逐
	// chunk 绑定 + 逐 chunk drawIndirectCount 的旧路径。
	bool terrainBatchEnabled = true;
	// F2-c：浮动原点。相机相对原点的水平距离超过阈值时，把整棵场景平移回原点附近，
	// 原点的绝对位移记在 worldOrigin 里（double），用来抵消 float 精度损失。
	bool originRebaseEnabled = true;
	float originRebaseThreshold = 1024.0f;
	// 实例数低于该阈值时不走 GPU 批：几十个间接绘制比直接绘制还慢。
	uint32_t gpuSceneMinInstances = 256;
	// 调试/验证用：忽略阈值，强制走 GPU 路径（缩略场景也能覆盖这条路径）。
	bool gpuSceneForce = false;
	// F1-b：把可批模型合并进一份全局顶点/索引缓冲，一次 multidraw 提交。
	// 关掉退回 F1-a 的「每模型一次 bind + 一组建 indirect 命令」。
	bool gpuMergedBuffers = true;
	// F1-c：Hi-Z 遮挡剔除。关掉只保留 6 平面视锥剔除（用来对比与排查）。
	// Hi-Z 金字塔已退役（决策 109）：没有消费者，字段保留只为兼容旧 CLI 与面板。
	bool hizEnabled = true;
	// F1-d：屏幕空间误差剔除。投影后包围球半径小于这个像素数的组直接剔除，0 = 关闭。
	float gpuSceneMinScreenPixels = 0.0f;
	// 调试/验证用：没有外部实例时，用第一个可批模型复制 N 份注入实例缓冲（粒子/体素的替身）。
	uint32_t gpuSceneExternalDebugCount = 0;

	bool ssaoEnabled = true;
	float ssaoRadius = 0.5f;
	float ssaoBias = 0.025f;
	int ssaoKernelSize = 16;

	// F6-01：水面近场屏幕空间反射。默认开 —— 没有它时近岸只反射环境贴图，
	// 岸线/桥墩这类屏幕内几何完全不会出现在水面上。
	bool ssrEnabled = true;
	// SSR 射线最远距离（米）。超过这个距离/屏幕外的内容回退到平面反射/IBL。
	float ssrMaxDistance = 200.0f;
	// F6：方向光级联阴影（3 级 / 2048²）。默认开 —— 阴影是「画面像不像真的」里
	// 性价比最高的一项，关掉只是排查用。
	bool shadowEnabled = true;
	// P4-6 / P4-4e：虚拟阴影图（四级 clipmap + 页表采样）。现在是**默认**的方向光
	// 阴影路径 —— 它替代 CSM 之后阴影 Pass 的绘制开销归零（决策 89）；--no-vsm 显式
	// 回到 CSM（回退与 A/B 都用它）。
	bool vsmEnabled = true;
	// 最远阴影距离（米）。越大覆盖越远，但同样的 2048² 摊到更大范围就更糊。
	float shadowDistance = 90.0f;
	// 阴影强度：0 = 完全不加暗，1 = 全黑遮挡。0.65 是不把暗部压死的经验值。
	float shadowStrength = 0.65f;
	// 阴影滤波：0 = PCF（固定核，开销低），1 = PCSS（接触硬化软阴影）。
	int shadowFilterMode = 0;
	// P4-5：阴影几何复用 P2 的可见实例表 —— 每级联一次剔除 + 一条合并网格的 indirect。
	// 关掉退回「CPU 逐实体逐子网格」的旧提交（排查 / A-B 对比用）。阴影故意不看
	// gpuSceneMinInstances 阈值：主视图在小场景上逐子网格更省，阴影却要每级联重画一遍。
	bool shadowGpuBatch = true;
	// CSM 级联是否绘制。默认关 —— P4-4e 起方向光阴影由 VSM 接管；--no-vsm 会把它
	// 重新打开（回退路径）。--no-csm 仍留着，用来单独量「VSM 替代 CSM 后」的阴影
	// Pass 时间：P4-4d 之后 VSM 已覆盖 ±153.6 米，画面上只剩更远处的差异。
	bool csmEnabled = false;
	// B-03: compare GPU-selected LOD/visibility against a CPU mirror. Enabled
	// only by --terrain-test; production frames skip the mirror entirely.
	bool terrainGpuSelectionSelfTest = false;

	glm::vec4 directionalLightDir{ -1.0f, -1.0f, 1.0f, 0.0f };
	glm::vec4 directionalLightColor{ 1.0f, 1.0f, 1.0f, 1.0f };

	// 曝光。1.0 在这里是"物理正确"的值：
	// split-sum IBL 的能量已经归一化（irradiance 存的是 E/PI，
	// specular 走 prefiltered x BRDF-LUT），所以 1.0 直接给到合理画面。
	// 实测：老 IBL 在 1.0 下 95.9% 像素过曝，换成 split-sum 后降到 7.1%。
	// D-2 起曝光在 PresentPass 里生效（在 Bloom 之后、tonemap 之前）——
	// 放在光照通道里会让 Bloom 的阈值随曝光一起变，调曝光时辉光强度会乱跳。
	float exposure = 1.0f;
	// 决策 257：IBL / 雾色 / 水面环境反射的环境光缩放（1 = 正常，夜间气候带压暗）。
	float ambientScale = 1.0f;

	// TD-03：动态分辨率。只改变 G-Buffer / SSAO / HDR / Bloom 中间目标，
	// 交换链和管线保持不变；Present 负责把低分辨率 HDR 上采样到窗口。
	float renderScale = 1.0f;

	// ---- Bloom（D-2）----
	// 阈值作用在线性 HDR 上，1.0 ≈ 刚好"纯白"的亮度。
	//
	// 这几个默认值是实测调出来的（同一机位截屏 + 逐像素对照，见 D-2 提交说明）：
	//   阈值 1.0 / 强度 0.04：变化超过 8 的像素只有 17%，肉眼基本看不出辉光；
	//   阈值 1.0 / 强度 0.25：整片天空都在阈值之上，画面像蒙了一层灰白雾；
	//   阈值 1.8 / 强度 0.30：终于能看出辉光，但把天窗那块过曝墙面整片糊白了；
	//   阈值 0.2 / 强度 0.8 ：极端值（60.9% 像素过曝）—— 只用来自检链路是否接通。
	// 最终 2.2 / 0.5 / 0.12：辉光收敛成"围绕强光的一圈柔和外溢"，
	// 全屏均值与基线只差 1.2（183.5 -> 182.3），画面结构完全保留。
	bool  bloomEnabled = true;
	float bloomThreshold = 2.2f;
	float bloomKnee = 0.5f;      // 软膝盖宽度，避免阈值边界出现硬边
	float bloomIntensity = 0.12f;

	// Camera motion blur. Screen-space velocity comes from reprojecting the
	// current world position with the previous frame's view-projection matrix.
	bool  motionBlurEnabled = true;
	float motionBlurStrength = 1.0f;
	float motionBlurMaxRadius = 0.035f;

	// TAA（时域抗锯齿）。历史混合权重越高越稳，但快速运动会拖影；
	// jitterScale 用来在自检/对比截图中关掉亚像素抖动。
	bool  taaEnabled = true;
	float taaBlend = 0.9f;
	float taaJitterScale = 1.0f;

	// 水面（Lighting 之后的前向混合通道）。默认高度 2m：地形默认 0~25m，
	// 低洼处形成湖泊，山峰仍然露出水面。waveStrength/Speed 是整体缩放，
	// 调 0 可以得到完全静止的镜面水。
	bool  waterEnabled = true;
	float waterLevel = 2.0f;
	float waterWaveStrength = 1.0f;
	float waterWaveSpeed = 1.0f;
	// C1：半分辨率平面反射。关闭后水面回退到仅环境贴图反射，
	// 方便 A/B 和低配机器省掉第二遍几何+光照。
	bool  waterPlanarReflection = true;
	// A22：水下与焦散。-1 = 按相机高度自动判定（cameraPos.y < waterLevel 就算水下），
	// 0/1 是强制关/开，用来做 A/B 与金标。
	int   waterUnderwaterMode = -1;
	float waterBendScale = 1.0f;
	float waterCausticStrength = 0.6f;

	// B：全场景距离雾（空气透视）。远处地形/水面/玻璃一起淡出到环境图
	// 的地平线颜色，解决 4km 水面只剩一块硬切镜面、远山边界过锐的问题。
	// density 是 1/m：0.00045 在 1km 处约 34%，4km 约 83%。
	bool  fogEnabled = true;
	float fogStart = 80.0f;
	float fogDensity = 0.00045f;
	// A5：高度雾。heightFalloff 是 1/m（0 = 均匀雾，保持旧画面）；anisotropy 是
	// HG 相函数 g（0 = 各向同性，>0 朝向太阳时雾更亮）。
	float fogHeightFalloff = 0.0f;
	float fogAnisotropy = 0.0f;

	// F6-05：体积云。默认关闭 —— 云会遮挡远景，开着会改变所有现有场景的
	// 对比截图；需要时在 Inspector 添加「体积云」场景组件，或用 --cloud-demo。
	// coverage 是云量，density 是消光系数，步数是每像素最多采样次数。
	bool  cloudEnabled = false;
	float cloudCoverage = 0.45f;
	float cloudDensity = 0.9f;
	float cloudBaseHeight = 120.0f;
	float cloudThickness = 90.0f;
	float cloudSpeed = 4.0f;
	float cloudAbsorption = 0.9f;
	float cloudAmbient = 0.35f;
	int   cloudSteps = 48;

	// A27 云影投射：把云层积分成俯视覆盖度图（CloudShadowPass），lighting.frag 沿太阳方向
	// 投影采样它来压暗直射日光。worldSize 是图覆盖的世界边长（米），strength=0 等于关掉。
	// TD-35：这张图同时被 godray/sunflare 用来判断「太阳在不在云后」，所以覆盖范围必须
	// 够到相机->太阳视线与云层中线的交点：主机位在云下 100 m、太阳高度角 10 度时交点约 570 m，
	// 但 1 度时约 5.7 km。8192 m（半边长 4096 m）覆盖了 3 度以上；纹素 16 m（512 分辨率），
	// 对云影这种本身就是几十米级软边的东西够用。
	bool  cloudShadowEnabled = true;
	float cloudShadowStrength = 0.75f;
	float cloudShadowWorldSize = 8192.0f;
	int   cloudShadowSteps = 12;
	float cloudShadowExtinction = 0.030f;
	glm::vec4 cloudColor{ 1.0f, 1.0f, 1.0f, 1.0f };

	// F6-06：太阳盘与镜头光晕。默认关闭，避免改变现有场景的曝光/对比。
	// 方向与颜色不单独存：SunFlarePass 跟随 scene.environment 的方向光，
	// 保证“画面里看到的太阳”和“照亮场景的光”始终是同一个方向。
	bool  sunEnabled = false;
	float sunIntensity = 12.0f;
	float sunAngularRadius = 0.8f; // 度
	float sunGlow = 0.35f;
	float sunFlareIntensity = 0.8f;
	int   sunFlareGhosts = 7;
	bool  sunOcclusion = true;
	glm::vec4 sunColor{ 1.0f, 0.96f, 0.88f, 1.0f };

	// F6-07：地形植被。默认关闭 —— 草和树会显著改变地形外观，也会带来额外
	// 的实例生成/绘制开销；需要时在 Inspector 添加「植被」场景组件。
	// grassDensity 是每平方米草簇数，treeDensity 是每 1000 平方米树数。
	bool  vegetationEnabled = false;
	float vegetationGrassDensity = 0.8f;
	float vegetationGrassDistance = 50.0f;
	// 草最大绘制半径（米）：草只渲染在该半径内，外缘抖动淡出；0 = 跟随 vegetationGrassDistance。
	float vegetationGrassMaxDistance = 45.0f;
	float vegetationGrassHeight = 0.55f;
	float vegetationTreeDensity = 1.2f;
	float vegetationTreeDistance = 120.0f;
	// 3D 树绘制半径（米）：超过该距离的树改用广告牌 impostor；0 = 跟随 vegetationTreeDistance。
	float vegetationTreeBillboardDistance = 90.0f;
	float vegetationTreeHeight = 7.0f;
	float vegetationWindStrength = 0.6f;
	int   vegetationSeed = 1337;
	glm::vec4 vegetationGrassColor{ 0.24f, 0.36f, 0.10f, 1.0f };
	glm::vec4 vegetationTreeColor{ 0.12f, 0.24f, 0.08f, 1.0f };

	// A20 天气系统：降水粒子 + 湿地反射 + 闪电补光。数据源是场景组件 scene.weather，
	// 这里只是渲染器每帧读的缓存；组件缺失 = 晴天、无湿润、无闪电。
	bool  weatherEnabled = false;
	int   weatherType = 0;            // 0=雨 1=雪
	float weatherIntensity = 1.0f;    // 降水强度：粒子数量缩放（0=不下）
	float weatherWindSpeed = 3.0f;
	float weatherWetness = 0.0f;      // 湿地反射 0..1，lighting.frag 拿它压粗糙度
	float weatherLightningRate = 0.0f;    // 每秒闪电次数
	float weatherLightningStrength = 0.0f;
	float weatherTime = 0.0f;         // 天气自己的累计时间（秒），闪电窗口按它取模
	float weatherFlash = 0.0f;        // 本帧闪电脉冲 0..1，由 Application 每帧算好
	glm::vec4 weatherRainColor{ 0.72f, 0.78f, 0.90f, 1.0f };
	glm::vec4 weatherSnowColor{ 1.0f, 1.0f, 1.0f, 1.0f };
	glm::vec4 vegetationTrunkColor{ 0.22f, 0.14f, 0.08f, 1.0f };

	// F6-08：场景散布岩石（RockPass 写入 G-Buffer）。数据源是场景组件 scene.rocks。
	bool  rocksEnabled = false;
	float rocksDensity = 2.0f;         // 每 1000 平方米岩石数
	float rocksDrawDistance = 320.0f;  // 可见距离（米）
	float rocksMinScale = 0.32f;       // 岩石半径（米）下限
	float rocksMaxScale = 3.2f;        // 岩石半径（米）上限
	int   rocksSeed = 7919;
	// F6-09：地形洼地积水（池塘 / 小湖，PondPass 在 Water 之后叠加）。数据源 scene.ponds。
	bool  pondsEnabled = false;
	int   pondsCount = 128;
	float pondsMinRadius = 6.0f;
	float pondsMaxRadius = 85.0f;
	float pondsMaxDepth = 6.0f;
	float pondsRippleStrength = 1.0f;
	int   pondsSeed = 7919;
	glm::vec4 pondsShallowColor{ 0.30f, 0.52f, 0.45f, 1.0f };
	glm::vec4 pondsDeepColor{ 0.05f, 0.16f, 0.17f, 1.0f };
// ---- 场景效果组件（scene.godrays / scene.ssgi / scene.gtao / scene.contact /
// scene.npr / scene.grade / scene.lens / scene.dof / scene.distort /
// scene.atmosphere / scene.sky）的每帧缓存。
// 这里的默认值 = 各 r.* CVar 的注册默认值，所以旧场景文件（sceneComponents 里
// 还没有这些条目）的画面与组件化之前逐像素一致。
bool  godRaysEnabled = true;
float godRaysIntensity = 0.6f;
float godRaysDensity = 1.1f;
float godRaysDecay = 0.94f;
float godRaysWeight = 0.12f;
float godRaysThreshold = 1.0f;
float godRaysFalloff = 4.0f;
int   godRaysSamples = 24;
glm::vec4 godRaysColor{ 1.0f, 0.95f, 0.85f, 1.0f };

bool  ssgiEnabled = true;
float ssgiStrength = 0.6f;
float ssgiRadius = 0.6f;

bool  gtaoEnabled = true;
int   gtaoDirections = 6;
int   gtaoSteps = 6;
float gtaoStrength = 0.7f;

bool  contactEnabled = false;
float contactRadius = 0.5f;
float contactStrength = 1.0f;

bool  nprEnabled = false;
int   nprMode = 0;
int   nprBands = 3;
float nprOutline = 0.0f;

bool  gradeEnabled = true;
int   gradeTonemap = 0;
float gradeSaturation = 1.0f;
float gradeContrast = 1.0f;
float gradeGamma = 2.2f;
bool  gradeWhiteBalance = false;
float gradeTemp = 6500.0f;
float gradeTint = 0.0f;

bool  lensEnabled = true;
float lensVignette = 0.0f;
float lensChroma = 0.0f;
float lensDirt = 0.0f;

bool  dofEnabled = false;
float dofFocusDistance = 12.0f;
float dofAperture = 1.0f;
float dofMaxCoc = 12.0f;

bool  distortEnabled = false;
float distortCenterX = 0.5f;
float distortCenterY = 0.5f;
float distortRadius = 0.25f;
float distortFalloff = 0.6f;
float distortStrength = 0.0f;

bool  atmosphereEnabled = false;
float atmosphereMultiscatter = 1.0f;
float atmosphereSunScale = 1.0f;

bool  skyEnabled = true;
bool  skySphere = true;
float skyIntensity = 1.0f;
float skyRotation = 0.0f;
float skySaturation = 1.0f;
float skyHalo = 0.5f;
float skyHaloExponent = 1.0f;
float skyDisk = 8.0f;
float skyHorizon = 1.0f;
};

struct RenderTelemetry
{
	uint32_t drawCalls = 0;
	uint32_t triangles = 0;
	uint32_t vertices = 0;
	uint32_t subMeshesCulled = 0;
	uint32_t lodSubMeshesSkipped = 0;
	uint32_t terrainLod0Chunks = 0;
	uint32_t terrainLod1Chunks = 0;
	uint32_t terrainLod2Chunks = 0;
	uint32_t terrainLodBlends = 0;
	uint32_t terrainLodSwitches = 0;
	uint32_t terrainIndirectGroups = 0;
	uint32_t terrainMaterialBatches = 0;
	uint32_t terrainMaterialSwitches = 0;
	uint32_t terrainMaterialFallbacks = 0;

	// D-3：描述符集绑定次数。
	// 单列一个计数器是因为 bindless 的收益**只体现在这个数字上** ——
	// draw call 数不会变（还是 104），变的是一次绑定管多少绘制。
	// 没有它，就没法证明"整帧只绑一次"这件事真的生效了。
	uint32_t descriptorBinds = 0;

	void reset()
	{
		drawCalls = 0;
		triangles = 0;
		vertices = 0;
		subMeshesCulled = 0;
		lodSubMeshesSkipped = 0;
		terrainLod0Chunks = 0;
		terrainLod1Chunks = 0;
		terrainLod2Chunks = 0;
		terrainLodBlends = 0;
		terrainLodSwitches = 0;
		terrainIndirectGroups = 0;
		terrainMaterialBatches = 0;
		terrainMaterialSwitches = 0;
		terrainMaterialFallbacks = 0;
		descriptorBinds = 0;
	}
};

struct FrameInfo
{
// 每个在飞帧槽位对应的索引（0..kFramesInFlight-1）。
// 用来选择该帧专属的 UBO、全局描述符集和瞬时渲染目标。
uint32_t frameInFlightIndex;

// 本次 acquire 到的交换链图像索引。它与 frameInFlightIndex 语义完全不同：
// 交换链图像可能每帧变化，而 frame slot 是固定循环复用的。
uint32_t swapchainImageIndex;

// 从启动开始的逻辑帧号，用于日志 / 调试与 timeline semaphore 对照。
uint64_t frameNumber;

float frameTime;
VkCommandBuffer commandBuffer;

	EngineSettings& settings;
	RenderTelemetry& telemetry;
	// ImGui is built before the render graph executes, so performance counters
	// shown in the UI come from the last fully recorded frame.
	const RenderTelemetry& displayTelemetry;
	entt::registry& registry;
	const std::vector<entt::entity>& visibleEntities;

	glm::mat4 projectionMatrix;
	glm::mat4 viewMatrix;

	VkBuffer globalUboBuffer;
	DescriptorManager* descriptorManager = nullptr;
	TransformComponent* cameraTransform = nullptr;
	CameraController* cameraController = nullptr;

// T-06：图级黑板句柄（生命周期一帧，由 Application 每帧填）。
// 没有 RenderGraph 的消费者（ImGuiSystem）靠它取交接载荷；
// 有 RenderGraph 的 Pass 请直接用 graph.getBlackboard()。
tiny::RenderGraphBlackboard* blackboard = nullptr;

// 决策 139：抖动后的投影（TAA 亚像素抖动已加进 [2][0]/[2][1]），与主 UBO 的
// projectionView 是同一份矩阵。只有「必须和实际光栅化位置一致」的消费者才读它 ——
// 目前是 meshlet 路径的绘制矩阵；剔除、阴影、编辑器叠加仍读未抖动的 projectionMatrix
// （抖动进了剔除会让包围盒发颤）。
glm::mat4 renderProjectionMatrix{1.0f};

// 大世界地形：本帧相机远裁剪面（Scene::update 按地形包围盒算出，默认 5000）。
// 灯光簇、水面圆盘、角色射线等都要跟主投影同一个 far，否则剔除/建簇会错位。
float cameraFarPlane = 5000.0f;

// 决策 254：本帧平面反射的镜面水位与是否生效。ReflectionPass 的镜面会跟随相机附近
// 的池塘水位（池塘高于海平面数十~数百米）；WaterPass / PondPass 据此判断能否采反射图。
float planarReflectionLevel = 0.0f;
bool planarReflectionActive = false;
};
