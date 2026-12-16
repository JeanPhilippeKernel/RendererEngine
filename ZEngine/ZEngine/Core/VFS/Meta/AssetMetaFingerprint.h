#pragma once
#include <ZEngine/Core/VFS/Meta/MetaFileData.h>
#include <array>

namespace ZEngine::Core::VFS
{
    // Fingerprints the materialized source path and ordered importer settings.
    // It detects changes; it does not prove that a cache was built from them.
    // Invalid or unterminated input leaves output untouched.
    [[nodiscard]] bool FingerprintAssetImportSettings(const MetaFileData&, std::array<uint8_t, 32>* output) noexcept;
} // namespace ZEngine::Core::VFS
