# include "Scene/RockCollision.h"

# include "Core/FrameInfo.h"
# include "Render/TerrainSignature.h"
# include "Scene/Scene.h"

# include <algorithm>
# include <cmath>
# include <cstring>

namespace scene
{
namespace
{

constexpr std::size_t kMaxCachedCells = 192;
constexpr int32_t kMaxRayCells = 64;          // 单条射线最多跨 64 个 64 m 格（4 km）
constexpr float kMinExposedHeight = 0.10f;    // 露出地面不足 10 cm 的石子不参与碰撞

uint64_t rockCellKey(int32_t cx, int32_t cz)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) |
           static_cast<uint64_t>(static_cast<uint32_t>(cz));
}

uint32_t floatBits(float value)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// 与 RockPass 同一套参数（含池塘参数）的签名：任何一项变化都要重建采样器与格子。
uint64_t rockSettingsSignature(const EngineSettings& settings, const rock::Params& params)
{
    uint64_t h = 1469598103934665603ull;
    const auto feed = [&h](uint64_t value)
    {
        h ^= value;
        h *= 1099511628211ull;
    };
    feed(settings.rocksEnabled ? 1u : 0u);
    feed(floatBits(params.density));
    feed(floatBits(params.minScale));
    feed(floatBits(params.maxScale));
    feed(static_cast<uint64_t>(static_cast<uint32_t>(params.seed)));
    feed(floatBits(params.waterLevel));
    feed(settings.pondsEnabled ? 1u : 0u);
    feed(static_cast<uint64_t>(static_cast<uint32_t>(std::max(settings.pondsCount, 0))));
    feed(floatBits(std::max(settings.pondsMinRadius, 1.0f)));
    feed(floatBits(std::max(settings.pondsMaxRadius, std::max(settings.pondsMinRadius, 1.0f))));
    feed(floatBits(std::max(settings.pondsMaxDepth, 0.5f)));
    feed(static_cast<uint64_t>(static_cast<uint32_t>(settings.pondsSeed)));
    return h;
}

} // namespace

bool RockCollisionField::refresh(const entt::registry& registry, const EngineSettings& settings)
{
    rock::Params params;
    params.density = std::max(0.0f, settings.rocksDensity);
    params.minScale = std::max(0.05f, settings.rocksMinScale);
    params.maxScale = std::max(params.minScale, settings.rocksMaxScale);
    params.seed = settings.rocksSeed;
    params.waterLevel = settings.waterLevel;
    rockParams_ = params;

    const bool enabled = settings.rocksEnabled && params.density > 0.0f;
    const uint64_t terrainSignature = render::terrainWorldSignature(registry);
    const uint64_t paramsSignature = rockSettingsSignature(settings, params);
    if (built_ && terrainSignature == terrainSignature_ && paramsSignature == paramsSignature_)
    {
        enabled_ = enabled;
        return enabled_;
    }

    terrainSignature_ = terrainSignature;
    paramsSignature_ = paramsSignature;
    built_ = true;
    enabled_ = enabled;
    cells_.clear();
    basins_.clear();
    heightSampler_.build(registry);

    // 与 RockPass::prepareFrame 相同的池塘盆地：岩石散布时用 insidePond 排除水面里的点。
    if (settings.pondsEnabled && !heightSampler_.empty() && heightSampler_.index)
    {
        pond::Params pondParams;
        pondParams.count = std::max(settings.pondsCount, 0);
        pondParams.minRadius = std::max(settings.pondsMinRadius, 1.0f);
        pondParams.maxRadius = std::max(settings.pondsMaxRadius, pondParams.minRadius);
        pondParams.maxDepth = std::max(settings.pondsMaxDepth, 0.5f);
        pondParams.seed = settings.pondsSeed;
        pondParams.waterLevel = settings.waterLevel;
        glm::vec4 bounds(1e30f, 1e30f, -1e30f, -1e30f);
        for (const auto& surface : heightSampler_.index->surfaces)
        {
            bounds.x = std::min(bounds.x, surface.center.x - surface.boundRadius);
            bounds.y = std::min(bounds.y, surface.center.z - surface.boundRadius);
            bounds.z = std::max(bounds.z, surface.center.x + surface.boundRadius);
            bounds.w = std::max(bounds.w, surface.center.z + surface.boundRadius);
        }
        pondParams.bounds = bounds;
        pond::findBasins(pondParams, [this](float wx, float wz, float& outHeight)
        {
            return heightSampler_.sample(wx, wz, outHeight);
        }, basins_);
    }
    return enabled_;
}

