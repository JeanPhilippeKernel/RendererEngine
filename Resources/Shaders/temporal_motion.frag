#version 460
#extension GL_GOOGLE_include_directive : require
#include "material.glsl"
#include "material_alpha.glsl"

layout(location = 0) in vec2 TexCoord;
layout(location = 1) in flat uint MaterialIdx;
layout(location = 2) in vec4 CurrentClip;
layout(location = 3) in vec4 PreviousClip;
layout(location = 4) in flat uint PreviousValid;

// XY is current UV minus previous UV, Z is validity, W is predicted previous depth.
layout(location = 0) out vec4 OutMotion;

void main()
{
    const MaterialData material = FetchMaterial(MaterialIdx);
    if (material.AlphaMode == AlphaBlend)
        discard;
    float alpha = material.Albedo.a;
    if (material.AlbedoMap < INVALID_MAP_HANDLE)
    {
        const vec4 sampleColor = texture(sampler2D(TextureArray[nonuniformEXT(material.AlbedoMap)], LinearWrapSampler), TexCoord);
        alpha                  = resolveBaseColor(material.Albedo, sampleColor, true, material.AlphaMode).a;
    }
    applyMaterialAlpha(alpha, material.Factors.z, material.AlphaMode);

    const float minimumW = 1e-6;
    if (PreviousValid == 0u || CurrentClip.w <= minimumW || PreviousClip.w <= minimumW || any(isnan(PreviousClip)) || any(isinf(PreviousClip)) || any(isnan(CurrentClip)) || any(isinf(CurrentClip)))
    {
        OutMotion = vec4(0.0);
        return;
    }
    const vec3 previousNdc = PreviousClip.xyz / PreviousClip.w;
    if (previousNdc.z < 0.0 || previousNdc.z > 1.0)
    {
        OutMotion = vec4(0.0);
        return;
    }
    const vec2 currentNdc = CurrentClip.xy / CurrentClip.w;
    OutMotion             = vec4((currentNdc - previousNdc.xy) * 0.5, 1.0, previousNdc.z);
}
