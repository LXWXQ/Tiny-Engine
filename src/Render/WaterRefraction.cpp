#include "Render/WaterRefraction.h"

#include <cmath>
#include <sstream>

namespace tiny::waterrefract
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;

float degreesToRadians(float degrees) { return degrees * kPi / 180.0f; }
float radiansToDegrees(float radians) { return radians * 180.0f / kPi; }
} // namespace

bool refractDirection(const glm::vec3& incident, const glm::vec3& surfaceNormalUp, float eta, glm::vec3& out)
{
    // GLSL 要求 N 朝入射侧，所以用朝下的 -N；cosIncident = dot(面法线, 入射) > 0 才合法。
    const glm::vec3 outwardNormal = -glm::normalize(surfaceNormalUp);
    const float cosIncident = -glm::dot(outwardNormal, incident);
    // 入射方向必须朝界面走，法线必须朝向入射侧；否则说明调用方把符号搞反了。
    if (cosIncident <= 0.0f)
        return false;
    const float sin2Transmitted = eta * eta * (1.0f - cosIncident * cosIncident);
    if (sin2Transmitted > 1.0f)
        return false; // 全内反射：水面在掠射角下是一面镜子
    const glm::vec3 refracted =
        eta * incident + (eta * cosIncident - std::sqrt(1.0f - sin2Transmitted)) * outwardNormal;
    if (glm::dot(refracted, refracted) <= 1e-12f)
        return false;
    out = glm::normalize(refracted);
    return true;
}

float fresnelBelow(float cosIncident, float eta)
{
    // 与 water.frag 的 submerged 分支同一套式子（水 → 空气，n1 = eta, n2 = 1）。
    const float cosI = glm::clamp(cosIncident, 0.0f, 1.0f);
    const float sinT = eta * std::sqrt(std::max(0.0f, 1.0f - cosI * cosI));
    if (sinT >= 1.0f)
        return 1.0f; // 全内反射：水面是镜子
    const float cosT = std::sqrt(1.0f - sinT * sinT);
    const float rs = (eta * cosI - cosT) / (eta * cosI + cosT);
    const float rp = (cosI - eta * cosT) / (cosI + eta * cosT);
    return 0.5f * (rs * rs + rp * rp);
}

float belowAlpha(float cosIncident, float eta, float transmit)
{
    const float reflect = fresnelBelow(cosIncident, eta);
    return glm::clamp(1.0f - (1.0f - reflect) * glm::clamp(transmit, 0.0f, 1.0f), 0.0f, 0.985f);
}

float waveHeight(const glm::vec2& xz, float time, float amp, glm::vec2& grad)
{
    const glm::vec2 k1(0.63f, 0.47f);
    const glm::vec2 k2(-0.42f, 0.78f);
    const float w1 = glm::dot(xz, k1) * 1.7f + time * 1.15f;
    const float w2 = glm::dot(xz, k2) * 2.9f - time * 1.55f;
    // 梯度必须乘振幅：函数是 amp·(sin w1 + 0.62 sin w2)，漏掉 amp 就是 1/amp 倍的差。
    grad = amp * (k1 * (1.7f * std::cos(w1)) + k2 * (2.9f * 0.62f * std::cos(w2)));
    return amp * (std::sin(w1) + 0.62f * std::sin(w2));
}

