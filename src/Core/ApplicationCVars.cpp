#include "Application.h"
#include "CVar.h"

// Win32 文件对话框（编辑器 Open/Save 用）。
// 放在引擎侧而不是编辑器层：编辑器不应依赖 windows.h。
// WIN32_LEAN_AND_MEAN 必须在 windows.h 之前定义，NOMINMAX 防止 min/max 宏
// 和 <algorithm> 的 std::min/std::max 打架。
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <commdlg.h>
#  pragma comment(lib, "comdlg32.lib")
#endif
#include "AssetPaths.h"
#include "Core/FrameInfo.h"
#include "Core/StartupLog.h"
#include "RHI/PipelineStats.h"
#include "RHI/FrameStats.h"
#include "RHI/StatRegistry.h"
#include "Render/ViewExtension.h"
#include "Render/Extensions/FilmGrainExtension.h"
#include "Render/GpuScene.h"
#include "Render/SparsePageAllocator.h"
#include "Render/VirtualShadowMap.h"
#include "RHI/RenderGraphBlackboard.h"
#include "Render/FramePayloads.h"
#include "RHI/StateCache.h"
#include "RHI/ResourceStats.h"
#include "RHI/QueueStats.h"
#include "Core/CliCatalog.h"
#include "Core/AssetPath.h"
#include "Core/AppEvents.h"
#include "Core/EventBus.h"
#include "RHI/ShaderReload.h"
#include "RHI/ScratchArena.h"
#include "RHI/FormatTable.h"
#include "RHI/TransientProbe.h"
#include "RHI/RenderGraphAlias.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include "Render/GeometryPass.h"
#include "Render/LightingPass.h"
#include "Render/CloudPass.h"
#include "Render/FogVolumePass.h"
#include "Render/BloomPass.h"
#include "Render/PresentPass.h"
#include "Render/UiCompositePass.h"
#include "Render/EditorOverlayPass.h"
#include "Render/SSAOPass.h"
#include "Render/GlassPass.h"
#include "Render/WaterPass.h"
#include "Render/ParticlePass.h"
#include "Render/ViewModelPass.h"
#include "Render/VegetationPass.h"
#include "Render/ReflectionPass.h"
#include "Render/SSRPass.h"
#include "Core/Material.h"
#include "Scene/SceneComponents.h"
#include "Render/TAAPass.h"
#include "Render/SunFlarePass.h"
#include "Render/ShadowPass.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Components.h"
#include "Scene/SkyCamera.h"
#include "Editor/SceneSerializer.h"
#include <cmath>
#include <unordered_map>

#include "Voxel/VoxelChunk.h"
#include "Render/ComputeProbePass.h"
#include "Render/CrossQueueProbePass.h"
#include "Render/SubresourceProbePass.h"
#include "Render/AutoExposurePass.h"
#include "Render/ClusterBuildPass.h"
#include <stdexcept>
#include <iostream>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <unordered_set>
#include <stb_image_write.h>
#include "Core/Profiler.h"
#include "RHI/GpuProfiler.h"
#include "RHI/Breadcrumbs.h"
#include "Core/TemporaryHashmap.h"

namespace
{

void setBoolCVar(const char* name, bool value)
{
	std::string error;
	if (!tiny::cvar::Registry::instance().set(name, value ? "true" : "false", error))
	{
		std::fprintf(stderr, "[cvar] %s\n", error.c_str());
	}
}

} // namespace

void FirstApp::setResizeTestEnabled(bool enabled)
{
	resizeTestEnabled = enabled;
}

void FirstApp::setMaterialStressEnabled(bool enabled)
{
	materialStressEnabled = enabled;
}

void FirstApp::setComputeProbeEnabled(bool enabled)
{
	computeProbePassPtr->setEnabled(enabled);
}

void FirstApp::setSubresourceTestEnabled(bool enabled)
{
if (subresourceProbePassPtr != nullptr)
subresourceProbePassPtr->setMode(enabled
? SubresourceProbePass::Mode::Positive
: SubresourceProbePass::Mode::Disabled);
}

void FirstApp::setRenderScale(float scale)
{
	scene->getSettings().renderScale = std::clamp(scale, 0.25f, 1.0f);
}

void FirstApp::setBloomEnabled(bool enabled)
{
	// 和 ImGui 里那两个复选框走的是完全相同的路径
	scene->getSettings().bloomEnabled = enabled;
}

void FirstApp::setSSAOEnabled(bool enabled)
{
	scene->getSettings().ssaoEnabled = enabled;
}

void FirstApp::setTAAMatrixReprojection(bool enabled)
{
// P5-2 的回退开关：把重投影来源从「速度图」切回「上一帧矩阵 × 当前世界位置」。
// TAAPass 在 initAll() 里才创建，所以先记字段，创建后再转发。
taaMatrixReprojection = enabled;
if (taaPassPtr != nullptr)
taaPassPtr->setMatrixReprojection(enabled);
}

void FirstApp::setVelocityProbe(bool enabled)
{
velocityProbe = enabled;
if (taaPassPtr != nullptr)
taaPassPtr->setVelocityProbe(enabled);
}

void FirstApp::setVelocityDiffView(bool enabled)
{
    velocityDiffView = enabled;
    if (taaPassPtr != nullptr)
        taaPassPtr->setVelocityDiffView(enabled);
}

void FirstApp::setVelocityRawView(bool enabled)
{
    // 决策 136 复核（三）：把速度附件原样读回来（texelFetch），判断附件里到底存了什么。
    velocityRawView = enabled;
    if (taaPassPtr != nullptr)
    {
        taaPassPtr->setVelocityRawView(enabled);
    }
}

void FirstApp::setTAAClassicKernel(bool enabled)
{
// P5-3 的回退开关：退回 3x3 全收的邻域（不做世界半径过滤、也不按覆盖率降权重）。
taaClassicKernel = enabled;
if (taaPassPtr != nullptr)
taaPassPtr->setClassicKernel(enabled);
}

void FirstApp::setMotionBlurMatrix(bool enabled)
{
	// P5-4 的回退开关：PresentPass 在 initAll() 里创建，这里只记下来、创建后转发。
	if (presentPassPtr != nullptr)
		presentPassPtr->setMotionBlurMatrix(enabled);
}

void FirstApp::setTAAEnabled(bool enabled)
{
	// 与 ImGui 面板共用同一条路径；关掉后 TAA Pass 仍会运行（输出当前帧），
	// 只是历史权重为 0 —— 下游 Bloom/Present 始终能读到合法的 taaOutput。
	scene->getSettings().taaEnabled = enabled;
}

void FirstApp::setWaterEnabled(bool enabled)
{
	scene->getSettings().waterEnabled = enabled;
}

void FirstApp::setSSREnabled(bool enabled)
{
	// SSR 只在水面存在时有意义；描述符重建由帧循环里的 ssrWanted 检查负责。
	scene->getSettings().ssrEnabled = enabled;
}

void FirstApp::setGpuSceneEnabled(bool enabled)
{
	setBoolCVar("r.gpuscene.enabled", enabled);
	scene->getSettings().gpuSceneEnabled = enabled;
}

