#include "RHI/StatRegistry.h"
#include <string>
#include "RHI/RenderGraphBlackboard.h"
#include "Render/FramePayloads.h"
#include "ImGuiSystem.h"
#include "AssetPaths.h"   // TINY_IMGUI_INI_PATH
#include "Scene/CameraController.h"
#include "Core/EngineConfig.h"
#include "Core/CVar.h"
#include <stdexcept>
#include <filesystem>
#include <iostream>

float computeUiScale(float contentScaleX, float contentScaleY)
{
	const float scale = contentScaleX > contentScaleY ? contentScaleX : contentScaleY;
	if (!(scale > 1.0f))          // NaN 与小屏都落到 1.0
		return 1.0f;
	return scale > 3.0f ? 3.0f : scale;
}

ImGuiSystem::ImGuiSystem(GLFWwindow* window, Device& device, VkFormat swapchainFormat, uint32_t imageCount, VkCommandPool commandPool)
	: vulkanDevice(device), swapchainFormat(swapchainFormat)
{
	// 池容量必须够 ImGui 注册"用户纹理"用（ImGui_ImplVulkan_AddTexture 会从
	// 这个池里分配描述符集）。编辑器离屏视口每帧槽一张，加上将来可能的
	// 缩略图 / 资产预览，给到 64 是留余量而不是精确够用。
	//
	// 这里曾经是 maxSets = 1、COMBINED_IMAGE_SAMPLER = 1：只要注册第二张纹理，
	// vkAllocateDescriptorSets 就会失败并返回未初始化的句柄，随后在绘制时
	// 解引用空描述符 —— 表现为毫无线索的 0xC0000005。
	constexpr uint32_t kImGuiTextureCapacity = 64;
	VkDescriptorPoolSize pool_sizes[] =
	{
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kImGuiTextureCapacity }
	};

	VkDescriptorPoolCreateInfo pool_info = {};
	pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
	pool_info.maxSets = kImGuiTextureCapacity;
	pool_info.poolSizeCount = (uint32_t)std::size(pool_sizes);
	pool_info.pPoolSizes = pool_sizes;
	vkCreateDescriptorPool(device.getDevice(), &pool_info, nullptr, &imguiPool);

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO(); (void)io;
	// 编辑器面板使用 ImGui docking 分支：允许面板停靠、分屏与保存布局。
	// 只启用 docking，不启用多平台 viewport（后者会把 ImGui 窗口拆成独立原生窗口，
	// 与当前 Vulkan 交换链/编辑器渲染路径耦合较重）。
	io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
	// 窗口布局持久化到 config/imgui.ini。
// 为什么不放默认的 imgui.ini（工作目录）：
//   1. 仓库根目录只允许出现 README.md；
//   2. 工作目录随启动方式变化（双击 / IDE / 脚本），会到处生成 ini。
// 放到 config/ 下还能和 engine.json 一样进版本库、跨机器共享。
ImGui::GetIO().IniFilename = TINY_IMGUI_INI_PATH;

