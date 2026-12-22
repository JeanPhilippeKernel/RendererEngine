#include <Tetragrama/EditorLuaAuthoring.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSFileIO.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <random>

namespace Tetragrama
{
    namespace VFS                                                                                = ZEngine::Core::VFS;
    namespace Gameplay                                                                           = ZEngine::Gameplay;

    static constexpr int                                       JsonIndentWidth                   = 2;
    static constexpr size_t                                    PublishedFileCapacity             = 3;
    static constexpr size_t                                    NewCatalogFileCount               = 2;
    static constexpr char                                      InvalidScriptFilenameCharacters[] = "/\\:\0";

    static constexpr cstring                                   GameplayFolder                    = "/Assets/Gameplay";
    static constexpr cstring                                   ManifestPath                      = Gameplay::DefaultLuaManifestPath;
    static constexpr std::string_view                          ComponentTag                      = "--[[zengine-component\n";
    static constexpr std::string_view                          StarterScript                     = R"lua(-- Define the behavior of the attached Actor.
return {
    on_create = function(self)
    end,

    on_update = function(self, dt)
    end,

    on_fixed_update = function(self, dt)
    end,

    on_reload = function(self)
    end,

    on_destroy = function(self)
    end,
}
)lua";

    static ZEngine::Core::Containers::ArrayView<const uint8_t> Bytes(std::string_view text)
    {
        return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
    }

    static std::string NewSidecar(std::string_view uuid, cstring importer)
    {
        return nlohmann::json{
               {    "uuid",                    uuid},
               {"importer",                importer},
               {"settings", nlohmann::json::array()}
        }
                   .dump(JsonIndentWidth) +
               '\n';
    }

    static std::string NewLuaAssetIdentity()
    {
        std::random_device           random = {};
        std::mt19937                 generator(random());
        uuids::uuid_random_generator uuid(generator);
        return uuids::to_string(uuid());
    }

    static std::string ReadBounded(VFS::IVFSContext& vfs, const VFS::VFSPath& file, size_t limit)
    {
        std::string text = {};
        if (!Gameplay::ReadBoundedLuaProjectFile(vfs, file, limit, text))
        {
            return {};
        }
        return text;
    }

    // Read data from a leading Lua comment, never by running the script.
    static bool ReadComponentHeader(std::string_view source, std::string& name, nlohmann::json& fields)
    {
        if (!source.starts_with("--[[zengine-component"))
        {
            return false;
        }
        const auto line = source.find('\n');
        if (line == source.npos || (source.substr(0, line + 1) != ComponentTag && source.substr(0, line) != "--[[zengine-component\r"))
        {
            return false;
        }
        source.remove_prefix(line + 1);
        const auto end = source.find("]]");
        if (end == source.npos || end > Gameplay::MaxLuaManifestBytes)
        {
            return false;
        }
        fields = nlohmann::json::parse(source.substr(0, end));
        if (!fields.is_object() || !fields.contains("name") || !fields["name"].is_string())
        {
            return false;
        }
        name = fields["name"].get<std::string>();
        fields.erase("name");
        return Gameplay::IsBehaviorName(name) && fields.size() == static_cast<size_t>(fields.contains("actor_refs")) + static_cast<size_t>(fields.contains("number_params"));
    }

    struct LuaComponentDiscovery
    {
        VFS::IVFSContext*           Vfs     = nullptr;
        VFS::VFSPath                Folder  = {};
        LuaComponentSources*        Scripts = nullptr;

        static VFS::VFSResult<void> Visit(void* opaque, const VFS::VFSRootEntry& file)
        {
            auto&                  discovery = *static_cast<LuaComponentDiscovery*>(opaque);
            const std::string_view filename{file.Path.CStr(), file.Path.Length()};
            if (file.Stat.IsDirectory || !filename.ends_with(".lua"))
            {
                return VFS::VFSResult<void>::Ok();
            }
            try
            {
                const auto path = discovery.Folder.Append(file.Path.CStr());
                if (path.Failed())
                {
                    return VFS::VFSResult<void>::Fail(path.Error());
                }
                LuaComponentSource entry = {};
                nlohmann::json     fields;
                std::string        name = {};
                const auto         text = ReadBounded(*discovery.Vfs, path.Value(), Gameplay::MaxLuaSourceBytes);
                if (Gameplay::IsLuaSourceText(text) && ReadComponentHeader(text, name, fields))
                {
                    if (ZEngine::Helpers::secure_memcpy(entry.Name.data(), entry.Name.size(), name.data(), name.size()) != ZEngine::Helpers::MEMORY_OP_SUCCESS)
                    {
                        return VFS::VFSResult<void>::Fail(VFS::VFSError::SizeLimitExceeded);
                    }
                    entry.Path = path.Value();
                    if (!discovery.Scripts->Add(std::move(entry)))
                    {
                        return VFS::VFSResult<void>::Fail(VFS::VFSError::SizeLimitExceeded);
                    }
                }
            }
            catch (const nlohmann::json::exception&)
            {
                // An incomplete edit in one script must not hide the rest.
            }
            return VFS::VFSResult<void>::Ok();
        }
    };

    LuaComponentSources DiscoverLuaComponents(VFS::IVFSContext& vfs) noexcept
    {
        try
        {
            const auto            folder = VFS::VFSPath::Parse(GameplayFolder);
            VFS::VFSReadRootLease root   = {};
            if (folder.Failed() || vfs.AcquireReadRoot(folder.Value(), &root).Failed())
            {
                return {};
            }
            LuaComponentSources   scripts          = {};
            LuaComponentDiscovery discovery        = {&vfs, folder.Value(), &scripts};
            uint8_t               buffer[ZKilo(4)] = {};
            if (root.VisitRoot(Gameplay::MaxLuaProjectEntries, {buffer, sizeof(buffer)}, LuaComponentDiscovery::Visit, &discovery).Failed())
            {
                return {};
            }
            std::sort(scripts.begin(), scripts.end(), [](const auto& a, const auto& b) { return a.Path < b.Path; });
            return scripts;
        }
        catch (...)
        {
            return {};
        }
    }

    static cstring EditDeclaration(nlohmann::json& document, const LuaAuthoringEdit& edit)
    {
        if (!Gameplay::IsBehaviorName(edit.Name))
        {
            return "Use a lowercase declaration name, such as move or pickup_radius.";
        }
        const auto name = std::string(edit.Name);
        if (edit.Operation == LuaAuthoringOperation::SetAction)
        {
            if (Gameplay::ParseLuaKey(edit.PositiveKey) == Gameplay::LuaKey::Unbound || (!edit.NegativeKey.empty() && (Gameplay::ParseLuaKey(edit.NegativeKey) == Gameplay::LuaKey::Unbound || edit.PositiveKey == edit.NegativeKey)))
            {
                return "Use A-Z, Left, Right, Up, Down, or Space; axis keys must differ.";
            }
            document["actions"][name] = edit.NegativeKey.empty() ? nlohmann::json(edit.PositiveKey) : nlohmann::json::array({edit.NegativeKey, edit.PositiveKey});
            return nullptr;
        }

        auto&      behaviors = document["behaviors"];
        const auto behavior  = behaviors.find(std::string(edit.Behavior));
        if (behavior == behaviors.end())
        {
            return "Attach a declared behavior before editing its fields.";
        }
        if (edit.Operation == LuaAuthoringOperation::AddReference)
        {
            auto& refs = (*behavior)["actor_refs"];
            if (std::find(refs.begin(), refs.end(), name) != refs.end())
            {
                return "That Actor reference already exists.";
            }
            refs.push_back(name);
        }
        else if (edit.Operation == LuaAuthoringOperation::SetNumber)
        {
            if (!std::isfinite(edit.Min) || !std::isfinite(edit.Max) || !std::isfinite(edit.Default) || !(edit.Min < edit.Max && edit.Min <= edit.Default && edit.Default <= edit.Max))
            {
                return "Enter a finite minimum and maximum, and a default within that range.";
            }
            (*behavior)["number_params"][name] = {
                {"default", edit.Default},
                {    "min",     edit.Min},
                {    "max",     edit.Max}
            };
        }
        return nullptr;
    }

    struct LuaAssetEdit
    {
        std::string  Identity = {};
        std::string  Text     = {};
        VFS::VFSPath Script   = {};
        VFS::VFSPath Metadata = {};
    };

    static cstring CreateLuaBehavior(nlohmann::json& document, const LuaAuthoringEdit& edit, LuaAssetEdit& asset)
    {
        auto& behaviors = document["behaviors"];
        if (behaviors.contains(std::string(edit.Behavior)))
        {
            return "That Lua behavior already exists. Choose it from the behavior list.";
        }
        asset.Identity                        = NewLuaAssetIdentity();
        behaviors[std::string(edit.Behavior)] = {
            {"script", asset.Identity}
        };
        const auto path = std::string(GameplayFolder) + "/" + std::string(edit.Behavior) + ".lua";
        asset.Script    = VFS::VFSPath::Parse(path.c_str()).Value();
        asset.Metadata  = VFS::MetaFileIO::MetaPathFor(asset.Script).Value();
        asset.Text      = std::string(ComponentTag) +
                          nlohmann::json{
                          {"name", edit.Behavior}
        }
                              .dump(JsonIndentWidth) +
                          "\n]]\n\n" + std::string(StarterScript);
        return nullptr;
    }

    static cstring RegisterLuaScript(VFS::IVFSContext& vfs, nlohmann::json& document, const LuaAuthoringEdit& edit, LuaAssetEdit& asset)
    {
        const std::string prefix = std::string(GameplayFolder) + '/';
        const auto        path   = edit.ScriptPath;
        if (!path.starts_with(prefix) || !path.ends_with(".lua"))
        {
            return "Attach a .lua component from Assets/Gameplay.";
        }
        const auto filename = path.substr(prefix.size());
        if (filename.find_first_of(std::string_view(InvalidScriptFilenameCharacters, sizeof(InvalidScriptFilenameCharacters) - 1)) != filename.npos || filename == ".lua")
        {
            return "Choose a script directly inside Assets/Gameplay.";
        }
        const auto parsed = VFS::VFSPath::Parse(path.data(), path.size());
        if (parsed.Failed())
        {
            return "Invalid script asset path.";
        }
        asset.Script             = parsed.Value();
        const auto metadata_path = VFS::MetaFileIO::MetaPathFor(asset.Script);
        if (metadata_path.Failed())
        {
            return "The script asset path is too long for its UUID sidecar.";
        }
        asset.Metadata                     = metadata_path.Value();
        VFS::VFSReadRootLease root         = {};
        const auto            folder       = VFS::VFSPath::Parse(GameplayFolder);
        const auto            sidecar_name = asset.Metadata.Filename();
        const auto            sidecar      = VFS::VFSRelativePath::Parse(sidecar_name.Data, sidecar_name.Length);
        if (folder.Failed() || sidecar.Failed() || vfs.AcquireReadRoot(folder.Value(), &root).Failed())
        {
            return "Could not inspect the gameplay folder.";
        }
        std::string    name;
        nlohmann::json fields;
        const auto     script = ReadBounded(vfs, asset.Script, Gameplay::MaxLuaSourceBytes);
        if (!Gameplay::IsLuaSourceText(script) || !ReadComponentHeader(script, name, fields) || (!edit.Behavior.empty() && edit.Behavior != name))
        {
            return "The script needs a valid zengine-component header.";
        }
        auto&      behaviors    = document["behaviors"];
        const auto sidecar_stat = root.Stat(sidecar.Value());
        if (sidecar_stat.Succeeded())
        {
            VFS::StrictMetaFileData data     = {};
            const auto              metadata = ReadBounded(vfs, asset.Metadata, VFS::MetaFileIO::MaxFileSize);
            if (VFS::MetaFileIO::ParseStrict(Bytes(metadata), &data).Failed() || std::string_view(data.Data.ImporterName) != Gameplay::LuaScriptImporter || data.Data.SettingsCount)
            {
                return "The script has an invalid UUID sidecar.";
            }
            fields["script"] = uuids::to_string(data.Data.AssetUUID);
        }
        else if (sidecar_stat.Error() == VFS::VFSError::NotFound)
        {
            asset.Identity   = NewLuaAssetIdentity();
            fields["script"] = asset.Identity;
        }
        else
        {
            return "The script UUID sidecar could not be inspected.";
        }
        for (const auto& [key, value] : behaviors.items())
        {
            if ((key == name) != (value["script"] == fields["script"]))
            {
                return "Script component name or UUID collides with an existing registration.";
            }
        }
        behaviors[name] = std::move(fields);
        return nullptr;
    }

    static cstring SynchronizeLuaScripts(VFS::IVFSContext& vfs, nlohmann::json& document, const VFS::VFSPath& manifest)
    {
        const auto sources = Gameplay::ReadLuaProjectSources(vfs, manifest);
        for (size_t i = 0; i < sources.Catalog.Manifest.Count; ++i)
        {
            const auto name = std::string_view(sources.Catalog.Manifest.Behaviors[i].Name.data());
            const auto text = sources.Find(sources.Catalog.ManifestUUID, name);
            if (!text.starts_with("--[[zengine-component"))
            {
                continue; // Older authored manifests still own their field schemas.
            }
            std::string    declared;
            nlohmann::json fields;
            if (!ReadComponentHeader(text, declared, fields) || name != declared)
            {
                return "A script component has an invalid header or changed its component ID.";
            }
            auto& current    = document["behaviors"][std::string(name)];
            fields["script"] = current["script"];
            current          = std::move(fields);
        }
        return nullptr;
    }

    struct LuaPublication
    {
        VFS::VFSPath     Manifest             = {};
        VFS::VFSPath     ManifestMeta         = {};
        VFS::VFSPath     Script               = {};
        VFS::VFSPath     ScriptMeta           = {};
        std::string_view Original             = {};
        std::string_view Candidate            = {};
        std::string_view ScriptText           = {};
        std::string_view ScriptMetadata       = {};
        std::string_view ManifestMetadata     = {};
        bool             Existing             = false;
        bool             CreateScript         = false;
        bool             CreateScriptMetadata = false;
    };

    static cstring PublishLuaEdit(VFS::IVFSContext& vfs, const LuaPublication& edit)
    {
        // The catalog is committed last; rollback only files this edit created.
        if (edit.Existing && ReadBounded(vfs, edit.Manifest, Gameplay::MaxLuaManifestBytes) != edit.Original)
        {
            return "The gameplay catalog changed on disk. Refresh and try again.";
        }
        struct PublishedFiles
        {
            VFS::IVFSContext*                                                                 Files = nullptr;
            ZEngine::Core::Containers::FixedArray<const VFS::VFSPath*, PublishedFileCapacity> Paths = {};
            size_t                                                                            Count = 0;
            bool                                                                              Keep  = false;

            ~PublishedFiles()
            {
                if (!Keep)
                {
                    while (Count)
                    {
                        if (Files->Remove(*Paths[--Count]).Failed())
                        {
                            ZENGINE_CORE_WARN("[Lua Authoring] Could not remove an incomplete gameplay asset: {}", Paths[Count]->CStr())
                        }
                    }
                }
            }

            bool Add(const VFS::VFSPath& path, std::string_view text)
            {
                if (Count == Paths.size() || VFS::WriteFileAtomically(*Files, path, Bytes(text), VFS::AtomicWriteMode::NoReplace).Failed())
                {
                    return false;
                }
                Paths[Count++] = &path;
                return true;
            }
        } published{.Files = &vfs};
        if ((edit.CreateScript && !published.Add(edit.Script, edit.ScriptText)) || (edit.CreateScriptMetadata && !published.Add(edit.ScriptMeta, edit.ScriptMetadata)) || (!edit.Existing && !published.Add(edit.ManifestMeta, edit.ManifestMetadata)))
        {
            return "Could not create the Lua assets. Check for existing files or write permissions.";
        }
        if (VFS::WriteFileAtomically(vfs, edit.Manifest, Bytes(edit.Candidate), edit.Existing ? VFS::AtomicWriteMode::Replace : VFS::AtomicWriteMode::NoReplace).Failed())
        {
            return "Could not save the gameplay manifest.";
        }
        published.Keep = true;
        return nullptr;
    }

    cstring ApplyLuaAuthoringEdit(VFS::IVFSContext& vfs, const LuaAuthoringEdit& edit) noexcept
    {
        try
        {
            const bool create = edit.Operation == LuaAuthoringOperation::CreateBehavior;
            const bool attach = edit.Operation == LuaAuthoringOperation::RegisterScript;
            const bool sync   = edit.Operation == LuaAuthoringOperation::SyncScripts;
            if (create && !Gameplay::IsBehaviorName(edit.Behavior))
            {
                return "Enter a lowercase behavior name, such as collect.pickup.";
            }
            const auto            folder        = VFS::VFSPath::Parse(GameplayFolder).Value();
            VFS::VFSReadRootLease folder_root   = {};
            const auto            folder_result = vfs.AcquireReadRoot(folder, &folder_root);
            if (folder_result.Failed() && folder_result.Error() != VFS::VFSError::NotFound)
            {
                return "Assets/Gameplay must be a project directory, not a link or file.";
            }
            const auto manifest      = VFS::VFSPath::Parse(ManifestPath).Value();
            const auto manifest_meta = VFS::MetaFileIO::MetaPathFor(manifest).Value();
            bool       existing      = false;
            bool       has_metadata  = false;
            if (folder_result.Succeeded())
            {
                const auto manifest_name = VFS::VFSRelativePath::Parse("gameplay.zegameplay").Value();
                const auto meta_name     = VFS::VFSRelativePath::Parse("gameplay.zegameplay.meta").Value();
                const auto manifest_stat = folder_root.Stat(manifest_name);
                const auto meta_stat     = folder_root.Stat(meta_name);
                if ((manifest_stat.Failed() && manifest_stat.Error() != VFS::VFSError::NotFound) || (meta_stat.Failed() && meta_stat.Error() != VFS::VFSError::NotFound))
                {
                    return "The gameplay catalog or its UUID sidecar could not be inspected.";
                }
                existing     = manifest_stat.Succeeded();
                has_metadata = meta_stat.Succeeded();
            }
            if (existing != has_metadata)
            {
                return "The manifest and its .meta must both exist or both be absent.";
            }
            nlohmann::json document;
            std::string    original;
            const auto     read_manifest = [&]() -> std::string { return ReadBounded(vfs, manifest, Gameplay::MaxLuaManifestBytes); };
            if (existing)
            {
                const auto catalog = Gameplay::ReadLuaProjectSources(vfs, manifest).Catalog;
                if (const auto* error = catalog.CatalogError())
                {
                    return error;
                }
                original                               = read_manifest();
                Gameplay::LuaBehaviorManifest verified = {};
                if (!Gameplay::ParseLuaBehaviorManifest(Bytes(original), verified))
                {
                    return "The gameplay manifest changed or could not be read.";
                }
                document = nlohmann::json::parse(original);
                if (document["version"] != Gameplay::LuaManifestStructuredVersion)
                {
                    if (sync)
                    {
                        return nullptr;
                    }
                    return "This catalog uses a legacy format; editor authoring requires manifest version 3.";
                }
            }
            else if (sync)
            {
                return nullptr;
            }
            else if (create || attach)
            {
                document = {
                    {  "version", Gameplay::LuaManifestStructuredVersion},
                    {"behaviors",               nlohmann::json::object()},
                    {  "actions",               nlohmann::json::object()}
                };
            }
            else
            {
                return "Create a Lua behavior before editing the gameplay catalog.";
            }

            LuaAssetEdit asset      = {};
            cstring      edit_error = nullptr;
            if (create)
            {
                edit_error = CreateLuaBehavior(document, edit, asset);
            }
            else if (attach)
            {
                edit_error = RegisterLuaScript(vfs, document, edit, asset);
            }
            else if (sync)
            {
                edit_error = SynchronizeLuaScripts(vfs, document, manifest);
            }
            else
            {
                edit_error = EditDeclaration(document, edit);
            }
            if (edit_error)
            {
                return edit_error;
            }

            if ((create || attach) && folder_result.Succeeded())
            {
                const size_t additions        = (existing ? 0u : NewCatalogFileCount) + (create ? 1u : 0u) + (asset.Identity.empty() ? 0u : 1u);
                uint8_t      buffer[ZKilo(4)] = {};
                if (additions > Gameplay::MaxLuaProjectEntries || folder_root.VisitRoot(Gameplay::MaxLuaProjectEntries - additions, {buffer, sizeof(buffer)}, +[](void*, const VFS::VFSRootEntry&) { return VFS::VFSResult<void>::Ok(); }, nullptr).Failed())
                {
                    return "The gameplay directory could not be inspected or has reached its asset limit.";
                }
            }

            const auto candidate = document.dump(JsonIndentWidth) + '\n';
            if (existing && (candidate == original || (sync && document == nlohmann::json::parse(original))))
            {
                return nullptr;
            }
            Gameplay::LuaBehaviorManifest validated = {};
            if (!Gameplay::ParseLuaBehaviorManifest(Bytes(candidate), validated))
            {
                return "The edit exceeds a gameplay catalog limit or has an invalid declaration.";
            }

            if (vfs.CreateDir(folder).Failed())
            {
                return "Could not create or open Assets/Gameplay for writing.";
            }
            std::string manifest_metadata, script_metadata;
            if (!asset.Identity.empty())
            {
                script_metadata = NewSidecar(asset.Identity, Gameplay::LuaScriptImporter);
            }
            if (!existing)
            {
                manifest_metadata = NewSidecar(NewLuaAssetIdentity(), Gameplay::LuaManifestImporter);
            }

            return PublishLuaEdit(vfs, {.Manifest = manifest, .ManifestMeta = manifest_meta, .Script = asset.Script, .ScriptMeta = asset.Metadata, .Original = original, .Candidate = candidate, .ScriptText = asset.Text, .ScriptMetadata = script_metadata, .ManifestMetadata = manifest_metadata, .Existing = existing, .CreateScript = create, .CreateScriptMetadata = !asset.Identity.empty()});
        }
        catch (...)
        {
            return "Could not read or write the project gameplay files.";
        }
    }
} // namespace Tetragrama
