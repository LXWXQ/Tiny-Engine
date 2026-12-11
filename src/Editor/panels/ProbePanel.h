#pragma once

#include "Editor/EditorPanel.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorState.h"
#include "Scene/Scene.h"
#include "Scene/FeatureComponents.h"

#include <entt/entt.hpp>
#include <imgui.h>

#include <optional>

namespace editor
{

// ===========================================================================
// B18 阶段 1：反射探头面板
//
// 只做「放置 + 参数」：探头组件是纯标记（位置/半径/强度），实体不参与绘制。
// 捕获（阶段 2：把探头周围烘成立方体贴图入库）与光照混合（阶段 3：按 radius
// 做距离权重）还没接，所以现在改参数不会改变画面 —— 面板顶部会明说，
// 免得被当成"参数没生效"。
//
// 写操作全部走 CommandStack：一次拖拽 = 一条 SetComponentRecordCommand，
// 放置 = 一条 CreateComponentEntityCommand（可撤销）。
// ===========================================================================
class ProbePanel : public EditorPanel
{
public:
    // 默认隐藏：新面板不抢既有布局，从「视图」菜单里打开。
    ProbePanel() { visible = false; }

    const char* name() const override { return "Reflection Probes"; }
    void draw(EditorState& state) override;

private:
    void placeProbe(EditorState& state);
    void trackGesture(EditorState& state, entt::entity entity);
    void commitGesture(EditorState& state);

    entt::entity gestureEntity = entt::null;
    std::optional<scene::ComponentRecord> gestureBefore;
};

} // namespace editor