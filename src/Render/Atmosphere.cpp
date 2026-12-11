#include "Render/Atmosphere.h"

#include <algorithm>
#include <cmath>

namespace tiny::atmosphere
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr int kOpticalDepthSteps = 48;
constexpr int kMultiscatterDirectionSamples = 16;
constexpr int kMultiscatterDepthSteps = 12;
constexpr float kSingleScatterAlbedo = 0.92f;

float RaySphereFar(float radius, float r0, float mu)
{
    // |o + t d| = radius，o 长度 r0，d·o = mu。取远根（穿越大气层的那一侧）。
    const float discriminant = r0 * r0 * (mu * mu - 1.0f) + radius * radius;
    if (discriminant < 0.0f)
        return -1.0f;
    return -r0 * mu + std::sqrt(discriminant);
}

float RaySphereNear(float radius, float r0, float mu)
{
    const float discriminant = r0 * r0 * (mu * mu - 1.0f) + radius * radius;
    if (discriminant < 0.0f)
        return -1.0f;
    const float near = -r0 * mu - std::sqrt(discriminant);
    return near > 0.0f ? near : -1.0f;
}

// 沿 (r0, mu) 方向到大气层顶的光学深度（瑞利 + 米氏），返回 (odR, odM)。
void OpticalDepthToTop(const Params& p, float r0, float mu, float& odR, float& odM)
{
    odR = 0.0f;
    odM = 0.0f;
    const float tMax = RaySphereFar(p.atmosphereRadius, r0, mu);
    if (tMax <= 0.0f)
        return;
    const float dt = tMax / static_cast<float>(kOpticalDepthSteps);
    float r = r0;
    for (int i = 0; i < kOpticalDepthSteps; ++i)
    {
        const float t = (static_cast<float>(i) + 0.5f) * dt;
        // 沿视线推进：位置向量 = o + t*d，长度用余弦定理算（避免每次都建 3D 向量）。
        const float rr = std::sqrt(std::max(0.0f, r0 * r0 + t * t + 2.0f * r0 * t * mu));
        const float height = std::max(0.0f, rr - p.planetRadius);
        odR += std::exp(-height / p.rayleighScaleHeight) * dt;
        odM += std::exp(-height / p.mieScaleHeight) * dt;
    }
}

glm::vec3 Transmittance(const Params& p, float r0, float mu)
{
    float odR = 0.0f;
    float odM = 0.0f;
    OpticalDepthToTop(p, r0, mu, odR, odM);
    const glm::vec3 opticalDepth =
        p.rayleighScattering * odR + glm::vec3(p.mieExtinction) * odM;
    return glm::exp(-opticalDepth);
}
} // namespace

std::vector<float> BuildLutTable(const Params& params)
{
    std::vector<float> table(
        (kTransmittanceWidth * kTransmittanceHeight + kMultiscatterWidth * kMultiscatterHeight) * 4,
        0.0f);

    const float atmosphereThickness = params.atmosphereRadius - params.planetRadius;

    // 1) transmittance：横轴 = 半径（底部 → 顶部），纵轴 = cos(天顶角)。
    for (uint32_t y = 0; y < kTransmittanceHeight; ++y)
    {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kTransmittanceHeight);
        const float mu = v * 2.0f - 1.0f;
        for (uint32_t x = 0; x < kTransmittanceWidth; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kTransmittanceWidth);
            // 底部纹理行留给贴地视线：高度用 u^2 映射，低空密、高空疏。
            const float r = params.planetRadius + std::max(1.0f, u * u * atmosphereThickness);
            const glm::vec3 t = Transmittance(params, r, mu);
            const size_t offset = (static_cast<size_t>(y) * kTransmittanceWidth + x) * 4;
            table[offset + 0] = t.r;
            table[offset + 1] = t.g;
            table[offset + 2] = t.b;
            table[offset + 3] = 1.0f;
        }
    }

    // 2) multiscatter：几何级数近似。
    //    对格点 (r, mu_sun) 先算太阳透过率，再在球面上取若干方向估计「散射出去之前
    //    还会被再散射一次的概率」f = albedo * (1 - t̄)，其中 t̄ 是各方向到顶的透过率均值。
    //    多次散射总量相对单次散射的倍率就是 f / (1 - f)（等比级数），乘 t̄ 表示最终能逃逸的比例。
    const size_t msBase = kTransmittanceWidth * kTransmittanceHeight * 4;
    for (uint32_t y = 0; y < kMultiscatterHeight; ++y)
    {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kMultiscatterHeight);
        const float muSun = v * 2.0f - 1.0f;
        for (uint32_t x = 0; x < kMultiscatterWidth; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kMultiscatterWidth);
            const float r = params.planetRadius + std::max(1.0f, u * u * atmosphereThickness);

            float meanTransmittance = 0.0f;
            for (int i = 0; i < kMultiscatterDirectionSamples; ++i)
            {
                const float cosTheta = 2.0f * (static_cast<float>(i) + 0.5f) /
                                           static_cast<float>(kMultiscatterDirectionSamples) - 1.0f;
                float odR = 0.0f;
                float odM = 0.0f;
                OpticalDepthToTop(params, r, cosTheta, odR, odM);
                const glm::vec3 opticalDepth =
                    params.rayleighScattering * odR + glm::vec3(params.mieExtinction) * odM;
                // 一次散射后沿该方向逃逸的概率，取三通道平均（多次散射在色相上几乎中性）。
                const glm::vec3 t = glm::exp(-opticalDepth);
                meanTransmittance += (t.r + t.g + t.b) / 3.0f;
            }
            meanTransmittance /= static_cast<float>(kMultiscatterDirectionSamples);

            const float f = std::clamp(kSingleScatterAlbedo * (1.0f - meanTransmittance), 0.0f, 0.95f);
            // 太阳方向上的透过率决定「有多少光进得来」。
            const glm::vec3 sunTransmittance = Transmittance(params, r, muSun);
            glm::vec3 factor = sunTransmittance * (f / (1.0f - f)) * meanTransmittance;
            // 这个倍率是相对单次散射量的，量级本身不大，但乘上辐照度后要落在可读范围。
            factor *= 0.5f;

            const size_t offset = msBase + (static_cast<size_t>(y) * kMultiscatterWidth + x) * 4;
            table[offset + 0] = factor.r;
            table[offset + 1] = factor.g;
            table[offset + 2] = factor.b;
            table[offset + 3] = 1.0f;
        }
    }

    return table;
}

std::vector<float> BuildLutFloats(const Params& params)
{
    std::vector<float> floats(kLutFloatCount, 0.0f);
    const std::vector<float> table = BuildLutTable(params);
    std::copy(table.begin(), table.end(), floats.begin() + kHeaderFloats);
    return floats;
}
}
