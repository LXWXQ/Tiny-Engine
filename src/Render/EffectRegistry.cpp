#include "Render/EffectRegistry.h"

#include <cstdio>
#include <sstream>

namespace tiny
{

namespace
{

// 现有效果的内置表。新增效果时**在这里加一行**，然后按任务书 §2.3 的 8 步补齐。
const EffectDescriptor kBuiltinEffects[] = {
    { "bloom",      "Bloom",        "scene.bloom",     "r.render.noBloom",  "false", "true",  "Bloom",      0.35f, true },
    { "ssao",       "SSAO",         "scene.ssao",      "r.render.noSsao",   "false", "true",  "SSAO",       0.25f, true },
    { "ssr",        "SSR",          "scene.ssr",       "r.render.noSsr",    "false", "true",  "SSR",        0.45f, true },
    { "taa",        "TAA",          "scene.taa",       "r.render.noTaa",    "false", "true",  "TAA",        0.20f, true },
    { "water",      "Water",        "scene.water",     "r.render.noWater",  "false", "true",  "Water",      0.90f, true },
    { "fog",        "Fog volume",   "scene.fog",       "r.fog.volume",      "1",     "0",     "FogVolume",  1.10f, true },   // G1：通道开关
    { "clouds",     "Clouds",       "scene.clouds",    "r.cloud.enabled",   "1",     "0",     "Cloud",      2.50f, true },   // G1：通道开关
    { "godrays", "God Rays", "scene.godrays", "r.render.noGodRays", "false", "true", "GodRay", 0.80f, true, "0,3.6,-14,-0.35,2.36" },
    { "sun",        "Sun flare",    "scene.sun",       "r.sun.flare",       "1",     "0",     "SunFlare",   0.12f, true, "0,3.6,-14,-0.5,2.36" },   // G1：机位对着太阳
    // TD-39：运动模糊原来只有 scene.motionBlur 组件 + setMotionBlurMatrix 的帧内开关，没有独立 CVar，
    // 于是自动生成的开关金标对一直是缺的。现在由 r.motion.enabled 做通道开关；静止机位下模糊是空操作，
    // 所以 extraArgs 带 --camera-pan 让相机真的动起来（否则 on/off 两图逐像素相同）。
    { "motion",     "Motion blur",  "scene.motionBlur","r.motion.enabled",  "1",     "0",     "Present",   0.30f, false, "", "--camera-pan 1" },
    { "rain",      "Rain",          "scene.weather",   "r.weather.precip",   "1", "0", "Weather", 1.20f, true, "0,3.6,-14,-8,0" },
    { "snow",      "Snow",          "scene.weather",   "r.weather.precip",   "1", "0", "Weather", 1.20f, true, "0,3.6,-14,-8,0" },
    { "lightning", "Lightning",     "scene.weather",   "r.weather.flash",    "1", "0", "Weather", 0.40f, true, "0,3.6,-14,10,0" },
    { "embers", "Embers", "scene.weather", "r.weather.preset", "2", "0", "Weather", 0.60f, true, "0,3.6,-14,-8,0" },
    { "smoke", "Smoke", "scene.weather", "r.weather.preset", "3", "0", "Weather", 0.60f, true, "0,3.6,-14,-8,0" },
    // A23：NPR 也是纯渲染期开关；on=1 绑的是 toon 档。
    { "npr",        "NPR toon",     "scene.npr",                "r.npr.mode",        "1",     "0",     "Lighting",   0.35f, true, "0,3.6,-14,12,135" },
    // A21：SSGI 没有 scene 组件（纯渲染期效果，靠 CVar 开关），所以 component 传空。
    { "ssgi",       "SSGI",         "scene.ssgi",                "r.ssgi.enabled",    "1",     "0",     "SSGI",       0.35f, true, "0,3.6,-14,28,135" },
    { "grade",      "Tonemap",      "scene.grade",                "r.grade.tonemap",   "1",     "0",     "Present",    0.20f, true },
    // A5：距离雾的高度衰减与各向异性。showcase 自带 scene.fog（density 0.00045），
    // 所以这两条能直接跑，不像天气类效果那样要重定向到别的场景。
    { "heightfog",  "Height fog",   "scene.fog",       "r.fog.heightFalloff", "0.09", "0", "Lighting", 0.20f, true, "0,120,-14,8,45" },
    { "foganiso",   "Fog aniso",    "scene.fog",       "r.fog.anisotropy",    "0.90", "0", "Lighting", 0.20f, true, "0,120,-14,8,45" },
    { "decals", "Decals", "fx.decal", "r.decal.enabled", "1", "0", "Lighting", 0.30f, true,
      "0,20,-10,25,45" },   // A7：贴花盒子在地面/模型上
    // A9：接触阴影跟着 SSAO 走（component 用 scene.ssao，on/off 由 r.contact.enabled 控制）。
    // 机位压到球体与地面的接缝附近，否则相机看不到接触阴影那一圈。
    { "contact",    "Contact shadow", "scene.contact",    "r.contact.enabled", "1",     "0",     "SSAO",       0.30f, true, "0,3.2,-9,0,10" },
    // A6：镜头效果组合（暗角 / 色差 / 脏镜头）。三者都是 present 阶段的全屏修饰，没有 scene 组件，
    // 靠 CVar 开关；默认全 0 时与旧画面逐像素一致，所以 on/off 的差就是效果本身。
    { "vignette",   "Vignette",      "scene.lens",                "r.lens.vignette",   "0.85",  "0",     "Present",    0.45f, true },
    { "lenschroma", "Lens chroma",   "scene.lens",                "r.lens.chroma",     "0.006", "0",     "Present",    0.45f, true },
    { "lensdirt",   "Lens dirt",     "scene.lens",                "r.lens.dirt",       "0.90",  "0",     "Present",    0.45f, true },
    // A15：大气 LUT。天空像素在 G-Buffer 里 a=0（没写过），着色在 lighting 的天空分支里做；
    // 机位抬高一点让画面里有一半天，否则读数全被几何占满。
    { "atmosphere", "Atmosphere LUT", "scene.atmosphere",               "r.atmosphere.enabled", "1",  "0",     "Lighting",   0.30f, true, "0,3.6,-14,-0.5,2.36" },
};

} // namespace

EffectRegistry& EffectRegistry::instance()
{
    static EffectRegistry registry;
    return registry;
}

EffectRegistry::EffectRegistry()
{
    effects.reserve(sizeof(kBuiltinEffects) / sizeof(kBuiltinEffects[0]));
    for (const EffectDescriptor& descriptor : kBuiltinEffects)
        effects.push_back(descriptor);
}

bool EffectRegistry::add(const EffectDescriptor& descriptor)
{
    if (descriptor.id.empty())
        return false;
    if (find(descriptor.id) != nullptr)
        return false;
    effects.push_back(descriptor);
    return true;
}

const EffectDescriptor* EffectRegistry::find(const std::string& id) const
{
    for (const EffectDescriptor& descriptor : effects)
    {
        if (descriptor.id == id)
            return &descriptor;
    }
    return nullptr;
}

void EffectRegistry::dump() const
{
    std::printf("[effects] count=%zu\n", effects.size());
    for (const EffectDescriptor& descriptor : effects)
    {
        std::printf("[effects] id=%s label=%s component=%s cvar=%s on=%s off=%s pass=%s budget=%.2f enabled=%d golden=p9-effect-%s camera=%s extra=%s\n",
            descriptor.id.c_str(),
            descriptor.label.c_str(),
            descriptor.componentType.empty() ? "-" : descriptor.componentType.c_str(),
            descriptor.cvar.empty() ? "-" : descriptor.cvar.c_str(),
            descriptor.onValue.empty() ? "-" : descriptor.onValue.c_str(),
            descriptor.offValue.empty() ? "-" : descriptor.offValue.c_str(),
            descriptor.passName.empty() ? "-" : descriptor.passName.c_str(),
            static_cast<double>(descriptor.budgetMs),
            descriptor.enabledByDefault ? 1 : 0,
            descriptor.id.c_str(),
            descriptor.camera.empty() ? "-" : descriptor.camera.c_str(),
            descriptor.extraArgs.empty() ? "-" : descriptor.extraArgs.c_str());
    }
}

bool EffectRegistry::selfTest(std::string& report) const
{
    std::ostringstream out;
    bool ok = true;
    std::size_t index = 0;
    for (const EffectDescriptor& descriptor : effects)
    {
        ++index;
        if (descriptor.id.empty() || descriptor.label.empty())
        {
            out << "  [" << index << "] FAIL: id/label is empty\n";
            ok = false;
            continue;
        }
        if (descriptor.budgetMs <= 0.0f)
        {
            out << "  [" << index << "] " << descriptor.id << " FAIL: budget must be > 0\n";
            ok = false;
        }
        if (!descriptor.cvar.empty() && descriptor.cvar.rfind("r.", 0) != 0)
        {
            out << "  [" << index << "] " << descriptor.id << " FAIL: cvar must start with r.\n";
            ok = false;
        }
        if (!descriptor.cvar.empty() && (descriptor.onValue.empty() || descriptor.offValue.empty()))
        {
            out << "  [" << index << "] " << descriptor.id << " FAIL: cvar without on/off value\n";
            ok = false;
        }
        for (std::size_t other = 0; other < index - 1; ++other)
        {
            if (effects[other].id == descriptor.id)
            {
                out << "  [" << index << "] " << descriptor.id << " FAIL: duplicate id\n";
                ok = false;
            }
        }
    }
    out << "[effects] selfTest " << (ok ? "PASS" : "FAIL") << " | effects=" << effects.size() << "\n";
    report = out.str();
    return ok;
}

} // namespace tiny
