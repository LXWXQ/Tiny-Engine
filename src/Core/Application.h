#pragma once
#include "RHI/Device.h"
#include "RHI/Swapchain.h"
#include "RHI/Renderer.h"
#include "RHI/GBuffer.h"
#include "RHI/Texture.h"
#include "Core/DescriptorManager.h"
#include "Core/ImGuiSystem.h"
#include "Core/EngineConfig.h"
#include "Core/JobSystem.h"
#include "Render/RenderPipeline.h"
#include "Render/IBLBaker.h"
#include "Render/RenderResources.h"

namespace tiny::viewext { class SkyOcclusionDebugExtension; }
#include "Render/LightSources.h"
#include "Render/PreviewSphere.h"
#include "Render/ClusteredLighting.h"
#include "Render/ClusterBuildPass.h"
#include "Render/AutoExposurePass.h"
#include "Render/Fireflies.h"
#include "RHI/RenderGraph.h"
#include "RHI/GpuTimer.h"
#include "RHI/PassQueryStats.h"
#include "RHI/ScreenshotCapture.h"
#include "RHI/RenderDocHook.h"
#include "RHI/GpuProfiler.h"
#include "Scene/Scene.h"
#include "Editor/EditorLayer.h"
#include <memory>
#include <unordered_map>
#include <chrono>
#include <array>

class ComputeProbePass;
class CrossQueueProbePass;
class PresentPass;
class UiCompositePass;
class EditorOverlayPass;
class SSAOPass;
class SsgiPass;
class LightingPass;
class ShadowPass;
class TerrainTileSystem;
class VirtualShadowMap;
class TAAPass;
class ITemporalUpscaler;
class SubresourceProbePass;
class GeometryPass;
class ParticlePass;
class ReflectionPass;
class PondPass;
class FaunaPass;
class SSRPass;
class SunFlarePass;
class AssetThumbnailCache;

namespace gameplay { class Gameplay; }

class FirstApp
{
public:
	explicit FirstApp(const diag::Options& options);
	~FirstApp();

	FirstApp(const FirstApp&) = delete;
	FirstApp& operator=(const FirstApp&) = delete;

	void run();

	// ---- 无人值守自检（D-2 新增）----
	// 为什么不只在 UI 上勾选：ImGui 的复选框没法在无人值守的验证流程里点。
	// 但"关掉某个 Pass"恰恰是最容易出验证层错误的分支 —— 中间目标整帧
	// 没人写（布局一直停在 UNDEFINED），后面的 Pass 却仍然声明要采样它。
	// 所以把开关和固定帧数的跑法暴露出来，由命令行参数驱动，
	// 这样这些分支也能进"零验证层输出"的回归检查。
	void setBloomEnabled(bool enabled);
	void setSSAOEnabled(bool enabled);
	void setGpuSceneEnabled(bool enabled);
	void setGpuSceneForced(bool forced);
	void setGpuMergedBuffers(bool enabled);

	// 决策 144：--scene 会在 main 的 setter 之后重建场景设置，这两个开关按请求值补落一次。
// 决策 145：gpuSceneEnabled / gpuSceneForce / gpuMergedBuffers 的唯一来源是 CVar
// （r.gpuscene.*），这两个 Requested 字段随转发链一起删除。
	void setHiZEnabled(bool enabled);
    void setMeshletCullEnabled(bool enabled);
    // 成本模型探针（--meshlet-instances N）：N>1 时每条 meshlet 命令把同一簇画 N 遍。
    // 簇数不变、每簇顶点/图元工作翻 N 倍，用来分辨「每簇/每绘制固定成本」与「每顶点成本」；
    // >1 时画面是错的（同一簇叠 N 遍），只用于计时，不许当作可用特性。
    void setMeshletDebugInstances(uint32_t count);
    // 决策 111 探针（--meshlet-per-cluster）：true = 逐簇间接命令（P6-3 对照臂）；
    // false（默认）= 全索引单命令，剔除结果由顶点着色器读 state[] 退化不可见簇。
    void setMeshletPerCluster(bool on);

