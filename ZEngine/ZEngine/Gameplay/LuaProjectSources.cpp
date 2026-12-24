#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSRootLease.h>
#include <ZEngine/Gameplay/LuaProjectSources.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Profiling/Profiling.h>
#include <limits>
#include <utility>

namespace ZEngine::Gameplay
{
    namespace VFS = Core::VFS;

    struct LuaProjectFile
    {
        VFS::VFSReadRootLease* Root = nullptr;
        VFS::IVFSFile*         File = nullptr;

        LuaProjectFile(VFS::VFSReadRootLease& root, VFS::IVFSFile* file) noexcept : Root(&root), File(file) {}
        LuaProjectFile(const LuaProjectFile&)            = delete;
        LuaProjectFile& operator=(const LuaProjectFile&) = delete;

        ~LuaProjectFile()
        {
            if (File)
            {
                Root->Close(File);
            }
        }

        [[nodiscard]] bool Close() noexcept
        {
            auto* file = std::exchange(File, nullptr);
            return Root->CloseChecked(file).Succeeded();
        }
    };

    template <typename Allocate>
    static bool ReadBoundedFile(VFS::VFSReadRootLease& root, const VFS::VFSRelativePath& path, size_t limit, Allocate allocate, const VFS::VFSFileIdentity* expected = nullptr)
    {
        const auto opened = root.Open(path);
        if (opened.Failed() || !opened.Value())
        {
            return false;
        }
        LuaProjectFile file{root, opened.Value()};
        const auto     before   = file.File->Stat();
        const auto     identity = file.File->Identity();
        const auto     named    = root.Identity(path);
        if (before.Failed() || before.Value().IsDirectory || !before.Value().SizeBytes || before.Value().SizeBytes > limit || before.Value().SizeBytes > (std::numeric_limits<size_t>::max)())
        {
            return false;
        }
        if (identity.Failed() || !identity.Value().IsValid() || named.Failed() || named.Value() != identity.Value() || (expected && *expected != identity.Value()))
        {
            return false;
        }
        const auto size  = static_cast<size_t>(before.Value().SizeBytes);
        auto*      bytes = allocate(size);
        if (!bytes)
        {
            return false;
        }
        const auto read           = file.File->ReadAll({reinterpret_cast<uint8_t*>(bytes), size});
        const auto after          = file.File->Stat();
        const auto final_identity = root.Identity(path);
        const bool stable         = read.Succeeded() && read.Value() == size && after.Succeeded() && !after.Value().IsDirectory && after.Value().SizeBytes == before.Value().SizeBytes && after.Value().MTimeNs == before.Value().MTimeNs && final_identity.Succeeded() && final_identity.Value() == identity.Value();
        return file.Close() && stable;
    }

    static bool ReadBoundedText(VFS::VFSReadRootLease& root, const VFS::VFSRelativePath& path, size_t limit, std::string& output)
    {
        std::string text = {};
        if (!ReadBoundedFile(root, path, limit, [&](size_t size) {
                text.resize(size);
                return text.data();
            }))
        {
            return false;
        }
        output = std::move(text);
        return true;
    }

    static bool ReadIdentity(VFS::VFSReadRootLease& root, const VFS::VFSRelativePath& path, cstring importer, uuids::uuid& identity)
    {
        static constexpr char                                 suffix[]     = ".meta";
        Core::Containers::FixedArray<char, VFS::VFS_MAX_PATH> sidecar_name = {};
        if (path.Length() + sizeof(suffix) > sidecar_name.size() || Helpers::secure_memcpy(sidecar_name.data(), sidecar_name.size(), path.CStr(), path.Length()) != Helpers::MEMORY_OP_SUCCESS || Helpers::secure_memcpy(sidecar_name.data() + path.Length(), sidecar_name.size() - path.Length(), suffix, sizeof(suffix)) != Helpers::MEMORY_OP_SUCCESS)
        {
            return false;
        }
        const auto              sidecar  = VFS::VFSRelativePath::Parse(sidecar_name.data());
        std::string             text     = {};
        VFS::StrictMetaFileData metadata = {};
        if (sidecar.Failed() || !ReadBoundedText(root, sidecar.Value(), VFS::MetaFileIO::MaxFileSize, text) || !VFS::MetaFileIO::ParseStrict({reinterpret_cast<const uint8_t*>(text.data()), text.size()}, &metadata).Succeeded() || std::string_view(metadata.Data.ImporterName) != importer || metadata.Data.SettingsCount)
        {
            return false;
        }
        identity = metadata.Data.AssetUUID;
        return true;
    }

