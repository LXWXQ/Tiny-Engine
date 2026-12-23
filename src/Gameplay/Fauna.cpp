#include "Gameplay/Fauna.h"

#include "Core/FrameInfo.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace fauna
{
namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRabbitCell = 64.0f;
constexpr float kDeerCell = 128.0f;

uint32_t hashU32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float hash01(uint32_t a, uint32_t b, uint32_t c)
{
    const uint32_t h = hashU32(a * 374761393u + b * 668265263u + c * 2147483647u + 0x9e3779b9u);
    return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f;
}

// 行为段（动作状态机）：每个个体由 (种子, 段号) 的确定性哈希在其 4 段 clip 之间轮换，
// 每段时长在 [durMin, durMax] 内随机，段末 window 秒内 blend 从 clipA 平滑过渡到 clipB。
// speed 为各状态的地面/游速（米/秒），arc 为之前各段累计位移（米）。
struct BehaviorPick
{
    uint32_t clipA = 0;
    uint32_t clipB = 0;
    float blend = 0.0f;
    float segTime = 0.0f;
    float segDur = 1.0f;
    float arc = 0.0f;
};

BehaviorPick pickBehavior(uint32_t seed, float time,
                          const float weights[4], const float durMin[4], const float durMax[4], const float speed[4])
{
    const float sum = weights[0] + weights[1] + weights[2] + weights[3];
    uint32_t seg = 0;
    float t = std::max(time, 0.0f);
    float arc = 0.0f;
    while (true)
    {
        const uint32_t h = hashU32(seed * 9781u + seg * 6271u + 0x51ed270bu);
        const float pickR = static_cast<float>(h & 0xFFFFu) / 65536.0f * sum;
        const float durR = static_cast<float>((h >> 16) & 0xFFFFu) / 65536.0f;
        uint32_t clip = 0;
        float cw = weights[0];
        if (pickR >= cw) { clip = 1; cw += weights[1]; }
        if (pickR >= cw) { clip = 2; cw += weights[2]; }
        if (pickR >= cw) { clip = 3; }
        const float dur = durMin[clip] + (durMax[clip] - durMin[clip]) * durR;
        if (t < dur)
        {
            BehaviorPick out;
            out.clipA = clip;
            out.segTime = t;
            out.segDur = dur;
            out.arc = arc;

            const uint32_t h2 = hashU32(seed * 9781u + (seg + 1u) * 6271u + 0x51ed270bu);
            const float pick2 = static_cast<float>(h2 & 0xFFFFu) / 65536.0f * sum;
            uint32_t next = 0;
            float cw2 = weights[0];
            if (pick2 >= cw2) { next = 1; cw2 += weights[1]; }
            if (pick2 >= cw2) { next = 2; cw2 += weights[2]; }
            if (pick2 >= cw2) { next = 3; }
            out.clipB = next;
            const float window = std::min(0.35f, dur * 0.4f);
            float b = dur - t < window ? 1.0f - (dur - t) / window : 0.0f;
            out.blend = b * b * (3.0f - 2.0f * b);
            return out;
        }
        arc += speed[clip] * dur;
        t -= dur;
        ++seg;
    }
}

// clip 编号约定与 tools/blender/build_fauna.py / Resources/Fauna/fauna.bin 一致
constexpr uint32_t kFishDart = 1u;
constexpr uint32_t kBirdGlideTurn = 3u;
constexpr uint32_t kBirdFlapFast = 2u;
constexpr uint32_t kDeerRun = 3u;

} // namespace

void World::clearProbe()
{
    heightSampler_.index.reset();
    basins_.clear();
    terrainSignature_ = 0;
    probeValid_ = false;
    waterLevel_ = 0.0f;
    instances_.clear();
    for (KindBatch& batch : batches_)
        batch = KindBatch{};
}