void FirstApp::setGpuSceneForced(bool forced)
{
	setBoolCVar("r.gpuscene.force", forced);
	scene->getSettings().gpuSceneForce = forced;
}

void FirstApp::setGpuMergedBuffers(bool enabled)
{
	setBoolCVar("r.gpuscene.noMergedBuffers", !enabled);
	scene->getSettings().gpuMergedBuffers = enabled;
}

void FirstApp::setMeshletCullEnabled(bool enabled)
{
    meshletCullRequested = enabled;
    // 与 setMeshletRender 同一个坑：构造期的注入块在 main 调 setter 之前就跑完了，
    // 这里不补一次转发，--meshlet-cull 就是个空开关（装配会一直走 CPU 命令表）。
    if (geometryPassPtr == nullptr || geometryPassPtr->getGeometrySystem() == nullptr)
    {
        return;
    }
    geometryPassPtr->getGeometrySystem()->setMeshletCullEnabled(enabled);
}

void FirstApp::setMeshletDebugInstances(uint32_t count)
{
    meshletDebugInstancesRequested = (count == 0u) ? 1u : count;
    // 与 setMeshletCullEnabled 同一个坑：构造期注入块跑在 setter 之前，这里必须补一次转发。
    if (geometryPassPtr == nullptr || geometryPassPtr->getGeometrySystem() == nullptr)
    {
        return;
    }
    geometryPassPtr->getGeometrySystem()->setMeshletDebugInstances(meshletDebugInstancesRequested);
}

void FirstApp::setMeshletPerCluster(bool on)
{
    meshletPerClusterRequested = on;
    // 与 setMeshletCullEnabled 同一个坑：构造期注入块跑在 setter 之前，这里必须补一次转发。
    // 顺序也要紧：必须在 loadMeshletRenderAsset 之前落到 GeometrySystem 上，装载时才知道选哪条臂。
    if (geometryPassPtr == nullptr || geometryPassPtr->getGeometrySystem() == nullptr)
    {
        return;
    }
    geometryPassPtr->getGeometrySystem()->setMeshletPerCluster(on);
}

void FirstApp::setCameraPan(float pixelsPerFrame)
{
    cameraPanPixelsRequested = pixelsPerFrame;
    // 视口高度与投影要到首帧才知道，所以这里只是补一次；render() 每帧还会再刷一遍。
    if (scene == nullptr)
    {
        return;
    }
    scene->getCameraController().setPanPixelsPerFrame(
        cameraPanPixelsRequested,
        scene->getCamera().getProjection(),
        vulkanSwapchain ? static_cast<int>(vulkanSwapchain->getSwapChainExtent().height) : 0);
}

void FirstApp::setCvarTimeline(std::vector<std::string> entries)
{
    // 只存下来：帧号要到 render() 里才知道，执行也放在那里。
    cvarTimelineRequested = std::move(entries);
}

void FirstApp::setMeshletFullIndex(bool on)
{
    meshletFullIndexRequested = on;
    // 同 setMeshletPerCluster：构造期注入块跑在 setter 之前，这里补一次转发，
    // 而且必须落在 loadMeshletRenderAsset 之前才知道选哪条臂。
    if (geometryPassPtr == nullptr || geometryPassPtr->getGeometrySystem() == nullptr)
    {
        return;
    }
    geometryPassPtr->getGeometrySystem()->setMeshletFullIndex(on);
}

void FirstApp::setMeshletLodDebug(bool on)
{
    // 同 setMeshletReplace：构造期注入块可能早于 setter，这里补一次转发。
    meshletLodDebugRequested = on;
    if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
    {
        geometryPassPtr->getGeometrySystem()->setMeshletLodDebug(on);
    }
}

void FirstApp::setMeshletCheapFrag(bool on)
{
    // 同 setMeshletLodDebug：构造期注入块可能早于 setter，这里补一次转发。
    meshletCheapFragRequested = on;
    if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
    {
        geometryPassPtr->getGeometrySystem()->setMeshletCheapFrag(on);
    }
}

void FirstApp::setMeshletHiz(bool on)
{
    // 同 setMeshletCheapFrag：applyEngineCVars() 早于 GeometrySystem 存在，这里补一次转发；
    // 装配完成后的注入块也会按注册表再落一次（Application.cpp）。
    if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
    {
        geometryPassPtr->getGeometrySystem()->setHizEnabled(on);
    }
}

void FirstApp::setMeshletVisibility(bool on)
{
    // 同 setMeshletHiz：applyEngineCVars() 早于 GeometrySystem 存在，这里补一次转发；
    // 装配完成后的注入块也会按注册表再落一次（Application.cpp）。
    if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
    {
        geometryPassPtr->getGeometrySystem()->setVisibilityEnabled(on);
    }
}

void FirstApp::setMeshletLodBasePixels(float pixels)
{
    // 同 setMeshletLodDebug：构造期注入块可能早于 setter，这里补一次转发。
    meshletLodBasePixelsRequested = pixels;
    if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
    {
        geometryPassPtr->getGeometrySystem()->setMeshletLodBasePixels(pixels);
    }
}

void FirstApp::setMeshletReplace(bool on)
{
    meshletReplaceRequested = on;
    // 同 setMeshletPerCluster：构造期注入块可能早于 setter，这里补一次转发。
    // 替换绘制只影响「画哪颗」，与臂选择无关，所以不要求顺序。
    if (geometryPassPtr == nullptr || geometryPassPtr->getGeometrySystem() == nullptr)
    {
        return;
    }
    geometryPassPtr->getGeometrySystem()->setMeshletReplace(on);
}

void FirstApp::setMeshletRender(bool enabled, const std::string& assetPath)
{
    meshletRenderRequested = enabled;
    meshletRenderAssetPath = assetPath;
    // 这个 setter 由 main 在 FirstApp 构造之后调用，构造期那段注入已经跑过了，
    // 所以必须在这里补一次装载 + 打开；否则 --meshlet-render 只是个空开关。
    if (geometryPassPtr == nullptr || geometryPassPtr->getGeometrySystem() == nullptr)
    {
        return;
    }
    GeometrySystem* geometrySystem = geometryPassPtr->getGeometrySystem();
    if (!enabled)
    {
        geometrySystem->setMeshletRenderEnabled(false);
        return;
    }
    std::string error;
    if (geometrySystem->loadMeshletRenderAsset(meshletRenderAssetPath.c_str(), error))
    {
        geometrySystem->setMeshletRenderEnabled(true);
    }
    else
    {
        std::cerr << "[meshlet-render] 装载失败，装配保持关闭：" << error << std::endl;
    }
}

void FirstApp::setHiZEnabled(bool enabled)
{
	// Hi-Z 已在 2026-12-01 退役（决策 109）：金字塔不再构建，这个开关只剩兼容作用。
	scene->getSettings().hizEnabled = enabled;
}

void FirstApp::setShadowsEnabled(bool enabled)
{
	scene->getSettings().shadowEnabled = enabled;
}

