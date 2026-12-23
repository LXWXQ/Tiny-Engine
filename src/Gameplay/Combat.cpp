#include "Gameplay/Combat.h"

#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Render/PondGenerator.h"
#include "Scene/Model.h"
#include "Scene/Trace.h"
#include "AssetPaths.h"
#include "Core/CVar.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>

namespace gameplay
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kSwitchSeconds = 0.42f;
constexpr float kEnemyAdvanceSpeed = 2.6f;
constexpr float kEnemyScale = 1.0f;
constexpr float kEngageRange = 16.0f;
// 模型朝向修正：Soldier.glb 的正面朝 -Z（yaw=0 时面朝镜头），而运行时约定 aimYaw 的前向是 +Z
// （forward = (sin yaw, 0, cos yaw)），所以模型要额外转 180° 才背对镜头、面朝准星；敌兵共用同一份骨架。
constexpr float kPlayerModelYawOffsetDeg = 180.0f;
constexpr float kEnemyModelYawOffsetDeg = 180.0f;
constexpr float kHeadshotMultiplier = 2.5f;
// Soldier.glb（Vanguard 装甲）的蒙皮左右镜像：名为 mixamorig:LeftHand 的骨骼在角色解剖学右侧，
// mixamorig:RightHand 在左侧。持枪手用解剖学右手 → 绑到名为 LeftHand 的节点（node 13）。
// 决策 260（持枪 IK）：两条手臂各自的三节骨骼（上臂 / 前臂 / 手）。
// 实测（截图核对）：名为 Left* 的链（节点 11/12/13）在角色解剖学左侧 = 托护木的前手，
// 名为 Right* 的链（节点 35/36/37）在解剖学右侧 = 握把扳机手（后手）。
const char* const kGunHandBone = "mixamorig:RightHand";
const char* const kGunArmBone = "mixamorig:RightArm";
const char* const kGunForeArmBone = "mixamorig:RightForeArm";
const char* const kSupportArmBone = "mixamorig:LeftArm";
const char* const kSupportForeArmBone = "mixamorig:LeftForeArm";
const char* const kSupportHandBone = "mixamorig:LeftHand";

const glm::vec3 kUp(0.0f, 1.0f, 0.0f);
const glm::vec3 kRight(1.0f, 0.0f, 0.0f);
const glm::vec3 kForward(0.0f, 0.0f, 1.0f);

// glTF 加载器把节点几何存在节点局部空间（渲染时由 GeometrySystem 乘
// getNodeWorldMatrix(node)），所以模型在场景里的真实尺寸必须把各子网格的
// 顶点包围盒按所属节点矩阵变换后再合并。
void computeGunBounds(const Model& model, glm::vec3& outMin, glm::vec3& outMax)
{
    // 决策 260（修正）：旧的写法拿「整把枪的模型的合并包围盒」去乘每个子网格的节点矩阵，
    // 对多节点、节点带非单位变换的 GLB（Kar98k 等）会把包围盒放大 20%~50%（长度/高度都不对，
    // 归一化缩放偏小、锚点偏移）。这里改成：各节点自己的局部包围盒 × 节点世界矩阵后合并。
    const auto& nodes = model.getNodes();
    bool any = false;
    if (!nodes.empty())
    {
        for (uint32_t i = 0; i < static_cast<uint32_t>(nodes.size()); ++i)
        {
            glm::vec3 lmin(0.0f);
            glm::vec3 lmax(0.0f);
            if (!model.getNodeBounds(i, lmin, lmax))
                continue;
            const glm::mat4 m = model.getNodeWorldMatrix(i);
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::vec3 p((corner & 1) ? lmax.x : lmin.x,
                                  (corner & 2) ? lmax.y : lmin.y,
                                  (corner & 4) ? lmax.z : lmin.z);
                const glm::vec3 tp = glm::vec3(m * glm::vec4(p, 1.0f));
                if (!any)
                {
                    outMin = outMax = tp;
                    any = true;
                }
                else
                {
                    outMin = glm::min(outMin, tp);
                    outMax = glm::max(outMax, tp);
                }
            }
        }
    }
    if (!any)
    {
        outMin = model.getBoundsMin();
        outMax = model.getBoundsMax();
    }
}

bool raySphere(const glm::vec3& origin, const glm::vec3& dir, const glm::vec3& center,
               float radius, float& tOut)
{
    const glm::vec3 oc = origin - center;
    const float b = glm::dot(oc, dir);
    const float c = glm::dot(oc, oc) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f)
        return false;
    const float sq = std::sqrt(disc);
    float t = -b - sq;
    if (t < 0.2f)
        t = -b + sq;
    if (t < 0.2f)
        return false;
    tOut = t;
    return true;
}

glm::vec3 viewForwardFrom(float yaw, float pitch)
{
    const float cosPitch = std::cos(pitch);
    return glm::vec3(std::sin(yaw) * cosPitch, -std::sin(pitch), std::cos(yaw) * cosPitch);
}

// ---- 决策 260（持枪 IK）小工具：取骨骼世界位置 / 世界旋转、两向量间最短旋转 ----
glm::vec3 posedWorldPos(const Model& model, const glm::mat4& entityWorld, uint32_t node)
{
    return glm::vec3((entityWorld * model.getPosedNodeWorldMatrix(node))[3]);
}

glm::quat posedWorldRot(const Model& model, const glm::mat4& entityWorld, uint32_t node)
{
    // 模型根节点带 0.01 缩放：先把三列归一化成纯旋转再做 quat_cast，否则四元数会带上缩放。
    glm::mat3 basis(entityWorld * model.getPosedNodeWorldMatrix(node));
    for (int c = 0; c < 3; ++c)
        basis[c] = glm::normalize(basis[c]);
    return glm::normalize(glm::quat_cast(basis));
}

glm::quat rotBetween(const glm::vec3& from, const glm::vec3& to)
{
    const float fromLen = glm::length(from);
    const float toLen = glm::length(to);
    if (fromLen < 1e-6f || toLen < 1e-6f)
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    const glm::vec3 a = from / fromLen;
    const glm::vec3 b = to / toLen;
    const float d = glm::dot(a, b);
    if (d > 1.0f - 1e-6f)
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (d < -1.0f + 1e-6f)
    {
        glm::vec3 axis = glm::cross(a, glm::vec3(0.0f, 1.0f, 0.0f));
        if (glm::length(axis) < 1e-4f)
            axis = glm::cross(a, glm::vec3(1.0f, 0.0f, 0.0f));
        return glm::angleAxis(kPi, glm::normalize(axis));
    }
    const glm::vec3 axis = glm::cross(a, b);
    return glm::normalize(glm::quat(1.0f + d, axis.x, axis.y, axis.z));
}
} // namespace

const WeaponSpec& Combat::spec(int index)
{
    // 参数出处见 docs/30-systems/combat.md 的「枪械参数对照表」：
    //   weapon_smg1 / weapon_smg2 / weapon_pistol / weapon_357 / weapon_ar2 等 .cpp 与
    //   svn-master/scripts/weapon_*.txt（clip_size / cycle_time / cone / damage）。
    static const WeaponSpec kSpecs[kWeaponCount] = {
        // 0 汤普森 M1A1 —— 对应 HL2 weapon_smg1（30 发全自动，脚本 clip_size=45）
        { "thompson", "Thompson M1A1", "Models/Weapons/thompson_m1a1_fire.glb", "weapon_smg1",
          "hl2_src/game/server/hl2/weapon_smg1.cpp + scripts/weapon_smg.txt",
          0.81f, -90.0f, 0.02f, 0.02f, 0.07f,
          true, 8.0f, 1, 0.08f, 1.6f, 0.30f, 4.5f, 6.0f,
          45, 225, 1.6f, 70.0f, 0.55f, 0.35f, 9.0f, 0.45f, 0.65f,
          glm::vec3(1.0f, 0.78f, 0.42f), 5.0f },
        // 1 MP40 —— 对应 HL2 weapon_smg2（MP5 替代枪，VECTOR_CONE_10DEGREES 偏大，这里按 1.8° 调）
        { "mp40", "MP40", "Models/Weapons/mp40_fire.glb", "weapon_smg2",
          "hl2_src/game/server/hl2/weapon_smg2.cpp",
          0.63f, 0.0f, 0.02f, 0.02f, 0.07f,
          true, 9.0f, 1, 0.085f, 1.8f, 0.32f, 5.0f, 6.5f,
          32, 192, 1.7f, 60.0f, 0.60f, 0.40f, 9.5f, 0.45f, 0.65f,
          glm::vec3(1.0f, 0.76f, 0.4f), 5.0f },
        // 2 Kar98k —— 栓动步枪，对应 weapon_357 的高单发伤害定位（射速受拉栓限制）
        { "kar98k", "Kar98k", "Models/Weapons/kar98k_fire.glb", "weapon_357",
          "hl2_src/game/server/hl2/weapon_357.cpp（单发高伤害）+ weapon_sniperrifle 定位",
          1.11f, -90.0f, 0.03f, 0.02f, 0.08f,
          false, 85.0f, 1, 1.15f, 0.35f, 1.2f, 2.4f, 4.0f,
          5, 30, 2.4f, 120.0f, 3.8f, 0.8f, 7.0f, 0.35f, 0.6f,
          glm::vec3(1.0f, 0.74f, 0.36f), 7.0f },
        // 3 M1 加兰德 —— 半自动步枪，对应 weapon_ar2 的半自动节奏与伤害定位
        { "m1garand", "M1 Garand", "Models/Weapons/m1garand_fire.glb", "weapon_ar2",
          "hl2_src/game/server/hl2/weapon_ar2.cpp（半自动 + 高单发）",
          1.10f, 90.0f, 0.03f, 0.02f, 0.08f,
          false, 60.0f, 1, 0.28f, 0.6f, 1.0f, 3.0f, 5.0f,
          8, 48, 2.2f, 110.0f, 2.6f, 0.55f, 8.0f, 0.4f, 0.62f,
          glm::vec3(1.0f, 0.75f, 0.38f), 6.5f },
        // 4 莫辛-纳甘 —— 栓动步枪，对应 weapon_sniperrifle
        { "mosin", "Mosin-Nagant", "Models/Weapons/mosin_nagant_fire2.glb", "weapon_sniperrifle",
          "hl2_src/game/server/hl2/weapon_sniperrifle.cpp + svn-master cfg/skill.cfg",
          1.23f, -90.0f, 0.03f, 0.02f, 0.09f,
          false, 95.0f, 1, 1.30f, 0.3f, 1.2f, 2.4f, 4.0f,
          5, 25, 2.6f, 130.0f, 4.2f, 0.9f, 7.0f, 0.35f, 0.6f,
          glm::vec3(1.0f, 0.73f, 0.35f), 7.5f },
        // 5 托卡列夫 TT-33 —— 对应 HL2 weapon_pistol（FASTEST_REFIRE_TIME=0.1）
        { "tokarev", "Tokarev TT-33", "Models/Weapons/tokarev_fire.glb", "weapon_pistol",
          "hl2_src/game/server/hl2/weapon_pistol.cpp（PISTOL_FASTEST_REFIRE_TIME）",
          0.20f, 0.0f, 0.01f, 0.02f, 0.05f,
          false, 14.0f, 1, 0.10f, 1.2f, 1.5f, 6.5f, 8.0f,
          8, 48, 1.5f, 45.0f, 1.9f, 0.6f, 10.0f, 0.5f, 0.7f,
          glm::vec3(1.0f, 0.8f, 0.45f), 4.0f },
    };
    return kSpecs[std::clamp(index, 0, kWeaponCount - 1)];
}

