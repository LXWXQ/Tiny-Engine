#include "src/Core/Application.h"
#include "src/Core/JobSystem.h"
#include "Core/CliCatalog.h"
#include "Core/CVar.h"
#include "Core/CVarConsole.h"
#include "Core/LegacyFlags.h"
#include "src/Core/Diagnostics.h"
#include "src/Core/StartupLog.h"
#include "src/Scene/EntityHandle.h"
#include "src/Scene/Trace.h"
#include "src/Scene/Model.h"
#include "src/Core/AssetPack.h"
#include "src/RHI/TextureBudget.h"
#include "src/RHI/PipelineStats.h"
#include "src/RHI/StatRegistry.h"
#include "src/Render/ViewExtension.h"
#include "src/RHI/RenderGraphAlias.h"
#include "src/Render/Meshlet.h"
#include "src/Render/MeshletAsset.h"
#include "src/Render/VisibilityBuffer.h"
#include "src/Render/MeshDrawCommandList.h"
#include "src/Render/MeshletCullPass.h"
#include "src/Render/MeshletRenderPath.h"
#include "src/Editor/SceneSerializer.h"
#include "src/Terrain/TerrainSculptDelta.h"
#include "src/Scene/SimulationClock.h"
#include "src/Scene/RenderInterpolation.h"
#include "src/Scene/CharacterCollision.h"
#include "src/Scene/CharacterSimulation.h"
#include "src/Scene/ViewModel.h"
#include "src/Scene/SkyCamera.h"
#include "src/Scene/SimulationReplay.h"
#include "src/Scene/FeatureComponents.h"
#include "src/Audio/AudioMixer.h"
#include "src/Audio/AudioDevice.h"
#include "src/Audio/AudioSpatial.h"
#include "src/Audio/AudioClip.h"
#include <iostream>
#include <stdexcept>
#include <cstdlib>
#include <string>
#include <sstream>
#include <chrono>
#include <memory>
#include <thread>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <vector>
#include <filesystem>

// ---------------------------------------------------------------------------
// 命令行参数
//   （无）                        正常跑窗口，关闭窗口退出
//   --selftest [N]                跑 N 帧（默认 600）后退出，用于验证层回归
//   --no-bloom                    自检时关掉 Bloom
//   --no-ssao                     自检时关掉 SSAO
//   --no-taa                      自检时关掉 TAA（Pass 仍运行，只输出当前帧）
//   --cross-queue-test            启用 TD-02 跨队列验收探针（需配合 --selftest）
//   --resize-test                 自检中连续缩放窗口并切换动态分辨率
//   --material-stress             自检中每帧分配/延迟归还材质槽位（TD-04）
//   --subresource-test            启用 TD-05 多 mip/layer 正向探针
//   --subresource-error-test      期望 RenderGraph 拒绝 mip0 写、mip1 读
//   --compute-test                启用 D-5 compute probe 独立回归（默认关闭）
//   --config-test                 EngineConfig 版本迁移 / 损坏配置保护自检
//   --diagnostics-test [path]     诊断管线自检（合成消息 -> 计数 + JSONL 落盘）
//   --device-fault-test           VK_EXT_device_fault 自检（健康设备上查询应成功）
//   --screenshot <path>           目标帧截图写 PNG（+ --screenshot-frame <n>）
//   --capture-frame <n>           RenderDoc 在第 n 帧抓帧（需注入 RenderDoc）
//   --render-scale <0.25..1.0>    动态分辨率初始倍率（需配合 --selftest）
//   --editor                      以场景编辑器模式启动（默认关闭，行为与运行时一致）
//   --screenshot-viewport         截图拍编辑器离屏视口（纯 3D，不含 UI）；需配合 --editor
//   --empty-scene                 不加载 Sponza / 天空盒，只留相机（编辑器调试单物体时用）
//   --terrain-test                启动时创建持久地形，用于地形 G-Buffer/截图回归
//   --hidden                      不显示窗口（自检/截图/回归这类无人值守运行默认开启）
//   --minimized                   启动后最小化窗口（最小化会跳过渲染，只适合看日志）
//   --visible                     强制显示窗口，覆盖 --hidden 的默认行为
//
// 本文件被编译两次，产出两个可执行文件（见 CMakeLists.txt）：
//   TinyEngine.exe   运行时模式
//   TinyEditor.exe 编辑器模式（TINY_DEFAULT_EDITOR=1，等价于 --editor）
//
//   ---- P0：调试 / 剖析能力（随用随开，默认关闭）----
//   --build-info                  打印本二进制编译进的 & 本次开启的调试能力后退出
//   --gpu-timing                  每 pass GPU 计时，退出时写 gpu_timing.csv
//   --stats-pipelines             退出时打印管线统计：数量、建管线耗时、状态去重
//   --stats-scratch               退出时打印每帧暂存区的分配次数、字节数、扩容与刷新
//   --alias-report                退出时打印渲染图资源别名候选对与预估可省显存（只读报告）
//   --parallel-prepare            Pass 的准备阶段交给作业系统并行（TM-10）
//   --stats-rendergraph           退出时打印 Pass 准备 / 录制各自的每帧耗时（TM-10）
//   --light-stress N              铺 N 盏点光源做压力场（N=0 表示不加灯）
//   --clustered-lighting          片元按所在簇取灯，而不是遍历全部点光源（TM-13）
//   --stats-clusters              退出时打印聚簇构建统计：使用簇数 / 最大簇 / 丢弃数
//   --clustered-gpu-build         建簇改在 GPU 上跑一次 dispatch（TM-13 第二步）
//   --gpu-timing-csv <path>       指定 CSV 路径（隐含 --gpu-timing）
//   --validation-features <list>  启用验证层增强：bp(=best practices) / sync(=同步校验)，逗号分隔或 all
//   --validation-jsonl <path>     把验证层消息写成 JSONL（默认不落盘，也不写 stderr）
//
// 为什么需要自检开关：
//   "关掉某个 Pass"是最容易漏验证层错误的分支 —— 中间目标整帧没人写
//   （布局一直停在 UNDEFINED），后面的 Pass 却仍然声明要采样它。
//   而 ImGui 的复选框没法在无人值守的验证流程里点，所以把开关做成
//   命令行参数，让这些分支也能进"验证层 0 字节"的回归检查。
//
// 这两个开关走的是和 UI 复选框完全相同的代码路径（EngineSettings）。
//
// 调试能力的开关模型（见 docs/60-debug-profiling/zero-overhead.md）：
//   是否"编译进来"由 CMake option -> TINY_ENABLE_* 宏决定；
//   是否"本次开启"由上面的 flag 决定。关闭时不分配、不插命令、不落盘。
// ---------------------------------------------------------------------------
// UX-02（B1）：帮助入口。参数表是数据，不写在注释里 —— 注释会烂掉，表格能被 grep 和测试引用。
// 新增参数时必须同时在 kUsageLines 里加一行，tools/Validate.ps1 的 b1-help 用例会核对总数。