    // 决策 142：判据机位。每帧绕 Y 轴匀速摇 N 个屏幕像素（旋转的屏幕位移与深度无关）。
    void setCameraPan(float pixelsPerFrame);
    // A25（决策 181）：`--cvar-at-frame` 的解析结果，render() 每帧检查一次。
    void setCvarTimeline(std::vector<std::string> entries);
    void setMeshletFullIndex(bool on);
    // 决策 116：meshlet 替换绘制（场景里同名模型退出合并批次，由 meshlet 用它的世界矩阵画）。
    void setMeshletReplace(bool on);
    void setMeshletLodDebug(bool on);
    void setMeshletLodBasePixels(float pixels);
    // 决策 129：引擎级 CVar 注册表 —— "name=value" 通用入口，
    // 专用开关与 --set 共用同一条应用路径（避免「加了开关忘了脚本」这类漂移）。
    static void registerEngineCVars();
    // 把注册表里的当前值推给具体子系统（应用期调用，必须在装载资产之前）。
    void applyEngineCVars();
    void setMeshletCheapFrag(bool on);
    // P6-3 复辟（2A/2B）：Hi-Z 金字塔生产 + 簇遮挡剔除的开关（--no-meshlet-hiz / r.meshlet.hzb）。
    void setMeshletHiz(bool on);
    // P6-5 ⑤：可见性缓冲接进 G-Buffer（r.meshlet.visibility / --meshlet-visibility）。
    void setMeshletVisibility(bool on);
    // P6-3 装配：打开后 GeometrySystem 每帧多画一条整批簇的间接命令；assetPath 为空则不装载。
    void setMeshletRender(bool enabled, const std::string& assetPath);
	// F6：关掉级联阴影（排查 / 对比截图用）。
	void setShadowsEnabled(bool enabled);
	// P4-5：阴影退回 CPU 逐模型提交（--no-shadow-batch，排查 / A-B 对比用）。
	void setShadowGpuBatchEnabled(bool enabled);
// P4 验收②的计时实验开关：只停 CSM 级联绘制，VSM 保持原样。
void setCsmEnabled(bool enabled);
	// P4-6：虚拟阴影图开关（--vsm / --no-vsm）。必须在 initialize 之前调用 ——
	// 它决定启动时要不要建 512 MiB 的图集，运行期改了也不会重建描述符。
	void setVsmEnabled(bool enabled);
	// TAA：无人值守自检里对比开关效果。
	void setTAAEnabled(bool enabled);
	void setTAAMatrixReprojection(bool enabled);
	void setVelocityProbe(bool enabled);
	void setVelocityDiffView(bool enabled);   // 决策 136：速度差可视化
	void setVelocityRawView(bool enabled);    // 决策 136：速度附件原样可视化
	void setTAAClassicKernel(bool enabled);
	// P5-4 的回退开关：运动模糊退回全屏相机速度。
	void setMotionBlurMatrix(bool enabled);
	void setWaterEnabled(bool enabled);
	void setSSREnabled(bool enabled);
	void setTerrainBatchEnabled(bool enabled);
	void setGpuSceneMinScreenPixels(float pixels);
	void setGpuSceneExternalDebugCount(uint32_t count);
	void setStreamingWorldEnabled(bool enabled, int32_t radius);
	void setStreamingFly(bool enabled, float speed);

	void setStreamingFlyRadius(float radius);
	void setStreamingBudget(float milliseconds);
	// --update-profile：把分阶段计时开关转给 Scene。
	void setUpdateProfiling(bool enabled);
	void setOriginRebaseEnabled(bool enabled);
	void setOriginRebaseThreshold(float threshold);
	void setCrossQueueTestEnabled(bool enabled);
	void setResizeTestEnabled(bool enabled);
	void setMaterialStressEnabled(bool enabled);
	void setSubresourceTestEnabled(bool enabled);
	void setComputeProbeEnabled(bool enabled);
	int  runSubresourceErrorSelfTest();
	int  runDeviceFaultSelfTest();
	// TD-03 dynamic-resolution interface: change intermediate render targets
	// without recreating pipelines or the swapchain.
    bool meshletCullRequested = false;
uint32_t meshletDebugInstancesRequested = 1u;
    bool meshletPerClusterRequested = false;
    float cameraPanPixelsRequested = 0.0f;
    std::vector<std::string> cvarTimelineRequested;
    // A25：曝光平滑器的状态（seeded=false 时下一帧直接落到目标，启动不爬坡）。
    float smoothedExposure = 1.0f;
    bool exposureSeeded = false;
    // 决策 257 修正：气候带每帧只回滚它自己改写的 EngineSettings 字段。基线在启动后
    // 第一次渲染时取（含 --no-taa / --no-ssao 等启动覆盖），之后每当
    // Scene::syncSceneSettings() 真正执行过（版本号变化）再重取。
    EngineSettings climateBaseline{};
    uint64_t climateBaselineSyncRevision = 0;
    bool climateBaselineValid = false;
    // `--cvar-at-frame` 每条规则是否已执行（按 entries 下标对齐）。
    std::vector<bool> cvarTimelineApplied;
    bool meshletFullIndexRequested = false;
    bool meshletLodDebugRequested = false;
    float meshletLodBasePixelsRequested = 0.0f;
    bool meshletCheapFragRequested = false;
    bool meshletReplaceRequested = false;
    bool meshletRenderRequested = false;
    std::string meshletRenderAssetPath;