void FirstApp::setCsmEnabled(bool enabled)
{
	scene->getSettings().csmEnabled = enabled;
}

void FirstApp::setShadowGpuBatchEnabled(bool enabled)
{
	scene->getSettings().shadowGpuBatch = enabled;
}

void FirstApp::setVsmEnabled(bool enabled)
{
	EngineSettings& settings = scene->getSettings();
	// P4-4e：VSM 是默认路径，CSM 只在回退（--no-vsm）时重新打开。两条路都在这一处
	// 对齐，免得出现「VSM 和 CSM 都不画」或「两个各画一遍」的中间态。
	settings.csmEnabled = !enabled;
	if (settings.vsmEnabled == enabled)
		return;
	settings.vsmEnabled = enabled;
	// P4-6：全局描述符在构造函数里就写好了（那时 main 还没调到这里），所以开关一变
	// 就得重建一次 —— 否则 binding 20/21 还挂在 CSM 的比较采样器与材质 factor 缓冲上，
	// 比较采样器喂给 sampler2D 的采样结果恒为 1.0，整片地都不带阴影。
	rebuildGlobalDescriptors();
}

void FirstApp::setGpuSceneMinScreenPixels(float pixels)
{
	scene->getSettings().gpuSceneMinScreenPixels = pixels;
}

void FirstApp::setGpuSceneExternalDebugCount(uint32_t count)
{
	scene->getSettings().gpuSceneExternalDebugCount = count;
}

void FirstApp::setTerrainBatchEnabled(bool enabled)
{
	scene->getSettings().terrainBatchEnabled = enabled;
}

void FirstApp::setStreamingWorldEnabled(bool enabled, int32_t radius)
{
	streamingWorldEnabled = enabled;
	streamingWorldRadius = std::clamp(radius, 1, Scene::kMaxStreamingRadius);
}

void FirstApp::setStreamingFly(bool enabled, float speed)
{
	streamingFlyEnabled = enabled;
	streamingFlySpeed = speed > 0.0f ? speed : 12.0f;
}

void FirstApp::setStreamingFlyRadius(float radius)
{
	streamingFlyRadius = radius > 1.0f ? radius : 220.0f;
}

void FirstApp::setOriginRebaseEnabled(bool enabled)
{
	scene->getSettings().originRebaseEnabled = enabled;
}

void FirstApp::setOriginRebaseThreshold(float threshold)
{
	scene->getSettings().originRebaseThreshold = threshold > 1.0f ? threshold : 1024.0f;
}

void FirstApp::setStreamingBudget(float milliseconds)
{
	scene->setStreamingTerrainBudget(milliseconds);
}

void FirstApp::setUpdateProfiling(bool enabled)
{
	scene->setUpdateProfiling(enabled);
}

void FirstApp::setCrossQueueTestEnabled(bool enabled)
{
	crossQueueProbePassPtr->setEnabled(enabled);
}

