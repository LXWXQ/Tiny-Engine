#version 450

// F6-08 岩石顶点着色器：把单位岩石网格按实例的半径 / 拉伸 / 朝向放到地形上。
// 绑定 1 为实例缓冲（rock::Instance，48 字节，三组 vec4）。
layout(location = 0) in vec3 inPosition;   // 单位岩石顶点（底部烘焙在 y = -0.42）
layout(location = 1) in vec3 inColor;      // 烘焙的竖向 AO
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec2 inUv;
layout(location = 4) in vec4 inPositionScale;  // xyz = 落地点（地面高度），w = 半径
layout(location = 5) in vec4 inRotationTint;   // x = 绕 Y 朝向，yzw = 三轴拉伸
layout(location = 6) in vec4 inColorTint;      // rgb = 明暗/冷暖偏移

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragAO;
layout(location = 3) out vec3 fragTint;

void main()
{
    const float yaw = inRotationTint.x;
    const float c = cos(yaw);
    const float s = sin(yaw);
    const vec3 stretch = inRotationTint.yzw;
    const float scale = inPositionScale.w;

    vec3 local = inPosition * scale * stretch;
    local = vec3(local.x * c + local.z * s, local.y, -local.x * s + local.z * c);
    const vec3 world = inPositionScale.xyz + local;

    // 非均匀缩放下的法线：先按 1/stretch 变回物体空间，再绕 Y 旋转。
    vec3 n = inNormal / max(stretch, vec3(0.05));
    n = vec3(n.x * c + n.z * s, n.y, -n.x * s + n.z * c);

    fragWorldPos = world;
    fragNormal = normalize(n);
    fragAO = inColor;
    fragTint = inColorTint.rgb;

    gl_Position = ubo.projectionView * vec4(world, 1.0);
}