void World::buildProbe(const entt::registry& registry, const EngineSettings& settings, uint64_t terrainSignature)
{
    heightSampler_.build(registry);
    if (heightSampler_.empty())
    {
        clearProbe();
        return;
    }

    pond::Params pondParams;
    pondParams.count = settings.pondsCount;
    pondParams.minRadius = settings.pondsMinRadius;
    pondParams.maxRadius = settings.pondsMaxRadius;
    pondParams.maxDepth = settings.pondsMaxDepth;
    pondParams.seed = settings.pondsSeed;
    pondParams.waterLevel = settings.waterLevel;

    glm::vec4 bounds(1e30f, 1e30f, -1e30f, -1e30f);
    for (const VegetationHeightSampler::Surface& surface : heightSampler_.index->surfaces)
    {
        bounds.x = std::min(bounds.x, surface.center.x - surface.boundRadius);
        bounds.y = std::min(bounds.y, surface.center.z - surface.boundRadius);
        bounds.z = std::max(bounds.z, surface.center.x + surface.boundRadius);
        bounds.w = std::max(bounds.w, surface.center.z + surface.boundRadius);
    }
    pondParams.bounds = bounds;

    basins_.clear();
    pond::findBasins(
        pondParams,
        [this](float wx, float wz, float& h) { return heightSampler_.sample(wx, wz, h); },
        basins_);

    terrainSignature_ = terrainSignature;
    waterLevel_ = settings.waterLevel;
    probeValid_ = true;
}

