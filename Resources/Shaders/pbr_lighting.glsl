layout(set = 2, binding = 6) uniform textureCube DiffuseIrradiance;
layout(set = 2, binding = 7) uniform textureCube SpecularEnvironment;
layout(set = 2, binding = 8) uniform texture2D BrdfIntegrationLut;
layout(set = 2, binding = 9) uniform sampler EnvironmentSampler;
layout(set = 2, binding = 10) uniform texture2D ShadowMap0;
layout(set = 2, binding = 11) uniform texture2D ShadowMap1;
layout(set = 2, binding = 12) uniform texture2D ShadowMap2;
layout(set = 2, binding = 13) uniform texture2D ShadowMap3;
layout(set = 2, binding = 15) uniform sampler ShadowSampler;
layout(std430, set = 2, binding = 14) readonly buffer ShadowSB
{
    mat4  LightViewProjection[4];
    vec4  Splits;
    uint  Count;
    uint  LightIndex;
    float BlendFraction;
    uint  Padding;
}
Shadows;

layout(push_constant) uniform EnvironmentLightingPushConstants
{
    vec3  TintIntensity;
    uint  ViewMode;
    float YawRadians;
    float SpecularMaxLod;
    float DiffuseIntensity;
    float SpecularIntensity;
}
Environment;

struct GpuDirectionalLight
{
    vec4  Direction;
    vec4  Color;
    float Intensity;
    float _p0;
    float _p1;
    float _p2;
};
struct GpuPointLight
{
    vec4  Position;
    vec4  Color;
    float Intensity;
    float Radius;
    float _p0;
    float _p1;
};

layout(std430, set = 2, binding = 4) readonly buffer LightSB
{
    GpuDirectionalLight DirectionalLights[4];
    GpuPointLight       PointLights[8];
    uint                DirectionalCount;
    uint                PointCount;
    uint                _pad[2];
}
LightBuffer;

const float PI = 3.14159265359;

vec3        reconstruct_position(vec2 uv, float depth)
{
    vec4 ndc   = vec4(uv * 2.0 - 1.0, depth, 1.0);
    vec4 world = Camera.InvViewProj * ndc;
    return world.xyz / world.w;
}