bool Combat::begin(Scene& scene, entt::entity player, const glm::vec3& feet, float yawRad)
{
    end(scene);
    const auto startClock = std::chrono::steady_clock::now();

    playerEntity = player;
    gameOverFlag = false;
    playerHp = kPlayerMaxHp;
    killCount = 0;
    scoreValue = 0;
    waveIndex = 0;
    pendingSpawns = 0;
    spawnTimer = 0.0f;
    waveBreakTimer = 0.0f;
    fireTimer = 0.0f;
    reloadTimer = 0.0f;
    switchTimer = 0.0f;
    bloomDeg = 0.0f;
    viewRecoilPitch = 0.0f;
    viewRecoilYaw = 0.0f;
    kickSlide = 0.0f;
    aimBlend = 0.0f;
    hitMarkerTimer = 0.0f;
    hitMarkerKillFlag = false;
    hurtFlashTimer = 0.0f;
    bannerTimer = 0.0f;
    messageTimer = 0.0f;
    pendingWeapon = -1;
    currentWeapon = 0;
    aimHeldFlag = false;
    enemyAdvancing = false;
    enemyAnimTime = 0.0f;
    aimArmLocalValid = false;
    rng.seed(20261222u);
    effects.clear();
    lights.clear();

    // 决策 260：Soldier.glb 的漫反射贴图本身很暗（1024² JPEG 中位亮度 0.18，线性反照率约 0.02），
    // 在黄昏场景里整个人像剪影；这里把 Soldier 系列材质的 baseColorFactor 提亮 2.4 倍并同步到
    // materialFactors 缓冲，让玩家和敌兵在弱光下仍能看清装备细节。
    {
        MaterialSystem& matSys = scene.getMaterialSystem();
        for (const std::shared_ptr<Material>& mat : matSys.findMaterialsContaining("Soldier.glb"))
        {
            mat->baseColorFactor = glm::min(mat->baseColorFactor * 2.4f, glm::vec4(3.0f, 3.0f, 3.0f, 1.0f));
            if (DescriptorManager* desc = scene.getDescriptorManager();
                desc != nullptr && mat->descriptorSetIndex != kInvalidMaterialSlot)
            {
                desc->updateMaterialFactors(mat->descriptorSetIndex, mat->baseColorFactor,
                                            mat->metallicFactor, mat->roughnessFactor, mat->shaderFlags);
            }
        }
        std::cout << "[Combat] soldier materials brightened | count="
                  << matSys.findMaterialsContaining("Soldier.glb").size() << "\n";
    }

    loadWeapons(scene);

    enemyModel = scene.loadModelAsset(std::string(TINY_RESOURCE_DIR) + "Models/Character/Soldier.glb");
    enemyHandNode = -1;
    enemyIdleClip = -1;
    enemyRunClip = -1;
    if (enemyModel)
    {
        enemyHandNode = enemyModel->findNodeByName(kGunHandBone);
        enemyIdleClip = enemyModel->findAnimation("Idle");
        enemyRunClip = enemyModel->findAnimation("Run");
    }
    enemyGunModel = weapons[0].model;
    enemyGunScale = weapons[0].scale;
    enemyGunAlign = weapons[0].align;
    enemyGunMuzzleLocal = weapons[0].muzzleLocal;
    enemyGunCenterLocal = weapons[0].centerLocal;

    const glm::quat aimQuat = glm::angleAxis(yawRad, kUp);
    // 决策 260：枪体以包围盒中心为握持锚点（GLB 模型原点各不相同，有的偏移近 1 m）。
    const glm::vec3 gunPos = feet + glm::vec3(0.0f, 1.25f, 0.0f) +
        aimQuat * glm::vec3(spec(0).handRight, spec(0).handUp, spec(0).handForward) -
        aimQuat * weapons[0].centerLocal;
    const glm::quat gunRot = aimQuat * weapons[0].align;
    lastGunPos = gunPos;
    lastGunRot = gunRot;

    if (!weapons[0].model)
    {
        std::cerr << "[Combat] no weapon model available; combat disabled\n";
        activeFlag = false;
        return false;
    }
    activeFlag = true;
    // 决策 260：可用 r.combat.weapon 指定初始武器（0..5），默认 Thompson。
    int startWeapon = 0;
    if (const tiny::cvar::Registry* reg = &tiny::cvar::Registry::instance(); reg != nullptr)
        startWeapon = static_cast<int>(reg->getIntOr("r.combat.weapon", 0));
    startWeapon = std::clamp(startWeapon, 0, kWeaponCount - 1);
    if (const tiny::cvar::Registry* reg2 = &tiny::cvar::Registry::instance(); reg2 != nullptr)
        firstPersonFlag = reg2->getIntOr("r.combat.firstPerson", 1) != 0;
    {
        const WeaponSpec& sw = spec(startWeapon);
        const glm::vec3 swPos = feet + glm::vec3(0.0f, 1.25f, 0.0f) +
            aimQuat * glm::vec3(sw.handRight, sw.handUp, sw.handForward) -
            (aimQuat * glm::angleAxis(glm::radians(5.0f), kUp)) * weapons[startWeapon].centerLocal;
        equipWeapon(scene, startWeapon, swPos, aimQuat * glm::angleAxis(glm::radians(5.0f), kUp) * weapons[startWeapon].align);
    }
    nextWave(scene, feet);

    const double ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startClock).count();
    std::cout << "[Combat] begin | weapons=" << kWeaponCount
              << " enemyModel=" << (enemyModel ? 1 : 0)
              << " enemyHandNode=" << enemyHandNode
              << " enemyClips=" << enemyIdleClip << "/" << enemyRunClip
              << " nodes=" << (enemyModel ? enemyModel->getNodes().size() : 0) << " loadMs=" << ms
              << " firstPerson=" << (firstPersonFlag ? 1 : 0) << "\n";
    if (enemyModel)
    {
        for (size_t ni = 0; ni < enemyModel->getNodes().size(); ++ni)
        {
            const std::string& nm = enemyModel->getNodes()[ni].name;
            if (nm.find("Hand") != std::string::npos && nm.find("Index") == std::string::npos && nm.find("Thumb") == std::string::npos && nm.find("Middle") == std::string::npos && nm.find("Ring") == std::string::npos && nm.find("Pinky") == std::string::npos)
                std::cout << "[Combat] handNode[" << ni << "]='" << nm << "'\n";
        }
    }
    return true;
}

bool Combat::nearestLivingEnemy(glm::vec3& outFeet) const
{
    float best = 1e9f;
    bool found = false;
    for (const Enemy& e : enemies)
    {
        if (!e.alive)
            continue;
        const float dx = e.pos.x - lastGunPos.x;
        const float dz = e.pos.z - lastGunPos.z;
        const float d = dx * dx + dz * dz;
        if (d < best)
        {
            best = d;
            outFeet = e.pos;
            found = true;
        }
    }
    return found;
}