ImGui::StyleColorsDark();

	// UX-19：150% 缩放的屏幕上固定 16px 的字会偏小，面板/内边距也跟着挤。
	// 做法是"字体按 scale 加载 + 样式尺寸整体 ScaleAllSizes"，两者必须同一个因子，
	// 否则行高与控件尺寸对不上。100% 的机器上这段完全等价于旧行为。
	{
		float scaleX = 1.0f;
		float scaleY = 1.0f;
		glfwGetWindowContentScale(window, &scaleX, &scaleY);
		uiScale = computeUiScale(scaleX, scaleY);
		std::cout << "[ImGui] ui scale | content=" << scaleX << "x" << scaleY
		          << " -> " << uiScale << " (font " << (16.0f * uiScale) << " px)" << std::endl;
		if (uiScale > 1.0f)
			ImGui::GetStyle().ScaleAllSizes(uiScale);
	}

	// E4-c：中文字形。ImGui 自带字体只有 ASCII，编辑器里的中文日志 / 提示 / 模态框
	// 会全部显示成 '?'。这里从系统字体里挑一个装进去（不随仓库分发，避免字体授权问题），
	// 找不到就保持内置字体 —— 英文界面照常可用，只是中文变问号。
	// ImGui 1.92 起字形是按需加载的，不需要预先声明 GlyphRanges。
	for (const char* candidate : { "C:/Windows/Fonts/msyh.ttc",
	                               "C:/Windows/Fonts/msyhl.ttc",
	                               "C:/Windows/Fonts/simhei.ttf",
	                               "C:/Windows/Fonts/simsun.ttc" })
	{
		std::error_code existsError;
		if (!std::filesystem::exists(candidate, existsError))
			continue;
		ImFontConfig fontConfig;
		fontConfig.OversampleH = 2;
		fontConfig.PixelSnapH = true;
		if (ImGui::GetIO().Fonts->AddFontFromFileTTF(candidate, 16.0f * uiScale, &fontConfig) != nullptr)
		{
			std::cout << "[ImGui] font: " << candidate << std::endl;
			break;
		}
	}

	ImGui_ImplGlfw_InitForVulkan(window, true);

	ImGui_ImplVulkan_InitInfo init_info = {};
	init_info.Instance = device.getInstance();
	init_info.PhysicalDevice = device.getPhysicalDevice();
	init_info.Device = device.getDevice();
	init_info.QueueFamily = device.findPhysicalQueueFamilies().graphicsFamily.value();
	init_info.Queue = device.getGraphicsQueue();
	init_info.PipelineCache = VK_NULL_HANDLE;
	init_info.DescriptorPool = imguiPool;
	init_info.MinImageCount = 2;
	init_info.ImageCount = imageCount;
	// 动态渲染：告诉 ImGui 后端不要用 VkRenderPass，改为声明颜色附件格式
	init_info.UseDynamicRendering = true;
	// 注意：这个版本(1.92.6)里字段在 PipelineInfoMain 下，不是顶层
	init_info.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
	init_info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
	init_info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &this->swapchainFormat;
	ImGui_ImplVulkan_Init(&init_info);
}

ImGuiSystem::~ImGuiSystem()
{
	ImGui_ImplVulkan_Shutdown();
	ImGui_ImplGlfw_Shutdown();
	ImGui::DestroyContext();
	vkDestroyDescriptorPool(vulkanDevice.getDevice(), imguiPool, nullptr);
}

void ImGuiSystem::newFrame()
{
	ImGui_ImplVulkan_NewFrame();
	ImGui_ImplGlfw_NewFrame();
	ImGui::NewFrame();
}

