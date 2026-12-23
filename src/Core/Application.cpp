#include "Application.h"
#include "Render/TerrainTileSystem.h"
#include "Render/AssetThumbnailCache.h"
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
#include "RHI/StatHistory.h"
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
#include "Scene/CameraBookmarks.h"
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
#include "Render/SsgiPass.h"
#include "Render/GlassPass.h"
#include "Render/WaterPass.h"
#include "Render/RockPass.h"
#include "Render/PondPass.h"
#include "Render/ParticlePass.h"
#include "Render/FaunaPass.h"
#include "Gameplay/Gameplay.h"
#include "Render/ViewModelPass.h"
#include "Render/VegetationPass.h"
#include "Render/ReflectionPass.h"
#include "Render/SSRPass.h"
#include "Core/Material.h"
#include "Scene/SceneComponents.h"
#include "Render/TAAPass.h"
#include "Render/SunFlarePass.h"
#include "Render/GodRayPass.h"
#include "Render/ShadowPass.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Components.h"
#include "Scene/SkyCamera.h"
#include "Editor/SceneSerializer.h"
#include "Editor/SceneTemplates.h"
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
    renderGraph->setBarrierBatching(tiny::cvar::Registry::instance().getBool("r.render.barrierBatch"));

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
	// P2 探针（r.probe.pipelineStats）：流水线统计查询，默认关闭。
	passQueryStats.init(vulkanDevice->getDevice(), vulkanDevice->getPhysicalDevice(), kFramesInFlight,
		tiny::cvar::Registry::instance().getBool("r.probe.pipelineStats"));
	renderGraph->setPassQueryStats(passQueryStats.isEnabled() ? &passQueryStats : nullptr);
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
	gpuTimer.setSampleSink([](const char* pass, double milliseconds, uint64_t frame)
	{
		std::string name = "gpu.";
		name += pass;
		tiny::stats::Registry::instance().observe(name.c_str(), "GPU Pass", "ms", milliseconds, tiny::stats::Kind::Timer);

		// B7：同一次收回也进 240 帧环形缓冲 —— 面板画曲线、--stats-plot-export 导 CSV
		// 读的都是这份历史，所以屏幕上的点与导出文件里的数一定对得上。
		tiny::stats::History::instance().record(pass, milliseconds, frame);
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
// P7-2 第二步（决策 161）：可见度体积的切片调试图。缺省关闭（r.p7.visibilitySlice=0）。
if (vulkanDevice && renderGraph && renderResources)
{
auto visibilityExtension = std::make_unique<tiny::viewext::SkyOcclusionDebugExtension>(
*vulkanDevice, *renderGraph, *renderResources);
visibilityExtension->init(viewExtensions);
// P7-2 第三步（决策 162）：记住扩展，每帧把体积抄给光照。
skyVisibilityExtension = visibilityExtension.get();
viewExtensions.add(std::move(visibilityExtension));
}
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
	bool sceneFileAuthoredComponents = false;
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
			sceneFileAuthoredComponents = description.sceneComponentsAuthored;
			std::cout << "[Scene] 已载入场景文件 " << diagnosticsOptions.scenePath
				<< "（" << description.entities.size() << " 个实体，"
				<< description.sceneComponents.size() << " 个场景组件）\n";
		}
	}

	// W1：把配置应用到场景。顺序很重要 —— Scene::init 里会摆好默认相机位姿，
	// 配置只能在那之后再覆盖，否则会被 init 的默认值抹掉。
	scene->getSettings() = loadedSettings;
	// 场景级组件（阴影 / Bloom / 雾…）是渲染设置的场景内副本；
	// 配置只在 Scene 构造后到这里才可用，所以要在这里重建一次。
	// A13：场景文件里明确写过 sceneComponents 时，文件就是权威（buildFromDescription 已按文件恢复），
	// 这里再按配置重建会把「雾 / 云 / 太阳 / 水」等整套场景外观抹回默认值 ——
	// 表现就是「改了场景文件，画面什么都不变」。只有没写过该字段的旧文件才回落到配置。
	if (!sceneFileAuthoredComponents)
	{
		scene->resetSceneComponentsFromSettings();
	}
	else
	{
		// 决策 170：上面 `getSettings() = loadedSettings` 把 buildFromDescription 里按文件
		// 组件算出来的设置整段覆盖掉了（组件还留着文件值，设置却变回 engine.json）——
		// 于是场景文件里关掉水/云/雾完全没用，只有 --set 才管用。这里按组件重新推导一次。
		scene->syncSceneSettings();
	}
	// B8：--write-scene-templates 用引擎自己的场景 API 摆五套新建模板，写完就关窗。
	// 放在配置/场景组件都就位之后：模板里存的是「载入后立刻就是引擎权威值」的组件，
	// 生成时若早于这两步，模板会把 engine.json 的旧值固化成场景值（决策 170 的同一个坑）。
	if (diagnosticsOptions.writeSceneTemplates)
	{
		std::string templateError;
		const int written = editor::writeSceneTemplates(*scene, "tools/scenes/templates", templateError);
		std::cout << "[Template] 已写出 " << written << " 套模板";
		if (!templateError.empty())
			std::cout << "（最后一个错误：" << templateError << "）";
		std::cout << "\n";
		if (window != nullptr)
			glfwSetWindowShouldClose(window, GLFW_TRUE);
	}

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
// B6（决策 192）：相机书签。位置刻意放在 --camera 之后 —— 两个都是"定视角"的入口，
// 同时给的时候书签（有名字的那个）赢，并显式提示，避免"改了 --camera 却没变化"。
if (diagnosticsOptions.bookmarkList || !diagnosticsOptions.bookmarkSaveName.empty() ||
!diagnosticsOptions.bookmarkName.empty())
{
if (diagnosticsOptions.hasCameraOverride && !diagnosticsOptions.bookmarkName.empty())
{
std::cout << "[B6] --camera 与 --bookmark 同时给出：以 --bookmark "
<< diagnosticsOptions.bookmarkName << " 为准\n";
}

const std::string bookmarkPath = diagnosticsOptions.bookmarksFile.empty()
? tiny::assetpath::resolve("config://camera-bookmarks.json")
: diagnosticsOptions.bookmarksFile;
scene::CameraBookmarks bookmarks(bookmarkPath);
std::string bookmarkError;
if (!bookmarks.load(bookmarkError))
std::cerr << "[B6] 书签读取失败: " << bookmarkError << "\n";

TransformComponent& bookmarkCamera = scene->getCameraTransform();
const glm::vec3 bookmarkOrigin(scene->getWorldOrigin());

if (!diagnosticsOptions.bookmarkSaveName.empty())
{
scene::CameraBookmark saved;
saved.name = diagnosticsOptions.bookmarkSaveName;
saved.position = bookmarkCamera.getTranslation() + bookmarkOrigin;
saved.rotation = bookmarkCamera.getEuler();
saved.fovDegrees = scene->getCameraFovDegrees();
const bool inserted = bookmarks.upsert(saved);
if (!bookmarks.save(bookmarkError))
{
std::cerr << "[B6] 书签写入失败: " << bookmarkError << "\n";
}
else
{
std::cout << "[B6] 书签已保存 name=" << saved.name << (inserted ? " (新增)" : " (覆盖)")
<< " pos=(" << saved.position.x << ", " << saved.position.y << ", " << saved.position.z
<< ") rot=(" << saved.rotation.x << ", " << saved.rotation.y << ", " << saved.rotation.z
<< ") fov=" << saved.fovDegrees << " file=" << bookmarkPath << "\n";
}
}

if (diagnosticsOptions.bookmarkList)
{
std::cout << "[B6] 书签共 " << bookmarks.all().size() << " 条 (" << bookmarkPath << ")\n";
for (const scene::CameraBookmark& bookmark : bookmarks.all())
{
std::cout << "[B6]   " << bookmark.name << " pos=(" << bookmark.position.x << ", "
<< bookmark.position.y << ", " << bookmark.position.z << ") rot=(" << bookmark.rotation.x
<< ", " << bookmark.rotation.y << ", " << bookmark.rotation.z << ") fov="
<< bookmark.fovDegrees << "\n";
}
}

if (!diagnosticsOptions.bookmarkName.empty())
{
const scene::CameraBookmark* bookmark = bookmarks.find(diagnosticsOptions.bookmarkName);
if (bookmark == nullptr)
{
std::cerr << "[B6] 找不到书签 " << diagnosticsOptions.bookmarkName << " (" << bookmarkPath << ")\n";
}
else
{
bookmarkCamera.setTranslation(bookmark->position - bookmarkOrigin);
bookmarkCamera.setEuler(bookmark->rotation);
scene->setCameraFovDegrees(bookmark->fovDegrees);
// 切视角按"剪辑"处理，否则运动模糊 / TAA 重投影会把旧视角拖进来一帧。
hasPreviousViewProjection = false;
std::cout << "[B6] 已回放书签 name=" << bookmark->name << " pos=(" << bookmark->position.x << ", "
<< bookmark->position.y << ", " << bookmark->position.z << ") rot=(" << bookmark->rotation.x
<< ", " << bookmark->rotation.y << ", " << bookmark->rotation.z << ") fov="
<< bookmark->fovDegrees << "\n";
}
}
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
		// 32-PNG set (4 maps x 8 layers) and three procedural fallbacks. The set index is part of
		// TerrainConfig, so it must survive scene description capture.
		const std::filesystem::path materialDir =
			std::filesystem::path(".tmp") / "b08_material_set1";
		std::filesystem::remove_all(materialDir);
		std::filesystem::create_directories(materialDir);
		const char* mapNames[] = { "albedo", "normal", "height", "roughness" };
		const char* layerNames[] = { "sand", "grass", "rock", "snow",
			"dirt", "forest", "gravel", "drygrass" };
		std::array<std::array<unsigned char, 64>, 4> mapPixels{};
		for (uint32_t layer = 0; layer < TerrainMaterial::kLayerCount; ++layer)
		{
			for (uint32_t pixel = 0; pixel < 16; ++pixel)
			{
				const uint32_t i = pixel * 4u;
				mapPixels[0][i + 0u] = static_cast<unsigned char>(64u + layer * 20u);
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
			for (uint32_t layer = 0; layer < TerrainMaterial::kLayerCount; ++layer)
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
		// Set 0 is the external root set (Resources/Texture/Terrain/ has 32 PNGs), so with
		// set 1 external and sets 2..3 procedural fallbacks the counts are 2 external + 2 fallback.
		if (materialStats.residentSets != 4u || materialStats.maxSets != 4u ||
			materialStats.externalSets != 2u || materialStats.proceduralSets != 2u)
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
	// A5：地形瓦片系统（四叉树 LOD 网格）。几何与阴影 Pass 共用同一份瓦片集。
	terrainTileSystem = std::make_unique<TerrainTileSystem>(*vulkanDevice, renderer->getCommandPool());
	geoPass->setTerrainTiles(terrainTileSystem.get());
	shadowPass->setTerrainTiles(terrainTileSystem.get());
	// F6-07：植被。紧接 Geometry 之后写 G-Buffer，SSAO/Lighting/阴影都把它当
	// 普通不透明几何处理；必须早于 SSAO，否则草和树不会参与环境光遮蔽。
	auto vegetationPass = std::make_unique<VegetationPass>(*vulkanDevice, *renderGraph,
		*renderResources, descriptorManager->getGlobalSetLayout(),
		gBuffers[0]->getDepth().format, scene.get(), descriptorManager.get(),
		renderer->getCommandPool());
	// F6-08：岩石散布。与 Vegetation 同一阶段写 G-Buffer（Geometry 之后、SSAO 之前），
	// 延迟光照 / SSAO / SSGI / 阴影 / 雾都把它当普通不透明几何处理。
	auto rockPass = std::make_unique<RockPass>(*vulkanDevice, *renderGraph,
		*renderResources, descriptorManager->getGlobalSetLayout(),
		gBuffers[0]->getDepth().format, descriptorManager.get(),
		renderer->getCommandPool());
	// D3：第一人称手持物。独立投影 + 独立近远平面，画在粒子之后、TAA 之前，
	// 永远压在场景内容之上（贴墙不裁切）。
	auto viewModelPass = std::make_unique<ViewModelPass>(*vulkanDevice, *renderGraph,
		*renderResources);
	shadowPass->setVegetationPass(vegetationPass.get());
	auto ssaoPass = std::make_unique<SSAOPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
	// A21：SSGI 在 SSAO 之后、Lighting 之前；只借全局集合里的 G-Buffer 与 SSAO 结果。
	auto ssgiPass = std::make_unique<SsgiPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout());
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
	// A27：云影覆盖度图的 Pass。它必须在 Lighting 之前（渲染图严格线性顺序，见
	// docs/10-architecture/rendergraph.md 第 1 节），而云本体的合成必须留在 Lighting 之后，
	// 所以同一份云数据拆成两个 Pass 对象；这里只借用 cloudPass 的管线与描述符集。
	auto cloudShadowPass = std::make_unique<CloudShadowPass>(*cloudPass);
	// F6-08：局部体积雾。排在 Cloud 之后 —— 近处雾要盖住远景云；排在
	// Reflection/SSR/Glass/Water 之前 —— 水面/玻璃要看到雾中的 HDR。
	auto fogVolumePass = std::make_unique<FogVolumePass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		renderer->getCommandPool());
	// A7：盒投影贴花。排在体积雾之后、反射之前 —— 贴花要出现在水面和玻璃
	// 的反射里；粒子在 Water 之后画，所以粒子不会盖住贴花。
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
	// F6-09：池塘 / 小湖。与海面不同，只占地形洼地；在 Water 之后叠加到 HDR 颜色，
	// 不写深度，只读全局 set（环境贴图反射 + G-Buffer 位置算厚度）。
	auto pondPass = std::make_unique<PondPass>(*vulkanDevice, *renderGraph,
		*renderResources, descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		gBuffers[0]->getDepth().format);
	// 决策 254：池塘借用平面反射通道 —— 镜面水位跟着相机附近的池塘走。
	pondPass->setReflectionPass(reflectionPass.get());
	// F5：粒子与 Glass/Water 同一段（Lighting 之后、TAA 之前），只做深度测试、
	// 不写深度；实例缓冲由 ParticlePass 每帧按相机距离排序后上传。
	auto particlePass = std::make_unique<ParticlePass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get(),
		gBuffers[0]->getDepth().format, scene.get());
	// 萤火虫要往粒子管线里塞实例，而 particlePass 很快会被 move 进 renderPipeline，
	// 所以先留一个裸指针 —— 它的生命周期由 renderPipeline 负责，比本对象活得久。
	particlePassPtr = particlePass.get();
	// 生灵与玩法：储入局方终端则监控生灵样本，Fauna 通道把与生灵写回场景。
	gameplayPtr = std::make_unique<gameplay::Gameplay>();
	gameplayPtr->initialize(*scene);
	auto faunaPass = std::make_unique<FaunaPass>(*vulkanDevice, *renderGraph,
		*renderResources, descriptorManager->getGlobalSetLayout(),
		gBuffers[0]->getDepth().format, descriptorManager.get(),
		renderer->getCommandPool());
	faunaPass->setWorld(&gameplayPtr->faunaWorld());
	// TAA：必须在 Glass/Water 之后（要拿混合后的 HDR）、Bloom 之前（辉光作用在
	// 抗锯齿后的画面上）。每帧都注册 —— 否则 Bloom/Present 会读到没人写的
	// taaOutput，渲染图的写覆盖校验会直接报错。
	auto taaPass = std::make_unique<TAAPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
	// F6-06：太阳盘 + 镜头光晕。放在 TAA 之后（不参与重投影，快速摇镜时
	// 日盘不会拖出历史鬼影），Bloom 之前（辉光要吃到日盘的高光）。
	// A18：体积光（神光）。深度驱动的屏幕空间径向采样，放在 TAA 之后、太阳盘之前。
	auto godRayPass = std::make_unique<GodRayPass>(*vulkanDevice, *renderGraph, *renderResources,
		descriptorManager->getGlobalSetLayout(), descriptorManager.get());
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
	ssgiPassPtr = ssgiPass.get();
	lightingPassPtr = lightPass.get();
	reflectionPassPtr = reflectionPass.get();
