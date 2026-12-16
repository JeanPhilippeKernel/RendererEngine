#include <ZEngine/Core/Hash/SHA256.h>
#include <ZEngine/Core/VFS/Meta/AssetMetaFingerprint.h>
#include <cstring>

namespace ZEngine::Core::VFS
{
    namespace
    {
        bool AddString(Core::Hash::SHA256& hash, const char* text, size_t capacity)
        {
            const auto* end = static_cast<const char*>(std::memchr(text, '\0', capacity));
            if (!end)
            {
                return false;
            }
            const size_t  length   = static_cast<size_t>(end - text);
            const uint8_t prefix[] = {static_cast<uint8_t>(length), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length >> 16), static_cast<uint8_t>(length >> 24)};
            return hash.Update({prefix, sizeof(prefix)}).Succeeded() && hash.Update({reinterpret_cast<const uint8_t*>(text), length}).Succeeded();
        }
    } // namespace

    bool FingerprintAssetImportSettings(const MetaFileData& data, std::array<uint8_t, 32>* output) noexcept
    {
        if (!output || data.SettingsCount > META_MAX_SETTINGS)
        {
            return false;
        }
        Core::Hash::SHA256 hash  = {};
        const uint8_t      count = static_cast<uint8_t>(data.SettingsCount);
        if (!AddString(hash, data.SourcePath, sizeof(data.SourcePath)) || hash.Update({&count, sizeof(count)}).Failed())
        {
            return false;
        }
        for (uint32_t i = 0; i < data.SettingsCount; ++i)
        {
            if (!AddString(hash, data.Settings[i].Key, sizeof(data.Settings[i].Key)) || !AddString(hash, data.Settings[i].Value, sizeof(data.Settings[i].Value)))
            {
                return false;
            }
        }
        Core::Hash::Digest256 digest = {};
        if (hash.Finalize(&digest).Failed())
        {
            return false;
        }
        std::array<uint8_t, 32> result = {};
        for (size_t i = 0; i < result.size(); ++i)
        {
            result[i] = digest.Bytes[i];
        }
        *output = result;
        return true;
    }
} // namespace ZEngine::Core::VFS