void RockCollisionField::evict()
{
    while (cells_.size() > kMaxCachedCells)
    {
        auto oldest = cells_.begin();
        for (auto it = cells_.begin(); it != cells_.end(); ++it)
        {
            if (it->second.lastUsed < oldest->second.lastUsed)
                oldest = it;
        }
        if (oldest == cells_.end())
            break;
        cells_.erase(oldest);
    }
}

void RockCollisionField::buildCell(int32_t cx, int32_t cz, Cell& cell)
{
    cell.boxes.clear();
    cell.boundsMin = glm::vec3(0.0f);
    cell.boundsMax = glm::vec3(0.0f);
    if (!enabled_ || heightSampler_.empty())
        return;

    std::vector<rock::Instance> instances;
    rock::generateCell(cx, cz, rockParams_,
        [this](float wx, float wz, float& outHeight)
        {
            return heightSampler_.sample(wx, wz, outHeight) &&
                !pond::insidePond(basins_, wx, wz, outHeight);
        },
        instances);

    bool any = false;
    glm::vec3 boundsMin(0.0f);
    glm::vec3 boundsMax(0.0f);
    for (const rock::Instance& instance : instances)
    {
        const uint32_t variant = static_cast<uint32_t>(std::min(
            std::max(instance.color.a, 0.0f), static_cast<float>(rock::kRockVariantCount - 1)));
        const rock::Bounds& bounds = rock::variantBounds(variant);
        const float scale = instance.positionScale.w;
        const glm::vec3 stretch(instance.rotationTint.y, instance.rotationTint.z,
                                instance.rotationTint.w);
        const float yaw = instance.rotationTint.x;

        // 只露出地面不到 kMinExposedHeight 的小石子不挡路（角色 stepHeight 0.5 m，踩上去也看不出）。
        if (bounds.max.y * scale * stretch.y < kMinExposedHeight)
            continue;

        // 与 shaders/rock.vert 完全相同的变换：先逐轴 scale·stretch，再绕 Y 旋转，最后平移。
        const glm::vec3 localMin = bounds.min * scale * stretch;
        const glm::vec3 localMax = bounds.max * scale * stretch;
        const glm::vec3 localCenter = (localMin + localMax) * 0.5f;
        const glm::vec3 localHalf = (localMax - localMin) * 0.5f;
        const float c = std::cos(yaw);
        const float s = std::sin(yaw);
        const glm::vec3 base(instance.positionScale.x, instance.positionScale.y,
                             instance.positionScale.z);
        const glm::vec3 worldCenter(base.x + localCenter.x * c + localCenter.z * s,
                                    base.y + localCenter.y,
                                    base.z - localCenter.x * s + localCenter.z * c);
        const glm::vec3 worldHalf(std::abs(localHalf.x * c) + std::abs(localHalf.z * s),
                                  localHalf.y,
                                  std::abs(localHalf.x * s) + std::abs(localHalf.z * c));

        CollisionBox box;
        box.center = worldCenter;
        box.halfExtents = worldHalf;
        cell.boxes.push_back(box);

        const glm::vec3 boxMin = worldCenter - worldHalf;
        const glm::vec3 boxMax = worldCenter + worldHalf;
        if (!any)
        {
            boundsMin = boxMin;
            boundsMax = boxMax;
            any = true;
        }
        else
        {
            boundsMin = glm::min(boundsMin, boxMin);
            boundsMax = glm::max(boundsMax, boxMax);
        }
    }
    if (any)
    {
        cell.boundsMin = boundsMin;
        cell.boundsMax = boundsMax;
    }
}

