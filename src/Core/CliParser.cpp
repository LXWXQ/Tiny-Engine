#include "Core/CliParser.h"
#include <chrono>
#include <filesystem>
#include "Render/DistanceField.h"
#include "Render/AssetThumbnailCache.h"
#include "Render/WaterRefraction.h"
#include "Core/AssetPath.h"

#include "Render/EffectRegistry.h"
#include "Render/PreviewSphere.h"
#include "Editor/PresetLibrary.h"
#include "Editor/panels/AssetBrowserPanel.h"
#include "Editor/panels/CommandPalettePanel.h"
#include "Core/CliCatalog.h"
#include "Core/CVar.h"
#include "Core/CVarConsole.h"
#include "Core/LegacyFlags.h"
#include "Core/Application.h"
#include "Core/AssetPack.h"
#include "RHI/TextureBudget.h"
#include "Editor/SceneSerializer.h"
#include "Render/Meshlet.h"
#include "Render/MeshletAsset.h"
#include "Render/MeshletCullPass.h"
#include "Render/MeshletRenderPath.h"
#include "Render/MeshDrawCommandList.h"
#include "Render/ViewExtension.h"
#include "Render/VisibilityBuffer.h"
#include "RHI/RenderGraphAlias.h"
#include "RHI/StatRegistry.h"
#include "RHI/StatHistory.h"
#include "Scene/CameraBookmarks.h"
#include "Scene/ParticleCurves.h"
#include "Scene/FeatureComponents.h"
#include "Scene/SimulationReplay.h"
#include "Scene/Trace.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>