	void setRenderScale(float scale);
	// UX-19：按显示器工作区收敛窗口尺寸。工作区是逻辑像素（150% 缩放时
	// 1920x1080 的屏幕在 GLFW 里就是 1280x720），所以固定用 1920x1080 会把
	// 窗口撑出屏幕，右下角的面板和状态栏永远点不到。
	static void computeWindowSize(int workWidth, int workHeight, int& width, int& height);
	int  runHeadlessSelfTest(int frames);


	// 场景编辑器（--editor）。默认关闭；关闭时引擎行为与改造前完全一致。
	void setEditorEnabled(bool enabled) { editorRequested = enabled; }
	bool isEditorActive() const { return editorRequested; }

	// W1：配置存取。ImGui 面板上的 Save/Load 按钮走这里 ——
	// 让"面板改的参数"和"启动时读的参数"共用同一条代码路径，
	// 避免出现"UI 保存的格式和启动读的格式不一致"这种低级但难查的问题。
	void saveConfig();
	void loadConfig();

private:
	void initWindow(const std::string& title);
	void loadAllPBRTextures();
	void createUniformBuffers();
	void initMaterials();

	void update(float dt);
	void render(float dt);
	bool handleWindowMaintenance();
	void recreateSwapchain(VkExtent2D framebufferExtent);
	void recreateRenderTargets(VkExtent2D renderExtent);
	void rebuildGlobalDescriptors();
	VkExtent2D getDesiredRenderExtent() const;
	void materialStressStep();
	void finalizeDiagnostics();

	GLFWwindow* window = nullptr;
	std::unique_ptr<Device> vulkanDevice;
	std::unique_ptr<MaterialPreviewSphere> materialPreviewSphere;   // B16：材质预览球
	VkDescriptorSet materialPreviewImGuiSet = VK_NULL_HANDLE;       // B16：ImGui 注册的预览纹理
	std::unique_ptr<AssetThumbnailCache> assetThumbnailCache;              // B22：资产缩略图缓存
	std::unordered_map<const void*, VkDescriptorSet> assetThumbnailImGuiSets; // B22：按 Texture* 复用的句柄
	std::unique_ptr<Swapchain> vulkanSwapchain;
	std::unique_ptr<Renderer> renderer;
	std::array<std::unique_ptr<GBuffer>, kFramesInFlight> gBuffers;
	std::unique_ptr<DescriptorManager> descriptorManager;
	std::unique_ptr<Scene> scene;
	std::unique_ptr<JobSystem> jobSystem;
	std::unique_ptr<ImGuiSystem> imguiSystem;
	std::unique_ptr<IBLBaker> iblBaker;
	ComputeProbePass* computeProbePassPtr = nullptr;
	CrossQueueProbePass* crossQueueProbePassPtr = nullptr;
	SubresourceProbePass* subresourceProbePassPtr = nullptr;
	PresentPass* presentPassPtr = nullptr;
	UiCompositePass* uiCompositePassPtr = nullptr;
	EditorOverlayPass* editorOverlayPassPtr = nullptr;
	bool editorOverlayInitialized = false;
	SSAOPass* ssaoPassPtr = nullptr;
	SsgiPass* ssgiPassPtr = nullptr;   // A21
	LightingPass* lightingPassPtr = nullptr;   // A21：接 SSGI 采样器用
	// F6：级联阴影。指针不拥有对象（unique_ptr 在 init 里，随渲染管线走）。
	ShadowPass* shadowPassPtr = nullptr;
	// P4-2：虚拟阴影图的资源骨架。只有 --dump-vsm-resources 时才会真正建图集，
	// 其余情况只建立 CPU 侧状态（页分配器 + 页表镜像）。
	std::unique_ptr<VirtualShadowMap> virtualShadowMap;
// A5：地形瓦片系统（四叉树 LOD）。几何与阴影 Pass 都引用它。
std::unique_ptr<TerrainTileSystem> terrainTileSystem;
	// TAA：Glass 之后、Bloom 之前，负责抖动重建与历史混合。
	TAAPass* taaPassPtr = nullptr;
	// P5-5 的接缝：所有时域上采样都从这个指针走，底下是 TAA。
	ITemporalUpscaler* temporalUpscaler = nullptr;
	// F6-06：太阳盘 + 镜头光晕，TAA 之后、Bloom 之前（只用于调试观察）。
	SunFlarePass* sunFlarePassPtr = nullptr;
	// C1：半分辨率平面反射（Lighting 之后、Glass/Water 之前）。
	ReflectionPass* reflectionPassPtr = nullptr;
// 决策 254：池塘平面反射跟随池塘水位（ApplicationRender 用 basins 选镜面水位）。
PondPass* pondPassPtr = nullptr;
	// F6-01：水面近场 SSR（Lighting/Reflection 之后、Water 之前）。
	SSRPass* ssrPassPtr = nullptr;
	GeometryPass* geometryPassPtr = nullptr;
	bool reflectionDescriptorsEnabled = false;
	bool ssrDescriptorsEnabled = false;


