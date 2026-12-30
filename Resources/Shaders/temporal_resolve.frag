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
    float JitterDeltaX;
    float JitterDeltaY;
    float CurrentJitterX;
    float CurrentJitterY;
    float DepthA;
    float DepthB;
    float DepthC;
    float DepthD;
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
    const ivec2 size          = textureSize(sampler2D(CurrentColor, LinearClampToEdgeSampler), 0);
    const ivec2 pixel         = clamp(ivec2(gl_FragCoord.xy), ivec2(0), size - 1);
    const vec4  source        = texelFetch(sampler2D(CurrentColor, LinearClampToEdgeSampler), pixel, 0);
    const float currentDepth  = texelFetch(sampler2D(CurrentDepth, LinearClampToEdgeSampler), pixel, 0).r;
    OutColor                  = source;
    OutDepth                  = vec2(currentDepth, 0.0);

    // Reconstruct within the center's reactive class so opaque background
    // samples cannot bleed into a transparent pixel, or vice versa.
    const bool centerReactive = texelFetch(sampler2D(ReactiveMask, LinearClampToEdgeSampler), pixel, 0).r > 0.0;
    if (!finiteColor(source.rgb))
    {
        OutColor = vec4(0.0, 0.0, 0.0, finiteValue(source.a) ? source.a : 1.0);
        return;
    }

    // Reconstruct even when history is invalid so a camera cut and the next
    // accepted frame use the same current-image sampling convention. Reactive
    // pixels have no temporal stabilization and can still shimmer under jitter.
    const vec2 currentJitter        = clamp(vec2(Push.CurrentJitterX, Push.CurrentJitterY), vec2(-0.5), vec2(0.5));
    const vec3 luminanceWeights     = vec3(0.2126, 0.7152, 0.0722); // Linear Rec.709 luminance.
    vec3       reconstructed        = vec3(0.0);
    float      reconstructionWeight = 0.0;
    vec3       minimumColor         = source.rgb;
    vec3       maximumColor         = source.rgb;
    float      luminanceSum         = 0.0;
    float      luminanceSquaredSum  = 0.0;
    float      sampleCount          = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            const ivec2 neighbor = clamp(pixel + ivec2(x, y), ivec2(0), size - 1);
            // Reuse the center mask; every other mask is fetched at most once
            // and affects both reconstruction and history clipping statistics.
            const bool  reactive = x == 0 && y == 0 ? centerReactive : texelFetch(sampler2D(ReactiveMask, LinearClampToEdgeSampler), neighbor, 0).r > 0.0;
            if (reactive != centerReactive)
                continue;
            const vec3 color = texelFetch(sampler2D(CurrentColor, LinearClampToEdgeSampler), neighbor, 0).rgb;
            if (!finiteColor(color))
                continue;
            // Projection jitter moves geometry by +jitter in framebuffer pixels
            // on both axes. Sample the shifted image at center + jitter to
            // reconstruct the unjittered pixel center.
            const vec2  offsetFromJitter  = abs(vec2(x, y) - currentJitter);
            const float weight            = max(1.0 - offsetFromJitter.x, 0.0) * max(1.0 - offsetFromJitter.y, 0.0);
            reconstructed                += weight * color;
            reconstructionWeight         += weight;
            if (!reactive)
            {
                minimumColor           = min(minimumColor, color);
                maximumColor           = max(maximumColor, color);
                const float luminance  = dot(color, luminanceWeights);
                luminanceSum          += luminance;
                luminanceSquaredSum   += luminance * luminance;
                sampleCount           += 1.0;
            }
        }
    }
    reconstructed = reconstructionWeight > 1e-6 ? reconstructed / reconstructionWeight : source.rgb;
    if (!finiteColor(reconstructed) || !finiteColor(minimumColor) || !finiteColor(maximumColor))
        return;
    OutColor.rgb = reconstructed;
    if (centerReactive || Push.HistoryValid == 0u || !finiteValue(currentDepth))
        return;

    const vec4 velocity = texelFetch(sampler2D(MotionVectors, LinearClampToEdgeSampler), pixel, 0);
    if (velocity.z < 0.5 || any(isnan(velocity)) || any(isinf(velocity)))
        return;
    // Depth lives in the previous jittered projection, while color history is
    // on the stable grid. Reject either coordinate outside the viewport: edge
    // clamping would invent history for a surface that was not visible.
    const vec2 previousUV     = TexCoord - velocity.xy;
    const vec2 colorHistoryUV = previousUV + vec2(Push.JitterDeltaX, Push.JitterDeltaY) / vec2(size);
    if (any(lessThan(previousUV, vec2(0.0))) || any(greaterThanEqual(previousUV, vec2(1.0))) || any(lessThan(colorHistoryUV, vec2(0.0))) || any(greaterThanEqual(colorHistoryUV, vec2(1.0))))
        return;

    const ivec2 historySize          = textureSize(sampler2D(HistoryDepth, LinearClampToEdgeSampler), 0);
    const ivec2 previousPixel        = clamp(ivec2(previousUV * vec2(historySize)), ivec2(0), historySize - 1);
    // Accept history when the predicted depth matches ANY texel in the 3x3
    // neighbourhood of the reprojected previous-depth texel. A single texel
    // flips between surfaces at silhouettes as the jitter changes.
    const float predictedDenominator = velocity.w * Push.DepthC - Push.DepthA;
    if (abs(predictedDenominator) < 1e-8)
        return;
    const float predictedViewDepth = (Push.DepthB - velocity.w * Push.DepthD) / predictedDenominator;
    if (!finiteValue(predictedViewDepth))
        return;
    // Surfaces seen at grazing angles change depth by more than the base
    // tolerance within one texel. Widen the tolerance by the local depth
    // gradient (the smaller one-sided difference per axis, so a silhouette
    // still counts as a real depth edge) times the sub-texel reprojection error.
    float gradX = 1e30;
    float gradY = 1e30;
    {
        const float centerDenominator = currentDepth * Push.DepthC - Push.DepthA;
        if (abs(centerDenominator) >= 1e-8)
        {
            const float centerView = (Push.DepthB - currentDepth * Push.DepthD) / centerDenominator;
            for (int axis = 0; axis < 2; ++axis)
            {
                for (int side = -1; side <= 1; side += 2)
                {
                    const ivec2 offset              = axis == 0 ? ivec2(side, 0) : ivec2(0, side);
                    const float neighborDepth       = texelFetch(sampler2D(CurrentDepth, LinearClampToEdgeSampler), clamp(pixel + offset, ivec2(0), size - 1), 0).r;
                    const float neighborDenominator = neighborDepth * Push.DepthC - Push.DepthA;
                    if (abs(neighborDenominator) < 1e-8)
                        continue;
                    const float neighborView = (Push.DepthB - neighborDepth * Push.DepthD) / neighborDenominator;
                    const float delta        = abs(neighborView - centerView);
                    if (axis == 0)
                        gradX = min(gradX, delta);
                    else
                        gradY = min(gradY, delta);
                }
            }
        }
    }
    const float slopeTolerance = (gradX < 1e29 ? gradX : 0.0) + (gradY < 1e29 ? gradY : 0.0);
    bool        depthAccepted  = false;
    for (int dy = -1; dy <= 1 && !depthAccepted; ++dy)
    {
        for (int dx = -1; dx <= 1 && !depthAccepted; ++dx)
        {
            const ivec2 candidate           = clamp(previousPixel + ivec2(dx, dy), ivec2(0), historySize - 1);
            const float previousDepth       = texelFetch(sampler2D(HistoryDepth, LinearClampToEdgeSampler), candidate, 0).r;
            const float previousDenominator = previousDepth * Push.DepthC - Push.DepthA;
            if (!finiteValue(previousDepth) || abs(previousDenominator) < 1e-8)
                continue;
            const float previousViewDepth = (Push.DepthB - previousDepth * Push.DepthD) / previousDenominator;
            const float depthTolerance    = max(0.001, max(Push.DepthTolerance, 0.0) * max(abs(previousViewDepth), abs(predictedViewDepth))) + 1.5 * slopeTolerance;
            if (finiteValue(previousViewDepth) && abs(previousViewDepth - predictedViewDepth) <= depthTolerance)
                depthAccepted = true;
        }
    }
    if (!depthAccepted)
        return;

    // Velocity contains projection jitter. Removing it keeps a stationary
    // surface at the full history weight across the jitter sequence.
    const vec2  motionPixels  = velocity.xy * vec2(size) - vec2(Push.JitterDeltaX, Push.JitterDeltaY);
    const float motionFactor  = smoothstep(0.5, 4.0, length(motionPixels));
    const vec3  previousColor = texture(sampler2D(HistoryColor, LinearClampToEdgeSampler), colorHistoryUV).rgb;
    if (!finiteColor(previousColor))
        return;
    vec3 clippedHistory = clamp(previousColor, minimumColor, maximumColor);
    // A variance estimate from fewer than three samples is not reliable.
    // Retain the conservative RGB neighborhood bounds in that case.
    if (sampleCount >= 3.0 && motionFactor > 0.0 && finiteValue(luminanceSum) && finiteValue(luminanceSquaredSum))
    {
        // A single bright or dark neighbor should not keep a stale history
        // sample alive across a moving surface. Scale RGB together to retain
        // hue, and retain the original RGB bounds as a final safeguard.
        const float mean             = luminanceSum / sampleCount;
        const float sigma            = sqrt(max(luminanceSquaredSum / sampleCount - mean * mean, 0.0));
        const float historyLuminance = dot(clippedHistory, luminanceWeights);
        if (historyLuminance > 1e-5 && finiteValue(sigma))
        {
            const float low              = max(0.0, mean - 1.25 * sigma);
            const float high             = max(low, mean + 1.25 * sigma);
            const float boundedLuminance = clamp(historyLuminance, low, high);
            const vec3  varianceClipped  = clamp(clippedHistory * (boundedLuminance / historyLuminance), minimumColor, maximumColor);
            clippedHistory               = mix(clippedHistory, varianceClipped, motionFactor);
        }
    }
    const float historyWeight = clamp(Push.HistoryWeight, 0.0, 1.0) * mix(1.0, 0.7, motionFactor);
    OutColor.rgb              = mix(reconstructed, clippedHistory, historyWeight);
}
