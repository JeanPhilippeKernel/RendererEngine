#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Gameplay/LuaProjectSources.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <fstream>
#include <limits>
#include <utility>

namespace ZEngine::Gameplay
{
    namespace
    {
        template <typename Allocate>
        bool ReadBoundedFile(const std::filesystem::path& path, size_t limit, Allocate allocate)
        {
            if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path)))
            {
                return false;
            }
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            const auto    size = input.tellg();
            if (size <= 0 || static_cast<uint64_t>(size) > limit || static_cast<uint64_t>(size) > static_cast<uint64_t>((std::numeric_limits<std::streamsize>::max)()))
            {
                return false;
            }
            const auto count = static_cast<size_t>(size);
            auto*      bytes = allocate(count);
            return bytes && input.seekg(0) && input.read(bytes, static_cast<std::streamsize>(count)) && input.peek() == std::char_traits<char>::eof() && !input.bad();
        }

        bool ReadIdentity(const std::filesystem::path& path, cstring importer, uuids::uuid& identity)
        {
            namespace VFS                     = Core::VFS;
            auto sidecar                      = path;
            sidecar                          += ".meta";
            std::string             text      = {};
            VFS::StrictMetaFileData metadata  = {};
            if (!ReadBoundedLuaProjectFile(sidecar, VFS::MetaFileIO::MaxFileSize, text) || !VFS::MetaFileIO::ParseStrict({reinterpret_cast<const uint8_t*>(text.data()), text.size()}, &metadata).Succeeded() || std::string_view(metadata.Data.ImporterName) != importer || metadata.Data.SettingsCount)
            {
                return false;
            }
            identity = metadata.Data.AssetUUID;
            return true;
        }
    } // namespace

    bool ReadBoundedLuaProjectFile(const std::filesystem::path& path, size_t limit, std::string& output)
    {
        std::string text = {};
        if (!ReadBoundedFile(path, limit, [&](size_t size) {
                text.resize(size);
                return text.data();
            }))
        {
            return false;
        }
        output = std::move(text);
        return true;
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

    LuaProjectSources ReadLuaProjectSources(const std::filesystem::path& path) noexcept
    {
        LuaProjectSources result = {};
        try
        {
            if (path.extension() != ".zegameplay" || !std::filesystem::is_regular_file(std::filesystem::symlink_status(path)))
            {
                return result;
            }
            result.Catalog.Status = LuaProjectStatus::InvalidManifest;
            std::string text      = {};
            if (!ReadIdentity(path, LuaManifestImporter, result.Catalog.ManifestUUID) || !ReadBoundedLuaProjectFile(path, MaxLuaManifestBytes, text) || !ParseLuaBehaviorManifest({reinterpret_cast<const uint8_t*>(text.data()), text.size()}, result.Catalog.Manifest))
            {
                return result;
            }

            result.Catalog.Status = LuaProjectStatus::InvalidDirectory;
            size_t     count      = 0;
            const auto folder     = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
            for (const auto& file : std::filesystem::directory_iterator(folder))
            {
                if (++count > MaxLuaProjectEntries)
                {
                    return result;
                }
                uuids::uuid identity = {};
                if (file.path().extension() != ".lua" || !ReadIdentity(file.path(), LuaScriptImporter, identity))
                {
                    continue;
                }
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
                        status = LuaProjectScriptStatus::Ambiguous;
                        source = {};
                    }
                    else
                    {
                        if (!result.Storage.m_memory)
                        {
                            result.Storage.Initialize(MaxLuaBehaviors * MaxLuaSourceBytes, 0, "LuaProjectSources");
                        }
                        char*                  data = nullptr;
                        size_t                 size = 0;
                        const bool             read = result.Storage.m_memory && ReadBoundedFile(file.path(), MaxLuaSourceBytes, [&](size_t count) {
                                              size = count;
                                              data = static_cast<char*>(result.Storage.AllocateNoZero(count, alignof(char)));
                                              return data;
                                                      });
                        const std::string_view text = read ? std::string_view(data, size) : std::string_view{};
                        if (IsLuaSourceText(text))
                        {
                            source = text;
                            status = LuaProjectScriptStatus::Available;
                        }
                        else
                        {
                            status = LuaProjectScriptStatus::Invalid;
                            source = {};
                        }
                    }
                }
            }
            result.Catalog.Status = LuaProjectStatus::Loaded;
        }
        catch (...)
        {
            // Status already identifies the bounded operation that failed.
        }
        return result;
    }
} // namespace ZEngine::Gameplay
