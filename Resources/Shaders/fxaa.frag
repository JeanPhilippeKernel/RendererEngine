#version 460

layout(set = 2, binding = 0) uniform texture2D InputColor;
layout(set = 2, binding = 1) uniform sampler LinearClampToEdgeSampler;
layout(push_constant) uniform FxaaPushConstants
{
    uint  Enabled;
    float EdgeThreshold;
    float MinimumEdgeThreshold;
    uint  Quality;
    float Sharpness;
}
Push;

layout(location = 0) in vec2 TexCoord;
layout(location = 0) out vec4 OutColor;

float luma(vec3 color)
{
    return dot(color, vec3(0.299, 0.587, 0.114));
}

void main()
{
    const vec3 center = texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord).rgb;
    if (Push.Enabled == 0u)
    {
        if (Push.Sharpness > 0.0)
        {
            const vec2 texel = 1.0 / vec2(textureSize(sampler2D(InputColor, LinearClampToEdgeSampler), 0));
            const vec3 n     = texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + vec2(0.0, -texel.y)).rgb;
            const vec3 s     = texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + vec2(0.0, texel.y)).rgb;
            const vec3 e     = texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + vec2(texel.x, 0.0)).rgb;
            const vec3 w     = texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + vec2(-texel.x, 0.0)).rgb;
            const vec3 low   = min(center, min(min(n, s), min(e, w)));
            const vec3 high  = max(center, max(max(n, s), max(e, w)));
            OutColor         = vec4(clamp(center + Push.Sharpness * (center - 0.25 * (n + s + e + w)), low, high), 1.0);
        }
        else
        {
            OutColor = vec4(center, 1.0);
        }
        return;
    }
    const vec2  texel  = 1.0 / vec2(textureSize(sampler2D(InputColor, LinearClampToEdgeSampler), 0));
    const float nw     = luma(texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + texel * vec2(-1.0, -1.0)).rgb);
    const float ne     = luma(texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + texel * vec2(1.0, -1.0)).rgb);
    const float sw     = luma(texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + texel * vec2(-1.0, 1.0)).rgb);
    const float se     = luma(texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + texel * vec2(1.0, 1.0)).rgb);
    const float middle = luma(center);
    const float low    = min(middle, min(min(nw, ne), min(sw, se)));
    const float high   = max(middle, max(max(nw, ne), max(sw, se)));
    if (high - low < max(Push.MinimumEdgeThreshold, high * Push.EdgeThreshold))
    {
        OutColor = vec4(center, 1.0);
        return;
    }
    vec2        direction   = vec2(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
    const float reduce      = max((nw + ne + sw + se) * (0.25 * 0.125), 1.0 / 128.0);
    const float inverse_min = 1.0 / (min(abs(direction.x), abs(direction.y)) + reduce);
    direction               = clamp(direction * inverse_min, vec2(-8.0), vec2(8.0)) * texel;
    const vec3 inner        = 0.5 * (texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + direction * (1.0 / 3.0 - 0.5)).rgb + texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + direction * (2.0 / 3.0 - 0.5)).rgb);
    if (Push.Quality == 0u)
    {
        OutColor = vec4(inner, 1.0);
        return;
    }
    const vec3  outer      = inner * 0.5 + 0.25 * (texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + direction * -0.5).rgb + texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + direction * 0.5).rgb);
    const float outer_luma = luma(outer);
    vec3        result     = outer_luma < low || outer_luma > high ? inner : outer;
    if (Push.Quality >= 2u)
    {
        const vec3  extended       = 0.5 * (texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord - direction * 0.75).rgb + texture(sampler2D(InputColor, LinearClampToEdgeSampler), TexCoord + direction * 0.75).rgb);
        const vec3  candidate      = 0.75 * result + 0.25 * extended;
        const float candidate_luma = luma(candidate);
        if (candidate_luma >= low && candidate_luma <= high)
            result = candidate;
    }
    OutColor = vec4(result, 1.0);
}