void Combat::end(Scene& scene)
{
    clearEnemies(scene);
    for (int i = 0; i < kWeaponCount; ++i)
    {
        if (weapons[i].entity != entt::null && scene.getRegistry().valid(weapons[i].entity))
            scene.destroyEntity(weapons[i].entity);
        weapons[i].entity = entt::null;
        weapons[i].model.reset();
        weapons[i].clip = 0;
        weapons[i].reserve = 0;
    }
    enemyModel.reset();
    enemyGunModel.reset();
    enemyHandNode = -1;
    enemyIdleClip = -1;
    enemyRunClip = -1;
    effects.clear();
    lights.clear();
    activeFlag = false;
    gameOverFlag = false;
    fillLightActive = false;
    playerEntity = entt::null;
    pendingWeapon = -1;
}

void Combat::loadWeapons(Scene& scene)
{
    for (int i = 0; i < kWeaponCount; ++i)
    {
        const WeaponSpec& s = spec(i);
        WeaponRuntime& w = weapons[i];
        w.clip = s.clipSize;
        w.reserve = s.reserveStart;
        w.entity = entt::null;
        w.align = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        w.scale = 1.0f;
        w.centerLocal = glm::vec3(0.0f);
        w.muzzleLocal = glm::vec3(0.0f, 0.0f, 0.5f);
        w.muzzleAim = glm::vec3(0.0f, 0.0f, 0.5f);
        w.model = scene.loadModelAsset(std::string(TINY_RESOURCE_DIR) + s.modelFile);
        if (!w.model)
        {
            std::cerr << "[Combat] weapon model missing | " << s.modelFile << "\n";
            continue;
        }

        glm::vec3 bmin(0.0f);
        glm::vec3 bmax(0.0f);
        computeGunBounds(*w.model, bmin, bmax);
        const glm::vec3 ext = bmax - bmin;
        int axis = 0;
        if (ext.y > ext[axis])
            axis = 1;
        if (ext.z > ext[axis])
            axis = 2;
        const float longest = ext[axis];
        const float scale = s.modelLength / std::max(longest, 1e-4f);
        const glm::quat align = glm::angleAxis(glm::radians(s.modelYawDeg), kUp);
        glm::vec3 muzzleModel = (bmin + bmax) * 0.5f;
        if (s.modelYawDeg < -45.0f)
            muzzleModel.x = bmax.x;
        else if (s.modelYawDeg > 45.0f)
            muzzleModel.x = bmin.x;
        else
            muzzleModel.z = bmax.z;

        // 决策 260：枪体统一以「对齐 + 归一化后的包围盒中心」为锚点（握在手里），
        // 枪口再相对该中心给出偏移；否则原点偏在枪托一侧的 GLB 会被握在半空或埋进手臂。
        const glm::vec3 centerModel = (bmin + bmax) * 0.5f;
        // 决策 260（修正）：centerLocal / muzzleLocal 一律留在「模型空间」——实体的旋转矩阵里已经乘了 align，
        // 旧写法把 align 又烘进 centerLocal，导致 R*centerLocal 被转两次，枪被挪到离锚点两倍包围盒中心的位置。
        w.scale = scale;
        w.align = align;
        w.centerLocal = centerModel * scale;
        w.muzzleLocal = (muzzleModel - centerModel) * scale;
        w.muzzleAim = align * w.muzzleLocal;
        std::cout << "[Combat] weapon loaded | " << i << " " << s.id
                  << " | nodeBbox=(" << ext.x << "," << ext.y << "," << ext.z << ")"
                  << " axis=" << axis
                  << " scale=" << scale
                  << " centerLocal=(" << w.centerLocal.x << "," << w.centerLocal.y << "," << w.centerLocal.z << ")"
                  << " muzzleLocal=(" << w.muzzleLocal.x << "," << w.muzzleLocal.y << "," << w.muzzleLocal.z << ")"
                  << "\n";
    }
}

bool Combat::equipWeapon(Scene& scene, int index, const glm::vec3& gunPos, const glm::quat& gunRot)
{
    if (index < 0 || index >= kWeaponCount)
        return false;

    WeaponRuntime& prev = weapons[currentWeapon];
    if (prev.entity != entt::null && scene.getRegistry().valid(prev.entity))
        scene.destroyEntity(prev.entity);
    prev.entity = entt::null;

    currentWeapon = index;
    WeaponRuntime& w = weapons[index];
    if (w.model)
    {
        w.entity = scene.createModelEntity(std::string("Combat Weapon ") + spec(index).id,
                                           w.model, gunPos, gunRot, glm::vec3(w.scale));
    }
    reloadTimer = 0.0f;
    bloomDeg = 0.0f;
    fireTimer = std::max(fireTimer, 0.15f);
    lastGunPos = gunPos;
    lastGunRot = gunRot;
    std::cout << "[Combat] equip | " << (index + 1) << " " << spec(index).id
              << " clip=" << w.clip << " reserve=" << w.reserve << "\n";
    return w.entity != entt::null;
}

float Combat::currentSpreadDeg() const
{
    const WeaponSpec& ws = spec(currentWeapon);
    return (ws.spreadDeg + bloomDeg) * (1.0f - (1.0f - ws.aimSpreadScale) * aimBlend);
}

float Combat::aimSensitivityScale() const
{
    return 1.0f - (1.0f - spec(currentWeapon).aimSensitivityScale) * aimBlend;
}

float Combat::reloadFraction() const
{
    const float duration = spec(currentWeapon).reloadSeconds;
    if (reloadTimer <= 0.0f || duration <= 1e-4f)
        return 1.0f;
    return glm::clamp(1.0f - reloadTimer / duration, 0.0f, 1.0f);
}

float Combat::switchFraction() const
{
    if (switchTimer <= 0.0f)
        return 1.0f;
    return glm::clamp(1.0f - switchTimer / kSwitchSeconds, 0.0f, 1.0f);
}

