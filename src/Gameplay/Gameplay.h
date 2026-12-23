#pragma once

// ===========================================================================
// 玩法（Gameplay）：让地图"活起来"的轻量目标系统 —— 与生灵模拟共用同一套世界数据。
//
//   * 生灵模拟：持有 fauna::World；每帧把相机位置与时钟交给它，确定性地生成
//     鱼群 / 飞鸟 / 野兔 / 鹿的实例（FaunaPass 负责绘制）；
//   * 自然光点：沿湖岸散布的发光光点（粒子系统的额外实例），角色靠近即可收集；
//   * 气候带：读取场景里的 effects.climateZone 区域，角色走进区域即"探访"，
//     夏夜萤火虫带同时算作观察到萤火虫；
//   * 生灵图鉴：鱼群 / 飞鸟 / 野兔 / 鹿 / 萤火虫，靠近对应生灵即算观察到；
//   * 三项全部完成时给出"探索完成"提示；进度只在运行模式（第三人称）里累计，
//     进入运行模式时重置，HUD 由 EditorLayerRuntime 绘制。
// ===========================================================================

#include "Gameplay/Fauna.h"
#include "Gameplay/Combat.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

class Scene;

namespace gameplay
{

struct OrbInstance
{
    glm::vec4 positionSize{ 0.0f };
    glm::vec4 color{ 0.0f };
};

class Gameplay
{
public:
    enum Species
    {
        kSpeciesFish = 0,
        kSpeciesBird,
        kSpeciesRabbit,
        kSpeciesDeer,
        kSpeciesFirefly,
        kSpeciesCount
    };

    void initialize(Scene& scene);

    // 环境时钟：每帧（任何模式）调用，驱动生灵模拟与光点动画；相机位置决定模拟范围。
    void updateAmbient(Scene& scene, const glm::vec3& cameraPos, float time, float windSpeed);

    void setRuntimeActive(bool active) { runtimeActive = active; }
    bool isRuntimeActive() const { return runtimeActive; }
    void resetProgress(Scene& scene, const glm::vec3& playerPos);
    void updateRuntime(Scene& scene, const glm::vec3& playerPos, float dt);

    void appendOrbInstances(std::vector<OrbInstance>& out, float time) const;
    // 决策 260：枪战模组（F8 运行模式持枪射击 / 敌兵波次）。与探索玩法共用同一时钟与渲染管线。
    Combat& combat() { return combatState; }
    const Combat& combat() const { return combatState; }
    void appendCombatParticles(std::vector<CombatParticle>& out) const { combatState.appendParticles(out); }
    void appendCombatLights(std::vector<CombatLight>& out) const { combatState.appendLights(out); }

    const fauna::World& faunaWorld() const { return fauna; }

    int orbsCollected() const { return collectedOrbs; }
    int orbsTotal() const { return static_cast<int>(collectibles.size()); }
    bool speciesSeen(int species) const { return species >= 0 && species < kSpeciesCount && seen[species]; }
    int zonesVisited() const { return visitedZones; }
    int zonesTotal() const { return static_cast<int>(zones.size()); }
    bool completed() const { return finished; }
    const std::string& toastText() const { return toast; }
    float toastRemaining() const { return toastTimer; }

private:
    struct Collectible
    {
        glm::vec3 position{ 0.0f };
        float phase = 0.0f;
        bool collected = false;
    };

    struct Zone
    {
        glm::vec3 center{ 0.0f };
        glm::mat4 worldToLocal{ 1.0f };
        glm::vec3 extents{ 1.0f };
        float reach = 0.0f;
        int preset = 0;
        bool visited = false;
    };

    void rebuildCollectibles(Scene& scene);
    void refreshZones(Scene& scene);
    void say(const std::string& text);

    fauna::World fauna;
    Combat combatState;
    uint64_t terrainSignature = 0;
    float clock = 0.0f;
    float wind = 0.0f;
    glm::vec3 viewPos{ 0.0f };
    bool runtimeActive = false;

    std::vector<Collectible> collectibles;
    std::vector<Zone> zones;
    int collectedOrbs = 0;
    int visitedZones = 0;
    bool seen[kSpeciesCount]{};
    bool finished = false;
    std::string toast;
    float toastTimer = 0.0f;
};

} // namespace gameplay