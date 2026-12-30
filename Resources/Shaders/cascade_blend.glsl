#ifndef ZENGINE_CASCADE_BLEND_GLSL
#define ZENGINE_CASCADE_BLEND_GLSL

// Shared with CPU tests; keep this function valid in both GLSL and C++.
#ifdef __cplusplus
inline
#endif
    float cascade_blend_factor(float previous_split, float split, float depth, float fraction)
{
    const float fade_start = previous_split + (split - previous_split) * (1.0f - fraction);
    if (!(split > fade_start))
        return 0.0f;
    const float value = (depth - fade_start) / (split - fade_start);
    const float t     = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
    return t * t * (3.0f - 2.0f * t);
}

#endif