void printUsage(const char* exeName)
{
    // 表本身在 Core/CliCatalog.cpp —— 编辑器面板与这里共用同一份，
    // 避免"加了参数忘了写帮助"和"文档/代码各写一遍"两件事。
    tiny::cli::printCatalog(stdout, exeName);
}

int main(int argc, char** argv)
{
    // stdout 关闭缓冲：日志重定向到文件时也能实时看到加载进度，
    // 而不是等到崩溃/退出才一次性落盘（排查卡死时非常有用）。
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    system("chcp 65001 > nul");
#endif

    bool selfTest = false;
    bool noBloom = false;
    bool forceBloom = false;   // --bloom：强制打开（默认跟随场景里的 Bloom 组件）
    bool noTAA = false;
    bool noSSAO = false;
    bool noWater = false;
    bool noSSR = false;
    float gpuSceneMinPixels = 0.0f;
    uint32_t gpuSceneExternal = 0u;
    bool noHiZ = false;
    bool noShadows = false;
    // P4-6：虚拟阴影图。默认关（CSM 仍是默认路径），--vsm 开、--no-vsm 显式关，
    // 后者是验收之后的回退开关。
    bool vsmEnabled = true;
    bool noShadowBatch = false;
    bool noTerrainBatch = false;
    // P4 验收②：只关 CSM 级联绘制，用来量「VSM 替代 CSM 后」的阴影 Pass 时间。
    bool noCsm = false;
    // F2-a：流送世界。radius 默认 3（7x7=49 个 chunk 实体，低于地形 GPU 选择的 64 个 slot 上限）。
    bool streamingWorld = false;
    int32_t streamingRadius = 3;
    bool streamingFly = false;
    float streamingFlySpeed = 12.0f;
    // F2-c: origin rebase. Threshold is in world units.
    bool originRebase = true;
    float originThreshold = 0.0f;
    float streamingFlyRadius = 0.0f;
    float streamingBudgetMs = 0.0f;
    bool jobTest = false;
    bool handleTest = false;
    bool traceTest = false;
    bool gltfNodeTest = false;
    bool packTest = false;
    bool materialJsonTest = false;
    bool terrainSculptTest = false;
    bool textureBudgetTest = false;
    bool tickTest = false;
    bool renderInterpTest = false;
    bool characterCollisionTest = false;
    bool replayTest = false;
    bool viewModelTest = false;
    bool sky3dTest = false;
    bool particleBench = false;
bool audioTest = false;
bool audioPlay = false;
bool audioSpatialTest = false;
    int textureBudgetMB = -1;   // < 0 表示命令行没给，保持不限制
    std::string packBuildDir;
    std::string packBuildOut;
    bool crossQueueTest = false;
    bool resizeTest = false;
    bool materialStress = false;
    bool subresourceTest = false;
    bool subresourceErrorTest = false;
    bool computeTest = false;
    bool configTest = false;
    bool deviceFaultTest = false;
    bool diagTest = false;
    bool windowHiddenFlag = false;
    bool windowMinimizedFlag = false;
    bool windowVisibleFlag = false;
    // TinyEditor.exe 用 TINY_DEFAULT_EDITOR=1 编译，于是"打开就是编辑器"；
    // TinyEngine.exe 不带这个宏，行为与引入编辑器之前完全一致。
    // 两个 exe 共用同一份 main.cpp，差异只在这一个宏上。
#ifdef TINY_DEFAULT_EDITOR
    bool editorMode = true;
#else
    bool editorMode = false;
#endif
    std::string diagTestPath;
    float renderScale = 1.0f;
    int  selfTestFrames = 600;

    diag::Options diagOptions;
    // UX-02（B1）：未知参数不再静默忽略。--selftest 的帧数是唯一一个"值不跟 ++i 走"的
    // 分支，所以用一个一次性标志把它放过去，别的多余 token 一律记进 unknownArgs。
    std::vector<std::string> unknownArgs;
    bool selfTestFramesPending = false;
    bool meshletSelfTest = false;
    bool drawCommandListSelfTest = false;
    bool meshletCull = false;
    bool meshletCullSelfTest = false;
    bool visibilityBufferSelfTest = false;
    std::string meshletAssetPath;
    bool meshletRenderSelfTest = false;
    std::string meshletRenderAssetPath;
    bool meshletRender = false;
    float cameraPanPixels = 0.0f;   // 决策 142：--camera-pan，每帧 N 个屏幕像素的匀速摇镜
    // P6 成本模型探针：每条 meshlet 命令的 instanceCount（默认 1；>1 时画面重复，只用于计时）。
    // 决策 111 探针：默认走全索引单命令臂，--meshlet-per-cluster 切回 P6-3 的逐簇命令做对照。
    // 决策 130：per-cluster / full-index / replace / lodBase / cheapFrag / lodDebug / instances
    // 七个开关全部迁到 CVar（`--set r.meshlet.*`），下面的专用参数退化成一句赋值。
    // 决策 116：替换绘制 —— 场景里与 meshlet 资产同名的模型退出合并批次，改由 meshlet 画。
    // 决策 121 探针：打印 LOD 选择器的输入分布（每 30 帧一次）。
    // 决策 121：LOD 0 对应的屏幕半径（像素），用来扫阈值标定。
    // 决策 129：CVar 表要在解析之前登记，--set 才能当场校验。
    FirstApp::registerEngineCVars();
    // 决策 130 复核：旧专用参数只是往注册表写值 —— 坏值（类型 / 范围）必须当场报错退出，
    // 不能把错误串丢掉静默退回缺省值，否则「--meshlet-instances 0」会悄悄按 1 跑完基准。
    const auto setLegacyCVar = [](const char* name, const std::string& value) {
        std::string error;
        if (tiny::cvar::Registry::instance().set(name, value, error))
        {
            return true;
        }
        std::fprintf(stderr, "[cvar] %s\n", error.c_str());
        return false;
    };
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        // P4-2：放进下面那条大 else-if 链会撞 MSVC 的块嵌套上限（C1061），
        // 所以这个只在启动阶段用一次的开关单独早退。
        if (arg == "--dump-vsm-resources")
        {
            diagOptions.dumpVsmResources = true;
            continue;
        }
        // 决策 142：判据机位（每帧绕 Y 轴摇 N 个屏幕像素）。同样走早退块 ——
        // else-if 语义上等于嵌套一层，那条链再加分支就是 C1061。
        if (arg == "--camera-pan" && i + 1 < argc)
        {
            cameraPanPixels = static_cast<float>(std::atof(argv[++i]));
            continue;
        }
        // P4-6：同样走早退块 —— 那条 else-if 链再加两个分支就又是 C1061。
        if (arg == "--vsm")
        {
            vsmEnabled = true;
            diagOptions.vsm = true;
            continue;
        }
        if (arg == "--no-vsm")
        {
            vsmEnabled = false;
            diagOptions.vsm = false;
            continue;
        }
        // P8-1 第二步（决策 145）：旧 --no-xxx 参数统一走别名表 —— 命中就往注册表写值。
        // 表在 src/Core/LegacyFlags.cpp，新增旧参数只需加一行，不必再往下面那条
        // else-if 长链里塞分支（那条链已经顶到 MSVC 的 C1061 块嵌套上限）。
        {
            bool matched = false;
            std::string aliasError;
            if (!tiny::legacy::apply(arg, tiny::cvar::Registry::instance(), matched, aliasError))
            {
                std::fprintf(stderr, "[cvar] %s\n", aliasError.c_str());
                return 2;
            }
            if (matched)
            {
                continue;
            }
        }
        // P8-3：视图扩展点。--viewext-list 退出时打印扩展与钩子计数；--viewext-selftest 纯逻辑自检。
if (arg == "--viewext-trace")
{
    diagOptions.viewExtensionTrace = true;
    continue;
}
if (arg == "--viewext-list")
{
    diagOptions.viewExtensionList = true;
    continue;
}
if (arg == "--viewext-selftest")
{
    tiny::viewext::ExtensionRegistry registry;
    std::string report;
    const bool ok = registry.selfTest(report);
    std::fputs(report.c_str(), stdout);
    std::printf("[viewext] %s | checks=8\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

// P8-2：统计注册表。--stats-registry 打开「退出时导出整表」，面板走 r.ui.statPanel；
        // 自检是纯逻辑（不碰 Vulkan），可以在这里直接跑完退出。
        if (arg == "--stats-registry")
        {
            diagOptions.statsRegistry = true;
            continue;
        }
        if (arg == "--stats-registry-selftest")
        {
            std::string report;
            const bool ok = tiny::stats::Registry::instance().selfTest(report);
            std::fputs(report.c_str(), ok ? stdout : stderr);
            return ok ? 0 : 1;
        }
        // P4-6b：--scene 同样走早退块 —— 那条 else-if 链再加分支就是 C1061。
        if (arg == "--scene" && i + 1 < argc)
        {
            diagOptions.scenePath = argv[++i];
            continue;
        }
        // --no-csm：只用于计时实验。P4-4e 起 CSM 默认就不画了，这条留下来是为了
        // 「VSM 打开 + 单独量 CSM 那部分」的对照。
        if (arg == "--no-csm")
        {
            noCsm = true;
            continue;
        }
        if (arg == "--help" || arg == "-h")
        {
            printUsage(argv[0]);
            return EXIT_SUCCESS;
        }
        if (arg == "--list-options")
        {
            printUsage(argv[0]);
            return EXIT_SUCCESS;
        }
        if (selfTestFramesPending && !arg.empty() &&
            std::isdigit(static_cast<unsigned char>(arg[0])) != 0)
        {
            selfTestFramesPending = false;
            continue;
        }
        // P6-3 运行时：--meshlet-asset <clusters.idx> 只装载并打印统计，用于验证装载器；
        // 真接线由 GeometrySystem 读同一个开关（第三波）。
        if (arg == "--meshlet-asset" && i + 1 < argc)
        {
            meshletAssetPath = argv[++i];
            continue;
        }
        // P6-2：同样走早退块 —— 那条 else-if 链再加分支就是 C1061。
        if (arg == "--meshlet-selftest")
        {
            meshletSelfTest = true;
            continue;
        }
    // P6-3：簇剔除走早退块，运行时开关与 CPU 自检各一个。
    if (arg == "--meshlet-cull")
    {
        meshletCull = true;
        continue;
    }
    if (arg == "--meshlet-cull-selftest")
    {
        meshletCullSelfTest = true;
        continue;
    }
    // P6-5：同样是链前早退块（else-if 链已经顶到 MSVC 的 C1061 上限）。
    if (arg == "--visibility-buffer-selftest")
    {
        visibilityBufferSelfTest = true;
        continue;
    }
    // P6-3 装配：自检与资产路径都走早退块（else-if 链已顶到 C1061）。
    if (arg == "--meshlet-render-selftest")
    {
        meshletRenderSelfTest = true;
        continue;
    }
    if (arg == "--meshlet-render-asset" && i + 1 < argc)
    {
        meshletRenderAssetPath = argv[++i];
        continue;
    }
    // P6-3 装配：运行时打开整批簇路径并给 clusters.idx 路径（链前早退块）。
    if (arg == "--meshlet-render" && i + 1 < argc)
    {
        meshletRender = true;
        meshletRenderAssetPath = argv[++i];
        continue;
    }
    // 决策 111 探针：--meshlet-per-cluster 切回逐簇间接命令（对照臂）；
    // 缺省是决策 112 的紧凑索引单命令，--meshlet-full-index 是决策 111 的全索引单命令臂。
    if (arg == "--meshlet-per-cluster")
    {
        if (!setLegacyCVar("r.meshlet.perCluster", "true")) { return 2; }
        continue;
    }
    if (arg == "--meshlet-full-index")
    {
        if (!setLegacyCVar("r.meshlet.fullIndex", "true")) { return 2; }
        continue;
    }
    if (arg == "--meshlet-replace")   // 决策 116：meshlet 替换绘制
    {
        if (!setLegacyCVar("r.meshlet.replace", "true")) { return 2; }
        continue;
    }
    // P6 成本模型探针：同簇数下把每簇的 instanceCount 乘 N（--meshlet-instances N）。
    if (arg == "--meshlet-lod-base" && i + 1 < argc)   // 决策 121：LOD 0 的屏幕半径
    {
        std::string cvarValue = argv[++i];
        if (!setLegacyCVar("r.meshlet.lodBase", cvarValue)) { return 2; }
        continue;
    }
    if (arg == "--meshlet-cheap-frag")   // 决策 127：几何耗时归因（片元只写常量）
    {
        if (!setLegacyCVar("r.meshlet.cheapFrag", "true")) { return 2; }
        continue;
    }
    if (arg == "--meshlet-lod-debug")   // 决策 121：LOD 选择器输入分布
    {
        if (!setLegacyCVar("r.meshlet.lodDebug", "true")) { return 2; }
        continue;
    }
    // 决策 129：通用 CVar 入口。列表与自检都是早退块（不进窗口/设备）。
    if (arg == "--cvar-list")
    {
        FirstApp::registerEngineCVars();
        const auto& registry = tiny::cvar::Registry::instance();
        std::printf("[cvar] %zu 项\n", registry.entries().size());
        for (const tiny::cvar::Entry* entry : registry.sortedEntries())
        {
            std::string value;
            switch (entry->type)
            {
            case tiny::cvar::Type::Bool:
                value = entry->boolValue ? "true" : "false";
                break;
            case tiny::cvar::Type::Int:
                value = std::to_string(entry->intValue);
                break;
            case tiny::cvar::Type::Float:
                value = std::to_string(entry->floatValue);
                break;
            case tiny::cvar::Type::String:
                value = entry->stringValue;
                break;
            }
            std::printf("[cvar] %-24s %-7s = %-12s %s\n", entry->name.c_str(),
                        tiny::cvar::Registry::typeName(entry->type), value.c_str(), entry->help.c_str());
        }
        return 0;
    }
    if (arg == "--cvar-selftest")
    {
        std::string report;
        const bool ok = tiny::cvar::Registry::selfTest(report);
        std::fputs(report.c_str(), ok ? stdout : stderr);
        // P8-1 第二步（决策 145）：旧开关别名表也要自检 —— 目标 CVar 必须已注册为 Bool，
        // 且「写进去」必须真的改变读回值（同目标 CVar 的两条相反表项各用一份临时注册表）。
        std::string aliasReport;
        const bool aliasOk = tiny::legacy::selfTest(aliasReport);
        std::fputs(aliasReport.c_str(), aliasOk ? stdout : stderr);
        return (ok && aliasOk) ? 0 : 1;
    }
    if (arg == "--set" && i + 1 < argc)
    {
        // 解析阶段就校验（类型 / 范围 / 未知名），值先落进注册表：坏参数在开窗口、起线程之前
        // 就返回 2，不会带着半套配置跑基准。
        const std::string assignment = argv[++i];
        std::string cvarError;
        if (!tiny::cvar::Registry::instance().setFromAssignment(assignment, cvarError))
        {
            std::fprintf(stderr, "[cvar] %s\n", cvarError.c_str());
            return 2;
        }
        continue;
    }
    // 决策 151：控制台命令源 + ini 持久化。四条都是早退块 —— 那条 else-if 链已经顶到 C1061。
    // 引擎的 CVar 在参数循环之前就注册好（:227），所以 --set 与这些命令看到的是同一份注册表。
    if (arg == "--cvar-load" && i + 1 < argc)
    {
        const std::string path = argv[++i];
        std::string loadReport;
        const bool loaded = tiny::cvar::Console::instance().loadIni(path, loadReport);
        std::fprintf(loaded ? stdout : stderr, "[cvar] %s\n", loadReport.c_str());
        if (!loaded) { return 2; }
        continue;
    }
    if (arg == "--cvar-save" && i + 1 < argc)
    {
        std::string savePath = argv[++i];
        bool saveAll = false;
        if (savePath == "all")
        {
            savePath = tiny::cvar::Console::defaultIniPath();
            saveAll = true;
        }
        else if (i + 1 < argc && std::string(argv[i + 1]) == "all")
        {
            ++i;
            saveAll = true;
        }
        std::string saveError;
        if (!tiny::cvar::Console::instance().saveIni(savePath, saveAll, saveError))
        {
            std::fprintf(stderr, "[cvar] %s\n", saveError.c_str());
            return 2;
        }
        std::fprintf(stdout, "[cvar] 已写 %s（%s）\n", savePath.c_str(), saveAll ? "含默认值" : "只写改动项");
        continue;
    }
    if (arg == "--cvar-console-selftest")
    {
        std::string consoleReport;
        const bool consoleOk = tiny::cvar::Console::selfTest(consoleReport);
        std::fprintf(consoleOk ? stdout : stderr, "%s\n", consoleReport.c_str());
        return consoleOk ? 0 : 1;
    }
    if (arg == "--exec" && i + 1 < argc)
    {
        const tiny::cvar::ConsoleResult execResult = tiny::cvar::Console::instance().execute(argv[++i]);
        if (!execResult.output.empty())
        {
            std::fprintf(execResult.success ? stdout : stderr, "%s\n", execResult.output.c_str());
        }
        if (!execResult.success) { return 2; }
        continue;
    }
    if (arg == "--exec-file" && i + 1 < argc)
    {
        const tiny::cvar::ConsoleResult scriptResult = tiny::cvar::Console::instance().executeScript(argv[++i]);
        if (!scriptResult.output.empty())
        {
            std::fprintf(scriptResult.success ? stdout : stderr, "%s\n", scriptResult.output.c_str());
        }
        if (!scriptResult.success) { return 2; }
        continue;
    }
    if (arg == "--meshlet-instances" && i + 1 < argc)
    {
        std::string cvarValue = argv[++i];
        if (!setLegacyCVar("r.meshlet.instances", cvarValue)) { return 2; }
        continue;
    }
    // P3：命令表自检走早退块；那条 else-if 链再加分支就是 C1061。
    if (arg == "--draw-command-list-selftest")
    {
        drawCommandListSelfTest = true;
        continue;
    }
        if (arg == "--selftest")
        {
            selfTest = true;
            selfTestFramesPending = true;
            if (i + 1 < argc)
            {
                try { selfTestFrames = std::stoi(argv[i + 1]); }
                catch (...) { /* 参数不是数字就沿用默认帧数 */ }
            }
        }
        else if (arg == "--no-bloom") noBloom = true;
        else if (arg == "--bloom") forceBloom = true;
        else if (arg == "--print-formats") diagOptions.printFormats = true;
        else if (arg == "--print-assets") diagOptions.printAssets = true;
        else if (arg == "--hot-reload") diagOptions.hotReload = true;
        else if (arg == "--print-events") diagOptions.printEvents = true;
        else if (arg == "--probe-transient") diagOptions.probeTransient = true;
        else if (arg == "--auto-exposure") diagOptions.autoExposure = true;
        else if (arg == "--no-ssao")  noSSAO = true;
        else if (arg == "--no-taa")   noTAA = true;
        else if (arg == "--taa-matrix-reprojection") diagOptions.taaMatrixReprojection = true;
        else if (arg == "--velocity-probe") diagOptions.velocityProbe = true;
        else if (arg == "--taa-classic-kernel") diagOptions.taaClassicKernel = true;
    else if (arg == "--motion-blur-matrix") diagOptions.motionBlurMatrix = true;
        else if (arg == "--no-water") noWater = true;
        else if (arg == "--no-ssr")   noSSR = true;
        else if (arg == "--no-hiz") noHiZ = true;
        else if (arg == "--no-shadows") noShadows = true;
        else if (arg == "--no-shadow-batch") noShadowBatch = true;
        else if (arg == "--no-terrain-batch") noTerrainBatch = true;
        else if (arg == "--gpu-scene-min-px" && i + 1 < argc)
        {
            try { gpuSceneMinPixels = std::stof(argv[i + 1]); }
            catch (...) { /* 参数不是数字就忽略 */ }
            ++i;
        }
        else if (arg == "--gpu-scene-external" && i + 1 < argc)
        {
            try { gpuSceneExternal = static_cast<uint32_t>(std::stoul(argv[i + 1])); }
            catch (...) { /* 参数不是数字就忽略 */ }
            ++i;
        }
        else if (arg == "--streaming-world")
        {
            streamingWorld = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { streamingRadius = std::stoi(argv[i + 1]); }
                catch (...) { /* 参数不是数字就忽略 */ }
                ++i;
            }
            // 世界必须在 FirstApp 构造里创建（Scene 已就绪），所以同时写进 Options。
            diagOptions.streamingWorld = true;
            diagOptions.streamingRadius = streamingRadius;
        }
        else if (arg == "--voxel-world")
        {
            diagOptions.voxelWorld = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { diagOptions.voxelRadius = std::stoi(argv[i + 1]); }
                catch (...) { /* 参数不是数字就忽略 */ }
                ++i;
            }
        }
        else if (arg == "--voxel-glass-demo")
        {
            diagOptions.voxelGlassDemo = true;
        }
        else if (arg == "--particle-demo")
        {
            diagOptions.particleDemo = true;
        }
        else if (arg == "--cloud-demo")
        {
            diagOptions.cloudDemo = true;
        }
        else if (arg == "--sun-demo")
        {
            diagOptions.sunDemo = true;
        }
        else if (arg == "--vegetation-demo")
        {
            diagOptions.vegetationDemo = true;
        }
        else if (arg == "--fog-demo")
        {
            diagOptions.fogDemo = true;
        }
        else if (arg == "--streaming-fly")
        {
            streamingFly = true;
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { streamingFlySpeed = std::stof(argv[i + 1]); }
                catch (...) { /* 参数不是数字就忽略 */ }
                ++i;
            }
            diagOptions.streamingFly = true;
            diagOptions.streamingFlySpeed = streamingFlySpeed;
        }
        else if (arg == "--no-origin-rebase")
        {
            originRebase = false;
        }
        else if (arg == "--origin-threshold")
        {
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { originThreshold = std::stof(argv[i + 1]); }
                catch (...) { }
                ++i;
            }
        }
        else if (arg == "--streaming-fly-radius")
        {
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { streamingFlyRadius = std::stof(argv[i + 1]); }
                catch (...) { }
                ++i;
            }
        }        else if (arg == "--streaming-budget")
        {
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { streamingBudgetMs = std::stof(argv[i + 1]); }
                catch (...) { }
                ++i;
            }
        }
        else if (arg == "--jobtest")  jobTest = true;
        else if (arg == "--handle-test") handleTest = true;
        else if (arg == "--trace-test") traceTest = true;
    else if (arg == "--gltf-node-test") gltfNodeTest = true;
        else if (arg == "--pack-test") packTest = true;
        else if (arg == "--material-json-test") materialJsonTest = true;
        else if (arg == "--terrain-sculpt-test") terrainSculptTest = true;
        else if (arg == "--texture-budget-test") textureBudgetTest = true;
        else if (arg == "--tick-test") tickTest = true;
        else if (arg == "--render-interp-test") renderInterpTest = true;
        else if (arg == "--character-collision-test") characterCollisionTest = true;
        else if (arg == "--replay-test") replayTest = true;
    else if (arg == "--viewmodel-test") viewModelTest = true;
    else if (arg == "--sky3d-test") sky3dTest = true;
        else if (arg == "--particle-bench") particleBench = true;
    else if (arg == "--audio-test") audioTest = true;
    else if (arg == "--audio-play") audioPlay = true;
    else if (arg == "--audio-spatial-test") audioSpatialTest = true;
        else if (arg == "--texture-budget")
        {
            if (i + 1 < argc && argv[i + 1][0] != '-')
            {
                try { textureBudgetMB = std::stoi(argv[i + 1]); }
                catch (...) { }
                ++i;
            }
        }
        else if (arg == "--pack-build")
        {
            if (i + 2 < argc)
            {
                packBuildDir = argv[i + 1];
                packBuildOut = argv[i + 2];
                i += 2;
            }
        }
        else if (arg == "--cross-queue-test") crossQueueTest = true;
        else if (arg == "--resize-test") resizeTest = true;
        else if (arg == "--material-stress") materialStress = true;
        else if (arg == "--subresource-test") subresourceTest = true;
        else if (arg == "--subresource-error-test") subresourceErrorTest = true;
        else if (arg == "--compute-test") computeTest = true;
        else if (arg == "--config-test") configTest = true;
        else if (arg == "--device-fault-test") deviceFaultTest = true;
        else if (arg == "--diagnostics-test")
        {
            diagTest = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') diagTestPath = argv[++i];
        }
        else if (arg == "--render-scale" && i + 1 < argc)
        {
            try { renderScale = std::stof(argv[++i]); }
            catch (...) { /* keep default */ }
        }
        else if (arg == "--editor") editorMode = true;
        else if (arg == "--screenshot-viewport") diagOptions.screenshotViewport = true;
        else if (arg == "--update-profile") diagOptions.updateProfile = true;
        else if (arg == "--stats-pipelines") diagOptions.statsPipelines = true;
        else if (arg == "--stats-scratch") diagOptions.statsScratch = true;
        else if (arg == "--alias-report") diagOptions.aliasReport = true;
        else if (arg == "--parallel-prepare") diagOptions.parallelPrepare = true;
        else if (arg == "--stats-rendergraph") diagOptions.statsRenderGraph = true;
        else if (arg == "--stats-frame") diagOptions.statsFrame = true;
        else if (arg == "--stats-shadow-timing") diagOptions.statsShadowTiming = true;
        else if (arg == "--page-alloc-selftest") diagOptions.pageAllocSelftest = true;
        else if (arg == "--no-pipeline-cache") diagOptions.noPipelineCache = true;
        else if (arg == "--rt-pool") diagOptions.renderTargetPool = true;
        else if (arg == "--stats-queue") diagOptions.statsQueue = true;
