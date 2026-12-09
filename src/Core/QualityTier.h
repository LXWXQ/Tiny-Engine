#pragma once
// A24（决策 184）：画质档的统一读数入口。
//
// 档位语义：
//   r.quality.post  主档（0 低 / 1 中 / 2 高），默认 2，行为与引入档位之前完全一致；
//   r.quality.<项>  单项覆盖，取值 -1 表示**继承主档**，0/1/2 显式指定。
//
// 之所以做成「主档 + 覆盖」而不是五个独立档：卡片要的是「三档统一开关」，
// 交互上必须有一个总开关；但调参时又需要单独压低某一项（例如只降云步数），
// 所以保留单项覆盖，默认 -1 让五项始终跟着主档走。
#include <algorithm>
#include <cstdint>
#include <string>
#include "CVar.h"

namespace tiny::quality
{
inline double raw(const char* name)
{
    return cvar::Registry::instance().getFloat(std::string(name));
}

// 0 低 / 1 中 / 2 高；单项为负时继承 r.quality.post。
inline uint32_t tier(const char* name)
{
    double value = raw(name);
    if (value < 0.0)
        value = raw("r.quality.post");
    return value < 0.5 ? 0u : (value < 1.5 ? 1u : 2u);
}

// 按档位缩一个「步数/采样数」类的整数：低 1/3、中 1/2、高原值（并保底 floor）。
inline uint32_t scaleCount(uint32_t base, const char* name, uint32_t floorValue)
{
    const uint32_t level = tier(name);
    const uint32_t scaled = level == 0 ? base / 3u : (level == 1 ? base / 2u : base);
    return std::max(scaled, floorValue);
}

// 按档位缩一个「层数」类的整数：低 2、中 3、高原值。
inline uint32_t scaleLevels(uint32_t base, const char* name)
{
    const uint32_t level = tier(name);
    const uint32_t capped = level == 0 ? 2u : (level == 1 ? 3u : base);
    return std::min(base, capped);
}
}   // namespace tiny::quality
