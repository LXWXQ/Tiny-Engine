#pragma once

// ===========================================================================
// 枪战模组（决策 260）：高精度人形 / 枪械模型 + 半条命（Source SDK）枪械参数。
//
//   * 枪械：6 把下载的 GLB 地图枪（Resources/Models/Weapons），按 HL2 / CS:S 的
//     weapon_*.cpp 与 scripts/weapon_*.txt 参数驱动伤害 / 射速 / 散布 / 后坐力 /
//     换弹 / 弹药；模型按真实全长归一化（节点变换后的包围盒最长边 → modelLength）
//     并把枪口转到 +Z。
//   * 持枪（决策 260 修正四）：玩家模型每帧在 applyAnimation 之后做双臂两骨 IK（Model::
//     mutablePosedSkeletonNodes + rebuildSkinnedPose）：扳机手（mixamorig:Right* 链）握把、
//     前手（mixamorig:Left* 链）托护木。枪体锚点在相机「瞄准空间」（右 / 上 / 前）里求解：
//     第一人称分腰射与铁瞄两套锚点（铁瞄：枪体顶面抬到视轴、横向归零、相机 FOV 缩放），
//     第三人称越肩分低姿与肩线就绪；手够不着时把枪沿前向往回收（reach-aware，保证两手真的
//     握在枪上）。程序化动作层：呼吸摆动、步伐 bob、转头滞后、开火后坐（枪身后退 + 枪口上跳 +
//     相机后坐）、落地下沉、冲刺收枪、换弹（前手离枪取弹匣 + 枪身抬起左滚）、切枪下沉、
//     栓动步枪拉栓（右后手离开握把去拉栓）。敌兵共享模型复用同一套手臂局部旋转。
//   * 弹道：相机中心（准星）发出的细射线；命中 = 敌人头/胸/腿球体 + 世界 traceRay
//     （Terrain | Voxel，M1-3 统一追踪接口）；霰弹枪多弹丸；全自动/半自动区分。
//   * 效果：枪口焰、枪口烟、曳光、命中火花、尘土、血雾、抛壳（CombatParticle 由
//     ApplicationRender 并入 ParticlePass 额外实例）；枪口瞬时光（CombatLight
//     并入 LightSources）。
//   * 敌人：复用 Soldier.glb（共享 Model，按多数状态驱动一份动画），从玩家四周
//     地面成波刷新，推进 → 停步射击；头部命中 ×2.5 伤害。玩家血量归零 → 阵亡，
//     按 R 重新开始。
//
// 所有数值以米 / 弧度 / 秒为单位；角度字段带 Deg 后缀的是度。
// ===========================================================================

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <entt/entt.hpp>

#include <memory>
#include <random>
#include <string>
#include <vector>

class Scene;
class Model;

