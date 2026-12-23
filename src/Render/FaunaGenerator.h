#pragma once

// ===========================================================================
// 生灵（Fauna）：程序化低模网格。
//
// 四类生灵共用一张顶点/索引缓冲，每类一个 (firstIndex, indexCount) 区间：
//   0 鱼    —— 椭圆截面纺锤体 + 尾鳍/背鳍/胸鳍，头朝 +Z，体长 1（实例缩放定实际尺寸）
//   1 飞鸟  —— 躯干 + 头 + 喙 + 两片翼 + 尾羽，头朝 +Z，翼展 ~1.3
//   2 野兔  —— 躯干 + 头 + 耳 + 尾 + 四肢，头朝 +Z，脚底在 y=0
//   3 鹿    —— 躯干 + 颈 + 头 + 耳 + 角 + 四肢 + 尾，头朝 +Z，脚底在 y=0
//
// 顶点颜色直接带最终配色（背深腹浅等），实例色只做整体色调/明暗微调。
// 顶点动画（摆尾 / 拍翅 / 跳跃 / 点头）在 shaders/fauna.vert 里按实例的
// (模式, 相位) 直接算出，不占实例数据。
// ===========================================================================

#include "Scene/Model.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fauna
{

inline constexpr uint32_t kKindCount = 4;
inline constexpr uint32_t kKindFish = 0;
inline constexpr uint32_t kKindBird = 1;
inline constexpr uint32_t kKindRabbit = 2;
inline constexpr uint32_t kKindDeer = 3;

struct MeshRange
{
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
};

struct Meshes
{
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    MeshRange ranges[kKindCount]{};
};

// 生成全部四类生灵的网格（确定性，无外部资源）。
bool buildMeshes(Meshes& out, std::string* error = nullptr);

} // namespace fauna