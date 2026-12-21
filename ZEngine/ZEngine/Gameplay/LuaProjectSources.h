#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <filesystem>
#include <string>

namespace ZEngine::Gameplay
{
    inline constexpr size_t MaxLuaProjectEntries = 2 * MaxLuaBehaviors + 2;

    enum class LuaProjectStatus : uint8_t
    {
        Unavailable,
        InvalidManifest,
        InvalidDirectory,
        Loaded,
    };

    enum class LuaProjectScriptStatus : uint8_t
    {
        Missing,
        Invalid,
        Ambiguous,
        Available,
    };

    struct LuaProjectCatalog
    {
        LuaBehaviorManifest                                                   Manifest     = {};
        Core::Containers::FixedArray<LuaProjectScriptStatus, MaxLuaBehaviors> Scripts      = {};
        uuids::uuid                                                           ManifestUUID = {};
        LuaProjectStatus                                                      Status       = LuaProjectStatus::Unavailable;

        [[nodiscard]] cstring                                                 BindingError(const uuids::uuid& manifest, std::string_view name) const noexcept;
        [[nodiscard]] cstring                                                 CatalogError() const noexcept;
    };

    struct LuaProjectSources
    {
        // Source views live in this bounded, move-only owner.
        Core::Memory::ArenaAllocator                                    Storage = {};
        LuaProjectCatalog                                               Catalog = {};
        Core::Containers::FixedArray<std::string_view, MaxLuaBehaviors> Text    = {};

        [[nodiscard]] std::string_view                                  Find(const uuids::uuid& manifest, std::string_view name) const noexcept;
    };

    // Bounded desktop prototype: one explicitly selected manifest and sibling
    // .lua assets indexed by strict UUID sidecars. No Lua runs during inspection.
    [[nodiscard]] LuaProjectSources ReadLuaProjectSources(const std::filesystem::path& manifest_path) noexcept;

    // Reject links, empty files, oversized files, short reads and growth during the read.
    // The output is replaced only after a complete, successful read.
    [[nodiscard]] bool              ReadBoundedLuaProjectFile(const std::filesystem::path& path, size_t limit, std::string& output);
} // namespace ZEngine::Gameplay