	RenderPipeline renderPipeline;

	// D-1(b)：渲染图 + 帧内资源登记表
	std::unique_ptr<RenderGraph> renderGraph;

	// P0：诊断基础设施（随用随开）。
	diag::Options diagnosticsOptions;
	GpuTimer gpuTimer;
	PassQueryStats passQueryStats;
	RenderDocHook renderDoc;
	GpuProfiler gpuProfiler;
	// P8-3：视图扩展点。6 个钩子 + 注册期订阅（往链里插后处理/Pass）。
	tiny::viewext::ExtensionRegistry viewExtensions;
	ScreenshotCapture screenshotCapture;
	bool screenshotAutoTarget = false;
	bool diagnosticsFinalized = false;
	std::unique_ptr<RenderResources> renderResources;

	// P7-2（决策 162）：天光可见度体积由扩展持有，这里只留一个非拥有指针，
	// 每帧把它的缓冲区与参数抄进 RenderResources 给 LightingPass 用。
	tiny::viewext::SkyOcclusionDebugExtension* skyVisibilityExtension = nullptr;

	// TM-13：点光源清单（CPU 侧）与聚簇构建结果（每帧重建）。
	LightSources lightSources;
	// 萤火虫：光源本体要画出来，所以既喂光照（LightSources）也喂粒子管线（ParticlePass）。
	Fireflies fireflies;
	ParticlePass* particlePassPtr = nullptr;
	float fireflyClock = 0.0f;
	float gameplayClock = 0.0f;
	// 生灵与玩法：持有 fauna::World 与探索进度，FaunaPass 只读它的实例。
	std::unique_ptr<gameplay::Gameplay> gameplayPtr;
	ClusteredLighting clusteredLighting;
	// TM-13 第二步：GPU 建簇那一次 dispatch 的宿主（不持有所有权，管线由 RenderPipeline 管）。
	ClusterBuildPass* clusterBuildPassPtr = nullptr;
	// F6-02：自动曝光的降约 Pass。每帧开头读回统计并推进曝光值，
	// 结果写进 FrameInfo::exposureOverride（不碰场景设置）。
	AutoExposurePass* autoExposurePassPtr = nullptr;

	std::array<VkBuffer, kFramesInFlight> globalUboBuffers{};
	std::array<VmaAllocation, kFramesInFlight> globalUboAllocations{};
	std::array<void*, kFramesInFlight> uboMapped{};

	std::unique_ptr<Texture> environmentTex;

	// 决策 235：天空球贴图（等距柱状 HDR，Poly Haven CC0）。nullptr 时回落环境贴图。
	std::unique_ptr<Texture> skyTex;

	// R-06：水面法线贴图。世界 XZ 平铺，必须用 wrapped mip 链，
	// 否则 mip 各层边缘 clamp 会在水面重复边界上形成色带。
	std::unique_ptr<Texture> waterNormalTex;

	// Last successfully rendered camera view-projection. PresentPass uses it
	// to compute screen-space camera motion vectors.
	glm::mat4 previousViewProjection{ 1.0f };
	bool hasPreviousViewProjection = false;

