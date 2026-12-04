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

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

FirstApp::FirstApp(const diag::Options& options)
{
	diagnosticsOptions = options;

	// TM-16：资产根必须最先解析 —— 配置、shader、纹理全都依赖它，
	// 而它只读 exe 路径与环境，不依赖窗口/Vulkan。幂等，重复调用无副作用。
	tiny::assetpath::initialize();

	// W1：配置必须在最前面读 —— 窗口标题就是配置里的一项，而窗口在
	// initWindow() 里创建，之后再改标题会让用户看到一次闪动。
	// 这里先读进一个局部对象，等 Scene 就绪后再整体搬过去。
	// 读失败（文件不存在/语法错）不是错误：EngineSettings 的默认值就是
	// 设计好的出厂预设，EngineConfig 会在控制台说明原因。
	EngineSettings loadedSettings;
	EngineConfig::load(loadedSettings);

	CameraState loadedCamera;                 // 同样的道理：相机位姿也要在
	const bool hasCamera = EngineConfig::load(loadedCamera);   // Scene 之后才能应用

	// D-6：先启动 CPU worker 池。它不依赖 Vulkan，后续场景加载/地形生成可以复用。
	jobSystem = std::make_unique<JobSystem>();

	initWindow(loadedSettings.windowTitle);
	vulkanDevice = std::make_unique<Device>(window, diagnosticsOptions);

// T-04 的前置尺子：显存采样需要 VMA 分配器，且必须在 device 销毁之前用完。
tiny::resourcestats::setAllocator(vulkanDevice->getVmaAllocator());

	// TM-16：热重载要知道设备句柄才能在重建前 vkDeviceWaitIdle；
	// 开关在这里定下来，之后每帧只看 diagnosticsOptions.hotReload 决定要不要 poll。
	tiny::hotreload::setDevice(vulkanDevice->getDevice());
	tiny::hotreload::setEnabled(diagnosticsOptions.hotReload);

	// 请求尺寸只是期望值。surface 可能因为标题栏/任务栏把它裁小，
	// 交换链创建时会采用 surface 的 currentExtent；渲染资源必须跟着实际尺寸走。
	VkExtent2D requestedExtent{ WIDTH, HEIGHT };
	vulkanSwapchain = std::make_unique<Swapchain>(*vulkanDevice, requestedExtent);
	const VkExtent2D renderExtent = vulkanSwapchain->getSwapChainExtent();
	currentRenderExtent = renderExtent;
	renderer = std::make_unique<Renderer>(*vulkanDevice, *vulkanSwapchain);
	// T-04b：两个开关必须成对——「同帧目标合成一张」只在 GPU 侧不再重叠两帧时成立。
	// P8-1 第二步：开关的单一来源是注册表（旧 --single-frame-targets / --no-single-frame-targets
	// 经别名表写入）。这里用「否定式」名字，未注册时 getBool 返回 false == 缺省行为。
	g_singleFrameTargets = !tiny::cvar::Registry::instance().getBool("r.render.noSingleFrameTargets");
	const bool serializeFrames = diagnosticsOptions.serializeFrames || (g_singleFrameTargets && !diagnosticsOptions.noSerializeFrames);
	renderer->setSerializeGraphicsFrames(serializeFrames);
// T-08：持久场景默认开；--no-gpu-scene-persist 时整条缓冲不建。
// 开关落在 SceneGpuBatch 上要等 Pass 建好之后，见下方 geometryPass 初始化处。
	tiny::statecache::setEnabled(!diagnosticsOptions.noPipelineCache);
    // T-07 第一步：没开 --stats-queue 就把时间戳关掉，默认零开销。
    if (!diagnosticsOptions.statsQueue) tiny::queuestats::shutdown();
	// 最小化必须放在交换链/渲染器创建之后：GLFW 在 iconify 后客户区变成 0x0，
	// 先最小化会让 G-Buffer 附件按 0x0 创建而失败。
	if (window != nullptr && diagnosticsOptions.windowMinimized)
	{
		glfwShowWindow(window);
		glfwIconifyWindow(window);
	}

	// P1-4：无头截图（编译期或运行期任一关闭时 init 直接返回，不创建任何资源）。
	screenshotCapture.init(vulkanDevice->getDevice(), vulkanDevice->getVmaAllocator(),
		vulkanSwapchain->getSwapChainImageFormat(), vulkanSwapchain->getSwapChainExtent(),
		diagnosticsOptions.screenshot);
	if (screenshotCapture.isEnabled() && diagnosticsOptions.screenshotFrame >= 0)
		screenshotCapture.setTargetFrame(static_cast<uint64_t>(diagnosticsOptions.screenshotFrame));
	else
		screenshotAutoTarget = screenshotCapture.isEnabled();

	// P1-2：RenderDoc 抓帧挂钩（编译期关闭或未注入时为空操作）。
	renderDoc.init(diagnosticsOptions.captureFrame > 0, diagnosticsOptions.captureFrame);

	// D-4：每个 frame slot 一套 G-Buffer。两帧同时在飞时共享一套会跨帧读写冲突。
	std::array<GBuffer*, kFramesInFlight> gBufferPtrs{};
	for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
	{
		gBuffers[frame] = std::make_unique<GBuffer>(*vulkanDevice, renderExtent);
		gBufferPtrs[frame] = gBuffers[frame].get();
	}

	// D-1(b)：渲染图必须在各 Pass 之前创建 —— Pass 的 init() 会往里注册资源
	renderGraph = std::make_unique<RenderGraph>(*vulkanDevice);
// T-04：默认关。--rt-pool 才启用（实测命中率约 25%，空闲图要占 250 MiB 以上）。
renderGraph->setRenderTargetPoolEnabled(diagnosticsOptions.renderTargetPool);

	// T-05：Pass 剔除。默认关（本引擎暂无「输出无人读」的 Pass）；--pass-cull 打开，
	// --no-pass-cull 覆盖它，--pass-cull-dry-run 只报不跳。三个开关见 r.render.passCull*（P8-1，决策 145）。
	renderGraph->setPassCullEnabled(tiny::cvar::Registry::instance().getBool("r.render.passCull"));
	renderGraph->setPassCullDryRun(tiny::cvar::Registry::instance().getBool("r.render.passCullDryRun"));

	// TM-10：准备阶段并行。先把作业系统注入，再按开关打开 —— 反过来的话第一帧
	// 会退化成串行（不影响正确性，但统计里会多一个异常值）。
	renderGraph->setJobSystem(jobSystem.get());
	renderGraph->setParallelPrepare(diagnosticsOptions.parallelPrepare);

	// P0-4：GPU 计时。编译期或运行期任一关闭时 init 直接返回，不创建任何资源。
	gpuTimer.init(vulkanDevice->getDevice(), vulkanDevice->getPhysicalDevice(),
		vulkanDevice->findPhysicalQueueFamilies().graphicsFamily.value(),
		kFramesInFlight,
		// P8-2：统计面板要显示逐 pass 毫秒数，它开着就等于要求 GPU 计时；
		// 关着时面板只显示计数器，并在面板里注明原因。
		diagnosticsOptions.gpuTiming ||
			tiny::cvar::Registry::instance().getBool("r.ui.statPanel"));
	// P8-3：调试用扩展（--viewext-trace）：把 6 个钩子的到达顺序打一遍，
	// 并在 BeforePresent 订阅里真的插一个空 Pass —— 用来证明「注册期插入」这条路径通。
	if (diagnosticsOptions.viewExtensionTrace)
	{
		class TraceExtension final : public tiny::viewext::IViewExtension
		{
		public:
			const char* name() const override { return "trace"; }
			int priority() const override { return -100; }
			void beginFrame(RenderGraph&, tiny::RenderGraphBlackboard&) override
			{
				if (frames == 0)
					std::cout << "[viewext] trace: beginFrame" << std::endl;
				++frames;
			}
			void prePass(RenderGraph&, const char* passName) override
			{
				if (frames == 1)
					std::cout << "[viewext] trace: prePass " << passName << std::endl;
			}
			void prePostProcess(RenderGraph&, tiny::RenderGraphBlackboard&) override
			{
				if (frames <= 2) std::cout << "[viewext] trace: prePostProcess (anchor TAA)" << std::endl;
			}
			void endFrame() override
			{
				if (frames == 1)
					std::cout << "[viewext] trace: endFrame" << std::endl;
			}
		private:
			uint64_t frames = 0;
		};

		viewExtensions.add(std::make_unique<TraceExtension>());
		viewExtensions.subscribePostProcess("trace", tiny::viewext::Stage::BeforePresent,
			[logged = false](RenderGraph& graph, tiny::RenderGraphBlackboard&) mutable
			{
				auto& probe = graph.addGraphicsPass("ExtProbe");
				probe.execute([](VkCommandBuffer) {});
				if (!logged)
				{
					logged = true;
					std::cout << "[viewext] trace: inserted ExtProbe before Present" << std::endl;
				}
			}, 10, "trace-probe");
	}

	renderGraph->setGpuTimer(&gpuTimer);
	// P8-3：Pass 观察者接到扩展注册表上（只读钩子；插入走 RenderPipeline::registerAll 的订阅）。
	renderGraph->setPassObserver([this](const char* passName, bool preRecording)
	{
		if (renderGraph == nullptr || passName == nullptr)
			return;
		if (preRecording)
			viewExtensions.prePass(*renderGraph, passName);
		else
			viewExtensions.postPass(*renderGraph, passName);
	});

	// P8-2：Pass 名自动成计时项 —— 计时器每收回一个 pass 就把名字交给注册表，
	// 新增 Pass 不需要任何额外登记代码。
	gpuTimer.setSampleSink([](const char* pass, double milliseconds)
	{
		std::string name = "gpu.";
		name += pass;
		tiny::stats::Registry::instance().observe(name.c_str(), "GPU Pass", "ms", milliseconds, tiny::stats::Kind::Timer);
	});

	// P1-1：Tracy GPU 上下文（每 pass zone）。编译期关闭时不创建任何资源。
	gpuProfiler.init(vulkanDevice->getPhysicalDevice(), vulkanDevice->getDevice(),
		vulkanDevice->getGraphicsQueue(), renderer->getCommandPool(), true);
	renderGraph->setGpuProfiler(&gpuProfiler);
	if (diagnosticsOptions.gpuTiming)
	{
		if (gpuTimer.isEnabled())
			std::cout << "[Diag] GPU timing enabled -> " << diagnosticsOptions.gpuTimingCsvPath
			          << " (queries=" << gpuTimer.queryPoolCount() << ")\n";
		else
			std::cout << "[Diag] --gpu-timing not active (not compiled in or device lacks timestamps)\n";
	}
	renderResources = std::make_unique<RenderResources>();
	// P8-3 第二步：胶片颗粒扩展。关闭时（r.ext.grain=0）它不插 Pass、Present 也不置换输入。
	if (vulkanDevice && renderGraph && renderResources)
	{
		auto grainExtension =
			std::make_unique<tiny::viewext::FilmGrainExtension>(*vulkanDevice, *renderGraph, *renderResources);
		grainExtension->init(viewExtensions);
		viewExtensions.add(std::move(grainExtension));
	}

	// 注意顺序：Scene::init 里要加载 glTF，而 glTF 材质需要立刻分配描述符槽位，
	// 所以 DescriptorManager 必须先于 Scene 创建并初始化。
	descriptorManager = std::make_unique<DescriptorManager>();
	// V-04：材质槽位按实体持有，体素半径 12（625 块）就会超过旧的 256 上限。
	// 材质数组是 bindless 的 4 个纹理数组，容量翻到 1024 只多 3k 个描述符，
	// 远低于常见设备的 sampled-image 上限，换来的是一整块 625 chunk 世界能建起来。
	descriptorManager->init(*vulkanDevice, 1024);
	descriptorManager->setFrameTimelineCallbacks(
		[this] { return renderer->getCompletedGraphicsFrame(); },
		[this](uint64_t frame) { renderer->waitForGraphicsFrame(frame); },
		[this] { return renderer->getLastSubmittedGraphicsFrame(); });

	scene = std::make_unique<Scene>();
	// 编辑器模式默认不加载 Sponza（见 Scene::init）。--empty-scene 对运行时构建仍有效。
const bool loadDefaultScene = !diagnosticsOptions.emptyScene && !diagnosticsOptions.editorMode &&
	diagnosticsOptions.scenePath.empty();
scene->init(*vulkanDevice, renderer->getCommandPool(), *descriptorManager,
		loadDefaultScene, jobSystem.get());
	scene->getCameraController().registerCallbacks(window);

	// --scene：用场景文件替换默认内容。放在 init 之后、配置应用之前，
	// 这样场景里的相机 / 设置仍会被 main 传进来的配置与 --camera 覆盖。
	if (!diagnosticsOptions.scenePath.empty())
	{
		scene::SceneDescription description;
		std::string sceneError;
		if (!editor::SceneSerializer::loadFromFile(diagnosticsOptions.scenePath, description, sceneError))
		{
			std::cerr << "[Scene] --scene 解析失败：" << sceneError << "\n";
			// 显式给了 --scene 就必须真的载入：静默回退到默认场景会让测量/截图量到别的东西。
			throw std::runtime_error("[Scene] --scene 解析失败：" + sceneError);
		}
		else if (!scene->buildFromDescription(description, sceneError))
		{
			std::cerr << "[Scene] --scene 构建失败：" << sceneError << "\n";
			throw std::runtime_error("[Scene] --scene 构建失败：" + sceneError);
		}
		else
		{
			std::cout << "[Scene] 已载入场景文件 " << diagnosticsOptions.scenePath
				<< "（" << description.entities.size() << " 个实体）\n";
		}
	}

	// W1：把配置应用到场景。顺序很重要 —— Scene::init 里会摆好默认相机位姿，
	// 配置只能在那之后再覆盖，否则会被 init 的默认值抹掉。
	scene->getSettings() = loadedSettings;
	// 场景级组件（阴影 / Bloom / 雾…）是渲染设置的场景内副本；
	// 配置只在 Scene 构造后到这里才可用，所以要在这里重建一次。
	scene->resetSceneComponentsFromSettings();
	// B-03: --terrain-test enables the GPU-vs-CPU selection parity mirror.
	scene->getSettings().terrainGpuSelectionSelfTest = diagnosticsOptions.terrainTest;
	if (hasCamera)
	{
		scene->getCameraTransform().setTranslation(loadedCamera.position);
		scene->getCameraTransform().setEuler(loadedCamera.rotation);
		std::cout << "[Config] 已应用相机位姿 ("
			<< loadedCamera.position.x << ", " << loadedCamera.position.y << ", " << loadedCamera.position.z << ")\n";
	}

// --camera：基准场景与截图金标要一个与"上次会话存下的相机"无关的固定视角。
if (diagnosticsOptions.hasCameraOverride)
{
scene->getCameraTransform().setTranslation(glm::vec3(diagnosticsOptions.cameraPosition[0],
diagnosticsOptions.cameraPosition[1], diagnosticsOptions.cameraPosition[2]));
scene->getCameraTransform().setEuler(glm::vec3(diagnosticsOptions.cameraPitch,
diagnosticsOptions.cameraYaw, 0.0f));
std::cout << "[Config] 相机位姿由 --camera 覆盖 ("
<< diagnosticsOptions.cameraPosition[0] << ", " << diagnosticsOptions.cameraPosition[1] << ", "
<< diagnosticsOptions.cameraPosition[2] << ")\n";
}
	// --terrain-test: persistent end-to-end terrain for render/screenshot runs.
	// Placement mirrors the editor rule: centre in front of the camera, flattened
	// to Y=0 so TerrainConfig::baseHeight remains the visible ground elevation.
	if (diagnosticsOptions.terrainTest)
	{
		std::string gpuTerrainError;
		if (!scene->selfTestTerrainCompute(gpuTerrainError))
			throw std::runtime_error("--terrain-test GPU compute self-test failed: " + gpuTerrainError);

		terrain::TerrainConfig terrainConfig;
		// B-02: render/screenshot regression uses stitched LOD boundaries with
		// skirts disabled. User-created terrain keeps skirts as a fallback.
		terrainConfig.skirtsEnabled = false;
		const TransformComponent& cameraTransform = scene->getCameraTransform();
		glm::vec3 forward(std::sin(cameraTransform.getEuler().y), 0.0f,
			std::cos(cameraTransform.getEuler().y));
		if (glm::dot(forward, forward) < 1e-8f)
			forward = glm::vec3(0.0f, 0.0f, 1.0f);
		else
			forward = glm::normalize(forward);

		const float distance = terrainConfig.sizeZ * 0.5f + 10.0f;
		const glm::vec3 spawnPosition(
			cameraTransform.getTranslation().x + forward.x * distance,
			0.0f,
			cameraTransform.getTranslation().z + forward.z * distance);

		const entt::entity terrainEntity = scene->createTerrainEntity(
			terrainConfig, "Terrain", spawnPosition);
		if (terrainEntity == entt::null)
			throw std::runtime_error("--terrain-test failed to create terrain");

		const auto* terrain = scene->getRegistry().try_get<TerrainComponent>(terrainEntity);
		const auto* terrainMesh = scene->getRegistry().try_get<MeshComponent>(terrainEntity);
		const size_t initialChunks = static_cast<size_t>(terrainConfig.chunkGridX) *
			static_cast<size_t>(terrainConfig.chunkGridZ);
		const size_t initialSubMeshes = (terrainMesh && terrainMesh->model)
			? terrainMesh->model->getSubMeshes().size() : 0u;
		std::cout << "[Terrain] demo entity created"
			<< " | " << terrainConfig.resolutionX << "x" << terrainConfig.resolutionZ
			<< " vertices=" << (terrain ? terrain->vertexCount : 0u)
			<< " indices=" << (terrain ? terrain->indexCount : 0u)
			<< " chunks=" << initialChunks
			<< " lods=" << terrainConfig.lodLevelCount
			<< " submeshes=" << initialSubMeshes
			<< " pos=(" << spawnPosition.x << ", " << spawnPosition.y << ", " << spawnPosition.z << ")\n";

		// Stage 7 regression: submit the same terrain through JobSystem, wait for
		// the main-thread upload, and verify revision/stats before screenshots.
		bool asyncCallback = false;
		bool asyncSuccess = false;
		if (!scene->requestRegenerateTerrain(
				terrainEntity,
				[&asyncCallback, &asyncSuccess](bool success, const std::string&)
				{
					asyncCallback = true;
					asyncSuccess = success;
				}))
		{
			throw std::runtime_error("--terrain-test failed to submit async generation");
		}
		scene->waitForTerrainGeneration();
		const auto* asyncTerrain = scene->getRegistry().try_get<TerrainComponent>(terrainEntity);
		if (!asyncCallback || !asyncSuccess || !asyncTerrain ||
			asyncTerrain->generating || asyncTerrain->revision < 2u)
		{
			throw std::runtime_error("--terrain-test async generation did not complete");
		}
		const auto* asyncMesh = scene->getRegistry().try_get<MeshComponent>(terrainEntity);
		const size_t asyncChunks = static_cast<size_t>(asyncTerrain->config.chunkGridX) *
			static_cast<size_t>(asyncTerrain->config.chunkGridZ);
		const size_t asyncSubMeshes = (asyncMesh && asyncMesh->model)
			? asyncMesh->model->getSubMeshes().size() : 0u;
		std::cout << "[Terrain] async generation PASS | revision="
			<< asyncTerrain->revision << " | " << asyncTerrain->vertexCount
			<< " vertices, " << asyncTerrain->indexCount << " indices, "
			<< asyncChunks << " chunks, " << asyncSubMeshes << " LOD submeshes\n";

		// P0 回归：CPU 网格构建还在 worker 上跑时销毁实体，任务必须先退役再释放。
		// 关掉 GPU 高度场，让 requestRegenerateTerrain() 同步提交 CPU job —— 这样
		// 紧接着的 destroyEntity() 一定落在 worker 仍在写任务字段的窗口里（旧实现
		// 在这里直接 erase shared_ptr，属于 use-after-free）。
		{
			terrain::TerrainConfig retireConfig;
			retireConfig.seed = 6060u;
			retireConfig.resolutionX = 129u;
			retireConfig.resolutionZ = 129u;
			retireConfig.sizeX = 64.0f;
			retireConfig.sizeZ = 64.0f;
			retireConfig.chunkGridX = 2u;   // >1 -> CPU mesh builder
			retireConfig.chunkGridZ = 2u;
			retireConfig.lodLevelCount = 1u;
			retireConfig.skirtsEnabled = false;

			const entt::entity retireEntity = scene->createTerrainEntity(
				retireConfig, "TerrainRetireProbe",
				spawnPosition + glm::vec3(0.0f, 0.0f, -terrainConfig.sizeZ * 4.0f));
			if (retireEntity == entt::null)
				throw std::runtime_error("--terrain-test retirement probe: create failed");

			scene->setTerrainGpuHeightEnabled(false);
			const bool retireSubmitted = scene->requestRegenerateTerrain(
				retireEntity, [](bool, const std::string&) {});
			scene->setTerrainGpuHeightEnabled(true);
			if (!retireSubmitted)
				throw std::runtime_error("--terrain-test retirement probe: submit failed");

			scene->destroyEntity(retireEntity);
			const std::size_t retireTracked = scene->getPendingTerrainBuildCount() +
				scene->getRetiringTerrainBuildCount();
			scene->waitForTerrainGeneration();
			if (retireTracked == 0u || scene->hasPendingTerrainGeneration())
				throw std::runtime_error("--terrain-test retirement probe: task not retired cleanly");

			std::cout << "[Terrain] build task retirement PASS | cpuBuildInFlight=1 tracked="
				<< retireTracked << " drained=1\n";
		}

		// B-05: a 257x257 single-chunk rebuild should spend only submit/poll
		// time on the update thread; GPU mesh assembly stays asynchronous.
		// createTerrainEntity is intentionally synchronous and provides the
		// before/after frame-spike baseline.
		terrain::TerrainConfig b05Config;
		b05Config.seed = 5150u;
		b05Config.resolutionX = 257u;
		b05Config.resolutionZ = 257u;
		b05Config.sizeX = 100.0f;
		b05Config.sizeZ = 100.0f;
		b05Config.heightScale = 18.0f;
		b05Config.chunkGridX = 1u;
		b05Config.chunkGridZ = 1u;
		b05Config.lodLevelCount = 3u;
		b05Config.skirtsEnabled = false;
		b05Config.localColorRange = false;

		const glm::vec3 b05Position = spawnPosition +
			glm::vec3(0.0f, 0.0f, -terrainConfig.sizeZ * 1.5f);
		const auto b05SyncStart = std::chrono::steady_clock::now();
		const entt::entity b05Entity = scene->createTerrainEntity(
			b05Config, "TerrainB05AsyncUpload", b05Position);
		const double b05SyncBaselineMs = std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - b05SyncStart).count();
		const auto* b05Initial = b05Entity != entt::null
			? scene->getRegistry().try_get<TerrainComponent>(b05Entity) : nullptr;
		if (!b05Initial || !b05Initial->meshGeneratedOnGpu ||
			b05Initial->config.chunkGridX != 1u ||
			b05Initial->config.chunkGridZ != 1u)
		{
			throw std::runtime_error(
				"--terrain-test B-05 baseline did not use the single-chunk GPU mesh path");
		}

		const TerrainGpuMeshBuilder::Stats b05StatsBefore = scene->getTerrainGpuMeshStats();
		scene->resetTerrainPollStats();
		bool b05Callback = false;
		bool b05Success = false;
		if (!scene->requestRegenerateTerrain(
				b05Entity,
				[&b05Callback, &b05Success](bool success, const std::string&)
				{
					b05Callback = true;
					b05Success = success;
				}))
		{
			throw std::runtime_error("--terrain-test failed to submit B-05 async rebuild");
		}
		scene->waitForTerrainGeneration();
		const auto* b05After = scene->getRegistry().try_get<TerrainComponent>(b05Entity);
		const TerrainGpuMeshBuilder::Stats b05StatsAfter = scene->getTerrainGpuMeshStats();
		const uint64_t b05MeshSubmits = b05StatsAfter.submitted - b05StatsBefore.submitted;
		const double b05MaxPollMs = scene->getMaxTerrainPollMs();
		if (!b05Callback || !b05Success || !b05After || b05After->generating ||
			b05After->revision < 2u || !b05After->meshGeneratedOnGpu ||
			b05After->generationBackend.find("GPU mesh") == std::string::npos ||
			b05MeshSubmits == 0u)
		{
			throw std::runtime_error(
				"--terrain-test B-05 async GPU rebuild did not complete on the GPU path");
		}
		if (b05MaxPollMs >= b05SyncBaselineMs)
		{
			throw std::runtime_error(
				"--terrain-test B-05 async poll exceeded the synchronous baseline");
		}
		const double b05SpikeRatio = b05MaxPollMs > 1e-6
			? b05SyncBaselineMs / b05MaxPollMs : 0.0;
		std::cout << "[Terrain] async GPU upload PASS"
			<< " | resolution=" << b05Config.resolutionX << "x" << b05Config.resolutionZ
			<< " chunks=1"
			<< " syncBaseline=" << b05SyncBaselineMs << "ms"
			<< " asyncMaxPoll=" << b05MaxPollMs << "ms"
			<< " maxSubmit=" << b05StatsAfter.maxSubmitMs << "ms"
			<< " generation=" << b05After->lastGenerationMs << "ms"
			<< " spikeRatio=" << b05SpikeRatio
			<< " revision=" << b05After->revision
			<< " gpuMesh=1\n";

		scene->destroyEntity(b05Entity);

		// B-01 smoke test: independent chunk entities stream around the camera,
		// own separate Models, unload cleanly, and sample one continuous field.
		terrain::TerrainConfig streamingConfig;
		streamingConfig.seed = 9001u;
		streamingConfig.resolutionX = 17u;
		streamingConfig.resolutionZ = 17u;
		streamingConfig.sizeX = 16.0f;
		streamingConfig.sizeZ = 16.0f;
		streamingConfig.heightScale = 3.0f;
		streamingConfig.lodLevelCount = 2u;
streamingConfig.skirtsEnabled = false;
		streamingConfig.localColorRange = false;
		const entt::entity streamingManager = scene->createStreamingTerrain(
			streamingConfig, 1, 3, "TerrainStreamingSmoke");
		if (streamingManager == entt::null)
			throw std::runtime_error("--terrain-test streaming manager creation failed");

		const auto loadedStreamingChunks = [&]()
		{
			size_t loaded = 0;
			for (auto [entity, chunk, terrain, mesh] :
				scene->getRegistry().view<TerrainChunkComponent, TerrainComponent, MeshComponent>().each())
			{
				(void)entity;
				(void)chunk;
				if (terrain.generated && !terrain.generating && mesh.model &&
					terrain.cpuHeightField && terrain.cpuHeightField->generatedOnGpu)
					++loaded;
			}
			return loaded;
		};

		for (uint32_t frame = 0; frame < 20 && loadedStreamingChunks() < 9u; ++frame)
		{
			scene->refreshStreamingTerrain();
			scene->waitForTerrainGeneration();
		}
		if (scene->getStreamingTerrainChunkCount() != 9u ||
			loadedStreamingChunks() != 9u)
			throw std::runtime_error("--terrain-test streaming chunk set did not settle");

		std::unordered_set<const Model*> streamingModels;
		for (auto [entity, chunk, terrain, mesh] :
			scene->getRegistry().view<TerrainChunkComponent, TerrainComponent, MeshComponent>().each())
		{
			(void)entity;
			(void)chunk;
			(void)terrain;
			streamingModels.insert(mesh.model.get());
		}
		if (streamingModels.size() != 9u)
			throw std::runtime_error("--terrain-test streaming chunks are not independent Models");

		scene->refreshTransformsAndVisibility();
		const glm::vec3 streamingFocus = scene->getCameraTransform().getTranslation();
		const int32_t centerChunkX =
			static_cast<int32_t>(std::floor(streamingFocus.x / streamingConfig.sizeX));
		const int32_t centerChunkZ =
			static_cast<int32_t>(std::floor(streamingFocus.z / streamingConfig.sizeZ));
		std::vector<entt::entity> regionChunks;
		scene->queryTerrainChunksInRegionRange(
			centerChunkX - 2, centerChunkZ - 2,
			centerChunkX + 2, centerChunkZ + 2, regionChunks);
		if (regionChunks.size() != 9u)
			throw std::runtime_error("--terrain-test region query did not return 9 streamed chunks");
		for (entt::entity chunkEntity : regionChunks)
		{
			const auto* chunk = scene->getRegistry().try_get<TerrainChunkComponent>(chunkEntity);
			if (!chunk || chunk->world != streamingManager)
				throw std::runtime_error("--terrain-test region query returned a non-chunk entity");
		}
		std::cout << "[Terrain] spatial region query PASS | chunks=9 regions=5x5\n";

		// B-07: a small brush at the centre of one streamed chunk must rebuild
		// only that chunk; untouched chunks keep their revision and Model.
		struct ChunkSnapshot
		{
			entt::entity entity = entt::null;
			uint64_t revision = 0;
			const Model* model = nullptr;
		};
		std::vector<ChunkSnapshot> chunkSnapshots;
		for (auto [entity, chunk, terrain, mesh] :
			scene->getRegistry().view<TerrainChunkComponent, TerrainComponent, MeshComponent>().each())
		{
			(void)chunk;
			chunkSnapshots.push_back({ entity, terrain.revision, mesh.model.get() });
		}

		// B-07: pick a stream point where the brush is provably alone. The demo
		// 257x257 terrain sits in front of the camera and the camera pose saved in
		// config/engine.json shifts the 3x3 stream centre, so isolation is measured
		// instead of assumed from the chunk row: the ground query must resolve to
		// the chunk itself and no other terrain bounds may come within brush reach.
		const float kBrushRadius = 2.5f;
		const float kSampleFractions[] = { 0.0f, 0.45f, -0.45f, 0.25f, -0.25f };
		const auto brushAvoidsOtherTerrain = [&](entt::entity target, float worldX,
			float worldZ)
		{
			for (auto [entity, terrain, bounds] :
				scene->getRegistry().view<TerrainComponent, WorldBoundsComponent>().each())
			{
				(void)terrain;
				if (entity == target || !bounds.world.valid)
					continue;
				const auto& box = bounds.world;
				if (worldX + kBrushRadius >= box.min.x &&
					worldX - kBrushRadius <= box.max.x &&
					worldZ + kBrushRadius >= box.min.z &&
					worldZ - kBrushRadius <= box.max.z)
					return false;
			}
			return true;
		};
		entt::entity sculptChunk = entt::null;
		float sculptX = 0.0f;
		float sculptZ = 0.0f;
		float sculptGround = 0.0f;
		for (int32_t pass = 0; pass < 2 && sculptChunk == entt::null; ++pass)
		{
			for (const ChunkSnapshot& snapshot : chunkSnapshots)
			{
				const auto* chunk =
					scene->getRegistry().try_get<TerrainChunkComponent>(snapshot.entity);
				const auto* terrain =
					scene->getRegistry().try_get<TerrainComponent>(snapshot.entity);
				const auto* transform =
					scene->getRegistry().try_get<TransformComponent>(snapshot.entity);
				if (!chunk || !terrain || !transform || !terrain->cpuHeightField)
					continue;
				if (pass == 0 && chunk->chunkZ != centerChunkZ - 1)
					continue;
				const terrain::HeightField& field = *terrain->cpuHeightField;
				const glm::vec3 center = transform->getTranslation();
				for (float fractionZ : kSampleFractions)
				{
					for (float fractionX : kSampleFractions)
					{
						const float sampleX = center.x + field.sizeX * 0.5f * fractionX;
						const float sampleZ = center.z + field.sizeZ * 0.5f * fractionZ;
						float ground = 0.0f;
						entt::entity groundOwner = entt::null;
						if (!scene->sampleTerrainGroundHeightWorld(
							sampleX, sampleZ, ground, &groundOwner) ||
							groundOwner != snapshot.entity)
							continue;
						if (!brushAvoidsOtherTerrain(snapshot.entity, sampleX, sampleZ))
							continue;
						sculptChunk = snapshot.entity;
						sculptX = sampleX;
						sculptZ = sampleZ;
						sculptGround = ground;
						break;
					}
					if (sculptChunk != entt::null)
						break;
				}
				if (sculptChunk != entt::null)
					break;
			}
		}
		if (sculptChunk == entt::null)
			throw std::runtime_error("--terrain-test B-07 could not find an isolated streamed chunk");
		entt::entity groundEntity = entt::null;
		float queriedGround = 0.0f;
		if (!scene->sampleTerrainGroundHeightWorld(sculptX, sculptZ, queriedGround,
			&groundEntity) || groundEntity != sculptChunk)
			throw std::runtime_error("--terrain-test B-07 sculpt ground query failed");
		sculptGround = queriedGround;

		terrain::TerrainBrushSettings brush;
		brush.center = glm::vec3(sculptX, sculptGround, sculptZ);
		brush.radius = kBrushRadius;
		brush.strength = 0.45f;
		brush.mode = terrain::TerrainBrushMode::Raise;
		Scene::TerrainSculptResult sculptResult;
		std::string sculptError;
		if (!scene->sculptTerrain(brush, sculptResult, sculptError))
			throw std::runtime_error("--terrain-test B-07 sculpt failed: " + sculptError);
		if (sculptResult.rebuiltEntities != 1u || sculptResult.rebuilt.size() != 1u ||
			sculptResult.rebuilt[0] != sculptChunk || sculptResult.modifiedVertices == 0u)
			throw std::runtime_error("--terrain-test B-07 sculpt rebuilt an unexpected chunk set");

		for (const ChunkSnapshot& snapshot : chunkSnapshots)
		{
			const auto* terrain = scene->getRegistry().try_get<TerrainComponent>(snapshot.entity);
			const auto* mesh = scene->getRegistry().try_get<MeshComponent>(snapshot.entity);
			if (!terrain || !mesh || !mesh->model)
				throw std::runtime_error("--terrain-test B-07 sculpt lost a streamed chunk");
			if (snapshot.entity == sculptChunk)
			{
				if (terrain->revision != snapshot.revision + 1u ||
					mesh->model.get() == snapshot.model)
					throw std::runtime_error("--terrain-test B-07 sculpt did not replace the target chunk");
			}
			else if (terrain->revision != snapshot.revision ||
					 mesh->model.get() != snapshot.model)
			{
				throw std::runtime_error("--terrain-test B-07 sculpt rebuilt an untouched chunk");
			}
		}
		std::cout << "[Terrain] sculpt PASS | chunks=9 rebuilt=1 vertices="
			<< sculptResult.modifiedVertices << " radius=2.5 mode=Raise\n";

		// B-07: kinematic controller falls to the sculpted ground, walks across
		// the hill in both directions, and lands after a jump without oscillating.
		float characterGround = 0.0f;
		if (!scene->sampleTerrainGroundHeightWorld(sculptX, sculptZ, characterGround, nullptr))
			throw std::runtime_error("--terrain-test B-07 character ground query failed");
		const entt::entity character = scene->createCharacterEntity(
			"TerrainB07Character", glm::vec3(sculptX, characterGround + 3.0f, sculptZ));
		if (character == entt::null)
			throw std::runtime_error("--terrain-test B-07 character creation failed");

		CharacterMoveResult characterMove;
		float maxGroundedError = 0.0f;
		uint32_t groundedFrames = 0u;
		for (uint32_t frame = 0; frame < 180u; ++frame)
		{
			if (!scene->updateCharacterController(character, glm::vec3(0.0f), false,
												  1.0f / 60.0f, characterMove))
				throw std::runtime_error("--terrain-test B-07 character update failed");
			float ground = 0.0f;
			if (scene->sampleTerrainGroundHeightWorld(characterMove.position.x,
													  characterMove.position.z,
													  ground, nullptr))
			{
				if (characterMove.grounded)
				{
					++groundedFrames;
					maxGroundedError = std::max(maxGroundedError,
						std::abs(characterMove.position.y - ground));
				}
			}
		}
		if (!characterMove.grounded || groundedFrames < 120u || maxGroundedError > 0.08f)
			throw std::runtime_error("--terrain-test B-07 character did not settle on the ground");

		const float walkStartX = characterMove.position.x;
		float walkMaxX = walkStartX;
		for (uint32_t frame = 0; frame < 60u; ++frame)
		{
			if (!scene->updateCharacterController(character, glm::vec3(1.0f, 0.0f, 0.0f),
												  false, 1.0f / 60.0f, characterMove))
				throw std::runtime_error("--terrain-test B-07 character walk failed");
			walkMaxX = std::max(walkMaxX, characterMove.position.x);
			float ground = 0.0f;
			if (characterMove.grounded &&
				scene->sampleTerrainGroundHeightWorld(characterMove.position.x,
													  characterMove.position.z,
													  ground, nullptr))
				maxGroundedError = std::max(maxGroundedError,
					std::abs(characterMove.position.y - ground));
		}
		for (uint32_t frame = 0; frame < 60u; ++frame)
		{
			if (!scene->updateCharacterController(character, glm::vec3(-1.0f, 0.0f, 0.0f),
												  false, 1.0f / 60.0f, characterMove))
				throw std::runtime_error("--terrain-test B-07 character walk failed");
			float ground = 0.0f;
			if (characterMove.grounded &&
				scene->sampleTerrainGroundHeightWorld(characterMove.position.x,
													  characterMove.position.z,
													  ground, nullptr))
				maxGroundedError = std::max(maxGroundedError,
					std::abs(characterMove.position.y - ground));
		}
		if (walkMaxX - walkStartX < 1.0f ||
			maxGroundedError > 0.12f)
			throw std::runtime_error("--terrain-test B-07 character traversal was unstable");
		float jumpGround = 0.0f;
		scene->sampleTerrainGroundHeightWorld(characterMove.position.x,
											  characterMove.position.z,
											  jumpGround, nullptr);
		float peakY = characterMove.position.y;
		if (!scene->updateCharacterController(character, glm::vec3(0.0f), true,
											  1.0f / 60.0f, characterMove))
			throw std::runtime_error("--terrain-test B-07 character jump failed");
		for (uint32_t frame = 0; frame < 150u; ++frame)
		{
			if (!scene->updateCharacterController(character, glm::vec3(0.0f), false,
												  1.0f / 60.0f, characterMove))
				throw std::runtime_error("--terrain-test B-07 character jump failed");
			peakY = std::max(peakY, characterMove.position.y);
		}
		if (!characterMove.grounded || peakY < jumpGround + 0.4f)
			throw std::runtime_error("--terrain-test B-07 character jump did not land");
		std::cout << "[Terrain] character controller PASS | grounded=1"
			<< " maxGroundError=" << maxGroundedError
			<< " jumpHeight=" << (peakY - jumpGround)
			<< " walkDistance=" << (walkMaxX - walkStartX) << std::endl;

		bool characterSerialized = false;
		for (const scene::EntityDescription& described : scene->captureDescription().entities)
		{
			if (!described.isCharacter)
				continue;
			characterSerialized =
				std::abs(described.characterRadius - 0.35f) < 1e-5f &&
				std::abs(described.characterHeight - 1.8f) < 1e-5f &&
				std::abs(described.characterMoveSpeed - 6.0f) < 1e-5f;
			break;
		}
		if (!characterSerialized)
			throw std::runtime_error("--terrain-test B-07 character capture failed");
		std::cout << "[Terrain] character serialization PASS | captured=1" << std::endl;

		scene->destroyEntity(character);

		// B-08: exercise the bounded material library with one real external
		// 16-PNG set and three procedural fallbacks. The set index is part of
		// TerrainConfig, so it must survive scene description capture.
		const std::filesystem::path materialDir =
			std::filesystem::path(".tmp") / "b08_material_set1";
		std::filesystem::remove_all(materialDir);
		std::filesystem::create_directories(materialDir);
		const char* mapNames[] = { "albedo", "normal", "height", "roughness" };
		const char* layerNames[] = { "sand", "grass", "rock", "snow" };
		std::array<std::array<unsigned char, 64>, 4> mapPixels{};
		for (uint32_t layer = 0; layer < 4; ++layer)
		{
			for (uint32_t pixel = 0; pixel < 16; ++pixel)
			{
				const uint32_t i = pixel * 4u;
				mapPixels[0][i + 0u] = static_cast<unsigned char>(64u + layer * 40u);
				mapPixels[0][i + 1u] = static_cast<unsigned char>(160u + layer * 12u);
				mapPixels[0][i + 2u] = static_cast<unsigned char>(96u + layer * 8u);
				mapPixels[0][i + 3u] = 255u;

				mapPixels[1][i + 0u] = 128u;
				mapPixels[1][i + 1u] = 128u;
				mapPixels[1][i + 2u] = 255u;
				mapPixels[1][i + 3u] = 255u;

				mapPixels[2][i + 0u] = static_cast<unsigned char>(80u + layer * 20u);
				mapPixels[2][i + 1u] = 128u;
				mapPixels[2][i + 2u] = 0u;
				mapPixels[2][i + 3u] = 255u;

				mapPixels[3][i + 0u] = 220u;
				mapPixels[3][i + 1u] = 220u;
				mapPixels[3][i + 2u] = 220u;
				mapPixels[3][i + 3u] = 255u;
			}
		}
		for (uint32_t mapIndex = 0; mapIndex < 4; ++mapIndex)
		{
			for (uint32_t layer = 0; layer < 4; ++layer)
			{
				const std::string filename = std::string(mapNames[mapIndex]) + "_" +
					layerNames[layer] + ".png";
				const std::string path = (materialDir / filename).string();
				if (stbi_write_png(path.c_str(), 4, 4, 4,
					mapPixels[mapIndex].data(), 4 * 4) == 0)
					throw std::runtime_error("--terrain-test B-08 could not write external PNG");
			}
		}

		std::string materialError;
		if (!scene->ensureTerrainMaterialSetFromDirectory(1, materialDir.string(), materialError))
			throw std::runtime_error("--terrain-test B-08 external material set failed: " + materialError);
		for (uint32_t materialSet = 2; materialSet < 4; ++materialSet)
		{
			if (!scene->ensureTerrainMaterialSet(materialSet, materialError))
				throw std::runtime_error("--terrain-test B-08 material set failed: " + materialError);
		}
		const TerrainMaterial::Stats materialStats = scene->getTerrainMaterialStats();
		if (materialStats.residentSets != 4u || materialStats.maxSets != 4u ||
			materialStats.externalSets != 1u || materialStats.proceduralSets != 3u)
			throw std::runtime_error("--terrain-test B-08 material set residency was unexpected");
		if (scene->ensureTerrainMaterialSet(4, materialError))
			throw std::runtime_error("--terrain-test B-08 accepted an out-of-range material set");

		terrain::TerrainConfig materialConfig;
		materialConfig.resolutionX = 33u;
		materialConfig.resolutionZ = 33u;
		materialConfig.sizeX = 24.0f;
		materialConfig.sizeZ = 24.0f;
		materialConfig.chunkGridX = 1u;
		materialConfig.chunkGridZ = 1u;
		materialConfig.lodLevelCount = 1u;
		materialConfig.skirtsEnabled = false;
		materialConfig.localColorRange = false;
		materialConfig.materialSetIndex = 1u;
		const entt::entity materialTerrain = scene->createTerrainEntity(
			materialConfig, "B08 Material Terrain", glm::vec3(0.0f, 0.0f, -80.0f));
		if (materialTerrain == entt::null)
			throw std::runtime_error("--terrain-test B-08 material terrain creation failed");
		const auto* materialTerrainComponent =
			scene->getRegistry().try_get<TerrainComponent>(materialTerrain);
		if (!materialTerrainComponent || materialTerrainComponent->config.materialSetIndex != 1u ||
			!materialTerrainComponent->generated)
			throw std::runtime_error("--terrain-test B-08 material terrain lost its set index");
		bool materialSerialized = false;
		for (const scene::EntityDescription& described : scene->captureDescription().entities)
		{
			if (described.isTerrain && described.terrainConfig.materialSetIndex == 1u)
			{
				materialSerialized = true;
				break;
			}
		}
		if (!materialSerialized)
			throw std::runtime_error("--terrain-test B-08 material set index was not captured");
		scene->destroyEntity(materialTerrain);
		std::filesystem::remove_all(materialDir);
		std::cout << "[Terrain] material sets PASS | resident=" << materialStats.residentSets
			<< " max=" << materialStats.maxSets
			<< " external=" << materialStats.externalSets
			<< " fallback=" << materialStats.proceduralSets
			<< " serialized=1" << std::endl;

		scene->destroyEntity(streamingManager);
		if (scene->hasStreamingTerrain() ||
			scene->getRegistry().view<TerrainChunkComponent>().size() != 0u)
			throw std::runtime_error("--terrain-test streaming cleanup leaked chunk entities");
		std::cout << "[Terrain] streaming chunk test PASS | chunks=9 independentModels=9 gpuMesh=9\n";
	}
	loadAllPBRTextures();

	// 烘焙 IBL：必须在 buildGlobalSet 之前完成，因为需要把结果写进描述符集。
	// 这一步是纯 GPU 计算（irradiance 卷积 / GGX prefilter / BRDF 积分表），
	// 放在这里是因为此时环境贴图已经上传完毕。
	iblBaker = std::make_unique<IBLBaker>(*vulkanDevice, renderer->getCommandPool());
	iblBaker->bake(*environmentTex);
	createUniformBuffers();
	initMaterials();

	// F6：级联阴影。必须在 GeometryPass 之前注册 —— 它写阴影图，Lighting 读，
	// 而渲染图按注册顺序执行。
	// P4-2：虚拟阴影图的资源骨架（深度图集 / 页表 / 每页 HZB）。它不参与帧循环，
	// 只有 --dump-vsm-resources 才真的把 512 MiB 建出来，其余情况只建 CPU 侧状态。
	virtualShadowMap = std::make_unique<VirtualShadowMap>(*vulkanDevice);
	// P4-6 / P4-4e：VSM 是默认的方向光阴影路径，图集默认就建（深度图集 256 MiB +
	// 页表 32 KiB）；HZB 图集没有消费者，只有 --dump-vsm-resources 才分配。
	// 开关来自诊断选项而不是 scene 设置：这一段跑在 FirstApp 的构造函数里，
	// 而 setVsmEnabled 要等 main 拿到 app 之后才调得到。
	virtualShadowMap->init(diagnosticsOptions.vsm || diagnosticsOptions.dumpVsmResources,
		diagnosticsOptions.dumpVsmResources);
	if (diagnosticsOptions.dumpVsmResources || diagnosticsOptions.vsm)
		virtualShadowMap->reportResources();

	auto shadowPass = std::make_unique<ShadowPass>(*vulkanDevice, *renderGraph, scene->getTerrainMeshArena());
	// P4 第零步：CSM 基线尺子。只做运行期门控：不开 --stats-shadow-timing 时连 query pool 都不建。
	shadowPass->setTimingEnabled(diagnosticsOptions.statsShadowTiming);
	// P4-4：页标记要用本帧的投影者包围盒，所以把这个实例挂到阴影 Pass 上。
	shadowPass->setVirtualShadowMap(virtualShadowMap.get());

	auto geoPass = std::make_unique<GeometryPass>(*vulkanDevice, gBufferPtrs, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager->getMaterialSetLayout(),
		descriptorManager->getTerrainSetLayout(), scene->getTerrainMeshArena());
	// F6-07：植被。紧接 Geometry 之后写 G-Buffer，SSAO/Lighting/阴影都把它当
	// 普通不透明几何处理；必须早于 SSAO，否则草和树不会参与环境光遮蔽。
	auto vegetationPass = std::make_unique<VegetationPass>(*vulkanDevice, *renderGraph,
		*renderResources, descriptorManager->getGlobalSetLayout(),
		gBuffers[0]->getDepth().format, scene.get());
	// D3：第一人称手持物。独立投影 + 独立近远平面，画在粒子之后、TAA 之前，
	// 永远压在场景内容之上（贴墙不裁切）。
	auto viewModelPass = std::make_unique<ViewModelPass>(*vulkanDevice, *renderGraph,
		*renderResources);
	shadowPass->setVegetationPass(vegetationPass.get());
	auto ssaoPass = std::make_unique<SSAOPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
	auto clusterBuildPass = std::make_unique<ClusterBuildPass>(
		*vulkanDevice, descriptorManager.get(), descriptorManager->getGlobalSetLayout());
	clusterBuildPassPtr = clusterBuildPass.get();
	auto lightPass = std::make_unique<LightingPass>(*vulkanDevice, *gBuffers[0], *vulkanSwapchain,
		*renderGraph, *renderResources, descriptorManager->getGlobalSetLayout());
	// F6-05：体积云。必须在 Lighting 之后（混进已着色的 HDR），且在 Reflection/
	// SSR/Glass/Water 之前 —— 水面和玻璃要能看到带云的天空。
	auto cloudPass = std::make_unique<CloudPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		renderer->getCommandPool());
	// F6-08：局部体积雾。排在 Cloud 之后 —— 近处雾要盖住远景云；排在
	// Reflection/SSR/Glass/Water 之前 —— 水面/玻璃要看到雾中的 HDR。
	auto fogVolumePass = std::make_unique<FogVolumePass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		renderer->getCommandPool());
	// C1：平面反射用镜像相机把水面以上的几何重画到半分辨率 G-Buffer，再跑一遍
	// 光照。必须排在 Lighting 之后（LightingPass::init 先建好 hdrScene，反射
	// 据此决定分辨率），Glass/Water 之前（水面要读反射颜色）。
	auto reflectionPass = std::make_unique<ReflectionPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager.get(), descriptorManager->getGlobalSetLayout(),
		gBuffers[0]->getDepth().format);
	// F6-01：水面近场 SSR。必须在 Water 之前注册（Water 读它的结果），
	// 在读 Lighting 产物时它已经写完 hdrScene，所以排在 Lighting/Reflection 之后。
	auto ssrPass = std::make_unique<SSRPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
	// D-2 的两个新成员：Bloom 只负责在 HDR 图上生成辉光，
	// PresentPass 负责把 HDR + 辉光变成最终显示值并叠加 ImGui。
	auto bloomPass = std::make_unique<BloomPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager.get());
	// V-01：玻璃前向通道。必须在 Lighting 之后（要混到已经算好光照的 HDR 图上）、
	// Bloom 之前（辉光应当包含玻璃的高光）。
	auto glassPass = std::make_unique<GlassPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager->getMaterialSetLayout(),
		descriptorManager.get(), gBuffers[0]->getDepth().format);
	// 水面：与 Glass 同一段（Lighting 之后、TAA 之前）。它只绑全局 set，
	// 直接采样环境贴图做反射、采样 G-Buffer 位置做厚度吸收。
	auto waterPass = std::make_unique<WaterPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		gBuffers[0]->getDepth().format);
	waterPass->setReflectionPass(reflectionPass.get());
	waterPass->setSSRPass(ssrPass.get());
	// F5：粒子与 Glass/Water 同一段（Lighting 之后、TAA 之前），只做深度测试、
	// 不写深度；实例缓冲由 ParticlePass 每帧按相机距离排序后上传。
	auto particlePass = std::make_unique<ParticlePass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		gBuffers[0]->getDepth().format, scene.get());
	// 萤火虫要往粒子管线里塞实例，而 particlePass 很快会被 move 进 renderPipeline，
	// 所以先留一个裸指针 —— 它的生命周期由 renderPipeline 负责，比本对象活得久。
	particlePassPtr = particlePass.get();
	// TAA：必须在 Glass/Water 之后（要拿混合后的 HDR）、Bloom 之前（辉光作用在
	// 抗锯齿后的画面上）。每帧都注册 —— 否则 Bloom/Present 会读到没人写的
	// taaOutput，渲染图的写覆盖校验会直接报错。
	auto taaPass = std::make_unique<TAAPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
	// F6-06：太阳盘 + 镜头光晕。放在 TAA 之后（不参与重投影，快速摇镜时
	// 日盘不会拖出历史鬼影），Bloom 之前（辉光要吃到日盘的高光）。
	auto sunFlarePass = std::make_unique<SunFlarePass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
	// F6-02：自动曝光。统计与适应分开：GPU 每帧只算平均对数亮度，
	// CPU 读两帧前的统计值并按时间推进曝光。默认关（--auto-exposure 才开）。
	auto autoExposurePass = std::make_unique<AutoExposurePass>(*vulkanDevice, *renderGraph,
		*renderResources, descriptorManager.get());
	autoExposurePass->setEnabled(diagnosticsOptions.autoExposure);
	autoExposurePass->seedExposure(scene->getSettings().exposure);
	autoExposurePassPtr = autoExposurePass.get();
	auto presentPass = std::make_unique<PresentPass>(*vulkanDevice, *vulkanSwapchain, *renderGraph,
		*renderResources, descriptorManager.get(), descriptorManager->getGlobalSetLayout());

	// TD-09：编辑器模式下最后一步是「只画 ImGui」的合成 Pass。
	// 它在非编辑器模式下不会往渲染图里注册任何东西（见 addToGraph 的早退）。
	auto editorOverlay = std::make_unique<EditorOverlayPass>(*vulkanDevice, *renderGraph, *renderResources);
	auto uiComposite = std::make_unique<UiCompositePass>(*vulkanDevice, *renderGraph, *renderResources);

	auto computeProbePass = std::make_unique<ComputeProbePass>(*vulkanDevice, *renderGraph,
		descriptorManager.get());
	auto crossQueueProbePass = std::make_unique<CrossQueueProbePass>(*vulkanDevice, *renderGraph,
		descriptorManager.get());
	auto subresourceProbePass = std::make_unique<SubresourceProbePass>(*vulkanDevice, *renderGraph);

	shadowPassPtr = shadowPass.get();
	presentPassPtr = presentPass.get();
	uiCompositePassPtr = uiComposite.get();
	editorOverlayPassPtr = editorOverlay.get();
	taaPassPtr = taaPass.get();
	temporalUpscaler = taaPass.get();
	std::cout << "[Temporal] upscaler=" << temporalUpscaler->upscalerName()
	          << " temporal=" << (temporalUpscaler->isTemporal() ? 1 : 0)
	          << " inputs=color+worldPos+history+velocity" << std::endl;
	sunFlarePassPtr = sunFlarePass.get();
	ssaoPassPtr = ssaoPass.get();
	reflectionPassPtr = reflectionPass.get();
	ssrPassPtr = ssrPass.get();
	geometryPassPtr = geoPass.get();
	computeProbePassPtr = computeProbePass.get();
	crossQueueProbePassPtr = crossQueueProbePass.get();
	subresourceProbePassPtr = subresourceProbePass.get();

	renderPipeline.addPass(std::move(shadowPass));
	renderPipeline.addPass(std::move(geoPass));
	renderPipeline.addPass(std::move(vegetationPass));
	renderPipeline.addPass(std::move(ssaoPass));
	// TM-13 第二步：在图形流里先把簇表算出来，Lighting 才有表可读。
	// 它不进 addComputePass —— 异步 compute 队列读不到渲染图没登记过的暂存缓冲。
	renderPipeline.addPass(std::move(clusterBuildPass));
	renderPipeline.addPass(std::move(lightPass));
	renderPipeline.addPass(std::move(cloudPass));
	renderPipeline.addPass(std::move(fogVolumePass));
	renderPipeline.addPass(std::move(reflectionPass));
	renderPipeline.addPass(std::move(ssrPass));
	renderPipeline.addPass(std::move(glassPass));
	renderPipeline.addPass(std::move(waterPass));
	renderPipeline.addPass(std::move(particlePass));