void FirstApp::registerEngineCVars()
{
    auto& registry = tiny::cvar::Registry::instance();
    // 决策 130 复核：下限放到 0，保留旧哨兵语义（<= 1 交给 GeometrySystem 回落到缺省 128）。
    registry.registerFloat("r.meshlet.lodBase", 128.0, 0.0, 8192.0,
                           "LOD 0 对应的屏幕半径（像素）；越大越早切到粗层，缺省 128，0 表示用缺省");
    registry.registerBool("r.meshlet.cheapFrag", false,
                          "几何耗时归因：meshlet 片元只写常量，用来隔离「片元着色」与「附件写」");
    registry.registerBool("r.meshlet.hzb", true,
                          "P6-3 复辟：几何后从深度附件重建 Hi-Z 最大深度金字塔，下一帧簇剔除拿它做遮挡");
    registry.registerBool("r.meshlet.visibility", false,
                          "P6-5 ⑤：meshlet 片元把 (簇号,簇内三角形号) imageStore 进 R32_UINT 可见性图（接进 G-Buffer）");
    registry.registerBool("r.debug.velocityDiff", false,
        "决策 136：把速度图与矩阵重投影的差画成颜色（红=不一致，绿=有速度但一致，蓝=静止）");
	registry.registerBool("r.debug.velocityRaw", false,
		"决策 136 复核（三）：把速度附件按 texelFetch 原样画出来（红/绿=xy，蓝=模长）");
    registry.registerBool("r.meshlet.lodDebug", false,
                          "每 30 帧打印 LOD 选择器的输入分布（叶子屏幕半径分位数 + 各层占比）");
    registry.registerBool("r.ext.enabled", true,
                          "视图扩展点（P8-3）：关掉后 6 个钩子与订阅全部不派发，用来量开销");
    registry.registerBool("r.stats.registry", true,
                          "统计注册表（P8-2）：关掉后 observe/accumulate 立即返回，用来量它的开销");
    registry.registerBool("r.ui.statPanel", false,
                          "显示统计注册表面板（Pass 计时 + 每帧计数器）：开启时自动启用 GPU 计时");
    registry.registerBool("r.ext.grain", false,
                          "P8-3 演示扩展：胶片颗粒（BeforePresent 插一段，经 PresentSourceOverride 置换 Present 输入）");
    registry.registerFloat("r.ext.grain.strength", 0.09f, 0.0f, 0.5f,
                           "胶片颗粒强度（0..0.5，扩展内部再夹一次）");
    registry.registerInt("r.p7.visibilitySlice", 0, 0, 3,
        "P7-2 调试图：把可见度体积的一张切片画到屏幕上（0=关，1=X，2=Y，3=Z）");
	registry.registerBool("r.cloud.shadow", true, "A27: volumetric cloud shadow on terrain (ANDed with the cloud component field)");
	registry.registerBool("r.cloud.shadow.debug", false,
		"A27: 直接输出云影覆盖度图（调试用，排采样是否为空）");
	// A21：屏幕空间间接光（SSGI）。半径是「往外渗多远」，世界单位。
	registry.registerBool("r.ssgi.enabled", true,
		"A21: 屏幕空间间接光渗色（半分辨率，乘到环境项）");
	registry.registerFloat("r.ssgi.strength", 0.6, 0.0, 1.0,
		"A21: SSGI 强度（0 = 不染色，等价关闭）");
	registry.registerFloat("r.ssgi.radius", 0.6, 0.05, 4.0,
		"A21: SSGI 采样半径（世界单位）");
	registry.registerFloat("r.npr.mode", 0.0, 0.0, 1.0,
		"A23: 0 = PBR（默认），1 = toon 卡通光照");
	registry.registerFloat("r.npr.bands", 3.0, 2.0, 8.0,
		"A23: toon 档 NdotL 的色阶数（越大越接近 PBR）");
	registry.registerFloat("r.npr.outline", 0.0, 0.0, 1.0,
		"A23: 法线不连续处的描边强度（0 = 不画）");
	// P7-3：接触硬化软阴影。用 float 而不是 bool —— bool 型 CVar 走不了 --set（A25 的教训）。
	registry.registerFloat("r.shadow.contact", 0.0f, 0.0f, 1.0f,
		"P7-3 接触硬化软阴影开关（0 关 1 开，默认关）");
	registry.registerFloat("r.shadow.contactRadius", 24.0f, 1.0f, 48.0f,
		"P7-3 接触硬化最大半影（纹素，也是 blocker 搜索半径）");
	// P7-5：随机灯采样 + 时域重用。默认关 —— 开了会改光照噪声特性，金标要整批重基线。
	registry.registerFloat("r.light.stochastic", 0.0f, 0.0f, 1.0f,
		"P7-5 逐像素随机灯采样开关（0 关 1 开，默认关）");
	registry.registerFloat("r.light.samples", 8.0f, 1.0f, 64.0f,
		"P7-5 每像素抽几盏灯（配合 r.light.threshold）");
	registry.registerFloat("r.light.threshold", 256.0f, 0.0f, 4096.0f,
		"P7-5 触发阈值：簇内灯数超过它才采样（默认 256）");
	registry.registerFloat("r.cloud.shadow.strength", -1.0, -1.0, 1.0,
		"A27: 云影强度覆盖，-1 = 用场景/配置里的值");
	registry.registerFloat("r.cloud.shadow.extinction", -1.0, -1.0, 4.0,
		"A27: 云影消光系数覆盖（每米），-1 = 用场景/配置里的值");
	registry.registerFloat("r.probe.radius", 12.0, 0.5, 120.0,
"B18: 探头立方体的影响半径（米），0 附近才用探头接管镜面");
registry.registerBool("r.cloud.shadow.snap", true,
		"A27: 云影中心吸附到整数纹素（关掉可以看到云影随相机滑动）");
	// A22：水下与焦散。三个都是 -1 = 跟场景组件（scene.water），0/正数是强制值。
registry.registerInt("r.water.underwater", -1, -1, 1,
"A22: -1 = 相机低于水平面才启用，0 = 强制关，1 = 强制开");
registry.registerFloat("r.water.bend", -1.0f, -1.0f, 3.0f,
"A22: 水下折射扰动幅度（-1 = 跟 scene.water.bendScale）");
registry.registerFloat("r.water.caustic", -1.0f, -1.0f, 2.0f,
"A22: 水下焦散强度（-1 = 跟 scene.water.causticStrength）");
// TD#38（决策 217）：真水下折射的两个参数。Push 常量已占满 128 B，
// 这两个值跟镜头参数一起走 PresentPass 的 32 B UBO（lensParams1.y / .z）。
registry.registerFloat("r.water.refract", 1.0f, 0.0f, 1.0f,
"TD#38: 水下折射强度（0 = 关，视线不弯折；1 = 按水面波面折射）");
registry.registerFloat("r.water.waveHeight", 0.14f, 0.0f, 1.0f,
"TD#38: 水面波振幅（米），同时决定折射法线与焦散的波峰/波谷强度");
registry.registerBool("r.cloud.shadow.occlusion", true,
		"TD-35: 神光/日盘吃云遮挡（读同一张云影图；关掉 = A18 原始行为，用来 A/B）");
    registry.registerBool("r.p7.skyOcclusion", false, "P7-2 探针：光照采样天光可见度体积（缺省关，与旧版逐像素一致）");
    registry.registerFloat("r.p7.skyOcclusionStrength", 1.0f, 0.0f, 1.0f, "P7-2 探针：可见度对环境的压制强度");
    // 决策 163：可见度体积的输入源。0 = 内置装配体（缺省，金标稳定），1 = 从场景收集三角形。
    registry.registerInt("r.p7.volumeSource", 0, 0, 1, "P7 探针：距离体积输入源（0=装配体，1=场景三角形）");
registry.registerFloat("r.p7.volumeRadius", 6.0f, 0.5f, 64.0f, "P7 探针：体积半径（中心见 r.p7.volumeFollow）");
registry.registerBool("r.p7.volumeFollow", false, "P7 探针：体积跟随相机（相机离开中心超过半个半径就重烘，需 volumeSource=1）");
registry.registerInt("r.p7.volumeFollowInterval", 8, 0, 120, "P7 探针：体积跟随的最小重烘间隔（帧，0=每帧都允许）");
registry.registerInt("r.p7.volumeIntegrate", 1, 0, 1, "P7 探针：可见度积分路径（1=GPU 参考实现，0=CPU 对账用）");
registry.registerInt("r.p7.volumeBuild", 1, 0, 1, "P7 探针：可见度体积的 SDF 构建路径（1=GPU，0=CPU 对账用）");
registry.registerInt("r.p7.volumeBuildCompare", 0, 0, 1, "P7 探针：GPU 建 SDF 后额外跑 CPU 参考并逐体素对账（临时诊断）");
registry.registerFloat("r.p7.volumeFollowForward", 0.5f, 0.0f, 1.0f, "P7 探针：跟随中心相对眼睛沿视线前移的比例（× 半径）");
    registry.registerBool("r.ui.panels", true,
                          "内置 ImGui 面板；关掉后可采到无 UI 的纯 3D 窗口截图（决策 134）");
    // A1（scene-fx-editor-plan）：场景灯（LightComponent）开关。
    registry.registerFloat("r.godray.intensity", 0.6, 0.0f, 4.0f, "A18 体积光强度（0=关闭）");
    registry.registerFloat("r.godray.density", 1.1, 0.0f, 2.0f, "A18 体积光每步权重倍率");
    registry.registerFloat("r.godray.decay", 0.94, 0.5f, 1.0f, "A18 体积光每步能量衰减");
    registry.registerFloat("r.godray.weight", 0.12, 0.0f, 0.5f, "A18 体积光天空采样权重");
    registry.registerFloat("r.godray.threshold", 1.0, 0.0f, 4.0f, "A18 体积光累计阈值");
    registry.registerFloat("r.godray.falloff", 4.0, 0.0f, 12.0f,
                           "A18 体积光径向衰减（像素到太阳的屏幕距离平方衰减，0=均匀铺满整屏）");
    registry.registerInt("r.godray.samples", 24, 4, 32, "A18 体积光每像素径向步数");
    registry.registerBool("r.render.noGodRays", false,
        "A18 体积光：关闭屏幕空间神光（0=按 scene.godrays 组件生效，1=强制关闭）");
    registry.registerBool("r.light.local", true,
                          "场景灯：把带 LightComponent 的实体每帧转成点光源（A1）");
    // scene-fx-editor-plan：A2 光照预设 / B1 视口显示模式 / A3 画面分级。
    registry.registerInt("r.scene.lightPreset", -1, -1, 3, "A2 光照预设（-1=不应用 0=正午 1=黄金时刻 2=阴天 3=夜晚）；默认 -1 以免覆盖场景自带光照");
registry.registerInt("r.debug.view", 0, 0, 5, "B1 视口显示模式（0=Lit 1=Wireframe 2=Depth 3=Normals 4=Unlit 5=AO；线框在建管线时生效）");
registry.registerBool("r.render.unlit", false, "B1 Unlit 视图：lighting.frag 只输出 albedo，跳过所有光照");
    registry.registerBool("r.render.wireframeView", false, "B1 线框填充渲染（显示模式用）");
        registry.registerInt("r.grade.tonemap", 0, 0, 3, "A3 色调映射（0=ACES 1=AgX 2=Reinhard 3=Linear）");
    registry.registerFloat("r.grade.saturation", 1.0f, 0.0f, 2.0f, "A3 饱和度");
    registry.registerFloat("r.grade.contrast", 1.0f, 0.5f, 2.0f, "A3 对比度");
    registry.registerFloat("r.grade.gamma", 2.2f, 1.0f, 3.0f, "A3 输出 gamma");
    registry.registerBool("r.grade.whiteBalance", false, "A3 白平衡开关");
    registry.registerFloat("r.grade.temp", 6500.0f, 2000.0f, 12000.0f, "A3 色温（开尔文）");
    registry.registerFloat("r.grade.tint", 0.0f, -1.0f, 1.0f, "A3 色调（绿-洋红）");
    // A19 屏幕扭曲：热浪 / 冲击波 / 水下折射。中心是归一化 uv，半径按较短边。
    registry.registerBool("r.distort.enabled", false, "A19 屏幕扭曲开关");
    registry.registerFloat("r.distort.centerX", 0.5f, 0.0f, 1.0f, "A19 扭曲中心 X（归一化 uv）");
    registry.registerFloat("r.distort.centerY", 0.5f, 0.0f, 1.0f, "A19 扭曲中心 Y（归一化 uv）");
    registry.registerFloat("r.distort.radius", 0.25f, 0.0f, 2.0f, "A19 扭曲半径（归一化，1=半屏高）");
    registry.registerFloat("r.distort.strength", 0.0f, 0.0f, 0.2f, "A19 峰值位移（uv 单位，0.01≈10px@1080p）");
    registry.registerFloat("r.distort.falloff", 0.6f, 0.0f, 0.99f, "A19 边缘软化（0=硬边）");
    registry.registerBool("r.dof.enabled", false, "A17 景深开关（TAA 之后在 Present 里做）");
    registry.registerFloat("r.dof.focusDistance", 12.0f, 0.05f, 10000.0f, "A17 对焦距离（米，世界空间到相机）");
    registry.registerFloat("r.dof.aperture", 1.0f, 0.0f, 20.0f, "A17 孔径系数：同一深度差下弥散圆的倍率");
    registry.registerFloat("r.dof.maxCoc", 12.0f, 0.0f, 200.0f, "A17 最大弥散圆半径（像素）");
    registry.registerFloat("r.quality.post", 2.0f, 0.0f, 2.0f, "A24 后处理主档（0 低 / 1 中 / 2 高）；其余四项为 -1 时继承它");
    registry.registerFloat("r.fxvolume.enabled", 1.0f, 0.0f, 1.0f, "A4 后处理体积总开关（决策 185）");
    registry.registerFloat("r.fxvolume.debug", 0.0f, 0.0f, 1.0f, "A4 每帧打印体积混合权重与乘数");
    // A7：盒投影贴花。
    registry.registerBool("r.decal.enabled", true, "贴花总开关：关掉后 DecalPass 不进渲染图");
    registry.registerFloat("r.decal.opacityScale", 1.0f, 0.0f, 1.0f,
                           "贴花不透明度乘数：调低可以做出半透明的印记");
    registry.registerBool("r.decal.debug", false, "每帧打印参与渲染的贴花数量");
    registry.registerFloat("r.weather.enabled", 1.0f, 0.0f, 1.0f, "A20 天气总开关（0 = 关掉降水/湿地/闪电，用于 A/B）");
    registry.registerFloat("r.weather.type", -1.0f, -1.0f, 1.0f, "A20 降水类型覆盖（-1 = 沿用组件，0 = 雨，1 = 雪）");
    registry.registerFloat("r.weather.precip", 1.0f, 0.0f, 1.0f, "A20 降水粒子开关（0 = 只要湿地/闪电，A/B 用）");
    registry.registerFloat("r.weather.flash", -1.0f, -1.0f, 1.0f, "A20 闪电亮度覆盖（-1 = 实时脉冲，>=0 = 固定值；金标用它拿到确定画面）");
    registry.registerFloat("r.weather.preset", -1.0f, -1.0f, 3.0f, "A8 粒子预设（-1 = 由天气类型决定，0 = 雨，1 = 雪，2 = 火星，3 = 烟）");
    registry.registerFloat("r.weather.lightning", 1.0f, 0.0f, 1.0f, "A20 闪电开关（0 = 不要脉冲，A/B 用）");

    // A15：天光大气 LUT。默认关 —— 老画面的天空仍走环境贴图，金标不受影响。
    // 用 float 而不是 bool：CLI 的 --set 走的是 float 通道，bool CVar 用 --set 设不进去。
    registry.registerFloat("r.atmosphere.enabled", 0.0f, 0.0f, 1.0f,
        "A15 物理大气接管天空色（0 = 天空仍采样环境贴图）");
    registry.registerFloat("r.atmosphere.multiscatter", 1.0f, 0.0f, 4.0f,
        "A15 多重散射强度倍率（0 = 只算单次散射）");
    registry.registerFloat("r.atmosphere.sunScale", 1.0f, 0.0f, 100.0f,
        "A15 大气里太阳辐照度缩放（亮度对齐用）");

    // 决策 235：天空球（sky_sphere.frag）。默认开 —— 有 skybox 实体的场景（默认场景、展示场景、编辑器新建）
    // 天空走天空球；传 0 退回旧的 skybox_mrt 环境贴图路径。金标场景都没有 skybox 实体，所以默认值不影响金标。
    // 用 float 而不是 bool：CLI 的 --set 走的是 float 通道。
    registry.registerFloat("r.sky.sphere", 1.0f, 0.0f, 1.0f,
        "决策 235 天空球接管 skybox 实体（0 = 旧 skybox_mrt 环境贴图，1 = sky_sphere 天空球）");
    registry.registerFloat("r.sky.intensity", 1.0f, 0.0f, 8.0f,
        "决策 235 天空贴图亮度倍率");
    registry.registerFloat("r.sky.rotation", 0.0f, -180.0f, 180.0f,
        "决策 235 天空贴图朝向（度，绕 Y 轴）");
    registry.registerFloat("r.sky.saturation", 1.0f, 0.0f, 2.0f,
        "决策 235 天空贴图饱和度（0 = 灰）");
    registry.registerFloat("r.sky.halo", 0.5f, 0.0f, 8.0f,
        "决策 235 太阳前向散射光晕强度（0 = 关）");
    registry.registerFloat("r.sky.haloExponent", 1.0f, 0.05f, 4.0f,
        "决策 235 光晕锐度（1 = UE 的 HG 原形，越小越散开）");
    registry.registerFloat("r.sky.disk", 8.0f, 0.0f, 64.0f,
        "决策 235 日盘亮度缩放（同 r.atmosphere.sunScale，内部按 9.6 钳位）");
    registry.registerFloat("r.sky.horizon", 1.0f, 0.0f, 1.0f,
        "决策 235 地平线以下收敛到地平线色（0 = 纯贴图）");

    // A6：镜头效果（暗角 / 色差 / 脏镜头）。默认全 0 —— 传 NULL 时严格恒等，旧画面逐像素不变。
    // TD-39：运动模糊的通道开关。-1（默认）= 完全跟随 scene.motionBlur 组件，行为与以前一致；
    // 0 = 强制关、1 = 强制开（忽略组件）。金标对用 0/1 才能在有/无组件的场景上都测到东西。
    registry.registerFloat("r.motion.enabled", -1.0, -1.0, 1.0,
        "TD-39 运动模糊通道开关（-1 跟随组件；0 强制关；1 强制开）");

    registry.registerFloat("r.lens.vignette", 0.0f, 0.0f, 1.0f,
        "A6 暗角强度（0 = 关；1 = 四角压到全黑）");
    registry.registerFloat("r.lens.chroma", 0.0f, 0.0f, 0.04f,
        "A6 径向色差（uv 偏移系数，0.004 约边缘 4 px@1080p；0 = 关）");
    registry.registerFloat("r.lens.dirt", 0.0f, 0.0f, 1.0f,
        "A6 脏镜头强度（值噪声图案，0 = 关）");

    // A5：距离雾的高度衰减与相函数各向异性。负数 = 跟随 scene.fog 组件。
    // G1：两个"通道总开关" —— 只为让注册表里的 fog / sun 能生成 ON/OFF 金标，
// 默认 1 时渲染路径与旧版完全一致（早退分支不执行）。
registry.registerFloat("r.cloud.enabled", 1.0, 0.0, 1.0,
"G1: 云层通道总开关（0 = 不跑 Cloud，1 = 正常）");
registry.registerFloat("r.fog.volume", 1.0, 0.0, 1.0,
"G1: 体积雾通道总开关（0 = 不跑 FogVolume，1 = 正常）");
registry.registerFloat("r.sun.flare", 1.0, 0.0, 1.0,
"G1: 太阳炫光通道总开关（0 = 不跑 SunFlare，1 = 正常）");
registry.registerFloat("r.fog.heightFalloff", -1.0f, -1.0f, 1.0f,
        "A5 距离雾高度衰减 1/m（<0 = 跟随组件，0 = 均匀雾）");
    registry.registerFloat("r.fog.anisotropy", -1.0f, -1.0f, 1.0f,
        "A5 距离雾 HG 各向异性（<0 = 跟随组件，0 = 各向同性，>0 朝太阳更亮）");
    registry.registerFloat("r.weather.debug", 0.0f, 0.0f, 1.0f, "A20 每帧打印天气状态与闪电脉冲");
    registry.registerFloat("r.quality.bloom", -1.0f, -1.0f, 2.0f, "A24 bloom 档（降采样层数：低 2 / 中 3 / 高全链；-1 继承主档）");
    registry.registerFloat("r.quality.ssao", -1.0f, -1.0f, 2.0f, "A24 SSAO 档（核大小：低 16 / 中 32 / 高原值；-1 继承主档）");
    registry.registerFloat("r.quality.cloud", -1.0f, -1.0f, 2.0f, "A24 云档（步数：低 1/3 / 中 1/2 / 高原值；-1 继承主档）");
    registry.registerFloat("r.quality.shadow", -1.0f, -1.0f, 2.0f, "A24 阴影档（级联数：低 1 / 中 2 / 高 3；-1 继承主档）");
    // 决策 130：把剩下四个开关也迁进来，专用参数只剩「一行赋值」。
    registry.registerBool("r.meshlet.perCluster", false,
                          "对照臂：整批簇按每簇一条间接命令提交（P6-3 命令表）");
    registry.registerBool("r.meshlet.fullIndex", false,
                          "对照臂：整批簇用一条全索引命令，不可见簇靠 VS 读 state[] 退化（决策 111）");
    registry.registerBool("r.meshlet.replace", false,
                          "替换绘制：meshlet 顶替同名模型，并从合并批次里排除它（决策 116）");
    // 决策 130 复核：旧参数没有上限，64 太窄（决策 107 的曲线用了 1/2/4/8，但探针允许更大倍数）。
    // 决策 143（P2 候选 A）：GPU 驱动提交臂的提交顺序探针。
    registry.registerInt("r.gpuscene.depthSort", 0, 0, 2,
                         "P2 探针：GPU 场景提交顺序（0=材质桶序，1=组级前到后深度序，2=组级+组内实例深度序）");
    registry.registerInt("r.meshlet.instances", 1, 1, 1024,
                         "成本模型探针：同簇数下把每簇 instanceCount 乘 N（决策 107，范围 1..1024）");
    // P8-1 第二步（决策 145）：旧 `--no-xxx` 参数的目标 CVar。旧参数经
    // `src/Core/LegacyFlags.cpp` 的别名表写进这里，读侧只剩 applyEngineCVars() 与
    // 少数使用点，不再有「Requested 字段 + 注入块」那条会丢设置的转发链（决策 144 的事故）。
    registry.registerBool("r.gpuscene.enabled", true, "P2：GPU 场景（实例表持久化 + 打包提交）总开关");
    registry.registerBool("r.gpuscene.force", false, "P2：强制走 GPU 场景路径（忽略「物体太少不值得」的判定）");
    // P2 探针（2026-12-15）：决策 144 之后剩下的两个候选，各自一个开关。
    registry.registerInt("r.probe.geometryPipeline", 0, 0, 2,
                         "P2 探针：几何合并臂管线（0=默认两段切分，1=全部 early-Z 管线，2=全部普通管线）");
    registry.registerBool("r.probe.uniformMaterial", false,
                          "P2 探针：合并臂所有实例强制材质槽 0（检验 nonuniform bindless 下标）");
    registry.registerBool("r.probe.pipelineStats", false,
                          "P2 探针：在 Geometry pass 上套流水线统计查询（需 pipelineStatisticsQuery）");
    registry.registerBool("r.gpuscene.noMergedBuffers", false,
                          "P2 对照臂：逐模型独立缓冲（决策 108 的倍率基准，等价旧 --no-merged-buffers）");
    registry.registerBool("r.render.passCull", false,
                          "T-05：Pass 剔除（本引擎暂无「输出无人读」的 Pass，缺省关，供实验）");
    registry.registerBool("r.render.passCullDryRun", false, "T-05：只打印会被剔除的 Pass，不真的跳过");
    registry.registerBool("r.render.barrierBatch", true,
        "T-03 对照臂：把图像屏障按桶合并发射；关掉后每条屏障各发一次（用于同批次 A/B 量 merges 换到多少帧时间）");
    registry.registerBool("r.render.noAsyncSplit", false, "T-07：不给渲染图第二段图形命令缓冲，退回单次提交");
    registry.registerBool("r.render.noSingleFrameTargets", false,
                          "T-04b：关掉「同帧目标合成一张」，跨帧目标重叠两个帧槽");
    registry.registerBool("r.render.noBloom", false, "旧 --no-bloom：只给主视图关 Bloom（决策 152 迁移）");
    registry.registerBool("r.render.bloom", false, "旧 --bloom：强制打开 Bloom（场景里没有 Bloom 组件时也开）");
    // A25（决策 181）：曝光一致性。默认开，但首帧直接落到目标值，所以静帧金标不受影响；
    // 只有「运行时改 exposure」才会走斜坡 —— 这正是任务卡要的「切预设不跳变」。
    registry.registerBool("r.exposure.smooth", true,
                          "A25：曝光在帧间平滑（关掉＝每帧直接用目标值，等价旧行为）");
    registry.registerFloat("r.exposure.speed", 4.0, 0.1, 60.0,
                           "A25：曝光平滑速度（1/s），越大越快追上目标；60 时基本等于瞬间到位");
    registry.registerFloat("r.exposure.bias", 1.0, 0.05, 20.0,
                           "曝光手动偏置：乘在预设曝光与自动曝光之上（A25 调色/验收用）");
    // A9（决策 193）：接触阴影做在 SSAO 核里（短距离朝太阳的屏幕空间 ray march），默认关，
    // 所以默认路径与旧 SSAO 完全一致，只有显式打开才有画面变化。
    registry.registerBool("r.contact.enabled", false,
                          "A9：接触阴影（物体与地面接缝处的短距离挡光，默认关）");
    registry.registerFloat("r.contact.radius", 0.5, 0.02, 4.0,
                           "A9：接触阴影核半径（米）—— 一个像素的短半径 AO，只勾紧贴表面的那层遮挡");
    registry.registerFloat("r.contact.strength", 1.0, 0.0, 1.0,
                           "A9：接触阴影强度（与 SSAO 的遮蔽取 max 后按此混合）");
    // A16（决策 194）：GTAO —— 高档（r.quality.ssao >= 2）下替换旧半球核。
// 默认开：卡片要求"高档走 GTAO"；r.quality.ssao 调低或本开关关掉就退回旧核，
// 这样"换算法"和"降档"是两件事，A/B 对差也能只动一个变量。
registry.registerBool("r.gtao.enabled", true,
    "A16：高档下用 GTAO（地平线法）替换旧 SSAO 半球核");
registry.registerFloat("r.gtao.directions", 6.0, 2.0, 16.0,
    "A16：GTAO 方位角切分数（每片两侧各走一遍；越大越平滑越贵）");
registry.registerFloat("r.gtao.steps", 6.0, 2.0, 32.0,
    "A16：GTAO 每侧地平线步数（只影响噪声，几乎不改均值）");
registry.registerFloat("r.gtao.strength", 0.7, 0.0, 1.0,
    "A16：GTAO 强度。1.0 是 Lambert 弧长积分的原始可见度，比旧半球核偏强"
    "（旧核的 rangeCheck 会额外衰减）；0.7 是 AO 均值对齐旧核的实测校准值"
    "（a7-decal 上 AO 均值 205.7 vs 202.96，照明对差 5.45%）");
registry.registerBool("r.render.noSsao", false, "旧 --no-ssao（决策 152 迁移）");
    registry.registerBool("r.render.noTaa", false, "旧 --no-taa（决策 152 迁移）");
    registry.registerBool("r.render.noWater", false, "旧 --no-water（决策 152 迁移）");
    registry.registerBool("r.render.noSsr", false, "旧 --no-ssr（决策 152 迁移）");
    registry.registerBool("r.render.noHiZ", false, "旧 --no-hiz（决策 152 迁移）");
    registry.registerBool("r.render.noShadows", false, "旧 --no-shadows（决策 152 迁移）");
    registry.registerBool("r.render.noShadowBatch", false, "旧 --no-shadow-batch（决策 152 迁移）");
    registry.registerBool("r.render.noTerrainBatch", false, "旧 --no-terrain-batch（决策 152 迁移）");
    registry.registerBool("r.render.noCsm", false, "旧 --no-csm：只用于计时对照（决策 152 迁移）");
    registry.registerBool("r.render.noVsm", false, "旧 --no-vsm（决策 152 迁移）");
    registry.registerBool("r.render.vsm", false, "旧 --vsm：请求 VSM，同时决定图集是否分配（决策 152 迁移）");
    registry.registerBool("r.streaming.noOriginRebase", false, "旧 --no-origin-rebase（决策 152 迁移）");
    // 单块地形（chunkGrid 1x1）：相机永远在块 AABB 内，旧的距离判据恒为 0 → 恒 LOD0。
    // 改成按「网格间距 × 倍率」做阈值、按视野内最近可见地形距离选 LOD
    // （见 GeometrySystemGpu.cpp / shaders/terrain_lod.comp）；0 = 关，回到旧的恒 LOD0。
    registry.registerFloat("r.terrain.singleChunkLodRatio", 40.0, 0.0, 400.0,
        "单块地形按视野内最近可见地形距离选 LOD：LOD1 阈值 = 网格间距 × 倍率（米），默认 40（8m 间距 → 320m，约等于 1080p/60° 下网格边 ≤23px）；0 = 关");
    // 平面反射降本：每帧重画的半分辨率 G-Buffer + 光照约占 3~4 ms GPU（决策 252）。
    // 水面反射本就被法线扰动和 Fresnel 打散，分辨率与刷新率都可压，且不影响地形画质。
    // 0.35 相对原来的 0.5 像素数约 49%，配合 interval=2 每帧摊销约 1/4。
    registry.registerFloat("r.reflection.resolutionScale", 0.35, 0.2, 0.5,
        "平面反射缓冲相对主渲染分辨率的倍率（原来固定 0.5）；越小越省，默认 0.35（1080p 下约 672x378）");
    registry.registerInt("r.reflection.interval", 2, 1, 4,
        "平面反射每 N 帧重渲一次（1 = 每帧）；跳过帧水面复用上一张反射图，默认 2（仅单帧共享目标模式生效）");
    registry.registerBool("r.ponds.screenReflection", true,
        "池塘/湖泊水面是否启用屏幕空间反射与折射（PondPass 场景副本）；关闭后回退环境贴图反射 + alpha 混合");
    registry.registerBool("r.fauna.enabled", true,
        "生灵总开关（FaunaPass：鱼群 / 飞鸟 / 野兔 / 鹿）；关闭后场景里不再出现任何动物");
    registry.registerBool("r.fauna.debug", false, "Log nearest ambient fauna positions for debugging");
    registry.registerBool("r.gameplay.enabled", true,
        "玩法总开关（自然光点收集 + 探索 HUD）；关闭后不生成光点也不统计进度");
    registry.registerBool("r.climate.enabled", true,
        "决策 257：局部气候带总开关（气候带组件 effects.climateZone）；关闭后区域天气/天空/萤火虫都不生效");
    registry.registerBool("r.climate.debug", false,
        "每帧打印当前生效的气候带（区域数 / 最大权重 / 预设 / 萤火虫数）+ 天气字段");
    registry.registerBool("r.ponds.planarReflection", true,
        "决策 254：池塘/湖泊水面是否复用平面反射通道（镜面水位跟随相机附近的池塘，周围无池塘时映海平面）；关闭后池塘只用环境贴图 + 屏幕空间反射");
    registry.registerBool("r.combat.enabled", true,
        "决策 260：枪战模组总开关（F8 运行模式高精度人形持枪射击 / 敌兵波次）；关闭后运行模式退回探索玩法");
    registry.registerBool("r.combat.demo", false,
        "决策 260：枪战自动演示（自动瞄准最近敌兵并持续开火，仅截图 / 回归用）");
    registry.registerInt("r.combat.weapon", 0, 0, 5,
        "决策 260：进入枪战模式时手持的武器编号（0 Thompson / 1 MP40 / 2 Kar98k / 3 M1 Garand / 4 Mosin / 5 Tokarev）");
    registry.registerInt("r.combat.firstPerson", 1, 0, 1,
        "枪战视角：1 = 第一人称（CF 式持枪，默认） / 0 = 第三人称越肩");
    registry.registerInt("r.combat.demoAim", 0, 0, 1,
        "决策 260（修正四）：仅截图 / 回归用——强制按住右键精确瞄准（1 = 一直瞄准）");
    registry.registerInt("r.combat.debugPose", 0, 0, 1,
        "决策 260（修正四）：每 30 帧打印一次持枪姿态调试信息（瞄准权重 / 枪体锚点 / 肩到手腕距离 / 手腕实际到位误差）");
    registry.registerFloat("r.combat.sensitivity", 0.06, 0.005, 1.0,
        "决策 260（修正十三）：鼠标视角灵敏度（度/鼠标计数；raw 输入下 1 计数 = 鼠标移动 1/DPI 英寸）。默认 0.06 ≈ 800 DPI 下 19 cm 转 360°");
    registry.registerBool("r.combat.rawMouse", true,
        "决策 260（修正十三）：运行模式鼠标视角用 GLFW 原始鼠标输入（WM_INPUT 相对计数，绕过 Windows 指针加速 / 指针速度、不被屏幕边缘截断）；0 = 回退 WM_MOUSEMOVE 像素位移");
    registry.registerBool("r.combat.demoJump", false,
        "决策 260（修正十四）：仅截图 / 回归用——跳跃脚本：固定 1/60 s 步进（--screenshot-frame N 即第 N 个 tick），每 36 tick 在 tick 12 自动起跳一次（腾空约 28 tick），用来拍第三人称腾空 / 落地相位");
    registry.registerBool("r.combat.freeCamera", false,
        "决策 260（修正十八）：仅截图 / 回归用——强制进入自由视角（角色观察相机）；环绕角 / 俯仰 / 距离取下面三个 CVar。运行时按 C 也可开关");
    registry.registerFloat("r.combat.freeCameraYaw", 0.0f, -360.0f, 360.0f,
        "决策 260（修正十八）：自由视角环绕角偏移（度，相对玩家朝向）。0 = 角色正后方，180 = 角色正前方（面对面），90 = 侧面");
    registry.registerFloat("r.combat.freeCameraPitch", 0.0f, -85.0f, 85.0f,
        "决策 260（修正十八）：自由视角俯仰偏移（度，正值 = 相机抬高向下看）");
    registry.registerFloat("r.combat.freeCameraDistance", 3.0f, 0.5f, 14.0f,
        "决策 260（修正十八）：自由视角相机到角色胸口焦点的距离（米）");
}

