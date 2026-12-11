#include "Scene/ParticleCurves.h"

#include "Scene/ComponentRegistry.h"

#include <cstdio>
#include <string>
#include <vector>

namespace scene
{
namespace
{

bool nearly(float a, float b, float epsilon = 1e-4f)
{
    return std::fabs(a - b) <= epsilon;
}

bool nearly(const glm::vec4& a, const glm::vec4& b, float epsilon = 1e-4f)
{
    return nearly(a.x, b.x, epsilon) && nearly(a.y, b.y, epsilon) &&
           nearly(a.z, b.z, epsilon) && nearly(a.w, b.w, epsilon);
}

void fail(std::string& failures, const std::string& message)
{
    if (!failures.empty())
        failures += " | ";
    failures += message;
}

} // namespace

bool particleCurveSelfTest(std::string& report)
{
    std::string failures;

    // ---- 1. 颜色渐变：端点 / 中点 / 越界 ----
    ParticleEmitterComponent emitter;
    emitter.useGradient = true;
    emitter.gradientT0 = 0.0f;
    emitter.gradientT1 = 0.25f;
    emitter.gradientT2 = 0.75f;
    emitter.gradientT3 = 1.0f;
    emitter.gradientColor0 = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    emitter.gradientColor1 = glm::vec4(0.0f, 1.0f, 0.0f, 0.5f);
    emitter.gradientColor2 = glm::vec4(0.0f, 0.0f, 1.0f, 0.25f);
    emitter.gradientColor3 = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);

    if (!nearly(sampleParticleGradient(emitter, 0.0f), emitter.gradientColor0))
        fail(failures, "gradient t=0 不是 stop0");
    if (!nearly(sampleParticleGradient(emitter, 0.25f), emitter.gradientColor1))
        fail(failures, "gradient t=stop1 不是 stop1");
    if (!nearly(sampleParticleGradient(emitter, 1.0f), emitter.gradientColor3))
        fail(failures, "gradient t=1 不是 stop3");
    if (!nearly(sampleParticleGradient(emitter, -3.0f), emitter.gradientColor0))
        fail(failures, "gradient 负时间没有夹到 stop0");
    if (!nearly(sampleParticleGradient(emitter, 7.0f), emitter.gradientColor3))
        fail(failures, "gradient 超界时间没有夹到 stop3");
    const glm::vec4 mid = sampleParticleGradient(emitter, 0.5f);
    const glm::vec4 expectedMid = glm::mix(emitter.gradientColor1, emitter.gradientColor2, 0.5f);
    if (!nearly(mid, expectedMid))
        fail(failures, "gradient 中点插值不对");

    // 停靠点乱序时要按非递减夹取：T2=0.10 被抬到 T1=0.9，
    // 于是 t=0.9 处同时落在 stop1/stop2，取前一段的末端（stop1）。
    ParticleEmitterComponent messy = emitter;
    messy.gradientT1 = 0.9f;
    messy.gradientT2 = 0.10f;
    if (!nearly(sampleParticleGradient(messy, 0.9f), messy.gradientColor1))
        fail(failures, "乱序停靠点没有夹成非递减（t=T1 处应为 stop1）");
    // 夹取后 0..0.9 是 stop0->stop1 的线性段，0.5 处应是该段的中点插值
    if (!nearly(sampleParticleGradient(messy, 0.5f),
                glm::mix(messy.gradientColor0, messy.gradientColor1, 0.5f / 0.9f)))
        fail(failures, "乱序夹取后仍有非单调段");
    if (!nearly(sampleParticleGradient(messy, 1.0f), messy.gradientColor3))
        fail(failures, "乱序夹取后末端不是 stop3");

    // ---- 2. 尺寸曲线：4 个采样点与中点 ----
    ParticleEmitterComponent sizes;
    sizes.useSizeCurve = true;
    sizes.startSize = 2.0f;
    sizes.sizeCurve0 = 1.0f;
    sizes.sizeCurve1 = 0.5f;
    sizes.sizeCurve2 = 0.25f;
    sizes.sizeCurve3 = 0.0f;
    if (!nearly(particleSizeAt(sizes, 0.0f), 2.0f))
        fail(failures, "size t=0 不是 startSize*curve0");
    if (!nearly(particleSizeAt(sizes, 1.0f / 3.0f), 1.0f))
        fail(failures, "size t=1/3 不是 startSize*curve1");
    if (!nearly(particleSizeAt(sizes, 2.0f / 3.0f), 0.5f))
        fail(failures, "size t=2/3 不是 startSize*curve2");
    if (!nearly(particleSizeAt(sizes, 1.0f), 0.0f))
        fail(failures, "size t=1 不是 startSize*curve3");
    // 关掉曲线要退回原来的 start→end 插值
    sizes.useSizeCurve = false;
    if (!nearly(particleSizeAt(sizes, 0.5f), glm::mix(2.0f, sizes.endSize, 0.5f)))
        fail(failures, "关掉曲线后没有退回 start->end 插值");

    // ---- 3. 属性往返：10 个新字段都要能进 ComponentRecord ----
    ComponentRegistry registry;
    registerFeatureComponents(registry);
    const ComponentDescriptor* descriptor = registry.find("effects.particles");
    if (descriptor == nullptr)
    {
        fail(failures, "找不到 effects.particles 组件");
    }
    else
    {
        const char* required[] = { "useGradient", "gradientT0", "gradientT1", "gradientT2",
                                   "gradientT3", "gradientColor0", "gradientColor1",
                                   "gradientColor2", "gradientColor3", "useSizeCurve",
                                   "sizeCurve0", "sizeCurve1", "sizeCurve2", "sizeCurve3" };
        const ComponentRecord defaults = descriptor->defaults();
        for (const char* name : required)
        {
            if (defaults.find(name) == nullptr)
                fail(failures, std::string("默认记录缺字段 ") + name);
        }
        if (const NamedProperty* gradient = defaults.find("useGradient"))
        {
            if (gradient->value.asBool())
                fail(failures, "useGradient 默认值不是 false");
        }

        ParticleEmitterComponent probe;
        for (const PropertyDescriptor& property : descriptor->properties)
        {
            const PropertyValue value = property.get(&probe);
            property.set(&probe, value);
            if (property.get(&probe) != value)
                fail(failures, "属性往返不一致：" + property.name);
        }

        // 改过的值必须真的读回来（不能是"设了没生效"）
        probe.useGradient = true;
        probe.gradientT2 = 0.42f;
        probe.sizeCurve3 = 0.11f;
        for (const PropertyDescriptor& property : descriptor->properties)
        {
            if (property.name == "gradientT2" && !nearly(property.get(&probe).asFloat(), 0.42f))
                fail(failures, "gradientT2 没有读回 0.42");
            if (property.name == "sizeCurve3" && !nearly(property.get(&probe).asFloat(), 0.11f))
                fail(failures, "sizeCurve3 没有读回 0.11");
            if (property.name == "useGradient" && !property.get(&probe).asBool())
                fail(failures, "useGradient 没有读回 true");
        }
    }

    char buffer[512];
    std::snprintf(buffer, sizeof(buffer),
                  "[particle-curve] gradient=4stops size=4keys props=%zu %s\n",
                  descriptor != nullptr ? descriptor->properties.size() : std::size_t(0),
                  failures.empty() ? "PASS" : "FAIL");
    report = buffer;
    if (!failures.empty())
        report += "  " + failures + "\n";
    return failures.empty();
}

} // namespace scene