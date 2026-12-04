#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace tiny::stats
{
// ===========================================================================
// P8-2 第一步：统计注册表
//
// 之前每加一个数字要动三处：结构体（RenderTelemetry / FrameStats）、HUD 面板、
// 自检。这里让「名字」成为唯一身份：任何模块一行 observe()/accumulate() 就
// 产生一个条目，HUD 与控制台导出自动跟出来。
//
// 关闭时零开销：enabled() 为假时 observe/accumulate 只有一次布尔判断。
// 默认开启 —— HUD 自己的开关是 r.ui.statPanel，命令行导出是 --stats-registry。
// ===========================================================================
enum class Kind : uint32_t
{
    Timer = 0,    // 每帧覆盖，单位通常是 ms（GPU pass 计时）
    Counter = 1,  // 每帧累加（draw call、屏障条数）
    Gauge = 2,    // 每帧覆盖（帧时间、FPS）
};

const char* kindName(Kind kind);

struct Entry
{
    std::string name;
    std::string group;
    std::string unit;
    Kind kind = Kind::Counter;
    double value = 0.0;    // 上一帧（HUD 读它 —— 本帧的数字在面板构建时还没算出来）
    double pending = 0.0;  // 本帧正在累加的量
    double average = 0.0;  // 跨帧 EMA（alpha = 1/8）
    double peak = 0.0;     // 自 reset() 起最大
    double total = 0.0;
    uint64_t frames = 0;
    bool seenThisFrame = false;
};

class Registry
{
public:
    static Registry& instance();

    bool enabled() const { return enabledFlag; }
    void setEnabled(bool value) { enabledFlag = value; }

    // 热路径入口：首次调用登记条目，之后只做加法。
    void accumulate(const char* name, const char* group, const char* unit, double delta);
    // 每帧一次：Timer / Gauge 覆盖写；Counter 用它写入「已经聚合好的绝对值」。
    // kind 必须显式给 —— 名字推断不出来，而 HUD 的分组与说明都靠它。
    void observe(const char* name, const char* group, const char* unit, double value, Kind kind);

    void beginFrame();
    void endFrame();

    const std::vector<Entry>& entries() const { return items; }
    const Entry* find(const std::string& name) const;
    void reset();

    // 不碰 Vulkan：验登记 / 累加 / 覆盖 / 帧边界 / EMA / 峰值 / 关闭语义。
    bool selfTest(std::string& report);

private:
    Entry& fetch(const char* name, const char* group, const char* unit, Kind kind);

    std::vector<Entry> items;
    bool enabledFlag = true;
};
}