namespace gameplay
{

// 提交给 ParticlePass 的一颗粒子（与 gameplay::OrbInstance 同构）。
struct CombatParticle
{
    glm::vec4 positionSize{ 0.0f };
    glm::vec4 color{ 0.0f };
};

// 提交给 LightSources 的一个瞬时点光源（枪口焰）。
struct CombatLight
{
    glm::vec3 position{ 0.0f };
    float radius = 0.0f;
    glm::vec3 color{ 1.0f };
    float intensity = 0.0f;
};

// 一把武器的全部手感参数。
// hl2Class / hl2Source 标注参数对应的 Source SDK 武器类与文件（见 docs/30-systems/combat.md）。
struct WeaponSpec
{
    const char* id = "";
    const char* displayName = "";
    const char* modelFile = "";      // 相对 Resources/ 的 GLB 路径
    const char* hl2Class = "";       // weapon_smg1 / weapon_smg2 / weapon_pistol / ...
    const char* hl2Source = "";      // 参数在 Source SDK 里的出处
    float modelLength = 1.0f;        // 现实全长（米）
    float modelYawDeg = 0.0f;        // 让枪口对齐 +Z 的绕 Y 旋转：-90 = 原枪口 +X，+90 = 原枪口 -X
    float handForward = 0.25f;       // 握把相对右手骨骼的偏移（瞄准空间：右 / 上 / 前）
    float handRight = 0.05f;
    float handUp = 0.02f;
    bool automatic = false;
    float damage = 10.0f;            // 每颗弹丸基础伤害
    int pellets = 1;
    float cycleSeconds = 0.1f;       // HL2 FASTEST_REFIRE_TIME
    float spreadDeg = 1.0f;          // 静止时锥半角（HL2 VECTOR_CONE_*）
    float bloomPerShotDeg = 0.5f;    // HL2 连续开火累积的精度惩罚
    float bloomMaxDeg = 4.0f;
    float bloomRecoverDegPerSec = 6.0f;
    int clipSize = 30;
    int reserveStart = 90;
    float reloadSeconds = 1.8f;
    float rangeMetres = 60.0f;
    float recoilPitchDeg = 0.6f;
    float recoilYawDeg = 0.35f;
    float recoilRecoverDegPerSec = 9.0f;
    float aimSpreadScale = 0.45f;    // 右键瞄准时的散布倍率
    float aimSensitivityScale = 0.65f;
    glm::vec3 flashColor{ 1.0f, 0.78f, 0.42f };
    float flashIntensity = 5.0f;
    float adsFovScale = 0.80f;       // 决策 260（修正四）：精确瞄准时相机 FOV 倍率（1 = 不缩放）
    bool boltCycle = false;          // 栓动步枪：每次开火后触发拉栓动作（扳机手离开握把去拉栓）
};

// 一帧的玩家输入（由 EditorLayerRuntime 从 ImGui 采集）。
struct CombatInput
{
    bool fireHeld = false;
    bool firePressed = false;
    bool reloadPressed = false;
    bool restartPressed = false;
    bool aimHeld = false;
    int switchTo = -1;               // 0..5，-1 = 不切枪
};

class Combat
{
public:
    static constexpr int kWeaponCount = 6;
    static constexpr int kMaxEnemies = 10;
    static constexpr int kPlayerMaxHp = 100;

    // 进入运行模式时调用：加载 6 把枪 + 敌兵模型，给玩家右手挂上当前武器，开始第 1 波。
    bool begin(Scene& scene, entt::entity player, const glm::vec3& feet, float yawRad);
    // 退出运行模式时调用：销毁敌兵 / 枪械实体，清空状态与粒子。
    void end(Scene& scene);
    bool active() const { return activeFlag; }
    // 决策 260（第一人称）：CF 式第一人称持枪视角（枪与手臂挂在相机前方），false 时退回第三人称越肩。
    bool firstPerson() const { return firstPersonFlag; }
    // 决策 260（修正五）：运行中按 V 在第一人称 / 第三人称越肩之间切换。
    void setFirstPerson(bool fp) { firstPersonFlag = fp; }

    // 每帧：相机位置 / 瞄准角度（弧度，与 EditorLayerRuntime 同一套 yaw/pitch）、输入、dt。
    void update(Scene& scene, entt::entity player, const glm::vec3& cameraPos,
                float aimYawRad, float aimPitchRad, const CombatInput& input, float dt);

    void appendParticles(std::vector<CombatParticle>& out) const;
    void appendLights(std::vector<CombatLight>& out) const;

    static const WeaponSpec& spec(int index);
    const WeaponSpec& weapon(int index) const { return spec(index); }

    int weaponIndex() const { return currentWeapon; }
    int clipAmmo() const { return weapons[currentWeapon].clip; }
    int reserveAmmo() const { return weapons[currentWeapon].reserve; }
    bool reloading() const { return reloadTimer > 0.0f; }
    bool switching() const { return switchTimer > 0.0f; }
    bool aiming() const { return aimHeldFlag; }
    // 决策 260（修正四）：平滑后的瞄准权重（0 = 腰射 / 低姿，1 = 精确瞄准）、相机 FOV 倍率、相机下沉（米）。
    float aimAmount() const { return aimBlend; }
    float cameraFovScale() const { return fovScale; }
    float cameraDipMetres() const { return camDipMetres; }
    bool mouseCaptured() const { return mouseCaptureFlag; }
    void setMouseCaptured(bool captured) { mouseCaptureFlag = captured; }
    float currentSpreadDeg() const;
    float aimSensitivityScale() const;
    float reloadFraction() const;
    float switchFraction() const;

    // 相机要叠加的视觉后坐力（正值 = 视线上抬 / 右偏，单位度）。
    float viewRecoilPitchDeg() const { return viewRecoilPitch; }
    float viewRecoilYawDeg() const { return viewRecoilYaw; }

