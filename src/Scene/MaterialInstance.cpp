#include "Scene/MaterialInstance.h"

#include "Core/DescriptorManager.h"
#include "Core/MaterialSystem.h"

#include <atomic>
#include <cstdio>

namespace scene
{

namespace
{
std::atomic<uint32_t> gInstanceCounter{ 0 };
}

std::shared_ptr<Material> cloneMaterial(const std::shared_ptr<Material>& base)
{
    if (!base)
    {
        return nullptr;
    }
    auto instance = std::make_shared<Material>(*base);
    instance->name = base->name + "#inst" + std::to_string(++gInstanceCounter);
    // 槽位由 buildMaterialDescriptor 重新分配；先置无效，避免误用共享材质的槽位。
    instance->descriptorSetIndex = kInvalidMaterialSlot;
    return instance;
}

Material& ensureMaterialInstance(entt::registry& registry, entt::entity entity,
                                 MaterialSystem& materialSystem, DescriptorManager& descriptors)
{
    auto& component = registry.get<MaterialComponent>(entity);
    if (!component.material)
    {
        static Material fallback;
        return fallback;
    }
    if (!component.instanceOverride)
    {
        auto instance = cloneMaterial(component.material);
        // 贴图指针共享，只有因子是副本；描述符集必须给实例单独一份。
        materialSystem.buildMaterialDescriptor(instance, descriptors);
        component.instanceOverride = instance;
        component.materialSetIndex = instance->descriptorSetIndex;
    }
    return *component.instanceOverride;
}

bool materialInstanceSelfTest()
{
    auto shared = std::make_shared<Material>();
    shared->name = "selftest-shared";
    shared->baseColorFactor = glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
    shared->roughnessFactor = 0.4f;
    shared->descriptorSetIndex = kInvalidMaterialSlot;

    auto instance = cloneMaterial(shared);
    bool ok = instance != nullptr && instance.get() != shared.get();
    ok = ok && instance->name.rfind("selftest-shared#inst", 0) == 0;
    ok = ok && instance->descriptorSetIndex == kInvalidMaterialSlot;

    // 改实例：共享材质必须一点不动（这正是"改一个不影响另一个"的机制）。
    instance->baseColorFactor = glm::vec4(0.9f, 0.1f, 0.1f, 1.0f);
    instance->roughnessFactor = 0.9f;
    ok = ok && shared->baseColorFactor == glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
    ok = ok && shared->roughnessFactor == 0.4f;
    ok = ok && instance->baseColorFactor != shared->baseColorFactor;

    // 同一份共享材质克隆两次必须互不影响。
    auto another = cloneMaterial(shared);
    ok = ok && another.get() != instance.get();
    ok = ok && another->baseColorFactor == shared->baseColorFactor;

    std::printf("[MaterialInstance] selftest | shared=%p instance=%p another=%p isolation=%s\n",
                static_cast<const void*>(shared.get()), static_cast<const void*>(instance.get()),
                static_cast<const void*>(another.get()), ok ? "ok" : "FAIL");
    return ok;
}

} // namespace scene
