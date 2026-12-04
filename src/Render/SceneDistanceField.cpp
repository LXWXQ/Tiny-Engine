#include "Render/SceneDistanceField.h"

#include <string>

#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/Model.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
bool insideRegion(const glm::vec3& p, const glm::vec3& center, float halfExtent)
{
    return std::abs(p.x - center.x) <= halfExtent &&
           std::abs(p.y - center.y) <= halfExtent &&
           std::abs(p.z - center.z) <= halfExtent;
}
} // namespace

bool tiny::collectSceneTriangles(Scene& scene,
                           const glm::vec3& regionCenter,
                           float regionHalfExtent,
                           std::size_t maxTriangles,
                           SceneTriangleSoup& out,
                           std::string& error)
{
    error.clear();
    out = SceneTriangleSoup{};
    if (regionHalfExtent <= 0.0f)
    {
        error = "scene distance field: region half extent must be positive";
        return false;
    }
    if (maxTriangles == 0)
    {
        error = "scene distance field: triangle budget must be positive";
        return false;
    }

    auto& registry = scene.getRegistry();
    // 只收「有网格 + 有世界矩阵」的实体；天空盒与几何天空不参与遮蔽
    // （它们在远平面/相机锁定，世界坐标没有物理意义）。
    auto view = registry.view<MeshComponent, WorldTransformComponent>();
    glm::vec3 boundsMin(std::numeric_limits<float>::max());
    glm::vec3 boundsMax(-std::numeric_limits<float>::max());

    glm::vec3 firstCentroid(0.0f);
    bool firstCentroidSet = false;
    for (auto entity : view)
    {
        const auto& mesh = view.get<MeshComponent>(entity);
        const auto& world = view.get<WorldTransformComponent>(entity);
        if (!mesh.model)
        {
            ++out.entitiesSkipped;
            continue;
        }
        if (const auto* tag = registry.try_get<RenderTagComponent>(entity))
        {
            if (tag->isSkybox || tag->isSkyGeometry || tag->isGrid)
            {
                ++out.entitiesSkipped;
                continue;
            }
        }

        const auto& vertices = mesh.model->getCpuVertices();
        const auto& indices = mesh.model->getCpuIndices();
        if (vertices.empty() || indices.size() < 3)
        {
            ++out.entitiesSkipped;
            continue;
        }

        ++out.entities;
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3)
        {
            const glm::vec3 a = glm::vec3(world.matrix * glm::vec4(vertices[indices[i + 0]].position, 1.0f));
            const glm::vec3 b = glm::vec3(world.matrix * glm::vec4(vertices[indices[i + 1]].position, 1.0f));
            const glm::vec3 c = glm::vec3(world.matrix * glm::vec4(vertices[indices[i + 2]].position, 1.0f));
            const glm::vec3 centroid = (a + b + c) / 3.0f;
            if (firstCentroidSet == false)
            {
                firstCentroid = centroid;
                firstCentroidSet = true;
            }
            if (!insideRegion(centroid, regionCenter, regionHalfExtent))
            {
                ++out.trianglesOutsideRegion;
                continue;
            }
            if (out.triangles.size() / 3 >= maxTriangles)
            {
                out.truncated = true;
                break;
            }
            out.triangles.push_back(a);
            out.triangles.push_back(b);
            out.triangles.push_back(c);
            boundsMin = glm::min(boundsMin, glm::min(a, glm::min(b, c)));
            boundsMax = glm::max(boundsMax, glm::max(a, glm::max(b, c)));
        }
        if (out.truncated)
            break;
    }

    if (out.triangles.empty())
    {
        // 决策 164：空结果必须自己说出原因 —— 第一次烘出 15,452 三角形、第二次烘同一个
        // 区域却是「没有三角形」，光看这句话分不清是区域不对还是实体少了。
        error = "scene distance field: no triangles inside the region (entities=" +
                std::to_string(out.entities) + " skipped=" + std::to_string(out.entitiesSkipped) +
                " outside=" + std::to_string(out.trianglesOutsideRegion) +
                " firstCentroid=(" + std::to_string(firstCentroid.x) + ", " +
                std::to_string(firstCentroid.y) + ", " + std::to_string(firstCentroid.z) +
                ") center=(" + std::to_string(regionCenter.x) + ", " +
                std::to_string(regionCenter.y) + ", " + std::to_string(regionCenter.z) +
                ") half=" + std::to_string(regionHalfExtent) + ")";
        return false;
    }

    out.boundsMin = boundsMin;
    out.boundsMax = boundsMax;
    return true;
}

