#include "Scene/ScenePresets.h"

#include "Scene/Scene.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <optional>
#include <vector>

namespace
{

struct Adjustment
{
    const char* componentType = "";
    const char* propertyName = "";
    scene::PropertyValue value;
};

struct PresetDefinition
{
    const char* label = "";
    std::vector<Adjustment> adjustments;
};

scene::PropertyValue floatValue(float value)
{
    return scene::PropertyValue::fromFloat(value);
}

scene::PropertyValue colorValue(float r, float g, float b)
{
    return scene::PropertyValue::fromColor(glm::vec4(r, g, b, 1.0f));
}

scene::PropertyValue vec3Value(float x, float y, float z)
{
    return scene::PropertyValue::fromVec3(glm::vec3(x, y, z));
}

// 四套预设的读数来自 docs/80-roadmap/scene-fx-editor-plan.md 的 A2 一节：
// 正午=高角度硬光、黄金时刻=低角度暖光长阴影、阴天=大面积柔光、夜晚=冷色低照度。
std::vector<PresetDefinition> buildPresets()
{
    std::vector<PresetDefinition> presets;

    PresetDefinition noon;
    noon.label = "Noon";
    noon.adjustments = {
        { "scene.sun", "intensity", floatValue(20.0f) },
        { "scene.sun", "color", colorValue(1.00f, 0.96f, 0.90f) },
        { "scene.sun", "angularRadius", floatValue(0.8f) },
        { "scene.environment", "exposure", floatValue(0.95f) },
        { "scene.environment", "lightIntensity", floatValue(0.95f) },
        { "scene.environment", "lightColor", colorValue(1.00f, 0.98f, 0.95f) },
        { "scene.shadows", "strength", floatValue(0.85f) },
        // 决策 169：把四套预设的云量/雾距拉开，否则正午与阴天两两差异只有 6%。
        { "scene.fog", "density", floatValue(0.00012f) },
        { "scene.clouds", "coverage", floatValue(0.25f) },
        // 决策 167：预设包含光方向。只有颜色的"预设"没有意义 ——
        // 阴影朝向就是光照的一部分，四套预设必须能从阴影方向上看出来。
        { "scene.environment", "lightDirection", vec3Value(0.35f, 1.0f, 0.25f) },
    };
    presets.push_back(noon);

    PresetDefinition golden;
    golden.label = "Golden hour";
    golden.adjustments = {
        { "scene.sun", "intensity", floatValue(12.0f) },
        { "scene.sun", "color", colorValue(1.00f, 0.62f, 0.30f) },
        { "scene.sun", "angularRadius", floatValue(1.8f) },
        { "scene.environment", "exposure", floatValue(1.20f) },
        { "scene.environment", "lightIntensity", floatValue(0.66f) },
        { "scene.environment", "lightColor", colorValue(1.00f, 0.80f, 0.62f) },
        { "scene.shadows", "strength", floatValue(0.72f) },
        { "scene.fog", "density", floatValue(0.0007f) },
        { "scene.clouds", "coverage", floatValue(0.50f) },
        // 低角度侧光：仰角约 10°，长阴影。
        { "scene.environment", "lightDirection", vec3Value(1.0f, 0.18f, 0.35f) },
    };
    presets.push_back(golden);

    PresetDefinition overcast;
    overcast.label = "Overcast";
    overcast.adjustments = {
        { "scene.sun", "intensity", floatValue(2.0f) },
        { "scene.sun", "color", colorValue(0.72f, 0.76f, 0.82f) },
        { "scene.sun", "angularRadius", floatValue(3.0f) },
        { "scene.environment", "exposure", floatValue(1.10f) },
        { "scene.environment", "lightIntensity", floatValue(1.45f) },
        { "scene.environment", "lightColor", colorValue(0.80f, 0.84f, 0.90f) },
        { "scene.shadows", "strength", floatValue(0.30f) },
        { "scene.fog", "density", floatValue(0.0022f) },
        { "scene.clouds", "coverage", floatValue(0.95f) },
        // 阴天：光接近天顶、略偏，阴影几乎没有方向性。
        { "scene.environment", "lightDirection", vec3Value(0.15f, 1.0f, 0.75f) },
    };
    presets.push_back(overcast);

    PresetDefinition night;
    night.label = "Night";
    night.adjustments = {
        { "scene.sun", "intensity", floatValue(0.35f) },
        { "scene.sun", "color", colorValue(0.36f, 0.44f, 0.78f) },
        { "scene.sun", "angularRadius", floatValue(0.6f) },
        { "scene.environment", "exposure", floatValue(1.35f) },
        { "scene.environment", "lightIntensity", floatValue(0.16f) },
        { "scene.environment", "lightColor", colorValue(0.30f, 0.38f, 0.62f) },
        { "scene.shadows", "strength", floatValue(0.45f) },
        { "scene.fog", "density", floatValue(0.0008f) },
        { "scene.clouds", "coverage", floatValue(0.25f) },
        // 夜晚：冷色高空月光，方向仍是天顶附近。
        { "scene.environment", "lightDirection", vec3Value(0.3f, 1.0f, 0.5f) },
    };
    presets.push_back(night);

    return presets;
}

} // namespace

