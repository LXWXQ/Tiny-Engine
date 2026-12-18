#version 450

// Depth-only vegetation shadow vertex shader: same instance transform, tree
// shape morph and wind as vegetation.vert, but only writes gl_Position.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;
layout(location = 3) in vec2 inUV;

layout(location = 4) in vec4 instancePositionScale;
layout(location = 5) in vec4 instanceRotationTint;
layout(location = 6) in vec4 instanceColor;   // a = 树类型（0 针叶 / 1 阔叶）

layout(location = 0) out vec2 fragUV;
layout(location = 1) out float fragCanopy;
layout(location = 2) out float fragTreeType;
layout(location = 3) out float fragShadowDisc;

layout(push_constant) uniform Push
{
    mat4 lightViewProjection;
    vec4 timeWind;       // x=time, y=wind strength, z=mode (1 = tree)
    vec4 textureParams;  // x = 植被贴图是否就绪（片元 alpha cutout 用）
} push;

float hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

void main()
{
    const float yaw = instanceRotationTint.x;
    const float widthMul = instanceRotationTint.y;
    const float phase = instanceRotationTint.z;

    const float cellHash = hash21(instancePositionScale.xz * 1.37 +
                                  vec2(phase * 17.3, phase * 9.1));
    const float seedA = fract(cellHash * 0.73 + phase * 7.31);
    const float seedB = fract(seedA * 53.7 + cellHash * 1.31);
    const float seedC = fract(seedA * 17.3 + seedB * 2.7);
    const float stretch = mix(0.80, 1.24, seedA);
    const float twist = (seedB - 0.5) * 1.30;
    const float leanAngle = seedC * 6.2831853;
    const vec2 lean = vec2(cos(leanAngle), sin(leanAngle)) * mix(0.02, 0.17, seedB);

    vec3 local = inPosition;
    const float localY = clamp(local.y, 0.0, 1.35);
    local.xz *= widthMul;
    local.y *= stretch;
    const float tw = twist * clamp(localY, 0.0, 1.0);
    const float ct = cos(tw);
    const float st = sin(tw);
    local.xz = vec2(ct * local.x - st * local.z, st * local.x + ct * local.z);
    local.xz += lean * localY * localY * 1.6;
    local *= instancePositionScale.w;

    const float c = cos(yaw);
    const float s = sin(yaw);
    vec3 rotated;
    rotated.x = c * local.x - s * local.z;
    rotated.y = local.y;
    rotated.z = s * local.x + c * local.z;
    vec3 world = rotated + instancePositionScale.xyz;

    const float heightT = clamp(inPosition.y, 0.0, 1.0);
    const float weight = (heightT * 0.9 + 0.1) * max(inColor.r, 0.0) * 0.30;
    const float t = push.timeWind.x;
    const float wind = push.timeWind.y;
    const float gust = 0.65 + 0.35 * sin(t * 0.37 + world.x * 0.021 + world.z * 0.017);
    const float sway = sin(t * 1.7 + phase * 6.2831853 + world.x * 0.35 + world.z * 0.27);
    const float flutter = sin(t * 3.1 + phase * 11.0 + world.x * 0.9 + world.z * 0.7);
    world.x += (sway * 0.18 + flutter * 0.05) * wind * weight * gust;
    world.z += cos(t * 1.3 + phase * 4.7 + world.x * 0.21) * wind * weight * 0.55 * gust;

    fragUV = inUV;
    fragCanopy = inColor.r;
    fragTreeType = instanceColor.a;
    fragShadowDisc = inColor.b;

    gl_Position = push.lightViewProjection * vec4(world, 1.0);
}