void World::update(float time, const Params& params)
{
    instances_.clear();
    for (KindBatch& batch : batches_)
        batch = KindBatch{};
    if (!probeValid_ || !heightSampler_.index)
        return;

    // ---------------- 鱼群：相机附近最近的若干湖，每湖一群 ----------------
    if (params.fishSchools > 0.0f && !basins_.empty())
    {
        std::vector<std::pair<float, size_t>> near;
        near.reserve(basins_.size());
        for (size_t i = 0; i < basins_.size(); ++i)
        {
            const pond::Basin& basin = basins_[i];
            if (basin.radius < 7.0f || basin.depth < 0.6f)
                continue;
            const float d = glm::length(
                glm::vec2(static_cast<float>(basin.center.x), static_cast<float>(basin.center.y)) -
                glm::vec2(params.cameraPos.x, params.cameraPos.z));
            if (d > params.fishRange)
                continue;
            near.push_back({ d, i });
        }
        std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

        batches_[kKindFish].firstInstance = static_cast<uint32_t>(instances_.size());
        const uint32_t schoolTarget = static_cast<uint32_t>(std::min(std::max(params.fishSchools, 0.0f), 16.0f));
        // 鱼的行为段：0 巡游 / 1 冲刺 / 2 悬停 / 3 缓游
        static const float kFishWeights[4] = { 0.54f, 0.12f, 0.22f, 0.12f };
        static const float kFishDurMin[4] = { 1.8f, 0.6f, 2.0f, 1.2f };
        static const float kFishDurMax[4] = { 3.6f, 1.2f, 3.4f, 2.0f };
        static const float kFishSpeed[4] = { 0.45f, 1.90f, 0.06f, 0.22f };
        for (uint32_t s = 0; s < schoolTarget && s < near.size(); ++s)
        {
            const pond::Basin& basin = basins_[near[s].second];
            const float cxBase = static_cast<float>(basin.center.x);
            const float czBase = static_cast<float>(basin.center.y);
            const uint32_t seed = 1337u + static_cast<uint32_t>(near[s].second) * 97u;
            const uint32_t fishCount = 4u + (hashU32(seed) % 5u);
            const float ringR = std::max(2.5f, std::min(basin.radius * 0.60f, basin.boundaryMax * 0.55f));

            for (uint32_t j = 0; j < fishCount; ++j)
            {
                const float ang0 = hash01(seed, j, 1u) * 2.0f * kPi;
                const float turn = hash01(seed, j, 4u) < 0.5f ? 1.0f : -1.0f;
                const float ring = ringR * (0.55f + 0.45f * hash01(seed, j, 3u));

                const BehaviorPick bp = pickBehavior(seed * 131u + j * 977u + 17u, time, kFishWeights, kFishDurMin, kFishDurMax, kFishSpeed);
                const float travel = bp.arc + kFishSpeed[bp.clipA] * bp.segTime;
                const float a = ang0 + turn * travel / std::max(ring, 0.5f);
                const float px = cxBase + std::cos(a) * ring;
                const float pz = czBase + std::sin(a) * ring;

                // 鱼贴着水面下游动
                float y = basin.level - 0.20f - 0.30f * hash01(seed, j, 5u);
                float pitch = 0.0f;
                uint32_t clipA = bp.clipA;
                uint32_t clipB = bp.clipB;
                float blend = bp.blend;

                // 偶尔跃出水面：抛物线弧线 + 抬头/低头俯仰（用冲刺姿态）
                const float jumpPeriod = 5.5f + 4.5f * hash01(seed, j, 12u);
                const float jumpT = std::fmod(time + hash01(seed, j, 6u) * jumpPeriod, jumpPeriod);
                if (jumpT < 0.85f)
                {
                    const float p = jumpT / 0.85f;
                    y = basin.level - 0.28f + 1.12f * std::sin(p * kPi);
                    pitch = -0.80f * std::cos(p * kPi);
                    clipA = kFishDart;
                    clipB = kFishDart;
                    blend = 0.0f;
                }

                const float dirX = -std::sin(a) * turn;
                const float dirZ = std::cos(a) * turn;
                Instance inst;
                inst.posScale = glm::vec4(px, y, pz, 0.85f + 0.55f * hash01(seed, j, 7u));
                inst.yawPhase = glm::vec4(std::atan2(dirX, dirZ), hash01(seed, j, 8u),
                                          static_cast<float>(clipA), static_cast<float>(clipB));
                static const glm::vec3 kFishTints[4] = {
                    { 0.98f, 0.55f, 0.28f }, { 0.80f, 0.82f, 0.84f }, { 0.34f, 0.50f, 0.56f }, { 1.05f, 0.78f, 0.36f }
                };
                const glm::vec3 tint = kFishTints[(seed >> 3) & 3u] * (0.85f + 0.30f * hash01(seed, j, 9u));
                inst.colorMix = glm::vec4(tint, 0.18f);
                inst.anim = glm::vec4(1.0f, 0.0f, pitch, blend);
                instances_.push_back(inst);
            }
        }
        batches_[kKindFish].instanceCount = static_cast<uint32_t>(instances_.size()) - batches_[kKindFish].firstInstance;
    }

    // ---------------- 鸟群：盘旋在离相机较近的湖泊上空 ----------------
    if (params.flocks > 0.0f && !basins_.empty())
    {
        std::vector<std::pair<float, size_t>> cand;
        cand.reserve(basins_.size());
        for (size_t i = 0; i < basins_.size(); ++i)
        {
            const pond::Basin& basin = basins_[i];
            if (basin.radius < 9.0f)
                continue;
            const float d = glm::length(
                glm::vec2(static_cast<float>(basin.center.x), static_cast<float>(basin.center.y)) -
                glm::vec2(params.cameraPos.x, params.cameraPos.z));
            if (d > params.birdRange)
                continue;
            const float rank = d + 60.0f * hash01(2024u, static_cast<uint32_t>(i), 11u) - 2.2f * basin.radius;
            cand.push_back({ rank, i });
        }
        std::sort(cand.begin(), cand.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

        batches_[kKindBird].firstInstance = static_cast<uint32_t>(instances_.size());
        const uint32_t flockTarget = static_cast<uint32_t>(std::min(std::max(params.flocks, 0.0f), 6.0f));
        // 整群共享行为段：0 振翅 / 1 滑翔 / 2 加速振翅 / 3 侧倾转弯
        static const float kBirdWeights[4] = { 0.30f, 0.38f, 0.12f, 0.20f };
        static const float kBirdDurMin[4] = { 1.2f, 2.2f, 0.8f, 1.6f };
        static const float kBirdDurMax[4] = { 2.8f, 4.6f, 1.6f, 3.2f };
        static const float kBirdSpeed[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        for (uint32_t f = 0; f < flockTarget && f < cand.size(); ++f)
        {
            const pond::Basin& basin = basins_[cand[f].second];
            const float cxBase = static_cast<float>(basin.center.x);
            const float czBase = static_cast<float>(basin.center.y);
            const uint32_t seed = 4242u + static_cast<uint32_t>(cand[f].second) * 131u;
            const float orbitR = std::max(basin.radius * 1.15f + 14.0f, 36.0f) + 12.0f * hash01(seed, 0u, 1u);
            const float dir = hash01(seed, 0u, 2u) < 0.5f ? 1.0f : -1.0f;
            const float orbitSpeed = dir * (0.09f + 0.06f * hash01(seed, 0u, 3u));
            const float baseAlt = 6.0f + 7.0f * hash01(seed, 0u, 4u);
            const float centreA = time * orbitSpeed + hash01(seed, 0u, 5u) * 2.0f * kPi;
            const uint32_t n = 4u + (hashU32(seed) % 4u);

            const BehaviorPick bp = pickBehavior(seed * 733u + 29u, time, kBirdWeights, kBirdDurMin, kBirdDurMax, kBirdSpeed);
            const bool turning = bp.clipA == kBirdGlideTurn || bp.clipB == kBirdGlideTurn;
            const float turnWeight = bp.clipA == kBirdGlideTurn ? 1.0f : (bp.clipB == kBirdGlideTurn ? bp.blend : 0.0f);
            const float roll = turning ? 0.36f * dir * turnWeight : 0.0f;
            const float climb = bp.clipA == kBirdFlapFast ? 1.6f * std::sin(std::min(bp.segTime / std::max(bp.segDur, 0.01f), 1.0f) * kPi) : 0.0f;

            for (uint32_t j = 0; j < n; ++j)
            {
                const float rj = orbitR * (0.72f + 0.56f * hash01(seed, j, 6u));
                const float aj = centreA + static_cast<float>(j) * 0.26f * dir + 0.5f * hash01(seed, j, 7u);
                const float px = cxBase + std::cos(aj) * rj;
                const float pz = czBase + std::sin(aj) * rj;
                const float py = basin.level + baseAlt + climb + 2.6f * std::sin(time * 0.3f + static_cast<float>(j) * 1.7f) +
                                 1.6f * hash01(seed, j, 8u);
                const float dirX = -std::sin(aj) * dir;
                const float dirZ = std::cos(aj) * dir;

                Instance inst;
                inst.posScale = glm::vec4(px, py, pz, 0.80f + 0.60f * hash01(seed, j, 9u));
                inst.yawPhase = glm::vec4(std::atan2(dirX, dirZ), hash01(seed, j, 10u),
                                          static_cast<float>(bp.clipA), static_cast<float>(bp.clipB));
                const bool pale = hash01(seed, j, 11u) > 0.55f;
                const glm::vec3 tint = pale ? glm::vec3(1.04f, 1.02f, 0.98f) : glm::vec3(0.44f, 0.42f, 0.40f);
                inst.colorMix = glm::vec4(tint, 0.0f);
                inst.anim = glm::vec4(1.0f, roll, 0.0f, bp.blend);
                instances_.push_back(inst);
            }
        }
        batches_[kKindBird].instanceCount = static_cast<uint32_t>(instances_.size()) - batches_[kKindBird].firstInstance;
    }

    // ---------------- 野兔：64 m 格哈希散布，坐/吃/警觉/蹦跳绕小圈 ----------------
    {
        batches_[kKindRabbit].firstInstance = static_cast<uint32_t>(instances_.size());
        const int32_t camCellX = static_cast<int32_t>(std::floor(params.cameraPos.x / kRabbitCell));
        const int32_t camCellZ = static_cast<int32_t>(std::floor(params.cameraPos.z / kRabbitCell));
        const int32_t span = static_cast<int32_t>(std::ceil(params.landRange / kRabbitCell));
        // 0 坐 / 1 蹦跳 / 2 啃食 / 3 警觉
        static const float kRabbitWeights[4] = { 0.26f, 0.28f, 0.30f, 0.16f };
        static const float kRabbitDurMin[4] = { 1.6f, 1.4f, 1.6f, 1.0f };
        static const float kRabbitDurMax[4] = { 3.4f, 1.4f, 3.6f, 2.2f };
        static const float kRabbitSpeed[4] = { 0.0f, 1.00f, 0.0f, 0.0f };
        for (int32_t dz = -span; dz <= span; ++dz)
        {
            for (int32_t dx = -span; dx <= span; ++dx)
            {
                const int32_t ix = camCellX + dx;
                const int32_t iz = camCellZ + dz;
                const uint32_t cxi = static_cast<uint32_t>(ix);
                const uint32_t czi = static_cast<uint32_t>(iz);
                const float h = hash01(7177u, cxi * 73856093u ^ czi * 19349663u, 21u);
                if (h > std::min(params.rabbitPerCell * 0.34f, 1.0f))
                    continue;
                const float wx = (static_cast<float>(ix) + hash01(0x9e37u, czi, 22u)) * kRabbitCell;
                const float wz = (static_cast<float>(iz) + hash01(0x51edu, cxi, 23u)) * kRabbitCell;
                const float ddx = wx - params.cameraPos.x;
                const float ddz = wz - params.cameraPos.z;
                if (ddx * ddx + ddz * ddz > params.landRange * params.landRange)
                    continue;
                float g = 0.0f;
                if (!heightSampler_.sample(wx, wz, g))
                    continue;
                float gx1 = g, gx2 = g, gz1 = g, gz2 = g;
                if (!heightSampler_.sample(wx + 1.5f, wz, gx1) || !heightSampler_.sample(wx - 1.5f, wz, gx2) ||
                    !heightSampler_.sample(wx, wz + 1.5f, gz1) || !heightSampler_.sample(wx, wz - 1.5f, gz2))
                    continue;
                const float slope = std::max(std::abs(gx1 - gx2), std::abs(gz1 - gz2)) / 3.0f;
                if (slope > 0.42f || g < waterLevel_ + 0.7f)
                    continue;
                if (pond::insidePond(basins_, wx, wz, g, 2.0f))
                    continue;

                const float ph = hash01(0xabcdu, cxi, czi);
                const float loopR = 1.8f + 2.2f * hash01(0x1234u, cxi, czi);
                const float dir = hash01(0x4321u, cxi, czi) < 0.5f ? 1.0f : -1.0f;
                const float a0 = ph * 2.0f * kPi;
                const BehaviorPick bp = pickBehavior((cxi * 73856093u) ^ (czi * 19349663u) ^ 0x5bd1e995u, time,
                                                     kRabbitWeights, kRabbitDurMin, kRabbitDurMax, kRabbitSpeed);
                const float travel = bp.arc + kRabbitSpeed[bp.clipA] * bp.segTime;
                const float a = a0 + dir * travel / loopR;
                const float px = wx + std::cos(a) * loopR;
                const float pz = wz + std::sin(a) * loopR;
                float gy = g;
                if (!heightSampler_.sample(px, pz, gy))
                    gy = g;

                Instance inst;
                inst.posScale = glm::vec4(px, gy, pz, 0.85f + 0.35f * hash01(0x55aau, cxi, czi));
                inst.yawPhase = glm::vec4(std::atan2(-std::sin(a) * dir, std::cos(a) * dir), hash01(0x77bbu, cxi, czi),
                                          static_cast<float>(bp.clipA), static_cast<float>(bp.clipB));
                const float ct = hash01(0x99ccu, cxi, czi);
                const glm::vec3 tint = ct < 0.55f ? glm::vec3(1.00f, 0.96f, 0.90f)
                                                  : (ct < 0.85f ? glm::vec3(0.72f, 0.74f, 0.78f) : glm::vec3(1.22f, 1.15f, 1.05f));
                inst.colorMix = glm::vec4(tint, 0.0f);
                inst.anim = glm::vec4(1.0f, 0.0f, 0.0f, bp.blend);
                instances_.push_back(inst);
            }
        }
        batches_[kKindRabbit].instanceCount = static_cast<uint32_t>(instances_.size()) - batches_[kKindRabbit].firstInstance;
    }

    // ---------------- 鹿：128 m 格哈希散布，吃草/漫步/警觉/奔跑绕大圈 ----------------
    {
        batches_[kKindDeer].firstInstance = static_cast<uint32_t>(instances_.size());
        const int32_t camCellX = static_cast<int32_t>(std::floor(params.cameraPos.x / kDeerCell));
        const int32_t camCellZ = static_cast<int32_t>(std::floor(params.cameraPos.z / kDeerCell));
        const int32_t span = static_cast<int32_t>(std::ceil(params.landRange / kDeerCell));
        // 0 吃草 / 1 漫步 / 2 警觉 / 3 奔跑
        static const float kDeerWeights[4] = { 0.44f, 0.28f, 0.14f, 0.14f };
        static const float kDeerDurMin[4] = { 2.4f, 2.0f, 1.4f, 1.2f };
        static const float kDeerDurMax[4] = { 5.4f, 4.0f, 2.6f, 2.0f };
        static const float kDeerSpeed[4] = { 0.0f, 0.55f, 0.0f, 2.60f };
        for (int32_t dz = -span; dz <= span; ++dz)
        {
            for (int32_t dx = -span; dx <= span; ++dx)
            {
                const int32_t ix = camCellX + dx;
                const int32_t iz = camCellZ + dz;
                const uint32_t cxi = static_cast<uint32_t>(ix);
                const uint32_t czi = static_cast<uint32_t>(iz);
                const float h = hash01(8188u, cxi * 73856093u ^ czi * 19349663u, 31u);
                if (h > std::min(params.deerPerCell * 0.45f, 0.92f))
                    continue;
                const float wx = (static_cast<float>(ix) + hash01(0x7a11u, czi, 32u)) * kDeerCell;
                const float wz = (static_cast<float>(iz) + hash01(0x3c22u, cxi, 33u)) * kDeerCell;
                const float ddx = wx - params.cameraPos.x;
                const float ddz = wz - params.cameraPos.z;
                if (ddx * ddx + ddz * ddz > params.landRange * params.landRange)
                    continue;
                float g = 0.0f;
                if (!heightSampler_.sample(wx, wz, g))
                    continue;
                float gx1 = g, gx2 = g, gz1 = g, gz2 = g;
                if (!heightSampler_.sample(wx + 2.5f, wz, gx1) || !heightSampler_.sample(wx - 2.5f, wz, gx2) ||
                    !heightSampler_.sample(wx, wz + 2.5f, gz1) || !heightSampler_.sample(wx, wz - 2.5f, gz2))
                    continue;
                const float slope = std::max(std::abs(gx1 - gx2), std::abs(gz1 - gz2)) / 5.0f;
                if (slope > 0.38f || g < waterLevel_ + 1.0f)
                    continue;
                if (pond::insidePond(basins_, wx, wz, g, 3.0f))
                    continue;

                const float ph = hash01(0xdef1u, cxi, czi);
                const float loopR = 3.0f + 4.0f * hash01(0x2345u, cxi, czi);
                const float turn = ph > 0.5f ? 1.0f : -1.0f;
                const float a0 = ph * 2.0f * kPi;
                const BehaviorPick bp = pickBehavior((cxi * 73856093u) ^ (czi * 19349663u) ^ 0x1b873593u, time,
                                                     kDeerWeights, kDeerDurMin, kDeerDurMax, kDeerSpeed);
                const float travel = bp.arc + kDeerSpeed[bp.clipA] * bp.segTime;
                const float a = a0 + turn * travel / loopR;
                const float px = wx + std::cos(a) * loopR;
                const float pz = wz + std::sin(a) * loopR;
                float gy = g;
                if (!heightSampler_.sample(px, pz, gy))
                    gy = g;

                Instance inst;
                inst.posScale = glm::vec4(px, gy, pz, 0.72f + 0.22f * hash01(0x88ddu, cxi, czi));
                const float dirX = -std::sin(a) * turn;
                const float dirZ = std::cos(a) * turn;
                inst.yawPhase = glm::vec4(std::atan2(dirX, dirZ), hash01(0xaeeeu, cxi, czi),
                                          static_cast<float>(bp.clipA), static_cast<float>(bp.clipB));
                const float ct = hash01(0xbfffu, cxi, czi);
                const glm::vec3 tint = ct < 0.5f ? glm::vec3(1.00f, 0.95f, 0.88f)
                                                 : (ct < 0.82f ? glm::vec3(0.86f, 0.80f, 0.74f) : glm::vec3(1.16f, 1.08f, 0.96f));
                inst.colorMix = glm::vec4(tint, 0.0f);
                inst.anim = glm::vec4(bp.clipA == kDeerRun ? 1.12f : 1.0f, 0.0f, 0.0f, bp.blend);
                instances_.push_back(inst);
            }
        }
        batches_[kKindDeer].instanceCount = static_cast<uint32_t>(instances_.size()) - batches_[kKindDeer].firstInstance;
    }
}

} // namespace fauna
