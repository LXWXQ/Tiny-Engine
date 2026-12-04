#version 450

// 决策 161（P7-2 第二步）：把可见度体积的一张轴对齐切片画成全屏图。
// 目的不是好看，而是证明「体积已经在 GPU 上、能按体素坐标采样」——
// 采样器照抄 distance_field_sky_occlusion.comp 的三线性写法，避免两条路径各算一套。

layout(location = 0) in vec2 inUV;

layout(set = 0, binding = 0) readonly buffer VisibilityVolume { float visibilityValues[]; };

layout(push_constant) uniform SlicePush
{
    vec4 originAndVoxelSize; // xyz 原点, w 体素边长
    vec4 params;             // x 分辨率, y 切片轴(0/1/2), z 切片位置[0,1], w 保留
} pc;

layout(location = 0) out vec4 outColor;

float at(ivec3 c, int resolution)
{
    return visibilityValues[(c.z * resolution + c.y) * resolution + c.x];
}

float sampleVolume(vec3 voxelSpace, int resolution)
{
    const vec3 clamped = clamp(voxelSpace, vec3(0.0), vec3(float(resolution) - 1.0));
    const ivec3 base = ivec3(floor(clamped));
    const ivec3 next = min(base + ivec3(1), ivec3(resolution - 1));
    const vec3 f = clamped - vec3(base);

    const float c000 = at(ivec3(base.x, base.y, base.z), resolution);
    const float c100 = at(ivec3(next.x, base.y, base.z), resolution);
    const float c010 = at(ivec3(base.x, next.y, base.z), resolution);
    const float c110 = at(ivec3(next.x, next.y, base.z), resolution);
    const float c001 = at(ivec3(base.x, base.y, next.z), resolution);
    const float c101 = at(ivec3(next.x, base.y, next.z), resolution);
    const float c011 = at(ivec3(base.x, next.y, next.z), resolution);
    const float c111 = at(ivec3(next.x, next.y, next.z), resolution);

    const float c00 = mix(c000, c100, f.x);
    const float c10 = mix(c010, c110, f.x);
    const float c01 = mix(c001, c101, f.x);
    const float c11 = mix(c011, c111, f.x);
    return mix(mix(c00, c10, f.y), mix(c01, c11, f.y), f.z);
}

void main()
{
    const int resolution = int(pc.params.x);
    const int axis = int(pc.params.y);
    const float slice = pc.params.z * float(resolution - 1);

    // fullscreen.vert 的 outUV 覆盖 [0,2]（它用 outUV * 2 - 1 当裁剪空间坐标），
    // 所以这里必须乘 0.5 才是 [0,1] —— 直接 clamp 会让大半屏采到同一个角体素。
    const vec2 uv = clamp(inUV * 0.5, 0.0, 1.0);
    const float u = uv.x * float(resolution - 1);
    const float v = uv.y * float(resolution - 1);

    vec3 voxelSpace;
    if (axis == 0)
        voxelSpace = vec3(slice, u, v);
    else if (axis == 1)
        voxelSpace = vec3(u, slice, v);
    else
        voxelSpace = vec3(u, v, slice);

    const float value = clamp(sampleVolume(voxelSpace, resolution), 0.0, 1.0);

    // 灰度映射 + 每 0.1 一条等值线：等值线让「有没有梯度」一眼可见。
    // 深蓝(0) → 白(1) 的亮度带；等值线只画在内部区间，画在 0/1 上会让整屏变成蓝色
    // （第一版就是这么错的：y 切片大半是 1.0，10 等分线全落到整格上）。
    vec3 color = mix(vec3(0.05, 0.08, 0.15), vec3(0.95, 0.98, 1.0), pow(value, 0.8));
    const float band = abs(fract(value * 10.0) - 0.5);
    if (value > 0.02 && value < 0.98 && band > 0.47)
        color = mix(color, vec3(1.0, 0.55, 0.10), 0.6);

    outColor = vec4(color, 1.0);
}
