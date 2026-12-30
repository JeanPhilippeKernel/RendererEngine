#include <ZEngine/Core/Maths/Geometry.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <ZEngine/Rendering/Shadows/CascadeShadowData.h>
#include <algorithm>
#include <cmath>
#include <limits>

namespace ZEngine::Rendering::Shadows
{
    CascadeFrustum BuildCascadeFrustum(const Core::Maths::Mat4f& matrix) noexcept
    {
        CascadeFrustum frustum = {};
        // Clip inequalities are x±w, y±w, z and w-z in Vulkan NDC.
        for (uint32_t plane = 0; plane < 6; ++plane)
        {
            const uint32_t axis  = plane / 2;
            const bool     upper = (plane & 1u) != 0;
            auto&          p     = frustum.Planes[plane];
            for (uint32_t column = 0; column < 4; ++column)
            {
                p[column] = axis == 2 && !upper ? matrix(2, column) : double(matrix(3, column)) + (upper ? -double(matrix(axis, column)) : double(matrix(axis, column)));
            }
            const double length = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            if (!std::isfinite(length) || !std::isfinite(p[3]) || length <= 0.0)
            {
                return {};
            }
            for (double& value : p)
            {
                value /= length;
            }
        }
        frustum.Valid = true;
        return frustum;
    }

    bool IntersectsCascade(const CascadeFrustum& frustum, const Core::Maths::Vec4f& sphere) noexcept
    {
        if (!frustum.Valid || !(sphere.w > 0.f) || !std::isfinite(sphere.x) || !std::isfinite(sphere.y) || !std::isfinite(sphere.z) || !std::isfinite(sphere.w))
        {
            return true;
        }
        for (const auto& p : frustum.Planes)
        {
            const double distance = p[0] * sphere.x + p[1] * sphere.y + p[2] * sphere.z + p[3];
            if (!std::isfinite(distance))
                return true;
            if (distance < -double(sphere.w) - 1.e-5)
                return false;
        }
        return true;
    }

    bool IntersectsCascade(const Core::Maths::Mat4f& matrix, const Core::Maths::Vec4f& sphere) noexcept
    {
        return IntersectsCascade(BuildCascadeFrustum(matrix), sphere);
    }
    using namespace Core::Maths;
    namespace
    {
        constexpr float    SplitLambda              = 0.9f;
        constexpr float    MinHomogeneousCoordinate = 1.e-6f;
        constexpr float    MinRadius                = 1.e-4f;
        constexpr float    RadiusQuantization       = 16.f;
        constexpr uint32_t FrustumFaceCorners       = 4;
        constexpr uint32_t FrustumSides             = 2;
        constexpr uint32_t FrustumCorners           = FrustumFaceCorners * FrustumSides;
        constexpr uint32_t TexelMargin              = 2;

        bool               Unproject(const Mat4f& matrix, float x, float y, float z, Vec3f& result)
        {
            const Vec4f p = matrix * Vec4f(x, y, z, 1.f);
            if (!std::isfinite(p.w) || std::abs(p.w) < MinHomogeneousCoordinate)
            {
                return false;
            }
            result = Vec3f(p.x / p.w, p.y / p.w, p.z / p.w);
            return std::isfinite(result.x) && std::isfinite(result.y) && std::isfinite(result.z);
        }
    } // namespace

    uint32_t SelectShadowDirectionalLight(const Scenes::LightArrayUBO& lights) noexcept
    {
        for (uint32_t index = 0; index < std::min<size_t>(lights.DirectionalCount, std::size(lights.DirectionalLights)); ++index)
        {
            const auto& light          = lights.DirectionalLights[index];
            const float length_squared = light.Direction.x * light.Direction.x + light.Direction.y * light.Direction.y + light.Direction.z * light.Direction.z;
            if (std::isfinite(light.Intensity) && light.Intensity > 0.f && std::isfinite(length_squared) && length_squared > MinHomogeneousCoordinate * MinHomogeneousCoordinate)
            {
                return index;
            }
        }
        return UINT32_MAX;
    }

