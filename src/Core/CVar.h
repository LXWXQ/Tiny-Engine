#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tiny::cvar
{

// 引擎级 CVar 注册表（决策 129）。
//
// 动机：以前「加一个可调项」要在五处改代码 —— main.cpp 的解析、Application 的
// Requested 字段、Application 的注入、CliCatalog 的说明、以及 PassMedian.ps1 的
// 开关；四项里漏一项就出现「命令行能开、脚本开不了」这类漂移（决策 127 的
// `--meshlet-cheap-frag` 就漏过脚本那一处）。这里把「名字 / 类型 / 默认值 / 范围 /
// 说明」收成一张表，命令行只留一个通用入口 `--set name=value`，编辑器控制台与
// 将来的 ini 持久化共用同一张表。
enum class Type
{
    Bool,
    Int,
    Float,
    String,
};

struct Entry
{
    std::string name;
    std::string help;
    Type type = Type::Bool;

    // 数值型取值范围（Bool / String 忽略）。
    double minValue = 0.0;
    double maxValue = 0.0;
    bool hasRange = false;

    // 当前值与注册时的默认值（resetAll 用）。
    bool boolValue = false;
    std::int64_t intValue = 0;
    double floatValue = 0.0;
    std::string stringValue;

    bool defaultBool = false;
    std::int64_t defaultInt = 0;
    double defaultFloat = 0.0;
    std::string defaultString;

    // 是否被 set() 显式赋过值（--set / --no-xxx / 控制台都算）。
    // 场景组件与 CVar 同时存在时，渲染侧用 get*Or() 决定谁优先：
    // 显式设置过的 CVar 压过组件，未设置过的 CVar 让位给组件（默认画面不变）。
    bool explicitlySet = false;
};

class Registry
{
public:
    static Registry& instance();

    // 注册（同名重复注册会覆盖，便于测试与热重载）。
    Entry& registerBool(const std::string& name, bool defaultValue, const std::string& help);
    Entry& registerInt(const std::string& name, std::int64_t defaultValue, std::int64_t minValue,
                       std::int64_t maxValue, const std::string& help);
    Entry& registerFloat(const std::string& name, double defaultValue, double minValue, double maxValue,
                         const std::string& help);
    Entry& registerString(const std::string& name, const std::string& defaultValue, const std::string& help);

    Entry* find(const std::string& name);
    const Entry* find(const std::string& name) const;

    // 按文本赋值：类型与范围都在这一个入口校验（命令行、控制台、测试共用）。
    bool set(const std::string& name, const std::string& text, std::string& error);
    // "name=value" 形式的便捷入口（--set 用）。
    bool setFromAssignment(const std::string& assignment, std::string& error);

    bool getBool(const std::string& name) const;
    std::int64_t getInt(const std::string& name) const;
    double getFloat(const std::string& name) const;
    std::string getString(const std::string& name) const;

    // 该 CVar 是否被 set() 显式赋过值（resetAll 会清掉）。
    bool isExplicitlySet(const std::string& name) const;

    // 显式设置过 → 返回 CVar 值；否则返回 fallback（场景组件 / EngineSettings 的值）。
    bool getBoolOr(const std::string& name, bool fallback) const;
    std::int64_t getIntOr(const std::string& name, std::int64_t fallback) const;
    double getFloatOr(const std::string& name, double fallback) const;

    const std::vector<Entry>& entries() const { return entries_; }

    // 按名字排序后的视图（打印 / 帮助用，不动内部顺序）。
    std::vector<const Entry*> sortedEntries() const;

    void resetAll();
    void clear();

    static const char* typeName(Type type);
    static bool parseBool(const std::string& text, bool& out);

    // 纯逻辑自检：注册 / 类型校验 / 范围拒绝 / 未知名字 / resetAll。
    static bool selfTest(std::string& report);

private:
    std::vector<Entry> entries_;
};

} // namespace tiny::cvar