void Combat::update(Scene& scene, entt::entity player, const glm::vec3& cameraPos,
                    float aimYaw, float aimPitch, const CombatInput& input, float dt)
{
    if (!activeFlag || dt <= 0.0f)
        return;
    entt::registry& registry = scene.getRegistry();
    if (!registry.valid(player))
        return;
    const float sdt = std::min(dt, 0.1f);
    const TransformComponent* playerTransform = registry.try_get<TransformComponent>(player);
    const glm::vec3 playerFeet = playerTransform ? playerTransform->getTranslation() : cameraPos;
    // 角色补光：第三人称放在玩家右后上方；第一人称（决策 260 修正）放在相机左前上方，
    // 照亮枪身与手套的可见面（枪正对相机的那一面原本背对太阳，会黑成剪影）。
    {
        const glm::quat yawQuat = glm::angleAxis(aimYaw, kUp);
        if (firstPersonFlag)
            fillLightPos = cameraPos - yawQuat * glm::vec3(0.32f, 0.0f, 0.0f) + glm::vec3(0.0f, 0.40f, 0.0f) +
                           yawQuat * glm::vec3(0.0f, 0.0f, 0.85f);
        else
            fillLightPos = playerFeet + glm::vec3(0.0f, 1.55f, 0.0f) +
                           yawQuat * glm::vec3(0.55f, 0.35f, -0.85f);
        fillLightActive = true;
    }

    // ---- 计时器 ----
    if (fireTimer > 0.0f)
        fireTimer = std::max(0.0f, fireTimer - sdt);
    const WeaponSpec& poseSpec = spec(currentWeapon);
    bloomDeg = std::max(0.0f, bloomDeg - poseSpec.bloomRecoverDegPerSec * sdt);
    viewRecoilPitch = std::max(0.0f, viewRecoilPitch - poseSpec.recoilRecoverDegPerSec * sdt);
    const float yawStep = poseSpec.recoilRecoverDegPerSec * 0.6f * sdt;
    if (std::abs(viewRecoilYaw) <= yawStep)
        viewRecoilYaw = 0.0f;
    else
        viewRecoilYaw -= std::copysign(yawStep, viewRecoilYaw);
    kickSlide *= std::exp(-14.0f * sdt);
    hitMarkerTimer = std::max(0.0f, hitMarkerTimer - sdt);
    hurtFlashTimer = std::max(0.0f, hurtFlashTimer - sdt);
    bannerTimer = std::max(0.0f, bannerTimer - sdt);
    messageTimer = std::max(0.0f, messageTimer - sdt);
    aimHeldFlag = input.aimHeld;
    const float aimTarget = aimHeldFlag ? 1.0f : 0.0f;
    aimBlend += (aimTarget - aimBlend) * std::min(1.0f, 12.0f * sdt);
    updateEffects(sdt);

    // ---- 玩家朝向跟随瞄准（第三人称角色正面始终朝准星方向）----
    // 第一人称身体侧转 40°（手枪）→ 62°（长枪）：左肩前送到护木附近，左手才够得到（臂长 0.473 m 的硬约束）；
    // 同时右肩退到相机侧后方，右前臂不会以正面横切画面。第三人称 38°（瞄准 +8°），同样左肩前送、右肩后退
    const float fpWLen = weapons[currentWeapon].muzzleAim.z;
    const float fpReachK = glm::clamp((fpWLen - 0.10f) / 0.30f, 0.0f, 1.0f); // 手枪 0 → 长枪 1
    const float bodyBladeDeg = firstPersonFlag ? (40.0f + 22.0f * fpReachK) : (38.0f + 8.0f * aimBlend);
    if (TransformComponent* pt = registry.try_get<TransformComponent>(player))
        pt->setEuler(glm::vec3(0.0f, aimYaw + glm::radians(kPlayerModelYawOffsetDeg + bodyBladeDeg), 0.0f));

    // ---- 持枪：瞄准空间基准（aimQuat 的 x=右 / y=上 / z=前）----
    const glm::quat aimQuat = glm::angleAxis(aimYaw, kUp) * glm::angleAxis(aimPitch, kRight);
    // 枪身相对瞄准方向略微内收 5°，从越肩机位能多看到一点枪身侧面轮廓。
    glm::quat gunRot = aimQuat * glm::angleAxis(glm::radians(5.0f), kUp) * weapons[currentWeapon].align;
    float reloadPose = 0.0f;
    if (reloadTimer > 0.0f && poseSpec.reloadSeconds > 1e-4f)
    {
        const float t = glm::clamp(1.0f - reloadTimer / poseSpec.reloadSeconds, 0.0f, 1.0f);
        reloadPose = std::sin(t * kPi);
    }
    float switchPose = 0.0f;
    if (switchTimer > 0.0f)
    {
        const float t = glm::clamp(1.0f - switchTimer / kSwitchSeconds, 0.0f, 1.0f);
        switchPose = std::sin(t * kPi);
    }
    if (reloadPose > 0.0f)
    {
        gunRot = gunRot * glm::angleAxis(glm::radians(-52.0f) * reloadPose, kRight) *
                 glm::angleAxis(glm::radians(14.0f) * reloadPose, kUp);
    }
    const float hRight = poseSpec.handRight * (1.0f - 0.65f * aimBlend);
    const float hUp = poseSpec.handUp + 0.055f * aimBlend;
    const float hFwd = poseSpec.handForward + 0.07f * aimBlend;
    // 决策 260（持枪 IK）：枪体「包围盒中心」锚定在玩家胸口前方（瞄准空间）。
    // 与旧的「枪挂在自然下垂的右手上」不同，双手落点由双臂 IK 解出来，枪口始终沿准星。
    // 本引擎世界为左手系（X 右 / Y 上 / Z 前）：角色右肩 = aimQuat * (+X)，也是越肩机位的屏幕右侧。
    const glm::vec3 aimRightV = aimQuat * glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 aimUpV = aimQuat * kUp;
    const glm::vec3 aimFwdV = aimQuat * kForward;
    // 扳机手（后手）在枪体中心后方多远：约 0.30×半长（Thompson 0.12 / Garand 0.165 / Mosin 0.185 / 手枪 0.03）。
    const float triggerBack = glm::clamp(weapons[currentWeapon].muzzleAim.z * 0.30f, 0.02f, 0.20f);
    // 第一人称（决策 260 修正，CF 式）：枪挂在相机（眼睛）前下方偏右，枪托在相机身后、枪口指向准星；
    // 右键瞄准时枪身向屏幕中线收拢。第三人称仍锚在胸口前方。
    glm::vec3 gunCenterWorld;
    if (firstPersonFlag)
    {
        // 锚点以「扳机手手腕」为基准：手腕固定在相机右前方约 0.15 m（右臂可及范围 ~0.18 m，再远手臂会被拉直、
        // 手套被 IK 夹在相机前变成大团），枪体中心再沿枪口方向前移 triggerBack（随枪长变化：手枪 0.03、步枪 0.17）。
        // 右偏 0.14→0.13 m、上下 -0.125→-0.170 m（手枪更靠中间、更贴近准星指向）。
        const float fpX = glm::mix(0.140f, 0.130f, fpReachK);
        const float fpY = glm::mix(-0.125f, -0.170f, fpReachK);
        // fpZ 是「扳机手手腕」到相机的距离：保持在右臂可及范围内（~0.22 m）手套才会落在屏幕底边之外；
        // 枪体中心 = 扳机手腕 + triggerBack（长枪扳机离包围盒中心更远，枪身因此自然更靠前）。
        const float fpZ = glm::mix(0.210f, 0.220f, fpReachK);
        const float r = glm::mix(fpX, 0.045f, aimBlend) + hRight * 0.5f;
        const float u = glm::mix(fpY, -0.100f, aimBlend) + hUp * 0.4f - 0.060f * reloadPose - 0.160f * switchPose;
        const float f = glm::mix(fpZ + triggerBack, fpZ + triggerBack * 0.75f, aimBlend) + hFwd * 0.4f -
                        0.045f * reloadPose;
        gunCenterWorld = cameraPos + aimRightV * r + aimUpV * u + aimFwdV * f;
    }
    else
    {
        // 决策 260 修正三（第三人称持枪重做）：枪托抵右肩窝，枪身沿准星方向向前伸出；
        // 锚点直接用骨架里右肩骨（RightArm）的世界位置：侧身角 38° 后右肩自然后移、左肩前送，左臂才够得到护木。
        glm::vec3 shoulderR = playerFeet + glm::vec3(0.0f, 1.39f, 0.0f) + aimRightV * 0.16f - aimFwdV * 0.10f;
        if (const auto* armAnim = registry.try_get<CharacterAnimationComponent>(player);
            armAnim != nullptr && armAnim->model != nullptr && armAnim->model->isSkinned() &&
            playerTransform != nullptr)
        {
            const int shoulderIdx = armAnim->model->findNodeByName(kGunArmBone);
            if (shoulderIdx >= 0)
            {
                const glm::mat4 shoulderWorld = glm::translate(glm::mat4(1.0f), playerTransform->getTranslation()) *
                    glm::mat4_cast(playerTransform->getOrientation()) *
                    glm::scale(glm::mat4(1.0f), playerTransform->getScale());
                shoulderR = posedWorldPos(*armAnim->model, shoulderWorld, static_cast<uint32_t>(shoulderIdx));
            }
        }
        // 枪托（枪体最后端）比右肩关节略后 0.06 m 压进肩窝 → 包围盒中心在肩前 halfLen - 0.06。
        const float halfLen = 0.5f * poseSpec.modelLength;
        gunCenterWorld = shoulderR + aimRightV * (0.030f + hRight * 0.5f) +
            aimUpV * (0.020f + hUp * 0.5f - 0.075f * reloadPose - 0.18f * switchPose) +
            aimFwdV * (halfLen - 0.06f + hFwd * 0.5f - 0.045f * reloadPose);
    }
    // 前手（护木）在枪体中心前方多远：随枪长变化，手枪几乎与扳机手并拢（第一人称受臂长限制再收短一点）。
    const float foreFwd = firstPersonFlag
        ? glm::clamp(fpWLen * 0.36f, 0.05f, glm::mix(0.05f, 0.09f, fpReachK))
        : glm::clamp(weapons[currentWeapon].muzzleAim.z * 0.15f, 0.03f, 0.10f);
    if (const auto* anim = registry.try_get<CharacterAnimationComponent>(player);
        anim != nullptr && anim->model && anim->model->isSkinned() && playerTransform != nullptr)
    {
        solvePlayerArms(scene, player, aimQuat, gunCenterWorld, foreFwd, triggerBack, 1.0f);
    }

    // 后坐力：枪身沿准星后退 + 枪口上跳；换弹下压 / 切枪下沉由上面的 gunCenterWorld 位移体现。
    gunRot = gunRot * glm::angleAxis(glm::radians(3.2f * kickSlide), kRight);
    const glm::vec3 anchorPos = gunCenterWorld - aimQuat * kForward * (0.035f * kickSlide);
    // 实体原点 = 锚点 - 旋转 × 包围盒中心偏移（GLB 原点各不相同，握持锚点始终是包围盒中心）。
    WeaponRuntime& gunWeapon = weapons[currentWeapon];
    const glm::vec3 gunPos = anchorPos - glm::mat3_cast(gunRot) * gunWeapon.centerLocal;
    lastGunPos = gunPos;
    lastGunRot = gunRot;
    if (gunWeapon.entity != entt::null && registry.valid(gunWeapon.entity))
    {
        TransformComponent& gt = registry.get<TransformComponent>(gunWeapon.entity);
        gt.setTranslation(gunPos);
        gt.setOrientation(gunRot);
        gt.setScale(glm::vec3(gunWeapon.scale));
    }
    // 枪口世界位置：锚点 + 旋转 × 枪口相对包围盒中心的偏移。
    const glm::vec3 muzzleWorld = anchorPos + glm::mat3_cast(gunRot) * gunWeapon.muzzleLocal;

    // ---- 阵亡 ----
    if (gameOverFlag)
    {
        if (input.restartPressed)
            restart(scene, playerFeet);
        return;
    }

    // ---- 切枪 ----
    if (input.switchTo >= 0 && input.switchTo < kWeaponCount &&
        input.switchTo != currentWeapon && switchTimer <= 0.0f)
    {
        pendingWeapon = input.switchTo;
        switchTimer = kSwitchSeconds;
        reloadTimer = 0.0f;
        say(std::string("切换 → ") + spec(pendingWeapon).displayName, 1.0f);
    }
    if (switchTimer > 0.0f)
    {
        switchTimer -= sdt;
        if (switchTimer <= 0.0f)
        {
            switchTimer = 0.0f;
            const int target = pendingWeapon;
            pendingWeapon = -1;
            if (target >= 0 && target != currentWeapon)
                equipWeapon(scene, target, gunPos, gunRot);
        }
    }

    const WeaponSpec& ws = spec(currentWeapon);
    WeaponRuntime& cw = weapons[currentWeapon];

    // ---- 换弹 ----
    if (input.reloadPressed && reloadTimer <= 0.0f && switchTimer <= 0.0f &&
        cw.clip < ws.clipSize && cw.reserve > 0)
    {
        reloadTimer = ws.reloadSeconds;
        say("换弹中…", ws.reloadSeconds);
    }
    if (reloadTimer > 0.0f)
    {
        reloadTimer -= sdt;
        if (reloadTimer <= 0.0f)
        {
            reloadTimer = 0.0f;
            const int need = ws.clipSize - cw.clip;
            const int take = std::min(need, cw.reserve);
            cw.clip += take;
            cw.reserve -= take;
            say("装填完成 " + std::to_string(cw.clip) + " / " + std::to_string(cw.reserve), 1.2f);
        }
    }

    // ---- 开火 ----
    const bool trigger = ws.automatic ? input.fireHeld : input.firePressed;
    if (trigger && reloadTimer <= 0.0f && switchTimer <= 0.0f && fireTimer <= 0.0f)
    {
        if (cw.clip <= 0)
        {
            if (cw.reserve > 0)
            {
                if (input.firePressed)
                    say("弹匣已空 — 按 R 换弹", 1.4f);
                reloadTimer = ws.reloadSeconds;
            }
            else if (input.firePressed)
            {
                say("弹药耗尽 — 按 1-6 换枪", 1.4f);
            }
        }
        else
        {
            shoot(scene, cameraPos, aimYaw, aimPitch, muzzleWorld, viewForwardFrom(aimYaw, aimPitch));
        }
    }

    // ---- 波次与敌兵 ----
    if (pendingSpawns > 0)
    {
        spawnTimer -= sdt;
        if (spawnTimer <= 0.0f && static_cast<int>(enemies.size()) < kMaxEnemies)
        {
            if (spawnEnemy(scene, playerFeet))
            {
                --pendingSpawns;
                spawnTimer = 0.65f;
            }
            else
            {
                spawnTimer = 0.25f;
            }
        }
    }
    updateEnemies(scene, player, playerFeet, sdt);
    if (enemies.empty() && pendingSpawns == 0)
    {
        waveBreakTimer -= sdt;
        if (waveBreakTimer <= 0.0f)
            nextWave(scene, playerFeet);
    }
}

