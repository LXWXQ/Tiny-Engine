#include "Gameplay/Combat.h"

#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Render/PondGenerator.h"
#include "Scene/Model.h"
#include "Scene/RenderInterpolation.h"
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
#include <string>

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
// （forward = (sin yaw, 0, cos yaw)），所以敌兵模型要额外转 180° 才背对镜头、面朝准星。
// 决策 260（修正十五）：玩家换用正面朝 +Z 的 Hero.glb（Quaternius UBC），朝向偏移改由 Combat::playerRig.yawOffsetDeg 决定。
constexpr float kEnemyModelYawOffsetDeg = 180.0f;
constexpr float kHeadshotMultiplier = 2.5f;
// Soldier.glb（Vanguard 装甲）的蒙皮左右镜像：名为 mixamorig:LeftHand 的骨骼在角色解剖学右侧，
// mixamorig:RightHand 在左侧。持枪手用解剖学右手 → 绑到名为 LeftHand 的节点（node 13）。
// 决策 260（修正四）：两条手臂各自的三节骨骼（上臂 / 前臂 / 手）。
// 实测（r.combat.debugPose 打印肩关节相对相机在瞄准空间里的位置）：名为 RightArm 的肩在 poseRight 的
// 反侧（r = -0.125）→ mixamorig:Right* 链（节点 35/36/37）在角色解剖学左侧，是托护木的前手；
// mixamorig:Left* 链（节点 11/12/13）在解剖学右侧，是握把的扳机手（右手持枪）。
const char* const kGunHandBone = "mixamorig:LeftHand";
const char* const kGunArmBone = "mixamorig:LeftArm";
const char* const kGunForeArmBone = "mixamorig:LeftForeArm";
const char* const kSupportArmBone = "mixamorig:RightArm";
const char* const kSupportForeArmBone = "mixamorig:RightForeArm";
const char* const kSupportHandBone = "mixamorig:RightHand";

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
// 决策 260（修正十九）：第三人称持枪几何——各枪在「瞄准空间」（枪口朝 +Z、+Y 上、+X 枪的右侧，原点 = 包围盒中心）
// 里的三个贴靠点（均由模型顶点切片实测）：
//   butt = 枪托底板中心；grip = 握把右侧表面点（扳机手掌心贴这里）；fore = 护木 / 前托下表面点（支撑手掌心从下方托这里）。
// 无枪托手枪（hasStock=false）改用 grip 反推锚点，fore 为左手托握把前侧的贴掌点。
struct GunHoldPoint
{
    glm::vec3 butt{ 0.0f };
    glm::vec3 grip{ 0.0f };          // 锚点 / 换弹拉栓动作用的握把参考点
    glm::vec3 fore{ 0.0f };          // 旧护木下表面点（保留给滑动下限参考）
    glm::vec3 triggerContact{ 0.0f }; // 修正十九·三：扳机手「虎口—掌面」接触点（枪体右侧面）
    glm::vec3 supportCenter{ 0.0f };  // 修正十九·四：支撑手护木「管轴」中心（枪空间）
    glm::vec3 supportCage{ 0.0f };    // 修正十九·四：hand_r 局部四指指环中点（腕点 = 管轴点 − R×这里）
    glm::vec3 supportAxis{ -0.0155f, 0.2490f, 0.9684f }; // 修正十九·四：hand_r 局部握持轴方向（对齐 gunFwd）
    glm::vec4 supportDose{ 0.65f, 0.72f, 0.69f, 0.57f }; // 修正十九·四：逐指剂量（食/中/无名/小指）
    glm::vec3 supportThumb{ -0.02f, 0.70f, 0.71f };      // 修正十九·四：hand_r 局部拇指目标方向
    bool supportPalmRight = false;   // 修正十九·三：手枪双手握持——支撑手掌心朝 +X（贴握把左侧）
    bool hasStock = true;
};

GunHoldPoint gunHoldPoint(int weaponIndex)
{
    switch (weaponIndex)
    {
    // 修正十九·三：triggerContact 由离线手部骨架模型（gt2.py：Hero hand_l 实测骨长 + 实测枪体切片）求解——食指 DIP 落在实测扳机点。
    // 修正十九·四：支撑手改「指环包护木管轴」模型（wrap8.py）：supportCenter = 实测护木截面质心，supportCage / supportAxis /
    // supportDose / supportThumb = 离线手部骨架 FK 求得（四指成环紧贴护木、指尖回到掌侧、拇指沿护木左侧指向右前）。
    case 0: // Thompson M1A1（0.81 m）
        return { glm::vec3(0.004f, -0.037f, -0.398f), glm::vec3(0.027f, -0.015f, -0.045f), glm::vec3(0.004f, 0.052f, 0.280f),
                 glm::vec3(0.030f, 0.025f, -0.041f), glm::vec3(0.0044f, 0.0865f, 0.190f), glm::vec3(-0.0457f, 0.0992f, 0.003f),
                 glm::vec3(-0.0155f, 0.2490f, 0.9684f), glm::vec4(0.65f, 0.72f, 0.69f, 0.57f), glm::vec3(-0.02f, 0.70f, 0.71f), false, true };
    case 1: // MP40（0.63 m）
        return { glm::vec3(-0.002f, 0.044f, -0.309f), glm::vec3(0.015f, -0.010f, -0.115f), glm::vec3(-0.006f, 0.060f, 0.160f),
                 glm::vec3(0.017f, 0.017f, -0.139f), glm::vec3(-0.0027f, 0.0750f, 0.190f), glm::vec3(-0.0304f, 0.0997f, 0.003f),
                 glm::vec3(-0.0157f, 0.2490f, 0.9684f), glm::vec4(1.09f, 1.12f, 1.06f, 0.94f), glm::vec3(-0.02f, 0.70f, 0.71f), false, true };
    case 2: // Kar98k（1.11 m）
        return { glm::vec3(0.011f, -0.032f, -0.549f), glm::vec3(0.028f, -0.008f, -0.420f), glm::vec3(0.011f, 0.045f, 0.340f),
                 glm::vec3(0.033f, -0.003f, -0.279f), glm::vec3(0.0147f, 0.0612f, 0.300f), glm::vec3(-0.0383f, 0.0995f, 0.003f),
                 glm::vec3(-0.0156f, 0.2490f, 0.9684f), glm::vec4(0.81f, 0.87f, 0.83f, 0.70f), glm::vec3(-0.02f, 0.70f, 0.71f), false, true };
    case 3: // M1 Garand（1.10 m）
        return { glm::vec3(0.012f, -0.022f, -0.543f), glm::vec3(0.034f, 0.030f, -0.045f), glm::vec3(0.012f, 0.032f, 0.330f),
                 glm::vec3(0.035f, -0.003f, -0.269f), glm::vec3(0.0120f, 0.0538f, 0.300f), glm::vec3(-0.0414f, 0.0994f, 0.003f),
                 glm::vec3(-0.0152f, 0.2490f, 0.9684f), glm::vec4(0.74f, 0.80f, 0.76f, 0.64f), glm::vec3(-0.02f, 0.70f, 0.71f), false, true };
    case 4: // Mosin-Nagant（1.23 m）
        return { glm::vec3(0.019f, -0.037f, -0.606f), glm::vec3(0.037f, 0.000f, -0.270f), glm::vec3(0.019f, 0.038f, 0.400f),
                 glm::vec3(0.040f, -0.005f, -0.314f), glm::vec3(0.0188f, 0.0530f, 0.300f), glm::vec3(-0.0372f, 0.0995f, 0.003f),
                 glm::vec3(-0.0156f, 0.2490f, 0.9684f), glm::vec4(0.84f, 0.90f, 0.86f, 0.73f), glm::vec3(-0.02f, 0.70f, 0.71f), false, true };
    default: // Tokarev TT-33（0.20 m 手枪，双手握持——沿用旧路径：支撑手掌心贴握把左侧）
        return { glm::vec3(0.0f), glm::vec3(0.013f, -0.005f, -0.060f), glm::vec3(-0.004f, -0.020f, -0.060f),
                 glm::vec3(0.017f, 0.005f, -0.084f), glm::vec3(-0.014f, -0.020f, -0.085f), glm::vec3(0.0f),
                 glm::vec3(-0.0155f, 0.2490f, 0.9684f), glm::vec4(1.0f), glm::vec3(0.0f), true, false };
    }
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
          glm::vec3(1.0f, 0.78f, 0.42f), 5.0f, 0.80f, false },
        // 1 MP40 —— 对应 HL2 weapon_smg2（MP5 替代枪，VECTOR_CONE_10DEGREES 偏大，这里按 1.8° 调）
        { "mp40", "MP40", "Models/Weapons/mp40_fire.glb", "weapon_smg2",
          "hl2_src/game/server/hl2/weapon_smg2.cpp",
          0.63f, 0.0f, 0.02f, 0.02f, 0.07f,
          true, 9.0f, 1, 0.085f, 1.8f, 0.32f, 5.0f, 6.5f,
          32, 192, 1.7f, 60.0f, 0.60f, 0.40f, 9.5f, 0.45f, 0.65f,
          glm::vec3(1.0f, 0.76f, 0.4f), 5.0f, 0.82f, false },
        // 2 Kar98k —— 栓动步枪，对应 weapon_357 的高单发伤害定位（射速受拉栓限制）
        { "kar98k", "Kar98k", "Models/Weapons/kar98k_fire.glb", "weapon_357",
          "hl2_src/game/server/hl2/weapon_357.cpp（单发高伤害）+ weapon_sniperrifle 定位",
          1.11f, -90.0f, 0.03f, 0.02f, 0.08f,
          false, 85.0f, 1, 1.15f, 0.35f, 1.2f, 2.4f, 4.0f,
          5, 30, 2.4f, 120.0f, 3.8f, 0.8f, 7.0f, 0.35f, 0.6f,
          glm::vec3(1.0f, 0.74f, 0.36f), 7.0f, 0.60f, true },
        // 3 M1 加兰德 —— 半自动步枪，对应 weapon_ar2 的半自动节奏与伤害定位
        { "m1garand", "M1 Garand", "Models/Weapons/m1garand_fire.glb", "weapon_ar2",
          "hl2_src/game/server/hl2/weapon_ar2.cpp（半自动 + 高单发）",
          1.10f, 90.0f, 0.03f, 0.02f, 0.08f,
          false, 60.0f, 1, 0.28f, 0.6f, 1.0f, 3.0f, 5.0f,
          8, 48, 2.2f, 110.0f, 2.6f, 0.55f, 8.0f, 0.4f, 0.62f,
          glm::vec3(1.0f, 0.75f, 0.38f), 6.5f, 0.62f, false },
        // 4 莫辛-纳甘 —— 栓动步枪，对应 weapon_sniperrifle
        { "mosin", "Mosin-Nagant", "Models/Weapons/mosin_nagant_fire2.glb", "weapon_sniperrifle",
          "hl2_src/game/server/hl2/weapon_sniperrifle.cpp + svn-master cfg/skill.cfg",
          1.23f, -90.0f, 0.03f, 0.02f, 0.09f,
          false, 95.0f, 1, 1.30f, 0.3f, 1.2f, 2.4f, 4.0f,
          5, 25, 2.6f, 130.0f, 4.2f, 0.9f, 7.0f, 0.35f, 0.6f,
          glm::vec3(1.0f, 0.73f, 0.35f), 7.5f, 0.50f, true },
        // 5 托卡列夫 TT-33 —— 对应 HL2 weapon_pistol（FASTEST_REFIRE_TIME=0.1）
        { "tokarev", "Tokarev TT-33", "Models/Weapons/tokarev_fire.glb", "weapon_pistol",
          "hl2_src/game/server/hl2/weapon_pistol.cpp（PISTOL_FASTEST_REFIRE_TIME）",
          0.20f, 0.0f, 0.01f, 0.02f, 0.05f,
          false, 14.0f, 1, 0.10f, 1.2f, 1.5f, 6.5f, 8.0f,
          8, 48, 1.5f, 45.0f, 1.9f, 0.6f, 10.0f, 0.5f, 0.7f,
          glm::vec3(1.0f, 0.8f, 0.45f), 4.0f, 0.88f, false },
    };
    return kSpecs[std::clamp(index, 0, kWeaponCount - 1)];
}

