#include "Scene/ScenePresets.h"
#include "Application.h"
#include "CVar.h"
#include "QualityTier.h"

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
#include "Render/ClimateZone.h"
#include "Render/ViewExtension.h"
#include "Render/Extensions/FilmGrainExtension.h"
#include "Render/Extensions/SkyOcclusionDebugExtension.h"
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
#include <cstdlib>
#include "Render/GeometryPass.h"
#include "Render/LightingPass.h"
#include "Render/CloudPass.h"
#include "Render/FogVolumePass.h"
#include "Render/PostProcessVolume.h"
#include "Render/BloomPass.h"
#include "Render/PresentPass.h"
#include "Render/UiCompositePass.h"
#include "Render/EditorOverlayPass.h"
#include "Render/SSAOPass.h"
#include "Render/GlassPass.h"
#include "Render/WaterPass.h"
#include "Render/ParticlePass.h"
#include "Scene/ParticlePresets.h"
#include "Render/ViewModelPass.h"
#include "Render/VegetationPass.h"
#include "Render/ReflectionPass.h"
#include "Gameplay/Gameplay.h"
#include "Render/PondPass.h"
#include "Render/SSRPass.h"
#include "Core/Material.h"
#include "Scene/SceneComponents.h"
#include "Render/TAAPass.h"
#include "Render/SunFlarePass.h"
#include "Render/ShadowPass.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Components.h"
#include "Scene/MaterialInstance.h"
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
#include "Core/ApplicationInternal.h"

using tiny::appdetail::kViewportSettleFrames;
#include "Core/Profiler.h"
#include "RHI/GpuProfiler.h"
#include "RHI/Breadcrumbs.h"
#include "Core/TemporaryHashmap.h"


namespace
{

    void pushFrameStatsToRegistry(const RenderTelemetry& telemetry, float dt, std::size_t objects)
    {
        tiny::stats::Registry& registry = tiny::stats::Registry::instance();

        // B23: 数一下场景里有多少实体 —— 面板「对象」一列的唯一来源。
        registry.observe("scene.objects", "场景", "count", static_cast<double>(objects), tiny::stats::Kind::Counter);
        registry.observe("draw.calls", "提交", "count", static_cast<double>(telemetry.drawCalls), tiny::stats::Kind::Counter);
        registry.observe("draw.triangles", "提交", "count", static_cast<double>(telemetry.triangles), tiny::stats::Kind::Counter);
        registry.observe("draw.vertices", "提交", "count", static_cast<double>(telemetry.vertices), tiny::stats::Kind::Counter);
        registry.observe("draw.descriptorSets", "提交", "count", static_cast<double>(telemetry.descriptorBinds), tiny::stats::Kind::Counter);
        registry.observe("cull.subMeshes", "剔除", "count", static_cast<double>(telemetry.subMeshesCulled), tiny::stats::Kind::Counter);
        registry.observe("cull.lodSkipped", "剔除", "count", static_cast<double>(telemetry.lodSubMeshesSkipped), tiny::stats::Kind::Counter);

        const tiny::framestats::FrameCounts counts = tiny::framestats::currentFrame();
        registry.observe("pass.recorded", "渲染图", "count", static_cast<double>(counts.passes), tiny::stats::Kind::Counter);
        registry.observe("pass.skipped", "渲染图", "count", static_cast<double>(counts.skippedPasses), tiny::stats::Kind::Counter);
        registry.observe("barrier.calls", "渲染图", "count", static_cast<double>(counts.barrierCalls), tiny::stats::Kind::Counter);
        registry.observe("barrier.entries", "渲染图", "count", static_cast<double>(counts.barrierEntries), tiny::stats::Kind::Counter);
        registry.observe("barrier.skippedSameState", "渲染图", "count", static_cast<double>(counts.skippedSameState), tiny::stats::Kind::Counter);
        registry.observe("barrier.skippedCrossQueue", "渲染图", "count", static_cast<double>(counts.skippedCrossQueue), tiny::stats::Kind::Counter);
        registry.observe("pipeline.binds", "渲染图", "count", static_cast<double>(counts.pipelineBinds), tiny::stats::Kind::Counter);
        registry.observe("pipeline.redundant", "渲染图", "count", static_cast<double>(counts.redundantBinds), tiny::stats::Kind::Counter);

        registry.observe("frame.cpuMs", "帧", "ms", static_cast<double>(dt) * 1000.0, tiny::stats::Kind::Gauge);
        registry.observe("frame.fps", "帧", "fps", dt > 0.0f ? 1.0 / static_cast<double>(dt) : 0.0, tiny::stats::Kind::Gauge);

        registry.endFrame();
    }

} // namespace

void FirstApp::run()
{
// TM-19：--print-formats 只做一件事 —— 把本机对本引擎用到的格式的能力打出来然后退出。
// 放在 run() 的最前面（而不是 finalizeDiagnostics）是因为它不需要渲染任何一帧：
// 用户要的是"改格式之前先查一眼"，跑 600 帧再打印就没人愿意用了。
if (diagnosticsOptions.printFormats)
{
const std::vector<VkFormat> formats = {
GBufferFormat::Position,
GBufferFormat::Normal,
GBufferFormat::Albedo,
GBufferFormat::Pbr,
vulkanDevice->findDepthFormat(),
vulkanSwapchain->getSwapChainImageFormat(),
VK_FORMAT_R16G16B16A16_SFLOAT,   // HDR / TAA / Bloom 金字塔
VK_FORMAT_R16G16_SFLOAT,         // Hi-Z / 运动矢量一类双通道中间目标
VK_FORMAT_R32_UINT,              // 簇 / 索引这类整数目标
VK_FORMAT_B10G11R11_UFLOAT_PACK32,
};
tiny::formats::print(tiny::formats::query(vulkanDevice->getPhysicalDevice(), formats), stdout);
return;
}

	// TM-18：--probe-transient 只回答一个问题 —— 本机能不能用惰性分配。
	// 桌面独显几乎总是「没有那个内存类型」，所以打印完就退出，不改任何分配策略。
	if (diagnosticsOptions.probeTransient)
	{
		const std::vector<tiny::transient::Target> targets = {
			{ "HDR 场景", kHdrSceneFormat },
			{ "TAA 输出", kHdrSceneFormat },
			{ "Bloom 金字塔", kHdrSceneFormat },
			{ "SSAO 输出", VK_FORMAT_R8_UNORM },
			{ "SSAO 模糊源", VK_FORMAT_R32G32B32A32_SFLOAT },
			{ "深度", vulkanDevice->findDepthFormat(), true },
		};
		const uint32_t lazyTypes =
			tiny::transient::countLazilyAllocatedMemoryTypes(vulkanDevice->getPhysicalDevice());
		tiny::transient::print(
			tiny::transient::probe(vulkanDevice->getPhysicalDevice(), targets), lazyTypes, stdout);
		return;
	}

	// TM-16：--print-assets 打三个根的解析结果与热重载登记数，然后**继续**跑 ——
	// 它回答的是"现在到底在找哪个目录"，用户往往紧接着就要看画面。
	if (diagnosticsOptions.printAssets)
	{
		tiny::assetpath::print(stdout);
		tiny::hotreload::report(stdout);
	}

	// TM-17：--print-events 打 latched 事件的当前值与订阅者数量。
	if (diagnosticsOptions.printEvents)
		tiny::events::print(stdout);

	// 编辑器在这里惰性初始化，而不是构造函数里。
	// 原因：main() 是"先构造 FirstApp，再按命令行参数调 setEditorEnabled"，
	// 而 initEditor 依赖 ImGui 后端与场景全部就绪 —— 放到 run() 开头两个条件都满足。
	if (editorRequested && !editorLayer)
		initEditor();

	if (screenshotCapture.isEnabled() && screenshotAutoTarget)
		screenshotCapture.setTargetFrame(60);   // 交互模式：预热后第 60 帧
while (!glfwWindowShouldClose(window))
{
glfwPollEvents();

// 点窗口关闭按钮时，编辑器有未保存修改就先撤销关闭、转成"确认后再退出"。
// 放在这里是因为只有引擎知道窗口要关了，而"要不要拦"是编辑器的文档语义。
if (glfwWindowShouldClose(window) && editorLayer &&
        editorLayer->getState().documentWritable() &&
        editorLayer->getState().documentDirty)
{
    glfwSetWindowShouldClose(window, GLFW_FALSE);
    editorLayer->requestExitConfirmation();
}
if (!handleWindowMaintenance())
{
ImGui_ImplGlfw_Sleep(10);
continue;
}

auto newTime = std::chrono::high_resolution_clock::now();
float frameTime = std::chrono::duration<float, std::chrono::seconds::period>(newTime - currentTime).count();
currentTime = newTime;

auto updateStart = std::chrono::high_resolution_clock::now();
update(frameTime);
auto updateEnd = std::chrono::high_resolution_clock::now();
render(frameTime);
auto renderEnd = std::chrono::high_resolution_clock::now();

// 帧时间进直方图：平均 FPS 看不出「卡一下」，median / p95 / max 才看得出。
tiny::framestats::recordFrameTime(static_cast<double>(frameTime) * 1000.0);
updateMsAccum += std::chrono::duration<double, std::milli>(updateEnd - updateStart).count();
renderMsAccum += std::chrono::duration<double, std::milli>(renderEnd - updateEnd).count();
++profiledFrames;

		TINY_PROFILE_FRAME_MARK(); 
// 每 5 秒打一行性能摘要。
// 除了日常观察，这在"无头验证"（重定向 stdout 跑一遍看验证层）时特别有用 ——
// 没有它就无法区分"渲染正常"和"卡死在第一帧"。
++framesSincePerfLog;
auto perfNow = std::chrono::high_resolution_clock::now();
const float perfElapsed = std::chrono::duration<float>(perfNow - lastPerfLog).count();
if (perfElapsed >= 5.0f)
{
const RenderTelemetry& t = scene->getTelemetry();
std::cout << "[Perf] " << static_cast<int>(framesSincePerfLog / perfElapsed) << " FPS"
<< " | draw calls " << t.drawCalls
<< " | desc binds " << t.descriptorBinds
<< " | triangles " << t.triangles
<< " | vertices " << t.vertices
<< " | update " << (updateMsAccum / profiledFrames * 1000.0) << "us"
<< " | render " << (renderMsAccum / profiledFrames * 1000.0) << "us\n";
framesSincePerfLog = 0;
updateMsAccum = 0.0;
renderMsAccum = 0.0;
profiledFrames = 0;
lastPerfLog = perfNow;
}
}
vkDeviceWaitIdle(vulkanDevice->getDevice());
}