const char* lightPresetLabel(int index)
{
    static const std::vector<PresetDefinition> presets = buildPresets();
    if (index < 0)
        return "None (keep scene values)";
    if (index >= static_cast<int>(presets.size()))
        return "None";
    return presets[static_cast<size_t>(index)].label;
}

bool applyLightPreset(Scene& targetScene, int index, std::string& error)
{
    static const std::vector<PresetDefinition> presets = buildPresets();
    error.clear();
    if (index < 0 || index >= static_cast<int>(presets.size()))
    {
        error = "light preset index out of range";
        return false;
    }

    const entt::entity settingsEntity = targetScene.getSceneSettingsEntity();
    if (settingsEntity == entt::null)
    {
        error = "scene has no settings entity";
        return false;
    }

    // 按组件分组，一个组件只调一次 applyComponentRecord：
    // 这样撤销栈里是「一次预设 = 每组件一条」，而不是每条属性一条。
    std::vector<std::string> touchedTypes;
    for (const Adjustment& adjustment : presets[static_cast<size_t>(index)].adjustments)
    {
        const std::string type = adjustment.componentType;
        if (std::find(touchedTypes.begin(), touchedTypes.end(), type) == touchedTypes.end())
            touchedTypes.push_back(type);
    }

    std::string appliedTypes;
    for (const std::string& type : touchedTypes)
    {
        // 组件没挂载就跳过：预设是「尽力而为」，不是硬依赖。
        const std::optional<scene::ComponentRecord> current =
            targetScene.readComponent(settingsEntity, type);
        if (!current.has_value())
            continue;

        scene::ComponentRecord updated = *current;
        bool changed = false;
        for (const Adjustment& adjustment : presets[static_cast<size_t>(index)].adjustments)
        {
            if (type != adjustment.componentType)
                continue;
            scene::NamedProperty* property = updated.find(adjustment.propertyName);
            if (property == nullptr)
                continue;
            if (property->value == adjustment.value)
                continue;
            property->value = adjustment.value;
            changed = true;
        }
        if (!changed)
            continue;
        if (!targetScene.applyComponentRecord(settingsEntity, updated))
        {
            error = "applyComponentRecord failed for " + type;
            return false;
        }
        appliedTypes += appliedTypes.empty() ? "" : ",";
        appliedTypes += type;
    }

    if (appliedTypes.empty())
        error = "no scene component was updated (missing components?)";
    return appliedTypes.empty() == false;
}

bool captureSceneComponentSnapshot(Scene& targetScene,
                                   std::vector<scene::ComponentRecord>& out,
                                   std::string& error)
{
    error.clear();
    out.clear();
    const entt::entity settingsEntity = targetScene.getSceneSettingsEntity();
    if (settingsEntity == entt::null)
    {
        error = "scene has no settings entity";
        return false;
    }
    out = targetScene.captureComponentRecords(settingsEntity);
    return out.empty() == false;
}

bool applySceneComponentSnapshot(Scene& targetScene,
                                 const std::vector<scene::ComponentRecord>& records,
                                 std::string& error)
{
    error.clear();
    const entt::entity settingsEntity = targetScene.getSceneSettingsEntity();
    if (settingsEntity == entt::null)
    {
        error = "scene has no settings entity";
        return false;
    }
    for (const scene::ComponentRecord& record : records)
    {
        if (!targetScene.hasComponent(settingsEntity, record.type))
            continue;
        if (!targetScene.applyComponentRecord(settingsEntity, record))
        {
            error = "applyComponentRecord failed for " + record.type;
            return false;
        }
    }
    return true;
}
