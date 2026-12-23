#pragma once

// ===========================================================================
// 生灵高精度资产（由 tools/blender/build_fauna.py 在 Blender 5.1 中离线生成）
//
//   Resources/Fauna/fauna.bin（"FNB1"）：
//     头部 73 个字（uint32）：
//       [0]      魔数 "FNB1"
//       [1..4]   version=1, kindCount=4, clipsPerKind=4, headerWords=73
//       [5..8]   每种顶点数（fish, bird, rabbit, deer）
//       [9..24]  每段动画首字（相对 word 流起点，+ headerWords = 文件内绝对字）
//       [25..40] 每段动画帧数
//       [41..56] 每段动画时长（float）
//       [57..72] 每种包围盒（center.xyz, maxHalf），量化帧用它反解位置
//     字流：
//       每种：[indexCount, vertexData(vc*11 float: pos3 color3 normal3 uv2), indices(indexCount u32)]
//       随后 16 段动画帧词：每顶点每帧 3 个 uint32（snorm16 对：px|py, pz|nx, ny|nz）
//
//   * 顶点色在文件里是 sRGB，加载时转线性；
//   * words 整段上传为 storage buffer（set 1 binding 0），顶点着色器直接查表蒙皮；
//   * 采样器/文件缺失时 FaunaPass 回退到 FaunaGenerator 的程序化旧网格（fauna.vert 保留旧路径）。
// ===========================================================================

#include "Scene/Model.h"

#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace fauna
{

inline constexpr int kAssetKindCount = 4;
inline constexpr int kAssetClipsPerKind = 4;
inline constexpr int kAssetHeaderWords = 73;

struct AssetClip
{
    uint32_t firstWord = 0;   // SSBO 内的绝对字下标
    uint32_t frameCount = 0;
    float duration = 0.0f;
};

struct AssetSpecies
{
    std::vector<Vertex> vertices;   // 颜色已转线性
    std::vector<uint32_t> indices;  // 种类内局部顶点下标
    AssetClip clips[kAssetClipsPerKind];
    glm::vec4 box{ 0.0f, 0.0f, 0.0f, 1.0f };  // center.xyz, maxHalf
    bool valid() const { return !vertices.empty() && !indices.empty(); }
};

struct AssetSet
{
    std::vector<uint32_t> words;  // 整个文件（含头部），直接作为 SSBO
    AssetSpecies species[kAssetKindCount];
    bool loaded = false;
};

bool loadAssetSet(const std::string& path, AssetSet& out, std::string* error);

} // namespace fauna