pondPassPtr = pondPass.get();
	ssrPassPtr = ssrPass.get();
	geometryPassPtr = geoPass.get();
	computeProbePassPtr = computeProbePass.get();
	crossQueueProbePassPtr = crossQueueProbePass.get();
	subresourceProbePassPtr = subresourceProbePass.get();

	renderPipeline.addPass(std::move(shadowPass));
	renderPipeline.addPass(std::move(geoPass));
	renderPipeline.addPass(std::move(rockPass));
	renderPipeline.addPass(std::move(vegetationPass));
	renderPipeline.addPass(std::move(ssaoPass));
	renderPipeline.addPass(std::move(ssgiPass));
	// TM-13 第二步：在图形流里先把簇表算出来，Lighting 才有表可读。
	// 它不进 addComputePass —— 异步 compute 队列读不到渲染图没登记过的暂存缓冲。
	renderPipeline.addPass(std::move(clusterBuildPass));
	renderPipeline.addPass(std::move(cloudShadowPass));
	renderPipeline.addPass(std::move(lightPass));
	renderPipeline.addPass(std::move(cloudPass));
	renderPipeline.addPass(std::move(fogVolumePass));
	renderPipeline.addPass(std::move(reflectionPass));
	renderPipeline.addPass(std::move(ssrPass));
	renderPipeline.addPass(std::move(glassPass));
	renderPipeline.addPass(std::move(waterPass));
	renderPipeline.addPass(std::move(pondPass));
	// 生灵在池水之后、粒子之前：池水不写深度，鱼借深度的底床比较直接叠在水面上可见，鸟/野兔/鹿也免被不透明水面遮挡。
	renderPipeline.addPass(std::move(faunaPass));
	renderPipeline.addPass(std::move(particlePass));
