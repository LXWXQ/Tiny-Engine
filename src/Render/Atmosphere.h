#pragma once
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

// A15（决策 196）：物理大气 LUT —— transmittance + 多次散射，纯 CPU 预计算。
//
// 为什么放在 CPU：这两张表只依赖大气系数（不依赖太阳方向、不依赖相机），算一次就够；
// 放进 compute pass 要额外两条管线、两个 storage image 与布局转换，收益只是首帧快几毫秒。
// 这里生成的浮点数组直接塞进 LightingPass 的 set 1 binding 4（SSBO），着色器按
// 「相机高度 + 视线仰角」查表，太阳方向仍从全局 UBO 的 lightDirection 来。
//
// 与 shaders/lighting.frag 里的常量必须逐字一致（kPlanetRadius 等），改一边就得改另一边。
namespace tiny::atmosphere
{
constexpr uint32_t kTransmittanceWidth = 64;
constexpr uint32_t kTransmittanceHeight = 32;
constexpr uint32_t kMultiscatterWidth = 32;
constexpr uint32_t kMultiscatterHeight = 32;

// header: [0]=enabled [1]=multiscatter 强度 [2]=sun 强度缩放 [3]=保留
// 之后紧跟 transmittance（W*H 个 vec4）与 multiscatter（W*H 个 vec4）。
constexpr uint32_t kHeaderFloats = 4;
constexpr uint32_t kLutFloatCount =
    kHeaderFloats + kTransmittanceWidth * kTransmittanceHeight * 4 +
    kMultiscatterWidth * kMultiscatterHeight * 4;
constexpr uint32_t kLutBytes = kLutFloatCount * sizeof(float);

// 地球量级常数（米）。瑞利散射系数取 680/550/440nm 的经典值。
struct Params
{
    float planetRadius = 6360000.0f;
    float atmosphereRadius = 6420000.0f;
    glm::vec3 rayleighScattering{5.802e-6f, 13.558e-6f, 33.1e-6f};
    float rayleighScaleHeight = 8000.0f;
    float mieScattering = 3.996e-6f;
    float mieExtinction = 4.44e-6f;
    float mieScaleHeight = 1200.0f;
    float miePhaseG = 0.8f;
};

// 生成整块 SSBO 内容（header 全 0，由调用方每帧刷新）。
std::vector<float> BuildLutFloats(const Params& params = Params{});

// 只算 header 之后的 LUT 部分，给单元测试用。
std::vector<float> BuildLutTable(const Params& params = Params{});
}
