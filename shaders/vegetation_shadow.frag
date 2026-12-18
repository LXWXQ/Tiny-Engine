#version 450

// 植被阴影片元：只做 alpha cutout（叶簇/针叶枝图集）与树脚接触阴影盘剔除，
// 其余交给深度写入。贴图未就绪时不做 cutout（与主通道的程序化回退一致）。

layout(location = 0) in vec2 fragUV;
layout(location = 1) in float fragCanopy;
layout(location = 2) in float fragTreeType;
layout(location = 3) in float fragShadowDisc;

layout(set = 0, binding = 0) uniform sampler2D leafAtlas;
layout(set = 0, binding = 1) uniform sampler2D needleAtlas;

layout(push_constant) uniform Push
{
    mat4 lightViewProjection;
    vec4 timeWind;
    vec4 textureParams;   // x = 贴图就绪
} push;

void main()
{
    if (fragShadowDisc > 0.5)
        discard;   // 接触阴影盘是假几何，不投真阴影
    if (fragCanopy > 0.5 && push.textureParams.x > 0.5)
    {
        const vec4 tex = (fragTreeType > 0.5) ? texture(leafAtlas, fragUV)
                                              : texture(needleAtlas, fragUV);
        if (tex.a < 0.32)
            discard;
    }
}