bool Combat::begin(Scene& scene, entt::entity player, const glm::vec3& feet, float yawRad)
{
    end(scene);
    const auto startClock = std::chrono::steady_clock::now();

    playerEntity = player;
    // 决策 260（修正六·续）：枪战期间玩家朝向由 Combat 统一写入（瞄准方向 + 侧身），
    // 角色控制器不再按移动方向改写 yaw，避免一帧内两套朝向导致渲染插值左右摆动。
    if (auto* controller = scene.getRegistry().try_get<CharacterControllerComponent>(player); controller != nullptr)
        controller->faceMovementDirection = false;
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
    // 决策 260（修正四）：重置持枪动作状态。
    poseTime = 0.0f;
    bobPhase = 0.0f;
    planarSpeed = 0.0f;
    cameraBob = 0.0f;
    landDip = 0.0f;
    landDipVel = 0.0f;
    camDipMetres = 0.0f;
    airBlend = 0.0f;
    airRise = 0.0f;
    airFall = 0.0f;
    landPose = 0.0f;
    lagYaw = 0.0f;
    lagPitch = 0.0f;
    hasPrevAim = false;
    prevAimYaw = yawRad;
    prevAimPitch = 0.0f;
    lastFeetPos = feet;
    lastTickFeetPos = feet;
    hasLastFeet = false;
    prevFeetVy = 0.0f;
    boltTimer = 0.0f;
    boltDuration = 0.0f;
    fireHoldTimer = 0.0f;
    readyBlend = 1.0f;
    sprintBlend = 0.0f;
    sprintWanted = false;
    fovScale = 1.0f;
    debugPoseCounter = 0;
    armReachR = 0.44f;
    armReachL = 0.44f;
    if (const tiny::cvar::Registry* regPose = &tiny::cvar::Registry::instance(); regPose != nullptr)
        debugPoseFlag = regPose->getIntOr("r.combat.debugPose", 0) != 0;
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
    aimArmPoseValid = false;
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
            // 决策 260（修正五）：Soldier.glb 是低精度人物，掠射角镜面高光把面片感放大；
            // 人物材质（玩家与敌兵共用）关闭镜面反射，只保留漫反射。武器材质不动。
            mat->specularFactor = 0.0f;
            if (DescriptorManager* desc = scene.getDescriptorManager();
                desc != nullptr && mat->descriptorSetIndex != kInvalidMaterialSlot)
            {
                desc->updateMaterialFactors(mat->descriptorSetIndex, mat->baseColorFactor,
                                            mat->metallicFactor, mat->roughnessFactor, mat->shaderFlags,
                                            mat->specularFactor);
            }
        }
        std::cout << "[Combat] soldier materials brightened | count="
                  << matSys.findMaterialsContaining("Soldier.glb").size() << "\n";
    }

    loadWeapons(scene);
    // 决策 260（修正八）：第一人称 viewmodel 手臂实体改为延迟创建——只有第一人称才建，切到第三人称立即销毁
    // （否则按 V 切到第三人称后那双手会留在世界原地不跟人走，像"漂浮的手"）。见 update()。
    viewArmsEntity = entt::null;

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

    // 决策 260（修正十五）：敌兵共享模型的手臂六骨（上臂 / 前臂 / 手 × 2），供姿态空间重定向写回。
    enemyArmNodes[0] = enemyModel ? enemyModel->findNodeByName(kGunArmBone) : -1;
    enemyArmNodes[1] = enemyModel ? enemyModel->findNodeByName(kGunForeArmBone) : -1;
    enemyArmNodes[2] = enemyModel ? enemyModel->findNodeByName(kGunHandBone) : -1;
    enemyArmNodes[3] = enemyModel ? enemyModel->findNodeByName(kSupportArmBone) : -1;
    enemyArmNodes[4] = enemyModel ? enemyModel->findNodeByName(kSupportForeArmBone) : -1;
    enemyArmNodes[5] = enemyModel ? enemyModel->findNodeByName(kSupportHandBone) : -1;

    // 决策 260（修正十五）：主角模型适配——按玩家实际挂的骨架填 PlayerRig，并把动画状态机切到主角模型的 clip 命名。
    // Hero.glb（Quaternius UBC Superhero_Male + UAL1/UAL2）：pelvis/thigh_l 命名、单位米、正面朝 +Z；
    // 其余（Soldier.glb）保持原 mixamorig 命名、厘米、180° 朝向偏移。
    playerRig = PlayerRig{};
    aimArmPoseValid = false;
    renderClip = -1;
    renderClipName.clear();
    renderAnimTime = 0.0f;
    if (const auto* playerAnim = scene.getRegistry().try_get<CharacterAnimationComponent>(player);
        playerAnim != nullptr && playerAnim->model != nullptr)
    {
        Model& pm = *playerAnim->model;
        if (pm.findNodeByName("pelvis") >= 0 && pm.findNodeByName("thigh_l") >= 0)
        {
            PlayerRig rig;
            rig.hero = true;
            rig.yawOffsetDeg = 0.0f;   // Hero.glb 正面朝 +Z，与 aimYaw 前向一致
            // 决策 260（修正十六）：glTF 原样导入左手系引擎是镜像的——模型 +X 的 `_l` 肢体出现在画面右侧
            // （+poseRight 侧），所以画面右侧那只手（`_l` 链）才是第三人称里持枪的扳机手。
            rig.gunArm = "upperarm_l";
            rig.gunForeArm = "lowerarm_l";
            rig.gunHand = "hand_l";
            rig.supportArm = "upperarm_r";
            rig.supportForeArm = "lowerarm_r";
            rig.supportHand = "hand_r";
            rig.hips = "pelvis";
            rig.thighLead = "thigh_l";
            rig.thighRear = "thigh_r";
            rig.calfLead = "calf_l";
            rig.calfRear = "calf_r";
            rig.footLead = "foot_l";
            rig.footRear = "foot_r";
            rig.spine0 = "spine_01";
            rig.spine1 = "spine_02";
            rig.spine2 = "spine_03";
            rig.head = "Head";
            rig.neck = "neck_01";
            rig.thighLen = 0.4288f;    // Hero.glb 单位米：thigh_* → calf_*
            rig.shinLen = 0.4588f;     // calf_* → foot_*
            rig.hasJumpClips = pm.findAnimation("Jump_Start") >= 0 && pm.findAnimation("Jump_Loop") >= 0;
            rig.useAirPose = !rig.hasJumpClips;
            playerRig = rig;
            if (auto* ca = scene.getRegistry().try_get<CharacterAnimationComponent>(player); ca != nullptr)
            {
                // 主角动画集（UAL1/UAL2）：待机 / 行走 / 冲刺 / 起跳 / 滞空 / 落地。
                ca->idleClip = "Idle_Loop";
                ca->walkClip = "Walk_Loop";
                ca->runClip = "Sprint_Loop";
                ca->jumpClip = "Jump_Start";
                ca->jumpIdleClip = "Jump_Loop";
                ca->jumpLandClip = "Jump_Land";
                // 冲刺 4.8 m/s 低于默认 5.0 的 runClip 阈值 → 降到 4.0，冲刺才播 Sprint_Loop（步行 3.3 仍走 Walk_Loop）。
                ca->runSpeedThreshold = 4.0f;
                ca->currentClip = -1;
                ca->currentClipName.clear();
                ca->time = 0.0f;
                ca->landTimer = 0.0f;
                if (const int idle = pm.findAnimation(ca->idleClip); idle >= 0)
                {
                    ca->currentClip = idle;
                    ca->currentClipName = ca->idleClip;
                    pm.applyAnimation(idle, 0.0f);
                }
            }
        }
        std::cout << "[Combat] player rig | model=" << (playerRig.hero ? "hero" : "soldier")
                  << " gunArm=" << playerRig.gunArm << " yawOffset=" << playerRig.yawOffsetDeg
                  << " jumpClips=" << (playerRig.hasJumpClips ? 1 : 0)
                  << " clips=" << pm.getAnimations().size() << "\n";
    }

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
    if (viewArmsEntity != entt::null && scene.getRegistry().valid(viewArmsEntity))
        scene.destroyEntity(viewArmsEntity);
    viewArmsEntity = entt::null;
    viewArmsModel.reset();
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
    // 决策 260（修正六·续）：退出枪战恢复角色控制器的"朝向跟随移动方向"。
    if (playerEntity != entt::null && scene.getRegistry().valid(playerEntity))
    {
        if (auto* controller = scene.getRegistry().try_get<CharacterControllerComponent>(playerEntity); controller != nullptr)
            controller->faceMovementDirection = true;
    }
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
        // 决策 260（修正四）：对齐后的包围盒半尺寸（瞄准空间：右 / 上 / 前），铁瞄定位用。
        // 未对齐包围盒 ext 经旋转 align 后在瞄准空间里的范围 = |R| * ext（逐行取绝对值求和）。
        const glm::mat3 alignRot = glm::mat3_cast(align);
        const glm::vec3 extAim = glm::abs(alignRot[0]) * ext.x + glm::abs(alignRot[1]) * ext.y + glm::abs(alignRot[2]) * ext.z;
        w.halfAim = extAim * (0.5f * scale);
        std::cout << "[Combat] weapon loaded | " << i << " " << s.id
                  << " | nodeBbox=(" << ext.x << "," << ext.y << "," << ext.z << ")"
                  << " axis=" << axis
                  << " scale=" << scale
                  << " centerLocal=(" << w.centerLocal.x << "," << w.centerLocal.y << "," << w.centerLocal.z << ")"
                  << " muzzleLocal=(" << w.muzzleLocal.x << "," << w.muzzleLocal.y << "," << w.muzzleLocal.z << ")"
                  << " halfAim=(" << w.halfAim.x << "," << w.halfAim.y << "," << w.halfAim.z << ")"
                  << "\n";
        // 决策 260（修正十一）：机械瞄具定位。6 把枪的 GLB 都是外部模型，照门 / 准星相对包围盒中心的位置
        // 各不相同（多数模型整枪相对包围盒中心偏向一侧——枪管中心并不在 x = 0 上），自动「取中线最高点」
        // 会把觇孔环顶 / 护耳 / 枪机当成准星，导致瞄准时枪的照门或准星根本不在屏幕准星上。
        // 改用离线扫描顶点云（瞄准空间，单位 m）实测的表：
        //   rear  = 瞄准时对着眼睛的那一点：觇孔环孔中心（thompson / m1garand）或缺口底（其余）
        //   front = 准星尖端（护圈内）
        // 表里查不到时退回自动估计（沿 |x| ≤ 4 mm 中线取前后两段最高点）。
        {
            struct SightCalibration { const char* id; glm::vec3 rear; glm::vec3 front; };
            static const SightCalibration kSightTable[] = {
                { "thompson", { 0.0044f, 0.1302f, -0.1408f }, { 0.0044f, 0.1268f, 0.3952f } },
                { "mp40",     { -0.0028f, 0.0990f, 0.0089f }, { -0.0028f, 0.0995f, 0.2947f } },
                { "kar98k",   { 0.0106f, 0.0845f, 0.1115f }, { 0.0106f, 0.0773f, 0.5315f } },
                { "m1garand", { 0.0120f, 0.0891f, -0.1914f }, { 0.0120f, 0.0885f, 0.5100f } },
                { "mosin",    { 0.0188f, 0.0778f, -0.0410f }, { 0.0190f, 0.0751f, 0.5826f } },
                { "tokarev",  { -0.0007f, 0.0643f, -0.0660f }, { -0.0006f, 0.0606f, 0.0895f } },
            };
            bool fromTable = false;
            glm::vec3 rear(0.0f, w.halfAim.y, -0.2f * w.halfAim.z);
            glm::vec3 front(0.0f, w.halfAim.y, 0.7f * w.halfAim.z);
            for (const SightCalibration& c : kSightTable)
            {
                if (s.id == c.id)
                {
                    rear = c.rear;
                    front = c.front;
                    fromTable = true;
                    break;
                }
            }
            if (!fromTable)
            {
                const auto& subs = w.model->getSubMeshes();
                const auto& cidx = w.model->getCpuIndices();
                const auto& cverts = w.model->getCpuVertices();
                const glm::mat3 R = glm::mat3_cast(align);
                const float Hz = w.halfAim.z;
                bool gotRear = false;
                bool gotFront = false;
                for (const auto& sm : subs)
                {
                    glm::mat4 nm(1.0f);
                    if (sm.node != kNoModelNode)
                        nm = w.model->getNodeWorldMatrix(sm.node);
                    for (uint32_t k = 0; k < sm.indexCount; ++k)
                    {
                        const uint32_t vi = cidx[sm.firstIndex + k];
                        if (vi >= cverts.size())
                            continue;
                        const glm::vec3 p = R * (glm::vec3(nm * glm::vec4(cverts[vi].position, 1.0f)) - centerModel) * scale;
                        if (glm::abs(p.x) > 0.004f)
                            continue;
                        if (p.z <= 0.20f * Hz && (!gotRear || p.y > rear.y))
                        {
                            rear = p;
                            gotRear = true;
                        }
                        if (p.z >= 0.55f * Hz && (!gotFront || p.y > front.y))
                        {
                            front = p;
                            gotFront = true;
                        }
                    }
                }
                rear.x = 0.0f;
                front.x = 0.0f;
            }
            w.rearSightAim = rear;
            w.frontSightAim = front;
            const glm::vec3 sightVec = front - rear;
            const float adsPitch = glm::atan(sightVec.y, glm::max(sightVec.z, 1e-3f));
            w.adsCorr = glm::angleAxis(adsPitch, kRight);
            // 照门离眼睛的距离：手枪举得远一点（0.22 m），长枪贴脸（0.15 m）。
            const float eyeDist = glm::mix(0.22f, 0.15f, glm::clamp((w.muzzleAim.z - 0.10f) / 0.30f, 0.0f, 1.0f));
            w.adsLocal = glm::vec3(0.0f, 0.0f, eyeDist) - w.adsCorr * rear;
            std::cout << "[Combat] ironsights | " << i << " " << s.id << (fromTable ? " table" : " auto")
                      << " rear=(" << rear.x << "," << rear.y << "," << rear.z << ")"
                      << " front=(" << front.x << "," << front.y << "," << front.z << ")"
                      << " pitchDeg=" << glm::degrees(adsPitch)
                      << " eye=" << eyeDist
                      << " adsLocal=(" << w.adsLocal.x << "," << w.adsLocal.y << "," << w.adsLocal.z << ")"
                      << "\n";
        }
    }

    // 决策 260（修正六）：第一人称 viewmodel 手臂——GitHub 开源 CC0 的 wrad-arms（Half-Life / GoldSrc 风格，
    // 50 关节全 IK 绑定、无动画，靠两骨 IK 摆出双手托枪），顶替士兵骨架手臂在第一人称里的画面。
    viewArmsModel = scene.loadModelAsset(std::string(TINY_RESOURCE_DIR) + "Models/Character/arms_wrad.glb");
    if (viewArmsModel && viewArmsModel->isSkinned())
        std::cout << "[Combat] viewmodel arms loaded | nodes=" << viewArmsModel->getNodes().size()
                  << " scale=" << viewArmsScale << "\n";
    else
    {
        viewArmsModel.reset();
        std::cerr << "[Combat] viewmodel arms missing | fallback to soldier arms\n";
    }
    viewArmsEntity = entt::null;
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
        // 决策 260（修正八）：手持武器每渲染帧按 IK 手骨重写，不参与模拟插值（否则比手慢半拍 → 视角 / 移动时抖）。
        if (w.entity != entt::null)
            scene.setRenderDriven(w.entity, true);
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
    // 决策 260（修正十三）：瞄准灵敏度随视野缩放一起收——瞄准时相机 FOV 收窄到 adsFovScale（第一人称）/
    // 0.90（第三人称）倍，屏幕上同样一段准星位移对应的角度也按同比例变小；不乘这个倍率的话，视野越窄的枪
    // 在屏幕上越「飘」（莫辛 adsFovScale=0.50 时屏幕灵敏度反而是腰射的 0.6/0.5 = 1.2 倍）。再乘武器倍率
    // 0.6~0.7，让六把枪瞄准时屏幕灵敏度统一落在腰射的 0.52~0.62 倍（第三人称 0.59~0.63）。
    const WeaponSpec& ws = spec(currentWeapon);
    const float zoomScale = firstPersonFlag ? (1.0f - (1.0f - ws.adsFovScale) * aimBlend)
                                            : (1.0f - 0.10f * aimBlend);
    return 1.0f - (1.0f - ws.aimSensitivityScale * zoomScale) * aimBlend;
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
    // 决策 260（修正六）：玩家骨骼动画按渲染帧重采样。
    // 固定 60 Hz tick 里 updateCharacterAnimation 只按 1/60 s 推进姿态，而角色位移在世界矩阵里是按 alpha 插值的；
    // 两者不同步时（冲刺尤其明显）四肢会以「每秒 60 次」的台阶跳动。这里维护一条按真实时间推进的渲染时钟，
    // 每帧用它与 tick 时钟的插值重新 applyAnimation，再用小幅增益向 tick 时钟对齐（不产生长期漂移）。
    Model* playerPosedModel = nullptr;
    if (auto* renderAnim = registry.try_get<CharacterAnimationComponent>(player);
        renderAnim != nullptr && renderAnim->model != nullptr && renderAnim->model->isSkinned() &&
        renderAnim->currentClip >= 0)
    {
        Model& pm = *renderAnim->model;
        const float dur = pm.getAnimationDuration(renderAnim->currentClip);
        if (renderAnim->currentClip != renderClip || renderAnim->currentClipName != renderClipName)
        {
            renderClip = renderAnim->currentClip;
            renderClipName = renderAnim->currentClipName;
            renderAnimTime = renderAnim->time;
        }
        else
        {
            renderAnimTime += sdt * renderAnim->playbackSpeed;
            if (dur > 0.0f)
            {
                if (renderAnim->loop)
                {
                    renderAnimTime = std::fmod(renderAnimTime, dur);
                    if (renderAnimTime < 0.0f)
                        renderAnimTime += dur;
                    float diff = renderAnim->time - renderAnimTime;
                    if (diff > dur * 0.5f)
                        diff -= dur;
                    else if (diff < -dur * 0.5f)
                        diff += dur;
                    if (std::abs(diff) > 0.002f)
                        renderAnimTime += diff * std::min(1.0f, 4.0f * sdt);
                    if (renderAnimTime < 0.0f)
                        renderAnimTime += dur;
                    else if (renderAnimTime >= dur)
                        renderAnimTime -= dur;
                }
                else
                {
                    renderAnimTime = std::min(renderAnimTime, dur);
                }
            }
        }
        pm.applyAnimation(renderAnim->currentClip, renderAnimTime);
        playerPosedModel = &pm;
    }
    const TransformComponent* playerTransform = registry.try_get<TransformComponent>(player);
    // 决策 260（修正十四）：第三人称腾空 / 落地姿态层——必须在 applyAnimation 之后、手臂 IK 之前写入
    // （IK 会用改写后的脊柱世界旋转去解肩关节位置），IK 之后若没重建蒙皮再补一次。
    const auto* playerController = registry.try_get<CharacterControllerComponent>(player);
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
    // 决策 260（修正四）：举枪（0.075 s 时间常数）比放枪（0.11 s）快一点。
    aimBlend += (aimTarget - aimBlend) * std::min(1.0f, (aimTarget > aimBlend ? 13.0f : 9.0f) * sdt);
    aimBlend = glm::clamp(aimBlend, 0.0f, 1.0f);
    if (boltTimer > 0.0f)
        boltTimer = std::max(0.0f, boltTimer - sdt);
    if (fireHoldTimer > 0.0f)
        fireHoldTimer = std::max(0.0f, fireHoldTimer - sdt);
    updateEffects(sdt);

    // ---- 决策 260（修正四）：持枪动作程序化动画层 ----
    poseTime += sdt;
    // 决策 260（修正十）：水平速度改按「画出来的」脚底位置采样（与相机一致），不再用 tick 位置。
    // tick 位置在两次固定步之间不动：冲刺 8.1 m/s 下每 tick 跳 +0.135 m、无 tick 的渲染帧位移为 0，
    // 逐帧求差得到的速度在 0 与 8.1 m/s 之间交替；9 Hz 平滑后 planarSpeed 在 3.72~4.38 m/s 之间摆动，
    // speed01 在 1.16~1.37 之间来回跨过冲刺阈值 1.18 → wantSprint / sprintBlend 逐帧 0/1 跳动，
    // 枪身（下移 0.07 m、前移 0.03 m、下垂 22° / 内收 18°）与 bob 幅度跟着抖 = 「按 Shift 快跑时枪在滑移抖动」。
    // 改用插值后的脚底位置后，每帧位移恒为 v·dt，planarSpeed 单调收敛到真实速度；竖直（落地下沉）仍用 tick 位置。
    const glm::vec3 renderedFeet = glm::vec3(playerRenderWorldMatrix(scene, player)[3]);
    const glm::vec3 feetDelta = renderedFeet - lastFeetPos;
    const glm::vec3 tickDelta = playerFeet - lastTickFeetPos;
    const float rawVy = hasLastFeet && sdt > 1e-4f ? tickDelta.y / sdt : 0.0f;
    const float rawSpeed = hasLastFeet && sdt > 1e-4f
        ? glm::length(glm::vec2(feetDelta.x, feetDelta.z)) / sdt : 0.0f;
    // 落地下沉：上一帧还在下落，这一帧竖直速度被地面截住 → 给弹簧一个向下冲量（枪与相机一起沉一下）。
    // 决策 260（修正十四）：冲量系数 0.085 → 0.16（下限 0.22 → 0.30、上限 0.80 → 1.15）。跳跃改成 0.63 m / 滞空 0.45 s
    // 后落地冲击约 6 m/s：旧系数弹簧只压 2.1 cm，第三人称的落地压膝权重 landPose 峰值只有 0.25（≈ 膝盖弯 15°），
    // 看不出「落地缓冲」；新系数弹簧压约 4 cm，landPose 峰值约 0.5（髋屈 ~17°、膝屈 ~35°、骨盆下沉 ~4 cm）。
    if (hasLastFeet && prevFeetVy < -2.2f && rawVy > prevFeetVy * 0.45f + 0.4f)
        landDipVel -= glm::clamp(-prevFeetVy * 0.16f, 0.30f, 1.15f);
    prevFeetVy = rawVy;
    lastFeetPos = renderedFeet;
    lastTickFeetPos = playerFeet;
    hasLastFeet = true;
    landDip += landDipVel * sdt;
    landDipVel += (-landDip * 130.0f - landDipVel * 16.0f) * sdt;
    landDip = glm::clamp(landDip, -0.14f, 0.06f);

    planarSpeed += (rawSpeed - planarSpeed) * std::min(1.0f, 9.0f * sdt);
    const float speed01 = glm::clamp(planarSpeed / 3.2f, 0.0f, 1.5f); // 步行 3.3 m/s → 1.0；冲刺 → 1.5
    // 决策 260（修正十四）：着地判定改用控制器的真实 grounded。原来按脚底竖直速度阈值猜（|rawVy| < 1.6）：
    // 腾空到顶点附近 |vy| < 1.6 会被误判成着地，步伐 bob 在抛物线上又抖一下。
    const float grounded = playerController != nullptr
        ? (playerController->grounded ? 1.0f : 0.0f)
        : (std::abs(rawVy) < 1.6f ? 1.0f : 0.0f);

    // 决策 260（修正十四）：第三人称腾空 / 落地姿态层——放在 landDip 弹簧与 grounded 之后（它要用两者），
    // 手臂 IK 之前（IK 会用改写后的脊柱世界旋转去解肩关节位置）；IK 之后若没重建蒙皮会再补一次。
    bool airPoseApplied = false;
    if (!firstPersonFlag && playerPosedModel != nullptr && playerRig.useAirPose)
        airPoseApplied = applyPlayerAirPose(*playerPosedModel,
            playerController != nullptr ? playerController->grounded : (grounded > 0.5f),
            playerController != nullptr ? playerController->verticalVelocity : rawVy,
            sdt);
    const float bobAmp = speed01 * grounded * (firstPersonFlag ? 1.0f : 0.50f) * (1.0f - 0.94f * aimBlend);
    bobPhase += sdt * (6.0f + 3.4f * glm::min(speed01, 1.4f));
    const float bobV = std::sin(bobPhase * 2.0f) * 0.0080f * bobAmp;  // 竖直：两倍步频（左右脚各沉一次）
    const float bobH = std::sin(bobPhase) * 0.0065f * bobAmp;         // 横向：一倍步频
    const float bobRoll = std::sin(bobPhase) * 0.018f * bobAmp;       // 横滚
    const float bobPitch = std::sin(bobPhase * 2.0f + 0.7f) * 0.010f * bobAmp;
    cameraBob = firstPersonFlag ? (bobV + landDip) : landDip * 0.45f; // 相机只吃竖直分量
    camDipMetres = cameraBob * (firstPersonFlag ? 0.85f : 0.50f);

    // 呼吸摆动（越瞄准越小）。
    const float swayAtten = (firstPersonFlag ? 1.0f : 1.25f) * (1.0f - 0.72f * aimBlend);
    // 决策 260（修正十二）：平移式摆动（swayR/swayU）在瞄准时几乎关掉——第一人称瞄准把照门放在眼前 0.15 m，
    // 1 mm 的平移就是 0.15 m 处 ±13 px 的视差，铁瞄会整片漂离屏幕准星（实测稳态 ±19 px）。旋转式摆动保留，
    // 它绕照门锚点转，只会让准星在缺口里有 2~3 px 的呼吸感。
    const float swayPosAtten = 1.0f - 0.94f * aimBlend;
    const float swayR = (std::sin(poseTime * 1.15f + 0.4f) * 0.0030f + std::sin(poseTime * 2.30f + 1.9f) * 0.0010f) * swayAtten * swayPosAtten;
    const float swayU = (std::sin(poseTime * 1.85f + 0.3f) * 0.0040f + std::sin(poseTime * 3.40f + 1.1f) * 0.0010f) * swayAtten * swayPosAtten;
    // 决策 260（修正十二）：换弹 / 切枪 / 拉栓 / 冲刺的动作层（位移 + 旋转）在瞄准时收到 10%，
    // 否则连射（栓动枪每发拉栓 -7°/+12°）时铁瞄会被动作层打飞，看起来就是「准星和枪的准星不一致」。
    const float actAtten = 1.0f - 0.90f * aimBlend;
    const float swayYawR = std::sin(poseTime * 1.05f + 1.7f) * 0.006f * swayAtten;
    const float swayPitchR = std::sin(poseTime * 2.00f + 0.9f) * 0.005f * swayAtten;
    const float swayRollR = std::sin(poseTime * 1.35f + 2.6f) * 0.012f * swayAtten;

    // 转头滞后：视角转得越快枪身越落在后面（一阶弹簧追踪），停下来再跟上。
    float dYaw = 0.0f;
    float dPitch = 0.0f;
    if (hasPrevAim)
    {
        dYaw = aimYaw - prevAimYaw;
        while (dYaw > kPi)
            dYaw -= 2.0f * kPi;
        while (dYaw < -kPi)
            dYaw += 2.0f * kPi;
        dPitch = aimPitch - prevAimPitch;
    }
    prevAimYaw = aimYaw;
    prevAimPitch = aimPitch;
    hasPrevAim = true;
    {
        const float yawRate = sdt > 1e-4f ? dYaw / sdt : 0.0f;
        const float pitchRate = sdt > 1e-4f ? dPitch / sdt : 0.0f;
        // 决策 260（修正四）：铁瞄时枪身必须贴着视轴——瞄准时滞后系数 ×0.25、上限收到 ±1.7°/±1.1°，
        // 否则快速转视角（或演示模式跟枪）时枪口会明显偏向准星一侧（实测 5 rad/s 时偏 2.6°）。
        const float lagK = (firstPersonFlag ? 0.026f : 0.040f) * (1.0f - 0.75f * aimBlend);
        // 决策 260（修正十一）：铁瞄时（aimBlend→1）转头滞后收到 ±0.23°/±0.17°——旧值 1.7°/1.1° 会让枪的照门
        // 在快速转头时明显偏离屏幕准星（「瞄准时准星与枪的准星不一致」）。
        const float lagYawLimit = glm::mix(0.065f, 0.004f, aimBlend);
        const float lagPitchLimit = glm::mix(0.050f, 0.003f, aimBlend);
        const float targetLagYaw = glm::clamp(-yawRate * lagK, -lagYawLimit, lagYawLimit);
        const float targetLagPitch = glm::clamp(-pitchRate * lagK, -lagPitchLimit, lagPitchLimit);
        const float lagFollow = std::min(1.0f, 16.0f * sdt);
        lagYaw += (targetLagYaw - lagYaw) * lagFollow;
        lagPitch += (targetLagPitch - lagPitch) * lagFollow;
    }

    // 冲刺收枪（第一人称）与第三人称「低姿 ↔ 就绪」。
    // 决策 260（修正十）：阈值加迟滞——进入 1.18（3.78 m/s）、退出 1.10（3.52 m/s；步行 3.3 m/s = 1.03 明确低于它），
    // 速度采样有残余噪声时也不会在阈值上来回跳。
    if (speed01 > 1.18f)
        sprintWanted = true;
    else if (speed01 < 1.10f)
        sprintWanted = false;
    const float wantSprint = sprintWanted ? 1.0f : 0.0f; // 超过步行速度（约 3.8 m/s）才算冲刺
    sprintBlend += ((firstPersonFlag ? wantSprint * (1.0f - aimBlend) : 0.0f) - sprintBlend) * std::min(1.0f, 9.0f * sdt);
    const float readyTarget = (aimHeldFlag || fireHoldTimer > 0.0f) ? 1.0f : 0.0f;
    readyBlend += (readyTarget - readyBlend) * std::min(1.0f, (readyTarget > readyBlend ? 11.0f : 5.0f) * sdt);

    // ---- 玩家朝向跟随瞄准（第三人称角色正面始终朝准星方向）----
    // 第一人称身体侧转 40°（手枪）→ 62°（长枪）：左肩前送到护木附近，左手才够得到（臂长 0.473 m 的硬约束）；
    // 同时右肩退到相机侧后方，右前臂不会以正面横切画面。第三人称 38°（瞄准 +8°），同样左肩前送、右肩后退。
    const float fpWLen = weapons[currentWeapon].muzzleAim.z;
    const float fpReachK = glm::clamp((fpWLen - 0.10f) / 0.30f, 0.0f, 1.0f); // 手枪 0 → 长枪 1
    // 决策 260（修正十九·二）：第三人称侧身角改为随「就绪 / 瞄准」加大到 62°（低姿 44°）。
    // 实测 Hero 肩线（Idle_Loop）：持枪肩（upperarm_l，模型 +X）0.199 m、支撑肩（upperarm_r）−0.187 m，前后还错开 0.238 m；
    // 46°~54° 时支撑肩仍在枪轴后方 0.25 m 之外，护木接触点（距肩 0.41~0.47 m）够不到（支撑腕到肩 0.45~0.52 > 臂展 0.455 m），
    // 支撑手被可达性循环拉到伸直极限后离开护木悬空。62° 时支撑肩前送到枪轴旁，全部 6 把武器 dL 0.40~0.43 落回臂展内。
    const float bodyBladeDeg = firstPersonFlag ? (40.0f + 22.0f * fpReachK)
                                              : (44.0f + 18.0f * std::max(aimBlend, readyBlend));
    if (TransformComponent* pt = registry.try_get<TransformComponent>(player))
        pt->setEuler(glm::vec3(0.0f, aimYaw + glm::radians(playerRig.yawOffsetDeg + bodyBladeDeg), 0.0f));

    // ---- 瞄准空间基准：poseQuat 在准星方向上再叠一层「转头滞后」，枪与双手整体跟着它走 ----
    const glm::quat aimQuat = glm::angleAxis(aimYaw, kUp) * glm::angleAxis(aimPitch, kRight);
    glm::quat poseQuat = aimQuat * glm::angleAxis(lagYaw, kUp) * glm::angleAxis(lagPitch, kRight);
    if (!firstPersonFlag)
    {
        // 决策 260（修正九）：第三人称里角色本体是按渲染插值画出来的（朝向落在上一 tick 与当前之间），
        // 枪与双手的基准必须跟着「画出来的那个朝向」走：否则转身时枪 / 手会相对身体来回错开半个 tick，
        // 每个 tick alpha 归零时跳一下，看上去就是枪相对手抖而人不动。
        const glm::mat4 rendered = playerRenderWorldMatrix(scene, player);
        const float renderedYaw = std::atan2(rendered[2][0], rendered[0][0]);
        const float aimYawRender = renderedYaw - glm::radians(playerRig.yawOffsetDeg + bodyBladeDeg);
        poseQuat = glm::angleAxis(aimYawRender, kUp) * glm::angleAxis(aimPitch, kRight) *
                   glm::angleAxis(lagYaw, kUp) * glm::angleAxis(lagPitch, kRight);
    }
    const glm::vec3 poseRight = poseQuat * glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 poseUp = poseQuat * kUp;
    const glm::vec3 poseFwd = poseQuat * kForward;

    // 决策 260（修正十七）：第三人称上半身随视线——放在姿态基准算完之后（要用 bodyBladeDeg）、
    // 手臂锚点与 IK 之前（playerArmRoots 读的是改写后的脊柱世界旋转，肩会跟着胸一起动）。
    bool upperAimPoseApplied = false;
    if (!firstPersonFlag && playerPosedModel != nullptr)
        upperAimPoseApplied = applyPlayerUpperAimPose(*playerPosedModel, aimPitch, aimBlend, bodyBladeDeg);

    {
        const float fovTarget = firstPersonFlag ? glm::mix(1.0f, poseSpec.adsFovScale, aimBlend)
                                                : glm::mix(1.0f, 0.90f, aimBlend);
        fovScale += (fovTarget - fovScale) * std::min(1.0f, 12.0f * sdt);
    }

    // ---- 计时相位：换弹 / 切枪 / 拉栓 ----
    float reloadPose = 0.0f;
    float reloadLeave = 0.0f;
    if (reloadTimer > 0.0f && poseSpec.reloadSeconds > 1e-4f)
    {
        const float t = glm::clamp(1.0f - reloadTimer / poseSpec.reloadSeconds, 0.0f, 1.0f);
        reloadPose = std::sin(t * kPi);
        // 前手离开护木去取弹匣 / 装填：6%→20% 离枪，64%→84% 回到护木。
        reloadLeave = glm::smoothstep(0.06f, 0.20f, t) * (1.0f - glm::smoothstep(0.64f, 0.84f, t));
    }
    float switchPose = 0.0f;
    if (switchTimer > 0.0f)
    {
        const float t = glm::clamp(1.0f - switchTimer / kSwitchSeconds, 0.0f, 1.0f);
        switchPose = std::sin(t * kPi);
    }
    float boltPose = 0.0f;
    if (boltTimer > 0.0f && boltDuration > 1e-4f)
    {
        const float t = glm::clamp(1.0f - boltTimer / boltDuration, 0.0f, 1.0f);
        boltPose = std::sin(t * kPi);
    }

    const float hRight = poseSpec.handRight * (1.0f - 0.65f * aimBlend);
    const float hUp = poseSpec.handUp + 0.055f * aimBlend;
    const float hFwd = poseSpec.handForward + 0.07f * aimBlend;
    // 扳机手（后手）在枪体中心后方多远：约 0.30×半长（Thompson 0.12 / Garand 0.165 / Mosin 0.185 / 手枪 0.03）。
    const float triggerBack = glm::clamp(weapons[currentWeapon].muzzleAim.z * 0.30f, 0.02f, 0.20f);
    // 前手（护木）在枪体中心前方多远：随枪长变化，手枪几乎与扳机手并拢（第一人称受臂长限制再收短一点）。
    const float foreFwd = firstPersonFlag
        ? glm::clamp(fpWLen * 0.36f, 0.05f, glm::mix(0.05f, 0.09f, fpReachK))
        : glm::clamp(weapons[currentWeapon].muzzleAim.z * 0.15f, 0.03f, 0.10f);
    const WeaponRuntime& gunDef = weapons[currentWeapon];

    // ---- 枪身旋转：姿态基准 × 动作层旋转（全部在「瞄准空间」里叠，最后再乘模型对齐 align）----
    // glm 约定：angleAxis(+θ, kRight) 把 +Z 转向 −Y → 枪口向下；枪口上抬用负角。
    glm::quat aimRot = glm::angleAxis(glm::radians(5.0f * (1.0f - aimBlend) * (firstPersonFlag ? 1.0f : 0.5f)), kUp);
    // 决策 260（修正十一）：第一人称瞄准时叠上铁瞄修正 adsCorr（让照门 → 准星连线与视轴平行）。
    if (firstPersonFlag && aimBlend > 0.0f)
        aimRot = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), gunDef.adsCorr, aimBlend) * aimRot;
    if (!firstPersonFlag)
    {
        // 决策 260（修正十九·二）：低姿衰减跟随 max(readyBlend, aimBlend)（进入瞄准时即使 readyBlend 略滞后也已转正），
        // 角度按 62° 侧身 + 肩窝口袋重新搜索：枪托仍抵肩窝前缘，枪口下垂 32°、向身体内侧（左）转 26°、略向右滚 6°。
        const float lowRotK = 1.0f - std::max(readyBlend, aimBlend);
        aimRot = glm::angleAxis(glm::radians(32.0f * lowRotK), kRight) *
                 glm::angleAxis(glm::radians(-26.0f * lowRotK), kUp) *
                 glm::angleAxis(glm::radians(6.0f * lowRotK), kForward) * aimRot;
    }
    // 换弹：枪口上抬 20°、向左滚 26°（弹匣井朝上偏左），略内收；切枪：枪口下垂 30°、向右滚 10°。
    // 决策 260（修正十二）：换弹 / 切枪 / 拉栓 / 冲刺的旋转整体乘 actAtten，瞄准时只留 10%。
    aimRot = glm::angleAxis(glm::radians((20.0f * reloadPose - 30.0f * switchPose) * actAtten), kRight) *
             glm::angleAxis(glm::radians((-26.0f * reloadPose + 10.0f * switchPose) * actAtten), kForward) *
             glm::angleAxis(glm::radians(10.0f * reloadPose * actAtten), kUp) * aimRot;
    // 拉栓：枪口微抬 7°、向右滚 12°。
    aimRot = glm::angleAxis(glm::radians(-7.0f * boltPose * actAtten), kRight) *
             glm::angleAxis(glm::radians(12.0f * boltPose * actAtten), kForward) * aimRot;
    // 冲刺收枪（第一人称）：枪口下垂 22°、向内收 18°。
    aimRot = glm::angleAxis(glm::radians(22.0f * sprintBlend * actAtten), kRight) *
             glm::angleAxis(glm::radians(-18.0f * sprintBlend * actAtten), kUp) * aimRot;
    // 呼吸摆动 / 步伐 / 后坐 的旋转分量。
    aimRot = glm::angleAxis(swayYawR, kUp) * glm::angleAxis(swayPitchR, kRight) *
             glm::angleAxis(swayRollR, kForward) * aimRot;
    aimRot = glm::angleAxis(bobPitch, kRight) * glm::angleAxis(bobRoll, kForward) * aimRot;
    // 决策 260（修正十一）：瞄准时枪身后坐旋转减到 35%（相机后坐已经给了抬头反馈；全量会把铁瞄打飞）。
    aimRot = glm::angleAxis(-glm::radians(3.6f * kickSlide * (firstPersonFlag ? (1.0f - 0.65f * aimBlend) : 1.25f)), kRight) * aimRot;
    const glm::quat gunAimRot = poseQuat * aimRot;   // 瞄准空间 → 世界（枪体中心 = gunCenterWorld）
    glm::quat gunRot = gunAimRot * gunDef.align;

    // ---- 枪体锚点（世界）----
    glm::vec3 gunCenterWorld(0.0f);
    const GunHoldPoint& holdPoint = gunHoldPoint(currentWeapon);
    if (firstPersonFlag)
    {
        // 第一人称腰射（hip）：枪在相机右前下方；手枪更靠中间、更贴近准星指向。
        // 决策 260（修正四）：fpX / fpZ 收近（原 0.140 / 0.210）——两肩在相机侧后方 0.28 m，枪体中心放到
        // 0.23 m 左右时托护木的左手才在臂长 0.435 m 以内（实测 0.148/0.21 时左臂被拉直到 100% 极限）。
        const float fpX = glm::mix(0.120f, 0.115f, fpReachK);
        const float fpY = glm::mix(-0.135f, -0.175f, fpReachK);
        // fpZ 是「扳机手手腕」到相机的距离；枪体中心 = 扳机手腕 + triggerBack。
        // 决策 260（修正六）：wrad-arms viewmodel 接手第一人称后把枪再往前推 4~5 cm（原 0.085/0.095），
        // 前臂才能从画面下缘入镜、枪体也不再顶满右下角。
        const float fpZ = glm::mix(0.135f, 0.150f, fpReachK);
        const float hipR = fpX + hRight * 0.5f;
        const float hipU = fpY + hUp * 0.4f;
        const float hipF = fpZ + triggerBack + hFwd * 0.4f;
        // 决策 260（修正十一）：铁瞄对齐——旧做法按「包围盒顶面下移 4 mm」近似，既没考虑照门与准星的高度差
        // （准星尖不在屏幕准星上），也没考虑照门 / 机匣被近裁剪面切掉。现在瞄准位由 loadWeapons 测得的
        // 照门 / 准星位置决定：照门放在视轴上距眼 eyeDist 处，adsCorr 让「照门 → 准星尖」连线与视轴平行 →
        // 准星尖恰好投影到屏幕中心（HUD 准星）；近裁剪面在第一人称降到 0.03 m（EditorLayerRuntime）。
        const glm::vec3 hipPos = cameraPos + poseRight * hipR + poseUp * hipU + poseFwd * hipF;
        const glm::vec3 adsPos = cameraPos + poseQuat * gunDef.adsLocal;
        gunCenterWorld = glm::mix(hipPos, adsPos, aimBlend);
        // 动作层位移：呼吸 / 步伐 / 落地 / 换弹 / 切枪 / 拉栓 / 冲刺 / 后坐。
        gunCenterWorld += poseRight * (swayR + bobH);
        gunCenterWorld += poseUp * (swayU + bobV + landDip * 0.55f - 0.070f * reloadPose * actAtten - 0.170f * switchPose * actAtten -
                                    0.060f * boltPose * actAtten - 0.070f * sprintBlend * actAtten);
        gunCenterWorld += poseFwd * (-0.035f * kickSlide * (1.0f - 0.50f * aimBlend) - 0.045f * reloadPose * actAtten +
                                     0.030f * sprintBlend * actAtten - 0.025f * switchPose * actAtten);
    }
    else
    {
        // 第三人称（越肩）：锚点由骨架里扳机侧肩关节（Hero upperarm_l 的世界位置）与枪托 / 握把贴靠几何共同决定。
        // 第三人称（越肩）：锚点直接用骨架里右肩骨（RightArm）的世界位置——侧身角 38° 后右肩自然后移、
        // 左肩前送，左臂才够得到护木。就绪时枪托抵肩窝、枪身沿准星；低姿时枪身放低、往回收。
        glm::vec3 shoulderR = playerFeet + glm::vec3(0.0f, 1.39f, 0.0f) + poseRight * 0.16f - poseFwd * 0.10f;
        glm::vec3 shoulderL = shoulderR;
        if (!playerArmRoots(scene, player, shoulderR, shoulderL))
        {
            if (const auto* armAnim = registry.try_get<CharacterAnimationComponent>(player);
                armAnim != nullptr && armAnim->model != nullptr && armAnim->model->isSkinned() &&
                playerTransform != nullptr)
            {
                const int shoulderIdx = armAnim->model->findNodeByName(playerRig.gunArm);
                if (shoulderIdx >= 0)
                {
                    shoulderR = posedWorldPos(*armAnim->model, playerRenderWorldMatrix(scene, player),
                                              static_cast<uint32_t>(shoulderIdx));
                }
            }
        }
        // 决策 260（修正十九）：枪体锚点改成「枪托底板贴肩窝口袋点」——旧版锚点 = 枪体包围盒中心，直接摆在肩关节前方
        // 半枪长 + 侧移处，枪托落在肩关节附近但方向跟的是瞄准轴而不是躯干，低姿 / 侧身时枪托就会插进胸背。
        // 现在按躯干坐标系（bodyFwd / bodyRight，已含侧身角 bodyBladeDeg）给出口袋点，再用实测持枪几何反推锚点：
        //   gunCenterWorld = pocket − gunAimRot × hold.butt
        // Hero 躯干前表面实测（Idle_Loop）：肩关节前方约 0.085 m、中线方向 0.048 m、下方 0.030 m 处即右肩窝；
        // 低姿收枪时枪托离肩、落在右腰前下方。无枪托手枪改由「扳机手掌心位置 − 握把点」反推。
        const glm::vec3 aimFwdH = glm::normalize(glm::vec3(poseFwd.x, 0.0f, poseFwd.z));
        const glm::vec3 bodyFwd = glm::angleAxis(glm::radians(bodyBladeDeg), kUp) * aimFwdH;
        const glm::vec3 bodyRight = glm::cross(kUp, bodyFwd);
        // 决策 260（修正十九·二）：口袋点按躯干系（bodyRight / kUp / bodyFwd）重新搜索，约束：6 把武器两手腕到肩 ≤ 0.432 m、
        // 枪托底板不进入躯干表面以内、枪体不穿胸。低姿（侧身 44°）(−0.10, −0.02, 0.08)；就绪与瞄准（侧身 62°）(−0.08, +0.01, 0.08)。
        const glm::vec3 pocketLow = shoulderR + bodyRight * -0.100f + kUp * -0.020f + bodyFwd * 0.080f;
        const glm::vec3 pocketHold = shoulderR + bodyRight * -0.080f + kUp * 0.010f + bodyFwd * 0.080f;
        const glm::vec3 pocketAim = shoulderR + bodyRight * -0.080f + kUp * 0.010f + bodyFwd * 0.080f;
        const glm::vec3 pocket = glm::mix(glm::mix(pocketLow, pocketHold, readyBlend), pocketAim, aimBlend);
        if (holdPoint.hasStock)
        {
            gunCenterWorld = pocket - gunAimRot * holdPoint.butt;
        }
        else
        {
            // 决策 260（修正十九·二）：无托手枪的掌心点（躯干系）按同一套约束重搜：
            // 低姿 (−0.14, −0.04, 0.10)；就绪 (−0.10, 0.04, 0.06)；瞄准 (−0.10, 0.02, 0.06)。
            const glm::vec3 palmLow = shoulderR + bodyRight * -0.140f + kUp * -0.040f + bodyFwd * 0.100f;
            const glm::vec3 palmHold = shoulderR + bodyRight * -0.100f + kUp * 0.040f + bodyFwd * 0.060f;
            const glm::vec3 palmAim = shoulderR + bodyRight * -0.100f + kUp * 0.020f + bodyFwd * 0.060f;
            const glm::vec3 palmP = glm::mix(glm::mix(palmLow, palmHold, readyBlend), palmAim, aimBlend);
            gunCenterWorld = palmP - gunAimRot * holdPoint.grip;
        }
        // 动作层位移：呼吸 / 步伐 / 落地 / 换弹 / 切枪 / 拉栓 / 后坐（与第一人称同一套量级，第三人称略减）。
        gunCenterWorld += poseRight * (swayR + bobH);
        gunCenterWorld += poseUp * (swayU + bobV * 0.7f + landDip * 0.40f - 0.070f * reloadPose * actAtten - 0.170f * switchPose * actAtten -
                                    0.050f * boltPose * actAtten);
        gunCenterWorld += poseFwd * (-0.035f * kickSlide - 0.045f * reloadPose * actAtten);
    }

    // ---- 手部目标（世界）----
    // 决策 260（修正九）：握点必须跟着枪身的「动作层旋转」（呼吸 / 步伐 / 后坐 / 换弹 / 拉栓 / 切枪 / 冲刺）一起转。
    // 旧写法把手腕目标钉在姿态空间里，枪体却在手心里自转（后坐 3.6° × 0.12 m 杠杆 ≈ 8 mm，步伐横滚 ≈ 2 mm），
    // 视觉上就是「枪相对手抖」。swayDelta = 枪身姿态相对 poseQuat 的旋转（去掉姿态基准与模型对齐 align）。
    const glm::quat swayDelta = gunRot * glm::inverse(poseQuat * gunDef.align);
    const glm::mat3 swayM = glm::mat3_cast(swayDelta);
    // 决策 260（修正九）：枪身实际朝向——枪管在模型空间里的方向（centerLocal → muzzleLocal）与枪身上方经 gunRot 旋到世界。
    // （gunRot * kForward 不是枪管方向：模型对齐 align 把枪管转到了 pose 空间的前方，kForward 只是模型的 Z 轴。）
    // 决策 260（修正十六）：muzzleLocal 本身就是「相对包围盒中心的枪口偏移」（loadWeapons: (muzzleModel - centerModel) * scale），
    // 旧写法又减了一次 centerLocal（模型原点的偏移），枪管方向被算歪 8°~20°（kar98k 19.7°、tokarev 17.8°），
    // 第三人称手腕按这个方向偏移时手就贴不到握把 / 护木上。
    const glm::vec3 barrelModelDir = glm::normalize(gunDef.muzzleLocal);
    const glm::vec3 gunFwdWorld = glm::normalize(glm::mat3_cast(gunRot) * barrelModelDir);
    const glm::vec3 gunUpWorld = glm::normalize(glm::mat3_cast(gunRot) * kUp);
    const float handDropR = firstPersonFlag ? 0.095f : 0.040f;
    const float handDropL = firstPersonFlag ? 0.015f : 0.055f;
    const glm::vec3 gunRightWorld = glm::normalize(glm::cross(gunUpWorld, gunFwdWorld));
    glm::vec3 wristR(0.0f);
    glm::vec3 wristL(0.0f);
    glm::quat handRotR(1.0f, 0.0f, 0.0f, 0.0f);
    glm::quat handRotL(1.0f, 0.0f, 0.0f, 0.0f);
    bool orientedHands = false;
    if (firstPersonFlag)
    {
        wristR = gunCenterWorld + swayM * (-poseFwd * triggerBack - poseUp * handDropR);
        wristL = gunCenterWorld + swayM * (poseFwd * (foreFwd - 0.02f) - poseUp * handDropL);
        if (reloadLeave > 0.0f)
        {
            const glm::vec3 magTarget = gunCenterWorld + swayM * (-poseRight * 0.045f - poseUp * 0.135f + poseFwd * (triggerBack * 0.55f));
            wristL = glm::mix(wristL, magTarget, reloadLeave);
        }
        if (boltPose > 0.0f)
        {
            const glm::vec3 boltTarget = gunCenterWorld + swayM * (poseRight * 0.055f + poseUp * 0.050f +
                                                                   poseFwd * (triggerBack * 0.42f - 0.030f * boltPose));
            wristR = glm::mix(wristR, boltTarget, boltPose);
        }
    }
    else
    {
        // 决策 260（修正十九）：第三人称手部目标——掌心按实测枪体表面贴靠点取位，手腕 = 贴掌点 − R_hand × 局部掌面偏移；
        // 手骨朝向按枪身实际朝向构造。Hero hand_l（扳机手，解剖学右手）：局部 +X = 掌心法线、+Y 指向指尖、+Z 拇指侧；
        // hand_r（支撑手，解剖学左手）是 −X 镜像（掌心法线 = −X、拇指侧 = +Z，右手系下 R = [−P, F, −(P×F)]）。
        const glm::mat3 gunM = glm::mat3_cast(gunAimRot); // 瞄准空间 → 世界
        // 修正十九·三：扳机手——掌心朝 −gunRight（贴握把右侧），指根顺枪管向前（不再上抬 12°：上抬会让指节排整体下移），
        // palmR 改用「虎口 / 食指根」掌面点 (0.0304, 0.090, 0.025)，接触点由实测扳机点反推（holdPoint.triggerContact）。
        const glm::vec3 pT = glm::normalize(-gunRightWorld);
        const glm::vec3 fT = glm::normalize(gunFwdWorld - pT * glm::dot(gunFwdWorld, pT));
        handRotR = glm::quat_cast(glm::mat3(pT, fT, glm::cross(pT, fT)));
        const glm::vec3 palmR(0.0304f, 0.090f, 0.025f);
        const glm::vec3 contactR = gunCenterWorld + gunM * holdPoint.triggerContact;
        wristR = contactR - handRotR * palmR;
        // 修正十九·四：支撑手（Hero hand_r）「指环包住护木管轴」——离线手部骨架模型（wrap8.py）对每把枪求出四指逐指剂量、
        // hand_r 局部握持轴 supportAxis 与指环中点 supportCage：R = R0(掌心朝 +gunUp、指根朝 +gunRight) × align(supportAxis → gunFwd)，
        // 手腕 = 管轴点 − R × supportCage，四指成环紧包护木、拇指沿护木左侧指向右前。
        // 手枪（supportPalmRight）沿用旧路径：掌心朝 +gunRight 贴握把左侧、指根顺枪管，四指从前方绕到右侧。
        const glm::vec3 palmL(-0.0304f, 0.055f, -0.005f);
        if (holdPoint.supportPalmRight)
        {
            const glm::vec3 pS = gunRightWorld;
            const glm::vec3 fS = glm::normalize(gunFwdWorld - pS * glm::dot(gunFwdWorld, pS));
            handRotL = glm::quat_cast(glm::mat3(-pS, fS, -glm::cross(pS, fS)));
            const glm::vec3 contactL0 = gunCenterWorld + gunM * holdPoint.supportCenter;
            wristL = contactL0 - handRotL * palmL;
        }
        else
        {
            const glm::vec3 pS = gunUpWorld;
            const glm::vec3 fS = glm::normalize(glm::cross(pS, gunFwdWorld));
            const glm::mat3 r0(-pS, fS, -glm::cross(pS, fS));
            const glm::mat3 grip = r0 * glm::mat3_cast(rotBetween(glm::normalize(holdPoint.supportAxis), kForward));
            handRotL = glm::quat_cast(grip);
            const glm::vec3 tubeWorld = gunCenterWorld + gunM * holdPoint.supportCenter;
            wristL = tubeWorld - grip * holdPoint.supportCage;
        }
        // 支撑手够不到护木时沿枪轴往枪托方向滑动（不低于握把前 5 cm），滑到手臂自然可及的位置。
        glm::vec3 reachRootR(0.0f);
        glm::vec3 reachRootL(0.0f);
        if (playerArmRoots(scene, player, reachRootR, reachRootL))
        {
            const glm::vec3 slideDir = gunM * kForward;
            const glm::vec3 d0 = wristL - reachRootL;
            const float reachL = armReachL * 0.97f;
            const float d0sq = glm::dot(d0, d0);
            float slide = 0.0f;
            if (d0sq > reachL * reachL)
            {
                const float b = glm::dot(d0, slideDir);
                const float disc = b * b - (d0sq - reachL * reachL);
                if (disc > 0.0f)
                    slide = -b - std::sqrt(disc);
            }
            const float slideMin = std::min((holdPoint.triggerContact.z + 0.050f) - holdPoint.supportCenter.z, 0.0f);
            slide = std::max(slide, slideMin);
            if (std::abs(slide) > 1e-4f)
                wristL += slideDir * slide;
        }
        // 换弹：前手离开护木去弹匣井（握把下方偏前）；拉栓：扳机手去机匣右上方拉栓。
        if (reloadLeave > 0.0f)
        {
            const glm::vec3 magContact = gunCenterWorld + gunM * glm::vec3(holdPoint.grip.x - 0.008f, holdPoint.grip.y - 0.075f, holdPoint.grip.z + 0.055f);
            wristL = glm::mix(wristL, magContact - handRotL * palmL, reloadLeave);
        }
        if (boltPose > 0.0f)
        {
            const glm::vec3 boltContact = gunCenterWorld + gunM * glm::vec3(holdPoint.grip.x + 0.004f, holdPoint.grip.y + 0.080f, holdPoint.grip.z + 0.090f);
            wristR = glm::mix(wristR, boltContact - handRotR * palmR, boltPose);
        }
        orientedHands = true;
    }

    // ---- 可达性修正：手臂长度是硬约束，手腕目标够不着时把枪体（连同双手目标）沿「前」轴往身体方向收，
    //      保证双手始终真的握在枪上（而不是手臂绷直、手悬在枪外）。----
    glm::vec3 shoulderR(0.0f);
    glm::vec3 shoulderL(0.0f);
    // 决策 260（修正八）：viewmodel 手臂只属于第一人称——第一人称时确保实体存在（并标记为渲染帧驱动，
    // 否则它会和相机 / 枪错开半拍），第三人称时销毁（用户反馈：切到第三人称后那双手留在原地不跟人走）。
    if (firstPersonFlag && viewArmsEntity == entt::null && viewArmsModel != nullptr && viewArmsModel->isSkinned())
    {
        viewArmsEntity = scene.createModelEntity("Combat View Arms", viewArmsModel,
                                                 glm::vec3(0.0f, -5000.0f, 0.0f),
                                                 glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                                 glm::vec3(viewArmsScale));
        if (viewArmsEntity != entt::null)
            scene.setRenderDriven(viewArmsEntity, true);
    }
    else if (!firstPersonFlag && viewArmsEntity != entt::null)
    {
        if (registry.valid(viewArmsEntity))
            scene.destroyEntity(viewArmsEntity);
        viewArmsEntity = entt::null;
    }

    const bool viewArmsFP = firstPersonFlag && viewArmsModel != nullptr && viewArmsEntity != entt::null;
    const bool haveRoots = !viewArmsFP && playerArmRoots(scene, player, shoulderR, shoulderL);
    if (haveRoots)
    {
        // 决策 260（修正十六）：扳机手够不着时把整把枪沿枪轴往身体方向收（手仍握在枪上）。
        for (int reachIt = 0; reachIt < 4; ++reachIt)
        {
            const float exR = glm::length(wristR - shoulderR) - armReachR;
            if (exR <= 1e-4f)
                break;
            const float pull = std::min(exR, 0.12f);
            const glm::vec3 pullDir = firstPersonFlag ? poseFwd : gunFwdWorld;
            gunCenterWorld -= pullDir * pull;
            wristR -= pullDir * pull;
            wristL -= pullDir * pull;
        }
        // 托前手够不着护木时只把这只手夹到臂展球面上（手臂自然伸直、手落在枪身上），不再把枪拖进胸口。
        if (!firstPersonFlag)
        {
            const glm::vec3 toL = wristL - shoulderL;
            const float dL = glm::length(toL);
            if (dL > armReachL)
                wristL = shoulderL + toL * (armReachL / dL);
        }
    }

    // ---- 解双臂 IK 并写回蒙皮姿态 ----
    if (viewArmsFP)
    {
        // 第一人称：开源 viewmodel 手臂（wrad-arms）以相机系摆位并 IK 到扳机手 / 托前手；士兵骨架手臂不再参与。
        // 决策 260（修正九）：手掌朝向用枪身实际朝向（gunRot），与腕部落点一样跟随动作层旋转。
        solveViewModelArms(scene, poseQuat, cameraPos, wristR, wristL, gunFwdWorld, gunUpWorld);
    }
    else if (const auto* anim = registry.try_get<CharacterAnimationComponent>(player);
        anim != nullptr && anim->model && anim->model->isSkinned() && playerTransform != nullptr)
    {
        HandTarget targetR;
        targetR.wrist = wristR;
        targetR.rot = handRotR;
        targetR.oriented = orientedHands;
        targetR.curl = orientedHands ? (1.0f - 0.65f * boltPose) : 0.0f;
        targetR.trigger = true;
        targetR.dose = 1.0f;
        HandTarget targetL;
        targetL.wrist = wristL;
        targetL.rot = handRotL;
        targetL.oriented = orientedHands;
        targetL.curl = orientedHands ? (1.0f - 0.55f * reloadLeave) : 0.0f;
        targetL.trigger = false;
        targetL.dose = holdPoint.supportPalmRight ? 0.45f : 1.0f;
        targetL.fingerDose = holdPoint.supportPalmRight ? glm::vec4(0.0f) : holdPoint.supportDose;
        targetL.thumbDir = holdPoint.supportPalmRight ? glm::vec3(0.0f) : holdPoint.supportThumb;
        solvePlayerArms(scene, player, poseQuat, targetR, targetL, true, gunFwdWorld, gunUpWorld);
    }
    // 决策 260（修正十四）：姿态层改过腿骨 / 脊柱，而上面没走手臂 IK（没重建蒙皮）时自己重建一次。
    if ((airPoseApplied || upperAimPoseApplied) && !viewArmsFP && playerPosedModel != nullptr)
        playerPosedModel->rebuildSkinnedPose();

    // 调试输出（r.combat.debugPose=1，每 30 帧一次）。
    if (debugPoseFlag && (debugPoseCounter++ % 30) == 0)
    {
        glm::vec3 handR(0.0f);
        glm::vec3 handL(0.0f);
        if (const auto* dbgAnim = registry.try_get<CharacterAnimationComponent>(player);
            dbgAnim != nullptr && dbgAnim->model != nullptr && playerTransform != nullptr)
        {
            const Model& dm = *dbgAnim->model;
            const glm::mat4 ew = playerRenderWorldMatrix(scene, player);
            const int hr = dm.findNodeByName(playerRig.gunHand);
            const int hl = dm.findNodeByName(playerRig.supportHand);
            if (hr >= 0)
                handR = posedWorldPos(dm, ew, static_cast<uint32_t>(hr));
            if (hl >= 0)
                handL = posedWorldPos(dm, ew, static_cast<uint32_t>(hl));
        }
        std::cout << "[CombatPose] fp=" << (firstPersonFlag ? 1 : 0) << " aim=" << aimBlend << " kick=" << kickSlide
                  << " ready=" << readyBlend << " sprint=" << sprintBlend << " dip=" << camDipMetres
                  << " rl=" << reloadPose << " bl=" << boltPose << " sw=" << switchPose
                  << " gun=(" << gunCenterWorld.x << "," << gunCenterWorld.y << "," << gunCenterWorld.z << ")"
                  << " cam=(" << cameraPos.x << "," << cameraPos.y << "," << cameraPos.z << ")"
                  << " reachR=" << (haveRoots ? glm::length(wristR - shoulderR) : 0.0f) << "/" << armReachR
                  << " reachL=" << (haveRoots ? glm::length(wristL - shoulderL) : 0.0f) << "/" << armReachL
                  << " errR=" << glm::length(wristR - handR) << " errL=" << glm::length(wristL - handL)
                  << " fov=" << fovScale << "\n";
    }

    const glm::vec3 anchorPos = gunCenterWorld;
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
    // 决策 260（修正四）：开火后保持「就绪」姿态一小段时间（第三人称低姿→举枪）；栓动步枪触发拉栓。
    fireHoldTimer = 1.15f;
    if (ws.boltCycle)
    {
        boltDuration = std::max(0.30f, std::min(ws.cycleSeconds * 0.82f, 0.95f));
        boltTimer = boltDuration;
    }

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
    // 决策 260（岩石碰撞）：子弹同样被散石挡住（spawnSparks 走石头表面）。
    req.surfaces = scene::TraceSurface::Terrain | scene::TraceSurface::Voxel |
                   scene::TraceSurface::Rock;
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
    // 决策 260（修正八）：敌兵走位与敌兵枪每渲染帧重写，不参与模拟插值。
    scene.setRenderDriven(e.entity, true);
    if (enemyGunModel)
    {
        e.gunEntity = scene.createModelEntity("Raider Weapon", enemyGunModel,
            pos + glm::vec3(0.0f, 1.15f, 0.0f), rot, glm::vec3(enemyGunScale));
        if (e.gunEntity != entt::null)
            scene.setRenderDriven(e.gunEntity, true);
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

// 决策 260（修正九）：角色「这一帧被画出来的」世界矩阵——与 SceneGpuBatch / GeometrySystem 用同一套插值
// （上一 tick 位姿 previousMatrix ↔ 当前局部变换）。枪锚点、肩根与手臂 IK 全部基于它，枪 / 手才会和
// 渲染出来的角色骨架落在同一时刻；否则枪每帧相对插值后的角色错开半个 tick，看着就是「人不抖枪抖」。
glm::mat4 Combat::playerRenderWorldMatrix(Scene& scene, entt::entity player) const
{
    const entt::registry& registry = scene.getRegistry();
    const TransformComponent* pt = registry.try_get<TransformComponent>(player);
    if (pt == nullptr)
        return glm::mat4(1.0f);
    const glm::mat4 current = glm::translate(glm::mat4(1.0f), pt->getTranslation()) *
                              glm::mat4_cast(pt->getOrientation()) *
                              glm::scale(glm::mat4(1.0f), pt->getScale());
    const WorldTransformComponent* wt = registry.try_get<WorldTransformComponent>(player);
    if (wt == nullptr || !wt->valid)
        return current;
    const float alpha = scene.renderInterpolationAlpha();
    if (scene::shouldInterpolateTransform(*wt, alpha, scene.simulationTick()))
        return scene::interpolateTransform(wt->previousMatrix, current, alpha);
    return current;
}

bool Combat::playerArmRoots(Scene& scene, entt::entity player, glm::vec3& shoulderR, glm::vec3& shoulderL) const
{
    entt::registry& registry = scene.getRegistry();
    const auto* anim = registry.try_get<CharacterAnimationComponent>(player);
    const TransformComponent* pt = registry.try_get<TransformComponent>(player);
    if (anim == nullptr || anim->model == nullptr || !anim->model->isSkinned() || pt == nullptr)
        return false;
    const Model& model = *anim->model;
    const int upR = model.findNodeByName(playerRig.gunArm);
    const int upL = model.findNodeByName(playerRig.supportArm);
    if (upR < 0 || upL < 0)
        return false;
    const glm::mat4 entityWorld = playerRenderWorldMatrix(scene, player);
    shoulderR = posedWorldPos(model, entityWorld, static_cast<uint32_t>(upR));
    shoulderL = posedWorldPos(model, entityWorld, static_cast<uint32_t>(upL));
    return true;
}

bool Combat::applyPlayerAirPose(Model& model, bool grounded, float verticalVelocity, float sdt)
{
    // 决策 260（修正十四）：Soldier.glb 只有 Idle / Run / TPose / Walk，没有跳跃 clip（Character.glb 才有
    // Jump / Jump_Idle / Jump_Land），第三人称里腾空时角色就是「直着身子、上一帧跑姿定在空中上下飘」。
    // 这里按控制器真实的竖直速度叠一层程序化姿态：
    //   * 上升（airRise）：收腿——髋屈曲（大腿向前抬）、膝屈曲（小腿后收）、脚背微勾；
    //   * 下落（airFall）：伸腿准备落地——左右腿略前后分开、脚尖绷直（plantar flexion）；
    //   * 落地（landPose，跟随 landDip 弹簧）：压膝下蹲 + 躯干前倾，并按腿长缩短量压低 Hips 让脚仍踩在地面。
    // 骨骼局部轴（Soldier.glb 静止姿态，docs/30-systems/combat.md §4.14）：腿骨局部 +X 指向角色左侧、+Y 沿骨向下、
    // +Z 指向角色背后——绕局部 +X 正角把大腿 / 小腿由向下转向后方，所以髋屈曲取负角、膝屈曲取正角；
    // 脊柱骨 +Y 向上，正角 = 前倾；脚骨正角 = 绷脚尖。
    if (!model.isSkinned())
        return false;

    const float airTarget = grounded ? 0.0f : 1.0f;
    airBlend += (airTarget - airBlend) * std::min(1.0f, (grounded ? 16.0f : 24.0f) * sdt);
    const float riseTarget = grounded ? 0.0f : glm::clamp(verticalVelocity / 5.2f, 0.0f, 1.0f);
    const float fallTarget = grounded ? 0.0f : glm::clamp(-verticalVelocity / 4.6f, 0.0f, 1.0f);
    airRise += (riseTarget - airRise) * std::min(1.0f, 16.0f * sdt);
    airFall += (fallTarget - airFall) * std::min(1.0f, 16.0f * sdt);
    const float landTarget = glm::clamp(-landDip / 0.085f, 0.0f, 1.0f);
    landPose += (landTarget - landPose) * std::min(1.0f, 34.0f * sdt);
    if (airBlend < 0.003f && landPose < 0.003f)
        return false;

    const float rise = airRise * airBlend;
    const float fall = airFall * airBlend;
    const float land = landPose;
    if (rise + fall + land < 0.003f)
        return false;

    std::vector<SkeletonNode>& nodes = model.mutablePosedSkeletonNodes();
    const glm::vec3 boneX(1.0f, 0.0f, 0.0f);
    auto addBone = [&](const char* boneName, float degrees)
    {
        if (std::abs(degrees) < 0.02f)
            return;
        const int idx = model.findNodeByName(boneName);
        if (idx < 0 || static_cast<std::size_t>(idx) >= nodes.size())
            return;
        nodes[idx].rotation = glm::normalize(nodes[idx].rotation *
                                              glm::angleAxis(glm::radians(degrees), boneX));
    };

    // 腿：上升像跃起——左腿（前导腿）高抬膝收紧，右腿在后略蹬伸；下落前后分腿、双腿伸开准备着地；落地压膝。
    // 决策 260（修正十四）：幅度比首版（髋 -22° / 膝 33°）加大到前导腿髋 ~-54°、膝 ~+72°，反面读起来才有「收腿」。
    const float hipDeg = -(48.0f * rise + 8.0f * fall + 34.0f * land);
    const float kneeDeg = 68.0f * rise + 14.0f * fall + 70.0f * land;
    addBone(playerRig.thighLead, hipDeg * 1.12f - 6.0f * fall);
    addBone(playerRig.thighRear, hipDeg * 0.55f + 16.0f * rise + 6.0f * fall);
    addBone(playerRig.calfLead, kneeDeg * 1.05f);
    addBone(playerRig.calfRear, kneeDeg * 0.70f + 8.0f * rise + 2.0f * fall);
    // 脚：上升勾脚背（前导脚微勾、后蹬脚绷直），下落绷脚尖准备触地。
    addBone(playerRig.footLead, -10.0f * rise + 18.0f * fall + 4.0f * land);
    addBone(playerRig.footRear, -4.0f * rise + 22.0f * fall + 4.0f * land);

    // 躯干：腾空略前倾，落地前倾更多；头略抬保持平视。
    const float spineDeg = 4.0f * rise + 3.0f * fall + 8.0f * land;
    addBone(playerRig.spine0, spineDeg);
    addBone(playerRig.spine1, spineDeg * 0.8f);
    addBone(playerRig.spine2, spineDeg * 0.6f);
    addBone(playerRig.head, -(spineDeg * 0.9f));

    // 落地压膝时压低骨盆：按叠加上去的髋 / 膝屈曲量算大腿 + 小腿的竖直缩短量（Soldier.glb 单位 cm），
    // 脚底仍停在地面而不是随屈膝一起离地。Hips 的父节点 "Character" 局部 +Z 才是世界向上（根节点带
    // −90° X 旋转与 0.01 缩放），所以改 Hips.translation.z。
    if (land > 0.01f)
    {
        const int hipsIdx = model.findNodeByName(playerRig.hips);
        if (hipsIdx >= 0 && static_cast<std::size_t>(hipsIdx) < nodes.size())
        {
            const float kThighCm = playerRig.thighLen;   // 大腿骨长（Soldier 厘米 / Hero 米）
            const float kShinCm = playerRig.shinLen;     // 小腿骨长
            const float hRad = glm::radians(-hipDeg);
            const float kRad = glm::radians(kneeDeg);
            const float vertical = kThighCm * std::cos(hRad) + kShinCm * std::cos(hRad - kRad);
            const float shortenCm = (kThighCm + kShinCm) - vertical;
            nodes[hipsIdx].translation.z -= std::max(0.0f, shortenCm);
        }
    }
    return true;
}

bool Combat::applyPlayerUpperAimPose(Model& model, float aimPitchRad, float aimBlend, float bodyBladeDeg)
{
    // 决策 260（修正十七）：第三人称里镜头抬头 / 低头时，如果只让手臂把枪举向天空、躯干与头仍保持直立，
    // 看上去就是「只有右手向上移动」，不是真人动作。这里按人体关节活动范围把视线俯仰分给
    // 胸椎（spine0/1/2）→ 颈 → 头，并让颈 / 头绕模型竖直轴回正 bodyBlade（侧身站姿胸口朝右前 38°，脸仍沿准星看）。
    // 骨骼局部轴（Soldier.glb 与 Hero.glb 实测一致）：+X = 角色左侧、+Y 沿骨向上、+Z 朝前；
    // 右乘 angleAxis(+θ, 局部 X) = 前倾 / 点头（低头为正、抬头为负）。
    // 俯仰：低头时脊柱承担 0.50（上限 36°），抬头时脊柱后仰只取 0.38（上限 −22°，腰椎后伸本来就小），余量给颈 / 头；
    // 待机 / 低姿跟随镜头的 68%，瞄准（aimBlend→1）跟随 95%～100%。
    if (!model.isSkinned())
        return false;

    const glm::vec3 boneX(1.0f, 0.0f, 0.0f);
    const glm::vec3 boneY(0.0f, 1.0f, 0.0f);
    // 决策 260（修正十九）：从「脊柱 50% / 抬头只 38%」改成「全量跟随视线」——
    // 用户反馈（m42850）：头部 / 脸的朝向要模拟视线，在人体合理旋转范围内跟着瞄准方向走。
    // 俯仰：脊柱承担 45%（低头 ≤ 30°、抬头 ≤ 18°），余量给颈（≤ ±35°）与头（低头 ≤ 30°、抬头 ≤ 25°），
    // 三者上限合计低头 95° / 抬头 78°，覆盖整条俯仰钳制范围（±85° 内几乎完全跟住）。
    // 偏航：目标 = 「角色模型正前方沿瞄准水平方向」；动画本身带躯干扭转（Idle_Loop 实测胸口已偏 ~20°），
    // 所以不能直接用 −bodyBladeDeg，改为量当前胸口 / 头的实际朝向再补差值（限制 ±55°，避免拧脖子）。
    const float pitchDeg = glm::degrees(aimPitchRad); // >0 低头、<0 抬头
    const float trackK = glm::mix(0.72f, 1.0f, aimBlend);
    const float spineTotal = glm::clamp(pitchDeg * 0.45f, -18.0f, 30.0f) * trackK;
    const float remaining = pitchDeg * trackK - spineTotal;
    const float neckPitch = glm::clamp(remaining * 0.45f, -35.0f, 35.0f);
    const float headPitch = glm::clamp(remaining * 0.55f, -25.0f, 30.0f);
    float yawComp = 0.0f;
    {
        const int spine2Idx = model.findNodeByName(playerRig.spine2);
        const int headIdx = model.findNodeByName(playerRig.head);
        if (spine2Idx >= 0 && headIdx >= 0)
        {
            const float aimYawModel = glm::radians(-(bodyBladeDeg + playerRig.yawOffsetDeg));
            const glm::vec3 aimDirModel = glm::angleAxis(aimYawModel, boneY) * kForward;
            const glm::vec3 headFwd = posedWorldRot(model, glm::mat4(1.0f), static_cast<uint32_t>(headIdx)) * kForward;
            float delta = std::atan2(aimDirModel.x, aimDirModel.z) - std::atan2(headFwd.x, headFwd.z);
            while (delta > glm::pi<float>()) delta -= 2.0f * glm::pi<float>();
            while (delta < -glm::pi<float>()) delta += 2.0f * glm::pi<float>();
            yawComp = glm::clamp(glm::degrees(delta), -55.0f, 55.0f);
        }
    }
    if (std::abs(spineTotal) < 0.02f && std::abs(yawComp) < 0.02f)
        return false;

    std::vector<SkeletonNode>& nodes = model.mutablePosedSkeletonNodes();
    auto addPitch = [&](const char* boneName, float degrees)
    {
        if (std::abs(degrees) < 0.02f)
            return;
        const int idx = model.findNodeByName(boneName);
        if (idx < 0 || static_cast<std::size_t>(idx) >= nodes.size())
            return;
        nodes[idx].rotation = glm::normalize(nodes[idx].rotation * glm::angleAxis(glm::radians(degrees), boneX));
    };
    // 偏航绕「模型竖直轴」而不是骨骼局部 Y：点头时头骨的局部 Y 会前倾十几度，沿它转会把转头带出侧倾。
    auto addYawVertical = [&](const char* boneName, float degrees)
    {
        if (std::abs(degrees) < 0.02f)
            return;
        const int idx = model.findNodeByName(boneName);
        if (idx < 0 || static_cast<std::size_t>(idx) >= nodes.size())
            return;
        const int32_t parent = nodes[idx].parent;
        glm::quat parentRot(1.0f, 0.0f, 0.0f, 0.0f);
        if (parent >= 0)
            parentRot = posedWorldRot(model, glm::mat4(1.0f), static_cast<uint32_t>(parent));
        const glm::quat yawWorld = glm::angleAxis(glm::radians(degrees), boneY);
        const glm::quat localYaw = glm::inverse(parentRot) * yawWorld * parentRot;
        nodes[idx].rotation = glm::normalize(localYaw * nodes[idx].rotation);
    };

    // 脊柱三段按 22 / 36 / 42 % 分配：下段（腰）动得少，中上段（胸椎）动得多。
    addPitch(playerRig.spine0, spineTotal * 0.22f);
    addPitch(playerRig.spine1, spineTotal * 0.36f);
    addPitch(playerRig.spine2, spineTotal * 0.42f);
    addPitch(playerRig.neck, neckPitch);
    addPitch(playerRig.head, headPitch);
    // 侧身站姿回正：颈 45 %、头 55 %，合计抵消 bodyBlade。
    addYawVertical(playerRig.neck, yawComp * 0.45f);
    addYawVertical(playerRig.head, yawComp * 0.55f);
    return true;
}

bool Combat::solvePlayerArms(Scene& scene, entt::entity player, const glm::quat& poseQuat,
                             const HandTarget& targetRight, const HandTarget& targetLeft, bool useLeftHand,
                             const glm::vec3& gunFwdWorld, const glm::vec3& gunUpWorld)
{
    entt::registry& registry = scene.getRegistry();
    const auto* anim = registry.try_get<CharacterAnimationComponent>(player);
    const TransformComponent* pt = registry.try_get<TransformComponent>(player);
    if (anim == nullptr || anim->model == nullptr || !anim->model->isSkinned() || pt == nullptr)
        return false;
    Model& model = *anim->model;
    const int upR = model.findNodeByName(playerRig.gunArm);
    const int foR = model.findNodeByName(playerRig.gunForeArm);
    const int haR = model.findNodeByName(playerRig.gunHand);
    const int upL = model.findNodeByName(playerRig.supportArm);
    const int foL = model.findNodeByName(playerRig.supportForeArm);
    const int haL = model.findNodeByName(playerRig.supportHand);
    if (upR < 0 || foR < 0 || haR < 0 || upL < 0 || foL < 0 || haL < 0)
        return false;

    const glm::mat4 entityWorld = playerRenderWorldMatrix(scene, player);
    const glm::vec3 fwd = poseQuat * kForward;
    const glm::vec3 right = poseQuat * glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 up = poseQuat * kUp;
    // 肘部朝向：都往下、往外（右肘向右下，左肘向左下）。第一人称肘部往前送一点，避免右前臂横切近裁剪面。
    const glm::vec3 poleR = firstPersonFlag ? (right * 0.55f - up * 0.95f + fwd * 0.25f)
                                            : (right * 0.50f - up * 0.92f - fwd * 0.25f);
    const glm::vec3 poleL = firstPersonFlag ? (-right * 0.45f - up * 0.85f + fwd * 0.30f)
                                            : (-right * 0.30f - up * 0.92f + fwd * 0.20f);

    std::vector<SkeletonNode>& nodes = model.mutablePosedSkeletonNodes();
    auto solveArm = [&](int upperIdx, int foreIdx, int handIdx, const HandTarget& target,
                        const glm::vec3& poleDir, const glm::vec3& handDirWorld, float& outReach,
                        glm::quat& outUpPose, glm::quat& outFoPose, glm::quat& outHaPose) -> bool
    {
        const glm::vec3& wristTarget = target.wrist;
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
        outReach = 0.92f * (l1 + l2);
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
        nodes[upNode].rotation = glm::normalize(glm::inverse(parentRot) * upNew);
        nodes[foNode].rotation = glm::normalize(glm::inverse(upNew) * foNew);
        // 手骨：先取绑定（T-pose）局部旋转（手掌沿前臂伸直），再把「前臂方向」旋到期望的握持方向
        // handDirWorld（通常 = 枪口朝向 poseFwd）：手指顺着握把 / 护木往前搭，而不是沿着前臂翘到镜头前。
        // 动画片段（Idle/Run）里的手骨旋转是给自然摆臂用的，必须覆盖。
        const std::vector<SkeletonNode>& restNodes = model.restSkeletonNodes();
        if (target.oriented)
        {
            // 决策 260（修正十九）：第三人称直接给定手的朝向（掌心贴枪体表面、指根顺枪管），
            // 手骨局部旋转 = 前臂新世界旋转的逆 × 目标世界旋转。
            nodes[haNode].rotation = glm::normalize(glm::inverse(foNew) * target.rot);
        }
        else if (haNode < restNodes.size())
        {
            glm::quat handLocal = restNodes[haNode].rotation;
            const glm::vec3 foDirRaw = wristNew - elbowNew;
            if (glm::length(foDirRaw) > 1e-4f && glm::length(handDirWorld) > 1e-4f)
            {
                const glm::vec3 foDir = foDirRaw / glm::length(foDirRaw);
                const glm::quat delta = rotBetween(foDir, glm::normalize(handDirWorld));
                handLocal = glm::normalize(glm::inverse(foNew) * delta * foNew * handLocal);
            }
            nodes[haNode].rotation = handLocal;
        }
        // 决策 260（修正十五）：记录三根骨骼在「姿态空间」（poseQuat 逆）里的世界朝向，供不同骨架的敌兵重定向。
        const glm::quat invPose = glm::inverse(poseQuat);
        outUpPose = glm::normalize(invPose * upNew);
        outFoPose = glm::normalize(invPose * foNew);
        outHaPose = glm::normalize(invPose * posedWorldRot(model, entityWorld, haNode));
        return true;
    };

    // 手臂骨长是常量：第一次解算后记下来给可达性修正用（先解右臂拿到右上臂长度也无妨，两边逐帧稳定）。
    float reachR = armReachR;
    float reachL = armReachL;
    // 扳机手（右手，Left* 链）手指沿枪身略向上包住握把；托前手（左手，Right* 链）手指沿护木略向下托住。
    // 决策 260（修正九）：手掌朝向也跟着枪身实际旋转（枪管方向 / 枪身上方，含呼吸 / 后坐 / 换弹倾斜），
    // 不再用姿态空间的 fwd/up。
    const glm::vec3 handDirTrigger = glm::normalize(gunFwdWorld + gunUpWorld * 0.12f);
    const glm::vec3 handDirSupport = glm::normalize(gunFwdWorld + glm::cross(gunUpWorld, gunFwdWorld) * 0.08f);
    glm::quat poseUpR(1.0f, 0.0f, 0.0f, 0.0f), poseFoR(1.0f, 0.0f, 0.0f, 0.0f), poseHaR(1.0f, 0.0f, 0.0f, 0.0f);
    glm::quat poseUpL(1.0f, 0.0f, 0.0f, 0.0f), poseFoL(1.0f, 0.0f, 0.0f, 0.0f), poseHaL(1.0f, 0.0f, 0.0f, 0.0f);
    const bool okR = solveArm(upR, foR, haR, targetRight, poleR, handDirTrigger, reachR, poseUpR, poseFoR, poseHaR);
    bool ok = okR;
    if (useLeftHand)
    {
        const bool okL = solveArm(upL, foL, haL, targetLeft, poleL, handDirSupport, reachL, poseUpL, poseFoL, poseHaL);
        ok = okR && okL;
    }
    armReachR = reachR;
    armReachL = reachL;
    if (!ok)
        return false;
    // 决策 260（修正十九）：手指握持——Hero 手骨局部 +X 屈曲（向掌心弯，实测 index 60° 时指尖落进掌心侧），
    // 按 curl（0=张手 1=握紧）给 index/middle/ring/pinky/thumb 三节写固定弯曲角（握把 / 护木握持姿态），
    // 扳机手食指只弯 42%（搭在扳机上）、拇指 55%（其余手指 100%）；支撑手全指 100%、拇指 55%。
    if (playerRig.hero && (targetRight.oriented || targetLeft.oriented))
    {
        const std::vector<SkeletonNode>& restNodes = model.restSkeletonNodes();
        static const char* kFingerNames[5][3] = {
            { "index_01", "index_02", "index_03" }, { "middle_01", "middle_02", "middle_03" },
            { "ring_01", "ring_02", "ring_03" },   { "pinky_01", "pinky_02", "pinky_03" },
            { "thumb_01", "thumb_02", "thumb_03" } };
        static const float kFingerDeg[5][3] = {
            { 52.0f, 68.0f, 36.0f }, { 56.0f, 74.0f, 40.0f }, { 58.0f, 76.0f, 40.0f },
            { 60.0f, 76.0f, 38.0f }, { 14.0f, 15.0f, 11.0f } };
        auto applyCurl = [&](const HandTarget& target, const char* suffix, const glm::vec3& thumbRestDir)
        {
            if (!target.oriented)
                return;
            const float amount = glm::clamp(target.curl, 0.0f, 1.0f);
            if (amount < 0.01f)
                return;
            // 修正十九·四：拇指目标方向（hand 局部）——把 rest 拇指方向（thumb_01 → thumb_03）转到 target.thumbDir。
            const bool aimThumb = glm::dot(target.thumbDir, target.thumbDir) > 1e-6f;
            const glm::quat thumbFix = aimThumb ? rotBetween(thumbRestDir, target.thumbDir) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            const bool perFinger = glm::dot(target.fingerDose, target.fingerDose) > 1e-6f;
            for (int f = 0; f < 5; ++f)
            {
                // 修正十九·三/四：扳机手（Hero hand_l）食指 50% 扣在扳机上、拇指 55%、其余 100%；
                // 支撑手（Hero hand_r）长枪按 target.fingerDose 逐指剂量（wrap8.py 拟合），手枪按 target.dose 统一剂量。
                float dose = 1.0f;
                if (f == 4)
                    dose = 0.55f;
                else if (target.trigger)
                    dose = (f == 0) ? 0.50f : 1.0f;
                else if (perFinger)
                    dose = target.fingerDose[f];
                else
                    dose = target.dose;
                for (int j = 0; j < 3; ++j)
                {
                    const std::string boneName = std::string(kFingerNames[f][j]) + suffix;
                    const int idx = model.findNodeByName(boneName);
                    if (idx < 0 || static_cast<std::size_t>(idx) >= nodes.size() || static_cast<std::size_t>(idx) >= restNodes.size())
                        continue;
                    if (f == 4 && aimThumb)
                    {
                        // 离线 hand2.py：thumb_01 的 rest 局部旋转直接预乘方向修正（不再叠 rx），thumb_02/03 保留默认弯曲。
                        if (j == 0)
                            nodes[idx].rotation = glm::normalize(thumbFix * restNodes[idx].rotation);
                        else
                            nodes[idx].rotation = glm::normalize(restNodes[idx].rotation * glm::angleAxis(glm::radians(kFingerDeg[f][j] * amount), glm::vec3(1.0f, 0.0f, 0.0f)));
                        continue;
                    }
                    const float deg = kFingerDeg[f][j] * dose * amount;
                    nodes[idx].rotation = glm::normalize(restNodes[idx].rotation * glm::angleAxis(glm::radians(deg), glm::vec3(1.0f, 0.0f, 0.0f)));
                }
            }
        };
        // Hero rest 骨架实测：hand_r 局部拇指 rest 方向 (−0.0364, 0.0590, 0.0285)；hand_l 为 +X 镜像。
        applyCurl(targetRight, "_l", glm::vec3(0.0364f, 0.0590f, 0.0285f));
        applyCurl(targetLeft, "_r", glm::vec3(-0.0364f, 0.0590f, 0.0285f));
    }
    model.rebuildSkinnedPose();

    // 决策 260（修正十五）：缓存两臂三骨（上臂 / 前臂 / 手）在姿态空间里的世界朝向——敌兵按自己的骨架还原成局部旋转。
    if (useLeftHand)
    {
        aimArmPose[0] = poseUpR;
        aimArmPose[1] = poseFoR;
        aimArmPose[2] = poseHaR;
        aimArmPose[3] = poseUpL;
        aimArmPose[4] = poseFoL;
        aimArmPose[5] = poseHaL;
        aimArmPoseValid = true;
    }
    return true;
}

// 决策 260（修正六）：第一人称 viewmodel 手臂（开源 CC0：wwwriks/wrad-arms，Half-Life / GoldSrc 风格）。
// 模型空间 x/y/z 分别是「右 / 上 / 前」，骨骼是 50 关节的全 IK 绑定（无动画）：bicep -> forearm -> wrist，
// 手掌方向由 wrist -> socket 给出。手臂实体每帧摆到相机系（稍微侧身，左肩在前、右肩在后），
// 再用与士兵骨架相同的两骨解析 IK 把两只手腕拉到枪的扳机握把 / 护木落点。
bool Combat::solveViewModelArms(Scene& scene, const glm::quat& poseQuat, const glm::vec3& cameraPos,
                                const glm::vec3& wristRWorld, const glm::vec3& wristLWorld,
                                const glm::vec3& gunFwd, const glm::vec3& gunUp)
{
    entt::registry& registry = scene.getRegistry();
    if (!viewArmsModel || !viewArmsModel->isSkinned() || viewArmsEntity == entt::null ||
        !registry.valid(viewArmsEntity))
        return false;
    TransformComponent* tf = registry.try_get<TransformComponent>(viewArmsEntity);
    Model& model = *viewArmsModel;
    if (tf == nullptr)
        return false;
    if (model.mutablePosedSkeletonNodes().size() != model.restSkeletonNodes().size())
        return false;
    const int bicepR = model.findNodeByName("bicep.r");
    const int bicepL = model.findNodeByName("bicep.l");
    const int foreR = model.findNodeByName("forearm.r");
    const int foreL = model.findNodeByName("forearm.l");
    const int wristR = model.findNodeByName("wrist.r");
    const int wristL = model.findNodeByName("wrist.l");
    const int socketR = model.findNodeByName("socket.r");
    const int socketL = model.findNodeByName("socket.l");
    if (bicepR < 0 || bicepL < 0 || foreR < 0 || foreL < 0 || wristR < 0 || wristL < 0 ||
        socketR < 0 || socketL < 0)
        return false;

    // 先用上一帧的骨骼局部旋转刷新世界矩阵（绑定姿态下即静止姿势），下面读肩 / 肘 / 腕位置才是最新的。
    model.rebuildSkinnedPose();

    // 相机系摆位：两臂侧身 28°（左肩前送、右肩后收），右肩根落在相机右下方（典型 FPS viewmodel 构图）。
    const glm::quat yawQ = glm::angleAxis(glm::radians(28.0f), kUp);
    const glm::vec3 rightShoulderTarget(0.205f, -0.215f, -0.030f);
    const glm::vec3 bicepLocal = posedWorldPos(model, glm::mat4(1.0f), static_cast<uint32_t>(bicepR));
    const glm::vec3 originView = rightShoulderTarget - yawQ * (bicepLocal * viewArmsScale);
    tf->setTranslation(cameraPos + poseQuat * originView);
    tf->setOrientation(poseQuat * yawQ);
    tf->setScale(glm::vec3(viewArmsScale));
    const glm::mat4 entityWorld = glm::translate(glm::mat4(1.0f), tf->getTranslation()) *
                                  glm::mat4_cast(tf->getOrientation()) *
                                  glm::scale(glm::mat4(1.0f), tf->getScale());

    const glm::vec3 viewRight = poseQuat * glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 viewUp = poseQuat * kUp;
    const glm::vec3 viewFwd = poseQuat * kForward;
    const glm::vec3 poleR = viewRight * 0.55f - viewUp * 0.90f - viewFwd * 0.30f;
    const glm::vec3 poleL = -viewRight * 0.55f - viewUp * 0.90f - viewFwd * 0.30f;

    std::vector<SkeletonNode>& nodes = model.mutablePosedSkeletonNodes();
    const std::vector<SkeletonNode>& restNodes = model.restSkeletonNodes();
    // 绑定姿态下某节点在模型空间的位置 / 旋转（逐级累乘，忽略缩放）。
    auto restWorld = [&](int idx, glm::vec3& outPos, glm::quat& outRot)
    {
        outPos = glm::vec3(0.0f);
        outRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        int chain[24];
        int n = 0;
        for (int i = idx; i >= 0 && i < static_cast<int>(restNodes.size()) && n < 24; i = restNodes[i].parent)
            chain[n++] = i;
        for (int k = n - 1; k >= 0; --k)
        {
            const SkeletonNode& sn = restNodes[chain[k]];
            outPos += outRot * sn.translation;
            outRot = glm::normalize(outRot * sn.rotation);
        }
    };

    auto solveArm = [&](int upIdx, int foIdx, int haIdx, int sockIdx, const glm::vec3& target,
                        const glm::vec3& poleDir, const glm::vec3& handDirWorld) -> bool
    {
        const uint32_t upNode = static_cast<uint32_t>(upIdx);
        const uint32_t foNode = static_cast<uint32_t>(foIdx);
        const uint32_t haNode = static_cast<uint32_t>(haIdx);
        const glm::vec3 S = posedWorldPos(model, entityWorld, upNode);
        const glm::vec3 E = posedWorldPos(model, entityWorld, foNode);
        const glm::vec3 W = posedWorldPos(model, entityWorld, haNode);
        const float l1 = glm::length(E - S);
        const float l2 = glm::length(W - E);
        const glm::vec3 toTarget = target - S;
        float dist = glm::length(toTarget);
        if (l1 < 1e-4f || l2 < 1e-4f || dist < 1e-4f)
            return false;
        const glm::vec3 u = toTarget / dist;
        dist = glm::clamp(dist, std::abs(l1 - l2) + 1e-3f, l1 + l2 - 1e-3f);
        glm::vec3 pole = poleDir - u * glm::dot(poleDir, u);
        if (glm::length(pole) < 1e-4f)
            pole = glm::cross(u, viewUp);
        pole = glm::normalize(pole);
        const float cosA = glm::clamp((l1 * l1 + dist * dist - l2 * l2) / (2.0f * l1 * dist), -1.0f, 1.0f);
        const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
        const glm::vec3 elbowNew = S + u * (l1 * cosA) + pole * (l1 * sinA);
        const glm::vec3 wristNew = S + u * dist;

        const int parentIdx = nodes[upNode].parent;
        const glm::quat parentRot = parentIdx >= 0
            ? posedWorldRot(model, entityWorld, static_cast<uint32_t>(parentIdx))
            : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat upOld = posedWorldRot(model, entityWorld, upNode);
        const glm::quat foOld = posedWorldRot(model, entityWorld, foNode);
        const glm::quat upNew = glm::normalize(rotBetween(E - S, elbowNew - S) * upOld);
        const glm::quat foNew = glm::normalize(rotBetween(W - E, wristNew - elbowNew) * foOld);
        nodes[upNode].rotation = glm::normalize(glm::inverse(parentRot) * upNew);
        nodes[foNode].rotation = glm::normalize(glm::inverse(upNew) * foNew);

        // 手掌朝向：绑定姿态下「手腕 → socket」的方向换算到手腕局部空间，摆好后把它旋到握持方向。
        if (haNode < restNodes.size())
        {
            glm::vec3 wPos(0.0f);
            glm::vec3 sPos(0.0f);
            glm::quat wRot(1.0f, 0.0f, 0.0f, 0.0f);
            glm::quat sRot(1.0f, 0.0f, 0.0f, 0.0f);
            restWorld(haIdx, wPos, wRot);
            restWorld(sockIdx, sPos, sRot);
            const glm::vec3 handAxisModel = sPos - wPos;
            if (glm::length(handAxisModel) > 1e-5f && glm::length(handDirWorld) > 1e-4f)
            {
                const glm::vec3 axisLocal = glm::inverse(wRot) * glm::normalize(handAxisModel);
                glm::quat handWorld = glm::normalize(foNew * nodes[haNode].rotation);
                const glm::vec3 axisWorld = handWorld * axisLocal;
                const glm::quat delta = rotBetween(axisWorld, glm::normalize(handDirWorld));
                handWorld = glm::normalize(delta * handWorld);
                nodes[haNode].rotation = glm::normalize(glm::inverse(foNew) * handWorld);
            }
        }
        return true;
    };

    const glm::vec3 handDirTrigger = glm::normalize(gunFwd + gunUp * 0.15f);
    const glm::vec3 handDirSupport = glm::normalize(gunFwd - gunUp * 0.10f);
    bool ok = solveArm(bicepR, foreR, wristR, socketR, wristRWorld, poleR, handDirTrigger);
    ok = solveArm(bicepL, foreL, wristL, socketL, wristLWorld, poleL, handDirSupport) && ok;
    if (!ok)
        return false;
    model.rebuildSkinnedPose();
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
        // 决策 260（修正十五）：敌兵共用玩家 IK 解出的手臂姿态，但两边骨架不同（主角 Hero.glb / 敌兵 Soldier.glb）：
        // 玩家侧缓存的是三骨在「姿态空间」（相对准星方向）里的世界朝向；敌兵模型正面对着 −Z，而它实体 yaw 比
        // 瞄准方向多 180°（kEnemyModelYawOffsetDeg），两者相消 → 模型空间里的目标朝向 = R_y(180°) × 姿态空间朝向。
        // 逐骨换算回局部旋转（相对父骨当前姿态世界旋转）：上臂 → 前臂 → 手。
        if (aimArmPoseValid)
        {
            std::vector<SkeletonNode>& enemyNodes = enemyModel->mutablePosedSkeletonNodes();
            const glm::quat facingBasis = glm::angleAxis(glm::radians(kEnemyModelYawOffsetDeg), kUp);
            bool changed = false;
            for (int k = 0; k < 6; ++k)
            {
                const int nodeIdx = enemyArmNodes[k];
                if (nodeIdx < 0 || static_cast<size_t>(nodeIdx) >= enemyNodes.size())
                    continue;
                const uint32_t node = static_cast<uint32_t>(nodeIdx);
                const glm::quat wantWorld = glm::normalize(facingBasis * aimArmPose[k]);
                const int parentIdx = enemyNodes[node].parent;
                const glm::quat parentRot = parentIdx >= 0
                    ? posedWorldRot(*enemyModel, glm::mat4(1.0f), static_cast<uint32_t>(parentIdx))
                    : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                enemyNodes[node].rotation = glm::normalize(glm::inverse(parentRot) * wantWorld);
                changed = true;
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
