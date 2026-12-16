#include "Editor/SceneTemplates.h"

#include "Editor/SceneSerializer.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/FeatureComponents.h"
#include "Scene/SceneDescription.h"
#include "Terrain/TerrainConfig.h"
#include "AssetPaths.h"

#include <cstdio>
#include <filesystem>
#include <string>

namespace editor
{
namespace
{

constexpr float kPi = 3.14159265358979323846f;

const std::vector<SceneTemplateInfo> kTemplates = {
    { "blank", "空白", "只有相机、天空和一套默认设置，从零开始搭" },
    { "showcase", "展示", "PBR 球体阵列 + 地形 + 水面，调材质和灯光的标定场景" },
    { "terrain", "地形", "大世界地形（8192 m，1025×1025 高度场）+ 相机俯瞰，练笔刷和地形材质" },
    { "water", "水面", "水面平面 + 水下/焦散参数，调水体和反射" },
    { "indoor", "室内", "封闭房间 + 两盏点光源，调近距离光照和阴影" },
};

void placeCamera(Scene& scene, const glm::vec3& position, const glm::vec3& euler)
{
    TransformComponent& camera = scene.getCameraTransform();
    camera.setTranslation(position);
    camera.setEuler(euler);
    camera.setScale(glm::vec3(1.0f));
    scene.markTransformDirty(scene.getCameraEntity());
}

entt::entity addBox(Scene& scene, const char* name, const glm::vec3& center, const glm::vec3& scale)
{
    const std::string path = std::string(TINY_RESOURCE_DIR) + "Models/debug_cube.obj";
    const entt::entity entity = scene.createMeshEntity(path, name);
    if (entity == entt::null)
        return entity;

    TransformComponent& transform = scene.getRegistry().get<TransformComponent>(entity);
    transform.setTranslation(center);
    transform.setScale(scale);
    scene.markTransformDirty(entity);
    return entity;
}

entt::entity addPointLight(Scene& scene, const char* name, const glm::vec3& position,
                           const glm::vec4& color, float intensity, float radius)
{
    const entt::entity entity = scene.createEntity();
    scene.getRegistry().emplace<NameComponent>(entity, NameComponent{ name });

    TransformComponent& transform = scene.getRegistry().get<TransformComponent>(entity);
    transform.setTranslation(position);
    scene.markTransformDirty(entity);

    scene::LightComponent light;
    light.color = color;
    light.intensity = intensity;
    light.radius = radius;
    scene.getRegistry().emplace<scene::LightComponent>(entity, light);
    return entity;
}

bool buildBlank(Scene& scene, std::string& error)
{
    (void)error;
    scene.clearEntities();
    scene.resetSceneComponentsFromSettings();
    placeCamera(scene, glm::vec3(0.0f, 3.0f, 9.0f), glm::vec3(-0.15f, kPi, 0.0f));
    return true;
}

bool buildShowcase(Scene& scene, std::string& error)
{
    // 展示模板直接复用仓库里已经标定过的 showcase 场景：重新载入再 capture，
    // 保证模板文件与手动打开 showcase 的内容一致（不复制一份会漂移的副本）。
    scene.clearEntities();
    scene.resetSceneComponentsFromSettings();

    const std::string source = "tools/scenes/showcase/showcase.scene.json";
    scene::SceneDescription description;
    if (!SceneSerializer::loadFromFile(source, description, error))
    {
        error = "读取 " + source + " 失败：" + error;
        return false;
    }
    if (!scene.buildFromDescription(description, error))
    {
        error = "构建 " + source + " 失败：" + error;
        return false;
    }
    return true;
}

bool buildTerrain(Scene& scene, std::string& error)
{
    (void)error;
    scene.clearEntities();
    scene.resetSceneComponentsFromSettings();

    // 大世界地形模板：8192 m 见方、1025×1025 高度场（格距 8 m）、3 级 LOD。
    // chunkGrid 用 1×1，GPU 高度场 + GPU 网格装配（TerrainGpuMeshBuilder）才会接管。
    terrain::TerrainConfig config;
    config.seed = 12345;
    config.resolutionX = 1025;
    config.resolutionZ = 1025;
    config.sizeX = 8192.0f;
    config.sizeZ = 8192.0f;
    config.baseHeight = -60.0f;
    config.heightScale = 700.0f;
    config.octaveCount = 6;
    config.persistence = 0.55f;
    config.noiseFrequency = 0.00045f;
    config.ridgeWeight = 0.70f;
    config.ridgeSharpness = 2.6f;
    config.detailWeight = 0.3f;
    config.heightCurve = 1.7f;
    config.islandWeight = 0.85f;
    config.islandRadius = 0.48f;
    config.edgeFalloff = 0.3f;
    config.uvTiling = 0.25f;
    config.lodLevelCount = 3;
    config.chunkGridX = 1;
    config.chunkGridZ = 1;

    if (scene.createTerrainEntity(config, "Terrain", glm::vec3(0.0f, -2.0f, 0.0f)) == entt::null)
    {
        error = "地形生成失败";
        return false;
    }
    scene.waitForTerrainGeneration();
    placeCamera(scene, glm::vec3(0.0f, 760.0f, -3300.0f), glm::vec3(0.30f, 0.0f, 0.0f));
    return true;
}

bool buildWater(Scene& scene, std::string& error)
{
    scene.clearEntities();

    // 水面参数是场景组件（scene.water）的权威来源：先改设置再重建组件。
    scene.getSettings().waterEnabled = true;
    scene.getSettings().waterLevel = 1.2f;
    scene.getSettings().waterWaveStrength = 1.0f;
    scene.getSettings().waterWaveSpeed = 1.0f;
    scene.getSettings().waterPlanarReflection = true;
    scene.resetSceneComponentsFromSettings();

    if (addBox(scene, "SeaFloor", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(90.0f, 0.2f, 90.0f)) == entt::null)
    {
        error = "水面模板的地床创建失败";
        return false;
    }
    addPointLight(scene, "SunFill", glm::vec3(-6.0f, 9.0f, 6.0f), glm::vec4(1.0f, 0.94f, 0.86f, 1.0f), 4.0f, 24.0f);
    placeCamera(scene, glm::vec3(0.0f, 3.2f, 16.0f), glm::vec3(-0.10f, kPi, 0.0f));
    return true;
}

bool buildIndoor(Scene& scene, std::string& error)
{
    scene.clearEntities();
    scene.resetSceneComponentsFromSettings();

    // debug_cube.obj 是 1×1×1 的单位立方体：压扁/拉长就是地板、天花板和墙。
    constexpr float kHalf = 6.0f;
    constexpr float kHeight = 4.0f;
    if (addBox(scene, "Floor", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(2.0f * kHalf, 0.2f, 2.0f * kHalf)) == entt::null ||
        addBox(scene, "Ceiling", glm::vec3(0.0f, kHeight, 0.0f), glm::vec3(2.0f * kHalf, 0.2f, 2.0f * kHalf)) == entt::null ||
        addBox(scene, "WallNorth", glm::vec3(0.0f, kHeight * 0.5f, -kHalf), glm::vec3(2.0f * kHalf, kHeight, 0.2f)) == entt::null ||
        addBox(scene, "WallSouth", glm::vec3(0.0f, kHeight * 0.5f, kHalf), glm::vec3(2.0f * kHalf, kHeight, 0.2f)) == entt::null ||
        addBox(scene, "WallWest", glm::vec3(-kHalf, kHeight * 0.5f, 0.0f), glm::vec3(0.2f, kHeight, 2.0f * kHalf)) == entt::null ||
        addBox(scene, "WallEast", glm::vec3(kHalf, kHeight * 0.5f, 0.0f), glm::vec3(0.2f, kHeight, 2.0f * kHalf)) == entt::null)
    {
        error = "室内模板的墙面创建失败";
        return false;
    }

    addBox(scene, "Table", glm::vec3(0.0f, 0.75f, 0.0f), glm::vec3(2.2f, 1.5f, 1.2f));
    addPointLight(scene, "LampWarm", glm::vec3(-2.4f, 3.1f, -1.6f), glm::vec4(1.0f, 0.86f, 0.68f, 1.0f), 12.0f, 14.0f);
    addPointLight(scene, "LampCool", glm::vec3(2.6f, 3.1f, 1.8f), glm::vec4(0.72f, 0.84f, 1.0f, 1.0f), 9.0f, 12.0f);
    placeCamera(scene, glm::vec3(0.0f, 1.8f, 4.2f), glm::vec3(-0.05f, kPi, 0.0f));
    return true;
}

using BuildFn = bool (*)(Scene&, std::string&);

struct Builder
{
    const char* id;
    BuildFn build;
};

const Builder kBuilders[] = {
    { "blank", &buildBlank },
    { "showcase", &buildShowcase },
    { "terrain", &buildTerrain },
    { "water", &buildWater },
    { "indoor", &buildIndoor },
};

} // namespace

bool buildSceneFromTemplate(Scene& scene, const std::string& id, std::string& error)
{
    for (const Builder& builder : kBuilders)
    {
        if (id == builder.id)
        {
            error.clear();
            return builder.build(scene, error);
        }
    }
    error = "未知场景模板：" + id;
    return false;
}

const std::vector<SceneTemplateInfo>& sceneTemplateCatalog()
{
    return kTemplates;
}

const SceneTemplateInfo* findSceneTemplate(const std::string& id)
{
    for (const SceneTemplateInfo& info : kTemplates)
    {
        if (id == info.id)
            return &info;
    }
    return nullptr;
}

bool isKnownSceneTemplate(const std::string& id)
{
    return findSceneTemplate(id) != nullptr;
}

std::string sceneTemplateRelativePath(const std::string& id)
{
    return std::string("tools/scenes/templates/") + id + ".scene.json";
}

int writeSceneTemplates(Scene& scene, const std::string& directory, std::string& error)
{
    std::error_code code;
    std::filesystem::create_directories(directory, code);

    int written = 0;
    for (const Builder& builder : kBuilders)
    {
        std::string buildError;
        const Builder* entry = &builder;
        const bool built = entry->build(scene, buildError);
        if (!built)
        {
            std::fprintf(stderr, "[Template] %s 生成失败：%s\n", entry->id, buildError.c_str());
            error = buildError;
            continue;
        }

        const scene::SceneDescription description = scene.captureDescription();
        const std::string path = (std::filesystem::path(directory) /
                                  (std::string(entry->id) + ".scene.json")).generic_string();
        std::string saveError;
        if (!SceneSerializer::saveToFile(description, path, saveError))
        {
            std::fprintf(stderr, "[Template] %s 写盘失败：%s\n", entry->id, saveError.c_str());
            error = saveError;
            continue;
        }

        std::printf("[Template] %s -> %s（%zu 个实体，%zu 个场景组件）\n", entry->id, path.c_str(),
                    description.entities.size(), description.sceneComponents.size());
        ++written;
    }
    return written;
}

} // namespace editor