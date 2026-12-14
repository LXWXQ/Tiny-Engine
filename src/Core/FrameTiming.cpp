#include "Core/FrameTiming.h"

#include "RHI/StatRegistry.h"

#include <cmath>
#include <string>

namespace tiny::frametiming
{
namespace
{
    constexpr const char* kMsName = "frame.cpuMs";

    // 读 EMA 而不是 value：value 只是「上一帧」，抖动大；面板和状态栏都要稳定可读。
    bool readAverage(const char* name, double& out)
    {
        const stats::Entry* entry = stats::Registry::instance().find(name);
        if (entry == nullptr || entry->frames == 0)
            return false;
        out = entry->average;
        return std::isfinite(out) && out > 0.0;
    }
}

Sample current()
{
    Sample sample;

    // 以「帧耗时」为唯一事实，FPS 由它除出来。分别对 fps 和 ms 取 EMA 是不自洽的：
    // EMA(1/x) != 1/EMA(x)，无帧率上限跑（headless）时两者能差 2.4 ms。
    double ms = 0.0;
    if (!readAverage(kMsName, ms))
        return sample;

    sample.ms = ms;
    sample.fps = 1000.0 / ms;
    sample.valid = true;
    return sample;
}

bool selfTest(std::string& report)
{
    const Sample sample = current();
    if (!sample.valid)
    {
        report = "frame timing 还没有样本（registry frame.fps / frame.cpuMs 为空）";
        return false;
    }

    const double derivedMs = 1000.0 / sample.fps;
    const double delta = std::fabs(derivedMs - sample.ms);
    report = "fps=" + std::to_string(sample.fps) + " ms=" + std::to_string(sample.ms) +
        " |1000/fps-ms|=" + std::to_string(delta);
    return delta <= 0.2;
}
}