void FirstApp::render(float dt)
{
	TINY_ZONE_SCOPED("render");
	// P8-2：帧边界必须早于 renderer->beginFrame —— 后者会读回上一轮 GPU 计时，
	// 那些样本属于「本帧」的统计桶。
	tiny::stats::Registry::instance().beginFrame();
	if (auto commandBuffer = renderer->beginFrame())
	{
		scene->beginFrameTelemetry();

// beginFrame 已确认本 frame slot 的上一轮 GPU 工作完成，可以安全覆写 UBO。
const uint32_t frameInFlight = renderer->getCurrentFrameInFlightIndex();

// P7-2（决策 162/164）：把天光可见度体积交给光照。体积按 frame slot 各持一份 ——
// 跟随相机时扩展在本槽里重烘，而本槽的上一轮 GPU 工作刚被 beginFrame 的栅栏确认完成，
// 所以重烘只写本槽的缓冲，不会和另一槽的在飞帧抢同一份数据。
if (skyVisibilityExtension != nullptr)
skyVisibilityExtension->perFrameUpdate(scene.get(), scene->getCamera().getPosition(), frameInFlight);
if (skyVisibilityExtension != nullptr && skyVisibilityExtension->volumeReady() && renderResources)
{
const glm::vec3 origin = skyVisibilityExtension->visibilityOrigin();
renderResources->skyVisibilityBuffer =
skyVisibilityExtension->visibilityBuffer(frameInFlight);
renderResources->skyVisibilityOriginAndVoxelSize =
glm::vec4(origin, skyVisibilityExtension->visibilityVoxelSize());
renderResources->skyVisibilityResolution = skyVisibilityExtension->volumeResolution();
renderResources->skyVisibilityEnabled =
tiny::cvar::Registry::instance().getBool("r.p7.skyOcclusion");
renderResources->skyVisibilityStrength =
tiny::cvar::Registry::instance().getFloat("r.p7.skyOcclusionStrength");
}
else if (renderResources)
{
renderResources->skyVisibilityBuffer = VK_NULL_HANDLE;
renderResources->skyVisibilityEnabled = false;
}

// P1-2：到达目标帧时请求 RenderDoc 抓帧。
if (renderDoc.shouldCapture(renderer->getFrameNumber()))
renderDoc.triggerCapture();
		// 大世界地形：远裁剪面每帧由 Scene 依地形包围盒算出（无大地形时仍是 5000 / 0.1）。
		const float cameraFarPlane = scene->getCameraFarPlane();
		float cameraNearPlane = cameraFarPlane > 5000.0f
			? std::clamp(cameraFarPlane * 2.0e-5f, 0.1f, 2.0f) : 0.1f;
		// 决策 260（修正十一）：与 Scene::update 同步应用近裁剪面上限（第一人称持枪 0.03 m）。
		if (scene->getCameraNearOverride() > 0.0f)
			cameraNearPlane = std::min(cameraNearPlane, scene->getCameraNearOverride());
		const EngineSettings& settings = scene->getSettings();

// 决策 257：局部气候带。上一帧气候带写进 EngineSettings 的混合值不能留到下一帧当基线，
// 所以每帧先回滚「气候带拥有的字段」，再按相机位置把所在区域的气候混进本帧设置。
// 2026-12-23 修正：这里以前调 scene->syncSceneSettings()，会把所有组件-owned 字段
// （taaEnabled / ssaoEnabled / …）按组件重置回默认，把启动时 --no-taa / --no-ssao 等
// 覆盖冲掉 → BookmarkCheck 的确定性契约失效（TAA 速度附件内容未定义，逐次漂移）。
// 现在只回滚气候带字段；基线在第一次渲染取（含启动覆盖），并在 Scene::syncSceneSettings()
// 真正执行过（版本号变化）时重取。
render::ClimateBlend climateBlend;
{
const bool climateEnabled = tiny::cvar::Registry::instance().getBool("r.climate.enabled");
if (climateEnabled)
{
const uint64_t syncRevision = scene->settingsSyncRevision();
if (!climateBaselineValid || syncRevision != climateBaselineSyncRevision)
{
climateBaseline = scene->getSettings();
climateBaselineSyncRevision = syncRevision;
climateBaselineValid = true;
}
render::restoreClimateBaseline(scene->getSettings(), climateBaseline);
climateBlend = render::evaluateClimateZones(*scene,
scene->getCameraTransform().getTranslation(), scene->getSettings());
if (tiny::cvar::Registry::instance().getBool("r.climate.debug"))
{
const EngineSettings& cs = scene->getSettings();
std::cout << "[Climate] active=" << climateBlend.activeCount
<< " weight=" << climateBlend.weight << " preset=" << climateBlend.preset
<< " fireflies=" << climateBlend.fireflyCount
<< " weather=" << (cs.weatherEnabled ? 1 : 0) << " type=" << cs.weatherType
<< " intensity=" << cs.weatherIntensity
<< " ambientScale=" << cs.ambientScale << std::endl;
}
}
}

		// TAA：先取本帧的亚像素抖动，再抖一份投影给实际光栅化用。抖动只进 UBO
		// （几何/玻璃/天空统一），不能污染阴影、CPU 剔除和 FrameInfo 的未抖动
		// 投影 —— 编辑器线框/包围盒一旦跟着抖就会明显发颤。
		const glm::mat4 unjitteredProjection = scene->getCamera().getProjection();
		glm::mat4 renderProjection = unjitteredProjection;
		const VkExtent2D renderExtent = renderGraph->getExtent(renderResources->hdrScene[frameInFlight]);
// 决策 142：摇镜步长要用当帧视口高度换算，所以每帧刷一次（0 时完全不碰控制器）。
if (cameraPanPixelsRequested != 0.0f)
{
scene->getCameraController().setPanPixelsPerFrame(cameraPanPixelsRequested, unjitteredProjection,
static_cast<int>(renderExtent.height));
}
// A25（决策 181）：`--cvar-at-frame <帧>:<名字>=<值>` —— 到帧就把 CVar 改成新值，
// 用来复现「运行时切预设」这类只在交互里发生的变化（金标只拍单帧，拍不到跳变）。
if (!cvarTimelineRequested.empty())
{
    if (cvarTimelineApplied.size() != cvarTimelineRequested.size())
        cvarTimelineApplied.assign(cvarTimelineRequested.size(), false);
    const uint32_t timelineFrame = renderer->getFrameNumber();
    for (size_t entry = 0; entry < cvarTimelineRequested.size(); ++entry)
    {
        if (cvarTimelineApplied[entry])
            continue;
        const std::string& spec = cvarTimelineRequested[entry];
        const size_t colon = spec.find(':');
        const size_t equals = colon == std::string::npos ? std::string::npos : spec.find('=', colon + 1);
        if (colon == std::string::npos || equals == std::string::npos)
        {
            std::cerr << "[cvar-at-frame] 格式应为 <帧>:<名字>=<值>，收到: " << spec << std::endl;
            cvarTimelineApplied[entry] = true;
            continue;
        }
        const uint32_t atFrame = static_cast<uint32_t>(std::strtoul(spec.substr(0, colon).c_str(), nullptr, 10));
        if (timelineFrame < atFrame)
            continue;
        const std::string name = spec.substr(colon + 1, equals - colon - 1);
        const std::string value = spec.substr(equals + 1);
        cvarTimelineApplied[entry] = true;
        std::string timelineError;
        if (tiny::cvar::Registry::instance().set(name, value, timelineError))
            std::cout << "[cvar-at-frame] frame=" << timelineFrame << " " << name << "=" << value << std::endl;
        else
            std::cerr << "[cvar-at-frame] 失败 " << name << "=" << value << " : " << timelineError << std::endl;
    }
}
		if (temporalUpscaler != nullptr)
		{
			const glm::vec2 jitter = temporalUpscaler->prepareFrame(renderer->getFrameNumber(),
				renderExtent, settings.taaEnabled, settings.taaJitterScale);
			if (settings.taaEnabled && renderExtent.width > 0 && renderExtent.height > 0)
			{
				renderProjection[2][0] += 2.0f * jitter.x / static_cast<float>(renderExtent.width);
				renderProjection[2][1] += 2.0f * jitter.y / static_cast<float>(renderExtent.height);
			}
		}
		// B18：探头立方体接进光照。捕获在第 N 帧完成，从第 N+1 帧起参与合成；
// 没捕获过时 w = 0，着色器整段跳过（画面与此前逐像素一致）。
if (lightingPassPtr != nullptr && reflectionPassPtr != nullptr)
{
const bool probeReady = reflectionPassPtr->hasProbeCapture();
const float probeRadius = tiny::cvar::Registry::instance().getFloat("r.probe.radius");
const glm::vec3 probeCenter = reflectionPassPtr->getProbeCapturePosition();
lightingPassPtr->setProbeCube(reflectionPassPtr->getProbeCubeView(),
reflectionPassPtr->getProbeCubeSampler(),
glm::vec4(probeCenter, probeReady ? probeRadius : 0.0f));
}

const glm::mat4 currentViewProjection = unjitteredProjection * scene->getCamera().getView();

		GlobalUbo ubo{};
		ubo.projectionView = renderProjection * scene->getCamera().getView();
		ubo.previousProjectionView = hasPreviousViewProjection
			? previousViewProjection
			: currentViewProjection;
		ubo.cameraPos = glm::vec4(scene->getCameraTransform().getTranslation(), 1.0f);
		ubo.lightDirection = scene->getSettings().directionalLightDir;
		ubo.lightColor = scene->getSettings().directionalLightColor;
		// 决策 257：GlobalUbo.ambientLightColor（偏移 64，原先无人读）现在承载环境光缩放。
		ubo.ambientLightColor = glm::vec4(settings.ambientScale, 0.0f, 0.0f, 1.0f);
		// TM-13：点光源。以前这里是 ubo.numLights = 0 —— 引擎此前根本没有点光源，
		// lighting.frag 里的逐灯循环是死代码。现在两条路径都填：
		//   逐灯路径：灯整块上传到 set 0 binding 19 的灯缓冲（P2-6 搬家前是 UBO
		//             里的固定数组，上限 100；现在由缓冲容量决定，最多 kMaxPointLights 盏）；
		//   聚簇路径：灯数据走 SSBO，片元只遍历自己所在簇的灯表。
		// 贴地采样：压力场与萤火虫都必须压在地表附近，否则"灯在半空、可见片元在地面"，
		// 半径再大也照不到。这里按体素地形重算高度（与 createVoxelWorld 同 seed / baseY）。
		std::unordered_map<uint64_t, voxel::Chunk> groundChunks;
		const auto sampleGround = [&groundChunks](float x, float z, float& outY) -> bool
		{
			const float fx = std::floor(x);
			const float fz = std::floor(z);
			const int32_t cx = voxel::Chunk::toChunkCoord(static_cast<int32_t>(fx));
			const int32_t cz = voxel::Chunk::toChunkCoord(static_cast<int32_t>(fz));
			const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32)
				| static_cast<uint64_t>(static_cast<uint32_t>(cz));

			auto it = groundChunks.find(key);
			if (it == groundChunks.end())
			{
				voxel::Chunk chunk;
				chunk.generate(20251104ull, cx, cz, 0);
				it = groundChunks.emplace(key, std::move(chunk)).first;
			}

			const int32_t lx = voxel::Chunk::toLocal(static_cast<int32_t>(fx));
			const int32_t lz = voxel::Chunk::toLocal(static_cast<int32_t>(fz));
			for (int32_t y = voxel::Chunk::kSize - 1; y >= 0; --y)
			{
				if (voxel::isSolid(it->second.get(lx, y, lz)))
				{
					outY = static_cast<float>(y) + 1.0f;
					return true;
				}
			}
			return false;
		};

		// A1：灯表每帧重建 —— 场景灯（LightComponent）与萤火虫共用同一份，
		// 所以清空必须放在两条来源之前，而不是只在萤火虫分支里清。
		lightSources.clear();

		// 决策 260：枪战模组的瞬时点光（枪口焰 / 爆炸闪光）。
		if (gameplayPtr != nullptr && gameplayPtr->combat().active() &&
			tiny::cvar::Registry::instance().getBool("r.combat.enabled"))
		{
			std::vector<gameplay::CombatLight> combatLights;
			gameplayPtr->appendCombatLights(combatLights);
			for (const gameplay::CombatLight& cl : combatLights)
				lightSources.addPointLight(cl.position, cl.radius, cl.color, cl.intensity);
		}

// 粒子附加实例：气候带萤火虫 / 诊断萤火虫 / 天气降水共用一次提交 ——
// ParticlePass 每帧只接受一份 setExtraInstances，分开调会互相覆盖。
std::vector<ParticleInstance> extraInstances;

// 萤火虫：区域内 N 个有形状、有颜色的光源。形状走 ParticlePass 的 billboard，
// 光照仍走 LightSources —— 两边用同一份采样，光点与它照亮的地面才对得上。
// 来源二选一：局部气候带的区域萤火虫（决策 257）；没有时才走诊断开关
// (--set r.diag.fireflies N)，沿视线摆在画面中段。
static uint32_t fireflyConfigCount = 0;
static float fireflyConfigRadius = 0.0f;
static bool fireflyConfigDiagnostic = false;
if (particlePassPtr != nullptr)
{
const bool useClimate = climateBlend.fireflyCount > 0;
const bool useDiagnostic = !useClimate && diagnosticsOptions.fireflies > 0;
if (useClimate || useDiagnostic || !fireflies.empty())
{
if (useClimate)
{
const uint32_t wantCount = static_cast<uint32_t>(climateBlend.fireflyCount);
if (fireflyConfigDiagnostic || fireflyConfigCount != wantCount
|| fireflyConfigRadius != climateBlend.fireflyRadius)
{
fireflies.configure(wantCount, climateBlend.fireflyCenter,
climateBlend.fireflyRadius);
fireflyConfigCount = wantCount;
fireflyConfigRadius = climateBlend.fireflyRadius;
fireflyConfigDiagnostic = false;
}
}
else if (useDiagnostic)
{
const uint32_t wantCount = static_cast<uint32_t>(diagnosticsOptions.fireflies);
if (!fireflyConfigDiagnostic || fireflyConfigCount != wantCount
|| fireflyConfigRadius != diagnosticsOptions.firefliesRadius)
{
// 沿视线方向摆，而不是"猜地面高度"：地形网格与体素世界是两套数据，
// 拿任一套定高都可能把灯埋进山里或浮到海面上。沿视线摆在画面中段，
// 屏幕上看得到、半径也够照到它后面的地面。
const glm::mat4 view = scene->getCamera().getView();
const glm::vec3 forward(view[0][2], view[1][2], view[2][2]);
const glm::vec3 probe = scene->getCameraTransform().getTranslation() + forward * 25.0f;

fireflies.configure(wantCount, probe, diagnosticsOptions.firefliesRadius);
fireflyConfigCount = wantCount;
fireflyConfigRadius = diagnosticsOptions.firefliesRadius;
fireflyConfigDiagnostic = true;
}
}

fireflyClock += dt;
fireflies.update(fireflyClock);

// 光照：萤火虫自己带半径与亮度，直接转成点光源。
extraInstances.reserve(fireflies.size());
for (const FireflySample& sample : fireflies.samples())
{
const glm::vec3 color(sample.color);
// 照亮用的是 sample.light（半径 6~9 米），不是发光点的直径（0.4~0.8 米）——
// 这两件事混用的话，灯只有几十厘米范围，地面上一点光斑都看不到。
lightSources.addPointLight(glm::vec3(sample.positionSize),
sample.light.x, color, sample.light.y);

ParticleInstance instance;
instance.positionSize = sample.positionSize;
// 粒子着色器会把颜色乘 1.4，所以这里先乘 0.62 保住色相：
// 直接给饱和色会被削顶成白点，冷暖两群就分不出来了。
const float alpha = std::min(1.0f, sample.color.w * 0.85f);
instance.color = glm::vec4(color * 0.62f, alpha);
extraInstances.push_back(instance);
}
}
}

// A20 天气：降水粒子 + 闪电脉冲。粒子不存状态 —— 位置由 (粒子序号, 累计时间)
// 直接算出来，所以没有粒子池、没有生命周期，掉帧也不会穿帮。
		// A20：天气值每帧从组件刷新一次。syncSceneSettings 只在「组件变化」时跑，
		// 而天气的闪电脉冲/累计时间必须每帧更新，所以这里以组件为准重写这几个字段。
		if (const auto* weatherComponent = scene->getRegistry().try_get<scene::SceneWeatherComponent>(
		        scene->getSceneSettingsEntity());
		    weatherComponent != nullptr && weatherComponent->enabled && weatherComponent->intensity > 0.0f)
		{
			EngineSettings& live = scene->getSettings();
			live.weatherEnabled = true;
			live.weatherType = weatherComponent->type;
			live.weatherIntensity = weatherComponent->intensity;
			live.weatherWindSpeed = weatherComponent->windSpeed;
			live.weatherWetness = weatherComponent->wetness;
			live.weatherLightningRate = weatherComponent->lightningRate;
			live.weatherLightningStrength = weatherComponent->lightningStrength;
			live.weatherRainColor = weatherComponent->rainColor;
			live.weatherSnowColor = weatherComponent->snowColor;
		}
		else
		{
			scene->getSettings().weatherEnabled = false;
			scene->getSettings().weatherFlash = 0.0f;
		}
// 决策 257：气候带天气必须在组件重读之后覆盖（否则场景基线会把区域天气盖回去）。
if (climateBlend.weatherWeight > 0.0f)
{
render::applyWeather(scene->getSettings(), climateBlend.weather, climateBlend.weatherWeight);
}
const bool weatherOn = tiny::cvar::Registry::instance().getFloat("r.weather.enabled") > 0.5f
&& scene->getSettings().weatherEnabled;

// CVar 关掉时把光照侧的输入一起清零，否则 --set r.weather.enabled=0 的 A/B 仍会带湿地/闪电。
if (!weatherOn)
{
scene->getSettings().weatherWetness = 0.0f;
scene->getSettings().weatherFlash = 0.0f;
}
if (weatherOn && particlePassPtr != nullptr && scene->getSettings().weatherIntensity > 0.0f)
{
EngineSettings& weatherSettings = scene->getSettings();
weatherSettings.weatherTime += dt;

// 闪电：每 1/rate 秒开一个窗口，窗口内指数衰减 + 二次起伏（回击的感觉）。
const float stormRate = weatherSettings.weatherLightningRate;
float flash = 0.0f;
if (stormRate > 0.0f && weatherSettings.weatherLightningStrength > 0.0f
&& tiny::cvar::Registry::instance().getFloat("r.weather.lightning") > 0.5f)
{
const float period = 1.0f / std::max(stormRate, 0.0001f);
const float phase = std::fmod(weatherSettings.weatherTime, period) / period;
constexpr float kWindow = 0.35f;
if (phase < kWindow)
{
const float k = phase / kWindow;
flash = std::exp(-4.5f * k) * (0.70f + 0.30f * std::sin(k * 30.0f));
}
flash = glm::clamp(flash, 0.0f, 1.0f) * weatherSettings.weatherLightningStrength;
}
// 金标/A-B 需要确定画面：r.weather.flash >= 0 时直接用它，不走脉冲计时器。
const float forcedFlash = tiny::cvar::Registry::instance().getFloat("r.weather.flash");
if (forcedFlash >= 0.0f)
{
    flash = forcedFlash;
}
weatherSettings.weatherFlash = flash;

// 金标要能单独开关「雨」和「雪」，所以类型允许被 CVar 覆盖（-1 = 沿用组件值）。
const float typeOverride = tiny::cvar::Registry::instance().getFloat("r.weather.type");
const int type = typeOverride >= 0.0f ? static_cast<int>(typeOverride) : weatherSettings.weatherType;
const float intensity = glm::clamp(weatherSettings.weatherIntensity, 0.0f, 2.0f);
const float precipOn = tiny::cvar::Registry::instance().getFloat("r.weather.precip");
// A8：粒子长什么样不再写死在这里，改成按预设取（config/presets/particles/*.json 可覆盖）。
// r.weather.preset >= 0 时按下标显式选；-1 时雨/雪跟着组件类型走，火星/烟只能靠它。
const float presetOverride = tiny::cvar::Registry::instance().getFloat("r.weather.preset");
const int presetIndex = presetOverride >= 0.0f ? static_cast<int>(presetOverride)
                                              : particlePresetIndexForWeatherType(type);
const ParticlePreset& preset = particlePreset(presetIndex);
const bool presetTinted = presetIndex >= 2;   // 火星/烟自带颜色，雨雪仍用组件里调的色
const int count = precipOn > 0.5f ? static_cast<int>(static_cast<float>(preset.count) * intensity) : 0;
const glm::vec3 camPos = scene->getCameraTransform().getTranslation();
const glm::vec4 color = presetTinted
    ? preset.color
    : (type == 0 ? weatherSettings.weatherRainColor : weatherSettings.weatherSnowColor);
const float size = preset.size;
const float fallSpeed = preset.fallSpeed;
const float swayAmount = preset.sway;
const float swaySpeed = preset.swaySpeed;
const float kSpan = std::max(preset.span, 1.0f);   // 落体范围：相机上下各半
const float drift = weatherSettings.weatherWindSpeed * preset.windFactor;
const float clock = weatherSettings.weatherTime;

// 每个粒子靠序号哈希拿到固定的相位/半径，位置再叠加时间 —— 同一次运行内可复现。
const auto hash01 = [](uint32_t seed, uint32_t salt)
{
    uint32_t v = seed ^ (salt * 0x9E3779B9u);
    v ^= v >> 15; v *= 0x85EBCA6Bu; v ^= v >> 13;
    return static_cast<float>(v & 0xFFFFFFu) / 16777215.0f;
};

std::vector<ParticleInstance> precip;
precip.reserve(static_cast<size_t>(count) * static_cast<size_t>(preset.segments));
for (int index = 0; index < count; ++index)
{
    const uint32_t seed = static_cast<uint32_t>(index);
    const float a = hash01(seed, 1u);
    const float b = hash01(seed, 2u);
    const float c = hash01(seed, 3u);
    // 环绕相机的圆柱：相机一动雨雪就跟着走，不会走出雨幕。
    const float radius = preset.radiusMin + (preset.radiusMax - preset.radiusMin) * b;
    const float angle = 6.2831853f * a
        + clock * (0.04f + 0.08f * c) * (preset.spinSpeed / 0.06f);
    // fallSpeed 为负时 travel 递减，粒子往上飘（火星、烟）。
    float travel = std::fmod(clock * fallSpeed + kSpan * c, kSpan);
    if (travel < 0.0f)
    {
        travel += kSpan;
    }
    const float y = camPos.y + kSpan * 0.5f - travel;
    const float px = camPos.x + std::cos(angle) * radius + drift * clock
        + std::sin(clock * swaySpeed + c * 6.2831853f) * swayAmount;
    const float pz = camPos.z + std::sin(angle) * radius;
    // 雨滴画 3 个点沿落体方向拖成一小段雨丝：单点直径只有几厘米，
    // 10 米外连一个像素都占不满，看起来是白点而不是雨。
    const float flicker = preset.flicker > 0.0f
        ? 1.0f - preset.flicker * (0.5f + 0.5f * std::sin(clock * 7.0f + c * 61.0f))
        : 1.0f;
    for (int segment = 0; segment < preset.segments; ++segment)
    {
        ParticleInstance instance;
        instance.positionSize = glm::vec4(px,
                                          y + static_cast<float>(segment) * preset.segmentStep,
                                          pz,
                                          size * (segment == 0 ? 1.0f : 0.8f));
        // 粒子着色器会把颜色乘 1.4，这里先压下去保住颗粒感，不然雨幕会糊成白雾。
        instance.color = glm::vec4(glm::vec3(color), color.w * preset.alpha * flicker);
        precip.push_back(instance);
    }
}
extraInstances.insert(extraInstances.end(), precip.begin(), precip.end());

if (tiny::cvar::Registry::instance().getFloat("r.weather.debug") > 0.5f)
{
std::cout << "[Weather] type=" << type << " intensity=" << intensity
          << " particles=" << count << " wetness=" << weatherSettings.weatherWetness
          << " flash=" << flash << "\n";
}
}
else
{
// 天气关掉时把脉冲清零，否则上一帧的闪电会一直亮着。
scene->getSettings().weatherFlash = 0.0f;
}

// 生灵与玩法：环境时钟驱动鱼群/飞鸟/野兔/鹿；探索光点作为附加粒子一起提交。
const tiny::cvar::Entry* gameplayToggle = tiny::cvar::Registry::instance().find("r.gameplay.enabled");
const bool gameplayEnabled = gameplayToggle == nullptr || gameplayToggle->boolValue;
if (gameplayPtr != nullptr)
{
    const glm::vec3 ambientPos = scene->getCameraTransform().getTranslation();
    gameplayClock += dt;
    gameplayPtr->updateAmbient(*scene, ambientPos, gameplayClock, scene->getSettings().weatherWindSpeed);
    std::vector<gameplay::OrbInstance> orbs;
    if (gameplayEnabled)
        gameplayPtr->appendOrbInstances(orbs, gameplayClock);
    extraInstances.reserve(extraInstances.size() + orbs.size());
    for (const gameplay::OrbInstance& orb : orbs)
    {
        ParticleInstance instance;
        instance.positionSize = orb.positionSize;
        instance.color = orb.color;
        extraInstances.push_back(instance);
    }
    // 决策 260：枪战粒子（枪口焰、曳光、火花、血雾、抛壳）与光点共用一次提交。
    if (gameplayPtr->combat().active() &&
        tiny::cvar::Registry::instance().getBool("r.combat.enabled"))
    {
        std::vector<gameplay::CombatParticle> combatParticles;
        gameplayPtr->appendCombatParticles(combatParticles);
        for (const gameplay::CombatParticle& cp : combatParticles)
        {
            ParticleInstance instance;
            instance.positionSize = cp.positionSize;
            instance.color = cp.color;
            extraInstances.push_back(instance);
        }
    }
}

// 统一提交本帧的附加粒子（萤火虫 + 降水 + 光点 + 枪战效果）。
if (particlePassPtr != nullptr)
{
particlePassPtr->setExtraInstances(std::move(extraInstances));
}

// A2：光照预设。启动按 CVar 应用一次；编辑器下拉框改 CVar 后下一帧自动重应用。
{
static int appliedLightPreset = -1;
const int presetIndex = tiny::cvar::Registry::instance().getInt("r.scene.lightPreset");
if (presetIndex >= 0 && presetIndex < kLightPresetCount && presetIndex != appliedLightPreset)
{
std::string presetError;
const bool presetOk = applyLightPreset(*scene, presetIndex, presetError);
appliedLightPreset = presetIndex;
// A25（决策 181）：预设写的是**组件**（scene.environment 等），而渲染侧读的是
// EngineSettings（PresentPass 的曝光、光向/光色都从这里来）。不同步的话，
// 切换预设只改了组件、画面一动不动 —— 这正是「曝光不一致」的根因。
// syncSceneSettings 是既有的反向同步（编辑器改完 Inspector 走的也是它）。
if (presetOk)
    scene->syncSceneSettings();
std::cout << "[Preset] light | index=" << presetIndex
<< " label=" << lightPresetLabel(presetIndex)
<< (presetOk ? "" : " failed=") << (presetOk ? "" : presetError) << std::endl;
}
}
		// A1（决策 168）：把带 LightComponent 的实体每帧转成点光 / 聚光，
		// 方向光复用引擎既有的方向光通道（CSM/VSM 阴影都是按它算的）。
		// 位置取世界矩阵的平移 —— 父节点、动画、预制体都免费跟随；
		// 还没有世界矩阵（刚加的实体）就退回本地平移，保证 Inspector 里加完就亮。
		if (tiny::cvar::Registry::instance().getBool("r.light.local"))
		{
			entt::registry& lightRegistry = scene->getRegistry();
			uint32_t sceneLightCount = 0;
			uint32_t spotLightCount = 0;
			uint32_t directionalCount = 0;
			glm::vec3 directionalAxis(0.0f, -1.0f, 0.0f);
			glm::vec4 directionalColor(1.0f);
			for (auto [entity, light] : lightRegistry.view<scene::LightComponent>().each())
			{
				// GpuPointLight 是 64 字节后三种类型都能进灯表；方向光没有位置语义，
				// 只取第一盏启用中的方向光，多出来的在日志里报数量。
				if (!light.enabled || light.intensity <= 0.0f)
					continue;

				// 朝向取世界矩阵的第三列（局部 +Z）—— 与相机 yaw=0 朝 +Z 的口径一致；
				// 没有世界矩阵就用欧拉角算，保证 Inspector 里加完就亮。
				glm::vec3 position(0.0f);
				glm::vec3 axis(0.0f, -1.0f, 0.0f);
				if (lightRegistry.all_of<WorldTransformComponent>(entity))
				{
					const glm::mat4& world = lightRegistry.get<WorldTransformComponent>(entity).matrix;
					position = glm::vec3(world[3]);
					axis = glm::vec3(world[2]);
				}
				else if (lightRegistry.all_of<TransformComponent>(entity))
				{
					const TransformComponent& transform = lightRegistry.get<TransformComponent>(entity);
					position = transform.getTranslation();
					// 层级是 T*Ry*Rx*Rz*S，所以局部 +Z 经 Ry*Rx 后是
					// (sin(yaw)cos(pitch), -sin(pitch), cos(yaw)cos(pitch))；
					// 只取 yaw 会让一盏朝下的聚光灯变成朝前的圆斑。
					const glm::vec3 euler = transform.getEuler();
					axis = glm::vec3(std::sin(euler.y) * std::cos(euler.x), -std::sin(euler.x),
						std::cos(euler.y) * std::cos(euler.x));
				}
				if (glm::dot(axis, axis) < 1e-6f)
					axis = glm::vec3(0.0f, -1.0f, 0.0f);
				axis = glm::normalize(axis);

				if (light.type == kLightTypeSpot)
				{
					lightSources.addSpotLight(position, light.radius, glm::vec3(light.color),
						light.intensity, axis, light.spotAngleDegrees, light.spotSoftness);
					++sceneLightCount;
					++spotLightCount;
				}
				else if (light.type == kLightTypeDirectional)
				{
					if (directionalCount == 0)
					{
						directionalAxis = axis;
						directionalColor = glm::vec4(glm::vec3(light.color), light.intensity);
					}
					++directionalCount;
				}
				else
				{
					lightSources.addPointLight(position, light.radius, glm::vec3(light.color),
						light.intensity);
					++sceneLightCount;
				}
			}

			if (directionalCount > 0)
			{
				// ubo.lightDirection 的口径是"从表面指向灯"，而组件的 axis 是光传播方向，取负。
				ubo.lightDirection = glm::vec4(-directionalAxis, 0.0f);
				ubo.lightColor = directionalColor;
			}

			if (sceneLightCount != loggedSceneLights || directionalCount != loggedDirectionalLights)
			{
				loggedSceneLights = sceneLightCount;
				loggedDirectionalLights = directionalCount;
				std::cout << "[Lights] scene | applied=" << sceneLightCount
					<< " (point=" << (sceneLightCount - spotLightCount) << " spot=" << spotLightCount << ")"
					<< " directional=" << directionalCount << std::endl;
			}
		}

if (lightSources.empty() && diagnosticsOptions.lightStress > 0)
		{
			// 相机未必看着原点（--selftest 的默认机位离原点很远），压力场必须铺在
			// 相机前方，否则量到的是"一盏灯都没进视锥"。引擎的投影是 GL 式加 Y 翻转，
			// 剪裁空间 w 等于视空间 z，可见几何的 z 为正 —— 所以视图矩阵的第三行
			// 就是世界前方向量，不需要取负。
			const glm::mat4 stressView = scene->getCamera().getView();
			const glm::vec3 stressForward(stressView[0][2], stressView[1][2], stressView[2][2]);
			// 铺开半径同时决定"铺多远"：灯如果都堆在 22 米处，而画面中心的地面在七十米外，
			// 半径 8 米的灯一个片元也够不到 —— 实测就是"加了灯画面几乎不变"。
			const float stressDistance = std::max(22.0f, diagnosticsOptions.lightStressRadius);
			const glm::vec3 stressCenter = scene->getCameraTransform().getTranslation()
				+ stressForward * stressDistance + glm::vec3(0.f, 1.5f, 0.f);
			// 贴地采样：压力场默认铺在相机前方半空，但可见片元在地面上，距离常常二三十米，
			// 单灯半径 8 米照不到 —— 实测就是"加了灯画面几乎不变"。这里按体素地形重算高度
			// （与 createVoxelWorld 同一个 seed / baseY），把灯压到地表上方 1.2 米。
			lightSources.buildStressField(diagnosticsOptions.lightStress, stressCenter,
				diagnosticsOptions.lightStressRadius, sampleGround);
		}

		// P2-6：灯不再逐盏写进 UBO，直接整块上传到 set 0 binding 19 的灯缓冲。
		// 上限由缓冲容量（kMaxPointLights）决定，UBO 里只剩灯数。
		const auto& pointLights = lightSources.lights();
		const uint32_t appliedLightCount = static_cast<uint32_t>(
			std::min<size_t>(pointLights.size(), kMaxPointLights));
		ubo.numLights = static_cast<int>(appliedLightCount);
		descriptorManager->uploadLights(frameInFlight, pointLights.data(),
			static_cast<VkDeviceSize>(appliedLightCount) * sizeof(GpuPointLight));
		if (loggedAppliedLights != appliedLightCount)
		{
			loggedAppliedLights = appliedLightCount;
			std::cout << "[Lights] lightBuffer | applied=" << appliedLightCount
				<< " requested=" << pointLights.size()
				<< " capacity=" << kMaxPointLights << std::endl;
		}

		ubo.clusterParams = glm::vec4(0.0f, cameraNearPlane, cameraFarPlane, 0.0f);
ubo.debugFlags = glm::vec4(tiny::cvar::Registry::instance().getBool("r.render.unlit") ? 1.0f : 0.0f,
    0.0f, 0.0f, 0.0f);

		const bool clusterEnabled =
			diagnosticsOptions.clusteredLighting && !pointLights.empty() && renderExtent.width > 0;
		const bool clusterOnGpu = clusterEnabled && diagnosticsOptions.clusteredGpuBuild;
		if (clusterBuildPassPtr != nullptr)
			clusterBuildPassPtr->setEnabled(clusterOnGpu);

		if (clusterEnabled)
		{
			// 两条路径产出同一份消费者输入（ranges / indices）：
			//   CPU：紧凑排布（内存小，但 512 盏灯在 Debug 下要花十几毫秒）
			//   GPU：定长槽位（索引固定占 3.4 MiB/帧槽，一次 dispatch 算完）
			if (clusterOnGpu)
			{
				clusteredLighting.prepareParams(scene->getCamera().getView(), unjitteredProjection,
					cameraNearPlane, cameraFarPlane, renderExtent.width, renderExtent.height,
					static_cast<uint32_t>(pointLights.size()));
			}
			else
			{
				clusteredLighting.build(pointLights, scene->getCamera().getView(), unjitteredProjection,
					cameraNearPlane, cameraFarPlane, renderExtent.width, renderExtent.height);
			}

			const auto& clusterParams = clusteredLighting.params();
			const auto& clusterRanges = clusteredLighting.ranges();
			const auto& clusterIndices = clusteredLighting.indices();

			auto& scratch = vulkanDevice->getScratch();
			const VkDeviceSize paramsBytes = sizeof(clusterParams);
			const VkDeviceSize rangesBytes = clusterOnGpu
				? static_cast<VkDeviceSize>(ClusteredLighting::kClusterCount) * sizeof(ClusterRange)
				: static_cast<VkDeviceSize>(clusterRanges.size()) * sizeof(ClusterRange);
			// 索引可能为空（没有一盏灯落进任何簇），但仍然要给描述符一个合法范围。
			const VkDeviceSize indicesBytes = clusterOnGpu
				? static_cast<VkDeviceSize>(ClusteredLighting::kClusterCount) *
					ClusteredLighting::kMaxLightsPerCluster * sizeof(uint32_t)
				: std::max<VkDeviceSize>(clusterIndices.size() * sizeof(uint32_t), 4);
			const VkDeviceSize lightsBytes = pointLights.size() * sizeof(GpuPointLight);

			// 四张表按偏移当同一块内存用（一次 vkUpdateDescriptorSets 写四条），
			// 所以必须先 reserve：否则 allocate 中途扩容会换 buffer，偏移就对不上了。
			scratch.reserve(frameInFlight,
				paramsBytes + rangesBytes + indicesBytes + lightsBytes + 4 * 256);

			const tiny::ScratchArena::Block paramsBlock =
				scratch.allocate(frameInFlight, paramsBytes, 256);
			std::memcpy(paramsBlock.mapped, &clusterParams, sizeof(clusterParams));

			const tiny::ScratchArena::Block rangesBlock = scratch.allocate(frameInFlight, rangesBytes, 256);
			if (!clusterOnGpu)
				std::memcpy(rangesBlock.mapped, clusterRanges.data(), rangesBytes);

			const tiny::ScratchArena::Block indicesBlock = scratch.allocate(frameInFlight, indicesBytes, 256);
			if (!clusterOnGpu && !clusterIndices.empty())
				std::memcpy(indicesBlock.mapped, clusterIndices.data(),
					clusterIndices.size() * sizeof(uint32_t));

			const tiny::ScratchArena::Block lightsBlock = scratch.allocate(frameInFlight, lightsBytes, 256);
			std::memcpy(lightsBlock.mapped, pointLights.data(), lightsBytes);

			// 保险：reserve 之后四块必须同 buffer，否则 GPU 建簇认的偏移就是错的。
			if (clusterOnGpu && (rangesBlock.buffer != paramsBlock.buffer ||
					indicesBlock.buffer != paramsBlock.buffer || lightsBlock.buffer != paramsBlock.buffer))
			{
				std::fprintf(stderr, "[Clusters] 暂存区四段落在了不同 buffer，本帧退回 CPU 建簇\n");
				clusterBuildPassPtr->setEnabled(false);
				clusteredLighting.build(pointLights, scene->getCamera().getView(),
					unjitteredProjection, cameraNearPlane, cameraFarPlane, renderExtent.width, renderExtent.height);
				std::memcpy(rangesBlock.mapped, clusterRanges.data(), rangesBytes);
				if (!clusterIndices.empty())
					std::memcpy(indicesBlock.mapped, clusterIndices.data(),
						clusterIndices.size() * sizeof(uint32_t));
			}

			DescriptorManager::ClusterBinding binding;
			binding.buffer = paramsBlock.buffer;
			binding.paramsOffset = paramsBlock.offset;
			binding.paramsSize = paramsBlock.size;
			binding.rangesOffset = rangesBlock.offset;
			binding.rangesSize = rangesBlock.size;
			binding.indicesOffset = indicesBlock.offset;
			binding.indicesSize = indicesBlock.size;
			binding.lightsOffset = lightsBlock.offset;
			binding.lightsSize = lightsBlock.size;
			descriptorManager->updateClusterBindings(frameInFlight, binding);

			ubo.clusterParams = glm::vec4(1.0f, cameraNearPlane, cameraFarPlane, 0.0f);
		}
		ubo.exposure = scene->getSettings().exposure;

		// F6：级联矩阵每帧重算（相机一动阴影就要跟），然后写进 UBO 尾部。
		if (shadowPassPtr != nullptr)
		{
			shadowPassPtr->setEnabled(settings.shadowEnabled);
			shadowPassPtr->updateCascades(scene->getCamera().getView(),
				scene->getCamera().getProjection(), settings.directionalLightDir);

			// P4-3：虚拟阴影图的三级 clipmap 跟着同一台相机滚动（中心吸附到页网格）。
			// 只有真的建了图集（--dump-vsm-resources）才算：没有采样方之前，默认路径不该为它花
			// 一帧的 CPU，也不该多打一行输出。
			if (virtualShadowMap && virtualShadowMap->isAllocated())
			{
			    const glm::mat4 vsmCameraView = scene->getCamera().getView();
			    const glm::vec3 vsmCameraPosition = glm::vec3(glm::inverse(vsmCameraView)[3]);
			    virtualShadowMap->updateClipmaps(vsmCameraPosition, settings.directionalLightDir);
			}

// A24（决策 184）：阴影档位 → 级联数（低 1 / 中 2 / 高 3）。级联数在 CPU 侧是上限 3 的
			// 运行期值，矩阵数组仍写满 3 个槽位（未启用的复刻最后一级）。
			const double shadowTierRaw = tiny::cvar::Registry::instance().getFloat("r.quality.shadow");
			const uint32_t shadowTier = shadowTierRaw < 0.5 ? 0u : (shadowTierRaw < 1.5 ? 1u : 2u);
			shadowPassPtr->setActiveCascades(shadowTier + 1u);
			const auto& cascades = shadowPassPtr->getCascades();
			for (uint32_t cascade = 0; cascade < ShadowPass::kCascadeCount; ++cascade)
				ubo.shadowMatrices[cascade] = cascades[cascade].viewProjection;
			ubo.shadowCascadeSplits = glm::vec4(cascades[0].splitDistance,
				cascades[1].splitDistance, cascades[2].splitDistance,
				static_cast<float>(shadowPassPtr->getActiveCascades()));

			ubo.shadowParams = glm::vec4(1.0f / static_cast<float>(ShadowPass::kResolution),
				settings.shadowEnabled ? settings.shadowStrength : 0.0f, 1.5f,
				settings.shadowEnabled ? 1.0f : 0.0f);
			// P4-4e：CSM 退出默认路径之后，那三张级联深度图这一帧根本没被渲染过
			// （布局仍是 SHADER_READ_ONLY，内容无意义），所以着色器要整条跳过 CSM
			// 采样、直接用 VSM 的结果。y 是 shadowFilterParams 里一直空着的保留位。
			ubo.shadowFilterParams.y = settings.csmEnabled ? 1.0f : 0.0f;
			// P7-3 接触硬化软阴影：z = 开关（默认关，78 条金标不受影响），w = 最大半影（纹素）。
			// 用 float 型 CVar：bool 型走不了 --set（A25/A27 的教训）。
			ubo.shadowFilterParams.z =
			    tiny::cvar::Registry::instance().getFloat("r.shadow.contact") > 0.5f ? 1.0f : 0.0f;
			ubo.shadowFilterParams.w =
			    static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.shadow.contactRadius"));

			// P7-5：随机灯采样。阈值默认 256（计划要求「灯数 > 256 才启用」）；
			// w 用帧序号做逐帧抖动种子，TAA 打开时时域累积把它平均掉。
			ubo.stochasticLightParams = glm::vec4(
			    tiny::cvar::Registry::instance().getFloat("r.light.stochastic") > 0.5f ? 1.0f : 0.0f,
			    static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.light.samples")),
			    static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.light.threshold")),
			    static_cast<float>(++stochasticLightFrame % 64));

			// P4-6：虚拟阴影图。只有建了图集、开关打开、且阴影本身没关时才把三级
			// clipmap 搬进 UBO；否则 vsmParams.x = 0，着色器整条走 CSM（--no-vsm）。
			const bool vsmActive = virtualShadowMap && virtualShadowMap->isAllocated()
				&& settings.vsmEnabled && settings.shadowEnabled;
			ubo.vsmParams = glm::vec4(vsmActive ? 1.0f : 0.0f,
				static_cast<float>(VirtualShadowMap::kPageSize),
				static_cast<float>(VirtualShadowMap::kAtlasResolution),
				static_cast<float>(VirtualShadowMap::kPageTableAxis));
			if (vsmActive)
			{
				const auto& vsmLevels = virtualShadowMap->getClipmaps();
				for (uint32_t level = 0; level < vsmLevels.size() && level < 4u; ++level)
				{
					ubo.vsmMatrices[level] = vsmLevels[level].lightViewProjection;
					ubo.vsmLevels[level] = glm::vec4(vsmLevels[level].center,
						vsmLevels[level].worldExtent * 0.5f);
				}
				// 四级整级都渲染，所以页 -> 级内瓦片是恒等映射。
				virtualShadowMap->updatePageTable(frameInFlight);
			}
		}

		// B：距离雾参数。和阴影无关，即使 ShadowPass 被关掉也要写入。
		ubo.fogParams = glm::vec4(std::max(settings.fogStart, 0.0f),
			std::max(settings.fogDensity, 0.0f), 0.0f,
			settings.fogEnabled ? 1.0f : 0.0f);

		// A5：高度衰减与各向异性。CVar 为负表示「跟随 scene.fog 组件」，便于
		// 场景作者在 Inspector 里调，也便于金标/截图用 --set 现场覆盖。
		float fogHeightFalloff = settings.fogHeightFalloff;
		const float cvarFogHeightFalloff = static_cast<float>(
			tiny::cvar::Registry::instance().getFloat("r.fog.heightFalloff"));
		if (cvarFogHeightFalloff >= 0.0f)
			fogHeightFalloff = cvarFogHeightFalloff;
		float fogAnisotropy = settings.fogAnisotropy;
		const float cvarFogAnisotropy = static_cast<float>(
			tiny::cvar::Registry::instance().getFloat("r.fog.anisotropy"));
		if (cvarFogAnisotropy >= 0.0f)
			fogAnisotropy = cvarFogAnisotropy;
		ubo.fogParams2 = glm::vec4(std::max(fogHeightFalloff, 0.0f),
			glm::clamp(fogAnisotropy, -0.95f, 0.95f), 0.0f, 0.0f);

		// 决策 235：天空球参数（sky_sphere.frag）。日盘半顶角沿用 scene.sun 的 angularRadius（度）；
		// 太阳关掉时 cos 取 1 —— cos 域里 dot(dir, sunDir) 永远到不了 1，盘一个像素都不出。
		{
			// 场景组件 scene.sky 与 CVar：显式 --set 过的 CVar 优先，否则跟组件。
			const auto& cvar = tiny::cvar::Registry::instance();
			ubo.skyParams = glm::vec4(
				static_cast<float>(cvar.getFloatOr("r.sky.intensity", settings.skyIntensity)),
				glm::radians(static_cast<float>(cvar.getFloatOr("r.sky.rotation", settings.skyRotation))),
				static_cast<float>(cvar.getFloatOr("r.sky.saturation", settings.skySaturation)),
				static_cast<float>(cvar.getFloatOr("r.sky.halo", settings.skyHalo)));
			const float halfApex = glm::radians(std::max(settings.sunAngularRadius, 0.02f));
			// 决策 235：r.sky.sphere 现在也可由 scene.sky.sphere 驱动（见 GeometrySystem 选管线）。
			ubo.skyDisk = glm::vec4(
				settings.sunEnabled ? std::cos(halfApex) : 1.0f,
				static_cast<float>(cvar.getFloatOr("r.sky.disk", settings.skyDisk)),
				static_cast<float>(cvar.getFloatOr("r.sky.haloExponent", settings.skyHaloExponent)),
				static_cast<float>(cvar.getFloatOr("r.sky.horizon", settings.skyHorizon)));
		}

		memcpy(uboMapped[frameInFlight], &ubo, sizeof(ubo));
		// 持久映射的 UBO 不保证落在 HOST_COHERENT 内存，必须显式 flush，
		// 否则 GPU 可能读到上一帧的旧数据（对 non-coherent 堆是未定义行为）。
		// vmaFlushAllocation 对 coherent 内存是空操作，可以无条件调用。
		vmaFlushAllocation(vulkanDevice->getVmaAllocator(),
			globalUboAllocations[frameInFlight], 0, sizeof(ubo));

		// C1：开关在运行时变化时重新绑定 binding12。关闭平面反射后若还留着
		// 反射纹理，该纹理本帧没有 Pass 写入/转换布局，验证层会报 40 条错误。
		// 决策 254：池塘/小湖也借用平面反射通道（镜面水位跟着相机附近的池塘走），
		// 所以只要海面或池塘任一需要平面反射，binding12 就要绑定。
		const bool waterPlanarWanted = settings.waterEnabled && settings.waterPlanarReflection;
		const bool pondPlanarWanted = settings.pondsEnabled && pondPlanarReflectionEnabled();
		const bool reflectionWanted = (waterPlanarWanted || pondPlanarWanted) &&
			(scene->getRegistry().view<TerrainComponent>().size() > 0 ||
			 scene->getRegistry().view<VoxelChunkComponent>().size() > 0);
		// F6-01：SSR 同理 —— 关闭后若还绑着上一帧的 SSR 纹理，那张图本帧没有
		// Pass 写入，布局停在 COLOR_ATTACHMENT，验证层会直接报错。
		const bool ssrWanted = settings.ssrEnabled && settings.waterEnabled &&
			(scene->getRegistry().view<TerrainComponent>().size() > 0 ||
			 scene->getRegistry().view<VoxelChunkComponent>().size() > 0);
		if (reflectionWanted != reflectionDescriptorsEnabled ||
			ssrWanted != ssrDescriptorsEnabled)
			rebuildGlobalDescriptors();

		// C1：反射相机由未抖动的投影 + 镜像 view 推导，避免 TAA 抖动被放大成
		// 反射里的位移；主 UBO 的副本在反射 pass 里再改 projectionView/cameraPos。
		// 决策 254：平面反射的镜面水位跟随相机附近的池塘（周围没有池塘时留在海平面）。
		float mirrorLevel = settings.waterLevel;
		if (pondPassPtr != nullptr && settings.pondsEnabled && pondPlanarReflectionEnabled())
			mirrorLevel = pondPassPtr->selectMirrorLevel(glm::vec3(ubo.cameraPos), settings.waterLevel);
		if (reflectionPassPtr != nullptr)
			reflectionPassPtr->prepareFrame(ubo, scene->getCamera().getView(),
				unjitteredProjection, mirrorLevel);

		// B18 阶段 2：场景里第一个反射探头就是捕获源。捕获分 6 帧完成，
		// 期间平面反射让路（见 ReflectionPass::addToGraph 的早退分支）。
		if (reflectionPassPtr != nullptr && !reflectionPassPtr->hasProbeCapture() &&
			!reflectionPassPtr->isProbeCapturePending())
		{
			for (auto probeEntity : scene->getRegistry().view<scene::ReflectionProbeComponent>())
			{
				glm::vec3 probePosition(0.0f);
				if (auto* transform = scene->getRegistry().try_get<TransformComponent>(probeEntity))
					probePosition = transform->getTranslation();
				reflectionPassPtr->requestProbeCapture(probePosition);
				break;
			}
		}

		FrameInfo frameInfo{
			frameInFlight,
			renderer->getCurrentImageIndex(),
			renderer->getFrameNumber(),
			dt,
			commandBuffer,
			scene->getSettings(),
			scene->getTelemetry(),
			scene->getDisplayTelemetry(),
			scene->getRegistry(),
			scene->getVisibleEntities(),
			scene->getCamera().getProjection(),
			scene->getCamera().getView(),
			globalUboBuffers[frameInFlight],
			descriptorManager.get(),
			&scene->getCameraTransform(),
			&scene->getCameraController()
		};
		frameInfo.cameraFarPlane = scene->getCameraFarPlane();
		// 决策 254：本帧平面反射的镜面水位与是否生效（WaterPass / PondPass 据此判断能否采反射图）。
		frameInfo.planarReflectionLevel = reflectionPassPtr != nullptr
			? reflectionPassPtr->getMirrorLevel() : settings.waterLevel;
		frameInfo.planarReflectionActive = reflectionPassPtr != nullptr && reflectionPassPtr->isActive();

		// A4（决策 185）：后处理体积 —— 相机在盒内的软边权重把 bloom / 曝光 / 雾乘到本帧设置上。
		// 求值放 CPU（每帧一次）：这三项本来就是每帧一个标量，GPU 化只会多一次 UBO 与三个分支。
		if (tiny::cvar::Registry::instance().getFloat("r.fxvolume.enabled") > 0.5f)
		{
			std::vector<render::PostProcessVolumeParams> volumes;
			volumes.reserve(render::kMaxPostProcessVolumes);
			auto volumeView = frameInfo.registry.view<scene::PostProcessVolumeComponent,
			                                             WorldTransformComponent>();
			for (auto entity : volumeView)
			{
				if (volumes.size() >= render::kMaxPostProcessVolumes)
				{
					break;
				}
				const auto& volume = volumeView.get<scene::PostProcessVolumeComponent>(entity);
				if (!volume.enabled)
				{
					continue;
				}
				const glm::mat4 world =
					// 只用位移+旋转：权重在「米」空间算，size 缩放会把它变成归一化盒空间。
					volumeView.get<WorldTransformComponent>(entity).matrix * volume.placementMatrix();
				render::PostProcessVolumeParams params;
				params.worldToLocal = glm::inverse(world);
				params.halfExtents = volume.size * 0.5f;
				params.blendRadius = volume.blendRadius;
				params.bloomScale = volume.bloomScale;
				params.exposureScale = volume.exposureScale;
				params.fogScale = volume.fogScale;
				volumes.push_back(params);
			}
			const glm::vec3 volumeCameraPosition = glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);
const render::PostProcessVolumeBlend volumeBlend =
				render::blendVolumes(volumes, volumeCameraPosition);
			if (volumeBlend.activeCount > 0)
			{
				frameInfo.settings.bloomIntensity *= volumeBlend.bloomScale;
				frameInfo.settings.exposure *= volumeBlend.exposureScale;
				frameInfo.settings.fogDensity *= volumeBlend.fogScale;
			}
			if (tiny::cvar::Registry::instance().getFloat("r.fxvolume.debug") > 0.5f)
			{
				std::cout << "[FxVolume] blend | boxes=" << volumes.size()
					          << " active=" << volumeBlend.activeCount << " weight=" << volumeBlend.weight
					          << " bloom=" << volumeBlend.bloomScale << " exposure=" << volumeBlend.exposureScale
					          << " fog=" << volumeBlend.fogScale << std::endl;
			}
		}
		// 决策 139：抖动后的投影必须递给 meshlet 路径 —— 否则它的几何是整屏唯一不抖的，
		// 速度也恒为 0（静态相机下相邻两帧的未抖动 MVP 完全相同）。
		frameInfo.renderProjectionMatrix = renderProjection;

