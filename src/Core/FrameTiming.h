#pragma once

// ===========================================================================
// TD#32：帧时间只有一条来源
//
// 之前三处各自算：统计注册表的 `frame.fps` / `frame.cpuMs`（渲染线程每帧写一次）、
// 编辑器状态栏（ImGui 的 `io.Framerate`，自己再除一次）、统计面板（读注册表的
// 上一帧值）。同一帧能读出「60.0 FPS」和「751 FPS」两个数，验收时没法判断谁对。
//
// 现在统一到注册表的 EMA（alpha = 1/8）：面板、状态栏、自检都调 current()。
// 注册表被关掉（r.stats.registry=false）时 valid 为假，调用方各自回退到 ImGui 的
// 帧率 —— 「关闭统计」这个语义保持原样，但只要有数，数就只有一份。
// ===========================================================================

#include <string>

namespace tiny::frametiming
{
struct Sample
{
    double fps = 0.0;
    double ms = 0.0;
    bool valid = false;   // false = 注册表还没写过帧时间（首帧）或被关掉了
};

// 注册表里 `frame.fps` / `frame.cpuMs` 的跨帧 EMA。
Sample current();

// 两条一致性判据：两个条目都在、且 |1000/fps - ms| <= 0.2。
bool selfTest(std::string& report);
}
