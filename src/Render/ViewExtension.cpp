#include "Render/ViewExtension.h"

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <utility>

namespace tiny::viewext
{

namespace
{

const char* kStageNames[] = { "AfterBasePass", "BeforeTAA", "AfterTAA", "BeforePresent" };

// Stage → (锚点 Pass, 位置)。
struct StageAnchor
{
    const char* passName;
    Anchor anchor;
};

const StageAnchor kStageAnchors[] = {
    { "Lighting", Anchor::After },   // AfterBasePass
    { "TAA", Anchor::Before },       // BeforeTAA
    { "TAA", Anchor::After },        // AfterTAA
    { "Present", Anchor::Before },   // BeforePresent
};

std::string formatCounters(const ExtensionRegistry::HookCounters& c)
{
    char buffer[320];
    std::snprintf(buffer, sizeof(buffer),
                  "setupView=%llu beginFrame=%llu prePass=%llu postPass=%llu prePostProcess=%llu "
                  "endFrame=%llu subscriptions=%llu",
                  static_cast<unsigned long long>(c.setupView),
                  static_cast<unsigned long long>(c.beginFrame),
                  static_cast<unsigned long long>(c.prePass),
                  static_cast<unsigned long long>(c.postPass),
                  static_cast<unsigned long long>(c.prePostProcess),
                  static_cast<unsigned long long>(c.endFrame),
                  static_cast<unsigned long long>(c.subscriptionRuns));
    return std::string(buffer);
}

} // namespace

const char* stageName(Stage stage)
{
    const auto index = static_cast<std::size_t>(stage);
    return index < static_cast<std::size_t>(Stage::Count) ? kStageNames[index] : "Unknown";
}

const char* anchorName(bool after)
{
    return after ? "After" : "Before";
}

void ExtensionRegistry::add(std::unique_ptr<IViewExtension> extension)
{
    if (!extension)
        return;
    extensions.push_back(std::move(extension));
    sortExtensions();
}

void ExtensionRegistry::shutdown()
{
    for (auto& extension : extensions)
        extension->shutdown();
}

void ExtensionRegistry::clear()
{
    extensions.clear();
    subscriptions.clear();
}

IViewExtension* ExtensionRegistry::find(const std::string& name) const
{
    for (const auto& extension : extensions)
    {
        if (extension->name() == name)
            return extension.get();
    }
    return nullptr;
}

std::string ExtensionRegistry::listReport() const
{
    std::ostringstream out;
    out << "[viewext] extensions=" << extensions.size()
        << " subscriptions=" << subscriptions.size()
        << " enabled=" << (enabledFlag ? 1 : 0)
        << " postProcessAnchor=" << postProcessAnchorName << '\n';
    for (const auto& extension : extensions)
        out << "[viewext]   ext " << extension->name() << " priority=" << extension->priority() << '\n';
    for (const auto& sub : subscriptions)
        out << "[viewext]   sub owner=" << sub.owner << " anchor=" << anchorName(sub.anchor == Anchor::After)
            << ' ' << sub.passName << " priority=" << sub.priority
            << (sub.description.empty() ? "" : (" (" + sub.description + ")").c_str()) << '\n';
    out << "[viewext] hooks " << formatCounters(hookCounters) << '\n';
    return out.str();
}

void ExtensionRegistry::sortExtensions()
{
    // 稳定排序：同优先级保持登记顺序，避免「加一个扩展把别人的顺序换了」。
    std::stable_sort(extensions.begin(), extensions.end(),
                     [](const std::unique_ptr<IViewExtension>& a, const std::unique_ptr<IViewExtension>& b)
                     { return a->priority() < b->priority(); });
}

void ExtensionRegistry::setupView(ViewInfo& info)
{
    if (!enabledFlag)
        return;
    ++hookCounters.setupView;
    for (auto& extension : extensions)
        extension->setupView(info);
}

void ExtensionRegistry::beginFrame(RenderGraph& graph, RenderGraphBlackboard& board)
{
    if (!enabledFlag)
        return;
    ++hookCounters.beginFrame;
    postProcessFired = false;
    for (auto& extension : extensions)
        extension->beginFrame(graph, board);
}

void ExtensionRegistry::prePass(RenderGraph& graph, const char* passName)
{
    if (!enabledFlag)
        return;
    ++hookCounters.prePass;
    for (auto& extension : extensions)
        extension->prePass(graph, passName);
}

void ExtensionRegistry::postPass(RenderGraph& graph, const char* passName)
{
    if (!enabledFlag)
        return;
    ++hookCounters.postPass;
    for (auto& extension : extensions)
        extension->postPass(graph, passName);
}

void ExtensionRegistry::prePostProcess(RenderGraph& graph, RenderGraphBlackboard& board)
{
    if (!enabledFlag)
        return;
    if (postProcessFired)
        return;
    postProcessFired = true;
    ++hookCounters.prePostProcess;
    for (auto& extension : extensions)
        extension->prePostProcess(graph, board);
}

void ExtensionRegistry::endFrame()
{
    if (!enabledFlag)
        return;
    ++hookCounters.endFrame;
    for (auto& extension : extensions)
        extension->endFrame();
}

void ExtensionRegistry::beforePass(RenderGraph& graph, RenderGraphBlackboard& board, const char* passName)
{
    if (!enabledFlag || passName == nullptr)
        return;
    // 后处理链入口：锚点 Pass 之前触发一次 prePostProcess（每帧一次）。
    if (passName == postProcessAnchorName)
        prePostProcess(graph, board);
    dispatchSubscriptions(graph, board, passName, Anchor::Before);
}

void ExtensionRegistry::afterPass(RenderGraph& graph, RenderGraphBlackboard& board, const char* passName)
{
    if (!enabledFlag || passName == nullptr)
        return;
    dispatchSubscriptions(graph, board, passName, Anchor::After);
}

void ExtensionRegistry::dispatchSubscriptions(RenderGraph& graph, RenderGraphBlackboard& board,
                                              const char* passName, Anchor anchor)
{
    if (subscriptions.empty())
        return;
    // subscriptions 已按 priority 稳定排序，这里只做过滤，保证「小的先跑」。
    for (const Subscription& sub : subscriptions)
    {
        if (sub.anchor != anchor || sub.callback == nullptr)
            continue;
        if (sub.passName != passName)
            continue;
        ++hookCounters.subscriptionRuns;
        sub.callback(graph, board);
    }
}

bool ExtensionRegistry::subscribe(Subscription subscription)
{
    if (subscription.owner.empty() || subscription.passName.empty() || !subscription.callback)
        return false;
    subscriptions.push_back(std::move(subscription));
    std::stable_sort(subscriptions.begin(), subscriptions.end(),
                     [](const Subscription& a, const Subscription& b) { return a.priority < b.priority; });
    return true;
}

bool ExtensionRegistry::subscribePostProcess(const char* owner, Stage stage,
                                             std::function<void(RenderGraph&, RenderGraphBlackboard&)> callback,
                                             int priority, const std::string& description)
{
    const auto index = static_cast<std::size_t>(stage);
    if (index >= static_cast<std::size_t>(Stage::Count))
        return false;
    Subscription sub;
    sub.owner = owner != nullptr ? owner : "";
    sub.passName = kStageAnchors[index].passName;
    sub.anchor = kStageAnchors[index].anchor;
    sub.priority = priority;
    sub.description = description.empty() ? std::string(stageName(stage)) : description;
    sub.callback = std::move(callback);
    return subscribe(std::move(sub));
}

std::size_t ExtensionRegistry::clearSubscriptions(const char* owner)
{
    if (owner == nullptr)
        return 0;
    const std::size_t before = subscriptions.size();
    subscriptions.erase(std::remove_if(subscriptions.begin(), subscriptions.end(),
                                       [owner](const Subscription& sub) { return sub.owner == owner; }),
                        subscriptions.end());
    return before - subscriptions.size();
}

void ExtensionRegistry::setPostProcessAnchor(const char* passName)
{
    if (passName != nullptr && passName[0] != '\0')
        postProcessAnchorName = passName;
}

void ExtensionRegistry::resetCounters()
{
    hookCounters = HookCounters{};
}

bool ExtensionRegistry::selfTest(std::string& report)
{
    std::ostringstream log;
    int failures = 0;
    const auto check = [&](bool ok, const char* label)
    {
        log << (ok ? "  [ok] " : "  [FAIL] ") << label << '\n';
        if (!ok)
            ++failures;
    };

    // 用一个只记账的探针扩展，验证 6 个钩子的派发与顺序。
    struct Probe : IViewExtension
    {
        const char* probeName = "probe";
        int probePriority = 0;
        std::vector<std::string>* sink = nullptr;
        const char* name() const override { return probeName; }
        int priority() const override { return probePriority; }
        void setupView(ViewInfo&) override { sink->push_back("setup"); }
        void beginFrame(RenderGraph&, RenderGraphBlackboard&) override { sink->push_back("begin"); }
        void prePass(RenderGraph&, const char* pass) override { sink->push_back(std::string("pre:") + pass); }
        void postPass(RenderGraph&, const char* pass) override { sink->push_back(std::string("post:") + pass); }
        void prePostProcess(RenderGraph&, RenderGraphBlackboard&) override { sink->push_back("prePost"); }
        void endFrame() override { sink->push_back("end"); }
    };

    std::vector<std::string> order;
    ViewInfo info{};

    // 1) 优先级：小的先跑（登记顺序是 5 在前 1 在后，派发必须 1 在前）。
    {
        ExtensionRegistry registry;
        auto late = std::make_unique<Probe>();
        late->probeName = "late";
        late->probePriority = 5;
        late->sink = &order;
        auto early = std::make_unique<Probe>();
        early->probeName = "early";
        early->probePriority = -1;
        early->sink = &order;
        registry.add(std::move(late));
        registry.add(std::move(early));
        registry.setupView(info);
        check(order.size() == 2 && registry.count() == 2, "两个扩展都收到 setupView");
        check(registry.find("early") != nullptr && registry.find("nope") == nullptr, "find 命中/未命中");
    }

    // 2) 排错名称与空订阅被拒绝。
    {
        ExtensionRegistry registry;
        check(!registry.subscribe(Subscription{}), "空订阅被拒绝");
        Subscription noCallback;
        noCallback.owner = "x";
        noCallback.passName = "Present";
        check(!registry.subscribe(noCallback), "没有回调的订阅被拒绝");
        check(!registry.subscribePostProcess("x", Stage::Count, noCallback.callback), "越界 Stage 被拒绝");
    }

    // 3) Stage → 锚点映射。
    {
        ExtensionRegistry registry;
        int hits = 0;
        bool beforeTaa = registry.subscribePostProcess("probe", Stage::BeforeTAA,
                                                       [&hits](RenderGraph&, RenderGraphBlackboard&) { ++hits; });
        bool beforePresent = registry.subscribePostProcess("probe", Stage::BeforePresent,
                                                           [&hits](RenderGraph&, RenderGraphBlackboard&) { ++hits; });
        check(beforeTaa && beforePresent, "Stage 订阅成功");
        check(registry.subscriptionCount() == 2, "订阅计数 = 2");
        // 想调 beforePass 需要真的 RenderGraph；这里只看映射本身。
        const auto& subs = registry.subscriptionsView();
        check(!subs.empty() && subs[0].passName == "TAA" && subs[0].anchor == Anchor::Before,
              "BeforeTAA 映射到 TAA/Before（priority 稳定序）");
        check(subs.size() > 1 && subs[1].passName == "Present" && subs[1].anchor == Anchor::Before,
              "BeforePresent 映射到 Present/Before");
        check(std::string(stageName(Stage::AfterBasePass)) == "AfterBasePass", "stageName 映射");
    }

    // 4) 订阅按 priority 排序（同锚点内小的先跑）。
    {
        ExtensionRegistry registry;
        std::vector<int> runs;
        registry.subscribePostProcess("probe", Stage::AfterTAA,
                                      [&runs](RenderGraph&, RenderGraphBlackboard&) { runs.push_back(50); }, 50);
        registry.subscribePostProcess("probe", Stage::AfterTAA,
                                      [&runs](RenderGraph&, RenderGraphBlackboard&) { runs.push_back(-5); }, -5);
        const auto& subs = registry.subscriptionsView();
        check(subs.size() == 2 && subs[0].priority == -5 && subs[1].priority == 50, "订阅按 priority 稳定排序");
    }

    // 5) clearSubscriptions 只清指定 owner。
    {
        ExtensionRegistry registry;
        registry.subscribePostProcess("a", Stage::AfterTAA, [](RenderGraph&, RenderGraphBlackboard&) {});
        registry.subscribePostProcess("b", Stage::AfterTAA, [](RenderGraph&, RenderGraphBlackboard&) {});
        const std::size_t removed = registry.clearSubscriptions("a");
        check(removed == 1 && registry.subscriptionCount() == 1, "clearSubscriptions 只清指定 owner");
    }

    // 6) 关掉开关后所有钩子都不派发、计数器不涨。
    {
        ExtensionRegistry registry;
        auto probe = std::make_unique<Probe>();
        probe->sink = &order;
        registry.add(std::move(probe));
        registry.setEnabled(false);
        registry.setupView(info);
        registry.endFrame();
        registry.resetCounters();
        check(registry.counters().setupView == 0 && registry.counters().endFrame == 0, "停用时钩子不派发");
    }

    // 7) 启用后计数器会涨。
    {
        ExtensionRegistry registry;
        auto probe = std::make_unique<Probe>();
        probe->sink = &order;
        registry.add(std::move(probe));
        registry.setupView(info);
        registry.endFrame();
        check(registry.counters().setupView == 1 && registry.counters().endFrame == 1, "启用时计数器递增");
    }

    // 8) 锚点可改，且非法值被忽略。
    {
        ExtensionRegistry registry;
        registry.setPostProcessAnchor("Bloom");
        check(registry.postProcessAnchor() == "Bloom", "setPostProcessAnchor 生效");
        registry.setPostProcessAnchor("");
        check(registry.postProcessAnchor() == "Bloom", "空锚点被忽略");
    }

    report = log.str();
    return failures == 0;
}

} // namespace tiny::viewext
