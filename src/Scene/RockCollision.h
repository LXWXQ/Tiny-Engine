#pragma once

// ===========================================================================
// 决策 260（岩石碰撞）：散石碰撞场。
//
// 输入与 RockPass 完全一致 —— 同一份 scene.rocks 参数 + 同一个地形高度采样器 +
// 同一套 pond::findBasins/insidePond 剔除 + rock::generateCell 的确定性散布，
// 所以这里生成的盒子和画面上的石头一一对应（同一 seed、与相机无关）。
//
// 每个 64 m 格第一次被查询时生成该格全部实例，并把"单位网格包围盒 × scale ×
// stretch、绕 Y 旋转"后的世界 AABB 缓存在格里（LRU 淘汰，远处不生成）。
// 用法见 Scene::collectRockBoxes / Scene::raycastRocks（src/Scene/SceneRocks.cpp）。
// ===========================================================================

#include "Render/PondGenerator.h"
#include "Render/RockGenerator.h"
#include "Render/VegetationPass.h"
#include "Scene/CharacterCollision.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

struct EngineSettings;

namespace scene
{

class RockCollisionField
{
public:
    // 把与查询盒 [center ± halfExtents] 相交的石头盒写进 out（最多 capacity 个）。
    std::size_t collect(const entt::registry& registry, const EngineSettings& settings,
                        const glm::vec3& center, const glm::vec3& halfExtents,
                        CollisionBox* out, std::size_t capacity);

    // 射线（direction 为单位向量）与石头盒求交：取 maxDistance 内最近命中。
    // outDistance 是沿方向的参数 t（>= 0）；outNormal 是进入面的法线。
    bool raycast(const entt::registry& registry, const EngineSettings& settings,
                 const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
                 glm::vec3& outHitPoint, glm::vec3& outNormal, float& outDistance);

private:
    struct Cell
    {
        std::vector<CollisionBox> boxes;
        glm::vec3 boundsMin{ 0.0f };
        glm::vec3 boundsMax{ 0.0f };
        uint64_t lastUsed = 0;
    };

    // 按当前 registry / settings 同步高度采样器、池塘盆地与参数；
    // 返回散石是否启用。地形签名或参数变化时清空全部格子。
    bool refresh(const entt::registry& registry, const EngineSettings& settings);
    Cell& cellFor(int32_t cx, int32_t cz);
    void buildCell(int32_t cx, int32_t cz, Cell& cell);
    void evict();

    VegetationHeightSampler heightSampler_;
    std::vector<pond::Basin> basins_;
    rock::Params rockParams_;
    uint64_t terrainSignature_ = 0;
    uint64_t paramsSignature_ = 0;
    bool built_ = false;
    bool enabled_ = false;
    uint64_t clock_ = 0;
    std::unordered_map<uint64_t, Cell> cells_;
};

} // namespace scene