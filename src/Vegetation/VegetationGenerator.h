#pragma once

#include "Scene/Model.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace vegetation
{

// 与 shaders/vegetation.vert 的实例布局一致：3 个 vec4。
// positionScale.xyz = 世界基点；.w = 世界高度缩放
// rotationTint.x = 绕 Y 的偏航；.y = 额外宽度缩放；.z = 风相位；.w = 颜色抖动
// color.rgb = albedo 乘色；
// color.a = 草存「远环稀疏优先级」[0,1]（LOD2 按距离保留一部分），
//           树存类型（0 针叶 / 1 阔叶）。
struct Instance
{
    glm::vec4 positionScale{ 0.0f };
    glm::vec4 rotationTint{ 0.0f };
    glm::vec4 color{ 1.0f };
};
static_assert(sizeof(Instance) == 48, "vegetation instance must stay tightly packed");

struct Params
{
    float grassDensity = 0.8f;
    float grassDistance = 50.0f;
    float grassHeight = 0.55f;
    float treeDensity = 1.2f;
    float treeDistance = 120.0f;
    float treeHeight = 7.0f;
    float windStrength = 0.6f;
    int seed = 1337;
    glm::vec4 grassColor{ 0.24f, 0.36f, 0.10f, 1.0f };
    glm::vec4 treeColor{ 0.12f, 0.24f, 0.08f, 1.0f };
    glm::vec4 trunkColor{ 0.22f, 0.14f, 0.08f, 1.0f };
    bool waterEnabled = true;
    float waterLevel = 2.0f;
    // 生态密度回调：(worldX, worldZ, groundHeight, slopeRaw, isTree) -> [0, 1]。
    // slopeRaw = 1 - normal.y，与 shaders/mrt.frag 的 slopeRaw 同一口径。
    // 候选点仍落在世界格点上，只按概率淘汰（摇一棵树/一簇草是否落种），
    // 所以同一片地的结果与相机位置无关。为空 = 全部接受。
    std::function<float(float, float, float, float, bool)> biomeWeight;
};

// 放置分块（米）。每个候选格点的抖动以世界格点为单位，因此一个分块的内容
// 只由 (params, seed) 决定，与相机无关；相机移动时只需补齐新进入视野的分块。
inline constexpr float kChunkSize = 16.0f;

// 草 3 级 LOD（近景 4 张交叉卡片 / 中远景各 2 张且卡片更宽），树 2 级 LOD。
inline constexpr uint32_t kGrassLodCount = 3;
inline constexpr uint32_t kTreeLodCount = 2;

inline constexpr uint32_t kMaxGrassInstances = 65536;
inline constexpr uint32_t kMaxTreeInstances = 8192;

struct ChunkData
{
    std::vector<Instance> grass;
    std::vector<Instance> trees;
};

struct LodRange
{
    uint32_t indexOffset = 0;
    uint32_t indexCount = 0;
};

// 三类网格各自的顶点/索引缓冲；每类内部的 LOD 共用一份顶点缓冲，
// 只按索引区间（LodRange）切出不同精度的 draw。
struct MeshSet
{
    std::vector<Vertex> grassVertices;
    std::vector<uint32_t> grassIndices;
    LodRange grassLods[kGrassLodCount];

    std::vector<Vertex> coniferVertices;
    std::vector<uint32_t> coniferIndices;
    LodRange coniferLods[kTreeLodCount];

    std::vector<Vertex> broadleafVertices;
    std::vector<uint32_t> broadleafIndices;
    LodRange broadleafLods[kTreeLodCount];
};

// 草 = 草簇图集交叉卡片簇（Foliage001 2×2 图集 alpha cutout，3 级 LOD）；针叶树 = 弯干 + 多层锯齿垂枝裙
// + 根部接触圆盘；阔叶树 = 弯干 + 分枝 + 不规则叶团（2 级 LOD）。
bool buildMeshes(MeshSet& meshes, std::string* errorMessage = nullptr);

// 生成一个 16 m 分块内的草/树实例。wantGrass/wantTrees 决定本次补哪一类，
// out 中被请求的那一组会被重写（另一组清空）。
void generateChunk(int chunkX, int chunkZ, const Params& params,
                   const std::function<bool(float, float, float&)>& ground,
                   bool wantGrass, bool wantTrees, ChunkData& out);

inline float grassLod0Distance(float grassDistance)
{
    return std::min(13.0f, grassDistance * 0.26f);
}

inline float grassLod1Distance(float grassDistance)
{
    return std::min(28.0f, grassDistance * 0.52f);
}

inline float treeLod0Distance(float treeDistance)
{
    return std::min(52.0f, treeDistance * 0.38f);
}

// 草在 LOD1 以外的远环按优先级稀疏：LOD1 边界 = 1.0，到 grassDistance 收窄到 0.34。
inline float grassFarKeep(float distance, float grassDistance)
{
    const float lod1 = grassLod1Distance(grassDistance);
    const float span = std::max(grassDistance - lod1, 1e-3f);
    const float t = glm::clamp((distance - lod1) / span, 0.0f, 1.0f);
    return glm::mix(1.0f, 0.22f, t);
}

} // namespace vegetation
