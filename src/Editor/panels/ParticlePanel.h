#pragma once

#include "Editor/panels/EffectPanelBase.h"
#include "Scene/FeatureComponents.h"

#include <optional>
#include <string>

namespace editor
{

// B15：粒子曲线面板。
//
// 三件事：
//   1. 渐变 —— 4 个停靠点（时间 + 颜色），画一条实时预览带；
//   2. 尺寸曲线 —— 4 个系数（t = 0, 1/3, 2/3, 1），画一条折线；
//   3. 预设 —— 复用 B21 的组件预设库（config/presets/components），整套曲线存/取。
//
// 为什么「实时预览」不需要额外的离屏渲染：面板直接改的就是
// ParticleEmitterComponent 本体，ParticlePass 每帧读同一份数据，
// 视口里看到的就是改完的样子。撤销按「一次拖拽」为单位压栈。
class ParticlePanel : public EffectPanelBase
{
public:
    // 默认隐藏：新面板不抢既有布局，从「视图」菜单里打开。
    ParticlePanel()
        : EffectPanelBase("Particle")
    {
        visible = false;
    }

protected:
    void drawBody(EditorState& state) override;

private:
    void drawGradientBody(scene::ParticleEmitterComponent& emitter);
    void drawSizeCurveBody(scene::ParticleEmitterComponent& emitter);
    void drawPresets(EditorState& state, entt::entity entity);

    // 一次拖拽 = 一条撤销记录：按下时抓 before，松手时和 after 比对后压栈。
    std::optional<scene::ComponentRecord> gestureBefore;
    entt::entity gestureEntity = entt::null;
    bool gestureActive = false;

    char presetLabel[64] = "particle-ramp";
    int presetIndex = 0;
    std::string lastError;
};

} // namespace editor