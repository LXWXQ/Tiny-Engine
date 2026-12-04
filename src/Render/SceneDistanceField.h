#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <string>
#include <vector>

class Scene;   // Scene.h 里是全局命名空间的 class Scene（不是 tiny::Scene）

namespace tiny
{

// 决策 163：从场景里收集「世界空间三角形汤」，作为距离体积的输入。
//
// 为什么按兴趣区裁剪：地形 chunk 可能铺到几公里，而体积只覆盖相机附近
// 几十米；不裁剪的话 48^3 的体素会粗到没有意义，而且烘烤时间会按三角形数
// 线性膨胀。所以这里收的是一个以 regionCenter 为中心、半边长 regionHalfExtent
// 的立方体，只保留「包围盒与该立方体相交」的网格实体，并逐三角形按质心过滤。
struct SceneTriangleSoup
{
    std::vector<glm::vec3> triangles;   // 每三个一组，世界空间
    glm::vec3 boundsMin{ 0.0f };
    glm::vec3 boundsMax{ 0.0f };
    std::size_t entities = 0;
    std::size_t entitiesSkipped = 0;    // 天空盒/天空几何/无网格
    std::size_t trianglesOutsideRegion = 0;
    bool truncated = false;
};

// 收集场景三角形。maxTriangles 是硬上限（超出后置 truncated 并停止追加）。
bool collectSceneTriangles(Scene& scene,
                           const glm::vec3& regionCenter,
                           float regionHalfExtent,
                           std::size_t maxTriangles,
                           SceneTriangleSoup& out,
                           std::string& error);

} // namespace tiny