bool selfTest(std::string& report)
{
    std::ostringstream out;
    bool ok = true;
    const glm::vec3 up(0.0f, 1.0f, 0.0f);

    // 1) 垂直入射不偏折。
    {
        glm::vec3 refracted(0.0f);
        const bool hit = refractDirection(up, up, kWaterToAirEta, refracted);
        const bool passed = hit && glm::length(refracted - up) < 1e-5f;
        out << "vertical=" << (passed ? "ok" : "FAIL");
        ok = ok && passed;
    }

    // 2) 与法线成 30° 入射 → 出射角 asin(sin30 / 1.333) ≈ 22.02°，且仍在同一竖直平面内。
    {
        const float incidentDegrees = 30.0f;
        const float theta = degreesToRadians(incidentDegrees);
        const glm::vec3 incident(std::sin(theta), std::cos(theta), 0.0f);
        glm::vec3 refracted(0.0f);
        const bool hit = refractDirection(incident, up, kWaterToAirEta, refracted);
        const float expected = radiansToDegrees(std::asin(glm::clamp(kWaterToAirEta * std::sin(theta), -1.0f, 1.0f)));
        const float actual = radiansToDegrees(std::acos(glm::clamp(refracted.y, -1.0f, 1.0f)));
        const bool planar = std::abs(refracted.z) < 1e-5f;
        const bool passed = hit && std::abs(actual - expected) < 0.05f && planar;
        out << " 30deg=" << (passed ? "ok" : "FAIL") << "(expected " << expected << ", actual " << actual << ")";
        ok = ok && passed;
    }

    // 3) 临界角（asin(1/1.333) ≈ 48.6°）两侧：内侧还透、外侧全内反射。
    {
        const float critical = radiansToDegrees(std::asin(1.0f / kWaterToAirEta));
        const float inside = critical - 0.2f;
        const float outside = critical + 0.2f;
        glm::vec3 insideRefracted(0.0f);
        glm::vec3 outsideRefracted(0.0f);
        const bool insideOk = refractDirection(
            glm::vec3(std::sin(degreesToRadians(inside)), std::cos(degreesToRadians(inside)), 0.0f), up,
            kWaterToAirEta, insideRefracted);
        const bool outsideOk = refractDirection(
            glm::vec3(std::sin(degreesToRadians(outside)), std::cos(degreesToRadians(outside)), 0.0f), up,
            kWaterToAirEta, outsideRefracted);
        const bool passed = insideOk && !outsideOk;
        out << " critical=" << (passed ? "ok" : "FAIL") << "(" << critical << "deg: inside透, outside TIR)";
        ok = ok && passed;
    }

    // 4) 波面倾斜时，折射方向跟着法线倒向偏：法线朝 +x 倾，出射 x 分量为正。
    {
        const glm::vec3 tilted = glm::normalize(glm::vec3(0.35f, 0.94f, 0.0f));
        glm::vec3 refracted(0.0f);
        const bool hit = refractDirection(up, tilted, kWaterToAirEta, refracted);
        const bool passed = hit && refracted.x < -0.05f;
        out << " slope=" << (passed ? "ok" : "FAIL");
        ok = ok && passed;
    }

    // 5) 波面起伏与梯度自洽：梯度是高度对 xz 的解析导数，用有限差分对一次。
    {
        glm::vec2 grad(0.0f);
        const glm::vec2 sample(1.25f, -0.75f);
        const float time = 0.4f;
        const float amp = 0.14f;
        waveHeight(sample, time, amp, grad);
        const float h = 1e-3f;
        glm::vec2 unused(0.0f);
        const float dx = (waveHeight(sample + glm::vec2(h, 0.0f), time, amp, unused) -
                          waveHeight(sample - glm::vec2(h, 0.0f), time, amp, unused)) / (2.0f * h);
        const float dz = (waveHeight(sample + glm::vec2(0.0f, h), time, amp, unused) -
                          waveHeight(sample - glm::vec2(0.0f, h), time, amp, unused)) / (2.0f * h);
        const bool passed = std::abs(dx - grad.x) < 2e-2f && std::abs(dz - grad.y) < 2e-2f;
        out << " gradient=" << (passed ? "ok" : "FAIL") << "(analytic " << grad.x << "," << grad.y
            << " fd " << dx << "," << dz << ")";
        ok = ok && passed;
    }

    // 6) TD#38：水下 Snell 窗的反射率 / alpha。垂直入射 R = ((1.333-1)/(1.333+1))^2 ≈ 0.0204，
    //    临界角附近逼近 1，窗外（全内反射）恒为 1；alpha 跟着 R 走（窗口内透，窗外挡）。
    {
        const float r0 = fresnelBelow(1.0f, kWaterToAirEta);
        const float critical = radiansToDegrees(std::asin(1.0f / kWaterToAirEta));
        const float nearCriticalCos = std::cos(degreesToRadians(critical - 0.2f));
        const float outsideCos = std::cos(degreesToRadians(critical + 1.0f));
        const float rNear = fresnelBelow(nearCriticalCos, kWaterToAirEta);
        const float rOut = fresnelBelow(outsideCos, kWaterToAirEta);
        const float a0 = belowAlpha(1.0f, kWaterToAirEta, 1.0f);
        const float aOut = belowAlpha(outsideCos, kWaterToAirEta, 1.0f);
        const float aFade = belowAlpha(1.0f, kWaterToAirEta, 0.2f);
        const bool passed = std::abs(r0 - 0.0204f) < 2e-3f && rNear > 0.5f && rOut == 1.0f &&
                            a0 < 0.05f && aOut > 0.98f && aFade > a0;
        out << " snell=" << (passed ? "ok" : "FAIL") << "(R0 " << r0 << ", Rnear " << rNear
            << ", Rout " << rOut << ", a0 " << a0 << ", aOut " << aOut << ")";
        ok = ok && passed;
    }

    report = out.str();
    return ok;
}
} // namespace tiny::waterrefract
