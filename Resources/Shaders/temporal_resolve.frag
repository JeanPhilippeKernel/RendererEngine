#version 460

layout(set = 2, binding = 0) uniform texture2D CurrentColor;
layout(set = 2, binding = 1) uniform texture2D CurrentDepth;
layout(set = 2, binding = 2) uniform texture2D MotionVectors;
layout(set = 2, binding = 3) uniform texture2D HistoryColor;
layout(set = 2, binding = 4) uniform texture2D HistoryDepth;
layout(set = 2, binding = 5) uniform texture2D ReactiveMask;
layout(set = 2, binding = 6) uniform sampler LinearClampToEdgeSampler;

layout(push_constant) uniform TemporalResolvePushConstants
{
    float HistoryWeight;
    float DepthTolerance;
    uint  HistoryValid;
}
Push;

layout(location = 0) in vec2 TexCoord;
layout(location = 0) out vec4 OutColor;
// Stored independently from color to avoid half-float depth precision loss.
layout(location = 1) out vec2 OutDepth;

bool finiteValue(float value)
{
    return !isnan(value) && !isinf(value);
}

bool finiteColor(vec3 value)
{
    return !any(isnan(value)) && !any(isinf(value));
}

void main()
{
    const ivec2 size         = textureSize(sampler2D(CurrentColor, LinearClampToEdgeSampler), 0);
    const ivec2 pixel        = clamp(ivec2(gl_FragCoord.xy), ivec2(0), size - 1);
    const vec4  source       = texelFetch(sampler2D(CurrentColor, LinearClampToEdgeSampler), pixel, 0);
    const float currentDepth = texelFetch(sampler2D(CurrentDepth, LinearClampToEdgeSampler), pixel, 0).r;
    OutColor                 = source;
    OutDepth                 = vec2(currentDepth, 0.0);

    if (Push.HistoryValid == 0u || !finiteValue(currentDepth) || texelFetch(sampler2D(ReactiveMask, LinearClampToEdgeSampler), pixel, 0).r > 0.0)
        return;

    const vec4 velocity = texelFetch(sampler2D(MotionVectors, LinearClampToEdgeSampler), pixel, 0);
    if (velocity.z < 0.5 || any(isnan(velocity)) || any(isinf(velocity)))
        return;
    const vec2 previousUV = TexCoord - velocity.xy;
    if (any(lessThan(previousUV, vec2(0.0))) || any(greaterThanEqual(previousUV, vec2(1.0))))
        return;

    const ivec2 historySize   = textureSize(sampler2D(HistoryDepth, LinearClampToEdgeSampler), 0);
    const ivec2 previousPixel = clamp(ivec2(previousUV * vec2(historySize)), ivec2(0), historySize - 1);
    const float previousDepth = texelFetch(sampler2D(HistoryDepth, LinearClampToEdgeSampler), previousPixel, 0).r;
    if (!finiteValue(previousDepth) || abs(previousDepth - velocity.w) > max(Push.DepthTolerance, 0.0))
        return;

    vec3 minimumColor = source.rgb;
    vec3 maximumColor = source.rgb;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            const ivec2 neighbor = clamp(pixel + ivec2(x, y), ivec2(0), size - 1);
            const vec3  color    = texelFetch(sampler2D(CurrentColor, LinearClampToEdgeSampler), neighbor, 0).rgb;
            minimumColor         = min(minimumColor, color);
            maximumColor         = max(maximumColor, color);
        }
    }
    const vec3 previousColor = texture(sampler2D(HistoryColor, LinearClampToEdgeSampler), previousUV).rgb;
    if (!finiteColor(previousColor) || !finiteColor(minimumColor) || !finiteColor(maximumColor))
        return;
    const vec3 clippedHistory = clamp(previousColor, minimumColor, maximumColor);
    OutColor.rgb              = mix(source.rgb, clippedHistory, clamp(Push.HistoryWeight, 0.0, 1.0));
}