void ImGuiSystem::prepareDrawData(FrameInfo& frameInfo)
{

// 编辑器模式：UI 由 EditorLayer 全权构建（它有自己的菜单栏与面板布局），
// 内置的 "Tiny Engine Core" 面板不再绘制。
// 两者不并存，避免两套面板同时修改同一批 EngineSettings 造成控制权歧义。
// T-06：UI 回调从图级黑板取。ImGuiSystem 没有 RenderGraph，靠 FrameInfo 里的哨柄。
const tiny::payload::ConfigCallbacks* callbacks = frameInfo.blackboard != nullptr
? frameInfo.blackboard->find<tiny::payload::ConfigCallbacks>()
: nullptr;
const bool editorMode = callbacks != nullptr && callbacks->isEditorMode && callbacks->isEditorMode();
if (editorMode)
{
if (callbacks->buildEditorUI)
callbacks->buildEditorUI();
ImGui::Render();
return;
}
	// 让面板宽度严格贴合内容：ImGui 的窗口宽度是"历史最大值"，一旦某帧出现过
	// 宽内容（比如一长串路径），窗口就再也不会缩回来，在画面上永久留一块
	// 多余的黑底把场景挡住。每帧清一次尺寸标志，面板宽度就只由当前内容决定。
	// 高度同理 —— 面板变矮时下面不留空块。
	// 决策 134：截图要的是「真实运行路径 + 无 UI」。内置面板里的 FPS 文本每帧都在变，
	// 窗口截图因此永远差 0.02%（实测 466 个像素），金标没法做逐位比对 ——
	// 用 r.ui.panels=false 关掉整套内置面板，就能得到可复现的运行时画面。
	if (!tiny::cvar::Registry::instance().getBool("r.ui.panels"))
	{
		ImGui::Render();
		return;
	}

	ImGui::SetNextWindowSize(ImVec2(0.0f, 0.0f), ImGuiCond_Always);

	ImGui::Begin("Tiny Engine Core");

	renderPerformancePanel(frameInfo.frameTime, frameInfo.displayTelemetry, frameInfo.settings);
	renderStatPanel();
	renderSSAOPanel(frameInfo.settings);
	renderLightingPanel(frameInfo.settings);
	renderBloomPanel(frameInfo.settings);
	renderMotionBlurPanel(frameInfo.settings);
	renderTAAPanel(frameInfo.settings);
	renderWaterPanel(frameInfo.settings);
	renderFogPanel(frameInfo.settings);

	if (frameInfo.cameraTransform)
		renderCameraPanel(*frameInfo.cameraTransform, frameInfo.cameraController);

	renderConfigPanel(frameInfo);

	ImGui::End();
	ImGui::Render();
}

void ImGuiSystem::renderDrawData(VkCommandBuffer commandBuffer)
{
	ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), commandBuffer);
}

void ImGuiSystem::discardFrame()
{
	ImGui::EndFrame();
}

void ImGuiSystem::renderStatPanel()
{
	// P8-2：注册表是唯一的数据源 —— 这里不认识任何具体数字，新增条目自动出现。
	if (!tiny::cvar::Registry::instance().getBool("r.ui.statPanel"))
		return;
	// 第一次打开时展开：默认折叠会让人以为它没生效。
	ImGui::SetNextItemOpen(true, ImGuiCond_Once);
	if (!ImGui::CollapsingHeader("统计注册表（P8-2）"))
		return;

	const auto& entries = tiny::stats::Registry::instance().entries();
	if (entries.empty())
	{
		ImGui::TextUnformatted("还没有任何条目");
		return;
	}

	bool hasTimer = false;
	for (const auto& entry : entries)
	{
		if (entry.kind == tiny::stats::Kind::Timer)
		{
			hasTimer = true;
			break;
		}
	}
	if (!hasTimer)
		ImGui::TextUnformatted("GPU 计时未开启：启动时带 --gpu-timing 或 r.ui.statPanel=1 才有逐 pass 毫秒数");

	constexpr ImGuiTableFlags tableFlags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg |
		ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY;
	if (ImGui::BeginTable("##statreg", 5, tableFlags, ImVec2(0.0f, 240.0f)))
	{
		ImGui::TableSetupColumn("项");
		ImGui::TableSetupColumn("上一帧");
		ImGui::TableSetupColumn("均值");
		ImGui::TableSetupColumn("峰值");
		ImGui::TableSetupColumn("单位");
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableHeadersRow();

		std::string group;
		for (const auto& entry : entries)
		{
			// 分组行：组名只出现一次，省掉一整列宽度。
			if (entry.group != group)
			{
				group = entry.group;
				ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(group.c_str());
				continue;
			}
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(entry.name.c_str());
			ImGui::TableSetColumnIndex(1); ImGui::Text("%.3f", entry.value);
			ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", entry.average);
			ImGui::TableSetColumnIndex(3); ImGui::Text("%.3f", entry.peak);
			ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(entry.unit.c_str());
		}
		ImGui::EndTable();
	}
	ImGui::Text("条目 %d | --stats-registry 可在退出时导出整表", static_cast<int>(entries.size()));
}

