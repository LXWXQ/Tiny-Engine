#pragma once
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <vector>

// TM-13：场景里的点光源列表。
//
// 为什么先不做成 ECS 组件：这一步要验证的是"上千个灯能不能只算它附近的那几个"，
// 而组件会牵动序列化、编辑器面板与 30 个组件描述符。光源先作为渲染侧的数据
// 结构存在，等真的需要"在编辑器里摆灯"时再升级成组件 —— 那时结构体已经稳定了。
//
// 布局直接对着 GPU（64 字节，四个 vec4）：positionRadius.xyz = 世界坐标、w = 影响半径；
// colorIntensity.rgb = 颜色、a = 强度；direction.xyz = 光传播方向（spot/directional 用）、
// w = 类型（0 点光 / 1 聚光 / 2 方向光）；coneParams.x = cos(外锥半角)、
// y = cos(内锥半角)。与 lighting.frag / cluster_build.comp 里的 PointLight 一一对应 ——
// **三处的字段顺序与个数必须同时改**，缓冲步长就是 sizeof(GpuPointLight)。
struct GpuPointLight
{
    glm::vec4 positionRadius{ 0.f, 0.f, 0.f, 1.f };
    glm::vec4 colorIntensity{ 1.f, 1.f, 1.f, 1.f };
    glm::vec4 direction{ 0.f, 0.f, 0.f, 0.f };
    glm::vec4 coneParams{ 0.f, 1.f, 1.f, 0.f };
};

static_assert(sizeof(GpuPointLight) == 64, "GpuPointLight must stay in sync with lighting.frag / cluster_build.comp");

// 类型编号与 scene::LightComponent::type 一致（0/1/2）。
constexpr int kLightTypePoint = 0;
constexpr int kLightTypeSpot = 1;
constexpr int kLightTypeDirectional = 2;

class LightSources
{
public:
    void clear() { lights_.clear(); }

    void addPointLight(const glm::vec3& position, float radius,
        const glm::vec3& color, float intensity);

    // A1：聚光。direction 是光传播方向；coneAngleDegrees 是外锥全角，
    // softness 0..1 决定内外锥之间的过渡宽度（0 = 硬边，1 = 从轴向一路渐隐）。
    void addSpotLight(const glm::vec3& position, float radius,
        const glm::vec3& color, float intensity, const glm::vec3& direction,
        float coneAngleDegrees, float softness);

    // 压力场景：把 count 个灯铺成一片。用于量"无聚簇 vs 聚簇"的差别，
    // 也用于截图回归 —— 参数固定时结果完全确定（不读时钟、不用随机数）。
    void buildStressField(uint32_t count);

    // 同上，但以 center 为中心、spread 为半径铺开。相机未必看着原点，
    // 压力场必须铺在相机前方，否则量到的是"一盏灯都没进视锥"。
    void buildStressField(uint32_t count, const glm::vec3& center, float spread);

    // 地面采样：给定世界 xz，回调填出该处地面高度。压力场用它把灯贴在几何体上 ——
    // 铺在半空的灯离可见片元往往二三十米，单灯半径 8 米根本照不到，看起来就是"灯不亮"。
    using GroundSampler = std::function<bool(float x, float z, float& outY)>;
    void buildStressField(uint32_t count, const glm::vec3& center, float spread, const GroundSampler& ground);

    size_t size() const { return lights_.size(); }
    bool empty() const { return lights_.empty(); }
    const std::vector<GpuPointLight>& lights() const { return lights_; }

    // 纯逻辑校验：确定性、数值范围、网格排布不重叠到不合理。
    static bool selfTest();

private:
    std::vector<GpuPointLight> lights_;
};
