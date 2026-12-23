#pragma once

// ===========================================================================
// 生灵（Fauna）：确定性世界模拟（鱼群 / 鸟群 / 野兔 / 鹿）。
//
// 设计取向：
//   * 不存状态 —— 每个个体的位置/朝向都是 (时间, 种子, 所在湖泊或格子) 的纯函数，
//     丢帧、切场景都一致，不需要粒子池/生命周期；
//   * 确定性散布 —— 走兽按 64 m / 128 m 格哈希，与相机无关；鱼群/鸟群挂在池塘盆地
//     （pond::findBasins 的结果）上，同一地形永远长出同一群鱼和鸟；
//   * 相机只决定「模拟哪些」—— 超出 fishRange / birdRange / landRange 的不生成实例；
//   * 渲染走独立的 FaunaPass（实例化前向绘制进 hdrScene，在水/池水之前），
//     顶点动画在 shaders/fauna.vert 里完成。
// ===========================================================================

#include "Render/FaunaGenerator.h"
#include "Render/PondGenerator.h"
#include "Render/VegetationPass.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

struct EngineSettings;

namespace fauna
{

// 每实例 64 字节，布局与 shaders/fauna.vert 的 location 4..7 一一对应。
struct Instance
{
    glm::vec4 posScale{ 0.0f };  // xyz = 世界位置，w = 缩放
    glm::vec4 yawPhase{ 0.0f };  // x = 绕 Y 朝向（弧度），y = 动画相位 0..1，z = clipA，w = clipB
    glm::vec4 colorMix{ 1.0f };  // rgb = 色调，a = 自发光混合
    glm::vec4 anim{ 0.0f };      // x = 时间缩放，y = 滚转，z = 俯仰，w = clipA->clipB 混合
};
static_assert(sizeof(Instance) == 64, "fauna::Instance layout must match shaders/fauna.vert");

struct KindBatch
{
    uint32_t instanceCount = 0;
    uint32_t firstInstance = 0;
};

class World
{
public:
    struct Params
    {
        glm::vec3 cameraPos{ 0.0f };
        float fishSchools = 10.0f;    // 相机附近最多几群鱼（每群 4~8 条）
        float flocks = 4.0f;          // 鸟群数量
        float rabbitPerCell = 1.0f;   // 每 64 m 格野兔期望数量
        float deerPerCell = 1.4f;     // 每 128 m 格鹿期望数量
        float fishRange = 85.0f;      // 米：只模拟该距离内的湖
        float birdRange = 340.0f;
        float landRange = 150.0f;
    };

    // 地形/池塘数据只在地形签名变化时重建（与 RockPass / PondPass 同一套判据）。
    void buildProbe(const entt::registry& registry, const EngineSettings& settings, uint64_t terrainSignature);
    void clearProbe();

    void update(float time, const Params& params);

    const std::vector<Instance>& instances() const { return instances_; }
    const KindBatch& batch(uint32_t kind) const { return batches_[kind]; }
    const std::vector<pond::Basin>& basins() const { return basins_; }
    bool probeValid() const { return probeValid_; }
    const VegetationHeightSampler& heightSampler() const { return heightSampler_; }

private:
    VegetationHeightSampler heightSampler_;
    std::vector<pond::Basin> basins_;
    uint64_t terrainSignature_ = 0;
    bool probeValid_ = false;
    float waterLevel_ = 0.0f;

    std::vector<Instance> instances_;
    KindBatch batches_[kKindCount]{};
};

} // namespace fauna