#include "Render/DistanceFieldClipmap.h"
#include "Render/DistanceFieldGpu.h"
#include "Render/SkyOcclusion.h"
#include "Application.h"
#include "CVar.h"

#include "Render/EffectRegistry.h"
#include "Render/HizPyramid.h"
#include "RHI/StatHistory.h"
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
#include "Editor/panels/StatsPanel.h"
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
#include "Render/SceneGpuBatch.h"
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
#include "Scene/MaterialInstance.h"
#include "Scene/SkyCamera.h"
#include "Editor/SceneSerializer.h"
#include "Scene/SceneDescription.h"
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
#include <sstream>
#include <cmath>
#include <filesystem>
#include <unordered_set>
#include <stb_image_write.h>
#include "Core/Profiler.h"
#include "RHI/GpuProfiler.h"
#include "RHI/Breadcrumbs.h"
#include "Core/TemporaryHashmap.h"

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
	// B23 附带的测试夹具修正：EditorLayer::selfTestWithScene() 的收尾是 newScene(false)
	// （示例 / 体素用例要清场）。命令行给了 --scene 时必须把它重新盖回来，否则后面的
	// 帧循环、截图和读数全跑在空场景上 —— 现象就是「统计面板 draws / triangles 恒为 0」。
	if (editorLayer && !diagnosticsOptions.scenePath.empty())
	{
		scene::SceneDescription description;
		std::string reloadError;
		if (!editor::SceneSerializer::loadFromFile(diagnosticsOptions.scenePath, description, reloadError) ||
			!scene->buildFromDescription(description, reloadError))
			throw std::runtime_error("[B23] --scene 重新载入失败：" + reloadError);
		std::cout << "[Editor] selfTest 之后已重载 --scene（" << scene->entityCount() << " 个实体）" << std::endl;
	}
	// 固定帧率推进，不依赖窗口事件循环 —— 这样"关掉某个 Pass 之后验证层是否干净"
	// 也能进自动化回归，而不需要有人去点一下 UI。
	// 每帧仍然走完整的 update + render，包括 ImGui 构建与提交、present。
	suppressAutoSave = true;   // 自检会故意关掉 Pass，别把结果写进用户配置

	if (!jobSystem->selfTest())
		throw std::runtime_error("JobSystem selfTest failed");
	if (!Scene::selfTest())
		throw std::runtime_error("Scene ECS/spatial selfTest failed");
	// B10（决策 186）：材质实例的隔离不变量 —— 克隆后改实例，共享材质必须一点不动。
	if (!scene::materialInstanceSelfTest())
		throw std::runtime_error("material instance isolation selfTest failed");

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
	// --visible-id-list-selftest：可见 ID 列表的容量策略与完整性判据（纯逻辑，不建 GPU 资源）。
	if (diagnosticsOptions.visibleIdListSelftest)
	{
		std::string report;
		if (!SceneGpuBatch::visibleIdSelfTest(report))
		{
			std::cerr << report;
			throw std::runtime_error("SceneGpuBatch visibleIdSelfTest failed");
		}
		std::cout << "[SceneGpu] visibleIdList selftest" << report;
	}
	// --hiz-selftest：Hi-Z 金字塔的布局与参考实现（与 cluster_cull.comp 的级别公式逐位对齐）。