// F6-02：读回两帧前的亮度统计并推进曝光。必须在 endFrame 之前 ——
// Present 用的是本帧算出来的这个值。
// T-06：这些交接值不再挂到 FrameInfo 上，直接进图级黑板交给消费方。
//
// A25（决策 181）：曝光统一走「目标值 → 对数域平滑」两级。
//   auto 打开：目标 = 自动曝光值 × 场景 exposure（exposure 组件从此是偏移，不是覆盖）；
//   auto 关掉：目标 = 场景 exposure。
// 平滑器每帧只走掉一部分差距，所以运行时切预设不再一秒内跳两次；
// 首帧（未 seed）直接落到目标 —— 启动那一帧不从 1.0 爬升，金标逐像素不变。
const float autoExposureValue =
    (autoExposurePassPtr != nullptr && diagnosticsOptions.autoExposure)
        ? autoExposurePassPtr->update(frameInFlight, dt)
        : 1.0f;
float targetExposure =
    settings.exposure * autoExposureValue * tiny::cvar::Registry::instance().getFloat("r.exposure.bias");
if (!(targetExposure > 0.0f))
    targetExposure = 1.0f;
const bool exposureSmooth = tiny::cvar::Registry::instance().getBool("r.exposure.smooth");
if (!exposureSeeded || !exposureSmooth)
{
    smoothedExposure = targetExposure;
    exposureSeeded = true;
}
else
{
    smoothedExposure = AutoExposurePass::adaptExposure(
        smoothedExposure, targetExposure, dt,
        static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.exposure.speed")));
}
float exposureOverride = smoothedExposure;

// C1c：模拟插值权重由编辑器按播放态写入 Scene，这里每帧搬进帧数据。
const float renderAlpha = scene->renderInterpolationAlpha();
const uint64_t renderTick = scene->simulationTick();

// 编辑器选中项交给渲染侧（画包围盒用）
entt::entity selectedEntity = entt::null;
if (editorLayer)
selectedEntity = editorLayer->getState().selection.primary();

// W1：把配置存取交给 UI 层。用回调而不是让 ImGuiSystem 持有 FirstApp，
// 保持"UI 不依赖引擎总控"这条边界。
tiny::payload::ConfigCallbacks configCallbacks{};
configCallbacks.save = [this] { saveConfig(); };
configCallbacks.load = [this] { loadConfig(); };
if (editorLayer)
{
configCallbacks.isEditorMode = [this] { return editorLayer != nullptr; };
configCallbacks.buildEditorUI = [this, &frameInfo]
{
editorLayer->setFrameSlot(frameInfo.frameInFlightIndex);
editorLayer->drawUI();
};
}

// D-1(b)：所有 Pass 把自己的工作声明进渲染图，
// 屏障、布局转换、vkCmdBeginRendering 全部由渲染图负责。
// T-07：把第二段图形命令缓冲交给图；--no-async-split 时置空，退回单次提交。
renderGraph->setSecondaryGraphicsCommandBuffer(
	tiny::cvar::Registry::instance().getBool("r.render.noAsyncSplit")
		? VK_NULL_HANDLE
		: renderer->getSecondaryGraphicsCommandBuffer());
renderGraph->beginFrame(commandBuffer, renderer->getComputeCommandBuffer(), renderer->getCurrentFrameInFlightIndex(), renderer->getFrameNumber());
// T-06：beginFrame 刚清空黑板，这里挂本帧的交接载荷（生命周期一帧）。
{
auto& blackboard = renderGraph->getBlackboard();
blackboard.set(tiny::payload::ExposureOverride{ exposureOverride });
blackboard.set(tiny::payload::SelectionHighlight{ selectedEntity });
blackboard.set(tiny::payload::RenderInterpolation{ renderAlpha, renderTick });
blackboard.set(std::move(configCallbacks));
frameInfo.blackboard = &blackboard;
}

// D-2：ImGui 面板在"黑板填好之后、Pass 注册之前"生成绘制列表。
// 放在这个位置是为了让面板读到本帧载荷（曝光覆盖等），同时保持改动当帧生效。
// P8-3：视图扩展点 —— setupView（相机/视图已定、Pass 尚未注册）与 beginFrame。
// 目前 setupView 是只读通知：扩展改 ViewInfo 不会回写到相机，接多视图时再补回写路径。
{
	tiny::viewext::ViewInfo viewInfo{};
	viewInfo.view = frameInfo.viewMatrix;
	viewInfo.projection = frameInfo.projectionMatrix;
	viewInfo.extent = vulkanSwapchain->getSwapChainExtent();
	viewInfo.deltaSeconds = dt;
	viewInfo.frameNumber = renderer->getFrameNumber();
	viewExtensions.setupView(viewInfo);
	viewExtensions.beginFrame(*renderGraph, renderGraph->getBlackboard());
}

imguiSystem->prepareDrawData(frameInfo);
	renderPipeline.registerAll(*renderGraph, frameInfo, &viewExtensions);
		// 渲染完成 -> 把这张交换链图像转入 PRESENT_SRC_KHR 供 present
		renderGraph->presentTransition(renderResources->swapchainImages[frameInfo.swapchainImageIndex]);
		renderGraph->endFrame();
		viewExtensions.endFrame();   // P8-3：录制之后的收尾钩子

		// P1-4：目标帧读回一张图到 staging buffer（present 之前）。
		// 默认拍交换链（含 ImGui）；--screenshot-viewport 拍编辑器离屏视口（纯 3D）。
		if (screenshotCapture.isTargetFrame(renderer->getFrameNumber()))
		{
			if (diagnosticsOptions.screenshotViewport && editorLayer &&
				renderResources->editorViewportEnabled)
			{
				// 视口纹理在 UiCompositePass 里被声明为 read，此刻处于 SHADER_READ_ONLY_OPTIMAL。
				// 拷完必须转回同一布局：渲染图记录的布局必须与真实布局一致，
				// 否则下一帧它会用错误的 oldLayout 插屏障，验证层立刻报错。
				screenshotCapture.recordCopy(commandBuffer,
					renderGraph->getImage(renderResources->editorViewport[frameInFlight]),
					renderResources->editorViewportExtent,
					VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
					VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			}
			else
			{
				screenshotCapture.recordCopy(commandBuffer,
					vulkanSwapchain->getImage(frameInfo.swapchainImageIndex),
					vulkanSwapchain->getSwapChainExtent());
			}
		}

		const auto& crossQueue = renderGraph->getCrossQueueDependencies();
		// P1-1：收集本帧的 Tracy GPU zone（必须在命令缓冲结束前）。
		gpuProfiler.collect(commandBuffer);
renderer->endFrame(crossQueue.computeToGraphics, crossQueue.graphicsToCompute, renderGraph->usedSecondaryGraphics());

		// TM-16：热重载检查放在 endFrame 之后 —— 命令缓冲已提交，录制期结束；
		// poll 内部发现有变化才会 vkDeviceWaitIdle（没变化只是几十次 stat）。
		if (diagnosticsOptions.hotReload)
			tiny::hotreload::poll();

		if (editorLayer)
			editorLayer->endFrame();

		// This frame is fully submitted. It becomes the reprojection source for
		// the next frame's camera motion blur.
		// 存未抖动的 VP：下一帧的 TAA 重投影与相机运动模糊都以它为基准，
		// 抖动只能留在当帧的光栅化投影里。
		previousViewProjection = currentViewProjection;
		hasPreviousViewProjection = true;

		// P8-2：命令都提交完了，telemetry / framestats 的本帧计数才算齐。
		// B23: 发上一帧的完成统计（displayTelemetry），不是正在录制的 currentTelemetry。
    // 编辑器里 UI 先于本帧录制绘制，读 currentTelemetry 永远是 0；
    // 而 displayTelemetry 在 beginFrameTelemetry() 里已经被整帧写满。
    pushFrameStatsToRegistry(scene->getDisplayTelemetry(), dt, scene->entityCount());
		if (screenshotCapture.hasPendingCopy())
		{
			vkDeviceWaitIdle(vulkanDevice->getDevice());
			screenshotCapture.writePng(diagnosticsOptions.screenshotPath);
		}
	}
	else
	{
		// Acquire failed after update() already started an ImGui frame.
		imguiSystem->discardFrame();
	}
}

