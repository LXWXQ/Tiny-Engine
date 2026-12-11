#pragma once

#include "Scene/FeatureComponents.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

namespace scene
{

// B15：粒子曲线采样。
//
// 两个函数都是"纯函数 + inline"：渲染侧（ParticlePass）每帧对每个粒子采样一次，
// 编辑器面板与自检也直接调用它们，保证"面板上看到的值"和"画出来的值"是同一条曲线。

inline float particleCurveSpan(float x, float a, float b)
{
    return b > a ? (x - a) / (b - a) : 0.0f;
}

// 4 停靠点颜色渐变。时间先按非递减夹取（面板拖过头也不会把整条曲线搅乱），
// 越界输入取端点颜色。
inline glm::vec4 sampleParticleGradient(const ParticleEmitterComponent& emitter, float t)
{
    float edge[4] = { glm::clamp(emitter.gradientT0, 0.0f, 1.0f),
                      glm::clamp(emitter.gradientT1, 0.0f, 1.0f),
                      glm::clamp(emitter.gradientT2, 0.0f, 1.0f),
                      glm::clamp(emitter.gradientT3, 0.0f, 1.0f) };
    edge[1] = std::max(edge[1], edge[0]);
    edge[2] = std::max(edge[2], edge[1]);
    edge[3] = std::max(edge[3], edge[2]);

    const glm::vec4 colors[4] = { emitter.gradientColor0, emitter.gradientColor1,
                                  emitter.gradientColor2, emitter.gradientColor3 };

    const float x = glm::clamp(t, edge[0], edge[3]);
    if (x <= edge[1])
        return glm::mix(colors[0], colors[1], particleCurveSpan(x, edge[0], edge[1]));
    if (x <= edge[2])
        return glm::mix(colors[1], colors[2], particleCurveSpan(x, edge[1], edge[2]));
    return glm::mix(colors[2], colors[3], particleCurveSpan(x, edge[2], edge[3]));
}

// 4 采样点的尺寸曲线（t = 0 / 1/3 / 2/3 / 1），中间线性插值。
inline float sampleParticleSizeCurve(const ParticleEmitterComponent& emitter, float t)
{
    const float values[4] = { emitter.sizeCurve0, emitter.sizeCurve1,
                              emitter.sizeCurve2, emitter.sizeCurve3 };
    const float x = glm::clamp(t, 0.0f, 1.0f) * 3.0f;
    const int index = std::min(2, static_cast<int>(x));
    return glm::mix(values[index], values[index + 1], x - static_cast<float>(index));
}

// 渲染侧入口：开关关掉时退回原来的 start→end 线性插值，
// 所以旧场景、旧金标与没开渐变的粒子行为完全不变。
inline glm::vec4 particleColorAt(const ParticleEmitterComponent& emitter, float t)
{
    return emitter.useGradient ? sampleParticleGradient(emitter, t)
                               : glm::mix(emitter.startColor, emitter.endColor, t);
}

inline float particleSizeAt(const ParticleEmitterComponent& emitter, float t)
{
    if (emitter.useSizeCurve)
        return emitter.startSize * sampleParticleSizeCurve(emitter, t);
    return glm::mix(emitter.startSize, emitter.endSize, t);
}

// 纯逻辑自检（`--particle-curve-selftest`）：采样端点/中点、夹取行为，
// 以及 10 个新属性在 ComponentRecord 上的 get/set 往返。
bool particleCurveSelfTest(std::string& report);

} // namespace scene