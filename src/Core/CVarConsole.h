#pragma once

#include <string>
#include <vector>

namespace tiny::cvar
{

// 决策 151：控制台命令源 + ini 持久化。
//
// 为什么单独一个文件：注册表（决策 129）只负责「名字 / 类型 / 范围 / 取值」，
// 命令解析与文件读写另有生命周期 —— 命令行、编辑器控制台、脚本文件三处共用同一份命令集，
// 但谁都不该为此持有 UI 或 Vulkan。这里全是纯逻辑，所以 --cvar-console-selftest 能自检。
struct ConsoleResult
{
    bool success = false;
    std::string output;   // 多行；行间用 '\n' 分隔（编辑器控制台逐行进日志）
};

class Console
{
public:
    static Console& instance();

    // 一条命令：set / get / list / reset / save / load / exec / help
    ConsoleResult execute(const std::string& line);
    // 脚本：每行一条命令，# 与空行跳过；某行失败后继续执行，但整体判失败
    ConsoleResult executeScript(const std::string& path);

    // ini 持久化。save 只写「与注册默认值不同」的项，除非 includeDefaults
    bool saveIni(const std::string& path, bool includeDefaults, std::string& error) const;
    bool loadIni(const std::string& path, std::string& report);

    // 编辑器控制台用：上/下方向键回看历史
    void pushHistory(const std::string& line);
    const std::vector<std::string>& history() const { return history_; }

    static std::string defaultIniPath();
    // 纯逻辑自检。注意：它会先 clear() 全局注册表，只能在早退路径（不继续跑引擎）里调用。
    static bool selfTest(std::string& report);

private:
    std::vector<std::string> history_;
};

} // namespace tiny::cvar
