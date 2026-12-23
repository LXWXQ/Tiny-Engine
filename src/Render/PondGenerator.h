#pragma once

// ===========================================================================
// F6-09：池塘 / 小湖（地形自然闭合洼地注水）。
//
// 流程（全部确定性、不依赖手工摆放）：
//   1. 在高度采样器上按粗网格（约 24 m）找局部低点候选（必须高于海平面）；
//   2. 候选点 1.5 m 步长下降到底，得到真实洼底 h0；
//   3. 用「放射状连通面积」把"水位 -> 水面面积"单调函数二分到目标半径，
//      水深上限 maxDepth；面积不够/溢出到开放地形/太浅的候选丢弃；
//   4. 周围 56 条射线精确求水陆交界半径 r[θ] 作为不规则岸线多边形；
//   5. 生成同心环水面网格（中心 + 6 圈 × 56 段），最外圈比岸线多伸 1.5 m 埋进岸里，
//      由深度测试自然裁成贴合地形的岸线。
// ===========================================================================

#include "Scene/Model.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <vector>

namespace pond
{

constexpr uint32_t kMaxPonds = 192;
constexpr uint32_t kSegments = 56;
constexpr uint32_t kRings = 6;
constexpr uint32_t kVerticesPerPond = 1 + kSegments * kRings;
constexpr uint32_t kIndicesPerPond = kSegments * 3 + (kRings - 1) * kSegments * 6;
// 水网格外圈向岸里多伸出的裙边（米）：覆盖 56 边形与真实等值线之间的弦差，靠深度测试被地形裁掉。
constexpr float kShoreSkirt = 1.5f;
// 水面在解出的水平面上额外抬高的高度（米）：把渲染地形在水平面附近的浅滩起伏压到水下，
// 避免俯视时水面里冒出发绿的碎斑、掠射时与水面共面产生深度精度条纹。
constexpr float kWaterLift = 0.18f;

struct Params
{
    int count = 128;
    float minRadius = 6.0f;
    float maxRadius = 85.0f;
    float maxDepth = 6.0f;
    int seed = 7919;
    float waterLevel = 0.0f;      // 海平面（世界 Y）；池塘水位必须高于它 + 0.55 m
    glm::vec4 bounds{ 0.0f };     // (minX, minZ, maxX, maxZ)：有地形覆盖的世界范围
};

struct Basin
{
    glm::dvec2 center{ 0.0 };
    float level = 0.0f;           // 水面高度（世界 Y）
    float radius = 0.0f;          // 等效半径 sqrt(area / π)
    float depth = 0.0f;           // 最大水深 = level - 洼底
    float boundary[kSegments] = {}; // 每个方向的真实岸线半径：水位 level 处地形等值线 h=level（不再向内塑形收缩）
    float boundaryMax = 0.0f;       // max(boundary[*])：insidePond 的粗剔除半径必须用它（长条形岸线可远超等效半径）
    // 每个池塘的"个性"：PondPass 把它们乘到 scene.ponds 配置的颜色 / 波纹 / 清澈度上，
    // 让同一场景里的池塘各有不同的水色（青绿 / 湛蓝 / 翠绿 / 幽深 / 泥黄 / 浅碧）与动静。
    glm::vec3 shallowShift{ 1.0f };
    glm::vec3 deepShift{ 1.0f };
    float rippleScale = 1.0f;
    float clarityScale = 1.0f;
};

void findBasins(const Params& params,
                const std::function<bool(float, float, float&)>& ground,
                std::vector<Basin>& out);

struct Mesh
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    struct Range
    {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
    };
    Range ranges[kMaxPonds];
    uint32_t pondCount = 0;
};

// 点 (x, z)（地面高度 groundY）是否落在某个盆地的水体内。
// 植被 / 岩石散布用它把水面里的树、草、石头排除掉；margin 允许把岸线外一点的点也排除。
bool insidePond(const std::vector<Basin>& basins, float x, float z, float groundY,
                float margin = 0.0f);

bool buildMesh(const std::vector<Basin>& basins, Mesh& out);

// 决策 260：运行期水域查询。PondPass 每次重建盆地后登记一份副本；
// 玩法 / 编辑器（玩家出生点、敌兵落点）用它判断某点是否落在池塘水面内，避免生成在水里。
void setRuntimeBasins(const std::vector<Basin>& basins);
bool hasRuntimeBasins();
bool isInPondWater(float x, float z, float margin = 0.5f);

} // namespace pond