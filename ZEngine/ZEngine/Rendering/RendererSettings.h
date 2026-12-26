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
    struct FxaaSettings
    {
        static constexpr float DefaultEdgeThreshold        = 0.125f;
        static constexpr float DefaultMinimumEdgeThreshold = 0.03125f;
        float                  EdgeThreshold               = DefaultEdgeThreshold;
        float                  MinimumEdgeThreshold        = DefaultMinimumEdgeThreshold;
    };

    struct RendererSettings
    {
        FxaaSettings Fxaa             = {};
        AntiAliasing AntiAliasingMode = AntiAliasing::None;
    };

    [[nodiscard]] bool ValidRendererSettings(const RendererSettings& settings);
    // Invalid or future settings leave the caller's settings untouched.
    [[nodiscard]] bool ParseRendererSettings(Core::Containers::ArrayView<const uint8_t> bytes, RendererSettings* output);
    [[nodiscard]] bool ReadRendererSettingsObject(Core::Serialization::JSONReader& reader, Core::Containers::ArrayView<char> scratch, RendererSettings* output);
    [[nodiscard]] bool WriteRendererSettingsObject(Core::Serialization::CanonicalJSONWriter& writer, const RendererSettings& settings);
    // Writes into caller-owned storage; failure leaves size untouched.
    [[nodiscard]] bool SerializeRendererSettings(const RendererSettings& settings, Core::Containers::ArrayView<char> buffer, size_t* size);
} // namespace ZEngine::Rendering
