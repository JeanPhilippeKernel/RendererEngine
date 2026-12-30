#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <cstddef>
#include <cstdint>

namespace ZEngine::Rendering::Scenes
{
    struct LightArrayUBO;
}

namespace ZEngine::Rendering::Shadows
{
    inline constexpr uint32_t CascadeCount         = 4;
    inline constexpr uint32_t CascadeResolution    = 2048;

    inline constexpr float    CascadeBlendFraction = 0.1f;
    inline constexpr size_t   CascadeDataGpuBytes  = 288;

    /// GPU layout shared by both lighting passes. A zero count disables shadows.
    struct CascadeShadowData
    {
        Core::Containers::FixedArray<Core::Maths::Mat4f, CascadeCount> LightViewProjection = {};
        Core::Maths::Vec4f                                             Splits              = {};
        uint32_t                                                       Count               = 0;
        uint32_t                                                       LightIndex          = 0;
        float                                                          BlendFraction       = CascadeBlendFraction;
        uint32_t                                                       Padding             = 0;
    };
    static_assert(sizeof(CascadeShadowData) == CascadeDataGpuBytes);
    static_assert(offsetof(CascadeShadowData, LightIndex) == offsetof(CascadeShadowData, Count) + sizeof(uint32_t));
    static_assert(offsetof(CascadeShadowData, BlendFraction) == offsetof(CascadeShadowData, LightIndex) + sizeof(uint32_t));

    // The first active, finite directional light owns the single cascade set.
    [[nodiscard]] uint32_t SelectShadowDirectionalLight(const Scenes::LightArrayUBO& lights) noexcept;
    struct CascadeFrustum
    {
        double Planes[6][4] = {};
        bool   Valid        = false;
    };
    [[nodiscard]] CascadeFrustum BuildCascadeFrustum(const Core::Maths::Mat4f& light_view_projection) noexcept;
    /// Conservative world-sphere test against the Vulkan light-space volume.
    [[nodiscard]] bool           IntersectsCascade(const Core::Maths::Mat4f& light_view_projection, const Core::Maths::Vec4f& world_sphere) noexcept;
    [[nodiscard]] bool           IntersectsCascade(const CascadeFrustum& frustum, const Core::Maths::Vec4f& world_sphere) noexcept;

    /// Builds finite camera-relative cascades for a direction in which light travels.
    /// Failure leaves output unchanged, allowing callers to publish a disabled value.
    [[nodiscard]] bool           BuildCascadeShadowData(const Cameras::CameraFrameData& camera, const Core::Maths::Vec3f& light_direction, CascadeShadowData* output, const ShadowSettings& settings = {});
} // namespace ZEngine::Rendering::Shadows