namespace tiny::cli
{
namespace
{
struct FlagRow
{
    const char* name;
    bool Options::* field;
    bool value;
};

struct DiagFlagRow
{
    const char* name;
    bool diag::Options::* field;
};

// 纯布尔开关（39 条）：一行一个，没有代码。
const FlagRow kLocalFlags[] = {
    { "--jobtest", &Options::jobTest, true },
    { "--handle-test", &Options::handleTest, true },
    { "--trace-test", &Options::traceTest, true },
    { "--gltf-node-test", &Options::gltfNodeTest, true },
    { "--pack-test", &Options::packTest, true },
    { "--material-json-test", &Options::materialJsonTest, true },
    { "--terrain-sculpt-test", &Options::terrainSculptTest, true },
    { "--texture-budget-test", &Options::textureBudgetTest, true },
    { "--tick-test", &Options::tickTest, true },
    { "--render-interp-test", &Options::renderInterpTest, true },
    { "--character-collision-test", &Options::characterCollisionTest, true },
    { "--replay-test", &Options::replayTest, true },
    { "--viewmodel-test", &Options::viewModelTest, true },
    { "--sky3d-test", &Options::sky3dTest, true },
    { "--particle-bench", &Options::particleBench, true },
    { "--audio-test", &Options::audioTest, true },
    { "--audio-play", &Options::audioPlay, true },
    { "--audio-spatial-test", &Options::audioSpatialTest, true },
    { "--cross-queue-test", &Options::crossQueueTest, true },
    { "--resize-test", &Options::resizeTest, true },
    { "--material-stress", &Options::materialStress, true },
    { "--subresource-test", &Options::subresourceTest, true },
    { "--subresource-error-test", &Options::subresourceErrorTest, true },
    { "--compute-test", &Options::computeTest, true },
    { "--config-test", &Options::configTest, true },
    { "--device-fault-test", &Options::deviceFaultTest, true },
    { "--hidden", &Options::windowHiddenFlag, true },
    { "--minimized", &Options::windowMinimizedFlag, true },
    { "--visible", &Options::windowVisibleFlag, true },
};

// 诊断开关（39 条）：直接写 diag::Options 的字段。
const DiagFlagRow kDiagFlags[] = {
    { "--print-formats", &diag::Options::printFormats },
    { "--print-assets", &diag::Options::printAssets },
    { "--hot-reload", &diag::Options::hotReload },
    { "--print-events", &diag::Options::printEvents },
    { "--probe-transient", &diag::Options::probeTransient },
    { "--auto-exposure", &diag::Options::autoExposure },
    { "--taa-matrix-reprojection", &diag::Options::taaMatrixReprojection },
    { "--velocity-probe", &diag::Options::velocityProbe },
    { "--taa-classic-kernel", &diag::Options::taaClassicKernel },
    { "--motion-blur-matrix", &diag::Options::motionBlurMatrix },
    { "--screenshot-viewport", &diag::Options::screenshotViewport },
    { "--update-profile", &diag::Options::updateProfile },
    { "--stats-pipelines", &diag::Options::statsPipelines },
    { "--stats-scratch", &diag::Options::statsScratch },
    { "--alias-report", &diag::Options::aliasReport },
    { "--parallel-prepare", &diag::Options::parallelPrepare },
    { "--stats-rendergraph", &diag::Options::statsRenderGraph },
    { "--stats-frame", &diag::Options::statsFrame },
    { "--stats-panel-selftest", &diag::Options::statsPanel },
    { "--stats-shadow-timing", &diag::Options::statsShadowTiming },
    { "--page-alloc-selftest", &diag::Options::pageAllocSelftest },
    { "--visible-id-list-selftest", &diag::Options::visibleIdListSelftest },
    { "--hiz-selftest", &diag::Options::hizSelftest },
    { "--no-pipeline-cache", &diag::Options::noPipelineCache },
    { "--rt-pool", &diag::Options::renderTargetPool },
    { "--stats-queue", &diag::Options::statsQueue },
    { "--no-gpu-scene-persist", &diag::Options::noGpuScenePersist },
    { "--gpu-scene-persist", &diag::Options::gpuScenePersist },
    { "--no-instance-cull", &diag::Options::noInstanceCull },
    { "--serialize-frames", &diag::Options::serializeFrames },
    { "--no-serialize-frames", &diag::Options::noSerializeFrames },
    { "--clustered-lighting", &diag::Options::clusteredLighting },
    { "--stats-clusters", &diag::Options::statsClusters },
    { "--clustered-gpu-build", &diag::Options::clusteredGpuBuild },
    { "--empty-scene", &diag::Options::emptyScene },
    { "--runtime-mode", &diag::Options::runtimeMode },
    { "--terrain-test", &diag::Options::terrainTest },
    { "--build-info", &diag::Options::printBuildInfo },
    { "--gpu-timing", &diag::Options::gpuTiming },
};
} // namespace

int parse(int argc, char** argv, Options& out)
{
    // 决策 129：CVar 表必须在解析之前登记，--set 才能当场校验名字与范围。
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

    auto& selfTest = out.selfTest;
    auto& noBloom = out.noBloom;
    auto& forceBloom = out.forceBloom;
    auto& noTAA = out.noTAA;
    auto& noSSAO = out.noSSAO;
    auto& noWater = out.noWater;
    auto& noSSR = out.noSSR;
    auto& gpuSceneMinPixels = out.gpuSceneMinPixels;
    auto& gpuSceneExternal = out.gpuSceneExternal;
    auto& noHiZ = out.noHiZ;
    auto& noShadows = out.noShadows;
    auto& vsmEnabled = out.vsmEnabled;
    auto& noShadowBatch = out.noShadowBatch;
    auto& noTerrainBatch = out.noTerrainBatch;
    auto& noCsm = out.noCsm;
    auto& streamingWorld = out.streamingWorld;
    auto& streamingRadius = out.streamingRadius;
    auto& streamingFly = out.streamingFly;
    auto& streamingFlySpeed = out.streamingFlySpeed;
    auto& originRebase = out.originRebase;
    auto& originThreshold = out.originThreshold;
    auto& streamingFlyRadius = out.streamingFlyRadius;
    auto& streamingBudgetMs = out.streamingBudgetMs;
    auto& jobTest = out.jobTest;
    auto& handleTest = out.handleTest;
    auto& traceTest = out.traceTest;
    auto& gltfNodeTest = out.gltfNodeTest;
    auto& packTest = out.packTest;
    auto& materialJsonTest = out.materialJsonTest;
    auto& terrainSculptTest = out.terrainSculptTest;
    auto& textureBudgetTest = out.textureBudgetTest;
    auto& tickTest = out.tickTest;
    auto& renderInterpTest = out.renderInterpTest;
    auto& characterCollisionTest = out.characterCollisionTest;
    auto& replayTest = out.replayTest;
    auto& viewModelTest = out.viewModelTest;
    auto& sky3dTest = out.sky3dTest;
    auto& particleBench = out.particleBench;
    auto& audioTest = out.audioTest;
    auto& audioPlay = out.audioPlay;
    auto& audioSpatialTest = out.audioSpatialTest;
    auto& textureBudgetMB = out.textureBudgetMB;
    auto& packBuildDir = out.packBuildDir;
    auto& packBuildOut = out.packBuildOut;
    auto& crossQueueTest = out.crossQueueTest;
    auto& resizeTest = out.resizeTest;
    auto& materialStress = out.materialStress;
    auto& subresourceTest = out.subresourceTest;
    auto& subresourceErrorTest = out.subresourceErrorTest;
    auto& computeTest = out.computeTest;
    auto& configTest = out.configTest;
    auto& deviceFaultTest = out.deviceFaultTest;
    auto& diagTest = out.diagTest;
    auto& windowHiddenFlag = out.windowHiddenFlag;
    auto& windowMinimizedFlag = out.windowMinimizedFlag;
    auto& windowVisibleFlag = out.windowVisibleFlag;
    auto& editorMode = out.editorMode;
    auto& diagTestPath = out.diagTestPath;
    auto& renderScale = out.renderScale;
    auto& selfTestFrames = out.selfTestFrames;
    auto& diagOptions = out.diagOptions;
    auto& unknownArgs = out.unknownArgs;
    auto& selfTestFramesPending = out.selfTestFramesPending;
    auto& meshletSelfTest = out.meshletSelfTest;
    auto& drawCommandListSelfTest = out.drawCommandListSelfTest;
    auto& meshletCull = out.meshletCull;
    auto& meshletCullSelfTest = out.meshletCullSelfTest;
    auto& visibilityBufferSelfTest = out.visibilityBufferSelfTest;
    auto& meshletAssetPath = out.meshletAssetPath;
    auto& meshletRenderSelfTest = out.meshletRenderSelfTest;
    auto& meshletRenderAssetPath = out.meshletRenderAssetPath;
    auto& meshletRender = out.meshletRender;
    auto& cameraPanPixels = out.cameraPanPixels;
    auto& cvarAtFrame = out.cvarAtFrame;
    auto& bookmarkName = out.diagOptions.bookmarkName;
    auto& bookmarkSaveName = out.diagOptions.bookmarkSaveName;
    auto& bookmarkList = out.diagOptions.bookmarkList;
    auto& bookmarksFile = out.diagOptions.bookmarksFile;

    // 决策 152：解析表自检（纯逻辑，不建设备）。放在循环前 —— 表本身是静态数据，
    // 不需要走一遍参数循环。
    for (int k = 1; k < argc; ++k)
    {
        if (std::strncmp(argv[k], "--cli-parser-selftest", 22) == 0)
        {
            std::string report;
            const bool parsedOk = tableSelfTest(report);
            std::fputs(report.c_str(), parsedOk ? stdout : stderr);
            return parsedOk ? 0 : 1;
        }
    }

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        // 决策 152：先查两张表。命中就置位并 continue，剩下的链只剩带参数的开关。
        bool handled = false;
        for (const FlagRow& row : kLocalFlags)
        {
            if (arg == row.name)
            {
                out.*(row.field) = row.value;
                handled = true;
                break;
            }
        }
        if (!handled)
        {
            for (const DiagFlagRow& row : kDiagFlags)
            {
                if (arg == row.name)
                {
                    out.diagOptions.*(row.field) = true;
                    handled = true;
                    break;
                }
            }
        }
        if (handled)
        {
            continue;
        }

        // 决策 152：arg 在循环顶部声明一次，这里是原来链的起点。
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
        // A25（决策 181）：同样走早退块 —— 那条 else-if 链已经顶到 C1061 的上限。
        if (arg == "--cvar-at-frame" && i + 1 < argc)
        {
            cvarAtFrame.push_back(argv[++i]);
            continue;
        }
        // 同进程 ABBA（工程项 1）：同样走早退块 —— else-if 链已顶到 C1061 上限。
        if (arg == "--abba-cvar" && i + 1 < argc)
        {
            diagOptions.abbaCvar = argv[++i];
            continue;
        }
        if (arg == "--abba-block" && i + 1 < argc)
        {
            diagOptions.abbaBlock = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            continue;
        }
        if (arg == "--abba-warmup" && i + 1 < argc)
        {
            diagOptions.abbaWarmup = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            continue;
        }
        // B6（决策 192）：书签四件套同样走早退块 —— 那条 else-if 链已经顶到 C1061 的上限。
        if (arg == "--bookmark" && i + 1 < argc)
        {
            bookmarkName = argv[++i];
            continue;
        }
        if (arg == "--bookmark-save" && i + 1 < argc)
        {
            bookmarkSaveName = argv[++i];
            continue;
        }
        if (arg == "--bookmark-list")
        {
            bookmarkList = true;
            continue;
        }
        if (arg == "--bookmarks-file" && i + 1 < argc)
        {
            bookmarksFile = argv[++i];
            continue;
        }
        // P4-6：同样走早退块 —— 那条 else-if 链再加两个分支就又是 C1061。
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

        // B7：曲线导出。文件里写的是与 gpu_timing.csv 同格式的 frame,pass,gpu_ms，
        // 因此可以逐帧对拍「面板上画出来的」与「计时器自己写的」。
        if (arg == "--stats-plot-export" && i + 1 < argc)
        {
            diagOptions.statsPlotCsvPath = argv[++i];
            continue;
        }
        if (arg == "--write-scene-templates")
        {
            diagOptions.writeSceneTemplates = true;
            continue;
        }
        if (arg == "--dump-effects")
        {
            diagOptions.dumpEffects = true;
            continue;
        }
        if (arg == "--dump-effects-selftest")
        {
            std::string report;
            const bool ok = tiny::EffectRegistry::instance().selfTest(report);
            std::fputs(report.c_str(), ok ? stdout : stderr);
            return ok ? 0 : 1;
        }

        if (arg == "--dump-assets-selftest")
        {
            std::string report;
            const bool ok = editor::AssetBrowserPanel::favoritesSelfTest(report);
            std::cout << "[assets] " << report << std::endl;
            return ok ? 0 : 1;
        }

        if (arg == "--thumbnail-selftest")
        {
            std::string report;
            const bool ok = ::AssetThumbnailCache::selfTest(report);
            std::cout << "[thumbnail] selftest\n" << report;
            return ok ? 0 : 1;
        }
        if (arg == "--water-refract-selftest")
        {
            std::string report;
            const bool ok = tiny::waterrefract::selfTest(report);
            std::cout << "[water-refract] selfTest " << (ok ? "PASS" : "FAIL") << report << std::endl;
            return ok ? 0 : 1;
        }

        // TD#10: the two scene-JSON selftests existed but nothing called them, so the
        // sculpt/paint round trip had no coverage at all. They are pure JSON logic
        // (no device), which is why they can live in the early-exit CLI path.
        // TD#10: 存档往返的成品口径 —— 用正式 API 读一遍再写一遍，确认雕刻/材质
        // 差分真的过了序列化这一层（selftest 只测 JSON 不变量，这里测整份文档）。
        if (arg == "--scene-roundtrip-check")
        {
            if (i + 2 >= argc)
            {
                std::cerr << "用法: --scene-roundtrip-check <in.scene.json> <out.scene.json>" << std::endl;
                return 2;
            }
            const std::string scenePath = argv[++i];
            const std::string outPath = argv[++i];
            scene::SceneDescription description;
            std::string error;
            if (!editor::SceneSerializer::loadFromFile(scenePath, description, error))
            {
                std::cerr << "[scene-roundtrip] load failed: " << error << std::endl;
                return 1;
            }
            std::size_t paintCells = 0;
            std::size_t sculptCells = 0;
            for (const scene::EntityDescription& entity : description.entities)
            {
                paintCells += entity.terrainPaint.size();
                sculptCells += entity.terrainSculpt.size();
            }
            if (!editor::SceneSerializer::saveToFile(description, outPath, error))
            {
                std::cerr << "[scene-roundtrip] save failed: " << error << std::endl;
                return 1;
            }
            std::cout << "[scene-roundtrip] entities=" << description.entities.size()
                      << " sculptCells=" << sculptCells
                      << " paintCells=" << paintCells
                      << " -> " << outPath << std::endl;
            return paintCells > 0 ? 0 : 1;
        }
        if (arg == "--scene-json-selftest")
        {
            const bool materialOk = editor::SceneSerializer::materialJsonSelfTest();
            const bool terrainOk = editor::SceneSerializer::terrainSculptJsonSelfTest();
            const bool ok = materialOk && terrainOk;
            std::cout << "[scene-json] " << (ok ? "PASS" : "FAIL")
                      << " material=" << (materialOk ? "ok" : "fail")
                      << " terrainPaint=" << (terrainOk ? "ok" : "fail") << std::endl;
            return ok ? 0 : 1;
        }

        if (arg == "--thumbnail-dump")
        {
            const std::filesystem::path resources = tiny::assetpath::resourceRoot();
            const std::filesystem::path outDir = resources.parent_path() / ".cache" / "thumbs-dump";
            int written = 0;
            int failed = 0;
            for (const char* sub : { "Models", "Texture", "Textures" })
            {
                std::error_code ec;
                const std::filesystem::path dir = resources / sub;
                if (!std::filesystem::exists(dir, ec))
                    continue;
                for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
                {
                    if (!entry.is_regular_file(ec))
                        continue;
                    const std::string path = entry.path().string();
                    const uint64_t bytes = static_cast<uint64_t>(entry.file_size(ec));
                    const std::string key = ::AssetThumbnailCache::cacheKey(path, bytes, 0);
                    const std::filesystem::path png = outDir /
                        (entry.path().stem().string() + "-" + key.substr(0, 8) + ".png");
                    const auto start = std::chrono::steady_clock::now();
                    const bool ok = ::AssetThumbnailCache::generateToFile(path, png);
                    const double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start).count();
                    std::cout << "[thumbnail-dump] " << (ok ? "ok  " : "FAIL") << " "
                        << ms << " ms  " << entry.path().filename().string() << "\n";
                    ok ? ++written : ++failed;
                }
            }
            std::cout << "[thumbnail-dump] written=" << written << " failed=" << failed
                << " -> " << outDir.string() << "\n";
            return failed == 0 ? 0 : 1;
        }
        if (arg == "--dump-presets-selftest")
        {
            std::string report;
            const bool ok = editor::PresetLibrary::selfTest(report);
            std::cout << "[presets] " << report << std::endl;
            return ok ? 0 : 1;
        }
        if (arg == "--preset-scan")
        {
            const std::filesystem::path dir =
                std::filesystem::path(tiny::assetpath::resourceRoot()) / ".." / "config" / "presets";
            std::string report;
            const bool ok = editor::PresetLibrary::scanDirectory(dir, report);
            std::cout << "[preset-scan] " << dir.lexically_normal().string() << "\n" << report;
            return ok ? 0 : 1;
        }
        if (arg == "--preset-apply-check" && i + 3 < argc)
        {
            const std::string scenePath = argv[i + 1];
            const std::string presetPath = argv[i + 2];
            const std::string outJson = argv[i + 3];
            scene::SceneDescription description;
            std::string error;
            if (!editor::SceneSerializer::loadFromFile(scenePath, description, error))
            {
                std::cerr << "[preset-apply] cannot load scene " << scenePath << ": " << error << "\n";
                return 1;
            }
            const std::filesystem::path presetFile(presetPath);
            editor::PresetLibrary library(presetFile.parent_path());
            library.rescan(error);
            const editor::PresetEntry* target = nullptr;
            for (const editor::PresetEntry& entry : library.entries())
            {
                if (std::filesystem::path(entry.path).filename() == presetFile.filename())
                {
                    target = &entry;
                    break;
                }
            }
            if (target == nullptr)
            {
                std::cerr << "[preset-apply] preset not in library: " << presetPath << "\n";
                return 1;
            }

            std::vector<scene::ComponentRecord> records;
            if (!library.loadScenePreset(*target, records, error))
            {
                std::cerr << "[preset-apply] cannot load preset: " << error << "\n";
                return 1;
            }

            int applied = 0;
            int skipped = 0;
            for (const scene::ComponentRecord& record : records)
            {
                int found = -1;
                for (int n = 0; n < static_cast<int>(description.sceneComponents.size()); ++n)
                {
                    if (description.sceneComponents[static_cast<size_t>(n)].type == record.type)
                    {
                        found = n;
                        break;
                    }
                }
                if (found < 0)
                {
                    ++skipped;
                    continue;
                }
                description.sceneComponents[static_cast<size_t>(found)] = record;
                ++applied;
            }

            if (!editor::SceneSerializer::saveToFile(description, outJson, error))
            {
                std::cerr << "[preset-apply] cannot save " << outJson << ": " << error << "\n";
                return 1;
            }
            std::cout << "[preset-apply] " << target->label << "  applied=" << applied
                << " skipped=" << skipped << " records=" << records.size()
                << " -> " << outJson << "\n";
            return 0;
        }
        if (arg == "--dump-component-set-selftest")
        {
            std::string report;
            const bool ok = editor::componentSetSelfTest(report);
            std::cout << "[component-set] " << report << std::endl;
            return ok ? 0 : 1;
        }
        if (arg == "--dump-preview-selftest")
        {
            std::string report;
            const bool ok = MaterialPreviewSphere::selfTest(report);
            std::cout << "[preview] " << report << std::endl;
            return ok ? 0 : 1;
        }
        // TD#33：预览球贴图采样 + 自动化出图。以前预览只在 MaterialPanel 里画，
        // `--screenshot` 选不中实体，贴图链路只能人工确认 —— 给一个早退的纯 CPU 出图口径。
        if (arg == "--material-preview-dump")
        {
            if (i + 1 >= argc)
            {
                std::fputs("usage: --material-preview-dump <out.png>\n", stderr);
                return 2;
            }
            const std::filesystem::path outPath = argv[++i];
            const std::filesystem::path resources = tiny::assetpath::resourceRoot();
            MaterialPreviewSphere::Key key;
            key.baseColor = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
            key.metallic = 0.0f;
            key.roughness = 0.6f;
            // 贴图直接取资源目录里的标准素材（缺文件就退成纯标量球，报告里写 missing）。
            key.albedoPath = (resources / "Texture" / "albedo.jpg").string();
            key.normalPath = (resources / "Texture" / "normal.jpg").string();
            key.metallicRoughnessPath = (resources / "Texture" / "roughness.jpg").string();
            std::string report;
            const bool ok = MaterialPreviewSphere::dumpPreviewPng(key, outPath.string(), report);
            std::cout << "[material-preview-dump] " << report << std::endl;
            return ok ? 0 : 1;
        }
        if (arg == "--bookmark-selftest")
        {
            std::string report;
            const bool ok = scene::CameraBookmarks::selfTest(report);
            std::fputs(report.c_str(), ok ? stdout : stderr);
            return ok ? 0 : 1;
        }
        if (arg == "--stats-registry-selftest")
        {
            std::string report;
            const bool ok = tiny::stats::Registry::instance().selfTest(report);
            std::fputs(report.c_str(), ok ? stdout : stderr);
            return ok ? 0 : 1;
        }

