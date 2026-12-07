#pragma once

#include "Editor/EditorPanel.h"

namespace editor
{

// B2：光照面板。
//
// 和 Inspector 的区别：Inspector 是「选中某个对象 -> 看它的组件」，光照面板是
// 「以光为单位看整个场景」——一次列出所有带 LightComponent 的实体，方便调一屏
// 灯的颜色/强度配比（UE 里对应 Light Mixer / Light Group 的最简形态）。
class LightingPanel : public EditorPanel
{
public:
    // 默认隐藏：M1 新面板不抢既有布局，从 View 菜单里打开。
    LightingPanel() { visible = false; }

    const char* name() const override { return "Lighting"; }
    void draw(EditorState& state) override;
};

} // namespace editor
