#include "src/Core/Application.h"
#include "src/Core/JobSystem.h"
#include "Core/CliCatalog.h"
#include "Core/CVar.h"
#include "Core/CVarConsole.h"
#include "Core/CliParser.h"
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
#include "src/Render/HizPyramid.h"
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

    tiny::cli::Options cli;
    const int cliExit = tiny::cli::parse(argc, argv, cli);
    if (cliExit >= 0)
    {
        return cliExit;
    }
    // 决策 152：解析结果的引用别名 —— 下面的装配代码沿用原来的局部变量名，一行没动。
    auto& selfTest = cli.selfTest;
    auto& noBloom = cli.noBloom;
    auto& forceBloom = cli.forceBloom;
    auto& noTAA = cli.noTAA;
    auto& noSSAO = cli.noSSAO;
    auto& noWater = cli.noWater;
    auto& noSSR = cli.noSSR;
    auto& gpuSceneMinPixels = cli.gpuSceneMinPixels;
    auto& gpuSceneExternal = cli.gpuSceneExternal;
    auto& noHiZ = cli.noHiZ;
    auto& noShadows = cli.noShadows;
    auto& vsmEnabled = cli.vsmEnabled;
    auto& noShadowBatch = cli.noShadowBatch;
    auto& noTerrainBatch = cli.noTerrainBatch;
    auto& noCsm = cli.noCsm;
    auto& streamingWorld = cli.streamingWorld;
    auto& streamingRadius = cli.streamingRadius;
    auto& streamingFly = cli.streamingFly;
    auto& streamingFlySpeed = cli.streamingFlySpeed;
    auto& originRebase = cli.originRebase;
    auto& originThreshold = cli.originThreshold;
    auto& streamingFlyRadius = cli.streamingFlyRadius;
    auto& streamingBudgetMs = cli.streamingBudgetMs;
    auto& jobTest = cli.jobTest;
    auto& handleTest = cli.handleTest;
    auto& traceTest = cli.traceTest;
    auto& gltfNodeTest = cli.gltfNodeTest;
    auto& packTest = cli.packTest;
    auto& materialJsonTest = cli.materialJsonTest;
    auto& terrainSculptTest = cli.terrainSculptTest;
    auto& textureBudgetTest = cli.textureBudgetTest;
    auto& tickTest = cli.tickTest;
    auto& renderInterpTest = cli.renderInterpTest;
    auto& characterCollisionTest = cli.characterCollisionTest;
    auto& replayTest = cli.replayTest;
    auto& viewModelTest = cli.viewModelTest;
    auto& sky3dTest = cli.sky3dTest;
    auto& particleBench = cli.particleBench;
    auto& audioTest = cli.audioTest;
    auto& audioPlay = cli.audioPlay;
    auto& audioSpatialTest = cli.audioSpatialTest;
    auto& textureBudgetMB = cli.textureBudgetMB;
    auto& packBuildDir = cli.packBuildDir;
    auto& packBuildOut = cli.packBuildOut;
    auto& crossQueueTest = cli.crossQueueTest;
    auto& resizeTest = cli.resizeTest;
    auto& materialStress = cli.materialStress;
    auto& subresourceTest = cli.subresourceTest;
    auto& subresourceErrorTest = cli.subresourceErrorTest;
    auto& computeTest = cli.computeTest;
    auto& configTest = cli.configTest;
    auto& deviceFaultTest = cli.deviceFaultTest;
    auto& diagTest = cli.diagTest;
    auto& windowHiddenFlag = cli.windowHiddenFlag;
    auto& windowMinimizedFlag = cli.windowMinimizedFlag;
    auto& windowVisibleFlag = cli.windowVisibleFlag;
    auto& editorMode = cli.editorMode;
    auto& diagTestPath = cli.diagTestPath;
    auto& renderScale = cli.renderScale;
    auto& selfTestFrames = cli.selfTestFrames;
    auto& diagOptions = cli.diagOptions;
    auto& unknownArgs = cli.unknownArgs;
    auto& meshletSelfTest = cli.meshletSelfTest;
    auto& drawCommandListSelfTest = cli.drawCommandListSelfTest;
    auto& meshletCull = cli.meshletCull;
    auto& meshletCullSelfTest = cli.meshletCullSelfTest;
    auto& visibilityBufferSelfTest = cli.visibilityBufferSelfTest;
    auto& meshletAssetPath = cli.meshletAssetPath;
    auto& meshletRenderSelfTest = cli.meshletRenderSelfTest;
    auto& meshletRenderAssetPath = cli.meshletRenderAssetPath;
    auto& meshletRender = cli.meshletRender;
    auto& cameraPanPixels = cli.cameraPanPixels;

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

    // P6-3 复辟自检：Hi-Z 金字塔的布局/参考实现/随机矩形（纯 CPU，退出码就是判据）。
    if (diagOptions.hizSelftest)
    {
        std::string hizReport;
        const bool hizOk = tiny::hzb::HizPyramid::selfTest(hizReport);
        if (!hizReport.empty()) { std::cout << hizReport << std::endl; }
        if (hizOk)
        {
            std::cout << "[hiz] PASS" << std::endl;
            return EXIT_SUCCESS;
        }
        std::cerr << "[hiz] FAIL" << std::endl;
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
        // A25（决策 181）：在第 N 帧改 CVar，用来复现「运行时切预设」。
        if (!cli.cvarAtFrame.empty()) app.setCvarTimeline(cli.cvarAtFrame);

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