        // B15：粒子曲线（4 停靠点渐变 + 尺寸曲线）与属性往返自检（纯逻辑，不碰 Vulkan）。
        if (arg == "--particle-curve-selftest")
        {
            std::string report;
            const bool ok = scene::particleCurveSelfTest(report);
            std::fputs(report.c_str(), ok ? stdout : stderr);
            return ok ? 0 : 1;
        }
        // B24：命令面板的纯逻辑自检（模糊匹配 / 排序 / 最近使用 / 执行）。
        if (arg == "--command-palette-selftest")
        {
            std::string report;
            const bool ok = editor::PaletteModel::selfTest(report);
            std::fputs(report.c_str(), ok ? stdout : stderr);
            return ok ? 0 : 1;
        }
        // B7：GPU 时间曲线的环形缓冲自检（纯逻辑，不碰 Vulkan）。
        if (arg == "--stats-plot-selftest")
        {
            std::string report;
            const bool ok = tiny::stats::History::instance().selfTest(report);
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
        if (arg == "--help" || arg == "-h")
        {
            printCatalog(stdout, argv[0]);
            return EXIT_SUCCESS;
        }
        if (arg == "--list-options")
        {
            printCatalog(stdout, argv[0]);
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
    if (arg == "--distance-field-selftest")
    {
        std::string fieldReport;
        const bool fieldOk = tiny::DistanceField::selfTest(fieldReport);
        std::fprintf(fieldOk ? stdout : stderr, "%s\n", fieldReport.c_str());
        return fieldOk ? 0 : 1;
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
else if (arg == "--cube-field")
{
uint32_t value = 0u;
try { value = static_cast<uint32_t>(std::stoul(argv[++i])); }
catch (...) { value = 0u; }
diagOptions.cubeField = value;
}
        else if (arg == "--rebuild-structure") diagOptions.rebuildStructure = static_cast<uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--cube-field-motion") diagOptions.cubeFieldMotion = static_cast<uint32_t>(std::stoul(argv[++i]));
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
    // 决策 152：渲染特性开关的唯一事实来源是 CVar 注册表（LegacyFlags 的别名表负责写入），
    // 解析结束后把旧字段快照一遍 —— 下面那些装配代码一行没动。
    const cvar::Registry& registry = cvar::Registry::instance();
    out.noBloom = registry.getBool("r.render.noBloom");
    out.forceBloom = registry.getBool("r.render.bloom");
    out.noSSAO = registry.getBool("r.render.noSsao");
    out.noTAA = registry.getBool("r.render.noTaa");
    out.noWater = registry.getBool("r.render.noWater");
    out.noSSR = registry.getBool("r.render.noSsr");
    out.noHiZ = registry.getBool("r.render.noHiZ");
    out.noShadows = registry.getBool("r.render.noShadows");
    out.noShadowBatch = registry.getBool("r.render.noShadowBatch");
    out.noTerrainBatch = registry.getBool("r.render.noTerrainBatch");
    out.noCsm = registry.getBool("r.render.noCsm");
    out.vsmEnabled = !registry.getBool("r.render.noVsm");
    // 决策 152：diag::Options::vsm 的缺省值是 true（P4-4e 起 VSM 就是默认路径，
    // 注释见 Diagnostics.h:96），所以这里必须取反 —— 写成 getBool("r.render.vsm") 会把它关掉。
    out.diagOptions.vsm = !registry.getBool("r.render.noVsm") || registry.getBool("r.render.vsm");
    out.originRebase = !registry.getBool("r.streaming.noOriginRebase");
    return -1;
}

bool tableSelfTest(std::string& report)
{
    std::ostringstream out;
    int checks = 0;
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        ++checks;
        if (!ok)
        {
            ++failures;
            out << "[fail] " << what << "\n";
        }
    };
    std::vector<std::string> seen;
    auto unique = [&](const char* name) {
        for (const std::string& s : seen)
        {
            if (s == name)
            {
                return false;
            }
        }
        seen.push_back(name);
        return true;
    };
    for (const FlagRow& row : kLocalFlags)
    {
        check(row.name != nullptr && std::strncmp(row.name, "--", 2) == 0, "flag 名字必须以 -- 开头");
        check(row.field != nullptr, "flag 成员指针不能为空");
        check(unique(row.name), "flag 表里不能有重名");
    }
    for (const DiagFlagRow& row : kDiagFlags)
    {
        check(row.name != nullptr && std::strncmp(row.name, "--", 2) == 0, "diag flag 名字必须以 -- 开头");
        check(row.field != nullptr, "diag flag 成员指针不能为空");
        check(unique(row.name), "本地表与诊断表之间不能重名");
    }
    // 帮助表（Core/CliCatalog.cpp）是「单一事实来源」，表里每个开关都必须能在帮助里找到，
    // 否则就是「加了开关没写帮助」或者「表项拼错了」。
    const std::vector<UsageLine>& usage = catalog();
    auto inUsage = [&usage](const char* name) {
        for (const UsageLine& line : usage)
        {
            const std::string flags = line.flags ? line.flags : "";
            const std::string needle = name;
            std::size_t pos = flags.find(needle);
            while (pos != std::string::npos)
            {
                const std::size_t end = pos + needle.size();
                const bool leftOk = pos == 0 || flags[pos - 1] == ' ';
                const bool rightOk = end >= flags.size() || flags[end] == ' ' || flags[end] == '/' || flags[end] == '|';
                if (leftOk && rightOk)
                {
                    return true;
                }
                pos = flags.find(needle, pos + 1);
            }
        }
        return false;
    };
    for (const FlagRow& row : kLocalFlags)
    {
        check(inUsage(row.name), "本地布尔表项必须出现在帮助表里");
    }
    for (const DiagFlagRow& row : kDiagFlags)
    {
        check(inUsage(row.name), "诊断布尔表项必须出现在帮助表里");
    }
    check(sizeof(kLocalFlags) / sizeof(kLocalFlags[0]) == 29u, "本地布尔表条目数应为 29");
    check(sizeof(kDiagFlags) / sizeof(kDiagFlags[0]) == 39u, "诊断布尔表条目数应为 39");
    out << "[cli] flags=" << (sizeof(kLocalFlags) / sizeof(kLocalFlags[0]))
        << " diag=" << (sizeof(kDiagFlags) / sizeof(kDiagFlags[0])) << "\n";
    out << "[cli] " << (failures == 0 ? "PASS" : "FAIL") << " | checks=" << checks
        << " failures=" << failures << "\n";
    report = out.str();
    return failures == 0;
}
} // namespace tiny::cli