void FirstApp::update(float dt)
{
	TINY_ZONE_SCOPED("update");
	imguiSystem->newFrame();

	// 编辑器每帧的第一步：处理快捷键与播放状态。
	// 必须在 NewFrame 之后（ImGui 的按键状态此时才有效），
	// 且在 scene->update 之前（编辑器可能要改场景，改动应当当帧生效）。
	// 帧首统一应用视口尺寸变更。放在这里而不是 UI 构建期，是因为重建纹理
	// 需要 vkDeviceWaitIdle，而 UI 构建时命令缓冲已在录制。
	// 【为什么要防抖】拖拽窗口边缘时面板尺寸每帧都在变。每帧重建 = 每帧一次
	// vkDeviceWaitIdle + 两张全屏纹理重建，缩放会卡成幻灯片。
	// 判据是"尺寸连续 kViewportSettleFrames 帧没再变"，也就是用户松手了。
	++viewportDebounceClock;
	if (editorLayer && pendingEditorViewportExtent.width > 0)
	{
		const VkExtent2D current = renderResources->editorViewportExtent;
		const bool sizeDiffers = pendingEditorViewportExtent.width != current.width ||
			pendingEditorViewportExtent.height != current.height;
		const bool settled = (viewportDebounceClock - viewportRequestFrame) >= kViewportSettleFrames;
		if (sizeDiffers && settled)
			createEditorViewportTextures(pendingEditorViewportExtent);
	}

	// 决策 169：B1 线框档切档 / 面板「重建管线」按钮。
	// 多边形模式在建管线时就写死了，切档只能重建；这里在帧首、命令缓冲尚未录制时做，
	// 所以 vkDeviceWaitIdle 是安全的（UI 构建期调用会死锁）。
	{
		const bool wireframeNow =
			tiny::cvar::Registry::instance().getBool("r.render.wireframeView");
		if (pendingPipelineRebuild || wireframeNow != lastWireframePipelineMode)
		{
			lastWireframePipelineMode = wireframeNow;
			pendingPipelineRebuild = false;
			if (geometryPassPtr != nullptr)
			{
				vkDeviceWaitIdle(vulkanDevice->getDevice());
				geometryPassPtr->getGeometrySystem()->recreatePipelines();
				std::cout << "[Pipelines] rebuilt | wireframe=" << (wireframeNow ? 1 : 0) << "\n";
			}
		}
	}

	if (editorLayer)
		editorLayer->beginFrame(dt, false);

	// 纵横比必须用**视口**尺寸而不是窗口尺寸。
	// 用窗口尺寸会让画面在编辑器里横向拉伸（视口比窗口窄），
	// 而且取景范围与运行时模式不一致。
	float aspect = vulkanSwapchain->getSwapChainExtent().width /
		(float)vulkanSwapchain->getSwapChainExtent().height;
	if (editorLayer && renderResources->editorViewportExtent.width > 0)
	{
		aspect = renderResources->editorViewportExtent.width /
			(float)renderResources->editorViewportExtent.height;
	}
	// 相机输入门控：
//   * 编辑器模式下，只有鼠标位于 3D 视口内才允许相机响应键鼠；
//   * 正在输入文字（例如资产面板的过滤框）时一律屏蔽 ——
//     CameraController 直接读 GLFW，不知道 ImGui 正在吃键盘，
//     不屏蔽的话在过滤框里敲 "wasd" 相机会跟着跑。
bool allowCameraInput = true;
if (editorLayer)
{
const editor::EditorState& editorState = editorLayer->getState();
// 鼠标在视口内、或者已经按住右键/中键在看了 —— 后者很重要：
// 拖拽视角时鼠标可能移出视口矩形，只按 hover 判断会让视角"拖一半就停"。
const bool looking = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS ||
                     glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
allowCameraInput = (editorState.viewportHovered || looking) && !ImGui::GetIO().WantTextInput;
// 拖 gizmo 时也不能让相机跟着转
if (editorState.gizmo.isDragging())
allowCameraInput = false;
// B-07: Play 模式下键盘归角色控制器，编辑器相机保持不动。
if (editorState.playState != editor::PlayState::Editing)
allowCameraInput = false;
// 决策 260（修正三）：运行模式（F8）下相机归运行时 / 枪战接管，编辑器相机控制器完全停用。
// 否则玩家按住右键瞄准会被它当成"环视拖动"并捕获光标，松开右键时又把光标模式改回
// GLFW_CURSOR_NORMAL —— 这就是"按 F8 没有隐藏鼠标"的根因。
if (editorState.isRuntime())
allowCameraInput = false;
}

// F2-a：--streaming-fly。相机沿半径 220 的圆周前移，让流送中心跨越 chunk
// 边界，从而真的触发加载与卸载；不飞的话只会加载原地那一圈。
if (streamingFlyEnabled)
{
	// F2-c：直线巡航而不是绕圈。绕圈时相机到原点的距离始终等于半径，rebase
	// 之后下一帧又被拉回半径处，会每帧触发一次；直线巡航才能让局部坐标
	// 反复「走到阈值 -> 被 rebase 拉回原点附近」，原点也才真的在前进。
	streamingFlyTravel += static_cast<double>(streamingFlySpeed) * static_cast<double>(dt);
	const glm::dvec3 absolute(streamingFlyTravel, 0.0,
		std::sin(static_cast<float>(streamingFlyTravel) * 0.05f) * streamingFlyRadius * 0.08);
	const glm::dvec3 local = absolute - scene->getWorldOrigin();
	scene->getCameraTransform().setTranslation(glm::vec3(local.x, 14.0f, local.z));
	// forward = (sin(yaw), 0, cos(yaw))，朝 +X 前进即 yaw = pi/2。
	scene->getCameraTransform().setEuler(glm::vec3(0.0f, glm::half_pi<float>(), 0.0f));
}

scene->update(dt, window, aspect, allowCameraInput);
}
