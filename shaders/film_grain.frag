#version 450

// P8-3 第二步的验收特性：胶片颗粒（决策 148）。
//
// 输入是上一步的 HDR 颜色，输出同格式 HDR —— 后续 Present 仍走原来的 tonemap。
// 颗粒强度随亮度衰减（暗部更明显），帧号驱动噪声相位，所以静止画面也会逐帧变化。

layout(set = 0, binding = 0) uniform sampler2D inColor;

layout(push_constant) uniform GrainPush
{
    float strength;
    float frame;
    vec2 resolution;
} pc;

layout(location = 0) out vec4 outColor;

float hash12(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main()
{
    const vec2 uv = gl_FragCoord.xy / pc.resolution;
    vec3 color = texture(inColor, uv).rgb;

    const float noise = hash12(gl_FragCoord.xy + vec2(pc.frame * 37.0, pc.frame * 17.0)) - 0.5;
    const float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    const float amount = pc.strength * mix(1.0, 0.35, clamp(luma, 0.0, 1.0));

    color += noise * amount;
    outColor = vec4(max(color, vec3(0.0)), 1.0);
}
