#pragma once

// ===========================================================================
// A4（决策 185）：后处理体积的求值
//
// 盒内按软边权重把三项乘到本帧设置上：bloom 强度、曝光、雾密度。
// 求值在 CPU 上做（每帧一次），因为这三项本来就是「每帧一个标量」，
// 走 GPU 只会多一次 UBO + 三个着色器分支，读数反而更难核对。
//
// 容量 8：同时生效的体积上限，超出的忽略（顺序取注册表遍历顺序）。
// ===========================================================================

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace render
{

inline constexpr uint32_t kMaxPostProcessVolumes = 8;

// 一个盒体的求值参数。worldToLocal 已含实体 WorldTransform 与组件局部矩阵，
// 所以权重计算只需把相机点变换进盒体局部空间。
struct PostProcessVolumeParams
{
    glm::mat4 worldToLocal{ 1.0f };
    glm::vec3 halfExtents{ 8.0f, 4.0f, 8.0f };
    float blendRadius = 0.5f;   // 软边宽度（米），0 视为硬边
    float bloomScale = 1.0f;
    float exposureScale = 1.0f;
    float fogScale = 1.0f;
};

struct PostProcessVolumeBlend
{
    uint32_t activeCount = 0;   // 权重 > 0 的体积数
    float weight = 0.0f;        // 总覆盖权重（0..1）
    float bloomScale = 1.0f;
    float exposureScale = 1.0f;
    float fogScale = 1.0f;
};

// 单个体积在 worldPoint 处的权重：逐轴线性软边，三轴相乘。
// 盒外任一项为 0 → 权重 0；完全在盒内（距边 >= blendRadius）→ 1。
float volumeWeight(const PostProcessVolumeParams& volume, const glm::vec3& worldPoint);

// 多个体积的混合：先按权重做加权平均，再按总权重从「不变（1.0）」线性过渡过去。
// 于是 weight=0 完全不变、weight=1 完全生效、中间线性 —— 这是 A4 验收判据要的单调性。
PostProcessVolumeBlend blendVolumes(const std::vector<PostProcessVolumeParams>& volumes,
                                    const glm::vec3& worldPoint);

} // namespace render
