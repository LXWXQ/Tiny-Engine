#pragma once

#include <cstddef>
#include <string>

namespace tiny::cvar
{
class Registry;
}

// P8-1 第二步（决策 145）：旧命令行开关的别名表。
//
// 动机：CVar 注册表（决策 129/130）把「名字 / 类型 / 默认值 / 范围」收成一张表，
// 但历史上撒在 `main.cpp` if/else-if 长链里的 `--no-xxx` 仍在各自解析、各自经
// 「Requested 字段 + 注入块」转发到设置里。那条转发链已经在决策 144 出过一次事故
// （`--no-merged-buffers` 被 `--scene` 的场景重建覆盖）；而且 `main.cpp` 的那条链
// 已经顶到 MSVC 的 C1061 块嵌套上限。
//
// 这里的做法与决策 130 对 meshlet 七个开关的做法一致：**旧参数只是往注册表写值**。
// 一个开关只剩一行表项，解析、校验、报错全部复用 `Registry::set()`；生效点仍然只有
// `applyEngineCVars()` / 使用点读注册表这一处，不再有第二份「名字 -> 生效点」映射。
namespace tiny::legacy
{

struct Alias
{
    const char* flag;   // 形如 "--no-merged-buffers"
    const char* cvar;   // 目标 CVar（必须已在 Registry 里注册为 Bool）
    const char* value;  // "true" / "false"
    const char* note;   // 一句话说明，用于 --list-legacy-flags 与自检报告
};

// 表项按 flag 字典序排列（便于人读；`selfTest` 会核对唯一性）。
const Alias* aliases();
std::size_t aliasCount();

// 命中返回 true（匹配后已把值写进注册表）；未命中返回 false 且不写注册表。
// 坏值（未知 CVar / 类型不符）返回 true 且 error 非空 —— 调用方必须当场失败，
// 不能像决策 129 之前那样把错误串丢掉静默退回缺省值。
bool apply(const std::string& flag, cvar::Registry& registry, bool& matched, std::string& error);

// 纯逻辑自检：flag 以 "--" 开头、唯一；目标 CVar 存在且是 Bool；value 可解析；
// 未知名不命中；命中后注册表里的值确实变成表项声明的值（用一份临时注册表，不动全局）。
bool selfTest(std::string& report);

} // namespace tiny::legacy
