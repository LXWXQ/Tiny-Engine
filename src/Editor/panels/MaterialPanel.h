#pragma once

#include "Editor/EditorPanel.h"

namespace editor
{

// B9：材质面板。
//
// 直接编辑 MaterialComponent 指向的 Material（PBR 五个标量 + 贴图槽位状态）。
// 与 Inspector 的组件视图互补：Inspector 只显示注册表暴露给序列化的字段，
// 材质是引擎内对象（不在组件注册表里），所以单独一个面板最省事。
class MaterialPanel : public EditorPanel
{
public:
    // 默认隐藏：M1 新面板不抢既有布局，从 View 菜单里打开。
    MaterialPanel() { visible = false; }

    const char* name() const override { return "Material"; }
    void draw(EditorState& state) override;
};

} // namespace editor