void Combat::shoot(Scene& scene, const glm::vec3& cameraPos, float aimYaw, float aimPitch,
                   const glm::vec3& muzzleWorld, const glm::vec3& viewForward)
{
    const WeaponSpec& ws = spec(currentWeapon);
    WeaponRuntime& cw = weapons[currentWeapon];
    cw.clip -= 1;
    fireTimer = ws.cycleSeconds;
    kickSlide = std::min(1.0f, kickSlide + 0.95f);

    const float recoilScale = 1.0f - 0.2f * aimBlend;
    viewRecoilPitch += ws.recoilPitchDeg * recoilScale;
    viewRecoilYaw += std::uniform_real_distribution<float>(-1.0f, 1.0f)(rng) * ws.recoilYawDeg;
    bloomDeg = std::min(ws.bloomMaxDeg, bloomDeg + ws.bloomPerShotDeg);

    addMuzzleFlash(muzzleWorld, viewForward, ws.pellets > 1 ? 1.35f : 1.0f,
                   ws.flashColor, ws.flashIntensity);
    spawnMuzzleSmoke(muzzleWorld, viewForward);

    // 抛壳：从枪身右侧（枪口后方约 0.32 m）弹出，受重力下坠。
    const glm::vec3 rightAxis = glm::normalize(glm::cross(kUp, viewForward));
    const glm::vec3 upAxis = glm::normalize(glm::cross(viewForward, rightAxis));
    {
        Effect shell;
        shell.pos = muzzleWorld - viewForward * 0.32f + rightAxis * 0.03f;
        shell.vel = rightAxis * (1.6f + static_cast<float>(rng() % 60) * 0.012f) +
                    upAxis * (1.3f + static_cast<float>(rng() % 40) * 0.01f) +
                    viewForward * 0.25f;
        shell.gravity = 9.8f;
        shell.drag = 0.4f;
        shell.life = 0.7f;
        shell.size0 = 0.030f;
        shell.size1 = 0.030f;
        shell.color = glm::vec4(0.95f, 0.78f, 0.32f, 1.0f);
        shell.fade = false;
        effects.push_back(shell);
    }

    const float spreadRad = glm::radians(currentSpreadDeg());
    for (int p = 0; p < ws.pellets; ++p)
    {
        const float angle = std::uniform_real_distribution<float>(0.0f, 2.0f * kPi)(rng);
        const float radius = std::sqrt(std::uniform_real_distribution<float>(0.0f, 1.0f)(rng)) *
                             std::tan(spreadRad);
        const glm::vec3 dir = glm::normalize(viewForward +
            rightAxis * (std::cos(angle) * radius) + upAxis * (std::sin(angle) * radius));
        fireRay(scene, cameraPos, dir, ws.damage, muzzleWorld, glm::vec3(1.0f, 0.82f, 0.5f), false);
    }
    (void)aimYaw;
    (void)aimPitch;
}

void Combat::fireRay(Scene& scene, const glm::vec3& origin, const glm::vec3& dir, float damage,
                     const glm::vec3& muzzleWorld, const glm::vec3& tracerColor, bool fromEnemy)
{
    entt::registry& registry = scene.getRegistry();
    const float range = spec(currentWeapon).rangeMetres;

    float bestT = range;
    Enemy* hitEnemy = nullptr;
    bool headshot = false;
    if (!fromEnemy)
    {
        for (Enemy& e : enemies)
        {
            if (!e.alive)
                continue;
            float t = 0.0f;
            if (raySphere(origin, dir, e.pos + glm::vec3(0.0f, 1.66f, 0.0f), 0.21f, t) && t < bestT)
            {
                bestT = t;
                hitEnemy = &e;
                headshot = true;
            }
            if (raySphere(origin, dir, e.pos + glm::vec3(0.0f, 1.12f, 0.0f), 0.34f, t) && t < bestT)
            {
                bestT = t;
                hitEnemy = &e;
                headshot = false;
            }
            if (raySphere(origin, dir, e.pos + glm::vec3(0.0f, 0.55f, 0.0f), 0.27f, t) && t < bestT)
            {
                bestT = t;
                hitEnemy = &e;
                headshot = false;
            }
        }
    }

    scene::TraceRequest req;
    req.start = origin;
    req.delta = dir * range;
    req.extents = glm::vec3(0.0f);
    req.surfaces = scene::TraceSurface::Terrain | scene::TraceSurface::Voxel;
    const scene::TraceResult worldHit = scene.traceRay(req);
    const float worldT = worldHit.hit() ? worldHit.distance(req) : range;
    const bool enemyHit = hitEnemy != nullptr && bestT <= worldT;
    const glm::vec3 endPoint = origin + dir * (enemyHit ? bestT : worldT);
    const glm::vec3 normal = worldHit.normalValid ? worldHit.normal : kUp;

    if (enemyHit)
    {
        const float applied = damage * (headshot ? kHeadshotMultiplier : 1.0f);
        hitEnemy->hp -= applied;
        hitMarkerTimer = 0.22f;
        hitMarkerKillFlag = false;
        spawnBlood(endPoint, -dir, headshot ? 14 : 9);
        if (hitEnemy->hp <= 0.0f)
        {
            hitEnemy->alive = false;
            hitEnemy->deadTimer = 0.0f;
            if (hitEnemy->gunEntity != entt::null && registry.valid(hitEnemy->gunEntity))
                scene.destroyEntity(hitEnemy->gunEntity);
            hitEnemy->gunEntity = entt::null;
            ++killCount;
            const int points = headshot ? 150 : 100;
            scoreValue += points;
            hitMarkerKillFlag = true;
            hitMarkerTimer = 0.4f;
            say(std::string(headshot ? "爆头击杀 +" : "击杀 +") + std::to_string(points), 1.4f);
            std::cout << "[Combat] kill | wave=" << waveIndex << " kills=" << killCount
                      << " score=" << scoreValue << (headshot ? " headshot" : "") << "\n";
            if (enemies.size() == 1 && pendingSpawns == 0)
                waveBreakTimer = 2.8f;
        }
    }
    else if (worldHit.hit())
    {
        spawnSparks(endPoint, normal, 7, glm::vec3(1.0f, 0.72f, 0.32f));
        Effect dust;
        dust.pos = endPoint + normal * 0.05f;
        dust.vel = normal * 0.6f + glm::vec3(0.0f, 0.3f, 0.0f);
        dust.drag = 2.0f;
        dust.life = 0.5f;
        dust.size0 = 0.16f;
        dust.size1 = 0.45f;
        dust.color = glm::vec4(0.62f, 0.56f, 0.48f, 0.55f);
        effects.push_back(dust);
    }

    const float muzzleDistance = glm::length(endPoint - muzzleWorld);
    if (muzzleDistance > 1.2f)
        addTracer(muzzleWorld, endPoint, tracerColor, std::min(0.085f, std::max(0.03f, muzzleDistance / 380.0f)));
}

void Combat::nextWave(Scene& scene, const glm::vec3& playerFeet)
{
    (void)scene;
    (void)playerFeet;
    ++waveIndex;
    const int count = std::min(2 + waveIndex * 2, kMaxEnemies);
    pendingSpawns = count;
    spawnTimer = 0.0f;
    waveBreakTimer = 3.0f;
    setBanner("第 " + std::to_string(waveIndex) + " 波 · 敌兵 × " + std::to_string(count));
    std::cout << "[Combat] wave " << waveIndex << " | enemies=" << count << "\n";
}