    bool ReadBoundedLuaProjectFile(VFS::IVFSContext& vfs, const VFS::VFSPath& path, size_t limit, std::string& output)
    {
        if (!path.IsValid() || path.IsRoot())
        {
            return false;
        }
        VFS::VFSReadRootLease root     = {};
        const auto            name     = path.Filename();
        const auto            relative = VFS::VFSRelativePath::Parse(name.Data, name.Length);
        return relative.Succeeded() && vfs.AcquireReadRoot(path.Parent(), &root).Succeeded() && ReadBoundedText(root, relative.Value(), limit, output);
    }

    cstring LuaProjectCatalog::CatalogError() const noexcept
    {
        switch (Status)
        {
            case LuaProjectStatus::Unavailable:
                return "Gameplay manifest file is missing or inaccessible.";
            case LuaProjectStatus::InvalidManifest:
                return "Gameplay manifest or UUID sidecar is invalid.";
            case LuaProjectStatus::InvalidDirectory:
                return "Gameplay folder could not be read within the prototype asset limit.";
            case LuaProjectStatus::Loaded:
                return nullptr;
        }
        return "Gameplay catalog is unavailable.";
    }

    cstring LuaProjectCatalog::BindingError(const uuids::uuid& manifest, std::string_view name) const noexcept
    {
        if (const auto* error = CatalogError())
        {
            return error;
        }
        if (manifest != ManifestUUID)
        {
            return "Binding points to a different gameplay manifest.";
        }
        const auto* entry = Manifest.Find(name);
        if (!entry)
        {
            return "Behavior is not declared in the project manifest.";
        }
        switch (Scripts[static_cast<size_t>(entry - Manifest.Behaviors.data())])
        {
            case LuaProjectScriptStatus::Missing:
                return "The behavior's script UUID was not found. Check its file and sidecar.";
            case LuaProjectScriptStatus::Invalid:
                return "The behavior's script is unreadable, not Lua source text, or exceeds the size limit.";
            case LuaProjectScriptStatus::Ambiguous:
                return "More than one script claims the behavior's script UUID.";
            case LuaProjectScriptStatus::Available:
                return nullptr;
        }
        return "The behavior's script is unavailable.";
    }

    std::string_view LuaProjectSources::Find(const uuids::uuid& manifest, std::string_view name) const noexcept
    {
        if (Catalog.BindingError(manifest, name))
        {
            return {};
        }
        return Text[static_cast<size_t>(Catalog.Manifest.Find(name) - Catalog.Manifest.Behaviors.data())];
    }

    std::string_view LuaProjectSources::FindName(const uuids::uuid& manifest, std::string_view name) const noexcept
    {
        if (Catalog.BindingError(manifest, name))
        {
            return {};
        }
        const auto& path = Names[static_cast<size_t>(Catalog.Manifest.Find(name) - Catalog.Manifest.Behaviors.data())];
        return {path.CStr(), path.Length()};
    }

    struct LuaProjectVisit
    {
        VFS::VFSReadRootLease*      Root    = nullptr;
        LuaProjectSources*          Sources = nullptr;