void ImGuiSystem::renderPerformancePanel(float dt, const RenderTelemetry& telemetry, EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("Performance", ImGuiTreeNodeFlags_DefaultOpen))
		return;

	ImGui::Text("FPS: %.1f (%.2f ms)", ImGui::GetIO().Framerate, 1000.0f / ImGui::GetIO().Framerate);
	ImGui::Text("Draw Calls : %u", telemetry.drawCalls);
	ImGui::Text("Triangles  : %u", telemetry.triangles);
	ImGui::Text("Vertices   : %u", telemetry.vertices);
	ImGui::Text("Chunks culled: %u", telemetry.subMeshesCulled);
	ImGui::Text("LOD skips  : %u", telemetry.lodSubMeshesSkipped);
	ImGui::Text("LOD blends : %u | switches: %u", telemetry.terrainLodBlends,
		telemetry.terrainLodSwitches);
	ImGui::Text("Terrain indirect groups: %u", telemetry.terrainIndirectGroups);
	ImGui::Text("Terrain LOD: %u / %u / %u", telemetry.terrainLod0Chunks,
		telemetry.terrainLod1Chunks, telemetry.terrainLod2Chunks);
	// D-3 bindless 的收益只体现在这一行：draw call 数不变，但绑定次数从
	// "每个子网格一次"降到"每帧一次"。看着不起眼，它是后面实例化的前提。
	ImGui::Text("Desc. Binds: %u", telemetry.descriptorBinds);
	ImGui::SliderFloat("Render Scale", &settings.renderScale, 0.25f, 1.0f, "%.2f");
}

void ImGuiSystem::renderSSAOPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("SSAO", ImGuiTreeNodeFlags_DefaultOpen))
		return;

	ImGui::Checkbox("Enable SSAO", &settings.ssaoEnabled);

	if (settings.ssaoEnabled)
	{
		ImGui::Indent();
		ImGui::SliderFloat("Radius", &settings.ssaoRadius, 0.1f, 3.0f, "%.2f");
		ImGui::SliderFloat("Bias", &settings.ssaoBias, 0.0f, 0.2f, "%.3f");
		ImGui::SliderInt("Samples", &settings.ssaoKernelSize, 4, 64);
		ImGui::Unindent();
	}
}

void ImGuiSystem::renderLightingPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("Lighting", ImGuiTreeNodeFlags_DefaultOpen))
		return;

	ImGui::SliderFloat("Exposure", &settings.exposure, 0.1f, 5.0f);
	ImGui::SliderFloat3("Sun Direction", &settings.directionalLightDir.x, -1.0f, 1.0f);
	ImGui::ColorEdit3("Sun Color", &settings.directionalLightColor.x);
}

void ImGuiSystem::renderBloomPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("Bloom", ImGuiTreeNodeFlags_DefaultOpen))
		return;

	ImGui::Checkbox("Enable Bloom", &settings.bloomEnabled);

	if (!settings.bloomEnabled)
		return;

	ImGui::Indent();
	// 阈值作用在线性 HDR 上：1.0 附近 ≈ "刚好纯白"，调高只让最强的过曝区起辉光
	ImGui::SliderFloat("Threshold", &settings.bloomThreshold, 0.0f, 4.0f, "%.2f");
	ImGui::SliderFloat("Soft Knee", &settings.bloomKnee, 0.01f, 2.0f, "%.2f");
	ImGui::SliderFloat("Intensity", &settings.bloomIntensity, 0.0f, 0.5f, "%.3f");
	ImGui::Unindent();
}

