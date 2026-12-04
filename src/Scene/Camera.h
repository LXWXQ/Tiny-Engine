#pragma once
#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>

class VulkanCamera 
{
public:
    void setPerspectiveProjection(float fovy, float aspect, float near, float far);
    void setViewYXZ(glm::vec3 position, glm::vec3 rotation);

    const glm::mat4& getProjection() const { return projectionMatrix; }
    const glm::mat4& getView() const { return viewMatrix; }

    // 决策 164：可见度体积跟随要用相机世界位置。视图矩阵能反解出位置，但那样等于把
    // 「矩阵里恰好有什么」当契约；在写入的地方顺手记一份，读的地方就不必猜。
    const glm::vec3& getPosition() const { return position; }

private:
    glm::vec3 position{ 0.0f };

    glm::mat4 projectionMatrix{1.f};
    glm::mat4 viewMatrix{1.f};
};