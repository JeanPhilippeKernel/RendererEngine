#version 460
#extension GL_GOOGLE_include_directive : require
#include "material.glsl"
#include "material_alpha.glsl"

layout(location = 0) in vec2 TexCoord;
layout(location = 1) in flat uint MaterialIdx;
layout(location = 0) out vec4 OutReactive;

void main()
{
    const MaterialData material = FetchMaterial(MaterialIdx);
    if (material.AlphaMode != AlphaBlend)
        discard;
    vec4 base = material.Albedo;
    if (material.AlbedoMap != INVALID_MAP_HANDLE)
        base = resolveBaseColor(base, texture(sampler2D(TextureArray[nonuniformEXT(material.AlbedoMap)], LinearWrapSampler), TexCoord), true, material.AlphaMode);
    if (clamp(base.a, 0.0, 1.0) <= 0.0)
        discard;
    OutReactive = vec4(1.0);
}