void ImGuiSystem::renderMotionBlurPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("Motion Blur"))
		return;

	ImGui::Checkbox("Enable Motion Blur", &settings.motionBlurEnabled);
	if (settings.motionBlurEnabled)
	{
		ImGui::Indent();
		ImGui::SliderFloat("Strength", &settings.motionBlurStrength, 0.0f, 2.0f, "%.2f");
		ImGui::SliderFloat("Max Radius", &settings.motionBlurMaxRadius, 0.005f, 0.15f, "%.3f");
		ImGui::TextDisabled("Camera reprojection blur (10 samples)");
		ImGui::Unindent();
	}
}

void ImGuiSystem::renderTAAPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("TAA"))
		return;

	ImGui::Checkbox("Enable TAA", &settings.taaEnabled);
	ImGui::SetItemTooltip("时域抗锯齿：抖动画面的同时混合历史帧，专门处理远处几何边缘");
	if (settings.taaEnabled)
	{
		ImGui::Indent();
		ImGui::SliderFloat("History Blend", &settings.taaBlend, 0.0f, 0.98f, "%.2f");
		ImGui::SetItemTooltip("越高越稳，但快速运动时拖影更明显");
		ImGui::SliderFloat("Jitter Scale", &settings.taaJitterScale, 0.0f, 1.5f, "%.2f");
		ImGui::SetItemTooltip("亚像素抖动幅度；0 = 只做历史混合，方便对比");
		ImGui::TextDisabled("Halton(2,3) | history reset on resize/toggle");
		ImGui::Unindent();
	}
}

void ImGuiSystem::renderWaterPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("Water"))
		return;

	ImGui::Checkbox("Enable Water", &settings.waterEnabled);
	ImGui::SetItemTooltip("地形/体素场景里的透明水面；没有地面时不绘制");
	if (settings.waterEnabled)
	{
		ImGui::Indent();
		ImGui::SliderFloat("Level", &settings.waterLevel, -10.0f, 20.0f, "%.2f");
		ImGui::SliderFloat("Wave Strength", &settings.waterWaveStrength, 0.0f, 2.0f, "%.2f");
		ImGui::SliderFloat("Wave Speed", &settings.waterWaveSpeed, 0.0f, 2.0f, "%.2f");
		ImGui::Checkbox("Planar Reflection", &settings.waterPlanarReflection);
		ImGui::SetItemTooltip("半分辨率镜像反射：远水能映出对岸/山体；关闭则退回环境贴图");
		ImGui::Checkbox("Screen Space Reflection", &settings.ssrEnabled);
		ImGui::SetItemTooltip("近场屏幕空间反射：岸线/桥墩等屏幕内几何会映在水面上；屏幕外仍靠平面反射");
		if (settings.ssrEnabled)
			ImGui::SliderFloat("SSR Max Distance", &settings.ssrMaxDistance, 50.0f, 500.0f, "%.0f m");
		ImGui::TextDisabled("Fresnel reflection + depth absorption");
		ImGui::Unindent();
	}
}

void ImGuiSystem::renderFogPanel(EngineSettings& settings)
{
	if (!ImGui::CollapsingHeader("Atmosphere / Fog"))
		return;

	ImGui::Checkbox("Enable Fog", &settings.fogEnabled);
	ImGui::SetItemTooltip("Distance fade toward the horizon color for terrain, water and glass");
	if (settings.fogEnabled)
	{
		ImGui::Indent();
		ImGui::SliderFloat("Start", &settings.fogStart, 0.0f, 500.0f, "%.0f m");
		ImGui::SliderFloat("Density", &settings.fogDensity, 0.0f, 0.003f, "%.5f");
		ImGui::TextDisabled("1/m | 0.00045 ~ 34%% at 1km, 83%% at 4km");
		ImGui::Unindent();
	}
}