if (diagnosticsOptions.hizSelftest)
{
std::string report;
if (!tiny::hzb::HizPyramid::selfTest(report))
{
std::cerr << report;
throw std::runtime_error("HizPyramid selfTest failed");
}
std::cout << "[hiz] selfTest" << report;
}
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

	// P7-1b（决策 157）：GPU 烘烤的距离体积必须和 CPU 参考（决策 156）逐体素对得上 —— 
	// 两条完全不同的实现（暴力最近三角形 + 奇偶 vs 体素化 + Felzenszwalb EDT）。
	{
		std::string distanceFieldGpuReport;
		if (!tiny::DistanceFieldGpu::selfTest(*vulkanDevice, renderer->getCommandPool(), distanceFieldGpuReport))
			throw std::runtime_error(distanceFieldGpuReport);
		std::cout << distanceFieldGpuReport;
	}

	// P7-2（决策 160）：天空可见度体积 —— 平面半球 0.5、球内 0、远场 1、墙后压暗，
	// 并与同公式的 CPU 参考逐体素对账（积分器对不对，和距离场对不对是两件事）。
	{
		std::string skyOcclusionReport;
		if (!tiny::SkyOcclusion::selfTest(*vulkanDevice, renderer->getCommandPool(), skyOcclusionReport))
			throw std::runtime_error(skyOcclusionReport);
		std::cout << skyOcclusionReport;
	}

	// P7-1b 第二步（决策 158）：3 级 clipmap + 页 8^3，只重烤脏页。
	{
		std::string distanceFieldClipmapReport;
		if (!tiny::DistanceFieldClipmap::selfTest(*vulkanDevice, renderer->getCommandPool(), distanceFieldClipmapReport))
			throw std::runtime_error(distanceFieldClipmapReport);
		std::cout << distanceFieldClipmapReport;
	}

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
	// 同进程 ABBA（工程项 1）：--abba-cvar <名字> 让 selftest 循环按 A,B,B,A 块交替翻转一个
	// 布尔 CVar。同进程消除了进程启动 / 驱动缓存 / 频率爬升带来的批次差 —— 配对差只看块内：
	//   paired(round) = mean(A_first, A_last) - mean(B_first, B_last)   [FPS，与 tools/AbBa.ps1 同口径]
	// arm A = 注册表当前值（命令行/默认），arm B = 取反。预热帧跑 arm A，之后每块翻转一次。
	const std::string abbaCvar = diagnosticsOptions.abbaCvar;
	const bool abbaEnabled = !abbaCvar.empty();
	const uint32_t abbaBlock = diagnosticsOptions.abbaBlock > 0 ? diagnosticsOptions.abbaBlock : 300u;
	const uint32_t abbaWarmup = diagnosticsOptions.abbaWarmup;
	const bool abbaArmA = abbaEnabled ? tiny::cvar::Registry::instance().getBool(abbaCvar) : false;
	const uint32_t abbaBlocks = (abbaEnabled && frames > static_cast<int>(abbaWarmup))
		? static_cast<uint32_t>(frames - static_cast<int>(abbaWarmup)) / abbaBlock : 0u;
	std::vector<std::vector<double>> abbaTimes(abbaBlocks);
	std::vector<uint32_t> abbaBarrierCalls(abbaBlocks, 0u);
	std::vector<uint32_t> abbaBarrierEntries(abbaBlocks, 0u);
	std::vector<uint32_t> abbaDrawCalls(abbaBlocks, 0u);
	uint32_t abbaAppliedBlock = 0xFFFFFFFFu;
	auto applyAbbaArm = [this, &abbaCvar](bool value)
	{
		std::string abbaError;
		tiny::cvar::Registry::instance().set(abbaCvar, value ? "true" : "false", abbaError);
		if (abbaCvar == "r.render.barrierBatch")
		{
			if (renderGraph != nullptr)
				renderGraph->setBarrierBatching(value);
		}
		else
		{
			// 其余布尔 CVar 的生效点统一在 applyEngineCVars()（含 r.gpuscene.noMergedBuffers ->
			// scene->getSettings().gpuMergedBuffers）。
			applyEngineCVars();
		}
	};
	if (abbaEnabled)
		applyAbbaArm(abbaArmA);
	for (int i = 0; i < frames; ++i)
	{
		// 同进程 ABBA：进入新块时翻转 arm（A,B,B,A 周期），块内保持不动。
		if (abbaEnabled)
		{
			const int abbaMeasured = i - static_cast<int>(abbaWarmup);
			if (abbaMeasured >= 0)
			{
				const uint32_t abbaBlk = static_cast<uint32_t>(abbaMeasured) / abbaBlock;
				if (abbaBlk < abbaBlocks && abbaBlk != abbaAppliedBlock)
				{
					const bool armB = ((abbaBlk % 4u) == 1u || (abbaBlk % 4u) == 2u);
					applyAbbaArm(armB ? !abbaArmA : abbaArmA);
					abbaAppliedBlock = abbaBlk;
				}
			}
		}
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
		const double abbaFrameMs =
			std::chrono::duration<double, std::milli>(frameStop - frameStart).count();
		// 自检循环走的是这条独立路径，交互循环里的那次 recordFrameTime 不会执行。
		tiny::framestats::recordFrameTime(abbaFrameMs);
		if (abbaEnabled)
		{
			const int abbaMeasured = i - static_cast<int>(abbaWarmup);
			if (abbaMeasured >= 0)
			{
				const uint32_t abbaBlk = static_cast<uint32_t>(abbaMeasured) / abbaBlock;
				if (abbaBlk < abbaBlocks)
				{
					abbaTimes[abbaBlk].push_back(abbaFrameMs);
					const tiny::framestats::FrameCounts counts = tiny::framestats::currentFrame();
					abbaBarrierCalls[abbaBlk] += counts.barrierCalls;
					abbaBarrierEntries[abbaBlk] += counts.barrierEntries;
					abbaDrawCalls[abbaBlk] += scene->getTelemetry().drawCalls;
				}
			}
		}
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
	// 同进程 ABBA 报告：每块的中位 / 均值 / FPS + 屏障与 draw 计数（先证明两臂真的不同），再给每轮配对差。
	if (abbaEnabled)
	{
		auto formatDouble = [](double value, int precision)
		{
			std::ostringstream stream;
			stream.setf(std::ios::fixed);
			stream.precision(precision);
			stream << value;
			return stream.str();
		};
		const uint32_t rounds = abbaBlocks / 4u;
		std::cout << "[abba] in-process | cvar=" << abbaCvar
			<< " A=" << (abbaArmA ? "true" : "false") << " B=" << (abbaArmA ? "false" : "true")
			<< " | warmup=" << abbaWarmup << " block=" << abbaBlock
			<< " blocks=" << abbaBlocks << " rounds=" << rounds << std::endl;
		if (abbaBlocks == 0u || rounds == 0u)
		{
			std::cout << "[abba] not enough frames for one A,B,B,A round | need warmup + 4 * block = "
				<< (abbaWarmup + 4u * abbaBlock) << " frames" << std::endl;
		}
		else
		{
			std::vector<double> blockFps(abbaBlocks, 0.0);
			for (uint32_t b = 0; b < abbaBlocks; ++b)
			{
				if (abbaTimes[b].empty())
					continue;
				std::vector<double> sorted = abbaTimes[b];
				std::sort(sorted.begin(), sorted.end());
				const double median = sorted[sorted.size() / 2];
				double sum = 0.0;
				for (double value : sorted)
					sum += value;
				const double mean = sum / static_cast<double>(sorted.size());
				const double fps = mean > 0.0 ? 1000.0 / mean : 0.0;
				blockFps[b] = fps;
				const bool armB = ((b % 4u) == 1u || (b % 4u) == 2u);
				const double count = static_cast<double>(sorted.size());
				std::cout << "[abba] r" << (b / 4u + 1u) << " b" << (b % 4u + 1u) << " "
					<< (armB ? "B" : "A") << " n=" << sorted.size()
					<< " median=" << formatDouble(median, 3) << "ms"
					<< " mean=" << formatDouble(mean, 3) << "ms"
					<< " fps=" << formatDouble(fps, 2)
					<< " barriers=" << formatDouble(abbaBarrierCalls[b] / count, 1)
					<< " entries=" << formatDouble(abbaBarrierEntries[b] / count, 1)
					<< " draws=" << formatDouble(abbaDrawCalls[b] / count, 1) << std::endl;
			}
			double sumPct = 0.0;
			uint32_t positive = 0u;
			for (uint32_t r = 0; r < rounds; ++r)
			{
				const double meanA = 0.5 * (blockFps[r * 4u] + blockFps[r * 4u + 3u]);
				const double meanB = 0.5 * (blockFps[r * 4u + 1u] + blockFps[r * 4u + 2u]);
				const double diff = meanA - meanB;
				const double pct = meanB > 0.0 ? 100.0 * diff / meanB : 0.0;
				if (diff > 0.0)
					++positive;
				sumPct += pct;
				std::cout << "[abba] r" << (r + 1u) << " paired | A=" << formatDouble(meanA, 2)
					<< " B=" << formatDouble(meanB, 2) << " | diff=" << formatDouble(diff, 2)
					<< " fps (" << formatDouble(pct, 2) << "%)" << std::endl;
			}
			const double meanPct = sumPct / static_cast<double>(rounds);
			const uint32_t sameSign = std::max(positive, rounds - positive);
			std::string verdict = "not separable within noise";
			if (sameSign == rounds && std::abs(meanPct) >= 0.5)
			{
				verdict = std::string(meanPct > 0.0 ? "A" : "B") + " faster by "
					+ formatDouble(std::abs(meanPct), 2) + "% (all " + std::to_string(rounds) + " rounds agree)";
			}
			std::cout << "[abba] paired mean diff=" << formatDouble(meanPct, 3) << "% | " << verdict << std::endl;
		}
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
// P6-3 复辟（2B）：Hi-Z 有没有真的挂到簇剔除上（每帧都该是 on，除非刚改过相机/尺寸）。
std::cout << "[meshlet] hiz | used frames " << geometryPassPtr->getGeometrySystem()->hizUsedFrames
<< " | last frame " << (geometryPassPtr->getGeometrySystem()->hizUsedInLastCull ? "on" : "off")
<< " | enabled " << (geometryPassPtr->getGeometrySystem()->hizEnabled ? "on" : "off") << std::endl;
// P6-3 复辟（2A）真设备对账：把 GPU 写出的 hzb[] 读回 CPU，与参考金字塔逐位比对。
if (geometryPassPtr->getGeometrySystem()->hizEnabled && geometryPassPtr->getGeometrySystem()->hizReady())
{
std::string hizParity;
const bool hizParityOk = geometryPassPtr->getGeometrySystem()->verifyHizParity(hizParity);
std::cout << hizParity;
if (!hizParityOk)
{
throw std::runtime_error("Hi-Z GPU parity failed");
}
}
// P6-5 ⑤：可见性图接进 G-Buffer 之后，读回真图 + resolvePixels（CPU 参考）出一条统计。
if (geometryPassPtr->getGeometrySystem()->visibilityEnabled && geometryPassPtr->getGeometrySystem()->visibilityReady())
{
std::string visbufReport;
const bool visbufOk = geometryPassPtr->getGeometrySystem()->readVisibilityStats(visbufReport);
std::cout << visbufReport;
if (!visbufOk)
{
throw std::runtime_error("visibility buffer readback failed");
}
}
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
	// 回归（决策 247）：rebase 平移了整个地形，植被采样器/分块/远景格必须按新世界矩阵重建。
	if (scene->getSettings().originRebaseEnabled && scene->getSettings().vegetationEnabled &&
	    scene->getOriginRebaseCount() > 0u)
	{
		const auto* vegPass = static_cast<const VegetationPass*>(renderPipeline.findPass("Vegetation"));
		if (vegPass == nullptr ||
		    vegPass->getTerrainReloadCount() + vegPass->getTerrainReloadBaseline() < scene->getOriginRebaseCount())
			throw std::runtime_error("vegetation cache not rebuilt after origin rebase");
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
// B23：统计/预算面板的读数自检。放在帧循环之后 —— 面板读的就是这一帧结束时
// 注册表里的数（value 是"上一帧"的口径，所以必须让 selftest 帧先跑完）。
if (diagnosticsOptions.statsPanel)
{
std::string statsReport;
if (!editor::StatsPanel::selfTest(statsReport))
{
std::cerr << "[B23] stats panel selfTest FAILED | " << statsReport << std::endl;
throw std::runtime_error("B23 stats panel selfTest failed");
}
std::cout << "[B23] stats panel selfTest PASS | " << statsReport << std::endl;
}

	std::cout << "[SelfTest] 完成 " << frames << " 帧（验证层不再写 stderr；见 [Validation] 摘要 / --validation-jsonl）\n";
	return 0;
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
    // B7：曲线导出。历史是独立副本（GpuTimer::destroy 之后仍在），但放在这里
    // 让两个 CSV 一起产出 —— 出问题时能一眼看出是「计时器少了」还是「曲线少了」。
    if (!diagnosticsOptions.statsPlotCsvPath.empty())
    {
        const tiny::stats::History& history = tiny::stats::History::instance();
        if (history.writeCsv(diagnosticsOptions.statsPlotCsvPath))
        {
            size_t frames = 0;
            for (const tiny::stats::History::Series& series : history.series())
                frames = frames > static_cast<size_t>(series.count) ? frames : static_cast<size_t>(series.count);
            std::cout << "[Diag] stats_plot.csv written: " << diagnosticsOptions.statsPlotCsvPath
                      << " (" << history.series().size() << " passes, " << frames << " frames)\n";
        }
        else
        {
            std::cout << "[Diag] stats_plot.csv skipped (no samples; --stats-plot-export 需要 --gpu-timing)\n";
        }
    }

    // P2 探针：先把统计查询的结果收干净并打印，再销毁 query pool（device 仍有效）。
    passQueryStats.finalize();
    passQueryStats.destroy();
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
    // R1 B20：效果注册表整表（纯 CPU 数据，放在注册表打印前面）。
    if (diagnosticsOptions.dumpEffects)
        tiny::EffectRegistry::instance().dump();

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