// 干燥地面判定（决策 260）：PondPass 登记的池塘水域之外才算干燥地面，敌兵不会生成在湖里。
bool isDryGroundAt(Scene& scene, float x, float z, float ground)
{
    (void)scene;
    (void)ground;
    return !pond::isInPondWater(x, z);
}

bool Combat::spawnEnemy(Scene& scene, const glm::vec3& playerFeet)
{
    if (!enemyModel || static_cast<int>(enemies.size()) >= kMaxEnemies)
        return false;

    std::uniform_real_distribution<float> angleDist(0.0f, 2.0f * kPi);
    std::uniform_real_distribution<float> radiusDist(24.0f, 36.0f);
    glm::vec3 pos = playerFeet;
    bool found = false;
    for (int attempt = 0; attempt < 12 && !found; ++attempt)
    {
        const float angle = angleDist(rng);
        const float radius = radiusDist(rng) - static_cast<float>(attempt) * 0.8f;
        const float x = playerFeet.x + std::sin(angle) * radius;
        const float z = playerFeet.z + std::cos(angle) * radius;
        float ground = 0.0f;
        entt::entity groundEntity = entt::null;
        if (!scene.sampleTerrainGroundHeightWorld(x, z, ground, &groundEntity))
            continue;
        if (std::abs(ground - playerFeet.y) > 10.0f)
            continue;
        if (!isDryGroundAt(scene, x, z, ground))
            continue;
        pos = glm::vec3(x, ground, z);
        found = true;
    }
    if (!found)
        return false;

    Enemy e;
    e.pos = pos;
    e.hp = 55.0f + static_cast<float>(waveIndex) * 7.0f;
    const glm::vec3 toPlayer = playerFeet - pos;
    e.yaw = std::atan2(toPlayer.x, toPlayer.z) + glm::radians(kEnemyModelYawOffsetDeg);
    e.shootTimer = 1.2f + std::uniform_real_distribution<float>(0.0f, 1.4f)(rng);
    const glm::quat rot = TransformComponent::quatFromEuler(glm::vec3(0.0f, e.yaw, 0.0f));
    e.entity = scene.createModelEntity("Raider", enemyModel, pos, rot, glm::vec3(kEnemyScale), true);
    if (e.entity == entt::null)
        return false;
    if (enemyGunModel)
    {
        e.gunEntity = scene.createModelEntity("Raider Weapon", enemyGunModel,
            pos + glm::vec3(0.0f, 1.15f, 0.0f), rot, glm::vec3(enemyGunScale));
    }
    enemies.push_back(e);
    std::cout << "[Combat] spawn enemy | wave=" << waveIndex << " pos=(" << pos.x << "," << pos.y << "," << pos.z
              << ") dist=" << glm::length(glm::vec2(playerFeet.x - pos.x, playerFeet.z - pos.z))
              << " hp=" << e.hp << "\n";
    return true;
}

void Combat::removeEnemy(Scene& scene, Enemy& enemy)
{
    entt::registry& registry = scene.getRegistry();
    if (enemy.gunEntity != entt::null && registry.valid(enemy.gunEntity))
        scene.destroyEntity(enemy.gunEntity);
    if (enemy.entity != entt::null && registry.valid(enemy.entity))
        scene.destroyEntity(enemy.entity);
    enemy.gunEntity = entt::null;
    enemy.entity = entt::null;
}

void Combat::clearEnemies(Scene& scene)
{
    for (Enemy& e : enemies)
        removeEnemy(scene, e);
    enemies.clear();
    pendingSpawns = 0;
}

bool Combat::solvePlayerArms(Scene& scene, entt::entity player, const glm::quat& aimQuat,
                             const glm::vec3& gunCenterWorld, float foreFwd, float triggerBack, float blend)
{
    entt::registry& registry = scene.getRegistry();
    const auto* anim = registry.try_get<CharacterAnimationComponent>(player);
    const TransformComponent* pt = registry.try_get<TransformComponent>(player);
    if (anim == nullptr || anim->model == nullptr || !anim->model->isSkinned() || pt == nullptr)
        return false;
    Model& model = *anim->model;
    const int upR = model.findNodeByName(kGunArmBone);
    const int foR = model.findNodeByName(kGunForeArmBone);
    const int haR = model.findNodeByName(kGunHandBone);
    const int upL = model.findNodeByName(kSupportArmBone);
    const int foL = model.findNodeByName(kSupportForeArmBone);
    const int haL = model.findNodeByName(kSupportHandBone);
    if (upR < 0 || foR < 0 || haR < 0 || upL < 0 || foL < 0 || haL < 0)
        return false;

    const glm::mat4 entityWorld = glm::translate(glm::mat4(1.0f), pt->getTranslation()) *
                                  glm::mat4_cast(pt->getOrientation()) *
                                  glm::scale(glm::mat4(1.0f), pt->getScale());
    const glm::vec3 fwd = aimQuat * kForward;
    const glm::vec3 right = aimQuat * glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 up = aimQuat * kUp;
    // 扳机手（后手）握握把：手腕在枪体中心后下方；前手托护木：手腕在枪体中心前下方 foreFwd 处。
    // 第一人称只露出左手托在护木正下方（抬到枪体中心略下一点，截图核对不再悬空）；第三人称两手都在枪体下方。
    const float handDropR = firstPersonFlag ? 0.095f : 0.040f;
    const float handDropL = firstPersonFlag ? 0.015f : 0.055f;
    glm::vec3 wristR = gunCenterWorld - fwd * triggerBack - up * handDropR;
    glm::vec3 wristL = gunCenterWorld + fwd * (foreFwd - 0.02f) - up * handDropL;
    if (!firstPersonFlag)
    {
        // 决策 260 修正三（可达性钳制）：目标超出手臂可及范围时沿枪轴（前向）把落点滑回——手仍贴在枪腹正下方、
        // 侧向不偏；留 0.038 m 余量让肘部始终弯曲，避免整条手臂绷直后肘部翻面抖动。
        const float maxReach = 0.435f;
        auto clampToReach = [&](int upperIdx, const glm::vec3& target) -> glm::vec3
        {
            const glm::vec3 shoulder = posedWorldPos(model, entityWorld, static_cast<uint32_t>(upperIdx));
            const glm::vec3 toT = target - shoulder;
            const float alongF = glm::dot(toT, fwd);
            const glm::vec3 lateral = toT - fwd * alongF;
            const float latLen = glm::length(lateral);
            if (latLen < maxReach)
            {
                const float allowedF = std::sqrt(maxReach * maxReach - latLen * latLen);
                if (alongF > allowedF)
                    return shoulder + fwd * allowedF + lateral;
                return target;
            }
            return shoulder + (toT / std::max(1e-5f, glm::length(toT))) * maxReach;
        };
        wristR = clampToReach(upR, wristR);
        wristL = clampToReach(upL, wristL);
    }
    // 肘部朝向：都往下、往外（右肘向右下，左肘向左下）。
    // 第一人称时肘部往前送一点：否则右前臂从相机侧后方穿到手腕会横切近裁剪面，屏幕底部出现被切开的楔形面。
    const glm::vec3 poleR = firstPersonFlag ? (right * 0.55f - up * 0.95f + fwd * 0.25f)
                                            : (right * 0.65f - up * 0.85f - fwd * 0.20f);
    const glm::vec3 poleL = firstPersonFlag ? (-right * 0.45f - up * 0.85f + fwd * 0.30f)
                                            : (-right * 0.35f - up * 0.90f + fwd * 0.15f);

    std::vector<SkeletonNode>& nodes = model.mutablePosedSkeletonNodes();
    auto solveArm = [&](int upperIdx, int foreIdx, int handIdx, const glm::vec3& wristTarget,
                        const glm::vec3& poleDir) -> bool
    {
        const uint32_t upNode = static_cast<uint32_t>(upperIdx);
        const uint32_t foNode = static_cast<uint32_t>(foreIdx);
        const uint32_t haNode = static_cast<uint32_t>(handIdx);
        if (upNode >= nodes.size() || foNode >= nodes.size() || haNode >= nodes.size())
            return false;
        const glm::vec3 S = posedWorldPos(model, entityWorld, upNode);
        const glm::vec3 E = posedWorldPos(model, entityWorld, foNode);
        const glm::vec3 W = posedWorldPos(model, entityWorld, haNode);
        const float l1 = glm::length(E - S);
        const float l2 = glm::length(W - E);
        glm::vec3 toTarget = wristTarget - S;
        float dist = glm::length(toTarget);
        if (l1 < 1e-4f || l2 < 1e-4f || dist < 1e-4f)
            return false;
        const glm::vec3 u = toTarget / dist;
        dist = glm::clamp(dist, std::abs(l1 - l2) + 1e-3f, l1 + l2 - 1e-3f);
        glm::vec3 pole = poleDir - u * glm::dot(poleDir, u);
        if (glm::length(pole) < 1e-4f)
            pole = glm::cross(u, kRight);
        pole = glm::normalize(pole);
        // 余弦定理：上臂与「肩→目标」连线的夹角 → 肘关节位置。
        const float cosA = glm::clamp((l1 * l1 + dist * dist - l2 * l2) / (2.0f * l1 * dist), -1.0f, 1.0f);
        const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
        const glm::vec3 elbowNew = S + u * (l1 * cosA) + pole * (l1 * sinA);
        const glm::vec3 wristNew = S + u * dist;

        // 先记录改写前的世界旋转，再把「当前骨骼方向 → 目标方向」的最短旋转叠加上去，
        // 最后换算回局部旋转（相对父骨骼当时的世界旋转）。
        const int parentIdx = nodes[upNode].parent;
        const glm::quat parentRot = parentIdx >= 0
            ? posedWorldRot(model, entityWorld, static_cast<uint32_t>(parentIdx))
            : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat upOld = posedWorldRot(model, entityWorld, upNode);
        const glm::quat foOld = posedWorldRot(model, entityWorld, foNode);
        const glm::quat upNew = glm::normalize(rotBetween(E - S, elbowNew - S) * upOld);
        const glm::quat foNew = glm::normalize(rotBetween(W - E, wristNew - elbowNew) * foOld);
        const glm::quat upLocal = glm::normalize(glm::inverse(parentRot) * upNew);
        const glm::quat foLocal = glm::normalize(glm::inverse(upNew) * foNew);
        nodes[upNode].rotation = blend >= 0.999f ? upLocal : glm::normalize(glm::slerp(nodes[upNode].rotation, upLocal, blend));
        nodes[foNode].rotation = blend >= 0.999f ? foLocal : glm::normalize(glm::slerp(nodes[foNode].rotation, foLocal, blend));
        return true;
    };

    bool ok = solveArm(upR, foR, haR, wristR, poleR);
    // 第一人称手枪：两手几乎重合，左手不参与 IK（保持 Idle 垂在身侧，第一人称视野里看不到），避免手套叠成一团。
    const bool useLeftHand = !firstPersonFlag || foreFwd >= 0.07f;
    if (useLeftHand)
        ok = solveArm(upL, foL, haL, wristL, poleL) && ok;
    if (!ok)
        return false;
    model.rebuildSkinnedPose();

    // 缓存肩骨之下四个手臂骨骼的局部旋转：敌兵用同一副骨架，局部旋转与角色朝向无关，
    // 直接套过去敌兵也会摆出同样的双手托枪姿态。
    aimArmNodes[0] = upR;
    aimArmLocal[0] = nodes[upR].rotation;
    aimArmNodes[1] = foR;
    aimArmLocal[1] = nodes[foR].rotation;
    aimArmNodes[2] = upL;
    aimArmLocal[2] = nodes[upL].rotation;
    aimArmNodes[3] = foL;
    aimArmLocal[3] = nodes[foL].rotation;
    aimArmLocalValid = true;
    return true;
}

