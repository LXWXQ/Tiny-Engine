#version 450

// 水面顶点着色：相机中心的径向网格 + 4 个大波位移。
// 顶点坐标是相对相机的局部 XZ，世界位置在 shader 里加 cameraPos.xz，
// 这样网格永远铺满相机周围直到地平线，不需要每帧重建缓冲。
layout(binding = 0) uniform GlobalUbo
{
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(push_constant) uniform WaterPush
{
    vec4 params;   // time, level, waveStrength, waveSpeed
    vec4 params2;  // farRadius, foamStrength, reserved, reserved
    vec4 params3;  // x = planar reflection enabled
} push;

layout(location = 0) in vec3 inPosition;

layout(location = 0) out vec3 fragWorldPos;

const vec4 WAVES[4] = vec4[4](
    vec4( 0.9239,  0.3827, 23.0, 0.180),
    vec4(-0.5736,  0.8192, 14.0, 0.100),
    vec4( 0.7071, -0.7071,  9.0, 0.055),
    vec4( 0.2588,  0.9659,  5.5, 0.025)
);

float bigWaveHeight(vec2 p, float t, float strength)
{
    float h = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        float k = 6.28318530718 / WAVES[i].z;
        float omega = sqrt(9.81 * k) * 0.65;
        float phase = dot(WAVES[i].xy, p) * k - t * omega + float(i) * 1.7;
        h += WAVES[i].w * sin(phase);
    }
    return h * strength;
}

// 顶点网格是按 4032 m 半径烘好的。大世界（远裁剪面 > 5000 m）时把半径向外放大到
// push.params2.x：近处环距不动（保住浪的轮廓），越靠外拉得越开（t^2 插值），
// 外圈正好落在远裁剪面上，海平面不会在中途断掉。
const float kBaseFarRadius = 4032.0;

void main()
{
    const float t = push.params.x * push.params.w;
    const float targetFar = push.params2.x;
    const float radialScale = targetFar > kBaseFarRadius
        ? mix(1.0, targetFar / kBaseFarRadius,
              pow(clamp(length(inPosition.xz) / kBaseFarRadius, 0.0, 1.0), 2.0))
        : 1.0;
    const vec2 localXZ = inPosition.xz * radialScale;
    const vec2 p = localXZ + ubo.cameraPos.xz;
    const float h = bigWaveHeight(p, t, push.params.z);

    vec3 world = vec3(localXZ.x + ubo.cameraPos.x,
                      push.params.y + h,
                      localXZ.y + ubo.cameraPos.z);
    fragWorldPos = world;
    gl_Position = ubo.projectionView * vec4(world, 1.0);
}
