#pragma once

// ===========================================================================
// B10（决策 186）：材质实例
//
// 共享材质是 MaterialSystem 按路径缓存的那一份，同材质的实体都指向它。
// 「改其中一个不影响其它」靠 copy-on-write：第一次显式编辑时克隆一份、
// 分配自己的描述符槽位，实体改指向克隆，共享材质原封不动。
// ===========================================================================

#include "Scene/Components.h"

#include <entt/entt.hpp>

#include <memory>

class MaterialSystem;
class DescriptorManager;

namespace scene
{

// 克隆一份材质（只复制因子；贴图指针共享）。不碰 Vulkan，可在自检里单独用。
std::shared_ptr<Material> cloneMaterial(const std::shared_ptr<Material>& base);

// 确保实体的材质是可独立修改的实例；已有实例时原样返回。
// 返回实例引用，同时把 MaterialComponent::materialSetIndex 同步成实例槽位。
Material& ensureMaterialInstance(entt::registry& registry, entt::entity entity,
                                 MaterialSystem& materialSystem, DescriptorManager& descriptors);

// 自检（`--selftest` 的一个子项）：克隆后改实例，共享材质必须不变，两者身份必须不同。
bool materialInstanceSelfTest();

} // namespace scene
