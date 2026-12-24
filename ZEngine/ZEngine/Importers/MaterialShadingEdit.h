#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Serialization/CanonicalJSONWriter.h>
#include <ZEngine/Rendering/Materials/MaterialShading.h>

namespace ZEngine::Importers::AssetCodec
{
    /// Preserve every unrelated source byte, including importer provenance.
    /// Validation completes before the first write; the caller owns publication.
    [[nodiscard]] Core::VFS::VFSResult<void> WriteMaterialShadingEdit(Core::Containers::ArrayView<const uint8_t> source, Rendering::Materials::ShadingModel mode, Core::Serialization::JSONWriteFn write, void* context);
} // namespace ZEngine::Importers::AssetCodec