RockCollisionField::Cell& RockCollisionField::cellFor(int32_t cx, int32_t cz)
{
    ++clock_;
    const uint64_t key = rockCellKey(cx, cz);
    const auto found = cells_.find(key);
    if (found != cells_.end())
    {
        found->second.lastUsed = clock_;
        return found->second;
    }
    Cell& cell = cells_[key];
    cell.lastUsed = clock_;
    buildCell(cx, cz, cell);
    if (cells_.size() > kMaxCachedCells)
        evict();
    return cell;
}

std::size_t RockCollisionField::collect(const entt::registry& registry,
                                        const EngineSettings& settings,
                                        const glm::vec3& center, const glm::vec3& halfExtents,
                                        CollisionBox* out, std::size_t capacity)
{
    if (out == nullptr || capacity == 0)
        return 0;
    if (!refresh(registry, settings))
        return 0;

    const glm::vec3 lo = center - halfExtents;
    const glm::vec3 hi = center + halfExtents;
    const int32_t minCellX = static_cast<int32_t>(std::floor(lo.x / rock::kCellSize));
    const int32_t maxCellX = static_cast<int32_t>(std::floor(hi.x / rock::kCellSize));
    const int32_t minCellZ = static_cast<int32_t>(std::floor(lo.z / rock::kCellSize));
    const int32_t maxCellZ = static_cast<int32_t>(std::floor(hi.z / rock::kCellSize));

    std::size_t count = 0;
    for (int32_t cz = minCellZ; cz <= maxCellZ && count < capacity; ++cz)
    {
        for (int32_t cx = minCellX; cx <= maxCellX && count < capacity; ++cx)
        {
            const Cell& cell = cellFor(cx, cz);
            if (cell.boxes.empty())
                continue;
            if (cell.boundsMax.x <= lo.x || cell.boundsMin.x >= hi.x ||
                cell.boundsMax.y <= lo.y || cell.boundsMin.y >= hi.y ||
                cell.boundsMax.z <= lo.z || cell.boundsMin.z >= hi.z)
                continue;
            for (const CollisionBox& box : cell.boxes)
            {
                if (count >= capacity)
                    break;
                const glm::vec3 boxMin = box.center - box.halfExtents;
                const glm::vec3 boxMax = box.center + box.halfExtents;
                if (boxMax.x <= lo.x || boxMin.x >= hi.x ||
                    boxMax.y <= lo.y || boxMin.y >= hi.y ||
                    boxMax.z <= lo.z || boxMin.z >= hi.z)
                    continue;
                out[count++] = box;
            }
        }
    }
    return count;
}

