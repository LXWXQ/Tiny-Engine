#include <iostream>
#include "Gameplay/Gameplay.h"

#include "Core/FrameInfo.h"
#include "Render/ClimateZone.h"
#include "Render/TerrainSignature.h"
#include "Scene/Components.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Scene.h"

#include <algorithm>
#include <cmath>

namespace gameplay
{

namespace
{

float hash01(uint32_t a, uint32_t b)
{
    uint32_t h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u) * 0x85ebca6bu;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return static_cast<float>(h & 0xffffffu) / 16777216.0f;
}

const char* kSpeciesName[Gameplay::kSpeciesCount] = { "Fish school", "Birds", "Rabbit", "Deer", "Fireflies" };

constexpr float kSpeciesReach[Gameplay::kSpeciesCount] = { 14.0f, 55.0f, 22.0f, 34.0f, 0.0f };
constexpr float kOrbPickupRadius = 2.4f;
constexpr float kToastSeconds = 3.4f;

} // namespace

void Gameplay::initialize(Scene& scene)
{
    collectibles.clear();
    zones.clear();
    collectedOrbs = 0;
    visitedZones = 0;
    for (bool& flag : seen)
        flag = false;
    finished = false;
    toast.clear();
    toastTimer = 0.0f;
    terrainSignature = 0;
    refreshZones(scene);
}

void Gameplay::say(const std::string& text)
{
    toast = text;
    toastTimer = kToastSeconds;
}

void Gameplay::refreshZones(Scene& scene)
{
    zones.clear();
    visitedZones = 0;
    auto view = scene.getRegistry().view<scene::ClimateZoneComponent, WorldTransformComponent>();
    for (auto entity : view)
    {
        const auto& zone = view.get<scene::ClimateZoneComponent>(entity);
        if (!zone.enabled)
            continue;
        const glm::mat4 world = view.get<WorldTransformComponent>(entity).matrix * zone.placementMatrix();
        Zone entry;
        entry.center = glm::vec3(world[3]);
        entry.worldToLocal = glm::inverse(world);
        entry.extents = glm::max(zone.size * 0.5f, glm::vec3(1e-4f));
        entry.reach = std::max(zone.blendRadius, 0.0f);
        entry.preset = zone.preset;
        entry.visited = false;
        zones.push_back(entry);
    }
}