void ImGuiSystem::renderCameraPanel(TransformComponent& cameraTransform, CameraController* controller)
{
	if (!ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen))
		return;

	glm::vec3 position = cameraTransform.getTranslation();
	if (ImGui::DragFloat3("Position", &position.x, 0.1f))
		cameraTransform.setTranslation(position);

	glm::vec3 eulerAngles = glm::degrees(cameraTransform.getEuler());
	if (ImGui::DragFloat3("Rotation", &eulerAngles.x, 1.0f))
		cameraTransform.setEuler(glm::radians(eulerAngles));

	if (!controller) return;

	ImGui::Separator();

	const char* modeName = (controller->getMode() == CameraController::Mode::FPS) ? "FPS" : "Orbit";
	ImGui::Text("Mode: %s  (RMB=FPS / MMB=Orbit)", modeName);
ImGui::TextDisabled("WASD: move  |  Q/E: down/up  |  Shift: sprint");
ImGui::TextDisabled("Hold RMB: look  |  Hold MMB: orbit  |  Wheel: speed/zoom");

	ImGui::SliderFloat("Move Speed", &controller->moveSpeed, 0.5f, 50.0f, "%.1f");
	ImGui::SliderFloat("Sprint Boost", &controller->sprintMultiplier, 1.5f, 10.0f, "%.1fx");
	ImGui::SliderFloat("Look Sensitivity", &controller->lookSensitivity, 0.01f, 1.0f, "%.2f");
	ImGui::SliderFloat("Scroll Speed", &controller->scrollSpeed, 1.0f, 50.0f, "%.1f");
	ImGui::Checkbox("Smooth Camera", &controller->smoothEnabled);
	if (controller->smoothEnabled)
	{
		ImGui::Indent();
		ImGui::SliderFloat("Smooth Factor", &controller->smoothFactor, 1.0f, 30.0f, "%.1f");
		ImGui::Unindent();
	}
}

void ImGuiSystem::renderConfigPanel(FrameInfo& frameInfo)
{
// T-06：回调在图级黑板上，这里取一次，Save/Reload 两个按钮共用。
const tiny::payload::ConfigCallbacks* callbacks = frameInfo.blackboard != nullptr
? frameInfo.blackboard->find<tiny::payload::ConfigCallbacks>()
: nullptr;

	if (!ImGui::CollapsingHeader("Config", ImGuiTreeNodeFlags_DefaultOpen))
		return;

	const std::string& fullPath = EngineConfig::getConfigPath();

	// 只显示文件名，完整路径放进 tooltip。
	//
	// 为什么：完整路径是绝对路径，可能有五十多个字符 —— ImGui 的窗口宽度是
	// 由内容撑开的，一行长文本会把整个面板拉宽一大截（实测从 283px 变成 583px），
	// 把画面左上角一大块都盖住。而且这个工程的路径里带中文目录名，
	// 默认字体没有对应字形，会渲染成一串 "???"。
	const size_t slash = fullPath.find_last_of("/\\");
	const std::string fileName = (slash == std::string::npos) ? fullPath : fullPath.substr(slash + 1);

	ImGui::TextUnformatted(("File: " + fileName).c_str());
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("%s", fullPath.c_str());

	// 两个按钮各占一半宽度。注意 ImGui 的按钮文字如果超出按钮宽度会被裁掉，
	// 所以宽度按可用区域算，不要写死。
	const float spacing = ImGui::GetStyle().ItemSpacing.x;
	const float half = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;

if (ImGui::Button("Save", ImVec2(half, 0.0f)) && callbacks != nullptr && callbacks->save)
callbacks->save();

	ImGui::SameLine();

if (ImGui::Button("Reload", ImVec2(half, 0.0f)) && callbacks != nullptr && callbacks->load)
callbacks->load();

	ImGui::TextDisabled("(exit also saves)");

	// 上一次读/写的结果。放在这里而不是只打控制台，是因为"点了保存但没生效"
	// 这类问题必须在眼睛能看到的地方回答，不能要求用户去翻日志。
	// 状态里可能带路径，所以让它自动换行，避免又把面板撑宽。
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(EngineConfig::getLastStatus().c_str());
	ImGui::PopTextWrapPos();
}
