#pragma once

// P8-3：视图扩展点。
//
// UE 的 ISceneViewExtension 有 19 个钩子（SetupViewFamily / PreRenderView_RenderThread /
// SubscribeToPostProcessingPass / ...）。我们只抄真正用得到的 6 个 + 一个 post-process 订阅口：
//
//   setupView          相机/视图准备好、Pass 注册之前
//   beginFrame         本帧 Pass 注册之前（可以改设置、写黑板）
//   prePass / postPass 某个 Pass 录制前后（**只读观察**，这里加 Pass 会破坏遍历）
//   prePostProcess     后处理链开始之前（锚点 Pass 之前的 prePass 时触发一次）
//   endFrame           渲染图录制结束之后
//
// 「往链里插一段」不走 prePass/postPass，而走 subscribePostProcess / subscribePass：
// 订阅在 **Pass 注册阶段**（RenderPipeline::registerAll）按锚点前后执行，所以插进来的
// Pass 在渲染图里处在正确位置。prePass/postPass 留作只读观察（统计、调试叠加、强制设置），
// 那里加 Pass 会在 endFrame 的遍历中改 vector。
//
// 不抄的：19 个钩子全量、ESceneViewExtensionFlags、FSceneViewFamily 的 60 个字段。
// 值得抄的副产品在计划书里写着：多视图（编辑器缩略图、反射捕捉、分屏）不需要改架构。

#include "RHI/RenderGraph.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

namespace tiny::viewext
{

// 视图信息：扩展可以改它（改完由调用方生效），所以按引用传。
struct ViewInfo
{
    glm::mat4 view{ 1.0f };
    glm::mat4 projection{ 1.0f };
    VkExtent2D extent{};
    float deltaSeconds = 0.0f;
    uint64_t frameNumber = 0;
};

// 后处理插入点。锚点是 Pass 名，见 RenderPipeline::registerAll 的调用顺序。
enum class Stage : uint32_t
{
    AfterBasePass = 0,   // 锚点 Lighting 之后
    BeforeTAA,           // 锚点 TAA 之前
    AfterTAA,            // 锚点 TAA 之后
    BeforePresent,       // 锚点 Present 之前
    Count
};

const char* stageName(Stage stage);
const char* anchorName(bool after);

enum class Anchor : uint32_t
{
    Before = 0,
    After = 1
};

// P8-3 第二步：后处理链的「输入置换点」。
//
// 扩展在 `BeforePresent` 插完自己的 Pass 后，把它写出的纹理登记到图级黑板；
// PresentPass 优先采样它，读不到就退回 `resources.taaOutput[frame]`。
// 没有这一层，「新增一个后处理」就必须改 PresentPass（多一个文件）。
struct PresentSourceOverride
{
    RenderGraph::TextureHandle texture;
};

class IViewExtension
{
public:
    virtual ~IViewExtension() = default;

    // 必给：出现在 --viewext-list 与日志里。
    virtual const char* name() const = 0;

    virtual void setupView(ViewInfo& info) { (void)info; }
    virtual void beginFrame(RenderGraph& graph, RenderGraphBlackboard& board) { (void)graph; (void)board; }
    virtual void prePass(RenderGraph& graph, const char* passName) { (void)graph; (void)passName; }
    virtual void postPass(RenderGraph& graph, const char* passName) { (void)graph; (void)passName; }
    virtual void prePostProcess(RenderGraph& graph, RenderGraphBlackboard& board) { (void)graph; (void)board; }
    virtual void endFrame() {}

    // 设备销毁前的最后机会：放掉自己持有的 VMA 分配 / 管线 / 描述符池。
    // 扩展由 FirstApp 的 viewExtensions 持有，而那个成员比 vulkanDevice 活得久 ——
    // 不在设备还活着的时候放掉，VMA 的析构会撞上「Some allocations were not freed」。
    virtual void shutdown() {}

    // 小的先跑（与 UE 的 GetPriority 一致）。
    virtual int priority() const { return 0; }
};

// 一条「在某个 Pass 之前/之后插一段」的订阅。
struct Subscription
{
    std::string owner;          // 谁订阅的（扩展名或 "app"），用于 clearSubscriptions
    std::string passName;       // 锚点 Pass 名
    Anchor anchor = Anchor::After;
    int priority = 0;
    std::string description;
    std::function<void(RenderGraph&, RenderGraphBlackboard&)> callback;
};

class ExtensionRegistry
{
public:
    struct HookCounters
    {
        uint64_t setupView = 0;
        uint64_t beginFrame = 0;
        uint64_t prePass = 0;
        uint64_t postPass = 0;
        uint64_t prePostProcess = 0;
        uint64_t endFrame = 0;
        uint64_t subscriptionRuns = 0;
    };

    // ---- 扩展生命周期 ----
    void add(std::unique_ptr<IViewExtension> extension);
    void clear();
    // 先让每个扩展 shutdown()，再清空（顺序反了就等于没放）。
    void shutdown();
    std::size_t count() const { return extensions.size(); }
    IViewExtension* find(const std::string& name) const;
    std::string listReport() const;

    // ---- 6 个钩子 ----
    void setupView(ViewInfo& info);
    void beginFrame(RenderGraph& graph, RenderGraphBlackboard& board);
    void prePass(RenderGraph& graph, const char* passName);
    void postPass(RenderGraph& graph, const char* passName);
    void prePostProcess(RenderGraph& graph, RenderGraphBlackboard& board);
    void endFrame();

    // ---- 注册期插入（由 RenderPipeline::registerAll 驱动）----
    void beforePass(RenderGraph& graph, RenderGraphBlackboard& board, const char* passName);
    void afterPass(RenderGraph& graph, RenderGraphBlackboard& board, const char* passName);

    // ---- 订阅 ----
    bool subscribe(Subscription subscription);
    bool subscribePostProcess(const char* owner, Stage stage,
                              std::function<void(RenderGraph&, RenderGraphBlackboard&)> callback,
                              int priority = 0, const std::string& description = {});
    std::size_t clearSubscriptions(const char* owner);
    std::size_t subscriptionCount() const { return subscriptions.size(); }
    const std::vector<Subscription>& subscriptionsView() const { return subscriptions; }

    // ---- 开关与锚点 ----
    void setEnabled(bool value) { enabledFlag = value; }
    bool enabled() const { return enabledFlag; }
    void setPostProcessAnchor(const char* passName);
    const std::string& postProcessAnchor() const { return postProcessAnchorName; }

    const HookCounters& counters() const { return hookCounters; }
    void resetCounters();

    // 纯逻辑自检（不碰 Vulkan），用于 --viewext-selftest。
    bool selfTest(std::string& report);

private:
    void dispatchSubscriptions(RenderGraph& graph, RenderGraphBlackboard& board,
                               const char* passName, Anchor anchor);
    void sortExtensions();

    std::vector<std::unique_ptr<IViewExtension>> extensions;
    std::vector<Subscription> subscriptions;
    std::string postProcessAnchorName = "TAA";
    bool enabledFlag = true;
    bool postProcessFired = false;
    HookCounters hookCounters{};
};

} // namespace tiny::viewext
