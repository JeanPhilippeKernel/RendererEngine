#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <cstdint>

namespace ZEngine::Rendering::Shadows
{
    inline constexpr uint32_t CascadeCount        = 4;
    inline constexpr uint32_t CascadeResolution   = 2048;

    inline constexpr uint32_t CascadePaddingWords = 3;
    inline constexpr size_t   CascadeDataGpuBytes = 288;

    /// GPU layout shared by both lighting passes. A zero count disables shadows.
    struct CascadeShadowData
    {
        Core::Containers::FixedArray<Core::Maths::Mat4f, CascadeCount> LightViewProjection = {};
        Core::Maths::Vec4f                                             Splits              = {};
        uint32_t                                                       Count               = 0;
        Core::Containers::FixedArray<uint32_t, CascadePaddingWords>    Padding             = {};
    };
    static_assert(sizeof(CascadeShadowData) == CascadeDataGpuBytes);

    /// Builds finite camera-relative cascades for a direction in which light travels.
    /// Failure leaves output unchanged, allowing callers to publish a disabled value.
    [[nodiscard]] bool BuildCascadeShadowData(const Cameras::CameraFrameData& camera, const Core::Maths::Vec3f& light_direction, CascadeShadowData* output);
} // namespace ZEngine::Rendering::Shadows
