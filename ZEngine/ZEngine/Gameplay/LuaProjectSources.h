#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Core/VFS/VFSRelativePath.h>
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <string>

namespace ZEngine::Core::VFS
{
    struct IVFSContext;
}

namespace ZEngine::Gameplay
{
    inline constexpr size_t  MaxLuaProjectEntries   = 2 * MaxLuaBehaviors + 2;
    inline constexpr cstring DefaultLuaManifestPath = "/Assets/Gameplay/gameplay.zegameplay";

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
        Core::Memory::ArenaAllocator                                              Storage = {};
        LuaProjectCatalog                                                         Catalog = {};
        Core::Containers::FixedArray<std::string_view, MaxLuaBehaviors>           Text    = {};
        Core::Containers::FixedArray<Core::VFS::VFSRelativePath, MaxLuaBehaviors> Names   = {};

        [[nodiscard]] std::string_view                                            Find(const uuids::uuid& manifest, std::string_view name) const noexcept;
        [[nodiscard]] std::string_view                                            FindName(const uuids::uuid& manifest, std::string_view name) const noexcept;
    };

    /// Borrowed project filesystem and manifest used during editor Play.
    struct LuaProjectVFS
    {
        Core::VFS::IVFSContext* Context  = nullptr;
        Core::VFS::VFSPath      Manifest = {};
    };

    /// Read a bounded manifest and sibling Lua assets using UUID sidecars.
    /// Source views are owned by the returned object; no Lua executes here.
    [[nodiscard]] LuaProjectSources ReadLuaProjectSources(Core::VFS::IVFSContext& vfs, const Core::VFS::VFSPath& manifest_path) noexcept;

    /// Read a nonempty regular project file within limit bytes through the VFS.
    /// Links, short reads and files that grow during the read are rejected;
    /// output changes only after a complete, successful read.
    [[nodiscard]] bool              ReadBoundedLuaProjectFile(Core::VFS::IVFSContext& vfs, const Core::VFS::VFSPath& path, size_t limit, std::string& output);
} // namespace ZEngine::Gameplay
