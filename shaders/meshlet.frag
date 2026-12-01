#version 450

// P6-3 装配：这批簇在几何 pass 的渲染作用域里画，所以必须按槽位写满
// Position / Normal / Albedo / PBR / Velocity 五个附件，否则延迟光照读不到。
layout(location = 0) in vec3 vWorldPosition;
layout(location = 1) in vec3 vWorldNormal;

layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
} pc;

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
layout(location = 4) out vec2 outVelocity;

void main()
{
    outPosition = vec4(vWorldPosition, 1.0);
    outNormal = vec4(normalize(vWorldNormal), 1.0);
    outAlbedo = vec4(pc.tint.rgb, 1.0);
    outPBR = vec4(0.0, 0.6, 0.0, 1.0);  // 金属度 0、粗糙度 0.6
    outVelocity = vec2(0.0);
}