        static VFS::VFSResult<void> Visit(void* context, const VFS::VFSRootEntry& entry)
        {
            auto&                  visit = *static_cast<LuaProjectVisit*>(context);
            const std::string_view name{entry.Path.CStr(), entry.Path.Length()};
            if (entry.Stat.IsDirectory || !name.ends_with(".lua"))
            {
                return VFS::VFSResult<void>::Ok();
            }
            uuids::uuid identity = {};
            if (!ReadIdentity(*visit.Root, entry.Path, LuaScriptImporter, identity))
            {
                return VFS::VFSResult<void>::Ok();
            }
            auto& result = *visit.Sources;
            for (size_t i = 0; i < result.Catalog.Manifest.Count; ++i)
            {
                if (result.Catalog.Manifest.Behaviors[i].Script != identity)
                {
                    continue;
                }
                auto& status = result.Catalog.Scripts[i];
                auto& source = result.Text[i];
                if (status != LuaProjectScriptStatus::Missing)
                {
                    status          = LuaProjectScriptStatus::Ambiguous;
                    source          = {};
                    result.Names[i] = {};
                    continue;
                }
                if (!result.Storage.m_memory)
                {
                    result.Storage.Initialize(MaxLuaBehaviors * MaxLuaSourceBytes, 0, "LuaProjectSources");
                }
                char*                  data = nullptr;
                size_t                 size = 0;
                const bool             read = result.Storage.m_memory && ReadBoundedFile(
                                                                             *visit.Root,
                                                                             entry.Path,
                                                                             MaxLuaSourceBytes,
                                                                             [&](size_t count) {
                                                                     size = count;
                                                                     data = static_cast<char*>(result.Storage.AllocateNoZero(count, alignof(char)));
                                                                     return data;
                                                                             },
                                                                             &entry.Identity);
                const std::string_view text = read ? std::string_view(data, size) : std::string_view{};
                if (IsLuaSourceText(text))
                {
                    source          = text;
                    result.Names[i] = entry.Path;
                    status          = LuaProjectScriptStatus::Available;
                }
                else
                {
                    status = LuaProjectScriptStatus::Invalid;
                    source = {};
                }
            }
            return VFS::VFSResult<void>::Ok();
        }
    };

    LuaProjectSources ReadLuaProjectSources(VFS::IVFSContext& vfs, const VFS::VFSPath& path) noexcept
    {
        ZENGINE_PROFILE_SCOPE("Gameplay.Lua.SourceRead");
        LuaProjectSources result = {};
        try
        {
            if (!path.IsValid() || path.IsRoot() || !path.Extension().Equals(".zegameplay"))
            {
                return result;
            }
            VFS::VFSReadRootLease root     = {};
            const auto            name     = path.Filename();
            const auto            relative = VFS::VFSRelativePath::Parse(name.Data, name.Length);
            if (relative.Failed() || vfs.AcquireReadRoot(path.Parent(), &root).Failed())
            {
                return result;
            }
            result.Catalog.Status = LuaProjectStatus::InvalidManifest;
            std::string text      = {};
            if (!ReadIdentity(root, relative.Value(), LuaManifestImporter, result.Catalog.ManifestUUID) || !ReadBoundedText(root, relative.Value(), MaxLuaManifestBytes, text) || !ParseLuaBehaviorManifest({reinterpret_cast<const uint8_t*>(text.data()), text.size()}, result.Catalog.Manifest))
            {
                return result;
            }
            result.Catalog.Status            = LuaProjectStatus::InvalidDirectory;
            uint8_t         buffer[ZKilo(4)] = {};
            LuaProjectVisit visit            = {&root, &result};
            if (root.VisitRoot(MaxLuaProjectEntries, {buffer, sizeof(buffer)}, LuaProjectVisit::Visit, &visit).Failed())
            {
                return result;
            }
            result.Catalog.Status = LuaProjectStatus::Loaded;
        }
        catch (...)
        {
            // Status identifies the bounded operation that failed.
        }
        return result;
    }

} // namespace ZEngine::Gameplay
