#pragma once

#include "Scene/ComponentTypes.h"

#include <string>
#include <vector>

class Scene;

// ===========================================================================
// A2：四套光照预设 + B3：A/B 对比用的场景组件快照
//
// 设计取舍：预设不改实体，只往「场景单例组件」（scene.environment / scene.sun /
// scene.shadows / scene.fog / scene.clouds）里写属性值。这就是 UE 的
// "Lighting Scenarios" 的最小版本：切预设 = 切一组后处理/光照参数，
// 布局和资产完全不动，所以可以随时来回切、可以 A/B 对拍、可以被撤销记录。
//
// 为什么放在全局命名空间：调用方（ApplicationRender / 编辑器面板）里有大量
// 名为 scene 的变量，scene::applyLightPreset 会被当成成员访问而编译失败。
// ===========================================================================
constexpr int kLightPresetCount = 4;

// 0=正午 1=黄金时刻 2=阴天 3=夜晚
const char* lightPresetLabel(int index);

// 把预设 index 写进场景；失败时 error 里带原因（组件未挂载 / 属性不存在）。
bool applyLightPreset(Scene& targetScene, int index, std::string& error);

// B3 的 A/B 快照：整批抓场景单例组件的当前值 / 整批写回。
bool captureSceneComponentSnapshot(Scene& targetScene,
                                   std::vector<scene::ComponentRecord>& out,
                                   std::string& error);
bool applySceneComponentSnapshot(Scene& targetScene,
                                 const std::vector<scene::ComponentRecord>& records,
                                 std::string& error);
