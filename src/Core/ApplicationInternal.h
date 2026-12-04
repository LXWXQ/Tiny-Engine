#pragma once

#include <cstdint>

namespace tiny::appdetail
{
// 视口尺寸要连续这么多帧不变才真正重建纹理（防抖窗口）。
// 2 帧 33ms：用户松手后几乎立刻生效，但足以吸收拖拽期间的抖动。
constexpr uint64_t kViewportSettleFrames = 2;
} // namespace tiny::appdetail