    float hitMarkerRemaining() const { return hitMarkerTimer; }
    bool hitMarkerKill() const { return hitMarkerKillFlag; }
    float hurtFlashRemaining() const { return hurtFlashTimer; }
    float bannerRemaining() const { return bannerTimer; }
    const std::string& bannerText() const { return banner; }
    float messageRemaining() const { return messageTimer; }
    const std::string& messageText() const { return messageStr; }

    int hp() const { return playerHp; }
    int kills() const { return killCount; }
    int score() const { return scoreValue; }
    int wave() const { return waveIndex; }
    int enemiesAlive() const { return static_cast<int>(enemies.size()); }
    int enemiesPending() const { return pendingSpawns; }
    // 离玩家最近的存活敌兵脚底位置（演示模式自动瞄准 / 测试用）。
    bool nearestLivingEnemy(glm::vec3& outFeet) const;
    bool gameOver() const { return gameOverFlag; }

private:
    struct WeaponRuntime
    {
        int clip = 0;
        int reserve = 0;
        std::shared_ptr<Model> model;
        glm::quat align{ 1.0f, 0.0f, 0.0f, 0.0f };
        float scale = 1.0f;
        glm::vec3 centerLocal{ 0.0f };   // 决策 260：归一化后（模型空间、未对齐）的包围盒中心偏移
    glm::vec3 muzzleLocal{ 0.0f };   // 枪口相对包围盒中心的局部偏移（模型空间、未对齐）
    glm::vec3 muzzleAim{ 0.0f, 0.0f, 0.5f };   // 对齐到瞄准空间(右/上/前)后的枪口偏移
        glm::vec3 halfAim{ 0.0f, 0.05f, 0.1f };    // 决策 260（修正四）：对齐后包围盒半尺寸（右 / 上 / 前），铁瞄定位用
        // 决策 260（修正十一）：铁瞄——照门（缺口 / 觇孔）与准星尖端在瞄准空间里相对包围盒中心的位置，
        // adsCorr 让「照门 → 准星」连线与视轴平行，adsLocal 是瞄准时枪体中心在相机系（poseQuat 旋转前）的位置。
        glm::vec3 rearSightAim{ 0.0f, 0.0f, 0.0f };
        glm::vec3 frontSightAim{ 0.0f, 0.0f, 0.4f };
        glm::quat adsCorr{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 adsLocal{ 0.0f, 0.0f, 0.15f };
        entt::entity entity = entt::null;
    };

    struct Effect
    {
        glm::vec3 pos{ 0.0f };
        glm::vec3 vel{ 0.0f };
        float gravity = 0.0f;
        float drag = 0.0f;
        float age = 0.0f;
        float life = 0.1f;
        float size0 = 0.05f;
        float size1 = 0.05f;
        glm::vec4 color{ 1.0f };
        bool fade = true;
    };

    struct PendingLight
    {
        glm::vec3 pos{ 0.0f };
        float radius = 0.0f;
        glm::vec3 color{ 1.0f };
        float intensity = 0.0f;
        float ttl = 0.0f;
        float life = 0.0f;
    };

    struct Enemy
    {
        entt::entity entity = entt::null;
        entt::entity gunEntity = entt::null;
        glm::vec3 pos{ 0.0f };
        float yaw = 0.0f;
        float hp = 60.0f;
        float shootTimer = 1.5f;
        bool alive = true;
        float deadTimer = 0.0f;
        glm::vec3 gunPos{ 0.0f };
        glm::quat gunRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 muzzleWorld{ 0.0f };
        bool gunSynced = false;
    };