void FirstApp::applyEngineCVars()
{
    registerEngineCVars();
    const auto& registry = tiny::cvar::Registry::instance();
    setMeshletPerCluster(registry.getBool("r.meshlet.perCluster"));
    setMeshletFullIndex(registry.getBool("r.meshlet.fullIndex"));
    setMeshletReplace(registry.getBool("r.meshlet.replace"));
    setMeshletLodBasePixels(static_cast<float>(registry.getFloat("r.meshlet.lodBase")));
    setMeshletCheapFrag(registry.getBool("r.meshlet.cheapFrag"));
    setMeshletHiz(registry.getBool("r.meshlet.hzb"));
    setMeshletVisibility(registry.getBool("r.meshlet.visibility"));
    setMeshletLodDebug(registry.getBool("r.meshlet.lodDebug"));
    setVelocityDiffView(registry.getBool("r.debug.velocityDiff"));
	setVelocityRawView(registry.getBool("r.debug.velocityRaw"));
    setMeshletDebugInstances(static_cast<std::uint32_t>(registry.getInt("r.meshlet.instances")));
    // P8-1 第二步：这三个设置此前靠 FirstApp 的 Requested 字段 + 注入块转发（决策 144 修过
    // 一次「被 --scene 的场景重建覆盖」）。现在生效点就是这里：每次 applyEngineCVars() 都从
    // 注册表重新落一次，setter 只负责往注册表写值。
    if (scene != nullptr)
    {
        scene->getSettings().gpuSceneEnabled = registry.getBool("r.gpuscene.enabled");
        scene->getSettings().gpuSceneForce = registry.getBool("r.gpuscene.force");
        scene->getSettings().gpuMergedBuffers = !registry.getBool("r.gpuscene.noMergedBuffers");
    }

    tiny::stats::Registry::instance().setEnabled(
        tiny::cvar::Registry::instance().getBool("r.stats.registry"));
    viewExtensions.setEnabled(tiny::cvar::Registry::instance().getBool("r.ext.enabled"));
}

