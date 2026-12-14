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

// 两列方向错相的正弦波面，返回高度（米），grad 输出 xz 梯度。与着色器 WaterWaveHeight 同式。
float waveHeight(const glm::vec2& xz, float time, float amp, glm::vec2& grad);

// 纯逻辑自检：垂直不偏折 / 30° 入射偏折到 asin(sin30/eta) / 临界角两侧 / 波面倾斜时方位正确。
bool selfTest(std::string& report);
}
