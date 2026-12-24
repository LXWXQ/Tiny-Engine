#pragma once

// ===========================================================================
// F6-08：散布岩石的网格生成与确定性放置。
//
// 形状：从正二十面体细分（近 LOD = 1 次细分 42 顶点/80 三角形，远 LOD = 12 顶点/20 三角形），
// 沿法线做 3D 值噪声位移并压扁底部得到"半埋"的岩石；形状特征包括：
// 圆巨石 / 板岩（压顶）/ 尖石（脊）/ 层叠石（层理）/ 棱角碎石（量化切面）/ 双峰石（凸起）/
// 立石（细高）/ 扁圆卵石 / 红砂岩块 / 苔石 / 碎岩块，共 12 类。
// 贴图仍为 2 套（ambientCG CC0：Rock058 灰岩 = A，Rock030 褐岩 = B）：
// 12 个变体分配到 A/B 两套，再乘 12 种基础色调（见 specForVariant.tint），观感差异足够大。
//
// 放置与 VegetationGenerator 同一套路：每个 64 m 格用整数坐标 + seed 哈希决定候选点，
// 结果与相机无关（相机只决定画哪些格）。
// ===========================================================================

#include "Scene/Model.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rock
{

constexpr uint32_t kRockVariantCount = 12;
constexpr uint32_t kRockLodCount = 2;
constexpr uint32_t kRockLod0Vertices = 42;   // 一次细分：12 + 30 个边中点
constexpr uint32_t kRockLod0Indices = 80 * 3;
constexpr uint32_t kMaxInstances = 4096;
constexpr float kCellSize = 64.0f;
constexpr float kLod0Distance = 55.0f;       // 米：更远切到 LOD1（20 三角形）

// 变体 → 贴图套：
//   A 套（灰岩 Rock058）：0 圆巨石灰、3 尖石灰、5 棱角碎石、6 双峰石、7 立石、8 扁圆卵石、11 碎岩块
//   B 套（褐岩 Rock030）：1 圆巨石褐、2 板岩、4 层叠石、9 红砂岩块、10 苔石
inline uint32_t variantTextureSet(uint32_t variant)
{
    switch (variant % kRockVariantCount)
    {
    case 1u: case 2u: case 4u: case 9u: case 10u:
        return 1u;
    default:
        return 0u;
    }
}

struct LodRange
{
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
};

// 变体单位网格（未缩放 / 未旋转，底部烘焙在 y = -0.42）的轴对齐包围盒。
struct Bounds
{
    glm::vec3 min{ 0.0f };
    glm::vec3 max{ 0.0f };
};

struct Meshes
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    LodRange lods[kRockVariantCount][kRockLodCount];
    Bounds bounds[kRockVariantCount];  // LOD0 的包围盒（碰撞 / 拾取用）
};

// 生成 4 变体 × 2 LOD 的网格，全部拼进同一份顶点/索引数组（顶点索引为全局下标）。
bool buildMeshes(Meshes& out, std::string* error = nullptr);

// 取某变体 LOD0 单位网格的包围盒（首次调用时生成一次网格并缓存）。
// 实例的世界 AABB = 位置 + 旋转(Y) · (包围盒 × scale × stretch)，见 SceneRocks.cpp。
const Bounds& variantBounds(uint32_t variant);

// 每个实例 48 字节，与 shaders/rock.vert 的三组 vec4 属性一一对应。
struct Instance
{
    glm::vec4 positionScale{ 0.0f };  // xyz = 落地点（地面高度），w = 半径（米）
    glm::vec4 rotationTint{ 0.0f };   // x = 绕 Y 朝向（弧度），yzw = 三轴拉伸系数
    glm::vec4 color{ 1.0f };          // rgb = 明暗/冷暖偏移，a = 变体编号（RockPass 分桶用）
};
static_assert(sizeof(Instance) == 48, "rock::Instance layout must match shaders/rock.vert");

struct Params
{
    float density = 1.0f;      // 每 1000 平方米岩石数
    float minScale = 0.45f;    // 半径（米）
    float maxScale = 2.4f;
    int seed = 7919;
    float waterLevel = 0.0f;   // 低于水面 +0.15 m 的地面不生成
};

// 生成一个 64 m 格内的全部岩石（确定性，与相机无关）。
void generateCell(int32_t cx, int32_t cz, const Params& params,
                  const std::function<bool(float, float, float&)>& ground,
                  std::vector<Instance>& out);

} // namespace rock