renderPipeline.addPass(std::move(viewModelPass));
	renderPipeline.addPass(std::move(taaPass));
	renderPipeline.addPass(std::move(sunFlarePass));
	renderPipeline.addPass(std::move(bloomPass));
	// 它只读 HDR 写自己的统计缓冲，放在 Present 之前即可；
	// 曝光值本身有两帧延迟（帧槽复用后才读得到），位置不影响收敛。
	renderPipeline.addPass(std::move(autoExposurePass));
	renderPipeline.addPass(std::move(presentPass));
	// TD-15：带深度测试的包围盒线框，必须在 Present 之后、UiComposite 之前。
	renderPipeline.addPass(std::move(editorOverlay));
	renderPipeline.addPass(std::move(uiComposite));
	renderPipeline.addPass(std::move(crossQueueProbePass));
	renderPipeline.addPass(std::move(subresourceProbePass));
	renderPipeline.addPass(std::move(computeProbePass));

	renderPipeline.initAll();
	// T-08：持久场景骨架默认开，`--no-gpu-scene-persist` 时整个缓冲不建（回退开关）。
	// 必须放在 initAll 之后：SceneGpuBatch 是在 GeometryPass::init 里创建的。
	if (geometryPassPtr != nullptr && geometryPassPtr->getSceneGpuBatch() != nullptr)