    bool BuildCascadeShadowData(const Cameras::CameraFrameData& camera, const Vec3f& light_direction, CascadeShadowData* output, const ShadowSettings& settings)
    {
        if (!output || !std::isfinite(settings.Distance) || settings.Distance < ShadowSettings::MinimumDistance || settings.Distance > ShadowSettings::MaximumDistance || !std::isfinite(settings.CasterExtension) || settings.CasterExtension < 0.f || settings.CasterExtension > ShadowSettings::MaximumCasterExtension || (camera.ProjectionType != Cameras::CameraType::PERSPECTIVE && camera.ProjectionType != Cameras::CameraType::ORTHOGRAPHIC))
        {
            return false;
        }
        const float direction_length = light_direction.magnitude();
        if (!std::isfinite(direction_length) || direction_length < MinHomogeneousCoordinate)
        {
            return false;
        }
        Mat4f inverse_projection = {}, inverse_view = {};
        if (!Geometry::TryInverse(camera.Projection, &inverse_projection) || !Geometry::TryInverse(camera.View, &inverse_view))
        {
            return false;
        }
        Core::Containers::FixedArray<Vec3f, FrustumFaceCorners> near_corners = {}, far_corners = {};
        // Infinite projections have w=0 at the far clip plane. Fall back to
        // the finite configured shadow distance in that case.
        float                                                   far_ndc   = camera.UsesReverseZ ? 0.f : 1.f;
        Vec3f                                                   far_probe = {};
        if (!Unproject(inverse_projection, 0.f, 0.f, far_ndc, far_probe))
        {
            const Vec4f clip = camera.Projection * Vec4f(0.f, 0.f, -settings.Distance, 1.f);
            if (!std::isfinite(clip.z) || !std::isfinite(clip.w) || std::abs(clip.w) < MinHomogeneousCoordinate)
            {
                return false;
            }
            far_ndc = clip.z / clip.w;
        }
        for (uint32_t i = 0; i < FrustumFaceCorners; ++i)
        {
            const float x = (i & 1u) ? 1.f : -1.f;
            const float y = (i & 2u) ? 1.f : -1.f;
            if (!Unproject(inverse_projection, x, y, camera.UsesReverseZ ? 1.f : 0.f, near_corners[i]) || !Unproject(inverse_projection, x, y, far_ndc, far_corners[i]))
            {
                return false;
            }
        }
        const float near_depth     = -near_corners[0].z;
        const float full_far_depth = -far_corners[0].z;
        const float far_depth      = std::min(full_far_depth, settings.Distance);
        if (!std::isfinite(near_depth) || !std::isfinite(full_far_depth) || near_depth <= 0.f || far_depth <= near_depth || full_far_depth <= near_depth)
        {
            return false;
        }
        const Vec3f       direction      = light_direction / direction_length;
        const Vec3f       reference      = std::abs(direction.y) < 0.99f ? Vec3f(0.f, 1.f, 0.f) : Vec3f(1.f, 0.f, 0.f);
        const Vec3f       right          = cross3d(reference, direction).normalize();
        const Vec3f       up             = cross3d(direction, right);
        CascadeShadowData candidate      = {};
        float             previous_split = near_depth;
        for (uint32_t cascade = 0; cascade < CascadeCount; ++cascade)
        {
            const float fraction                                        = static_cast<float>(cascade + 1) / static_cast<float>(CascadeCount);
            const float uniform_split                                   = near_depth + (far_depth - near_depth) * fraction;
            const float log_split                                       = near_depth * std::pow(far_depth / near_depth, fraction);
            const float split                                           = SplitLambda * log_split + (1.f - SplitLambda) * uniform_split;
            candidate.Splits[cascade]                                   = split;
            Core::Containers::FixedArray<Vec3f, FrustumCorners> corners = {};
            Vec3f                                               center  = {};
            for (uint32_t i = 0; i < FrustumFaceCorners; ++i)
            {
                for (uint32_t side = 0; side < FrustumSides; ++side)
                {
                    // The next cascade covers the preceding blend band too.
                    const float overlap_near = cascade ? std::max(near_depth, previous_split * (1.f - CascadeBlendFraction)) : previous_split;
                    const float depth        = side ? split : overlap_near;
                    const float t            = (depth - near_depth) / (full_far_depth - near_depth);
                    const Vec3f v            = near_corners[i] + (far_corners[i] - near_corners[i]) * t;
                    Vec3f       world        = {};
                    if (!Unproject(inverse_view, v.x, v.y, v.z, world))
                    {
                        return false;
                    }
                    corners[i + side * FrustumFaceCorners]  = world;
                    center                                 += world * (1.f / static_cast<float>(FrustumCorners));
                }
            }
            float radius    = 0.f;
            float min_depth = std::numeric_limits<float>::max();
            float max_depth = std::numeric_limits<float>::lowest();
            for (const auto& corner : corners)
            {
                radius            = std::max(radius, (corner - center).magnitude());
                const float depth = dot(direction, corner);
                min_depth         = std::min(min_depth, depth);
                max_depth         = std::max(max_depth, depth);
            }
            radius  = std::ceil(radius * RadiusQuantization) / RadiusQuantization;
            // Leave one texel around the sphere after snapping its centre.
            radius *= static_cast<float>(CascadeResolution) / static_cast<float>(CascadeResolution - TexelMargin);
            if (!std::isfinite(radius) || radius < MinRadius || !std::isfinite(min_depth) || !std::isfinite(max_depth))
            {
                return false;
            }
            const float texel                       = 2.f * radius / static_cast<float>(CascadeResolution);
            const float center_x                    = std::floor(dot(right, center) / texel) * texel;
            const float center_y                    = std::floor(dot(up, center) / texel) * texel;
            min_depth                              -= settings.CasterExtension;
            max_depth                              += 1.f;
            const float z_scale                     = 1.f / (max_depth - min_depth);
            candidate.LightViewProjection[cascade]  = Mat4f(right.x / radius, right.y / radius, right.z / radius, -center_x / radius, up.x / radius, up.y / radius, up.z / radius, -center_y / radius, direction.x * z_scale, direction.y * z_scale, direction.z * z_scale, -min_depth * z_scale, 0.f, 0.f, 0.f, 1.f);
            previous_split                          = split;
        }
        candidate.Count = CascadeCount;
        *output         = candidate;
        return true;
    }
} // namespace ZEngine::Rendering::Shadows