	std::chrono::high_resolution_clock::time_point currentTime;
	std::chrono::high_resolution_clock::time_point lastPerfLog;
	uint32_t framesSincePerfLog = 0;
	// P7-5：随机灯采样的抖动种子。按渲染帧单调递增，取模 64 交给 TAA 时域累积；
	// 用成员而不是时钟，保证同帧号的可复现性（金标与 A/B 对比都要它）。
	uint64_t stochasticLightFrame = 0;
	// P5-2 验收开关：TAAPass 在 initAll() 里创建，这里只记下来、创建后转发。
	bool taaMatrixReprojection = false;
	bool velocityProbe = false;
	bool velocityDiffView = false;
	bool velocityRawView = false;
	bool taaClassicKernel = false;
	// P2-6：灯数只在与上一次打印不同时打一行，避免每帧刷屏。
	uint32_t loggedAppliedLights = 0xFFFFFFFFu;
	// A1：场景灯（LightComponent）数量变化时才打印，避免刷屏。
	uint32_t loggedSceneLights = 0xFFFFFFFFu;
		uint32_t loggedDirectionalLights = 0xFFFFFFFFu;
	double updateMsAccum = 0.0;
	double renderMsAccum = 0.0;
	uint32_t profiledFrames = 0;

	// 自检会故意把 bloom/ssao 关掉，如果照常自动保存，一次回归跑下来
	// 就把用户调好的配置改成了"全关"。所以自检模式下禁掉退出自动保存。
	// ---- 场景编辑器 ----
	std::unique_ptr<editor::EditorLayer> editorLayer;
	bool editorRequested = false;
	void initEditor();
	void shutdownEditor();
	// TD-09：编辑器离屏视口的资源生命周期。
	// 由编辑器报尺寸、引擎在帧首统一应用 —— 不能在 UI 构建期重建纹理，
	// 那时命令缓冲已经在录制，vkDeviceWaitIdle 会直接死锁。
	void createEditorViewportTextures(VkExtent2D extent);
	void destroyEditorViewportTextures();
	void removeEditorViewportImGuiTextures();

	VkSampler editorViewportSampler = VK_NULL_HANDLE;
	std::array<VkDescriptorSet, kFramesInFlight> editorViewportImGuiSets{};
	bool editorViewportTexturesCreated = false;

	// 编辑器请求的视口尺寸。这个值**粘住**不清零：编辑器只在尺寸变化时才上报，
	// 引擎靠"它连续若干帧没再变"判断拖拽已经停下。
	VkExtent2D pendingEditorViewportExtent{ 0, 0 };
	// 上一次上报发生在第几帧。用于视口尺寸防抖（见 update() 里的说明）。
	uint64_t viewportRequestFrame = 0;
	// 每帧递增的计数器，仅用于视口尺寸防抖。
	uint64_t viewportDebounceClock = 0;

	// 决策 169：管线重建请求（面板按钮 / 线框档切换）。
	// UI 层只置位，真正重建在 update() 帧首做 —— 那里命令缓冲还没开始录制。
	bool pendingPipelineRebuild = false;
	// 上一次建管线时的线框档，用来发现「用户切了档」。
	bool lastWireframePipelineMode = false;

	bool suppressAutoSave = false;
	// F2-a：流送世界。streamingWorldEntity 是 TerrainStreamingComponent 的持有者，
	// 换成坐标后 Scene::refreshStreamingTerrain 会按它增删 chunk 实体。
	bool streamingWorldEnabled = false;
	int32_t streamingWorldRadius = 3;
	bool streamingFlyEnabled = false;
	float streamingFlySpeed = 12.0f;
	float streamingFlyAngle = 0.0f;
	float streamingFlyRadius = 220.0f;
	double streamingFlyTravel = 0.0;
	entt::entity streamingWorldEntity = entt::null;
	// F3：体素世界管理器实体（--voxel-world）。
	entt::entity voxelWorldEntity = entt::null;
	bool resizeTestEnabled = false;
	bool materialStressEnabled = false;
	uint32_t materialStressPendingSlot = kInvalidMaterialSlot;
	uint32_t materialStressCycles = 0;
	uint32_t materialStressBaselineUsed = 0;
	uint32_t materialStressMaxPending = 0;
	VkExtent2D currentRenderExtent{};
};