else if (arg == "--no-gpu-scene-persist") diagOptions.noGpuScenePersist = true;
        else if (arg == "--gpu-scene-persist") diagOptions.gpuScenePersist = true;
else if (arg == "--cube-field")
{
uint32_t value = 0u;
try { value = static_cast<uint32_t>(std::stoul(argv[++i])); }
catch (...) { value = 0u; }
diagOptions.cubeField = value;
}
        else if (arg == "--rebuild-structure") diagOptions.rebuildStructure = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--cube-field-motion") diagOptions.cubeFieldMotion = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--no-instance-cull") diagOptions.noInstanceCull = true;
                else if (arg == "--serialize-frames") diagOptions.serializeFrames = true;
        else if (arg == "--no-serialize-frames") diagOptions.noSerializeFrames = true;
        else if (arg == "--clustered-lighting") diagOptions.clusteredLighting = true;
        else if (arg == "--stats-clusters") diagOptions.statsClusters = true;
        else if (arg == "--clustered-gpu-build") diagOptions.clusteredGpuBuild = true;
        else if (arg == "--fireflies" && i + 1 < argc)
        {
            try
            {
                const int value = std::stoi(argv[++i]);
                diagOptions.fireflies = static_cast<uint32_t>(std::min(std::max(value, 0), 256));
            }
            catch (...)
            {
            }
        }
        else if (arg == "--fireflies-radius" && i + 1 < argc)
        {
            try
            {
                const float radius = std::stof(argv[++i]);
                diagOptions.firefliesRadius = std::min(std::max(radius, 1.0f), 500.0f);
            }
            catch (...)
            {
            }
        }
        else if (arg == "--light-stress-radius" && i + 1 < argc)
        {
            try
            {
                const float radius = std::stof(argv[++i]);
                diagOptions.lightStressRadius = std::min(std::max(radius, 1.0f), 5000.0f);
            }
            catch (...)
            {
            }
        }
        else if (arg == "--light-stress" && i + 1 < argc)
        {
            try { diagOptions.lightStress = static_cast<uint32_t>(std::max(0, std::stoi(argv[++i]))); }
            catch (...) { /* keep default */ }
        }
        else if (arg == "--camera" && i + 1 < argc)
        {
            float px = 0.0f, py = 0.0f, pz = 0.0f, pitch = 0.0f, yaw = 0.0f;
            if (std::sscanf(argv[++i], "%f,%f,%f,%f,%f", &px, &py, &pz, &pitch, &yaw) == 5)
            {
                diagOptions.hasCameraOverride = true;
                diagOptions.cameraPosition[0] = px;
                diagOptions.cameraPosition[1] = py;
                diagOptions.cameraPosition[2] = pz;
                diagOptions.cameraPitch = pitch;
                diagOptions.cameraYaw = yaw;
            }
        }
        else if (arg == "--empty-scene") diagOptions.emptyScene = true;
        else if (arg == "--runtime-mode") diagOptions.runtimeMode = true;
        else if (arg == "--terrain-test") diagOptions.terrainTest = true;
        else if (arg == "--hidden") windowHiddenFlag = true;
        else if (arg == "--minimized") windowMinimizedFlag = true;
        else if (arg == "--visible") windowVisibleFlag = true;
        else if (arg == "--build-info") diagOptions.printBuildInfo = true;
        else if (arg == "--gpu-timing") diagOptions.gpuTiming = true;
        else if (arg == "--gpu-timing-csv" && i + 1 < argc)
        {
            diagOptions.gpuTimingCsvPath = argv[++i];
            diagOptions.gpuTiming = true;
        }
        else if (arg == "--screenshot" && i + 1 < argc)
        {
            diagOptions.screenshot = true;
            diagOptions.screenshotPath = argv[++i];
        }
        else if (arg == "--capture-frame" && i + 1 < argc)
        {
            try { diagOptions.captureFrame = std::stoi(argv[++i]); } catch (...) {}
        }
        else if (arg == "--screenshot-frame" && i + 1 < argc)
        {
            try { diagOptions.screenshotFrame = std::stoi(argv[++i]); } catch (...) {}
            diagOptions.screenshot = true;
        }
        else if (arg == "--validation-jsonl" && i + 1 < argc)
        {
            diagOptions.validationJsonlPath = argv[++i];
        }
        else if (arg == "--validation-features" && i + 1 < argc)
        {
            std::stringstream ss(argv[++i]);
            std::string token;
            while (std::getline(ss, token, ','))
            {
                if (token == "bp" || token == "best-practices" || token == "all")
                    diagOptions.validationBestPractices = true;
                if (token == "sync" || token == "synchronization" || token == "syncval" || token == "all")
                    diagOptions.validationSync = true;
                if (token == "printf" || token == "debug-printf" || token == "all")
                    diagOptions.validationDebugPrintf = true;
                if (token == "gpuav" || token == "gpu-assisted")   // 单独指定：GPU-AV 较重且与 bindless 有兼容性风险，不并入 all
                    diagOptions.validationGpuAssisted = true;
            }
        }
        else
        {
            unknownArgs.push_back(arg);
        }
    }

    // P6-2 自检：纯 CPU，不建窗口、不建设备；退出码就是判据（--meshlet-selftest 的 L1 用）。
    if (meshletSelfTest)
    {
        std::string meshletReport;
        const bool meshletOk = tiny::meshlet::selfTest(meshletReport);
        if (!meshletReport.empty()) { std::cout << meshletReport << std::endl; }
        if (meshletOk)
        {
            std::cout << "[meshlet] PASS" << std::endl;
            return EXIT_SUCCESS;
        }
        std::cerr << "[meshlet] FAIL" << std::endl;
        return 1;
    }

    // P6-3 运行时装载器自检：--meshlet-asset <path> 读真实 clusters.idx 并打印统计。
    if (!meshletAssetPath.empty())
    {
        tiny::meshlet::MeshletAsset meshletAsset;
        std::string assetError;
        if (!tiny::meshlet::loadMeshletAsset(meshletAssetPath.c_str(), meshletAsset, assetError))
        {
            std::cerr << "[meshlet-asset] FAIL " << assetError << std::endl;
            return 1;
        }
        std::cout << "[meshlet-asset] clusters=" << meshletAsset.clusters.size()
                  << " vertices=" << meshletAsset.vertexCount()
                  << " indices=" << meshletAsset.indexCount()
                  << " lods=" << meshletAsset.lodCount
                  << " sourceTriangles=" << meshletAsset.sourceTriangles << std::endl;
        std::string assetReport;
        const bool assetOk = tiny::meshlet::selfTestAsset(assetReport);
        if (!assetReport.empty()) { std::cout << assetReport << std::endl; }
        if (!assetOk) { std::cerr << "[meshlet-asset] FAIL" << std::endl; return 1; }
        std::cout << "[meshlet-asset] PASS" << std::endl;
        return EXIT_SUCCESS;
    }

    // P6-3 自检：纯 CPU，不建窗口、不建设备；退出码就是判据。
    // P6-5 自检：独立建设备跑 GPU 写入门 + 读回 + CPU 解析比对；退出码就是判据。
    if (visibilityBufferSelfTest)
    {
        std::string visibilityReport;
        tiny::visbuf::VisibilityBuffer visibilityBuffer;
        const bool visibilityOk = visibilityBuffer.selfTest(visibilityReport);
        if (!visibilityReport.empty()) { std::cout << visibilityReport << std::endl; }
        if (visibilityOk)
        {
            std::cout << "[visibility-buffer] PASS" << std::endl;
            return EXIT_SUCCESS;
        }
        std::cerr << "[visibility-buffer] FAIL" << std::endl;
        return 1;
    }

    // P6-3 装配自检：建无窗口设备、上传顶点/索引/间接命令、画一帧并读回。
    if (meshletRenderSelfTest)
    {
        std::string renderReport;
        const bool renderOk =
            tiny::meshletrender::MeshletRenderPath::selfTest(meshletRenderAssetPath.c_str(), renderReport);
        if (!renderReport.empty()) { std::cout << renderReport << std::endl; }
        if (renderOk)
        {
            std::cout << "[meshlet-render] PASS" << std::endl;
            return EXIT_SUCCESS;
        }
        std::cerr << "[meshlet-render] FAIL" << std::endl;
        return 1;
    }
    if (meshletCullSelfTest)
    {
        tiny::meshlet::MeshletCullPass cullPass;
        bool cullOk = cullPass.init(nullptr, 0);
        std::string cullReport;
        cullOk = cullPass.selfTest(cullReport) && cullOk;
        if (!cullReport.empty()) { std::cout << cullReport << std::endl; }
        if (cullOk)
        {
            std::cout << "[meshlet-cull] PASS" << std::endl;
            return EXIT_SUCCESS;
        }
        std::cerr << "[meshlet-cull] FAIL" << std::endl;
        return 1;
    }

    // P3 命令表（S-M3）：同样走早退块，且纯 CPU —— 不建窗口，退出码就是判据。
    if (drawCommandListSelfTest)
    {
        std::string drawListReport;
        const bool drawListOk = tiny::mesh::selfTest(drawListReport);
        if (!drawListReport.empty()) { std::cout << drawListReport << std::endl; }
        if (drawListOk)
        {
            std::cout << "[draw-command-list] PASS" << std::endl;
            return EXIT_SUCCESS;
        }
        std::cerr << "[draw-command-list] FAIL" << std::endl;
        return 1;
    }

    // 管线状态判重表只在 --stats-pipelines 下维护：关掉时 recordGraphics 只做加减，
    // 不建哈希表、不存名字 —— 与 zero-overhead 规则一致。
    tiny::pipelinestats::setEnabled(diagOptions.statsPipelines);

    // 别名报告同样按开关决定记不记：关掉时 RenderGraph 里那一段整个不执行。
    tiny::aliasreport::setEnabled(diagOptions.aliasReport);

    // UX-02（B1）：未知参数在创建窗口/设备之前就退出，避免"参数写错却照常启动"。
    if (!unknownArgs.empty())
    {
        for (const std::string& unknown : unknownArgs)
            std::cerr << "unknown argument: " << unknown << std::endl;
        std::cerr << "用 --help 查看全部参数。" << std::endl;
        return 2;
    }

    // 无人值守运行默认不显示窗口：每次跑测试都把窗口弹到最前会打断用户。
    // 交互式启动（无参数 / --editor）仍然正常显示；--minimized 需要窗口存在
    // 才能最小化，所以它优先于隐藏；--visible 可以强制显示。
    const bool unattendedRun = selfTest || crossQueueTest || resizeTest || materialStress ||
        subresourceTest || subresourceErrorTest || computeTest || deviceFaultTest ||
        diagOptions.screenshot || diagOptions.terrainTest;
    // --minimized 只对交互式启动有意义：最小化会命中跳过渲染的分支，而无人值守
    // 自检/截图必须持续出帧，因此该组合退化为隐藏窗口（不弹窗、不阻塞）。
    const bool minimizedIgnored = windowMinimizedFlag && unattendedRun;
    diagOptions.windowHidden = !windowVisibleFlag &&
        (windowHiddenFlag || minimizedIgnored || (unattendedRun && !editorMode));
    diagOptions.windowMinimized = windowMinimizedFlag && !unattendedRun;
    if (minimizedIgnored && !windowVisibleFlag)
        std::cout << "[Window] --minimized ignored for unattended run; staying hidden" << std::endl;

    // UX-04：致命错误写到可执行文件旁边，双击启动（没有控制台）时也能找到。
    std::string errorLogDirectory;
    {
        std::error_code exeEc;
        const std::filesystem::path exePath = std::filesystem::absolute(argv[0], exeEc);
        if (!exeEc && !exePath.parent_path().empty())
            errorLogDirectory = exePath.parent_path().string();
    }

    try
    {
        // --build-info：不需要 Vulkan / 窗口，直接打印能力清单后退出。
        if (diagOptions.printBuildInfo)
        {
            diag::printBuildInfo(diagOptions);
            return EXIT_SUCCESS;
        }

        if (configTest)
            return EngineConfig::selfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (diagTest)
            return diag::selfTest(diagTestPath) ? EXIT_SUCCESS : EXIT_FAILURE;

        if (jobTest)
        {
            JobSystem jobSystem;
            return jobSystem.selfTest() ? EXIT_SUCCESS : EXIT_FAILURE;
        }

        if (handleTest)
            return scene::entityHandleSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (traceTest)
            return scene::traceContractSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (gltfNodeTest)
            return modelNodeSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (packTest)
            return assets::assetPackSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (materialJsonTest)
            return editor::SceneSerializer::materialJsonSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (textureBudgetTest)
            return rhi::textureBudgetSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (tickTest)
            return scene::simulationClockSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (renderInterpTest)
            return scene::renderInterpolationSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (characterCollisionTest)
            return scene::characterCollisionSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (replayTest)
        {
            const bool simOk = scene::characterSimulationSelfTest();
            const bool replayOk = scene::simulationReplaySelfTest();
            return (simOk && replayOk) ? EXIT_SUCCESS : EXIT_FAILURE;
        }

        if (viewModelTest)
            return scene::viewModelSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (sky3dTest)
            return scene::skyCameraSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;


        if (audioTest)
            return audio::mixerSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (audioSpatialTest)
            return audio::audioSpatialSelfTest() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (audioPlay)
        {
            audio::AudioDevice device;
            // 片段必须在 start() 之前注册：音频线程会直接读片段表。
            auto clip = std::make_shared<audio::AudioClip>(
                audio::makeSineClip(440.0f, 2.0f, 48000, 0.3f));
            const audio::ClipId clipId = device.addClip(clip);
            if (!device.start())
            {
                std::cerr << "[Audio] device start failed: " << device.lastError()
                          << " (engine keeps running silently)\n";
                return EXIT_FAILURE;
            }

            audio::VoiceParams params;
            params.volume = 0.8f;
            device.play(clipId, params);

            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const audio::MixStats stats = device.stats();
            std::cout << "[Audio] play test | sampleRate=" << device.sampleRate()
                      << " played=" << stats.playedEvents
                      << " peak=" << stats.peak
                      << " active=" << stats.activeVoices << "\n";
            device.shutdown();
            return (stats.playedEvents > 0 && stats.activeVoices > 0 && stats.peak > 0.0f) ? EXIT_SUCCESS : EXIT_FAILURE;
        }
        if (particleBench)
            return scene::particleSystemBenchmark() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (terrainSculptTest)
        {
            const bool deltaOk = terrain::terrainSculptDeltaSelfTest();
            const bool jsonOk = editor::SceneSerializer::terrainSculptJsonSelfTest();
            return (deltaOk && jsonOk) ? EXIT_SUCCESS : EXIT_FAILURE;
        }

        if (!packBuildDir.empty())
        {
            std::string packError;
            if (!assets::packDirectory(packBuildDir, packBuildOut, packError))
            {
                std::cerr << "[AssetPack] 打包失败: " << packError << '\n';
                return EXIT_FAILURE;
            }
            std::cout << "[AssetPack] 已写出 " << packBuildOut << '\n';
            return EXIT_SUCCESS;
        }

        // M1-B2：存在资产包就先挂上，之后所有贴图/模型加载都会优先从包内读。
        {
            std::string packError;
            if (auto pack = assets::AssetPack::open("Resources/assets.tpack", packError))
            {
                assets::mounts().mount(pack);
                std::cout << "[AssetPack] 已挂载 Resources/assets.tpack | 条目 " << pack->entries().size() << '\n';
            }
        }

        // M1-B5：命令行给了预算就先设上，再开始创建任何纹理。
        if (textureBudgetMB >= 0)
        {
            rhi::TextureBudget::instance().setLimitBytes(
                static_cast<uint64_t>(textureBudgetMB) * 1024ull * 1024ull);
            std::cout << rhi::TextureBudget::instance().report() << '\n';
        }

        diag::configureValidationLog(diagOptions.validationJsonlPath);

#ifdef TINY_DEFAULT_EDITOR
        std::cout << "[Tiny] TinyEditor build (editor mode on by default)\n";
#endif
        // 让引擎知道是否编辑器模式：编辑器默认不加载 Sponza
        diagOptions.editorMode = editorMode;

        // P4-4e：--no-shadows 时方向光阴影整条不跑，VSM 图集也不该建（256 MiB）。
        // 图集是在 FirstApp 构造里按 diagOptions.vsm 决定的，所以必须在这里改。
        if (noShadows && !diagOptions.dumpVsmResources)
            diagOptions.vsm = false;
        FirstApp app(diagOptions);

        // 决策 142：判据机位的匀速摇镜（0 = 不作动，缺省行为完全不变）。
        if (cameraPanPixels != 0.0f) app.setCameraPan(cameraPanPixels);

        if (editorMode) app.setEditorEnabled(true);
        if (noBloom) app.setBloomEnabled(false);
        if (forceBloom) app.setBloomEnabled(true);
        if (noSSAO) app.setSSAOEnabled(false);
        if (noTAA) app.setTAAEnabled(false);
        if (diagOptions.taaMatrixReprojection) app.setTAAMatrixReprojection(true);
        if (diagOptions.velocityProbe) app.setVelocityProbe(true);
        if (diagOptions.taaClassicKernel) app.setTAAClassicKernel(true);
    if (diagOptions.motionBlurMatrix) app.setMotionBlurMatrix(true);
        if (noWater) app.setWaterEnabled(false);
        if (noSSR) app.setSSREnabled(false);
        if (noHiZ) app.setHiZEnabled(false);   // 兼容：Hi-Z 已退役（决策 109）
    if (meshletCull) app.setMeshletCullEnabled(true);
    // 决策 129：--set 的赋值与上面的专用开关走同一条应用路径，所以「专用开关能做的事，
    // --set 都能做」，脚本不必再为每个开关单独加参数。解析失败就早退：别带着半套配置跑基准。
    // 决策 130：专用参数也只是往注册表写值，所以这里无条件推一次 —— 七个 meshlet 开关
    // 与 `--set` 从此走完全相同的路径（装载资产之前生效）。
    app.applyEngineCVars();
    if (meshletRender) app.setMeshletRender(true, meshletRenderAssetPath);
        if (noShadows) app.setShadowsEnabled(false);
        // 必须在 initialize 之前：它决定启动时要不要建 512 MiB 的图集。
        app.setVsmEnabled(vsmEnabled);
        if (noShadowBatch) app.setShadowGpuBatchEnabled(false);
        if (noCsm) app.setCsmEnabled(false);
        if (noTerrainBatch) app.setTerrainBatchEnabled(false);
        if (gpuSceneMinPixels > 0.0f) app.setGpuSceneMinScreenPixels(gpuSceneMinPixels);
        if (gpuSceneExternal > 0u) app.setGpuSceneExternalDebugCount(gpuSceneExternal);
        if (streamingWorld) app.setStreamingWorldEnabled(true, streamingRadius);
        if (streamingFly) app.setStreamingFly(true, streamingFlySpeed);
        if (!originRebase) app.setOriginRebaseEnabled(false);
        if (originThreshold > 0.0f) app.setOriginRebaseThreshold(originThreshold);
        if (streamingFlyRadius > 0.0f) app.setStreamingFlyRadius(streamingFlyRadius);
        if (streamingBudgetMs > 0.0f) app.setStreamingBudget(streamingBudgetMs);
        if (diagOptions.updateProfile) app.setUpdateProfiling(true);
        if (crossQueueTest) app.setCrossQueueTestEnabled(true);
        if (resizeTest) app.setResizeTestEnabled(true);
        if (materialStress) app.setMaterialStressEnabled(true);
        if (subresourceTest) app.setSubresourceTestEnabled(true);
        if (computeTest) app.setComputeProbeEnabled(true);
        app.setRenderScale(renderScale);

        if (deviceFaultTest)
            return app.runDeviceFaultSelfTest();

        if (subresourceErrorTest)
            return app.runSubresourceErrorSelfTest();

        if (selfTest)
        {
            const int selfTestResult = app.runHeadlessSelfTest(selfTestFrames);
            std::cout << rhi::TextureBudget::instance().report() << '\n';
            return selfTestResult;
        }

        app.run();
    }
    catch (const std::exception& e)
    {
        std::cerr << "致命错误: " << e.what() << std::endl;
        // UX-04：双击启动没有可读的控制台，所以把致命错误落到文件里。
        const std::string logPath = tiny::writeStartupErrorLog("启动/运行", e.what(), errorLogDirectory);
        if (!logPath.empty())
            std::cerr << "详情已写入 " << logPath << "（没用控制台启动时看这个文件）" << std::endl;

        // UX-04：交互式启动失败时再弹原生提示；--hidden / --selftest / 截图等
        // 无人值守运行保持静默，否则回归会卡在等人的“确定”上。
        if (!unattendedRun && !diagOptions.windowHidden)
        {
            tiny::showStartupErrorBox(
                "Tiny Engine 启动失败",
                tiny::formatStartupErrorMessage("启动/运行", e.what(), logPath));
        }
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