void Combat::syncEnemyWeapon(Scene& scene, Enemy& e, const glm::vec3& dirXZ)
{
    entt::registry& registry = scene.getRegistry();
    if (!enemyModel || enemyHandNode < 0 || e.gunEntity == entt::null || !registry.valid(e.gunEntity))
        return;
    const float yaw = std::atan2(dirXZ.x, dirXZ.z);
    const glm::quat aimQ = glm::angleAxis(yaw, kUp);
    const glm::quat enemyRot = TransformComponent::quatFromEuler(glm::vec3(0.0f, e.yaw, 0.0f));
    const glm::mat4 enemyWorld = glm::translate(glm::mat4(1.0f), e.pos) * glm::mat4_cast(enemyRot) *
                                 glm::scale(glm::mat4(1.0f), glm::vec3(kEnemyScale));
    const glm::mat4 handWorld =
        enemyWorld * enemyModel->getPosedNodeWorldMatrix(static_cast<uint32_t>(enemyHandNode));
    const glm::vec3 handPos = glm::vec3(handWorld[3]);
    const glm::quat gunRot = aimQ * enemyGunAlign;
    // 与玩家同一套锚点：枪体包围盒中心在扳机手腕前上方一点点（手臂 IK 后手掌正好落在握把上）。
    const glm::vec3 gunCenter = handPos + aimQ * glm::vec3(0.0f, 0.035f, 0.12f);
    const glm::vec3 gunPos = gunCenter - glm::mat3_cast(gunRot) * enemyGunCenterLocal;
    TransformComponent& gt = registry.get<TransformComponent>(e.gunEntity);
    gt.setTranslation(gunPos);
    gt.setOrientation(gunRot);
    gt.setScale(glm::vec3(enemyGunScale));
    e.gunPos = gunPos;
    e.gunRot = gunRot;
    e.muzzleWorld = gunCenter + glm::mat3_cast(gunRot) * enemyGunMuzzleLocal;
    e.gunSynced = true;
}