    void loadWeapons(Scene& scene);
    bool equipWeapon(Scene& scene, int index, const glm::vec3& gunPos, const glm::quat& gunRot);
    void shoot(Scene& scene, const glm::vec3& cameraPos, float aimYaw,
               float aimPitch, const glm::vec3& muzzleWorld, const glm::vec3& muzzleForward);
    void fireRay(Scene& scene, const glm::vec3& origin, const glm::vec3& dir, float damage,
                 const glm::vec3& muzzleWorld, const glm::vec3& tracerColor, bool fromEnemy);
    void nextWave(Scene& scene, const glm::vec3& playerFeet);
    void updateEnemies(Scene& scene, entt::entity player, const glm::vec3& playerFeet, float dt);
    // 决策 260（修正十九）：第三人称持枪手部目标——手腕世界落点 + 手骨世界朝向（oriented=true 时直接指定握持姿态，
    // 否则沿用「前臂方向 → handDir」求解）+ 握持手指弯曲度（0 = 伸直，1 = 握紧；trigger=true 时食指搭在扳机上只弯一部分）。
    struct HandTarget
    {
        glm::vec3 wrist{ 0.0f };
        glm::quat rot{ 1.0f, 0.0f, 0.0f, 0.0f };
        float curl = 0.0f;
        float dose = 1.0f;   // 修正十九·三：支撑手手指弯曲剂量（按枪体护木粗细）
        glm::vec4 fingerDose{ 0.0f };  // 修正十九·四：逐指剂量（食/中/无名/小指）；零向量 = 用 dose
        glm::vec3 thumbDir{ 0.0f };    // 修正十九·四：拇指目标指向（hand 局部坐标）；零向量 = 沿用默认弯曲
        bool trigger = false;
        bool oriented = false;
    };
    // 决策 260（持枪 IK）：把玩家双臂两骨 IK 到两只手的目标（poseQuat 定义右 / 上 / 前基准），
    // 解完写回手臂骨骼局部旋转并重建蒙皮姿态；useLeftHand=false 时左臂保持动画姿态。
    bool solvePlayerArms(Scene& scene, entt::entity player, const glm::quat& poseQuat,
                         const HandTarget& targetRight, const HandTarget& targetLeft, bool useLeftHand,
                         const glm::vec3& gunFwdWorld, const glm::vec3& gunUpWorld);
    // 决策 260（修正六）：第一人称 viewmodel 手臂——实体摆到相机系，再两骨 IK 到两只手腕落点。
    bool solveViewModelArms(Scene& scene, const glm::quat& poseQuat, const glm::vec3& cameraPos,
                            const glm::vec3& wristRWorld, const glm::vec3& wristLWorld,
                            const glm::vec3& gunFwd, const glm::vec3& gunUp);
    // 决策 260（修正四）：IK 之前取两只上臂根（肩关节）的世界位置，用来做「够不着就把枪往回收」的可达性修正。
    bool playerArmRoots(Scene& scene, entt::entity player, glm::vec3& shoulderR, glm::vec3& shoulderL) const;
    // 决策 260（修正十五）：主角模型适配表。主角换成资源更细腻、动画更丰富的 Quaternius Universal Base Characters
    // （Superhero_Male + Universal Animation Library 1/2，CC0；UE 命名骨架 pelvis/thigh_l/…、单位米、正面朝 +Z），
    // 敌兵仍是 Soldier.glb（mixamorig 命名、单位厘米、正面朝 −Z）。begin() 按玩家实际挂的骨架自动填这张表，
    // 玩家相关逻辑（朝向偏移、手臂 IK 骨名、跳跃姿态骨名、敌兵手臂重定向）全部读它。
    struct PlayerRig
    {
        bool hero = false;
        float yawOffsetDeg = 180.0f;
        const char* gunArm = "mixamorig:LeftArm";
        const char* gunForeArm = "mixamorig:LeftForeArm";
        const char* gunHand = "mixamorig:LeftHand";
        const char* supportArm = "mixamorig:RightArm";
        const char* supportForeArm = "mixamorig:RightForeArm";
        const char* supportHand = "mixamorig:RightHand";
        const char* hips = "mixamorig:Hips";
        const char* thighLead = "mixamorig:LeftUpLeg";
        const char* thighRear = "mixamorig:RightUpLeg";
        const char* calfLead = "mixamorig:LeftLeg";
        const char* calfRear = "mixamorig:RightLeg";
        const char* footLead = "mixamorig:LeftFoot";
        const char* footRear = "mixamorig:RightFoot";
        const char* spine0 = "mixamorig:Spine";
        const char* spine1 = "mixamorig:Spine1";
        const char* spine2 = "mixamorig:Spine2";
        const char* head = "mixamorig:Head";
        const char* neck = "mixamorig:Neck";
        float thighLen = 43.35f;   // 模型单位：Soldier.glb 厘米，Hero.glb 米
        float shinLen = 44.29f;
        // 主角模型自带 Jump_Start / Jump_Loop / Jump_Land 三段真实跳跃 clip 时为 true，不再叠程序化腾空姿态层。
        bool hasJumpClips = false;
        // 是否启用 applyPlayerAirPose 程序化跳跃姿态层（Soldier.glb 无跳跃 clip → true；Hero.glb 有 → false）。
        bool useAirPose = true;
    };
    PlayerRig playerRig;

