#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Rendering/AntiAliasing.h>

namespace ZEngine::Core::Serialization
{
    class JSONReader;
    class CanonicalJSONWriter;
} // namespace ZEngine::Core::Serialization

namespace ZEngine::Rendering
{
    enum class FxaaQuality : uint32_t
    {
        Low    = 0,
        Medium = 1,
        High   = 2
    };

    struct FxaaSettings
    {
        static constexpr float DefaultEdgeThreshold                  = 0.125f;
        static constexpr float DefaultMinimumEdgeThreshold           = 0.03125f;
        float                  EdgeThreshold                         = DefaultEdgeThreshold;
        float                  MinimumEdgeThreshold                  = DefaultMinimumEdgeThreshold;
        FxaaQuality            Quality                               = FxaaQuality::Medium;

        [[nodiscard]] bool     operator==(const FxaaSettings&) const = default;
    };

    struct TaaSettings
    {
        static constexpr float    DefaultHistoryWeight                 = 0.9f;
        static constexpr float    MaximumHistoryWeight                 = 0.99f;
        static constexpr uint32_t DefaultJitterSamples                 = 8;
        static constexpr uint32_t MaximumJitterSamples                 = 64;
        static constexpr float    DefaultCutDistanceNearMultiplier     = 100.f;
        static constexpr float    MaximumCutDistanceNearMultiplier     = 10000.f;
        static constexpr float    DefaultCutRotationDegrees            = 45.f;
        float                     HistoryWeight                        = DefaultHistoryWeight;
        float                     JitterScale                          = 1.f;
        float                     Sharpness                            = 0.f;
        uint32_t                  JitterSamples                        = DefaultJitterSamples;
        float                     CutDistanceNearMultiplier            = DefaultCutDistanceNearMultiplier;
        float                     CutRotationDegrees                   = DefaultCutRotationDegrees;

        [[nodiscard]] bool        operator==(const TaaSettings&) const = default;
    };

    struct ShadowSettings
    {
        static constexpr float MinimumDistance                         = 1.f;
        static constexpr float MaximumDistance                         = 10000.f;
        static constexpr float MaximumCasterExtension                  = 10000.f;
        float                  Distance                                = 200.f;
        float                  CasterExtension                         = 100.f;
        [[nodiscard]] bool     operator==(const ShadowSettings&) const = default;
    };

    struct RendererSettings
    {
        FxaaSettings       Fxaa                                      = {};
        TaaSettings        Taa                                       = {};
        AntiAliasing       AntiAliasingMode                          = AntiAliasing::None;
        ShadowSettings     Shadows                                   = {};

        [[nodiscard]] bool operator==(const RendererSettings&) const = default;
    };

    [[nodiscard]] bool ValidRendererSettings(const RendererSettings& settings);
    // Invalid or future settings leave the caller's settings untouched.
    [[nodiscard]] bool ParseRendererSettings(Core::Containers::ArrayView<const uint8_t> bytes, RendererSettings* output);
    [[nodiscard]] bool ReadRendererSettingsObject(Core::Serialization::JSONReader& reader, Core::Containers::ArrayView<char> scratch, RendererSettings* output);
    [[nodiscard]] bool WriteRendererSettingsObject(Core::Serialization::CanonicalJSONWriter& writer, const RendererSettings& settings);
    // Writes into caller-owned storage; failure leaves size untouched.
    [[nodiscard]] bool SerializeRendererSettings(const RendererSettings& settings, Core::Containers::ArrayView<char> buffer, size_t* size);
} // namespace ZEngine::Rendering