renderPipeline.addPass(std::move(viewModelPass));
	renderPipeline.addPass(std::move(taaPass));
	renderPipeline.addPass(std::move(godRayPass));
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
	// A21：initAll() 之后 SsgiPass 的采样器才存在，此时再接给 Lighting。
	if (lightingPassPtr != nullptr && ssgiPassPtr != nullptr)
		lightingPassPtr->setIndirectSampler(ssgiPassPtr->getOutputSampler());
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
            // P6-3 复辟（2A/2B）：Hi-Z 开关同样以注册表为唯一来源（装配前 GeometrySystem 还不存在）。
            if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
                geometryPassPtr->getGeometrySystem()->setHizEnabled(cvarRegistry.getBool("r.meshlet.hzb"));
            // P6-5 ⑤：可见性缓冲写入开关同样以注册表为唯一来源。
            if (geometryPassPtr != nullptr && geometryPassPtr->getGeometrySystem() != nullptr)
                geometryPassPtr->getGeometrySystem()->setVisibilityEnabled(cvarRegistry.getBool("r.meshlet.visibility"));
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
	// 0) 视图扩展持有自己的 VMA 分配（P7 可见度体积等），而 viewExtensions 这个成员
	//    比 vulkanDevice 活得久 —— 必须先让它们放掉，否则 VMA 析构会抛
	//    「Some allocations were not freed」（p7 组 4 条 CAPTURE-FAIL 的根因）。
	viewExtensions.shutdown();
	viewExtensions.clear();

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
	skyTex.reset();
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
	// P4-2 同类问题：地形瓦片系统持有 VMA 顶点/索引缓冲，且析构会 vkDeviceWaitIdle。
	// 它是成员（声明在 vulkanDevice 之后），不显式销毁就会在本函数体之后才析构 ——
	// 那时光凭 vkDeviceWaitIdle 拿到的是已销毁的 VkDevice，加载过地形的场景退出必崩。
	if (terrainTileSystem)
	{
		terrainTileSystem->shutdown();
		terrainTileSystem.reset();
	}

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

	// 决策 235：天空球贴图。没加载到时回落环境贴图 —— binding 22 必须始终是有效句柄。
	VkDescriptorImageInfo skyInfo = envInfo;
	if (skyTex != nullptr)
	{
		skyInfo.sampler = skyTex->getSampler();
		skyInfo.imageView = skyTex->getView();
	}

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
		ssrSampler, ssrViews, waterNormalInfo, vsmSampler, vsmViews, vsmPageTables, skyInfo);

	if (reflectionPassPtr != nullptr)
	{
		reflectionPassPtr->setSharedInputs(envInfo, irradianceInfo, prefilteredInfo, brdfLutInfo,
			Material::defaultWhiteTextureInfo, shadowSampler, shadowViews,
			vsmSampler, vsmViews, vsmPageTables, skyInfo);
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

// 决策 235：天空球贴图（Poly Haven CC0，kloppenheim_06_puresky 4k 等距柱状 HDR）。
// 加载失败不致命：天空球着色器会回落成环境贴图（等价于旧 skybox 的样子）。
try
{
	skyTex = std::make_unique<Texture>(*vulkanDevice,
		basePath + "Texture/sky.hdr",
		VK_FORMAT_R32G32B32A32_SFLOAT, renderer->getCommandPool(), true);
	std::cout << "[Tiny] Sky texture loaded | 4096x2048 HDR.\n";
}
catch (const std::exception& error)
{
	std::cerr << "[Tiny] Sky texture load failed (" << error.what()
		<< "), sky sphere falls back to environment.\n";
	skyTex.reset();
}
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
// shaderFlags bit1 = 有法线贴图（mrt.frag 的切线空间开关）—— 见决策 168。
if (heroMat->normalMap)
heroMat->shaderFlags += 2.0f;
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

    // 场景文件里显式写了材质的实体不能被覆盖（决策 167 / TD-27）：
    // buildFromDescription 已经按 el.material 建好材质并分配了槽位，
    // 原来这里无条件替换成 heroMat(DamagedHelmet)，作者的 baseColorFactor /
    // metallic / roughness / 贴图全部丢弃 —— 表现就是"所有 OBJ 模型都变成铬球"。
    if (materialComp.material && !isPlaceholderMaterial(*materialComp.material))
        continue;

    materialComp.material = tag.isSkybox ? defaultMat : heroMat;
    materialComp.materialSetIndex = materialComp.material->descriptorSetIndex;
}