geometryPassPtr->getSceneGpuBatch()->getGpuScene().setEnabled(diagnosticsOptions.gpuScenePersist && !diagnosticsOptions.noGpuScenePersist);
geometryPassPtr->getSceneGpuBatch()->setForceRebuildEvery(diagnosticsOptions.rebuildStructure);
        geometryPassPtr->getSceneGpuBatch()->setCubeFieldMotion(diagnosticsOptions.cubeFieldMotion);
        // P2 第三步：实例级剔除默认开，--no-instance-cull 时走恒等 remap 的回退路径。
        geometryPassPtr->getSceneGpuBatch()->setInstanceCullEnabled(!diagnosticsOptions.noInstanceCull);
        // P2 第十四步：阴影视图也吃 GPU 分批（每级联一份剔除 + 紧凑命令）。
        // 必须放在 initAll 之后：管线布局要按 set 3 = 实例表重建一次。
        if (shadowPassPtr != nullptr)
            shadowPassPtr->setSceneGpuBatch(geometryPassPtr->getSceneGpuBatch());
        // P6-3（S-M2）：簇剔除总开关，必须在 initAll 之后注入（GeometrySystem 是 Pass::init 里建的）。
        // 决策 144 / 145：这三个设置以前靠 FirstApp 的 Requested 字段转发，带 --scene 时会被
        // 场景重建覆盖。现在唯一来源是 CVar，这里在装配完成后按注册表再落一次。
        {
            const auto& cvarRegistry = tiny::cvar::Registry::instance();
            scene->getSettings().gpuSceneEnabled = cvarRegistry.getBool("r.gpuscene.enabled");
            scene->getSettings().gpuSceneForce = cvarRegistry.getBool("r.gpuscene.force");
            scene->getSettings().gpuMergedBuffers = !cvarRegistry.getBool("r.gpuscene.noMergedBuffers");
        }
    if (meshletCullRequested && geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
            geometryPassPtr->getGeometrySystem()->setMeshletCullEnabled(true);
        if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
            geometryPassPtr->getGeometrySystem()->setMeshletPerCluster(meshletPerClusterRequested);
        if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
            geometryPassPtr->getGeometrySystem()->setMeshletFullIndex(meshletFullIndexRequested);
        if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
            geometryPassPtr->getGeometrySystem()->setMeshletReplace(meshletReplaceRequested);
        if (meshletLodDebugRequested)
            geometryPassPtr->getGeometrySystem()->setMeshletLodDebug(meshletLodDebugRequested);
        if (meshletCheapFragRequested) geometryPassPtr->getGeometrySystem()->setMeshletCheapFrag(true);
        if (meshletLodBasePixelsRequested > 1.0f)
            geometryPassPtr->getGeometrySystem()->setMeshletLodBasePixels(meshletLodBasePixelsRequested);
        // P6-3 装配：装载 clusters.idx 并打开整批簇路径。必须在 initAll 之后 ——
        // MeshletRenderPath 依赖 device 与已建好的几何管线布局；资产缺失时只关自己，不拦启动。
        if (meshletRenderRequested && geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
        {
            std::string meshletRenderError;
            if (geometryPassPtr->getGeometrySystem()->loadMeshletRenderAsset(meshletRenderAssetPath.c_str(), meshletRenderError))
            {
                geometryPassPtr->getGeometrySystem()->setMeshletRenderEnabled(true);
            }
            else
            {
                std::cerr << "[meshlet-render] 装载失败，装配保持关闭：" << meshletRenderError << std::endl;
            }
        }

	// TM-17：交换链/渲染目标尺寸变化改成事件通知。必须在 initAll 之后订阅：
	// Pass 的 resize 会重建附件与导入视图，早于 init 调等于拿半初始化的对象干活。
	renderPipeline.attachResizeEvents();

	// GeometrySystem 是 GeometryPass::init 里创建的，只能在 initAll 之后注入。
	if (reflectionPassPtr != nullptr && geometryPassPtr != nullptr)
		reflectionPassPtr->setGeometrySystem(geometryPassPtr->getGeometrySystem());

	// ---- 把跨帧常驻的只读资源导入渲染图 ----
	// initialLayout 给 SHADER_READ_ONLY，渲染图会把它们标成「跨帧常驻」，
	// 每帧不复位布局记录（否则会被当成「内容未定义」而丢弃）。
	auto importPersistent = [&](const char* name, VkImage img, VkImageView view,
		VkFormat fmt, uint32_t layers, VkImageCreateFlags flags)
	{
		RenderGraph::TextureDesc d;
		d.name = name;
		d.format = fmt;
		d.extent = vulkanSwapchain->getSwapChainExtent();
		d.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
		d.arrayLayers = layers;
		d.flags = flags;
		return renderGraph->importTexture(d, img, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	};

	const VkImageCreateFlags cubeFlags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	renderResources->environment = importPersistent("Environment",
		environmentTex->getImage(), environmentTex->getView(), VK_FORMAT_R32G32B32A32_SFLOAT, 1, 0);
	renderResources->irradiance = importPersistent("IBL.Irradiance",
		iblBaker->getIrradianceMap().getImage(), iblBaker->getIrradianceMap().getView(),
		VK_FORMAT_R16G16B16A16_SFLOAT, 6, cubeFlags);
	renderResources->prefiltered = importPersistent("IBL.Prefiltered",
		iblBaker->getPrefilteredMap().getImage(), iblBaker->getPrefilteredMap().getView(),
		VK_FORMAT_R16G16B16A16_SFLOAT, 6, cubeFlags);
	renderResources->brdfLut = importPersistent("IBL.BrdfLut",
		iblBaker->getBrdfLutImage(), iblBaker->getBrdfLutView(), VK_FORMAT_R16G16_SFLOAT, 1, 0);

	rebuildGlobalDescriptors();

	// D-1(b)：ImGui 改用动态渲染，只需要交换链颜色格式。
	// D-2   ：UI 的绘制不再属于光照通道 —— 它由 PresentPass 在最终图像上叠加，
	//         这样以后往 Present 之前插任何后效都不会把 UI 一起糊掉。
	imguiSystem = std::make_unique<ImGuiSystem>(window, *vulkanDevice,
		vulkanSwapchain->getSwapChainImageFormat(), vulkanSwapchain->imageCount(),
		renderer->getCommandPool());
	presentPassPtr->setImGuiSystem(imguiSystem.get());

// P2 的入场尺子：--cube-field <n> 铺 n 个立方体。
// 走外部实例注入而不是建实体：材质槽上限 256，一万个实体各持一个槽位不可行。
if (diagnosticsOptions.cubeField > 0u)
{
const Scene::CubeFieldTemplate cubeField = scene->loadCubeFieldTemplate();
if (!cubeField.model)
throw std::runtime_error("--cube-field: template model could not be loaded");
// 阵列中心由 SceneGpuBatch 在第一次构建时按本帧 view 矩阵算（这里拿不到最终相机）。
// 26 米、间距 1.2：一万个立方体排成 22^3 的格点，跨度 ±12.6 米，落在中景里。
geometryPassPtr->getSceneGpuBatch()->setCubeField(cubeField.model, cubeField.subMeshIndex,
cubeField.materialSlot, diagnosticsOptions.cubeField, 0.55f, 14.0f);
std::cout << "[Config] cube field instances=" << diagnosticsOptions.cubeField << "\n";
}
// P2：子网格包围盒的首次索引扫描放到加载期做，别留到第一帧的摊平里。
if (geometryPassPtr != nullptr && geometryPassPtr->getSceneGpuBatch() != nullptr)
{
    uint32_t warmed = 0;
    std::unordered_set<const Model*> seen;
    auto warmView = scene->getRegistry().view<MeshComponent>();
    for (entt::entity entity : warmView)
    {
        const MeshComponent& mesh = warmView.get<MeshComponent>(entity);
        if (!mesh.model || mesh.model->getIndexCount() == 0)
            continue;
        if (seen.insert(mesh.model.get()).second)
        {
            geometryPassPtr->getSceneGpuBatch()->prewarmModelBounds(*mesh.model);
            ++warmed;
        }
    }
    std::cout << "[SceneGpu] prewarm | models=" << warmed << "\n";
}
	// F2-a：流送世界。与 --terrain-test 的区别是这里给的是可持续运行的世界入口：
	// 半径 3 = 7x7 = 49 个 chunk 实体，chunk 32 单位见方、33x33 顶点、3 级 LOD。
	// 49 低于地形 GPU 选择的 64 个 slot 上限，所以整圈都能走 GPU 选层路径。
	if (options.streamingWorld)
	{
		terrain::TerrainConfig config;
		config.seed = 9001u;
		config.resolutionX = 33u;
		config.resolutionZ = 33u;
		config.sizeX = 32.0f;
		config.sizeZ = 32.0f;
		config.heightScale = 12.0f;
		config.lodLevelCount = 3u;
		config.skirtsEnabled = false;
		config.localColorRange = false;
		streamingWorldRadius = std::clamp(options.streamingRadius, 1, Scene::kMaxStreamingRadius);
		streamingWorldEntity = scene->createStreamingTerrain(
			config, streamingWorldRadius, 4, "StreamingWorld");
		if (streamingWorldEntity == entt::null)
			throw std::runtime_error("--streaming-world manager creation failed");
		streamingWorldEnabled = true;
		std::cout << "[Streaming] world ready | radius=" << streamingWorldRadius
			<< " chunk=32 resolution=33 maxLoadsPerFrame=4" << std::endl;
	}

	// F3：体素世界（把 --voxel-world 变成一块能走进去挖的方块地形）。
	if (options.voxelWorld)
	{
		const int32_t radius = std::clamp(options.voxelRadius, 1, Scene::kMaxVoxelRadius);
		voxelWorldEntity = scene->createVoxelWorld(20251104ull, radius, 0);
		if (voxelWorldEntity == entt::null)
			throw std::runtime_error("--voxel-world creation failed");
		// 相机放到世界中心上方、低头俯视，第一眼就能看到方块地形。
		TransformComponent& cameraTransform = scene->getCameraTransform();
		cameraTransform.setTranslation(glm::vec3(16.0f, 46.0f, 16.0f + radius * 32.0f + 70.0f));
		cameraTransform.setEuler(glm::vec3(0.42f, glm::radians(180.0f), 0.0f));
		cameraTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(scene->getCameraEntity());
		std::cout << "[Voxel] world ready | radius=" << radius
			<< " chunks=" << (2 * radius + 1) * (2 * radius + 1) << std::endl;
	}

	// V-01 目测场景：在体素世界出生点前摆交叉玻璃（需要 --voxel-world）。
	if (options.voxelGlassDemo)
	{
		if (voxelWorldEntity == entt::null)
			std::cout << "[Voxel] --voxel-glass-demo ignored: needs --voxel-world\n";
		else
		{
			// 初始 chunk 的异步网格还在飞：如果现在放玻璃，随后落地的旧网格会把
			// glassFaceCount 覆盖回 0，玻璃 pass 就一场都画不出来。先等初始上传完。
			scene->waitForVoxelBuilds();
			std::cout << "[Voxel] glass demo placed | blocks="
				<< scene->placeVoxelGlassDemo(voxelWorldEntity) << std::endl;
			// 近景相机：宽景机位下玻璃只有几十像素，看不出排序/混合对不对。
			TransformComponent& cameraTransform = scene->getCameraTransform();
			cameraTransform.setTranslation(glm::vec3(16.0f, 22.0f, 54.0f));
			cameraTransform.setEuler(glm::vec3(0.20f, glm::radians(180.0f), 0.0f));
			cameraTransform.setScale(glm::vec3(1.0f));
			scene->markTransformDirty(scene->getCameraEntity());
		}
	}

	// 粒子目测场景：原点上方一个橙色喷泉，相机正对它。组件走和编辑器
	// Add Component 完全相同的注册表路径，验证的就是用户实际会用的那条路。
	if (options.particleDemo)
	{
		const entt::entity emitter = scene->createEntity();
		scene->getRegistry().emplace<NameComponent>(emitter, "粒子喷泉（Particle Demo）");
		if (!scene->addComponent(emitter, "effects.particles"))
			throw std::runtime_error("--particle-demo component creation failed");

		auto& particles = scene->getRegistry().get<scene::ParticleEmitterComponent>(emitter);
		particles.emissionRate = 220.0f;
		particles.maxParticles = 1500;
		particles.lifetime = 1.8f;
		particles.lifetimeVariation = 0.35f;
		particles.initialSpeed = 3.2f;
		particles.speedVariation = 0.35f;
		particles.spreadAngle = 30.0f;
		particles.emissionRadius = 0.35f;
		particles.gravity = glm::vec3(0.0f, -2.5f, 0.0f);
		particles.startSize = 0.18f;
		particles.endSize = 0.04f;
		particles.startColor = glm::vec4(1.0f, 0.62f, 0.18f, 1.0f);
		particles.endColor = glm::vec4(1.0f, 0.08f, 0.02f, 0.0f);
		// Kenney CC0 火焰 sprite：alpha 已按亮度转换，shader 直接乘 alpha。
		particles.texture = "Particles/Kenney/fire_01.png";
		scene->markTransformDirty(emitter);

		TransformComponent& cameraTransform = scene->getCameraTransform();
		cameraTransform.setTranslation(glm::vec3(0.0f, 3.2f, 9.0f));
		cameraTransform.setEuler(glm::vec3(0.20f, glm::radians(180.0f), 0.0f));
		cameraTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(scene->getCameraEntity());
		std::cout << "[Particle] demo emitter created | rate=" << particles.emissionRate
			<< " max=" << particles.maxParticles
			<< " texture=" << particles.texture << std::endl;
	}

	// 体积云目测场景：启用 scene.clouds，把相机放在云层下方朝远景看。
	// 空场景里云后面是黑底，建议配合 --streaming-world 得到地平线/地形对比。
	if (options.cloudDemo)
	{
		if (!scene->hasSceneComponent("scene.clouds") &&
			!scene->addSceneComponent("scene.clouds"))
			throw std::runtime_error("--cloud-demo component creation failed");

		auto& clouds = scene->getRegistry().get<scene::SceneCloudsComponent>(
			scene->getSceneSettingsEntity());
		clouds.enabled = true;
		clouds.coverage = 0.55f;
		clouds.density = 1.0f;
		clouds.baseHeight = 200.0f;
		clouds.thickness = 120.0f;
		clouds.speed = 6.0f;
		clouds.absorption = 0.9f;
		clouds.ambient = 0.42f;
		clouds.steps = 56;
		clouds.color = glm::vec4(1.0f, 0.97f, 0.92f, 1.0f);
		scene->syncSceneSettings();

		TransformComponent& cameraTransform = scene->getCameraTransform();
		cameraTransform.setTranslation(glm::vec3(0.0f, 35.0f, 80.0f));
		cameraTransform.setEuler(glm::vec3(glm::radians(-7.0f), glm::radians(180.0f), 0.0f));
		cameraTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(scene->getCameraEntity());
		std::cout << "[Cloud] demo scene ready | coverage=" << clouds.coverage
			<< " base=" << clouds.baseHeight << " thickness=" << clouds.thickness
			<< " steps=" << clouds.steps << std::endl;
	}

	// F6-07：植被目测场景。把相机贴近地形，草在近处、树在中景；
	// 单独跑没有地形可长，所以帮助里建议配 --streaming-world 3。
	if (options.vegetationDemo)
	{
		if (!scene->hasSceneComponent("scene.vegetation") &&
			!scene->addSceneComponent("scene.vegetation"))
			throw std::runtime_error("--vegetation-demo component creation failed");

		auto& vegetation = scene->getRegistry().get<scene::SceneVegetationComponent>(
			scene->getSceneSettingsEntity());
		vegetation.enabled = true;
		vegetation.grassDensity = 1.15f;
		vegetation.grassDistance = 55.0f;
		vegetation.grassHeight = 0.55f;
		vegetation.treeDensity = 2.5f;
		vegetation.treeDistance = 140.0f;
		vegetation.treeHeight = 7.5f;
		vegetation.windStrength = 0.7f;
		vegetation.seed = 2024;
		vegetation.grassColor = glm::vec4(0.22f, 0.34f, 0.09f, 1.0f);
		vegetation.treeColor = glm::vec4(0.10f, 0.22f, 0.07f, 1.0f);
		scene->syncSceneSettings();

		float groundY = 6.0f;
		scene->sampleTerrainGroundHeightWorld(0.0f, 20.0f, groundY);
		TransformComponent& cameraTransform = scene->getCameraTransform();
		cameraTransform.setTranslation(glm::vec3(0.0f, groundY + 16.0f, 20.0f));
		cameraTransform.setEuler(glm::vec3(glm::radians(-12.0f), glm::radians(180.0f), 0.0f));
		cameraTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(scene->getCameraEntity());
		std::cout << "[Vegetation] demo scene ready | groundY=" << groundY
			<< " grassDensity=" << vegetation.grassDensity
			<< " treeDensity=" << vegetation.treeDensity
			<< " seed=" << vegetation.seed << std::endl;
	}

	// F6-08：局部体积雾目测场景。盒体尺寸/中心现在由组件自己的 placement
	// 决定（Inspector 里可直接调），实体 Transform 只负责整体移动。
	// 这里放一个 30x10x36 的雾盒在相机前方，相机从盒外看进去，能看到
	// 边缘淡出和高度衰减。没有地形时背景是黑的，建议配 --streaming-world 3。
	if (options.fogDemo)
	{
		const entt::entity fogEntity = scene->createEntity();
		scene->getRegistry().emplace<NameComponent>(fogEntity, "局部雾盒（Fog Demo）");
		if (!scene->addComponent(fogEntity, "effects.fogVolume"))
			throw std::runtime_error("--fog-demo component creation failed");

		auto& fog = scene->getRegistry().get<scene::FogVolumeComponent>(fogEntity);
		fog.enabled = true;
		fog.density = 0.045f;
		fog.color = glm::vec4(0.62f, 0.72f, 0.86f, 1.0f);
		fog.heightFalloff = 0.12f;
		fog.noiseStrength = 0.82f;
		fog.noiseScale = 0.085f;
		fog.wind = glm::vec3(0.55f, 0.0f, 0.18f);
		fog.edgeSoftness = 0.34f;
		fog.anisotropy = 0.55f;
		fog.ambient = 0.55f;
		fog.steps = 24;
		fog.center = glm::vec3(-6.0f, 10.0f, -10.0f);
		fog.size = glm::vec3(30.0f, 10.0f, 36.0f);
		fog.rotation = glm::vec3(0.0f);

		// 流送 chunk 在 demo 创建时还没落地，采样会拿到 0；直接用高于地形的
		// 固定站位（地形 heightScale=12），避免相机被埋进地面。
		const float groundY = 10.0f;

		TransformComponent& fogTransform = scene->getRegistry().get<TransformComponent>(fogEntity);
		fogTransform.setTranslation(glm::vec3(0.0f));
		fogTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(fogEntity);

		TransformComponent& cameraTransform = scene->getCameraTransform();
		cameraTransform.setTranslation(glm::vec3(0.0f, groundY + 8.0f, 28.0f));
		cameraTransform.setEuler(glm::vec3(glm::radians(-8.0f), glm::radians(180.0f), 0.0f));
		cameraTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(scene->getCameraEntity());
		std::cout << "[FogVolume] demo volume created | density=" << fog.density
			<< " center=" << fog.center.x << "," << fog.center.y << "," << fog.center.z
			<< " size=" << fog.size.x << "x" << fog.size.y << "x" << fog.size.z
			<< " steps=" << fog.steps << std::endl;
	}

	// 太阳光晕目测场景：启用 scene.sun，并把方向光转到相机前方右上，
	// 这样日盘与鬼影都在画面里。方向光与太阳共用同一方向（toSun = -lightDirection），
	// 改 lightDirection 等价于同时移动太阳。
	if (options.sunDemo)
	{
		if (!scene->hasSceneComponent("scene.sun") && !scene->addSceneComponent("scene.sun"))
			throw std::runtime_error("--sun-demo component creation failed");
		if (!scene->hasSceneComponent("scene.environment") &&
			!scene->addSceneComponent("scene.environment"))
			throw std::runtime_error("--sun-demo environment component creation failed");

		auto& sun = scene->getRegistry().get<scene::SceneSunComponent>(
			scene->getSceneSettingsEntity());
		sun.enabled = true;
		sun.intensity = 14.0f;
		sun.angularRadius = 0.9f;
		sun.glow = 0.45f;
		sun.flareIntensity = 0.9f;
		sun.flareGhosts = 7;
		sun.occlusion = true;
		sun.color = glm::vec4(1.0f, 0.93f, 0.82f, 1.0f);

		auto& environment = scene->getRegistry().get<scene::SceneEnvironmentComponent>(
			scene->getSceneSettingsEntity());
		// toSun = (-0.32, 0.30, -0.90)；相机 yaw 180 朝 -Z，太阳在右上。
		environment.lightDirection = glm::vec3(0.32f, -0.30f, 0.90f);
		environment.lightColor = glm::vec4(1.0f, 0.90f, 0.78f, environment.lightColor.w);
		scene->syncSceneSettings();

		TransformComponent& cameraTransform = scene->getCameraTransform();
		cameraTransform.setTranslation(glm::vec3(0.0f, 35.0f, 80.0f));
		cameraTransform.setEuler(glm::vec3(glm::radians(-8.0f), glm::radians(180.0f), 0.0f));
		cameraTransform.setScale(glm::vec3(1.0f));
		scene->markTransformDirty(scene->getCameraEntity());
		std::cout << "[Sun] demo scene ready | intensity=" << sun.intensity
			<< " angular=" << sun.angularRadius << " flare=" << sun.flareIntensity
			<< " ghosts=" << sun.flareGhosts << std::endl;
	}

	currentTime = std::chrono::high_resolution_clock::now();
	lastPerfLog = currentTime;

}

FirstApp::~FirstApp()
{
	// =====================================================================
	// 【为什么这里要把销毁顺序全部显式写出来】
	//
	// 原来的写法是：函数体里先 glfwDestroyWindow + glfwTerminate，其余成员
	// 等析构体结束后按逆序自动销毁。两个问题：
	//
	//   1) 窗口和 VkSurface 先没了，Device / Swapchain / ImGuiSystem 才开始
	//      销毁。能跑通只是因为当前驱动容忍度高。
	//
	//   2) 更隐蔽的一个：**renderPipeline 是值成员，而它在 Application.h 里
	//      声明得比 vulkanDevice 晚，所以成员逆序析构时它排在 vulkanDevice
	//      之后销毁** —— 也就是说 Pass 持有的 VMA 分配（SSAOPass 的 UBO 等）
	//      会在 vmaDestroyAllocator 之后才被释放，直接触发 VMA 的
	//      "Some allocations were not freed" 断言崩溃。
	//
	//      这个 bug 一直存在，只是以前没暴露：验证脚本是用
	//      TerminateProcess 杀进程的，而 TerminateProcess 根本不跑析构函数。
	//      直到 W1 需要"退出自动保存配置"、改成 WM_CLOSE 正常关窗，它才浮出来。
	//
	// 结论：不要依赖成员声明顺序来表达销毁依赖 —— 有人插一个新成员就会
	// 悄悄破坏它，而且编译器一声不吭。下面按"依赖方向"显式排好。
	// =====================================================================
	vkDeviceWaitIdle(vulkanDevice->getDevice());

	// 编辑器只持有引用（Scene / DescriptorManager / ImGui），
	// 但它必须在这些对象之前销毁 —— 否则它持有的 Scene* 会先失效。
	shutdownEditor();

	finalizeDiagnostics(); 
	// W1：退出时保存。放在析构里而不是 run() 的循环之后，是因为自检和异常
	// 退出也走析构，这样"改完参数直接关窗口"这条最常用的路径一定不会丢。
	// 但自检模式要跳过：它会把 bloom/ssao 关掉，照常保存就污染了用户配置。
	if (!suppressAutoSave)
		saveConfig();
	else
		std::cout << "[Config] 自检模式：跳过退出自动保存，避免污染用户配置\n";

	// 1) Pass 持有 GPU 资源（各自的 UBO / 采样器 / 管线），必须最先销毁。
	renderPipeline.clearAll();

	// 2) 依赖窗口的东西：ImGui 的 GLFW 后端持有窗口指针，
	//    Swapchain 的 image view 依赖 VkSurface（surface 又依赖窗口）。
	imguiSystem.reset();
	vulkanSwapchain.reset();

	// 3) 其余 GPU 资源
	for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
	{
		if (globalUboBuffers[frame] != VK_NULL_HANDLE)
			vmaDestroyBuffer(vulkanDevice->getVmaAllocator(),
				globalUboBuffers[frame], globalUboAllocations[frame]);
	}

	descriptorManager->cleanup();
	scene->cleanup();

	environmentTex.reset();
	waterNormalTex.reset();
	iblBaker.reset();
	renderGraph.reset();          // 渲染图持有大量 image/view，必须在 Device 之前
	renderResources.reset();
	for (auto& gBuffer : gBuffers)
		gBuffer.reset();
	renderer.reset();
	descriptorManager.reset();
	scene.reset();

	// P4-2：虚拟阴影图自己持有 512 MiB 的图集与页表缓冲，必须在 Device（也就是
	// VMA 分配器）之前销毁。放在成员析构里不行 —— 那会晚于这里的 vulkanDevice.reset()，
	// 实测在 --dump-vsm-resources 下以 0xC0000005 收场。
	if (virtualShadowMap)
	{
		virtualShadowMap->destroy();
		virtualShadowMap.reset();
	}

	// 4) Device 最后（它会销毁 VMA 分配器和 VkDevice）
	vulkanDevice.reset();

	// 5) 窗口系统收尾
	glfwDestroyWindow(window);
	glfwTerminate();
}

void FirstApp::initWindow(const std::string& title)
{
	glfwInit();
	glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
	glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
	// 回归/截图这类无人值守运行默认不显示窗口：否则每次跑测试都会弹到最前，
	// 盖住用户正在做的事。隐藏窗口仍保留真实客户区尺寸，交换链与离屏渲染不变。
	// 最小化模式同样先隐藏创建，等渲染器就绪后再 show+iconify，避免启动瞬间
	// 有一次可见窗口抢焦点。
	if (diagnosticsOptions.windowHidden || diagnosticsOptions.windowMinimized)
		glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

	int windowWidth = WIDTH;
	int windowHeight = HEIGHT;
	if (GLFWmonitor* primaryMonitor = glfwGetPrimaryMonitor())
	{
		int workX = 0;
		int workY = 0;
		int workWidth = 0;
		int workHeight = 0;
		glfwGetMonitorWorkarea(primaryMonitor, &workX, &workY, &workWidth, &workHeight);
		if (workWidth > 0 && workHeight > 0)
		{
			float scaleX = 1.0f;
			float scaleY = 1.0f;
			glfwGetMonitorContentScale(primaryMonitor, &scaleX, &scaleY);
			computeWindowSize(workWidth, workHeight, windowWidth, windowHeight);
			std::cout << "[Window] sizing | workarea=" << workWidth << "x" << workHeight
				<< " scale=" << scaleX << "x" << scaleY
				<< " -> " << windowWidth << "x" << windowHeight
				<< (windowWidth == WIDTH && windowHeight == HEIGHT ? " (fits)" : " (clamped)")
				<< std::endl;
		}
		else
		{
			std::cout << "[Window] sizing | 工作区不可用，使用默认 " << WIDTH << "x" << HEIGHT << std::endl;
		}
	}

	window = glfwCreateWindow(windowWidth, windowHeight, title.c_str(), nullptr, nullptr);
	const char* presentation = diagnosticsOptions.windowMinimized ? "minimized"
		: (diagnosticsOptions.windowHidden ? "hidden" : "visible");
	std::cout << "[Window] presentation=" << presentation << " | " << windowWidth << "x" << windowHeight
		<< " (--hidden/--minimized/--visible)" << std::endl;
}

void FirstApp::computeWindowSize(int workWidth, int workHeight, int& width, int& height)
{
	width = WIDTH;
	height = HEIGHT;
	if (workWidth <= 0 || workHeight <= 0)
		return;
	// 留 8% 余量：任务栏、窗口边框、以及用户把窗口拖到副屏时的取整误差。
	const int maxWidth = static_cast<int>(static_cast<float>(workWidth) * 0.92f);
	const int maxHeight = static_cast<int>(static_cast<float>(workHeight) * 0.92f);
	if (maxWidth > 0 && width > maxWidth)
		width = maxWidth;
	if (maxHeight > 0 && height > maxHeight)
		height = maxHeight;
}

void FirstApp::setResizeTestEnabled(bool enabled)
{
	resizeTestEnabled = enabled;
}

void FirstApp::setMaterialStressEnabled(bool enabled)
{
	materialStressEnabled = enabled;
}

void FirstApp::materialStressStep()
{
	if (materialStressPendingSlot != kInvalidMaterialSlot)
	descriptorManager->releaseMaterialSet(materialStressPendingSlot);

	auto material = scene->getMaterialSystem().getOrCreateMaterial("__TD04Stress");
	materialStressPendingSlot = descriptorManager->allocateMaterialSet(*material);
	++materialStressCycles;
	materialStressMaxPending = std::max(materialStressMaxPending,
		descriptorManager->getPendingMaterialReleaseCount());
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

int FirstApp::runDeviceFaultSelfTest()
{
	suppressAutoSave = true;

	// P2-4：注意 VUID-vkGetDeviceFaultInfoEXT-device-07336 —— 该扩展只能在设备
	// "已 lost" 时调用，所以这里只校验"能力是否就绪"（扩展已启用 + 入口点已解析），
	// 真正的查询放在 Renderer 检测到 VK_ERROR_DEVICE_LOST 的那条路径上。
	const bool supported = vulkanDevice->isDeviceFaultSupported();
	const bool entryPoint = vulkanDevice->hasDeviceFaultEntryPoint();
	const bool ok = (supported == entryPoint);   // 要么都能用，要么都不支持

	std::cout << "[DeviceFault] selfTest " << (ok ? "PASS" : "FAIL")
	          << " | supported=" << (supported ? 1 : 0)
	          << " entryPoint=" << (entryPoint ? 1 : 0)
	          << " (query path reserved for lost-state)" << "\n";

	vkDeviceWaitIdle(vulkanDevice->getDevice());
	return ok ? 0 : 1;
}

int FirstApp::runSubresourceErrorSelfTest()
{
suppressAutoSave = true;
subresourceProbePassPtr->setMode(SubresourceProbePass::Mode::SemanticError);

try
{
glfwPollEvents();
if (!handleWindowMaintenance())
throw std::runtime_error("window is not renderable during TD-05 subresource test");
update(1.0f / 60.0f);
render(1.0f / 60.0f);
}
catch (const std::exception& e)
{
const std::string message = e.what();
if (message.find("mip 1 / layer 0") != std::string::npos &&
message.find("TD05.ReadMip1Layer0") != std::string::npos)
{
std::cout << "[TD05] subresource semantic error PASS: expected rejection observed\n";
vkDeviceWaitIdle(vulkanDevice->getDevice());
return 0;
}

std::cerr << "[TD05] unexpected error during negative test: " << message << "\n";
vkDeviceWaitIdle(vulkanDevice->getDevice());
return 1;
}

std::cerr << "[TD05] negative test failed: expected semantic error was not thrown\n";
vkDeviceWaitIdle(vulkanDevice->getDevice());
return 1;
}

void FirstApp::setRenderScale(float scale)
{
	scene->getSettings().renderScale = std::clamp(scale, 0.25f, 1.0f);
}

VkExtent2D FirstApp::getDesiredRenderExtent() const
{
	const VkExtent2D swapExtent = vulkanSwapchain->getSwapChainExtent();
	const float scale = std::clamp(scene->getSettings().renderScale, 0.25f, 1.0f);
	return VkExtent2D{
		std::max(1u, static_cast<uint32_t>(swapExtent.width * scale + 0.5f)),
		std::max(1u, static_cast<uint32_t>(swapExtent.height * scale + 0.5f))
	};
}

void FirstApp::rebuildGlobalDescriptors()
{
	VkDescriptorImageInfo envInfo{ environmentTex->getSampler(), environmentTex->getView(),
	VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

	const CubemapTexture& irradiance = iblBaker->getIrradianceMap();
	const CubemapTexture& prefiltered = iblBaker->getPrefilteredMap();
	VkDescriptorImageInfo irradianceInfo{ irradiance.getSampler(), irradiance.getView(),
	VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkDescriptorImageInfo prefilteredInfo{ prefiltered.getSampler(), prefiltered.getView(),
	VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkDescriptorImageInfo brdfLutInfo{ iblBaker->getBrdfLutSampler(), iblBaker->getBrdfLutView(),
	VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

	// R-06：水面法线贴图（静态资源，所有 frame slot 共用）。
	VkDescriptorImageInfo waterNormalInfo{ waterNormalTex->getSampler(), waterNormalTex->getView(),
	VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

	std::array<VkImageView, kFramesInFlight> ssaoViews{};
	std::array<const GBuffer*, kFramesInFlight> constGBufferPtrs{};
	for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
	{
		ssaoViews[frame] = ssaoPassPtr->getOutputImageView(frame);
		constGBufferPtrs[frame] = gBuffers[frame].get();
	}

	// F6：阴影图每帧槽位一份；没有 ShadowPass 时给空句柄（着色器按 shadowParams.w 跳过）。
	std::array<VkImageView, kFramesInFlight> shadowViews{};
	VkSampler shadowSampler = VK_NULL_HANDLE;
	if (shadowPassPtr != nullptr)
	{
		shadowSampler = shadowPassPtr->getShadowSampler();
		for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
			shadowViews[frame] = shadowPassPtr->getShadowView(frame);
	}

	// C1：主 global set 的 binding12 是平面反射颜色。平面反射关闭时绑定环境图，
	// 水面 shader 由 params3.x 分支决定是否采样，描述符本身必须始终有效。
	VkSampler reflectionSampler = environmentTex->getSampler();
	std::array<VkImageView, kFramesInFlight> reflectionViews{};
	const EngineSettings& reflectionSettings = scene->getSettings();
	const bool reflectionRuns = reflectionSettings.waterEnabled &&
		reflectionSettings.waterPlanarReflection &&
		(scene->getRegistry().view<TerrainComponent>().size() > 0 ||
		 scene->getRegistry().view<VoxelChunkComponent>().size() > 0);
	reflectionDescriptorsEnabled = reflectionRuns;
	for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
	{
		reflectionViews[frame] = environmentTex->getView();
		if (reflectionRuns && reflectionPassPtr != nullptr)
		{
			VkImageView view = reflectionPassPtr->getColorView(frame);
			if (view != VK_NULL_HANDLE)
				reflectionViews[frame] = view;
		}
	}

	// F6-01：binding13 是 SSR 结果。SSR 关闭时同样绑定环境图作为占位，
	// 水面 shader 由 params3.y 分支决定是否采样，描述符必须始终有效。
	VkSampler ssrSampler = environmentTex->getSampler();
	std::array<VkImageView, kFramesInFlight> ssrViews{};
	const bool ssrRuns = reflectionSettings.ssrEnabled && reflectionSettings.waterEnabled &&
		(scene->getRegistry().view<TerrainComponent>().size() > 0 ||
		 scene->getRegistry().view<VoxelChunkComponent>().size() > 0);
	ssrDescriptorsEnabled = ssrRuns;
	for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
	{
		ssrViews[frame] = environmentTex->getView();
		if (ssrRuns && ssrPassPtr != nullptr)
		{
			VkImageView view = ssrPassPtr->getColorView(frame);
			if (view != VK_NULL_HANDLE)
				ssrViews[frame] = view;
		}
	}

	// P4-6：虚拟阴影图的图集与页表。未启用时交出空句柄，buildGlobalSet 会
	// 回落到 CSM 的 shadow 视图与材质 factor 缓冲当占位（描述符必须始终有效）。
	VkSampler vsmSampler = VK_NULL_HANDLE;
	std::array<VkImageView, kFramesInFlight> vsmViews{};
	std::array<VkBuffer, kFramesInFlight> vsmPageTables{};
	if (virtualShadowMap && virtualShadowMap->isAllocated() && scene->getSettings().vsmEnabled)
	{
		vsmSampler = virtualShadowMap->getDepthSampler();
		for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
		{
			vsmViews[frame] = virtualShadowMap->getDepthView();
			vsmPageTables[frame] = virtualShadowMap->getPageTableBuffers()[frame];
		}
	}
	else
	{
		// P4-6：VSM 没开（或图集还没建）时 binding 20 也必须挂一张 **2D** 视图 —— 着色器里
		// 是 sampler2D，拿 CSM 的 2D_ARRAY 视图顶替会每帧触发一条
		// VUID-vkCmdDraw-viewType-07752。纯白替身不会被采样（vsmParams.x = 0 已短路），
		// 万一被采到也是全受光，安全侧。
		vsmSampler = Material::defaultWhiteTextureInfo.sampler;
		for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
			vsmViews[frame] = Material::defaultWhiteTextureInfo.imageView;
	}

	descriptorManager->buildGlobalSet(globalUboBuffers, envInfo, constGBufferPtrs,
		ssaoPassPtr->getOutputSampler(), ssaoViews,
		irradianceInfo, prefilteredInfo, brdfLutInfo,
		shadowSampler, shadowViews, reflectionSampler, reflectionViews,
		ssrSampler, ssrViews, waterNormalInfo, vsmSampler, vsmViews, vsmPageTables);

	if (reflectionPassPtr != nullptr)
	{
		reflectionPassPtr->setSharedInputs(envInfo, irradianceInfo, prefilteredInfo, brdfLutInfo,
			Material::defaultWhiteTextureInfo, shadowSampler, shadowViews,
			vsmSampler, vsmViews, vsmPageTables);
		reflectionPassPtr->rebuildDescriptors();
	}
}

bool FirstApp::handleWindowMaintenance()
{
	if (glfwGetWindowAttrib(window, GLFW_ICONIFIED) != 0)
	return false;

	int framebufferWidth = 0;
	int framebufferHeight = 0;
	glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
	if (framebufferWidth <= 0 || framebufferHeight <= 0)
	return false;

	const VkExtent2D framebufferExtent{
		static_cast<uint32_t>(framebufferWidth),
		static_cast<uint32_t>(framebufferHeight)
	};
	const VkExtent2D swapExtent = vulkanSwapchain->getSwapChainExtent();
	if (renderer->needsSwapchainRecreate() ||
	framebufferExtent.width != swapExtent.width ||
	framebufferExtent.height != swapExtent.height)
	{
		recreateSwapchain(framebufferExtent);
	}
	else
	{
		const VkExtent2D desiredExtent = getDesiredRenderExtent();
		if (desiredExtent.width != currentRenderExtent.width ||
		desiredExtent.height != currentRenderExtent.height)
		recreateRenderTargets(desiredExtent);
	}
	return true;
}

void FirstApp::recreateRenderTargets(VkExtent2D renderExtent)
{
	if (renderExtent.width == 0 || renderExtent.height == 0)
	return;

	vkDeviceWaitIdle(vulkanDevice->getDevice());

	for (auto& gBuffer : gBuffers)
	gBuffer->resize(renderExtent);

	// TM-17：G-Buffer 已按新尺寸重建，其余 Pass 各自订阅了这个事件。
	// 以前这里是 renderPipeline.resizeAll(renderExtent)：每加一个 Pass 都得
	// 记得让 Application 认识它，忘了就是花屏。
	tiny::events::bus().publish(tiny::events::RenderTargetsResized{
		renderExtent.width, renderExtent.height });

	rebuildGlobalDescriptors();
	currentRenderExtent = renderExtent;

	std::cout << "[TD03] Render targets resized: "
	<< renderExtent.width << "x" << renderExtent.height
	<< " (swapchain " << vulkanSwapchain->getSwapChainExtent().width << "x"
	<< vulkanSwapchain->getSwapChainExtent().height << ")\n";
}

void FirstApp::recreateSwapchain(VkExtent2D framebufferExtent)
{
	if (framebufferExtent.width == 0 || framebufferExtent.height == 0)
	return;

	vkDeviceWaitIdle(vulkanDevice->getDevice());

	vulkanSwapchain->recreate(framebufferExtent);
	renderer->onSwapchainRecreated();
	// TM-17：截图用的 staging buffer 由 ScreenshotCapture 自己订阅
	// SwapchainRecreated 后重建，不再在这里手写一行 onResize。

    // ImGui's Vulkan backend caches image count and output format. Rebuild it
    // only with the swapchain; dynamic resolution keeps the same backend.
    // Editor viewport textures live in ImGui's descriptor pool. Detach them
    // before destroying the old backend/pool; otherwise the next frame's UI
    // would sample a descriptor set owned by a destroyed pool.
    // The new ImGui context also has an empty texture registry, so the
    // viewport must be re-registered before getViewportTextureId() is used.
    const bool recreateEditorViewportImGuiTextures = editorViewportTexturesCreated;
    if (recreateEditorViewportImGuiTextures)
        removeEditorViewportImGuiTextures();

    imguiSystem.reset();
    imguiSystem = std::make_unique<ImGuiSystem>(window, *vulkanDevice,
        vulkanSwapchain->getSwapChainImageFormat(), vulkanSwapchain->imageCount(),
        renderer->getCommandPool());
    presentPassPtr->setImGuiSystem(imguiSystem.get());
    if (uiCompositePassPtr != nullptr)
        uiCompositePassPtr->setImGuiSystem(imguiSystem.get());

    if (recreateEditorViewportImGuiTextures)
        createEditorViewportTextures(renderResources->editorViewportExtent);

	const VkExtent2D renderExtent = getDesiredRenderExtent();
	for (auto& gBuffer : gBuffers)
	gBuffer->resize(renderExtent);

	// TM-17：交换链尺寸 + 渲染目标尺寸一次广播。订阅者（RenderPipeline、
	// ScreenshotCapture）各自跟上；以前这里是 resizeAll 加 onResize 两行
	// 手工调用，顺序错了就花屏。
	tiny::events::bus().publish(tiny::events::SwapchainRecreated{
		vulkanSwapchain->getSwapChainExtent().width,
		vulkanSwapchain->getSwapChainExtent().height,
		renderExtent.width,
		renderExtent.height,
		vulkanSwapchain->imageCount(),
		static_cast<int32_t>(vulkanSwapchain->getSwapChainImageFormat()),
		false });

	rebuildGlobalDescriptors();
	currentRenderExtent = renderExtent;

	std::cout << "[TD03] Swapchain recreated to "
	<< vulkanSwapchain->getSwapChainExtent().width << "x"
	<< vulkanSwapchain->getSwapChainExtent().height
	<< ", render targets " << renderExtent.width << "x" << renderExtent.height << "\n";
}


void FirstApp::createUniformBuffers()
{
	// D-4：每帧槽位一份 UBO。单份 UBO 在 CPU/GPU 重叠时会被下一帧的 memcpy
	// 覆盖，GPU 可能读到新旧混合的数据。
	static const char* const names[kFramesInFlight] = { "GlobalUbo.Frame0", "GlobalUbo.Frame1" };

	for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
	{
		VkDeviceSize bufferSize = sizeof(GlobalUbo);
		VkBufferCreateInfo bufferInfo{};
		bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bufferInfo.size = bufferSize;
		bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;

		VmaAllocationCreateInfo allocInfo{};
		allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
		allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		allocInfo.flags |= tiny_vmaNameFlag();
		allocInfo.pUserData = const_cast<char*>(names[frame]);

		if (vmaCreateBuffer(vulkanDevice->getVmaAllocator(), &bufferInfo, &allocInfo,
			&globalUboBuffers[frame], &globalUboAllocations[frame], nullptr) != VK_SUCCESS)
			throw std::runtime_error("GlobalUbo: per-frame buffer creation failed");

		VmaAllocationInfo info;
		vmaGetAllocationInfo(vulkanDevice->getVmaAllocator(), globalUboAllocations[frame], &info);
		uboMapped[frame] = info.pMappedData;
	}
}

void FirstApp::loadAllPBRTextures()
{
std::string basePath = TINY_RESOURCE_DIR;

// HDR 环境贴图：天空盒 + IBL 都要用，无条件加载
environmentTex = std::make_unique<Texture>(*vulkanDevice,
basePath + "Texture/environment.hdr",
VK_FORMAT_R32G32B32A32_SFLOAT, renderer->getCommandPool(), true);

// R-06：水面法线贴图是数据纹理（UNORM，不是 sRGB）；tileableMips=true
// 让每一级 mip 都按纹理尺寸取模生成，世界 XZ 重复采样时不会出现接缝。
waterNormalTex = std::make_unique<Texture>(*vulkanDevice,
basePath + "Texture/Water/water_normal.png",
VK_FORMAT_R8G8B8A8_UNORM, renderer->getCommandPool(), false, true);

std::cout << "[Tiny] HDR environment loaded.\n";
std::cout << "[Tiny] Water normal map loaded | 1024x1024 UNORM wrapped mips.\n";
}

void FirstApp::initMaterials()
{
auto& matSys = scene->getMaterialSystem();
std::string basePath = TINY_RESOURCE_DIR;

// ---- 兜底材质 ----
// 天空盒 / 网格虽然着色器里不读 set 1，但管线布局声明了 set 1，
// vkCmdBindDescriptorSets 不允许绑 VK_NULL_HANDLE。
// 原来靠"它们默认的 materialSetIndex 恰好是 0，而 0 号槽已经分配过"
// 才没崩 —— 这里显式给一个纯白兜底材质，把巧合变成保证。
auto defaultMat = matSys.getOrCreateMaterial("__EngineDefault");
matSys.buildMaterialDescriptor(defaultMat, *descriptorManager);

// ---- 判断是否真的需要 DamagedHelmet 材质 ----
// glTF 物体的材质已经由加载器逐子网格分配好了；
// 只有子网格没有材质的物体（OBJ 路径）才需要在这里统一指定。
auto& registry = scene->getRegistry();
auto needsHeroMaterial = [&]() -> bool
{
    for (entt::entity entity : registry.view<MeshComponent, RenderTagComponent>())
    {
        const auto& mesh = registry.get<MeshComponent>(entity);
        const auto& tag = registry.get<RenderTagComponent>(entity);
        if (!mesh.model || tag.isSkybox) continue;
        for (const auto& sub : mesh.model->getSubMeshes())
            if (sub.materialSlot == kInvalidMaterialSlot) return true;
    }
    return false;
}();

std::shared_ptr<Material> heroMat = defaultMat;
if (needsHeroMaterial)
{
// albedo 是颜色贴图 -> sRGB；normal / metalRoughness 是数据贴图 -> UNORM。
// 只在真的用得到时才加载，避免 Sponza 场景白白吃掉 48MB 显存。
matSys.loadTexture(basePath + "Models/DamagedHelmet/Default_albedo.jpg",
*vulkanDevice, renderer->getCommandPool(), /*srgb=*/true);
matSys.loadTexture(basePath + "Models/DamagedHelmet/Default_normal.jpg",
*vulkanDevice, renderer->getCommandPool(), /*srgb=*/false);
matSys.loadTexture(basePath + "Models/DamagedHelmet/Default_metalRoughness.jpg",
*vulkanDevice, renderer->getCommandPool(), /*srgb=*/false);

heroMat = matSys.getOrCreateMaterial("DamagedHelmet");
heroMat->albedoMap = matSys.getTexture(basePath + "Models/DamagedHelmet/Default_albedo.jpg");
heroMat->normalMap = matSys.getTexture(basePath + "Models/DamagedHelmet/Default_normal.jpg");
heroMat->metallicRoughnessMap = matSys.getTexture(basePath + "Models/DamagedHelmet/Default_metalRoughness.jpg");
matSys.buildMaterialDescriptor(heroMat, *descriptorManager);
}

// 只给"子网格没有材质"的物体指定整体材质；glTF 物体原样跳过
for (entt::entity entity : registry.view<MeshComponent, RenderTagComponent>())
{
    const auto& mesh = registry.get<MeshComponent>(entity);
    const auto& tag = registry.get<RenderTagComponent>(entity);
    if (!mesh.model) continue;

    bool hasPerSubMeshMaterial = true;
    for (const auto& sub : mesh.model->getSubMeshes())
        if (sub.materialSlot == kInvalidMaterialSlot) { hasPerSubMeshMaterial = false; break; }
    if (hasPerSubMeshMaterial) continue;

    MaterialComponent& materialComp = registry.get_or_emplace<MaterialComponent>(entity);
    materialComp.material = tag.isSkybox ? defaultMat : heroMat;
    materialComp.materialSetIndex = materialComp.material->descriptorSetIndex;
}

std::cout << "[Tiny] 材质就绪，描述符槽位占用 "
<< descriptorManager->getMaterialSlotUsed() << "/"
<< descriptorManager->getMaterialSlotCapacity() << "\n";
}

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

// P8-1 第二步（决策 145）：这三个 setter 只往注册表写值，生效点统一在
// applyEngineCVars() 与装配后的注入块里读注册表。此前它们各自还持有一个 Requested
// 字段并靠注入块转发 —— 那条链在决策 144 出过「--scene 重建场景把开关打回缺省」的事故。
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

// 决策 129：CVar 表先落这几项（P6 的三个分析开关），验证「一条入口、五处同步」可行。
// 其余开关按同样形状陆续迁过来：注册一行、dispatch 一行，就不再需要各自的命令行解析分支。
void FirstApp::registerEngineCVars()
{
    auto& registry = tiny::cvar::Registry::instance();
    // 决策 130 复核：下限放到 0，保留旧哨兵语义（<= 1 交给 GeometrySystem 回落到缺省 128）。
    registry.registerFloat("r.meshlet.lodBase", 128.0, 0.0, 8192.0,
                           "LOD 0 对应的屏幕半径（像素）；越大越早切到粗层，缺省 128，0 表示用缺省");
    registry.registerBool("r.meshlet.cheapFrag", false,
                          "几何耗时归因：meshlet 片元只写常量，用来隔离「片元着色」与「附件写」");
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
    registry.registerBool("r.ui.panels", true,
                          "内置 ImGui 面板；关掉后可采到无 UI 的纯 3D 窗口截图（决策 134）");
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
    registry.registerBool("r.gpuscene.noMergedBuffers", false,
                          "P2 对照臂：逐模型独立缓冲（决策 108 的倍率基准，等价旧 --no-merged-buffers）");
    registry.registerBool("r.render.passCull", false,
                          "T-05：Pass 剔除（本引擎暂无「输出无人读」的 Pass，缺省关，供实验）");
    registry.registerBool("r.render.passCullDryRun", false, "T-05：只打印会被剔除的 Pass，不真的跳过");
    registry.registerBool("r.render.noAsyncSplit", false, "T-07：不给渲染图第二段图形命令缓冲，退回单次提交");
    registry.registerBool("r.render.noSingleFrameTargets", false,
                          "T-04b：关掉「同帧目标合成一张」，跨帧目标重叠两个帧槽");
    registry.registerBool("r.render.noBloom", false, "旧 --no-bloom：只给主视图关 Bloom（决策 152 迁移）");
    registry.registerBool("r.render.bloom", false, "旧 --bloom：强制打开 Bloom（场景里没有 Bloom 组件时也开）");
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

// 决策 130 复核：删掉 setCVar —— 它没有调用点（解析期 app 还没构造），而且只映射 3 个名字，
// 与 applyEngineCVars() 形成第二份「名字 -> 生效点」表，正是决策 129 要消灭的重复。
// 单一映射点保留在 applyEngineCVars()。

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

int FirstApp::runHeadlessSelfTest(int frames)
{
	// TM-16：--print-assets 在自检模式下也要能看（--print-assets 会继续跑，
	// 所以配 --selftest N 是最方便的用法；这里补一次同样的输出）。
	if (diagnosticsOptions.printAssets)
	{
		tiny::assetpath::print(stdout);
		tiny::hotreload::report(stdout);
	}

	// TM-17：--print-events 打 latched 事件的当前值与订阅者数量。
	if (diagnosticsOptions.printEvents)
		tiny::events::print(stdout);


	// 自检路径也要能带编辑器跑（--editor --selftest 是无头验证编辑器 UI 的唯一手段）。
	if (editorRequested && !editorLayer)
		initEditor();

	// 编辑器在真实场景上跑一次"创建/撤销/重做"。
	// 必须在场景加载完之后、开始跑帧之前。
	if (editorLayer && !editorLayer->selfTestWithScene())
		throw std::runtime_error("editor scene selfTest failed");
	// 固定帧率推进，不依赖窗口事件循环 —— 这样"关掉某个 Pass 之后验证层是否干净"
	// 也能进自动化回归，而不需要有人去点一下 UI。
	// 每帧仍然走完整的 update + render，包括 ImGui 构建与提交、present。
	suppressAutoSave = true;   // 自检会故意关掉 Pass，别把结果写进用户配置

	if (!jobSystem->selfTest())
		throw std::runtime_error("JobSystem selfTest failed");
	if (!Scene::selfTest())
		throw std::runtime_error("Scene ECS/spatial selfTest failed");

	// 整理+还债：RenderGraph 的跨帧 Pass 开关是纯逻辑，不依赖设备，
	// 所以先把匹配规则本身证伪，再靠帧循环后的簿记断言确认真的生效。
	if (!renderGraphSwitchboardSelfTest())
		throw std::runtime_error("RenderGraph setPassEnabled selfTest failed");

	// P4-1：稀疏页分配器的纯逻辑自检 —— 线性分配 / FIFO 复用 / 版本号 / 脏页去重 / 无泄漏。
	// P4-2：图集/页表/HZB 的布局算术（纯整数，不需要设备）。
	if (!VirtualShadowMap::selfTest())
		throw std::runtime_error("VirtualShadowMap selfTest failed");

	if (!tiny::SparsePageAllocator::selfTest())
		throw std::runtime_error("SparsePageAllocator selfTest failed");
	// --page-alloc-selftest：压力自检（随机 20 万次分配/释放，与独立口径逐项对账）。
	if (diagnosticsOptions.pageAllocSelftest &&
		!tiny::SparsePageAllocator::stressTest(200000u, tiny::SparsePageAllocator::kDefaultPageCount, true))
		throw std::runtime_error("SparsePageAllocator stressTest failed");
	// F6：级联阴影的数学自检（split 递增、角点落在裁剪体内、远处被剔除）。
	if (!ShadowPass::selfTest())
		throw std::runtime_error("ShadowPass selfTest failed");

	// ②：GPU breadcrumbs 的纯逻辑自检 —— 槽位映射、标记编解码往返、名字截断。
	if (!Breadcrumbs::selfTest())
		throw std::runtime_error("Breadcrumbs selfTest failed");

	// TM-03/TM-04：环形临时表与对象池的纯逻辑自检 —— 环轮转生死线、跨环不串、池回收。
	if (!tiny::containers::selfTest())
		throw std::runtime_error("Containers selfTest failed");

	// TM-06：管线状态字对语义字段敏感（漏一个字段 = 两条不同管线被判成同一条）。
	if (!tiny::pipelinestats::selfTest())
		throw std::runtime_error("PipelineStats selfTest failed");

	// TM-07：暂存区的对齐与扩容判据（纯算术，不需要 Device）。
	if (!tiny::ScratchArena::selfTest())
		throw std::runtime_error("ScratchArena selfTest failed");

	// TM-08：别名报告的生命周期装箱判据（纯逻辑：重叠不能合并、形状不同不能合并）。
	if (!tiny::aliasreport::selfTest())
		throw std::runtime_error("AliasReport selfTest failed");

	// T-10：帧统计的帧边界与冗余绑定判定（纯计数器，不需要 Device）。
	if (!tiny::framestats::selfTest())
		throw std::runtime_error("FrameStats selfTest failed");
{
// T-08：持久场景的稳定编号自检（同 key 同编号）。
tiny::GpuScene probeScene(*vulkanDevice);
if (!probeScene.selfTest())
throw std::runtime_error("GpuScene selfTest failed");
}

	// T-09：管线绑定缓存的记账与失效判定（纯账本，不碰 Vulkan）。
	if (!tiny::statecache::selfTest())
		throw std::runtime_error("StateCache selfTest failed");

	// T-04 的前置尺子：资源创建计数与显存采样的帧边界（纯计数器，不需要 Device）。
	if (!tiny::resourcestats::selfTest())
		throw std::runtime_error("ResourceStats selfTest failed");
		if (!tiny::queuestats::selfTest()) throw std::runtime_error("QueueStats selfTest failed");

	// CLI 选项表的单一来源：分组非空、开关不重复、必含新增项。
	// 萤火虫：布点确定、范围合法、呼吸不灭（纯算术，先在这里证伪）。
	if (!Fireflies::selfTest())
		throw std::runtime_error("Fireflies selfTest failed");

	if (!tiny::cli::selfTest())
		throw std::runtime_error("CliCatalog selfTest failed");

	// TM-16：协议解析 / 失效路径重拼（纯字符串，不需要真文件）。
	if (!tiny::assetpath::selfTest())
		throw std::runtime_error("AssetPath selfTest failed");

	// TM-16：mtime 变化判定的四个边界（首次 / 重复 / 消失 / 复现）。
	if (!tiny::hotreload::selfTest())
		throw std::runtime_error("ShaderReload selfTest failed");

	// TM-19：格式表的名字映射、字节数与能力位映射（纯逻辑，不需要真设备）。
	if (!tiny::formats::selfTest())
		throw std::runtime_error("FormatTable selfTest failed");

	// TM-17：latched 事件（补发 / 退订 / 顺序 / 回调里退订）。
	if (!tiny::events::selfTest())
		throw std::runtime_error("EventBus selfTest failed");

	// TM-18：惰性分配的三条判据组合（纯逻辑，不需要真设备）。
	if (!tiny::transient::selfTest())
		throw std::runtime_error("TransientProbe selfTest failed");

	// F6-02：适应曲线的收敛、单调与夹取都是纯算术。
	if (!AutoExposurePass::selfTest())
		throw std::runtime_error("AutoExposure selfTest failed");

	// TM-13：聚簇的球-盒相交、反投影与切片区间都是纯算术，先在这里证伪。
	if (!LightSources::selfTest())
		throw std::runtime_error("LightSources selfTest failed");
	if (!ClusteredLighting::selfTest())
		throw std::runtime_error("ClusteredLighting selfTest failed");

	// F3：体素世界（建 3x3 chunk、射线打地、挖一格、放回、地面高度）。
	if (!voxel::selfTest())
		throw std::runtime_error("Voxel mesh selfTest failed");
	if (!scene->voxelSelfTest())
		throw std::runtime_error("Voxel scene selfTest failed");

	// UX-19：窗口尺寸要按工作区收敛 —— 1366x768 的笔记本上 1920x1080 会把
	// 状态栏和右下角面板推到屏幕外；150% 缩放下工作区只有 1280x720 更严重。
	{
		int fitWidth = 0;
		int fitHeight = 0;
		computeWindowSize(1280, 720, fitWidth, fitHeight);
		const bool smallScreenFits = fitWidth == 1177 && fitHeight == 662;
		int wideWidth = 0;
		int wideHeight = 0;
		computeWindowSize(2560, 1440, wideWidth, wideHeight);
		const bool wideScreenKeepsDefault = wideWidth == WIDTH && wideHeight == HEIGHT;
		int missingWidth = 0;
		int missingHeight = 0;
		computeWindowSize(0, 0, missingWidth, missingHeight);
		const bool noWorkareaKeepsDefault = missingWidth == WIDTH && missingHeight == HEIGHT;
		if (!smallScreenFits || !wideScreenKeepsDefault || !noWorkareaKeepsDefault)
		{
			std::cout << "[Window] fit selfTest FAIL | 1280x720 -> " << fitWidth << "x" << fitHeight
				<< " 2560x1440 -> " << wideWidth << "x" << wideHeight
				<< " none -> " << missingWidth << "x" << missingHeight << std::endl;
			throw std::runtime_error("window fit selfTest failed");
		}
		std::cout << "[Window] fit selfTest PASS | 1280x720 -> 1177x662, 2560x1440 -> 1920x1080" << std::endl;

		// UX-19：字体与样式的缩放因子 —— 只放大不缩小，上限 3 倍。
		const float scaleOne = computeUiScale(1.0f, 1.0f);
		const float scaleOneHalf = computeUiScale(1.5f, 1.5f);
		const float scaleBelowOne = computeUiScale(0.9f, 0.9f);
		const float scaleTooBig = computeUiScale(4.0f, 4.0f);
		if (scaleOne != 1.0f || scaleOneHalf != 1.5f || scaleBelowOne != 1.0f || scaleTooBig != 3.0f)
		{
			std::cout << "[Window] ui scale selfTest FAIL | 1x1 -> " << scaleOne
				<< " 1.5x1.5 -> " << scaleOneHalf << " 0.9x0.9 -> " << scaleBelowOne
				<< " 4x4 -> " << scaleTooBig << std::endl;
			throw std::runtime_error("ui scale selfTest failed");
		}
		std::cout << "[Window] ui scale selfTest PASS | 1x1 -> 1, 1.5x1.5 -> 1.5, 0.9x0.9 -> 1, 4x4 -> 3" << std::endl;
	}

	// UX-04：致命错误落地文件 —— 真写一次再读回，确认「双击启动看不到控制台」时还有线索。
	{
		std::error_code logEc;
		const std::filesystem::path logDir = std::filesystem::current_path(logEc) / ".tmp";
		std::filesystem::create_directories(logDir, logEc);
		const std::string marker = "startup log selfTest marker";
		const std::string logPath = tiny::writeStartupErrorLog("selfTest", marker, logDir.string());
		std::ifstream logFile(logPath);
		const std::string logText((std::istreambuf_iterator<char>(logFile)), std::istreambuf_iterator<char>());
		if (logPath.empty() || logText.find(marker) == std::string::npos)
			throw std::runtime_error("startup error log selfTest failed");
		std::cout << "[Startup] error log selfTest PASS | " << logPath << std::endl;

		// UX-04：原生 MessageBox 的正文单独自检（不弹模态框，避免卡住回归）。
		const std::string dialogText = tiny::formatStartupErrorMessage("selfTest", marker, logPath);
		const bool dialogHasStage = dialogText.find("阶段：selfTest") != std::string::npos;
		const bool dialogHasReason = dialogText.find(marker) != std::string::npos;
		const bool dialogHasLogPath = dialogText.find(logPath) != std::string::npos;
		const bool dialogHasHelp = dialogText.find("--help") != std::string::npos;
		if (!dialogHasStage || !dialogHasReason || !dialogHasLogPath || !dialogHasHelp)
			throw std::runtime_error("startup error dialog text selfTest failed");
		std::cout << "[Startup] error dialog text selfTest PASS | stage + reason + log path + help hint" << std::endl;
	}

	// D-8：编辑器自检（命令栈 / 删除撤销 / 序列化往返）。
	// 放在场景自检之后：它只依赖 entt 与 JSON，不需要 Vulkan 设备。
	if (!editor::EditorLayer::selfTest())
		throw std::runtime_error("editor selfTest failed");
	std::cout << "[Editor] selfTest PASS | commands + delete-undo + batch delete/duplicate + multi transform + material/render tag + serialization round trip\n";

	const EngineSettings& s = scene->getSettings();
	std::cout << "[SelfTest] 开始，共 " << frames << " 帧，bloom=" << (s.bloomEnabled ? 1 : 0)
		<< " ssao=" << (s.ssaoEnabled ? 1 : 0) << "\n";

	materialStressBaselineUsed = descriptorManager->getMaterialSlotUsed();

	if (screenshotCapture.isEnabled() && screenshotAutoTarget)
		screenshotCapture.setTargetFrame(static_cast<uint64_t>(std::min(frames, 60)));

	const auto benchmarkStart = std::chrono::high_resolution_clock::now();
	const float dt = 1.0f / 60.0f;
	auto setTerrainTestLodScale = [this](float scale)
	{
		for (auto [entity, terrain] :
			 scene->getRegistry().view<TerrainComponent>().each())
		{
			(void)entity;
			terrain.config.lodDistanceScale = scale;
		}
	};
	for (int i = 0; i < frames; ++i)
	{
		// B-03: force a real runtime LOD transition without moving the camera.
		if (diagnosticsOptions.terrainTest && frames >= 20)
		{
			if (i == 3)
				setTerrainTestLodScale(0.01f);
			else if (i == 12)
				setTerrainTestLodScale(1.0f);
		}
		if (resizeTestEnabled)
		{
			switch (i)
			{
			case 5:  glfwSetWindowSize(window, 1280, 720); break;
			case 10: glfwSetWindowSize(window, 800, 600); break;
			case 15: glfwSetWindowSize(window, 1600, 900); break;
			case 20: glfwSetWindowSize(window, WIDTH, HEIGHT); break;
			case 25: setRenderScale(0.5f); break;
			case 35: setRenderScale(1.0f); break;
			case 45: glfwIconifyWindow(window); break;
			case 46: glfwRestoreWindow(window); break;
			default: break;
			}
		}

		if (materialStressEnabled)
			materialStressStep();

		glfwPollEvents();
		if (!handleWindowMaintenance())
		{
			ImGui_ImplGlfw_Sleep(10);
			continue;
		}
		const auto frameStart = std::chrono::high_resolution_clock::now();
		update(dt);
		render(dt);
		TINY_PROFILE_FRAME_MARK();
		const auto frameStop = std::chrono::high_resolution_clock::now();
		// 自检循环走的是这条独立路径，交互循环里的那次 recordFrameTime 不会执行。
		tiny::framestats::recordFrameTime(
			std::chrono::duration<double, std::milli>(frameStop - frameStart).count());
	}

	const auto benchmarkEnd = std::chrono::high_resolution_clock::now();
	const double benchmarkSeconds = std::chrono::duration<double>(benchmarkEnd - benchmarkStart).count();
	if (benchmarkSeconds > 0.0)
	{
		std::cout << "[SelfTest] performance: " << frames << " frames in "
			<< benchmarkSeconds << " s (" << (frames / benchmarkSeconds) << " FPS)\n";
		const RenderTelemetry& perfTelemetry = scene->getTelemetry();
		std::cout << "[SelfTest] telemetry: draw calls " << perfTelemetry.drawCalls
			<< " | desc binds " << perfTelemetry.descriptorBinds
			<< " | triangles " << perfTelemetry.triangles
			<< " | vertices " << perfTelemetry.vertices << std::endl;
	}

// P6 分母：GPU 剔除那一臂由 GPU 写命令、CPU 不回读，[SelfTest] telemetry 数不到它，
// 所以单独读一次计数缓冲与命令表（两者都在 host-visible 内存里，不额外做拷贝）。
// 读的是该帧槽上一次提交的值（最后一帧或倒数第二帧），统计口径够用。
if (meshletRenderRequested && geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
{
uint32_t meshletCommands = 0u;
uint32_t meshletTriangles = 0u;
uint32_t meshletInstances = 0u;
uint32_t meshletVertexSlots = 0u;
if (geometryPassPtr->getGeometrySystem()->meshletSubmittedStats(
meshletCommands, meshletTriangles, &meshletInstances, &meshletVertexSlots))
{
// 决策 114：口径全部来自 GPU 命令表与剔除状态，不再拿命令条数冒充簇数、
// 也不再按「命令数 × 64」猜顶点槽数（run 臂只有 1 条命令时那套读数是假的）。
std::cout << "[meshlet] draw commands " << meshletCommands
<< " | visible clusters " << geometryPassPtr->getGeometrySystem()->meshletEmittedClusterCount()
<< " | triangles " << meshletTriangles
<< " | vertex slots " << meshletVertexSlots
<< " | instances " << meshletInstances << std::endl;
}
}

// F2-a：流送统计。飞行时相机跨过多个 chunk 边界，加载与卸载都必须发生；
// 原地不动时 chunk 数应当刚好填满环形（(2r+1)^2）。
if (streamingWorldEnabled)
{
	const uint32_t chunks = static_cast<uint32_t>(scene->getStreamingTerrainChunkCount());
	std::cout << "[Streaming] chunks=" << chunks
		<< " loaded=" << scene->getStreamingChunksLoadedTotal()
		<< " unloaded=" << scene->getStreamingChunksUnloadedTotal()
		<< " budgetHits=" << scene->getStreamingBudgetHits()
		<< " maxUpdateMs=" << scene->getMaxStreamingUpdateMs() << std::endl;
	const uint32_t expected = static_cast<uint32_t>(
		(2 * streamingWorldRadius + 1) * (2 * streamingWorldRadius + 1));
	// A generation budget can legitimately keep the ring from filling within a
	// short run: the hits prove the scheduler deferred work, not that chunks
	// failed to load. Only demand a full ring when nothing was deferred.
	if (!streamingFlyEnabled && scene->getStreamingBudgetHits() == 0 && chunks != expected)
		throw std::runtime_error("streaming world did not fill its ring");
	if (!streamingFlyEnabled && chunks == 0)
		throw std::runtime_error("streaming world loaded no chunks");
	if (streamingFlyEnabled && scene->getStreamingChunksUnloadedTotal() == 0u)
		throw std::runtime_error("streaming world never unloaded a chunk while flying");
}

	// F2-c：浮动原点统计。rebase 由 Scene::update 在相机超过阈值时触发。
	if (streamingWorldEnabled)
	{
		const float threshold = scene->getSettings().originRebaseThreshold;
		const glm::dvec3 origin = scene->getWorldOrigin();
		std::cout << "[Origin] stats | rebases=" << scene->getOriginRebaseCount()
			<< " origin=(" << origin.x << ", " << origin.y << ", " << origin.z
			<< ") maxLocal=" << scene->getMaxLocalCameraDistance()
			<< " threshold=" << threshold << std::endl;
		// 关掉 rebase 时相机本来就会一直往外走，这两条只对启用状态成立。
		if (scene->getSettings().originRebaseEnabled)
		{
			const float travel = static_cast<float>(streamingFlyTravel);
			if (streamingFlyEnabled && travel > threshold * 2.0f &&
				scene->getOriginRebaseCount() == 0u)
				throw std::runtime_error("origin rebase never triggered while flying");
			if (scene->getMaxLocalCameraDistance() > threshold + 128.0f)
				throw std::runtime_error("origin rebase let the camera drift too far");
		}
	}

	if (materialStressEnabled && materialStressPendingSlot != kInvalidMaterialSlot)
	{
		descriptorManager->releaseMaterialSet(materialStressPendingSlot);
		materialStressPendingSlot = kInvalidMaterialSlot;
	}

	vkDeviceWaitIdle(vulkanDevice->getDevice());
	if (materialStressEnabled)
	{
		descriptorManager->collectMaterialGarbage();
		const uint32_t usedAfter = descriptorManager->getMaterialSlotUsed();
		if (usedAfter != materialStressBaselineUsed || descriptorManager->getPendingMaterialReleaseCount() != 0)
			throw std::runtime_error("TD04 material slot stress leaked or failed to retire slots");
		std::cout << "[TD04] material slot stress PASS: cycles=" << materialStressCycles
			<< " used_before=" << materialStressBaselineUsed
			<< " used_after=" << usedAfter
			<< " max_pending=" << materialStressMaxPending
			<< " capacity=" << descriptorManager->getMaterialSlotCapacity() << "\n";
	}

	// 整理+还债：Pass 开关的簿记断言。默认配置下 Geometry 必须真的录进这一帧，
	// 且同一帧内不允许既算执行又算跳过。这条断言保护的是「清单与实际录制一致」
	// 这个契约，而不是某个具体 Pass 的可见性。
	{
		const std::vector<std::string>& executed = renderGraph->getLastFrameExecutedPasses();
		const std::vector<std::string>& skipped = renderGraph->getLastFrameSkippedPasses();
		const bool geometryExecuted = std::find(executed.begin(), executed.end(), std::string("Geometry")) != executed.end();
		bool overlap = false;
		for (const std::string& name : skipped)
			overlap = overlap || std::find(executed.begin(), executed.end(), name) != executed.end();
		if (!geometryExecuted || overlap || renderGraph->wasPassSkippedLastFrame("Geometry"))
			throw std::runtime_error("RenderGraph pass bookkeeping selfTest failed");
		std::cout << "[RenderGraph] pass bookkeeping selfTest PASS | executed=" << executed.size()
			<< " skipped=" << skipped.size() << std::endl;
	}
	std::cout << "[SelfTest] 完成 " << frames << " 帧（验证层不再写 stderr；见 [Validation] 摘要 / --validation-jsonl）\n";
	return 0;
}

// ---------------------------------------------------------------------------
// 场景编辑器接入（--editor）
//
// 三条边界，改动前请先读：
//   1. 编辑器只拿到 EngineServices 的回调与只读指针，拿不到 vkDevice 之类的对象，
//      所以它不可能绕过渲染图直接提交 GPU 命令。
//   2. 关掉 --editor 时这条路径完全不执行：不分配、不注册回调、不多跑一次 ImGui 窗口。
//   3. 场景仍由 Scene 拥有并照常被 RenderPipeline 渲染。编辑器只改数据，不碰渲染。
// ---------------------------------------------------------------------------
namespace
{
// 视口尺寸要连续这么多帧不变才真正重建纹理（防抖窗口）。
// 2 帧 ≈ 33ms：用户松手后几乎立刻生效，但足以吸收拖拽期间的抖动。
constexpr uint64_t kViewportSettleFrames = 2;

// Win32 文件对话框的 filter 串用 '|' 分段（ImGui 风格），
// 这里转成 Win32 要求的 '\0' 分段 + 双空字符结尾。
std::wstring buildFilterBlock(const char* filter)
{
    const int len = MultiByteToWideChar(CP_UTF8, 0, filter, -1, nullptr, 0);
    std::wstring wide(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1)
        MultiByteToWideChar(CP_UTF8, 0, filter, -1, wide.data(), len);

    std::wstring block;
    block.reserve(wide.size() + 2);
    for (wchar_t ch : wide)
        block.push_back(ch == L'|' ? L'\0' : ch);
    block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

std::wstring toWide(const char* text)
{
    const int len = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    std::wstring wide(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1)
        MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), len);
    return wide;
}

std::string fromWide(const wchar_t* text)
{
    const int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(len > 0 ? len - 1 : 0, '\0');
    if (len > 1)
        WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), len, nullptr, nullptr);
    return out;
}
} // namespace

// ---------------------------------------------------------------------------
// TD-09：编辑器离屏视口的资源生命周期
//
// 为什么格式必须和交换链一致：present.frag 里手写了 gamma 编码（pow 1/2.2），
// 它假设目标格式是 UNORM。视口纹理如果换成 SRGB 格式，硬件会在写入时再编码一次，
// 编辑器里看到的画面就会比运行时模式亮一档 —— 这种差异极难归因，所以直接复用同一格式。
// ---------------------------------------------------------------------------
void FirstApp::createEditorViewportTextures(VkExtent2D extent)
{
if (extent.width == 0 || extent.height == 0)
return;

vkDeviceWaitIdle(vulkanDevice->getDevice());

// 先摘掉 ImGui 对视口纹理的引用。
// 尺寸一变，底层 imageView 会被重建，旧描述符立刻变成悬空句柄。
removeEditorViewportImGuiTextures();

for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
{
RenderGraph::TextureDesc desc;
desc.name = "EditorViewport.Frame" + std::to_string(frame);
desc.format = vulkanSwapchain->getSwapChainImageFormat();
desc.extent = extent;
// 既当渲染目标（PresentPass 写）又被采样（ImGui 读）。
// TRANSFER_SRC 是给 --screenshot-viewport 用的：没有它
// vkCmdCopyImageToBuffer 会直接报 VUID-vkCmdCopyImageToBuffer-srcImage-00186。
// 加一个 usage 位不产生任何额外内存，所以无条件带上，不做条件编译。
desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
| VK_IMAGE_USAGE_SAMPLED_BIT
| VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

// 【必须原地 resize，不能每次 createTexture】
// createTexture 会在渲染图的资源表里**新增**一个条目，旧条目要等渲染图析构
// 才释放。拖拽缩放窗口时每秒会重建几十次，等于每秒泄漏几十张全屏纹理
// （1300x861x4B ≈ 4.5MB/张），几秒钟就能把显存吃光。
// resizeOwnedTexture 是 TD-03 提供的原地重建接口，handle 保持不变。
if (!renderResources->editorViewport[frame].valid())
{
if (g_singleFrameTargets && frame > 0 && renderResources->editorViewport[0].valid())
renderResources->editorViewport[frame] = renderResources->editorViewport[0];
else
renderResources->editorViewport[frame] = renderGraph->createTexture(desc);
}
else
renderGraph->resizeOwnedTexture(renderResources->editorViewport[frame], extent);
}

// ImGui 采样用的 sampler：线性过滤 + clamp。
// 视口是被整体缩放显示的一张图，不需要 mip。
if (editorViewportSampler == VK_NULL_HANDLE)
{
VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
si.magFilter = VK_FILTER_LINEAR;
si.minFilter = VK_FILTER_LINEAR;
si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
si.maxAnisotropy = 1.0f;
if (vkCreateSampler(vulkanDevice->getDevice(), &si, nullptr, &editorViewportSampler) != VK_SUCCESS)
throw std::runtime_error("editor viewport sampler creation failed");
}

// 重新注册成 ImGui 纹理。
// 布局写死 SHADER_READ_ONLY_OPTIMAL —— UiCompositePass 里声明了 read，
// 渲染图会保证 ImGui 真正绘制时它确实处于这个布局。
for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
{
editorViewportImGuiSets[frame] = ImGui_ImplVulkan_AddTexture(
editorViewportSampler,
renderGraph->getView(renderResources->editorViewport[frame]),
VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

renderResources->editorViewportExtent = extent;
renderResources->editorViewportEnabled = true;
editorViewportTexturesCreated = true;

// 叠加层建管线要用的附件格式：颜色 = 视口纹理格式，深度 = G-Buffer 深度格式。
// 第一次进入编辑器时补调一次 init()（构造期 initAll 时编辑器还没启用）。
renderResources->editorViewportFormatHint = vulkanSwapchain->getSwapChainImageFormat();
renderResources->depthFormatHint = gBuffers[0]->getDepth().format;
if (editorOverlayPassPtr != nullptr && !editorOverlayInitialized)
{
editorOverlayPassPtr->init();
editorOverlayInitialized = true;
}

std::cout << "[TD09] Editor viewport " << extent.width << "x" << extent.height
<< " (offscreen, " << kFramesInFlight << " slots)\n";
}

void FirstApp::removeEditorViewportImGuiTextures()
{
for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
{
if (editorViewportImGuiSets[frame] != VK_NULL_HANDLE)
{
ImGui_ImplVulkan_RemoveTexture(editorViewportImGuiSets[frame]);
editorViewportImGuiSets[frame] = VK_NULL_HANDLE;
}
}
}

void FirstApp::destroyEditorViewportTextures()
{
if (!editorViewportTexturesCreated)
return;

// 先摘 ImGui 描述符，再让纹理失效 —— 反过来的话 ImGui 会持有悬空 imageView。
removeEditorViewportImGuiTextures();

// 渲染图没有"销毁单个纹理"的接口（它的资源都是整帧生命周期），
// 这里只把 handle 置空让 addToGraph 走回退路径；内存由渲染图析构时统一释放。
for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
renderResources->editorViewport[frame] = RenderGraph::TextureHandle{};

renderResources->editorViewportEnabled = false;
renderResources->editorViewportExtent = VkExtent2D{ 0, 0 };
editorViewportTexturesCreated = false;
}

void FirstApp::initEditor()
{
    editor::EngineServices services;
    services.scene = scene.get();
    services.registry = &scene->getRegistry();
    services.settings = &scene->getSettings();

    services.saveConfig = [this] { saveConfig(); };
    services.reloadConfig = [this] { loadConfig(); };

    // 编辑器不直接碰 swapchain / G-Buffer，只表达"需要重建渲染目标"的意图。
    services.requestRenderTargetResize = [this]
    {
        recreateRenderTargets(getDesiredRenderExtent());
    };

    services.pushLog = [](const std::string&) { /* 预留：接引擎日志流 */ };

    // 标题由编辑器算（含未保存标记），引擎只负责落到窗口上。
    services.setWindowTitle = [this](const std::string& title)
    {
        if (window == nullptr || title.empty())
            return;
        glfwSetWindowTitle(window, title.c_str());
    };

    // 退出也走编辑器的确认流程：确认后编辑器主动请求关闭。
    services.requestExit = [this]
    {
        if (window != nullptr)
            glfwSetWindowShouldClose(window, GLFW_TRUE);
    };

    services.openFileDialog = [](const char* filter, const char* title,
                                 const std::string& initialPath) -> std::string
    {
        const std::wstring filterBlock = buildFilterBlock(filter);
        const std::wstring wideTitle = toWide(title);

        wchar_t buffer[MAX_PATH] = { 0 };
        std::wstring initialDir;
        if (!initialPath.empty())
        {
            const std::filesystem::path requested(initialPath);
            std::error_code pathError;
            if (std::filesystem::is_directory(requested, pathError))
            {
                initialDir = requested.wstring();
            }
            else if (requested.has_filename())
            {
                const std::wstring fileName = requested.filename().wstring();
                wcsncpy_s(buffer, MAX_PATH, fileName.c_str(), _TRUNCATE);
                initialDir = requested.parent_path().wstring();
            }
            else
            {
                initialDir = requested.wstring();
            }
        }

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = filterBlock.c_str();
        ofn.lpstrFile = buffer;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrTitle = wideTitle.c_str();
        if (!initialDir.empty())
            ofn.lpstrInitialDir = initialDir.c_str();
        ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

        if (!GetOpenFileNameW(&ofn))
            return {};
        return fromWide(buffer);
    };

    services.saveFileDialog = [](const char* filter, const char* title,
                                 const std::string& initialPath) -> std::string
    {
        const std::wstring filterBlock = buildFilterBlock(filter);
        const std::wstring wideTitle = toWide(title);

        wchar_t buffer[MAX_PATH] = { 0 };
        std::wstring initialDir;
        if (!initialPath.empty())
        {
            const std::filesystem::path requested(initialPath);
            std::error_code pathError;
            if (std::filesystem::is_directory(requested, pathError))
            {
                initialDir = requested.wstring();
            }
            else if (requested.has_filename())
            {
                const std::wstring fileName = requested.filename().wstring();
                wcsncpy_s(buffer, MAX_PATH, fileName.c_str(), _TRUNCATE);
                initialDir = requested.parent_path().wstring();
            }
            else
            {
                initialDir = requested.wstring();
            }
        }

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = filterBlock.c_str();
        ofn.lpstrFile = buffer;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrTitle = wideTitle.c_str();
        if (!initialDir.empty())
            ofn.lpstrInitialDir = initialDir.c_str();
        ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
        ofn.lpstrDefExt = L"json";

        if (!GetSaveFileNameW(&ofn))
            return {};
        return fromWide(buffer);
    };
    // 编辑器只"报尺寸"，引擎在帧首统一重建 —— 不能在 UI 构建期做，
    // 那时命令缓冲已在录制，vkDeviceWaitIdle 会死锁。
    services.requestViewportSize = [this](uint32_t width, uint32_t height)
    {
        const VkExtent2D requested{ width, height };
        if (requested.width != pendingEditorViewportExtent.width ||
                requested.height != pendingEditorViewportExtent.height)
        {
                pendingEditorViewportExtent = requested;
        }
        // 每次上报都刷新时间戳 —— 防抖靠它判断"尺寸还在变"。
        viewportRequestFrame = viewportDebounceClock;
    };

    // 视口纹理的 ImGui 句柄。按 frame slot 各一张，因为两帧在飞时
    // 第 N+1 帧写视口会覆盖 GPU 仍在采样的第 N 帧内容。
    services.getViewportTextureId = [this](uint32_t frameSlot) -> ImTextureID
    {
        if (!editorViewportTexturesCreated || frameSlot >= kFramesInFlight)
            return (ImTextureID)0;
        return (ImTextureID)(uintptr_t)editorViewportImGuiSets[frameSlot];
    };

    editorLayer = std::make_unique<editor::EditorLayer>();
    editorLayer->initialize(services, std::string(TINY_RESOURCE_DIR) + "Scenes/main.scene.json");
    if (diagnosticsOptions.runtimeMode)
        editorLayer->startInRuntimeMode();

    // 先按窗口尺寸建一张，之后由编辑器的布局回调纠正成真实视口大小。
    {
        const VkExtent2D swapExtent = vulkanSwapchain->getSwapChainExtent();
        createEditorViewportTextures(swapExtent);
    }

    // 切换到离屏输出：PresentPass 写视口纹理、不再叠 ImGui；
    // UiCompositePass 负责把 ImGui（含视口图片）画到交换链。
    presentPassPtr->setRenderImGui(false);
    if (uiCompositePassPtr != nullptr)
        uiCompositePassPtr->setImGuiSystem(imguiSystem.get());

    std::cout << "[Editor] scene editor enabled (--editor)\n";
}

void FirstApp::shutdownEditor()
{
    // 顺序很重要：先摘掉 ImGui 对视口纹理的引用，再销毁编辑器，
    // 最后才轮到 ImGuiSystem 自己析构。
    destroyEditorViewportTextures();
    if (editorViewportSampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(vulkanDevice->getDevice(), editorViewportSampler, nullptr);
        editorViewportSampler = VK_NULL_HANDLE;
    }

    // 编辑器只持有引用，销毁它不会带走 GPU 资源。
    // 在 ~FirstApp 最前面调用，保证它不会晚于 Scene / ImGuiSystem 析构。
    editorLayer.reset();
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

// P8-2：把本帧已经结算好的数字交给统计注册表。加一项只要一行 observe/accumulate，
// HUD 与控制台导出自动跟出来 —— 这是注册表存在的唯一理由。
namespace
{
    void pushFrameStatsToRegistry(const RenderTelemetry& telemetry, float dt)
    {
        tiny::stats::Registry& registry = tiny::stats::Registry::instance();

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

		// P1-2：到达目标帧时请求 RenderDoc 抓帧。
		if (renderDoc.shouldCapture(renderer->getFrameNumber()))
			renderDoc.triggerCapture();

		// beginFrame 已确认本 frame slot 的上一轮 GPU 工作完成，可以安全覆写 UBO。
		const uint32_t frameInFlight = renderer->getCurrentFrameInFlightIndex();
		const EngineSettings& settings = scene->getSettings();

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
		const glm::mat4 currentViewProjection = unjitteredProjection * scene->getCamera().getView();

		GlobalUbo ubo{};
		ubo.projectionView = renderProjection * scene->getCamera().getView();
		ubo.previousProjectionView = hasPreviousViewProjection
			? previousViewProjection
			: currentViewProjection;
		ubo.cameraPos = glm::vec4(scene->getCameraTransform().getTranslation(), 1.0f);
		ubo.lightDirection = scene->getSettings().directionalLightDir;
		ubo.lightColor = scene->getSettings().directionalLightColor;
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

		// 萤火虫：区域内 N 个有形状、有颜色的光源。形状走 ParticlePass 的 billboard，
		// 光照仍走 LightSources —— 两边用同一份采样，光点与它照亮的地面才对得上。
		if (diagnosticsOptions.fireflies > 0 && particlePassPtr != nullptr)
		{
			if (fireflies.empty())
			{
				// 沿视线方向摆，而不是"猜地面高度"：地形网格与体素世界是两套数据，
				// 拿任一套定高都可能把灯埋进山里或浮到海面上。沿视线摆在画面中段，
				// 屏幕上看得到、半径也够照到它后面的地面。
				const glm::mat4 view = scene->getCamera().getView();
				const glm::vec3 forward(view[0][2], view[1][2], view[2][2]);
				const glm::vec3 probe = scene->getCameraTransform().getTranslation() + forward * 25.0f;

				fireflies.configure(diagnosticsOptions.fireflies, probe,
					diagnosticsOptions.firefliesRadius);
			}

			fireflyClock += dt;
			fireflies.update(fireflyClock);

			// 光照：萤火虫自己带半径与亮度，直接转成点光源。
			lightSources.clear();
			std::vector<ParticleInstance> fireflyInstances;
			fireflyInstances.reserve(fireflies.size());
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
				fireflyInstances.push_back(instance);
			}

			particlePassPtr->setExtraInstances(std::move(fireflyInstances));
		}
		else if (particlePassPtr != nullptr)
		{
			particlePassPtr->setExtraInstances({});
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

		ubo.clusterParams = glm::vec4(0.0f, 0.1f, 5000.0f, 0.0f);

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
					0.1f, 5000.0f, renderExtent.width, renderExtent.height,
					static_cast<uint32_t>(pointLights.size()));
			}
			else
			{
				clusteredLighting.build(pointLights, scene->getCamera().getView(), unjitteredProjection,
					0.1f, 5000.0f, renderExtent.width, renderExtent.height);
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
					unjitteredProjection, 0.1f, 5000.0f, renderExtent.width, renderExtent.height);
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

			ubo.clusterParams = glm::vec4(1.0f, 0.1f, 5000.0f, 0.0f);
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

			const auto& cascades = shadowPassPtr->getCascades();
			for (uint32_t cascade = 0; cascade < ShadowPass::kCascadeCount; ++cascade)
				ubo.shadowMatrices[cascade] = cascades[cascade].viewProjection;
			ubo.shadowCascadeSplits = glm::vec4(cascades[0].splitDistance,
				cascades[1].splitDistance, cascades[2].splitDistance,
				static_cast<float>(ShadowPass::kCascadeCount));

			ubo.shadowParams = glm::vec4(1.0f / static_cast<float>(ShadowPass::kResolution),
				settings.shadowEnabled ? settings.shadowStrength : 0.0f, 1.5f,
				settings.shadowEnabled ? 1.0f : 0.0f);
			// P4-4e：CSM 退出默认路径之后，那三张级联深度图这一帧根本没被渲染过
			// （布局仍是 SHADER_READ_ONLY，内容无意义），所以着色器要整条跳过 CSM
			// 采样、直接用 VSM 的结果。y 是 shadowFilterParams 里一直空着的保留位。
			ubo.shadowFilterParams.y = settings.csmEnabled ? 1.0f : 0.0f;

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

		memcpy(uboMapped[frameInFlight], &ubo, sizeof(ubo));
		// 持久映射的 UBO 不保证落在 HOST_COHERENT 内存，必须显式 flush，
		// 否则 GPU 可能读到上一帧的旧数据（对 non-coherent 堆是未定义行为）。
		// vmaFlushAllocation 对 coherent 内存是空操作，可以无条件调用。
		vmaFlushAllocation(vulkanDevice->getVmaAllocator(),
			globalUboAllocations[frameInFlight], 0, sizeof(ubo));

		// C1：开关在运行时变化时重新绑定 binding12。关闭平面反射后若还留着
		// 反射纹理，该纹理本帧没有 Pass 写入/转换布局，验证层会报 40 条错误。
		const bool reflectionWanted = settings.waterEnabled && settings.waterPlanarReflection &&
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
		if (reflectionPassPtr != nullptr)
			reflectionPassPtr->prepareFrame(ubo, scene->getCamera().getView(),
				unjitteredProjection, settings.waterLevel);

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
		// 决策 139：抖动后的投影必须递给 meshlet 路径 —— 否则它的几何是整屏唯一不抖的，
		// 速度也恒为 0（静态相机下相邻两帧的未抖动 MVP 完全相同）。
		frameInfo.renderProjectionMatrix = renderProjection;

// F6-02：读回两帧前的亮度统计并推进曝光。必须在 endFrame 之前 ——
// Present 用的是本帧算出来的这个值。
// T-06：这些交接值不再挂到 FrameInfo 上，直接进图级黑板交给消费方。
float exposureOverride = 0.0f;
if (autoExposurePassPtr != nullptr && diagnosticsOptions.autoExposure)
exposureOverride = autoExposurePassPtr->update(frameInFlight, dt);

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
		pushFrameStatsToRegistry(scene->getTelemetry(), dt);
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

void FirstApp::finalizeDiagnostics()
{
    if (diagnosticsFinalized) return;
    diagnosticsFinalized = true;

    // 必须在 vkDeviceWaitIdle 之后调用：先读回最后几帧的 GPU 计时，再销毁
    // query pool / staging buffer（此时 device 仍有效）。守卫用的状态必须在
    // destroy() 之前取，否则会被清零而失去意义。
    const bool gpuTimingWasEnabled = gpuTimer.isEnabled();
    const bool screenshotWasEnabled = screenshotCapture.isEnabled();
    const uint32_t gpuTimingQueries = gpuTimer.queryPoolCount();
    const uint32_t screenshotBytes = screenshotCapture.stagedBytes();

#ifdef TINY_ENABLE_GPU_TIMING
    if (gpuTimer.isEnabled())
    {
        gpuTimer.finalize();
        if (gpuTimer.writeCsv(diagnosticsOptions.gpuTimingCsvPath))
            std::cout << "[Diag] gpu_timing.csv written: " << diagnosticsOptions.gpuTimingCsvPath
                      << " (" << gpuTimer.sampleCount() << " samples)\n";
    }
#endif
    gpuTimer.destroy();
    screenshotCapture.destroy();
    renderDoc.destroy();
    gpuProfiler.destroy();

    // 管线统计要在 device 销毁之前打印：数字在启动阶段就固定了，
    // 但缓存字节数与退出时的落盘必须分开看（这里只报载入量）。
    if (diagnosticsOptions.statsPipelines)
        tiny::pipelinestats::report();

    // TM-07：暂存区统计同样要在 device 还活着时打印（数字来自 VMA 分配信息）。
    if (diagnosticsOptions.statsScratch)
        vulkanDevice->getScratch().report();

    // TM-08：别名报告是纯 CPU 数据（最后一帧的清单），打印时机没有设备依赖。
    if (diagnosticsOptions.aliasReport)
        tiny::aliasreport::report();

    // F6-02：自动曝光的落点。开着才打 —— 没开时曝光值根本没被算过。
    if (diagnosticsOptions.autoExposure && autoExposurePassPtr != nullptr)
    {
        std::printf("[Exposure] 平均亮度 %.4f | 采样 %u | 曝光 %.3f（场景设置 %.3f）\n",
            static_cast<double>(autoExposurePassPtr->lastAverageLuminance()),
            autoExposurePassPtr->lastSampleCount(),
            static_cast<double>(autoExposurePassPtr->currentExposure()),
            static_cast<double>(scene->getSettings().exposure));
    }

    // TM-10：准备 / 录制各自的每帧耗时。渲染图此刻还活着，统计才有内容。
    if (diagnosticsOptions.statsRenderGraph)
        renderGraph->reportPrepareStats();

    // T-10：每帧屏障条数与管线绑定 / 冗余绑定。这是 P0 度量基线的另一半 ——
    // 「屏障少 25%」「状态切换少 40%」这两个验收门槛都从这三行数字起算。
    // P8-3：--viewext-list 打印扩展、订阅与 6 个钩子的调用计数。
    if (diagnosticsOptions.viewExtensionList)
        std::cout << viewExtensions.listReport() << std::flush;

    // P8-2：--stats-registry 把注册表整表打出来（HUD 之外的第二条读取路径）。
    if (diagnosticsOptions.statsRegistry)
    {
        const auto& entries = tiny::stats::Registry::instance().entries();
        std::cout << "[statreg] entries=" << entries.size() << "\n";
        std::string lastGroup;
        for (const tiny::stats::Entry& entry : entries)
        {
            if (entry.group != lastGroup)
            {
                lastGroup = entry.group;
                std::cout << "  [" << entry.group << "]\n";
            }
            std::cout << "    " << entry.name << " = " << entry.value << " " << entry.unit
                      << "  (avg " << entry.average << ", peak " << entry.peak
                      << ", frames " << entry.frames << ", " << tiny::stats::kindName(entry.kind) << ")\n";
        }
    }

    if (diagnosticsOptions.statsFrame)
    {
        tiny::framestats::report();
if (geometryPassPtr != nullptr)
geometryPassPtr->getSceneGpuBatch()->getGpuScene().report();

        // T-04 的判据：稳定态每帧创建 0 次、显存 first/last/peak 贴在一起。
        tiny::resourcestats::report();
        if (diagnosticsOptions.statsQueue) tiny::queuestats::report();
        renderGraph->reportRenderTargetPool();

		renderGraph->reportPassCulling();
        // T-09：管线绑定缓存省掉了多少条 vkCmdBindPipeline。
        tiny::statecache::report();

        // P2 的入场读数：组级剔除现在能到多少（实例级剔除之后要对比这一行）。
        if (geometryPassPtr != nullptr && geometryPassPtr->getSceneGpuBatch() != nullptr)
            geometryPassPtr->getSceneGpuBatch()->logCullSummary();
    }
    // TM-13：聚簇构建的统计（使用簇数 / 最大簇 / 因每簇上限丢弃的灯数）。
    if (diagnosticsOptions.statsClusters)
    {
		if (diagnosticsOptions.clusteredGpuBuild)
		{
			// GPU 建簇时 CPU 侧不建表，簇数/最大簇这些统计没有意义 —— 别打 0 骗人。
			std::printf("[Clusters] 建簇=GPU（每帧一次 dispatch）| 灯 %zu 盏（半径 %.0f m）\n",
				lightSources.size(), static_cast<double>(diagnosticsOptions.lightStressRadius));
		}
		else
		{
			std::printf("[Clusters] 构建 %llu 次 | 使用 %u 簇 | 最大簇 %u 盏 | 丢弃 %llu | 灯 %zu 盏（半径 %.0f m）| 建簇=CPU\n",
				static_cast<unsigned long long>(clusteredLighting.buildCount()),
				clusteredLighting.usedClusters(), clusteredLighting.maxClusterSize(),
				static_cast<unsigned long long>(clusteredLighting.dropped()),
				lightSources.size(), static_cast<double>(diagnosticsOptions.lightStressRadius));
		}
    }

    diag::printValidationSummary();

    // P4 第零步：CSM 基线。先等 GPU 停下把最后几帧的时间戳读干净，再打平均。
    if (shadowPassPtr != nullptr)
        shadowPassPtr->reportTimingSummary();

    // P0-6 零开销守卫：关闭时不应有任何调试用 GPU 资源 / 额外文件。
    const uint32_t shadowTimingQueries = (shadowPassPtr != nullptr) ? shadowPassPtr->timingQueryCount() : 0u;
    // P4-2：虚拟阴影图的图集/页表曾经算「只有开关打开才该存在」的调试资源；P4-4e 起
    // VSM 是默认阴影路径，图集常驻（256 MiB 深度图集 + 页表）不再进守卫判定，但仍然
    // 打印出来 —— 它就是默认的显存占用读数。
    const uint64_t vsmBytes = (virtualShadowMap && virtualShadowMap->isAllocated())
        ? virtualShadowMap->getStats().totalBytes : 0ull;
    const bool anyDebugEnabled = gpuTimingWasEnabled || screenshotWasEnabled || shadowTimingQueries > 0
        || diagnosticsOptions.dumpVsmResources;
    const bool guardOk = (gpuTimingQueries == 0 && screenshotBytes == 0 && shadowTimingQueries == 0);
    std::cout << "[Diag] zero-overhead guard "
              << (anyDebugEnabled ? "SKIP (debug capability on)" : (guardOk ? "PASS" : "FAIL"))
              << " | queryPool=" << gpuTimingQueries
              << " | screenshotBuffer=" << screenshotBytes
              << " | shadowQueries=" << shadowTimingQueries
              << " | vsm=" << vsmBytes << "B"
              << " | validationJsonl=" << (diagnosticsOptions.validationJsonlPath.empty() ? "off" : "on")
              << "\n";
}
