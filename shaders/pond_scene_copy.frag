#version 450

// F6-09 / 决策 253：池塘通道专用的 HDR 场景副本（半分辨率）。
// 在 "Ponds" 通道之前把 hdrScene 拷一份，供 pond.frag 采样：
//   * 折射：按折射方向偏移采样湖底（半分辨率足够，水本身就会扭曲细节）；
//   * 屏幕空间反射：射线命中后取该像素的场景颜色（岸、树、山）。
// 不能直接读 hdrScene 自身：Ponds 通道正在向 hdrScene 混合写入。
layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D sceneColor;

void main()
{
    outColor = vec4(textureLod(sceneColor, inUV, 0.0).rgb, 1.0);
}