    // 决策 260（修正十四）：第三人称跳跃程序化姿态层——Soldier.glb 没有跳跃 clip，腾空 / 落地时在 applyAnimation
    // 之后往腿骨 / 脊柱的局部旋转上叠一层姿态（上升收腿、下落伸腿绷脚、落地压膝前倾并压低骨盆）。
    bool applyPlayerAirPose(Model& model, bool grounded, float verticalVelocity, float sdt);
    // 决策 260（修正十七）：第三人称「上半身随视线」姿态层——按瞄准俯仰把胸腔 / 颈 / 头的局部旋转叠加到动画姿态上，
    // 并把颈 / 头的偏航回正到准星方向（抵消 bodyBlade 的侧身站姿）。在 applyAnimation 与手臂 IK 之间调用。
    bool applyPlayerUpperAimPose(Model& model, float aimPitchRad, float aimBlend, float bodyBladeDeg);
    // 决策 260（修正九）：角色实体「这一帧实际被画出来」的世界矩阵（与渲染器同一套插值：上一 tick ↔ 当前局部变换）。
    glm::mat4 playerRenderWorldMatrix(Scene& scene, entt::entity player) const;
    // 敌兵枪械逐帧跟随手骨，并把枪口位置记到 e.muzzleWorld 供射击使用。
    void syncEnemyWeapon(Scene& scene, Enemy& e, const glm::vec3& dirXZ);
    bool spawnEnemy(Scene& scene, const glm::vec3& playerFeet);
    void addTracer(const glm::vec3& from, const glm::vec3& to, const glm::vec3& color, float seconds);
    void addMuzzleFlash(const glm::vec3& pos, const glm::vec3& dir, float scale,
                        const glm::vec3& color, float intensity);
    void removeEnemy(Scene& scene, Enemy& enemy);
    void clearEnemies(Scene& scene);
    void restart(Scene& scene, const glm::vec3& playerFeet);
    void updateEffects(float dt);
    void spawnBlood(const glm::vec3& pos, const glm::vec3& dir, int count);
    void spawnSparks(const glm::vec3& pos, const glm::vec3& normal, int count, const glm::vec3& color);
    void spawnMuzzleSmoke(const glm::vec3& pos, const glm::vec3& dir);
    void say(const std::string& text, float seconds = 1.6f);
    void setBanner(const std::string& text, float seconds = 2.4f);

    bool activeFlag = false;
    bool gameOverFlag = false;
    bool aimHeldFlag = false;
    bool mouseCaptureFlag = true;
    bool firstPersonFlag = true;

    entt::entity playerEntity = entt::null;
    WeaponRuntime weapons[kWeaponCount];
    int currentWeapon = 0;
    int pendingWeapon = -1;

    // 敌兵共享的模型（CPU 蒙皮只驱动一份姿态）与敌兵枪械模型。
    std::shared_ptr<Model> enemyModel;
    int enemyHandNode = -1;
    std::shared_ptr<Model> enemyGunModel;
    float enemyGunScale = 1.0f;
    glm::quat enemyGunAlign{ 1.0f, 0.0f, 0.0f, 0.0f };
    glm::vec3 enemyGunMuzzleLocal{ 0.0f };
    glm::vec3 enemyGunCenterLocal{ 0.0f };
    int enemyIdleClip = -1;
    int enemyRunClip = -1;
    float enemyAnimTime = 0.0f;
    // 决策 260（修正十五）：玩家最近一次手臂 IK 解出的三根骨骼（上臂 / 前臂 / 手）在「姿态空间」
    // （把 poseQuat 转过的朝向还原掉、相对准星方向）里的世界旋转，顺序 [扳机手 (0..2), 托前手 (3..5)]。
    // 不再缓存局部旋转：敌兵 Soldier.glb 和主角 Hero.glb 骨架命名 / 局部坐标 / 静止朝向都不同，
    // updateEnemies 里按「敌人自己的朝向 + 180° 模型朝向补偿」把同一组姿态空间朝向还原成敌兵骨架的局部旋转。
    glm::quat aimArmPose[6] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f },
                                { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } };
    bool aimArmPoseValid = false;
    // 敌兵共享模型（Soldier.glb）手臂六骨节点：上臂 / 前臂 / 手 × 2，begin() 里按 mixamorig 名查找。
    int enemyArmNodes[6] = { -1, -1, -1, -1, -1, -1 };
    // 决策 260（修正六）：玩家骨骼动画按渲染帧重采样的时钟（固定 60 Hz 姿态在 45~50 FPS 下会让四肢抖）。
    int renderClip = -1;
    std::string renderClipName;
    float renderAnimTime = 0.0f;
    // 决策 260（修正六）：第一人称 viewmodel 手臂（开源 wrad-arms，CC0）。
    std::shared_ptr<Model> viewArmsModel;
    entt::entity viewArmsEntity = entt::null;
    float viewArmsScale = 0.095f;

