#version 450

// F6-09 池塘水面顶点着色器：几何顶点烘焙在世界坐标（y = basin.level，含 kWaterLift），
// uv.x = 从中心到岸边的径向比例（0 = 中心，1 = 岸线），uv.y = 方位角比例。
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec2 inUv;

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(push_constant) uniform PondPush
{
    vec4 params;   // x = time(s), y = rippleStrength, z = fogStart, w = fogDensity
    vec4 pond;     // x = centerX, y = centerZ, z = radius, w = waterLevel
    vec4 shallow;  // rgb = 浅水色, a = clarity（吸收倍率）
    vec4 deep;     // rgb = 深水色, a = 保留
    vec4 screen;   // x = 1/sceneCopyWidth, y = 1/sceneCopyHeight, z = 场景副本可用(1/0), w = 最大反射距离(m)
    vec4 render;   // x = 波长倍率, y = 水面抬升(m), zw = 保留
} push;

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec2 fragUv;

void main()
{
    // 几何顶点烘焙在 basin.level（已含 kWaterLift）；这里按 render.y 再抬一次会在 PondPass 置 0，
    // 实际使用 pond::kWaterLift，让顶点与片元共享同一个"水面高度"定义。
    const vec3 world = inPosition + vec3(0.0, push.render.y, 0.0);
    fragWorldPos = world;
    fragUv = inUv;
    gl_Position = ubo.projectionView * vec4(world, 1.0);
}