std::cout << "[Tiny] 材质就绪，描述符槽位占用 "
<< descriptorManager->getMaterialSlotUsed() << "/"
<< descriptorManager->getMaterialSlotCapacity() << "\n";
}













// P8-1 第二步（决策 145）：这三个 setter 只往注册表写值，生效点统一在
// applyEngineCVars() 与装配后的注入块里读注册表。此前它们各自还持有一个 Requested
// 字段并靠注入块转发 —— 那条链在决策 144 出过「--scene 重建场景把开关打回缺省」的事故。








// 决策 129：CVar 表先落这几项（P6 的三个分析开关），验证「一条入口、五处同步」可行。
// 其余开关按同样形状陆续迁过来：注册一行、dispatch 一行，就不再需要各自的命令行解析分支。


// 决策 130 复核：删掉 setCVar —— 它没有调用点（解析期 app 还没构造），而且只映射 3 个名字，
// 与 applyEngineCVars() 形成第二份「名字 -> 生效点」表，正是决策 129 要消灭的重复。
// 单一映射点保留在 applyEngineCVars()。
























// ---------------------------------------------------------------------------
// 场景编辑器接入（--editor）
//
// 三条边界，改动前请先读：
//   1. 编辑器只拿到 EngineServices 的回调与只读指针，拿不到 vkDevice 之类的对象，
//      所以它不可能绕过渲染图直接提交 GPU 命令。
//   2. 关掉 --editor 时这条路径完全不执行：不分配、不注册回调、不多跑一次 ImGui 窗口。
//   3. 场景仍由 Scene 拥有并照常被 RenderPipeline 渲染。编辑器只改数据，不碰渲染。
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// TD-09：编辑器离屏视口的资源生命周期
//
// 为什么格式必须和交换链一致：present.frag 里手写了 gamma 编码（pow 1/2.2），
// 它假设目标格式是 UNORM。视口纹理如果换成 SRGB 格式，硬件会在写入时再编码一次，
// 编辑器里看到的画面就会比运行时模式亮一档 —— 这种差异极难归因，所以直接复用同一格式。
// ---------------------------------------------------------------------------






// P8-2：把本帧已经结算好的数字交给统计注册表。加一项只要一行 observe/accumulate，
// HUD 与控制台导出自动跟出来 —— 这是注册表存在的唯一理由。