bool RockCollisionField::raycast(const entt::registry& registry, const EngineSettings& settings,
                                 const glm::vec3& origin, const glm::vec3& direction,
                                 float maxDistance, glm::vec3& outHitPoint, glm::vec3& outNormal,
                                 float& outDistance)
{
    if (maxDistance <= 0.0f)
        return false;
    const double dx = direction.x;
    const double dy = direction.y;
    const double dz = direction.z;
    if (dx == 0.0 && dy == 0.0 && dz == 0.0)
        return false;
    if (!refresh(registry, settings))
        return false;

    const double cellSize = static_cast<double>(rock::kCellSize);
    const double ox = origin.x;
    const double oy = origin.y;
    const double oz = origin.z;
    const double range = static_cast<double>(maxDistance);

    int32_t cx = static_cast<int32_t>(std::floor(ox / cellSize));
    int32_t cz = static_cast<int32_t>(std::floor(oz / cellSize));
    const int32_t stepX = dx > 0.0 ? 1 : (dx < 0.0 ? -1 : 0);
    const int32_t stepZ = dz > 0.0 ? 1 : (dz < 0.0 ? -1 : 0);

    double tMaxX = 1e30;
    double tMaxZ = 1e30;
    double tDeltaX = 1e30;
    double tDeltaZ = 1e30;
    if (stepX != 0)
    {
        const double boundaryX = (stepX > 0 ? (cx + 1) : cx) * cellSize;
        tMaxX = (boundaryX - ox) / dx;
        tDeltaX = cellSize / std::abs(dx);
    }
    if (stepZ != 0)
    {
        const double boundaryZ = (stepZ > 0 ? (cz + 1) : cz) * cellSize;
        tMaxZ = (boundaryZ - oz) / dz;
        tDeltaZ = cellSize / std::abs(dz);
    }

    const float lengthDir = glm::length(direction);
    const glm::vec3 unitDir = lengthDir > 1e-6f ? direction / lengthDir : direction;

    bool found = false;
    double best = range;
    glm::vec3 bestNormal(0.0f, 1.0f, 0.0f);
    double tEnter = 0.0;
    for (int32_t step = 0; step < kMaxRayCells; ++step)
    {
        if (tEnter > range + 1e-6 || tEnter > best + 1e-6)
            break;

        const Cell& cell = cellFor(cx, cz);
        for (const CollisionBox& box : cell.boxes)
        {
            const glm::dvec3 bmin(box.center.x - box.halfExtents.x, box.center.y - box.halfExtents.y,
                                  box.center.z - box.halfExtents.z);
            const glm::dvec3 bmax(box.center.x + box.halfExtents.x, box.center.y + box.halfExtents.y,
                                  box.center.z + box.halfExtents.z);
            const double o[3] = { ox, oy, oz };
            const double d[3] = { dx, dy, dz };
            double t0 = 0.0;
            double t1 = best;
            int hitAxis = -1;
            bool miss = false;
            for (int axis = 0; axis < 3 && !miss; ++axis)
            {
                if (std::abs(d[axis]) < 1e-9)
                {
                    if (o[axis] < bmin[axis] || o[axis] > bmax[axis])
                        miss = true;
                    continue;
                }
                double ta = (bmin[axis] - o[axis]) / d[axis];
                double tb = (bmax[axis] - o[axis]) / d[axis];
                if (ta > tb)
                    std::swap(ta, tb);
                if (ta > t0)
                {
                    t0 = ta;
                    hitAxis = axis;
                }
                if (tb < t1)
                    t1 = tb;
                if (t0 > t1)
                    miss = true;
            }
            if (miss || t0 > best || t1 < 0.0)
                continue;
            const double tHit = std::max(t0, 0.0);
            if (!found || tHit < best)
            {
                found = true;
                best = tHit;
                if (hitAxis >= 0 && t0 > 0.0)
                {
                    glm::vec3 normal(0.0f);
                    normal[hitAxis] = d[hitAxis] < 0.0 ? 1.0f : -1.0f;
                    bestNormal = normal;
                }
                else
                {
                    bestNormal = -unitDir;   // 起点已在盒内：法线朝射线来向
                }
            }
        }

        if (found && best <= tEnter)
            break;
        if (tMaxX < tMaxZ)
        {
            tEnter = tMaxX;
            tMaxX += tDeltaX;
            cx += stepX;
        }
        else
        {
            tEnter = tMaxZ;
            tMaxZ += tDeltaZ;
            cz += stepZ;
        }
    }

    if (!found)
        return false;
    outDistance = static_cast<float>(best);
    outHitPoint = origin + unitDir * outDistance;
    outNormal = bestNormal;
    return true;
}

} // namespace scene

// ---------------------------------------------------------------------------
// Scene 侧的薄封装：Scene 成员函数（可访问 registry / engineSettings），
// 把查询转发给懒惰创建的 RockCollisionField。
// ---------------------------------------------------------------------------

std::size_t Scene::collectRockBoxes(const glm::vec3& center, const glm::vec3& halfExtents,
                                    scene::CollisionBox* out, std::size_t capacity) const
{
    if (!rockCollision)
        rockCollision = std::make_unique<scene::RockCollisionField>();
    return rockCollision->collect(registry, engineSettings, center, halfExtents, out, capacity);
}

bool Scene::raycastRocks(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
                         glm::vec3& outHitPoint, glm::vec3& outNormal, float& outDistance) const
{
    if (!rockCollision)
        rockCollision = std::make_unique<scene::RockCollisionField>();
    return rockCollision->raycast(registry, engineSettings, origin, direction, maxDistance,
                                  outHitPoint, outNormal, outDistance);
}