void Gameplay::rebuildCollectibles(Scene& scene)
{
    (void)scene;
    collectibles.clear();
    collectedOrbs = 0;
    const auto& basins = fauna.basins();
    if (basins.empty() || !fauna.probeValid())
        return;

    // 按「离当前视点（运行时即玩家出生点附近）的湖心距离」排序：最近的湖优先放光点，
    // 保证开局所在的湖畔就有可收集的自然光点，其余散布在周围的湖泊岸边。
    std::vector<std::pair<float, size_t>> order;
    order.reserve(basins.size());
    for (size_t i = 0; i < basins.size(); ++i)
    {
        const pond::Basin& basin = basins[i];
        if (basin.radius < 6.0f)
            continue;
        const float dx = static_cast<float>(basin.center.x) - viewPos.x;
        const float dz = static_cast<float>(basin.center.y) - viewPos.z;
        order.push_back({ dx * dx + dz * dz, i });
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    const size_t limit = std::min<size_t>(order.size(), 24);
    for (size_t k = 0; k < limit; ++k)
    {
        const size_t index = order[k].second;
        const pond::Basin& basin = basins[index];
        const float angle = hash01(static_cast<uint32_t>(index), 1u) * 6.2831853f;
        const float shore = std::max(basin.boundaryMax * 0.92f, basin.radius * 0.65f) + 1.6f;
        const float x = basin.center.x + std::cos(angle) * shore;
        const float z = basin.center.y + std::sin(angle) * shore;
        float ground = basin.level;
        if (!fauna.heightSampler().sample(x, z, ground))
            ground = basin.level;
        Collectible orb;
        orb.position = glm::vec3(x, std::max(ground, basin.level - 0.2f) + 1.15f, z);
        orb.phase = hash01(static_cast<uint32_t>(index), 7u) * 6.2831853f;
        orb.collected = false;
        collectibles.push_back(orb);
    }
    if (!collectibles.empty())
    {
        const Collectible& first = collectibles.front();
        std::cout << "[Gameplay] collectibles=" << collectibles.size()
                  << " nearest=(" << first.position.x << "," << first.position.y << "," << first.position.z
                  << ")" << std::endl;
    }
}

void Gameplay::updateAmbient(Scene& scene, const glm::vec3& cameraPos, float time, float windSpeed)
{
    clock = time;
    wind = windSpeed;
    viewPos = cameraPos;

    const uint64_t signature = render::terrainWorldSignature(scene.getRegistry());
    if (signature != terrainSignature || !fauna.probeValid())
    {
        terrainSignature = signature;
        fauna.buildProbe(scene.getRegistry(), scene.getSettings(), signature);
        refreshZones(scene);
        if (fauna.probeValid())
            rebuildCollectibles(scene);
    }

    if (fauna.probeValid())
    {
        fauna::World::Params params;
        params.cameraPos = cameraPos;
        fauna.update(time, params);
    }
}

void Gameplay::resetProgress(Scene& scene, const glm::vec3& playerPos)
{
    (void)playerPos;
    for (Collectible& orb : collectibles)
        orb.collected = false;
    collectedOrbs = 0;
    for (Zone& zone : zones)
        zone.visited = false;
    visitedZones = 0;
    for (bool& flag : seen)
        flag = false;
    finished = false;
    toast.clear();
    toastTimer = 0.0f;
    if (zones.empty())
        refreshZones(scene);
}

void Gameplay::updateRuntime(Scene& scene, const glm::vec3& playerPos, float dt)
{
    (void)scene;
    if (toastTimer > 0.0f)
    {
        toastTimer -= dt;
        if (toastTimer <= 0.0f)
            toast.clear();
    }
    if (!runtimeActive)
        return;

    const glm::vec3 bodyPos = playerPos + glm::vec3(0.0f, 0.9f, 0.0f);

    // 1) 自然光点：走近即收集。
    for (Collectible& orb : collectibles)
    {
        if (orb.collected)
            continue;
        const glm::vec3 delta = orb.position - bodyPos;
        if (glm::dot(delta, delta) <= kOrbPickupRadius * kOrbPickupRadius)
        {
            orb.collected = true;
            ++collectedOrbs;
            say("Collected light " + std::to_string(collectedOrbs) + "/" + std::to_string(collectibles.size()));
        }
    }

    // 2) 气候带：走进区域即探访；夏夜萤火虫带同时算作观察到萤火虫。
    for (Zone& zone : zones)
    {
        if (zone.visited)
            continue;
        const glm::vec3 local = glm::vec3(zone.worldToLocal * glm::vec4(bodyPos, 1.0f));
        const glm::vec3 distance = zone.extents - glm::abs(local);
        if (distance.x >= 0.0f && distance.y >= 0.0f && distance.z >= 0.0f)
        {
            zone.visited = true;
            ++visitedZones;
            const char* label = render::climatePresetLabel(zone.preset);
            std::string text = "Entered zone: ";
            text += label != nullptr ? label : "climate";
            if (zone.preset == 3)
            {
                if (!seen[kSpeciesFirefly])
                {
                    seen[kSpeciesFirefly] = true;
                    text += "  (fireflies spotted)";
                }
            }
            say(text);
        }
    }

    // 3) 生灵图鉴：靠近对应生灵的第一个实例即算观察到。
    const std::vector<fauna::Instance>& instances = fauna.instances();
    for (uint32_t kind = 0; kind < 4; ++kind)
    {
        if (seen[kind])
            continue;
        const fauna::KindBatch& batch = fauna.batch(kind);
        const float limit = kSpeciesReach[kind] * kSpeciesReach[kind];
        for (uint32_t i = 0; i < batch.instanceCount; ++i)
        {
            const size_t at = static_cast<size_t>(batch.firstInstance) + i;
            if (at >= instances.size())
                break;
            const glm::vec3 delta = glm::vec3(instances[at].posScale) - bodyPos;
            if (glm::dot(delta, delta) <= limit)
            {
                seen[kind] = true;
                say(std::string("Spotted: ") + kSpeciesName[kind]);
                break;
            }
        }
    }

    // 4) 完成判定。
    if (!finished && !collectibles.empty() && !zones.empty())
    {
        bool allSpecies = true;
        for (uint32_t kind = 0; kind < kSpeciesCount; ++kind)
            allSpecies = allSpecies && seen[kind];
        if (collectedOrbs == static_cast<int>(collectibles.size()) && visitedZones == static_cast<int>(zones.size()) && allSpecies)
        {
            finished = true;
            say("Exploration complete: the valley is alive!");
        }
    }
}

void Gameplay::appendOrbInstances(std::vector<OrbInstance>& out, float time) const
{
    for (const Collectible& orb : collectibles)
    {
        if (orb.collected)
            continue;
        const float bob = 0.18f * std::sin(time * 1.6f + orb.phase);
        const float pulse = 0.5f + 0.5f * std::sin(time * 2.4f + orb.phase * 1.7f);
        OrbInstance instance;
        instance.positionSize = glm::vec4(orb.position.x, orb.position.y + bob, orb.position.z, 0.62f + 0.10f * pulse);
        const glm::vec3 tint = glm::mix(glm::vec3(1.0f, 0.78f, 0.36f), glm::vec3(1.0f, 0.93f, 0.62f), pulse) * 0.62f;
        instance.color = glm::vec4(tint, 0.85f);
        out.push_back(instance);
    }
}

} // namespace gameplay