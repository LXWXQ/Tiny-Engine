#pragma once

#include <string>

#include <glm/glm.hpp>

// TD#38（决策 217）：水下折射的 CPU 镜像。
//
// 着色器里的折射（shaders/present.frag 的 ApplyUnderwater）没法直接用金标验证：
// 它只在「相机在水下 + 画面里真的有水上几何」时才有像素落进去，而现在的
// 水面 pass 从下方是不透明的（见 docs/70-status/tech-debt.md 的 TD#38），
// 所以整条链路的算术单独放在这里，用 --water-refract-selftest 做确定性校验。
namespace tiny::waterrefract
{
// 水 → 空气。eta = n_water / n_air ≈ 1.333，临界角 asin(1/1.333) ≈ 48.6°。
constexpr float kWaterToAirEta = 1.333f;

// 与 GLSL refract(I, -N, eta) 同义：incident 指向上方界面，surfaceNormalUp 是水面朝上的法线。
// 水 → 空气的出射角按 asin(eta·sinθ) 变大（远离法线）；超过临界角返回 false（全内反射），out 不变。
bool refractDirection(const glm::vec3& incident, const glm::vec3& surfaceNormalUp, float eta, glm::vec3& out);

// TD#38：从水下往上看的 Snell 窗 / 菲涅耳，与 shaders/water.frag 的 submerged 分支同式。
// 返回水→空气界面的非偏振反射率：垂直入射 ≈ 0.0204，逼近临界角 → 1；
// 入射角超过临界角（全内反射）直接返回 1。
float fresnelBelow(float cosIncident, float eta);

// 从水下看该像素的 alpha = 1 - (1 - R) * transmit：
// 窗口内是半透明（能透出水上世界），窗口外 R = 1 整片不透明。
float belowAlpha(float cosIncident, float eta, float transmit);

// 两列方向错相的正弦波面，返回高度（米），grad 输出 xz 梯度。与着色器 WaterWaveHeight 同式。
float waveHeight(const glm::vec2& xz, float time, float amp, glm::vec2& grad);

// 纯逻辑自检：垂直不偏折 / 30° 入射偏折到 asin(sin30/eta) / 临界角两侧 / 波面倾斜时方位正确 /
// 水下 Snell 窗反射率与 alpha（垂直≈0.02，临界角→1，窗外=1）。
bool selfTest(std::string& report);
}
