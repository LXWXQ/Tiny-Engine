#pragma once

#include <glm/glm.hpp>

#include <string>

// ===========================================================================
// A8：四套粒子预设（雨 / 雪 / 火星 / 烟）
//
// 为什么是"数据先行"：这四套的区别全在几个标量上（下落速度、横向摆幅、单片
// 直径、透明度、是否闪烁、是否往上升），没有一套独立的模拟。硬编码在
// ApplicationRender 里的话，加第五套（灰烬、孢子、雪暴）就得改渲染代码；
// 抽成预设后只加一个 json。
//
// 内置一份默认值，保证 config/ 不在（打包后、单元测试里）也有画面；启动时若
// config/presets/particles/<id>.json 存在，就用它覆盖同名字段。字段缺失即沿用
// 默认值，所以一个只写 3 个键的 json 也是合法的。
// ===========================================================================
struct ParticlePreset
{
    std::string id;
    std::string label;

    glm::vec4 color{ 1.0f };      // 预设自带色；雨的白色来自组件的 rainColor
    float size = 0.045f;          // 单片直径（米）
    float fallSpeed = 16.0f;      // 沿 -Y 的速度（米/秒）；负数 = 往上升
    float sway = 0.05f;           // 横向摆幅（米）
    float swaySpeed = 1.7f;       // 横向摆动频率（弧度/秒）
    float span = 18.0f;           // 出生范围高度（米），相机上下各一半
    float radiusMin = 4.0f;       // 环绕相机的圆柱内半径（米）
    float radiusMax = 14.0f;      // 外半径（米）
    float segmentStep = 0.11f;    // 拖尾：同一片粒子叠几个点、点间距（米）
    float alpha = 0.30f;          // 透明度上限（乘在组件色的 alpha 上）
    float flicker = 0.0f;         // 0~1：亮度闪烁深度（火星用）
    float spinSpeed = 0.06f;      // 绕相机旋转速度（弧度/秒）
    float windFactor = 0.12f;     // 风对横向位移的放大系数
    int segments = 3;             // 拖尾点数（1 = 不拖尾）
    int count = 1800;             // 满强度时的粒子数
};

constexpr int kParticlePresetCount = 4;

// 0=雨 1=雪 2=火星 3=烟
const char* particlePresetId(int index);
const ParticlePreset& particlePreset(int index);

// 天气组件只有"雨/雪"两种类型，这里给出对应的预设下标。
int particlePresetIndexForWeatherType(int weatherType);

// 读 config/presets/particles/*.json 覆盖内置值；缺文件不算错误（只是沿用默认）。
// 只在第一次调用时真的读盘，除非 force=true。
bool loadParticlePresets(std::string& error, bool force = false);