void FirstApp::saveConfig()
{
	// 相机位姿和渲染参数分两次写，但两次都会"读回已有内容再替换自己那一段"，
	// 所以顺序无关、也不会互相覆盖（见 EngineConfig::save 的说明）。
	EngineConfig::save(scene->getSettings());

	CameraState cam;
	// 存档永远写绝对坐标：运行期原点会随浮动原点 rebase 移动，直接写局部
	// 坐标会让下次启动的相机位置凭空偏移 worldOrigin。
	cam.position = scene->getCameraTransform().getTranslation() +
	               glm::vec3(scene->getWorldOrigin());
	cam.rotation = scene->getCameraTransform().getEuler();
	EngineConfig::save(cam);
}

void FirstApp::loadConfig()
{
	EngineConfig::load(scene->getSettings());
	// “重新加载配置”把 engine.json 当作新的默认值：同步重建场景功能组件，
	// 否则 Inspector 里显示的还是旧值，而渲染却已经用了新配置。
	scene->resetSceneComponentsFromSettings();

	CameraState cam;
	cam.position = scene->getCameraTransform().getTranslation();
	cam.rotation = scene->getCameraTransform().getEuler();
	if (EngineConfig::load(cam))
	{
		// 配置文件里是绝对坐标，落到 Transform 上要减去当前原点（启动时通常为 0）。
		scene->getCameraTransform().setTranslation(
			cam.position - glm::vec3(scene->getWorldOrigin()));
		scene->getCameraTransform().setEuler(cam.rotation);
		// Treat a camera teleport as a cut, not as a giant motion-blur path.
		hasPreviousViewProjection = false;
	}

	// 标题是按配置改的，重载之后也要跟着变 —— 否则用户会以为没生效
	glfwSetWindowTitle(window, scene->getSettings().windowTitle.c_str());
}
