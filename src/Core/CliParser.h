#pragma once

// 决策 152：命令行解析从 main.cpp 的 600 行 else-if 长链搬到这里。
//   * 纯布尔开关走表（kLocalFlags / kDiagFlags）—— 新增一个只需加一行表项，
//     不再往任何 if 链里塞分支，也就不会再撞 MSVC 的 C1061 块嵌套上限。
//   * 带参数与需要做事的开关仍是顺序早退块（`if (...) { ... continue; }`），
//     顺序 if 不增加嵌套深度，同样不会触发 C1061。

#include "Core/Diagnostics.h"

#include <string>
#include <vector>

namespace tiny::cli
{
struct Options
{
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

    // A25 验收（决策 181）：`--cvar-at-frame <帧>:<名字>=<值>`，到帧就把 CVar 改成新值。
    // 金标只拍单帧，测不到「运行时切预设」的跳变；这个开关负责在同一个进程里复现它。
    std::vector<std::string> cvarAtFrame;
    // P6 成本模型探针：每条 meshlet 命令的 instanceCount（默认 1；>1 时画面重复，只用于计时）。
    // 决策 111 探针：默认走全索引单命令臂，--meshlet-per-cluster 切回 P6-3 的逐簇命令做对照。
    // 决策 130：per-cluster / full-index / replace / lodBase / cheapFrag / lodDebug / instances
    // 七个开关全部迁到 CVar（`--set r.meshlet.*`），下面的专用参数退化成一句赋值。
    // 决策 116：替换绘制 —— 场景里与 meshlet 资产同名的模型退出合并批次，改由 meshlet 画。
    // 决策 121 探针：打印 LOD 选择器的输入分布（每 30 帧一次）。
    // 决策 121：LOD 0 对应的屏幕半径（像素），用来扫阈值标定。
    // 决策 129：CVar 表要在解析之前登记，--set 才能当场校验。
};

// 返回 -1 表示「继续启动」；>= 0 表示这个值就是进程退出码（--help / 各类自检走这条）。
int parse(int argc, char** argv, Options& out);

// 表一致性自检：名字格式、重名、成员指针非空、两表互不重叠。
bool tableSelfTest(std::string& report);
} // namespace tiny::cli
