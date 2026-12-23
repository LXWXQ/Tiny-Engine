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
#include "Render/AssetThumbnailCache.h"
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
#include "Core/ApplicationInternal.h"

using tiny::appdetail::kViewportSettleFrames;
#include "Core/Profiler.h"
#include "RHI/GpuProfiler.h"
#include "RHI/Breadcrumbs.h"
#include "Core/TemporaryHashmap.h"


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

    // 决策 169：管线重建只置位，帧首统一重建（不能在 UI 构建期做）。
    services.requestPipelineRebuild = [this]()
    {
        pendingPipelineRebuild = true;
    };

    // 视口纹理的 ImGui 句柄。按 frame slot 各一张，因为两帧在飞时
    // 第 N+1 帧写视口会覆盖 GPU 仍在采样的第 N 帧内容。
    services.getViewportTextureId = [this](uint32_t frameSlot) -> ImTextureID
    {
        if (!editorViewportTexturesCreated || frameSlot >= kFramesInFlight)
            return (ImTextureID)0;
        return (ImTextureID)(uintptr_t)editorViewportImGuiSets[frameSlot];
    };
	// B16：材质预览球。面板每帧传一次当前材质；只有 baseColor/metallic/roughness
	// 变化时才重算 128² 预览并重新注册 ImGui 纹理句柄。
	services.materialPreview = [this](const Material* material) -> ImTextureID
	{
		if (material == nullptr)
		{
			return (ImTextureID)0;
		}

		if (materialPreviewSphere == nullptr)
		{
			materialPreviewSphere = std::make_unique<MaterialPreviewSphere>(*vulkanDevice, renderer->getCommandPool());
		}

		if (!materialPreviewSphere->update(*material))
		{
			return (ImTextureID)(uintptr_t)materialPreviewImGuiSet;
		}

		if (materialPreviewImGuiSet != VK_NULL_HANDLE)
		{
			ImGui_ImplVulkan_RemoveTexture(materialPreviewImGuiSet);
			materialPreviewImGuiSet = VK_NULL_HANDLE;
		}

		Texture* previewTexture = materialPreviewSphere->texture();
		if (previewTexture == nullptr)
		{
			return (ImTextureID)0;
		}

		materialPreviewImGuiSet = ImGui_ImplVulkan_AddTexture(previewTexture->getSampler(),
			previewTexture->getView(),
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		return (ImTextureID)(uintptr_t)materialPreviewImGuiSet;
	};

    // B22：资产缩略图。CPU 着色 + 纹理上传都在缓存层里，这里只负责把 Texture*
    // 注册成 ImGui 句柄；按 Texture* 复用，同一个资产换文件后拿到的是新纹理。
    services.assetThumbnail = [this](const std::string& absolutePath) -> ImTextureID
    {
        if (assetThumbnailCache == nullptr)
            assetThumbnailCache = std::make_unique<AssetThumbnailCache>(*vulkanDevice,
                                                                       renderer->getCommandPool());
        Texture* texture = assetThumbnailCache->textureFor(absolutePath);
        if (texture == nullptr)
            return (ImTextureID)0;

        const auto found = assetThumbnailImGuiSets.find(texture);
        if (found != assetThumbnailImGuiSets.end())
            return (ImTextureID)(uintptr_t)found->second;

        const VkDescriptorSet set = ImGui_ImplVulkan_AddTexture(texture->getSampler(),
                                                                texture->getView(),
                                                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        assetThumbnailImGuiSets.emplace(texture, set);
        return (ImTextureID)(uintptr_t)set;
    };

    editorLayer = std::make_unique<editor::EditorLayer>();
    // 命令行显式给了 --scene 时，编辑器要打开的初始场景就应该是它，而不是硬编码的 main.scene.json；
    // 否则编辑器自检（EditorLayer::selfTestWithScene 断言 26 个场景组件）与 --scene 指定的场景对不上。
    const std::string editorInitialScene = diagnosticsOptions.scenePath.empty()
        ? (std::string(TINY_RESOURCE_DIR) + "Scenes/main.scene.json")
        : diagnosticsOptions.scenePath;
    editorLayer->initialize(services, editorInitialScene, !diagnosticsOptions.scenePath.empty());
    editorLayer->setGameplay(gameplayPtr.get());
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
    // B22：缩略图的 ImGui 句柄必须先摘掉，缓存析构时纹理才不会被 ImGui 继续引用。
    for (const auto& entry : assetThumbnailImGuiSets)
    {
        if (entry.second != VK_NULL_HANDLE)
            ImGui_ImplVulkan_RemoveTexture(entry.second);
    }
    assetThumbnailImGuiSets.clear();
    assetThumbnailCache.reset();

    editorLayer.reset();
}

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
