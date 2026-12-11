#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tiny::stats
{
// ===========================================================================
// B7：GPU Pass 时间曲线（环形缓冲 240 帧）
//
// 数据来源只有一个 —— GpuTimer 的样本回调（Application.cpp 里那条 sampleSink）：
// 每收回一个 pass 的计时，就把 (pass 名, 毫秒, 帧号) 记进来。面板与 CSV 导出
// 读的是同一份历史，所以「屏幕上看到的」和「导出文件里的」不可能对不上。
//
// 为什么不塞进 Registry：Registry 每条只有「上一帧 / EMA / 峰值」，而曲线要的是
// **按帧的序列**；把 240 个点塞进 Entry 会让每帧复制的成本从几个 double 变成 1 KB 以上，
// 而 HUD 每秒只读四次。
//
// 容量固定 240（任务书 B7 的数据通路）：240 帧 @60fps 正好 4 秒窗口。
// 没开 --gpu-timing 时一个样本也不会有，series() 为空 —— 面板会显式说明「没开计时」。
// ===========================================================================
class History
{
public:
    static constexpr size_t kCapacity = 240;

    static History& instance();

    void reset();
    void record(const char* pass, double milliseconds, uint64_t frame);

    struct Series
    {
        std::string name;                        // pass 名（不含 gpu. 前缀）
        int count = 0;                           // 0..kCapacity
        size_t head = 0;                         // 下一个写入位置
        double sum = 0.0;                        // 窗口内总和（O(1) 增删）
        std::array<float, kCapacity> values{};
        std::array<uint64_t, kCapacity> frames{};
        double last = 0.0;
        double average = 0.0;                    // 窗口内均值
        double peak = 0.0;                       // 自 reset() 起
        uint64_t lastFrame = 0;
    };

    const std::vector<Series>& series() const { return items; }

    // 旧 → 新展开（长度 = series.count）。PlotLines 要连续数组，环形不能直接喂。
    void samplesOf(const Series& series, std::vector<float>& out) const;

    // frame,pass,gpu_ms —— 与 GpuTimer::writeCsv 同格式，可直接对拍。
    bool writeCsv(const std::string& path) const;

    // 纯逻辑自检：环形回绕 / 窗口均值 / 峰值 / 帧号 / CSV 往返。
    bool selfTest(std::string& report);

private:
    Series& fetch(const char* pass);
    void push(Series& series, double milliseconds, uint64_t frame);

    std::vector<Series> items;
};
}