void Combat::updateEnemies(Scene& scene, entt::entity player, const glm::vec3& playerFeet, float dt)
{
    (void)player;
    entt::registry& registry = scene.getRegistry();

    // 共享骨架动画：整批敌兵按上一帧多数状态播 Idle / Run（循环播放要按 clip 时长取模，
    // 否则 applyAnimation 会把时间钳到末帧变成定格）。
    if (enemyModel && enemyModel->isSkinned())
    {
        const int clip = enemyAdvancing ? enemyRunClip : enemyIdleClip;
        const float duration = clip >= 0 ? enemyModel->getAnimationDuration(clip) : 0.0f;
        enemyAnimTime += dt;
        if (duration > 1e-4f)
            enemyAnimTime = std::fmod(enemyAnimTime, duration);
        if (clip >= 0)
            enemyModel->applyAnimation(clip, enemyAnimTime);
        // 决策 260（持枪 IK）：敌兵共享模型复用玩家 IK 得到的手臂局部旋转 → 同样是双手托枪。
        if (aimArmLocalValid)
        {
            std::vector<SkeletonNode>& enemyNodes = enemyModel->mutablePosedSkeletonNodes();
            bool changed = false;
            for (int k = 0; k < 4; ++k)
            {
                if (aimArmNodes[k] >= 0 && static_cast<size_t>(aimArmNodes[k]) < enemyNodes.size())
                {
                    enemyNodes[static_cast<size_t>(aimArmNodes[k])].rotation = aimArmLocal[k];
                    changed = true;
                }
            }
            if (changed)
                enemyModel->rebuildSkinnedPose();
        }
    }

    bool anyAdvancing = false;
    for (size_t i = 0; i < enemies.size();)
    {
        Enemy& e = enemies[i];
        if (!e.alive)
        {
            e.deadTimer += dt;
            const glm::quat rot = TransformComponent::quatFromEuler(
                glm::vec3(glm::radians(-72.0f) * std::min(1.0f, e.deadTimer * 3.0f), e.yaw, 0.0f));
            if (e.deadTimer > 1.0f)
                e.pos.y -= 1.2f * dt;
            if (e.entity != entt::null && registry.valid(e.entity))
            {
                TransformComponent& tr = registry.get<TransformComponent>(e.entity);
                tr.setTranslation(e.pos);
                tr.setOrientation(rot);
            }
            if (e.deadTimer > 2.0f)
            {
                removeEnemy(scene, e);
                enemies.erase(enemies.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            ++i;
            continue;
        }
        if (gameOverFlag)
        {
            ++i;
            continue;
        }

        const glm::vec3 toPlayer = playerFeet - e.pos;
        const float dist = std::sqrt(toPlayer.x * toPlayer.x + toPlayer.z * toPlayer.z);
        const glm::vec3 dirXZ = dist > 1e-3f
            ? glm::vec3(toPlayer.x / dist, 0.0f, toPlayer.z / dist)
            : glm::vec3(0.0f, 0.0f, 1.0f);
        const float faceYaw = std::atan2(dirXZ.x, dirXZ.z) + glm::radians(kEnemyModelYawOffsetDeg);
        float dyaw = faceYaw - e.yaw;
        while (dyaw > kPi)
            dyaw -= 2.0f * kPi;
        while (dyaw < -kPi)
            dyaw += 2.0f * kPi;
        e.yaw += dyaw * std::min(1.0f, 6.0f * dt);
        syncEnemyWeapon(scene, e, dirXZ);

        if (dist > kEngageRange)
        {
            anyAdvancing = true;
            const float step = kEnemyAdvanceSpeed * dt;
            e.pos.x += dirXZ.x * step;
            e.pos.z += dirXZ.z * step;
            float ground = e.pos.y;
            entt::entity groundEntity = entt::null;
            if (scene.sampleTerrainGroundHeightWorld(e.pos.x, e.pos.z, ground, &groundEntity))
                e.pos.y = ground;
            e.shootTimer = std::max(e.shootTimer, 0.8f);
        }
        else
        {
            e.shootTimer -= dt;
            if (e.shootTimer <= 0.0f)
            {
                e.shootTimer = 1.35f + std::uniform_real_distribution<float>(0.0f, 0.7f)(rng);

                // 决策 260：枪械位置由 syncEnemyWeapon 每帧同步，这里直接用它的枪口位置。
                glm::vec3 muzzle = e.gunSynced ? e.muzzleWorld
                                               : e.pos + glm::vec3(0.0f, 1.25f, 0.0f) + dirXZ * 0.72f;

                const glm::vec3 target = playerFeet + glm::vec3(0.0f, 1.25f, 0.0f);
                const glm::vec3 aimDir = glm::normalize(target - muzzle);
                const float shotDistance = glm::length(target - muzzle);
                const float hitChance = glm::clamp(0.55f - shotDistance * 0.012f -
                    static_cast<float>(waveIndex) * 0.02f, 0.18f, 0.5f);
                const bool willHit = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < hitChance;
                glm::vec3 endPoint = target;
                if (willHit)
                {
                    const int damage = 5 + waveIndex + static_cast<int>(rng() % 4u);
                    playerHp = std::max(0, playerHp - damage);
                    hurtFlashTimer = 0.45f;
                    spawnBlood(target - glm::vec3(0.0f, 0.1f, 0.0f), -aimDir, 6);
                    if (playerHp <= 0 && !gameOverFlag)
                    {
                        gameOverFlag = true;
                        say("阵亡 — 按 R 重新开始", 30.0f);
                        std::cout << "[Combat] player died | wave=" << waveIndex
                                  << " kills=" << killCount << " score=" << scoreValue << "\n";
                    }
                }
                else
                {
                    const glm::vec3 side = glm::normalize(glm::cross(kUp, aimDir));
                    const float miss = (rng() % 2u ? 1.0f : -1.0f) *
                        (0.5f + static_cast<float>(rng() % 100u) * 0.01f);
                    endPoint = target + side * miss + glm::vec3(0.0f, static_cast<float>(rng() % 3u) * 0.25f, 0.0f);
                }
                addTracer(muzzle, endPoint, glm::vec3(1.0f, 0.45f, 0.22f), 0.075f);
                addMuzzleFlash(muzzle, aimDir, 0.6f, glm::vec3(1.0f, 0.55f, 0.25f), 3.5f);
            }
        }

        if (e.entity != entt::null && registry.valid(e.entity))
        {
            TransformComponent& tr = registry.get<TransformComponent>(e.entity);
            tr.setTranslation(e.pos);
            tr.setEuler(glm::vec3(0.0f, e.yaw, 0.0f));
        }
        ++i;
    }
    enemyAdvancing = anyAdvancing;
}

void Combat::restart(Scene& scene, const glm::vec3& playerFeet)
{
    clearEnemies(scene);
    gameOverFlag = false;
    playerHp = kPlayerMaxHp;
    killCount = 0;
    scoreValue = 0;
    waveIndex = 0;
    pendingSpawns = 0;
    spawnTimer = 0.0f;
    waveBreakTimer = 0.0f;
    fireTimer = 0.0f;
    reloadTimer = 0.0f;
    switchTimer = 0.0f;
    bloomDeg = 0.0f;
    viewRecoilPitch = 0.0f;
    viewRecoilYaw = 0.0f;
    kickSlide = 0.0f;
    hitMarkerTimer = 0.0f;
    hitMarkerKillFlag = false;
    hurtFlashTimer = 0.0f;
    effects.clear();
    lights.clear();
    for (int i = 0; i < kWeaponCount; ++i)
    {
        weapons[i].clip = spec(i).clipSize;
        weapons[i].reserve = spec(i).reserveStart;
    }
    pendingWeapon = -1;
    equipWeapon(scene, 0, lastGunPos, lastGunRot);
    nextWave(scene, playerFeet);
    std::cout << "[Combat] restart\n";
}

void Combat::updateEffects(float dt)
{
    for (Effect& e : effects)
    {
        e.age += dt;
        e.vel.y -= e.gravity * dt;
        if (e.drag > 0.0f)
            e.vel *= std::exp(-e.drag * dt);
        e.pos += e.vel * dt;
    }
    effects.erase(std::remove_if(effects.begin(), effects.end(),
        [](const Effect& e) { return e.age >= e.life; }), effects.end());

    for (PendingLight& l : lights)
        l.ttl -= dt;
    lights.erase(std::remove_if(lights.begin(), lights.end(),
        [](const PendingLight& l) { return l.ttl <= 0.0f; }), lights.end());
}

void Combat::spawnBlood(const glm::vec3& pos, const glm::vec3& dir, int count)
{
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    for (int i = 0; i < count; ++i)
    {
        Effect e;
        e.pos = pos + dir * 0.05f;
        const glm::vec3 rnd(u(rng) * 2.0f - 1.0f, u(rng) * 2.0f - 1.0f, u(rng) * 2.0f - 1.0f);
        e.vel = (dir * 0.6f + rnd * 0.55f) * (1.5f + u(rng) * 3.0f);
        e.gravity = 12.0f;
        e.drag = 1.5f;
        e.life = 0.32f + u(rng) * 0.3f;
        e.size0 = 0.045f + u(rng) * 0.05f;
        e.size1 = e.size0 * 1.9f;
        e.color = glm::vec4(0.72f, 0.06f, 0.05f, 0.95f);
        effects.push_back(e);
    }
}

void Combat::spawnSparks(const glm::vec3& pos, const glm::vec3& normal, int count, const glm::vec3& color)
{
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    for (int i = 0; i < count; ++i)
    {
        Effect e;
        e.pos = pos + normal * 0.03f;
        const glm::vec3 rnd(u(rng) * 2.0f - 1.0f, u(rng) * 2.0f - 1.0f, u(rng) * 2.0f - 1.0f);
        e.vel = glm::normalize(normal + rnd * 0.85f + glm::vec3(0.0f, 0.15f, 0.0f)) * (2.5f + u(rng) * 5.0f);
        e.gravity = 9.8f;
        e.drag = 0.5f;
        e.life = 0.18f + u(rng) * 0.22f;
        e.size0 = 0.035f + u(rng) * 0.025f;
        e.size1 = 0.012f;
        e.color = glm::vec4(color, 1.0f);
        effects.push_back(e);
    }
}

void Combat::spawnMuzzleSmoke(const glm::vec3& pos, const glm::vec3& dir)
{
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    for (int i = 0; i < 2; ++i)
    {
        Effect e;
        e.pos = pos + dir * 0.10f;
        const glm::vec3 rnd(u(rng) - 0.5f, u(rng) - 0.5f, u(rng) - 0.5f);
        e.vel = dir * (2.2f + u(rng) * 1.6f) + rnd * 0.4f;
        e.gravity = -0.6f;
        e.drag = 3.5f;
        e.life = 0.5f;
        e.size0 = 0.08f;
        e.size1 = 0.30f;
        e.color = glm::vec4(0.72f, 0.72f, 0.72f, 0.20f);
        effects.push_back(e);
    }
}

void Combat::addMuzzleFlash(const glm::vec3& pos, const glm::vec3& dir, float scale,
                            const glm::vec3& color, float intensity)
{
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    PendingLight light;
    light.pos = pos + dir * 0.25f;
    light.radius = 9.0f * scale;
    light.color = color;
    light.intensity = intensity;
    light.ttl = 0.07f;
    light.life = 0.07f;
    lights.push_back(light);

    Effect core;
    core.pos = pos + dir * 0.12f;
    core.vel = dir * 0.5f;
    core.life = 0.05f;
    core.size0 = 0.34f * scale;
    core.size1 = 0.18f * scale;
    core.color = glm::vec4(1.0f, 0.88f, 0.62f, 0.72f);
    effects.push_back(core);

    for (int i = 0; i < 4; ++i)
    {
        Effect spark;
        spark.pos = pos + dir * 0.10f;
        const glm::vec3 rnd(u(rng) * 2.0f - 1.0f, u(rng) * 2.0f - 1.0f, u(rng) * 2.0f - 1.0f);
        spark.vel = dir * (6.0f + u(rng) * 7.0f) + rnd * 1.6f;
        spark.drag = 4.0f;
        spark.life = 0.07f + u(rng) * 0.08f;
        spark.size0 = 0.05f * scale;
        spark.size1 = 0.02f;
        spark.color = glm::vec4(color, 1.0f);
        effects.push_back(spark);
    }
}

void Combat::addTracer(const glm::vec3& from, const glm::vec3& to, const glm::vec3& color, float seconds)
{
    if (seconds <= 1e-5f)
        return;
    Effect tracer;
    tracer.pos = from;
    tracer.vel = (to - from) / seconds;
    tracer.life = seconds;
    tracer.size0 = 0.055f;
    tracer.size1 = 0.045f;
    tracer.color = glm::vec4(color, 1.0f);
    tracer.fade = false;
    effects.push_back(tracer);
}

void Combat::say(const std::string& text, float seconds)
{
    messageStr = text;
    messageTimer = seconds;
}

void Combat::setBanner(const std::string& text, float seconds)
{
    banner = text;
    bannerTimer = seconds;
}

void Combat::appendParticles(std::vector<CombatParticle>& out) const
{
    for (const Effect& e : effects)
    {
        if (e.age >= e.life)
            continue;
        const float t = e.life > 1e-5f ? glm::clamp(e.age / e.life, 0.0f, 1.0f) : 1.0f;
        CombatParticle p;
        p.positionSize = glm::vec4(e.pos, glm::mix(e.size0, e.size1, t));
        p.color = e.color;
        if (e.fade)
            p.color.a *= (1.0f - t);
        out.push_back(p);
    }
}

void Combat::appendLights(std::vector<CombatLight>& out) const
{
    if (fillLightActive)
    {
        CombatLight fill;
        fill.position = fillLightPos;
        fill.radius = firstPersonFlag ? 2.6f : 7.5f;
        fill.color = glm::vec3(1.0f, 0.94f, 0.85f);
        fill.intensity = firstPersonFlag ? 2.2f : 6.0f;
        out.push_back(fill);
    }
    for (const PendingLight& l : lights)
    {
        if (l.ttl <= 0.0f)
            continue;
        const float f = l.life > 1e-5f ? glm::clamp(l.ttl / l.life, 0.0f, 1.0f) : 0.0f;
        if (f <= 0.0f)
            continue;
        CombatLight light;
        light.position = l.pos;
        light.radius = l.radius;
        light.color = l.color;
        light.intensity = l.intensity * f;
        out.push_back(light);
    }
}

} // namespace gameplay