    std::vector<Enemy> enemies;
    int pendingSpawns = 0;
    float spawnTimer = 0.0f;
    float waveBreakTimer = 0.0f;
    int waveIndex = 0;

    int playerHp = kPlayerMaxHp;
    int killCount = 0;
    int scoreValue = 0;

    float fireTimer = 0.0f;
    float reloadTimer = 0.0f;
    float switchTimer = 0.0f;
    float bloomDeg = 0.0f;
    float viewRecoilPitch = 0.0f;
    float viewRecoilYaw = 0.0f;
    float kickSlide = 0.0f;
    float aimBlend = 0.0f;
    // ---- 决策 260（修正四）：持枪动作程序化动画状态 ----
    float poseTime = 0.0f;                 // 累计时间（呼吸 / 摆动相位）
    float bobPhase = 0.0f;                 // 步伐相位
    float planarSpeed = 0.0f;              // 平滑后的水平移动速度（m/s）
    float cameraBob = 0.0f;                // 当前帧步伐竖直 bob（米，枪与相机共用）
    float landDip = 0.0f;                  // 落地下沉弹簧位移（米，负 = 向下）
    float landDipVel = 0.0f;
    // 决策 260（修正十四）：第三人称腾空 / 落地姿态层的平滑权重。
    float airBlend = 0.0f;                 // 0 = 着地，1 = 腾空
    float airRise = 0.0f;                  // 上升分量（按 vy / jumpSpeed）
    float airFall = 0.0f;                  // 下落分量（按 -vy）
    float landPose = 0.0f;                 // 落地压膝权重（跟随 landDip 弹簧）
    float camDipMetres = 0.0f;             // 提交给相机的下沉 / bob 量
    float lagYaw = 0.0f;                   // 枪身相对准星的转动滞后角（弧度）
    float lagPitch = 0.0f;
    bool hasPrevAim = false;
    float prevAimYaw = 0.0f;
    float prevAimPitch = 0.0f;
    glm::vec3 lastFeetPos{ 0.0f };          // 上一渲染帧「画出来的」脚底位置（水平速度采样）
    glm::vec3 lastTickFeetPos{ 0.0f };      // 上一渲染帧 tick 位置（落地下沉竖直速度采样）
    bool hasLastFeet = false;
    float prevFeetVy = 0.0f;
    float boltTimer = 0.0f;                // 拉栓动作剩余时间
    float boltDuration = 0.0f;
    float fireHoldTimer = 0.0f;            // 开火后保持「就绪」姿态的剩余时间
    float readyBlend = 1.0f;               // 第三人称：1 = 举枪就绪，0 = 低姿收枪
    float sprintBlend = 0.0f;              // 第一人称：冲刺收枪权重
    bool sprintWanted = false;             // 决策 260（修正十）：冲刺阈值迟滞状态
    float fovScale = 1.0f;                 // 相机 FOV 倍率（平滑）
    bool debugPoseFlag = false;            // r.combat.debugPose
    int debugPoseCounter = 0;
    float armReachR = 0.44f;               // 0.92 ×（右上臂 + 右前臂）实时骨长，可达性修正用
    float armReachL = 0.44f;
    bool enemyAdvancing = false;
    float hitMarkerTimer = 0.0f;
    bool hitMarkerKillFlag = false;
    float hurtFlashTimer = 0.0f;
    float bannerTimer = 0.0f;
    std::string banner;
    float messageTimer = 0.0f;
    std::string messageStr;

    glm::vec3 lastGunPos{ 0.0f };
    glm::quat lastGunRot{ 1.0f, 0.0f, 0.0f, 0.0f };

    // 决策 260：跟随玩家的角色补光（黄昏场景里 Soldier 深色贴图 + 枪械几乎看不清）。
    glm::vec3 fillLightPos{ 0.0f };
    bool fillLightActive = false;

    std::vector<Effect> effects;
    std::vector<PendingLight> lights;
    std::mt19937 rng{ 20261222u };
};

} // namespace gameplay
