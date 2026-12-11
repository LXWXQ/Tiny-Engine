#include "RHI/StatHistory.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace tiny::stats
{
History& History::instance()
{
    static History history;
    return history;
}

void History::reset()
{
    items.clear();
}

History::Series& History::fetch(const char* pass)
{
    const std::string name = (pass != nullptr && *pass != '\0') ? pass : "?";
    for (Series& series : items)
    {
        if (series.name == name)
            return series;
    }
    items.emplace_back();
    items.back().name = name;
    return items.back();
}

void History::push(Series& series, double milliseconds, uint64_t frame)
{
    // 窗口满了就先从总和里扣掉即将被覆盖的最旧点 —— 平均值因此是 O(1) 的。
    if (series.count == static_cast<int>(kCapacity))
        series.sum -= static_cast<double>(series.values[series.head]);
    else
        ++series.count;

    series.values[series.head] = static_cast<float>(milliseconds);
    series.frames[series.head] = frame;
    series.head = (series.head + 1) % kCapacity;

    series.sum += milliseconds;
    series.last = milliseconds;
    series.lastFrame = frame;
    series.average = static_cast<double>(series.count) > 0.0 ? series.sum / static_cast<double>(series.count) : 0.0;
    series.peak = std::max(series.peak, milliseconds);
}

void History::record(const char* pass, double milliseconds, uint64_t frame)
{
    if (!std::isfinite(milliseconds) || milliseconds < 0.0)
        return;
    push(fetch(pass), milliseconds, frame);
}

void History::samplesOf(const Series& series, std::vector<float>& out) const
{
    out.clear();
    if (series.count <= 0)
        return;

    const size_t start = (series.head + kCapacity - static_cast<size_t>(series.count)) % kCapacity;
    out.reserve(static_cast<size_t>(series.count));
    for (int i = 0; i < series.count; ++i)
        out.push_back(series.values[(start + static_cast<size_t>(i)) % kCapacity]);
}
}
namespace tiny::stats
{
bool History::writeCsv(const std::string& path) const
{
    struct Row
    {
        uint64_t frame = 0;
        const std::string* pass = nullptr;
        float ms = 0.0f;
    };

    std::vector<Row> rows;
    for (const Series& series : items)
    {
        if (series.count <= 0)
            continue;
        const size_t start = (series.head + kCapacity - static_cast<size_t>(series.count)) % kCapacity;
        for (int i = 0; i < series.count; ++i)
        {
            const size_t index = (start + static_cast<size_t>(i)) % kCapacity;
            rows.push_back({ series.frames[index], &series.name, series.values[index] });
        }
    }

    if (rows.empty())
        return false;

    // 按帧号数值排序（不是字典序）：导出的行序与 GpuTimer 的 CSV 一致，方便直接对拍。
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b)
    {
        if (a.frame != b.frame)
            return a.frame < b.frame;
        return *a.pass < *b.pass;
    });

    const std::filesystem::path target(path);
    if (target.has_parent_path())
    {
        std::error_code ignored;
        std::filesystem::create_directories(target.parent_path(), ignored);
    }

    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open())
        return false;

    out << "frame,pass,gpu_ms\n";
    for (const Row& row : rows)
    {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.6f", static_cast<double>(row.ms));
        out << row.frame << "," << *row.pass << "," << buffer << "\n";
    }
    return true;
}

bool History::selfTest(std::string& report)
{
    std::ostringstream log;
    log << "[stats-history] B7 环形缓冲自检\n";
    log << "  240 帧回绕 / 窗口均值 / 峰值 / 拒绝非法值 / CSV 往返\n";

    int checks = 0;
    int failures = 0;
    const auto check = [&](bool ok, const char* what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            log << "  FAIL " << what << "\n";
        }
    };

    History& history = History::instance();
    history.reset();

    // 300 帧、两个 Pass：验证回绕后仍保留最近 240 帧、且展开顺序是旧 → 新。
    for (uint64_t frame = 1; frame <= 300; ++frame)
    {
        history.record("GBuffer", static_cast<double>(frame), frame);
        history.record("Present", static_cast<double>(frame) * 2.0, frame);
    }

    check(history.series().size() == 2, "series count == 2");

    const Series* gbuffer = nullptr;
    const Series* present = nullptr;
    for (const Series& series : history.series())
    {
        if (series.name == "GBuffer")
            gbuffer = &series;
        if (series.name == "Present")
            present = &series;
    }
    check(gbuffer != nullptr && present != nullptr, "series names");

    std::vector<float> values;
    if (gbuffer != nullptr)
    {
        check(gbuffer->count == 240, "capacity clamp 240");
        check(gbuffer->lastFrame == 300, "last frame == 300");
        history.samplesOf(*gbuffer, values);
        check(values.size() == 240, "samplesOf size 240");
        check(!values.empty() && values.front() == 61.0f, "oldest retained == 61");
        check(!values.empty() && values.back() == 300.0f, "newest == 300");
        check(std::abs(gbuffer->peak - 300.0) < 1e-6, "peak == 300");
        check(std::abs(gbuffer->average - (61.0 + 300.0) * 0.5) < 1e-6, "window average");
        check(std::abs(gbuffer->last - 300.0) < 1e-6, "last sample == 300");
    }
    if (present != nullptr)
    {
        check(std::abs(present->last - 600.0) < 1e-6, "second series independent");
        check(std::abs(present->average - (61.0 + 300.0)) < 1e-6, "second series average");
    }

    // 负值 / NaN 不登记（GpuTimer 在设备不支持时间戳时会给出 0，但绝不该给负值）。
    const size_t before = history.series().size();
    history.record("Bogus", -1.0, 301);
    history.record("Bogus", std::nan(""), 302);
    check(history.series().size() == before, "rejects negative / NaN");

    // CSV 写 cwd/.tmp：%TEMP% 在本机对 ofstream 是 EACCES（troubleshooting §4.17）。
    const std::filesystem::path csv = std::filesystem::current_path() / ".tmp" / "stathistory-selftest.csv";
    const bool written = history.writeCsv(csv.string());
    check(written, "writeCsv");

    uint64_t rows = 0;
    bool headerOk = false;
    if (written)
    {
        std::ifstream in(csv);
        std::string line;
        if (std::getline(in, line))
            headerOk = (line == "frame,pass,gpu_ms");
        while (std::getline(in, line))
            ++rows;
    }
    check(headerOk, "csv header");
    check(rows == 480, "csv rows == 480");
    std::error_code ignored;
    std::filesystem::remove(csv, ignored);

    // reset() 之后必须彻底空掉（面板靠这个判断「还没采到」）。
    history.reset();
    check(history.series().empty(), "reset clears");

    log << "  " << checks << " checks, " << failures << " failures -> "
        << (failures == 0 ? "PASS" : "FAIL") << "\n";
    report = log.str();
    return failures == 0;
}
}