float distribution_ggx(vec3 N, vec3 H, float roughness)
{
    float a   = roughness * roughness;
    float a2  = a * a;
    float NdH = max(dot(N, H), 0.0);
    float d   = NdH * NdH * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

float geometry_schlick_ggx(float NdV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdV / (NdV * (1.0 - k) + k);
}

float geometry_smith(vec3 N, vec3 V, vec3 L, float roughness)
{
    return geometry_schlick_ggx(max(dot(N, V), 0.0), roughness) * geometry_schlick_ggx(max(dot(N, L), 0.0), roughness);
}

vec3 fresnel_schlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec3 rotate_environment_direction(vec3 direction)
{
    float cosine = cos(Environment.YawRadians);
    float sine   = sin(Environment.YawRadians);
    return vec3(cosine * direction.x + sine * direction.z, direction.y, -sine * direction.x + cosine * direction.z);
}

vec3 pbr_directional(GpuDirectionalLight light, vec3 N, vec3 V, vec3 albedo, float roughness, float metallic)
{
    vec3  F0       = mix(vec3(0.04), albedo, metallic);
    vec3  L        = normalize(-light.Direction.xyz);
    vec3  H        = normalize(V + L);
    vec3  radiance = light.Color.rgb * light.Intensity;
    float NDF      = distribution_ggx(N, H, roughness);
    float G        = geometry_smith(N, V, L, roughness);
    vec3  F        = fresnel_schlick(max(dot(H, V), 0.0), F0);
    vec3  spec     = (NDF * G * F) / (4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001);
    vec3  kD       = (1.0 - F) * (1.0 - metallic);
    return (kD * albedo / PI + spec) * radiance * max(dot(N, L), 0.0);
}

vec3 pbr_point(GpuPointLight light, vec3 WorldPos, vec3 N, vec3 V, vec3 albedo, float roughness, float metallic)
{
    vec3  F0          = mix(vec3(0.04), albedo, metallic);
    vec3  L           = normalize(light.Position.xyz - WorldPos);
    vec3  H           = normalize(V + L);
    float dist        = length(light.Position.xyz - WorldPos);
    float attenuation = 1.0 / (dist * dist);
    vec3  radiance    = light.Color.rgb * light.Intensity * attenuation;
    float NDF         = distribution_ggx(N, H, roughness);
    float G           = geometry_smith(N, V, L, roughness);
    vec3  F           = fresnel_schlick(max(dot(H, V), 0.0), F0);
    vec3  spec        = (NDF * G * F) / (4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001);
    vec3  kD          = (1.0 - F) * (1.0 - metallic);
    return (kD * albedo / PI + spec) * radiance * max(dot(N, L), 0.0);
}

float sample_shadow_map(uint cascade, vec2 uv)
{
    if (cascade == 0u)
        return textureLod(sampler2D(ShadowMap0, ShadowSampler), uv, 0.0).r;
    if (cascade == 1u)
        return textureLod(sampler2D(ShadowMap1, ShadowSampler), uv, 0.0).r;
    if (cascade == 2u)
        return textureLod(sampler2D(ShadowMap2, ShadowSampler), uv, 0.0).r;
    return textureLod(sampler2D(ShadowMap3, ShadowSampler), uv, 0.0).r;
}

#include "cascade_blend.glsl"

float cascade_shadow(uint cascade, vec3 position, vec3 position_dx, vec3 position_dy, vec3 normal, vec3 light_direction, out bool valid)
{
    valid           = false;
    const vec4 clip = Shadows.LightViewProjection[cascade] * vec4(position, 1.0);
    if (abs(clip.w) < 1.0e-8)
        return 1.0;
    const vec3 projected = clip.xyz / clip.w;
    const vec2 uv        = projected.xy * 0.5 + 0.5;
    if (projected.z <= 0.0 || projected.z >= 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1.0;
    // All cascades currently use the same fixed CascadeResolution (2048).
    // This normalized slope bias is shared; its world-space offset varies by cascade.
    valid                      = true;
    const float bias           = max(0.0008 * (1.0 - max(dot(normal, normalize(-light_direction)), 0.0)), 0.0002);
    const vec2  texel          = 1.0 / vec2(textureSize(sampler2D(ShadowMap0, ShadowSampler), 0));
    // Compare each PCF tap against the receiver plane at that tap, rather
    // than against the centre depth. This avoids acne on sloped surfaces.
    // Cascade projections are orthographic; transform derivatives computed before divergent branches.
    const vec3  shadow_dx      = (Shadows.LightViewProjection[cascade] * vec4(position_dx, 0.0)).xyz;
    const vec3  shadow_dy      = (Shadows.LightViewProjection[cascade] * vec4(position_dy, 0.0)).xyz;
    const vec2  uv_dx          = shadow_dx.xy * 0.5;
    const vec2  uv_dy          = shadow_dy.xy * 0.5;
    const float determinant    = uv_dx.x * uv_dy.y - uv_dx.y * uv_dy.x;
    vec2        depth_gradient = vec2(0.0);
    if (abs(determinant) > 1.0e-10)
    {
        const float depth_dx = shadow_dx.z;
        const float depth_dy = shadow_dy.z;
        depth_gradient       = vec2(depth_dx * uv_dy.y - depth_dy * uv_dx.y, depth_dy * uv_dx.x - depth_dx * uv_dy.x) / determinant;
    }
    float visibility = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const vec2  offset          = vec2(x, y) * texel;
            const vec2  sample_uv       = uv + offset;
            const float receiver_depth  = projected.z + clamp(dot(depth_gradient, offset), -0.02, 0.02);
            visibility                 += any(lessThan(sample_uv, vec2(0.0))) || any(greaterThan(sample_uv, vec2(1.0))) || receiver_depth - bias <= sample_shadow_map(cascade, sample_uv) ? 1.0 : 0.0;
        }
    return visibility / 9.0;
}

float directional_shadow(vec3 position, vec3 position_dx, vec3 position_dy, vec3 normal, vec3 light_direction)
{
    const uint count = min(Shadows.Count, 4u);
    if (count == 0u)
        return 1.0;
    const float depth   = -(Camera.View * vec4(position, 1.0)).z;
    uint        cascade = 0u;
    while (cascade < count && depth > Shadows.Splits[cascade])
        ++cascade;
    if (cascade >= count || depth < 0.0)
        return 1.0;
    bool        currentValid;
    const float current = cascade_shadow(cascade, position, position_dx, position_dy, normal, light_direction, currentValid);
    if (!currentValid)
    {
        if (cascade + 1u >= count)
            return 1.0;
        bool        nextValid;
        const float next = cascade_shadow(cascade + 1u, position, position_dx, position_dy, normal, light_direction, nextValid);
        return nextValid ? next : 1.0;
    }
    const float previousSplit = cascade == 0u ? 0.0 : Shadows.Splits[cascade - 1u];
    const float blend         = cascade_blend_factor(previousSplit, Shadows.Splits[cascade], depth, Shadows.BlendFraction);
    if (blend <= 0.0)
        return current;
    if (cascade + 1u >= count)
        return mix(current, 1.0, blend);
    bool        nextValid;
    const float next = cascade_shadow(cascade + 1u, position, position_dx, position_dy, normal, light_direction, nextValid);
    return nextValid ? mix(current, next, blend) : current;
}

vec3 shadePbr(vec3 WorldPos, vec3 WorldPosDx, vec3 WorldPosDy, vec3 N, vec3 albedo, float roughness, float metallic, float ao, vec3 emissive)
{
    vec3 V  = normalize(Camera.Position.xyz - WorldPos);

    vec3 Lo = vec3(0.0);
    for (uint i = 0; i < LightBuffer.DirectionalCount; ++i)
        Lo += pbr_directional(LightBuffer.DirectionalLights[i], N, V, albedo, roughness, metallic) * (i == Shadows.LightIndex ? directional_shadow(WorldPos, WorldPosDx, WorldPosDy, N, LightBuffer.DirectionalLights[i].Direction.xyz) : 1.0);
    for (uint i = 0; i < LightBuffer.PointCount; ++i)
        Lo += pbr_point(LightBuffer.PointLights[i], WorldPos, N, V, albedo, roughness, metallic);

    vec3  F0                = mix(vec3(0.04), albedo, metallic);
    float ndot_view         = max(dot(N, V), 0.0);
    vec3  F                 = fresnel_schlick(ndot_view, F0);
    vec3  diffuse_direction = rotate_environment_direction(N);
    vec3  reflect_direction = rotate_environment_direction(reflect(-V, N));
    vec3  irradiance        = texture(samplerCube(DiffuseIrradiance, EnvironmentSampler), diffuse_direction).rgb;
    vec3  prefiltered       = textureLod(samplerCube(SpecularEnvironment, EnvironmentSampler), reflect_direction, roughness * Environment.SpecularMaxLod).rgb;
    vec2  brdf              = texture(sampler2D(BrdfIntegrationLut, EnvironmentSampler), vec2(ndot_view, roughness)).rg;
    vec3  diffuse           = (1.0 - F) * (1.0 - metallic) * albedo * irradiance;
    vec3  specular          = prefiltered * (F * brdf.x + brdf.y);
    vec3  ambient           = (diffuse * Environment.DiffuseIntensity + specular * Environment.SpecularIntensity) * Environment.TintIntensity * ao;
    return ambient + Lo + emissive;
}
