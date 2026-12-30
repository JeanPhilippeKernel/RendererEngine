#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Hash/SHA256.h>
#include <ZEngine/Rendering/Meshes/Mesh.h>
#include <ZEngine/Rendering/Textures/Texture.h>
#include <uuid.h>
#include <array>
#include <bit>
#include <cstdint>

namespace ZEngine::Rendering::Meshes
{
    /// Expected CPU material identity and exact shader/texture-handle values.
    /// Texture image contents need a separate retained-version proof.
    struct RetainedMaterialBinding
    {
        uuids::uuid           UUID                                             = {};
        uint64_t              CpuVersion                                       = 0;
        Core::Hash::Digest256 Fingerprint                                      = {};
        bool                  operator==(const RetainedMaterialBinding&) const = default;
    };

    /// Hash semantic fields only; never include struct padding or pointer values.
    [[nodiscard]] inline bool FingerprintMaterialBinding(const MeshMaterial& material, const std::array<Textures::TextureHandle, 5>& textures, Core::Hash::Digest256* output) noexcept
    {
        if (!output)
        {
            return false;
        }
        Core::Containers::FixedArray<uint8_t, 204> bytes    = {};
        size_t                                     offset   = 0;
        const auto                                 append32 = [&](uint32_t value) {
            for (uint32_t i = 0; i < 4; ++i)
            {
                bytes[offset++] = static_cast<uint8_t>(value >> (8 * i));
            }
        };
        const auto append64 = [&](uint64_t value) {
            for (uint32_t i = 0; i < 8; ++i)
            {
                bytes[offset++] = static_cast<uint8_t>(value >> (8 * i));
            }
        };
        const Core::Maths::Vec4f* vectors[] = {&material.AmbientColor, &material.EmissiveColor, &material.AlbedoColor, &material.SpecularColor, &material.RoughnessColor, &material.Factors};
        for (const auto* vector : vectors)
        {
            for (uint32_t axis = 0; axis < 4; ++axis)
            {
                append32(std::bit_cast<uint32_t>((*vector)[axis]));
            }
        }
        const uint32_t maps[] = {material.AlbedoMap, material.EmissiveMap, material.NormalMap, material.OpacityMap, material.SpecularMap};
        for (const auto map : maps)
        {
            append32(map);
        }
        append32(static_cast<uint32_t>(material.AlphaMode));
        append32(static_cast<uint32_t>(material.Shading));
        for (const auto& texture : textures)
        {
            append64(texture.Index);
            append64(texture.Generation);
        }
        Core::Hash::SHA256 hash = {};
        return hash.Update({bytes.data(), offset}).Succeeded() && hash.Finalize(output).Succeeded();
    }
} // namespace ZEngine::Rendering::Meshes
