#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/UnorderedHashMap.h>
#include <ZEngine/Core/VFS/IVFSFile.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSRelativePath.h>
#include <ZEngine/Helpers/Filesystem.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/SerializerCommonHelper.h>
#include <ZEngine/Helpers/UTF8.h>
#include <ZEngine/Importers/AssetCodec.h>
#include <ZEngine/Importers/MaterialAssetDocument.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <uuid.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace uuids;
using namespace ZEngine::Helpers;
using namespace ZEngine::Core::Containers;
using namespace ZEngine::Core::Maths;
using namespace ZEngine::Core::VFS;
using ZEngine::Core::VFS::VFSError;
using ZEngine::Core::VFS::VFSPath;
using ZEngine::Core::VFS::VFSResult;

namespace ZEngine::Importers::AssetCodec
{
    static constexpr std::string_view ProjectSourcePrefix = Core::VFS::VFS_PROJECT_SOURCE_PREFIX;

    static std::string                PathUTF8(const std::filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return {text.begin(), text.end()};
    }

    std::string SourceProvenancePath(std::string_view workspace, std::string_view source)
    {
        std::error_code error;
        const auto      root_input   = Helpers::PathFromUTF8(workspace);
        const auto      source_input = Helpers::PathFromUTF8(source);
        if (!root_input.is_absolute() || !source_input.is_absolute())
        {
            return std::string(source);
        }
        const auto root = std::filesystem::weakly_canonical(root_input, error);
        if (error)
        {
            return std::string(source);
        }
        const auto resolved = std::filesystem::weakly_canonical(source_input, error);
        if (error)
        {
            return std::string(source);
        }
        const auto relative = PathUTF8(resolved.lexically_relative(root));
        if (Core::VFS::VFSRelativePath::Validate(relative.data(), relative.size()).Failed())
        {
            return std::string(source);
        }
        return std::string(ProjectSourcePrefix) + relative;
    }

    bool ResolveSourceProvenance(std::string_view workspace, std::string_view stored, std::string& native)
    {
        if (stored.empty() || !Helpers::IsValidUTF8(stored.data(), stored.size(), false))
        {
            return false;
        }
        if (!stored.starts_with(ProjectSourcePrefix))
        {
            const auto path = Helpers::PathFromUTF8(stored);
            if (!path.is_absolute())
            {
                return false;
            }
            native = std::string(stored);
            return true;
        }
        const auto relative = stored.substr(ProjectSourcePrefix.size());
        if (Core::VFS::VFSRelativePath::Validate(relative.data(), relative.size()).Failed())
        {
            return false;
        }
        const auto root_input = Helpers::PathFromUTF8(workspace);
        if (!root_input.is_absolute())
        {
            return false;
        }
        std::error_code error;
        const auto      root = std::filesystem::weakly_canonical(root_input, error);
        if (error)
        {
            return false;
        }
        const auto resolved = std::filesystem::weakly_canonical(root / Helpers::PathFromUTF8(relative), error);
        if (error)
        {
            return false;
        }
        const auto contained = PathUTF8(resolved.lexically_relative(root));
        if (Core::VFS::VFSRelativePath::Validate(contained.data(), contained.size()).Failed())
        {
            return false;
        }
        native = PathUTF8(resolved);
        return true;
    }

    namespace
    {
        VFSResult<void> MaterializeMaterialDocument(Core::Memory::ArenaAllocator* arena, const MaterialAssetDocument& document, AssetMaterial& material)
        {
            Core::Memory::ArenaCheckpoint checkpoint(arena);
            AssetMaterial                 candidate = {};
            candidate.MaterialUUID                  = document.UUID;
            candidate.AlphaMode                     = document.AlphaMode;
            candidate.Shading                       = document.Shading;
            String*      paths[]                    = {&candidate.AlbedoTexPath, &candidate.EmissiveTexPath, &candidate.NormalTexPath, &candidate.OpacityTexPath, &candidate.SpecularTexPath};
            uuids::uuid* ids[]                      = {&candidate.AlbedoTexUUID, &candidate.EmissiveTexUUID, &candidate.NormalTexUUID, &candidate.OpacityTexUUID, &candidate.SpecularTexUUID};
            if (!candidate.Name.try_init(arena, document.Name))
            {
                return VFSResult<void>::Fail(VFSError::OutOfMemory);
            }
            for (size_t index = 0; index < document.Textures.size(); ++index)
            {
                *ids[index] = document.Textures[index].UUID;
                if (!paths[index]->try_init(arena, document.Textures[index].Path))
                {
                    return VFSResult<void>::Fail(VFSError::OutOfMemory);
                }
            }
            const Core::Containers::FixedArray<float, 4>* vectors[] = {&document.AmbientColor, &document.AlbedoColor, &document.EmissiveColor, &document.RoughnessColor, &document.SpecularColor, &document.Factors};
            float*                                        outputs[] = {candidate.AmbientColor, candidate.AlbedoColor, candidate.EmissiveColor, candidate.RoughnessColor, candidate.SpecularColor, candidate.Factors};
            for (size_t index = 0; index < std::size(vectors); ++index)
            {
                std::copy(vectors[index]->begin(), vectors[index]->end(), outputs[index]);
            }
            material = std::move(candidate);
            checkpoint.Commit();
            return VFSResult<void>::Ok();
        }

        bool HasExactEnvironmentMapFileSize(std::ifstream& input, const EnvironmentMapFileHeader& header)
        {
            input.seekg(0, std::ios::end);
            if (!input.good())
            {
                return false;
            }

            const std::streamoff expected_file_size = static_cast<std::streamoff>(header.HeaderByteSize) + static_cast<std::streamoff>(header.BufferByteSize);
            return input.tellg() == expected_file_size;
        }
    } // namespace

    VFSResult<VFSPath> MakeOutputPath(const char* directory, const char* filename)
    {
        if (!filename || !filename[0])
        {
            return VFSResult<VFSPath>::Fail(VFSError::InvalidPath);
        }
        auto dir = VFSPath::Parse(directory);
        if (dir.Failed())
        {
            return VFSResult<VFSPath>::Fail(dir.Error());
        }
        auto path = dir.Value().Append(filename);
        if (path.Failed())
        {
            return path;
        }
        if (path.Value().Parent() != dir.Value())
        {
            return VFSResult<VFSPath>::Fail(VFSError::InvalidPath);
        }
        // Cooked assets also receive a .meta sidecar.
        constexpr size_t metadata_suffix_size = sizeof(".meta") - 1;
        if (path.Value().Length() + metadata_suffix_size >= MAX_FILE_PATH_COUNT)
        {
            return VFSResult<VFSPath>::Fail(VFSError::InvalidPath);
        }
        // Account for the unique temporary sibling, even when the destination
        // has a shorter name. Check without generating a UUID or touching VFS.
        auto temporary = dir.Value().Append(".00000000-0000-0000-0000-000000000000.tmp");
        if (temporary.Failed())
        {
            return temporary;
        }
        return path;
    }

    VFSResult<VFSPath> ValidateImportConfiguration(const ImportConfiguration& config)
    {
        if (!config.VFS)
        {
            return VFSResult<VFSPath>::Fail(VFSError::Unsupported);
        }
        auto mesh_path = MakeOutputPath(config.OutputAssetsPath.c_str(), config.OutputAssetFile.c_str());
        if (mesh_path.Failed())
        {
            return mesh_path;
        }
        if (config.Options.ImportMaterials)
        {
            auto materials = MakeOutputPath(config.OutputMaterialPath.c_str(), config.AssetName.c_str());
            if (materials.Failed())
            {
                return materials;
            }
            if (config.Options.ImportTextures)
            {
                auto textures = MakeOutputPath(config.OutputTextureFilesPath.c_str(), config.AssetName.c_str());
                if (textures.Failed())
                {
                    return textures;
                }
            }
        }
        return mesh_path;
    }

    static VFSResult<VFSPath> PrepareOutputPath(Core::VFS::IVFSContext* vfs, VFSResult<VFSPath> path)
    {
        if (!vfs)
        {
            return VFSResult<VFSPath>::Fail(VFSError::Unsupported);
        }
        if (path.Failed())
        {
            return path;
        }
        const auto dir    = path.Value().Parent();
        auto       create = vfs->CreateDir(dir);
        if (create.Failed() && create.Error() != VFSError::AlreadyExists)
        {
            return VFSResult<VFSPath>::Fail(create.Error());
        }
        return path;
    }

    void ReportPublishedArtifact(const ImportConfiguration& config, AssetFileType type, const VFSPath& path)
    {
        if (config.OnArtifactPublished && path.IsValid())
        {
            config.OnArtifactPublished(config.ArtifactContext, type, path.CStr());
        }
    }

    VFSResult<void> CopyTextureFiles(ArrayView<AssetTexture> textures, const ImportConfiguration& config)
    {
        if (textures.size() == 0)
        {
            return VFSResult<void>::Ok();
        }
        if (!config.VFS)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        auto directory = MakeOutputPath(config.OutputTextureFilesPath.c_str(), config.AssetName.c_str());
        if (directory.Failed())
        {
            return VFSResult<void>::Fail(directory.Error());
        }
        auto create = config.VFS->CreateDir(directory.Value());
        if (create.Failed() && create.Error() != VFSError::AlreadyExists)
        {
            return create;
        }
        for (size_t index = 0; index < textures.size(); ++index)
        {
            auto& texture = textures[index];
            if (texture.Path.empty())
            {
                return VFSResult<void>::Fail(VFSError::InvalidPath);
            }
            const std::filesystem::path source_path(texture.Path.c_str());
            const auto                  source = source_path.is_absolute() ? source_path : std::filesystem::path(config.InputBaseAssetFilePath.empty() ? "" : config.InputBaseAssetFilePath.c_str()) / source_path;
            std::ifstream               input(source, std::ios::binary | std::ios::ate);
            if (!input.is_open())
            {
                ZENGINE_CORE_ERROR("Texture not found: {}", source.string())
                return VFSResult<void>::Fail(VFSError::NotFound);
            }
            const auto size = input.tellg();
            if (size <= 0)
            {
                return VFSResult<void>::Fail(VFSError::IOError);
            }
            std::vector<uint8_t> bytes(static_cast<size_t>(size));
            input.seekg(0, std::ios::beg);
            if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
            {
                return VFSResult<void>::Fail(VFSError::IOError);
            }
            // Source basenames are not unique (e.g. two folders with albedo.png).
            const auto output_name = fmt::format("{}_{}{}", source.stem().string(), index, source.extension().string());
            auto       destination = MakeOutputPath(directory.Value().CStr(), output_name.c_str());
            if (destination.Failed())
            {
                return VFSResult<void>::Fail(destination.Error());
            }
            auto write = Core::VFS::WriteFileAtomically(*config.VFS, destination.Value(), {bytes.data(), bytes.size()});
            if (write.Failed())
            {
                ZENGINE_CORE_ERROR("Failed to copy texture '{}' to '{}' (VFS error {})", source.string(), destination.Value().CStr(), static_cast<uint32_t>(write.Error()))
                return write;
            }
            ReportPublishedArtifact(config, AssetFileType::TEXTURES, destination.Value());
            texture.Path.clear();
            texture.Path.append(destination.Value().CStr());
        }
        return VFSResult<void>::Ok();
    }

    // Write data atomically via VFS: open .tmp, write, flush, close, rename to out_path.
    static VFSResult<void> WriteVFS(Core::VFS::IVFSContext* vfs, const VFSPath& out_path, const std::string& data)
    {
        if (!vfs)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        const auto* bytes = reinterpret_cast<const uint8_t*>(data.data());
        return Core::VFS::WriteFileAtomically(*vfs, out_path, {bytes, data.size()});
    }

    VFSResult<void> RestoreAssetUUID(Core::VFS::IVFSContext& ctx, const VFSPath& path, uuids::uuid& id)
    {
        auto meta = Core::VFS::MetaFileIO::Read(ctx, path);
        if (meta.Succeeded())
        {
            id = meta.Value().AssetUUID;
        }
        else if (meta.Error() != VFSError::NotFound && meta.Error() != VFSError::Corrupted)
        {
            return VFSResult<void>::Fail(meta.Error());
        }
        return VFSResult<void>::Ok();
    }

    VFSResult<AssetImporterOutput> SerializeMeshAssetFile(Core::Memory::ArenaAllocator* /*arena*/, AssetMesh& mesh, AssetNodeHierarchy& hierarchies, const ImportConfiguration& config)
    {
        auto path = PrepareOutputPath(config.VFS, MakeOutputPath(config.OutputAssetsPath.c_str(), config.OutputAssetFile.c_str()));
        if (path.Failed())
        {
            return VFSResult<AssetImporterOutput>::Fail(path.Error());
        }
        const auto&        mesh_path = path.Value();

        std::ostringstream buf(std::ios::binary);
        WriteBinary(buf, ZEMESH_MAGIC);
        WriteBinary(buf, ASSET_FILE_VERSION);
        WriteBinary(buf, mesh.MeshUUID);
        WriteBinaryArray(buf, ArrayView{mesh.Vertices});
        WriteBinaryArray(buf, ArrayView{mesh.Indices});
        WriteBinaryArray(buf, ArrayView{mesh.SubMeshes});
        WriteBinary(buf, hierarchies.NodeHierarchyUUID);
        WriteBinary(buf, hierarchies.MeshUUID);
        WriteBinaryArray(buf, ArrayView{hierarchies.Hierarchies});
        WriteBinaryArray(buf, ArrayView{hierarchies.LocalTransforms});
        WriteBinaryArray(buf, ArrayView{hierarchies.GlobalTransforms});

        uint32_t name_count = static_cast<uint32_t>(hierarchies.Names.size());
        WriteBinary(buf, name_count);
        for (const auto& name : hierarchies.Names)
        {
            WriteBinaryString(buf, name);
        }

        uint32_t mat_name_count = static_cast<uint32_t>(hierarchies.MaterialNames.size());
        WriteBinary(buf, mat_name_count);
        for (const auto& name : hierarchies.MaterialNames)
        {
            WriteBinaryString(buf, name);
        }

        WriteBinaryHashMap(buf, hierarchies.NodeNames);
        WriteBinaryHashMap(buf, hierarchies.NodeMeshes);
        WriteBinaryHashMap(buf, hierarchies.NodeMaterials);

        auto write = WriteVFS(config.VFS, mesh_path, buf.str());
        if (write.Failed())
        {
            return VFSResult<AssetImporterOutput>::Fail(write.Error());
        }

        ReportPublishedArtifact(config, AssetFileType::MESH, mesh_path);

        return VFSResult<AssetImporterOutput>::Ok({.Type = AssetFileType::MESH, .Path = mesh_path.CStr(), .RootPath = config.OutputWorkingSpacePath.empty() ? "" : config.OutputWorkingSpacePath.c_str()});
    }

    std::string MaterialOutputFilename(const AssetMaterial& material, size_t index)
    {
        // Names are optional/non-unique in source formats. The source index keeps
        // duplicate and unnamed materials distinct and stable across recooks.
        return fmt::format("{}_{}.zematerial", material.Name.empty() ? "material" : material.Name.c_str(), index);
    }

    VFSResult<VFSPath> MaterialOutputPath(const AssetMaterial& material, const ImportConfiguration& config, size_t index)
    {
        auto directory = MakeOutputPath(config.OutputMaterialPath.c_str(), config.AssetName.c_str());
        if (directory.Failed())
        {
            return directory;
        }
        return MakeOutputPath(directory.Value().CStr(), MaterialOutputFilename(material, index).c_str());
    }

    VFSResult<void> SynchronizeTextureMetadata(Core::Memory::ArenaAllocator* arena, ArrayView<AssetTexture> textures, ArrayView<AssetMaterial> materials, const ImportConfiguration& config, const char* importer)
    {
        if (!config.VFS)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        for (size_t t = 0; t < textures.size(); ++t)
        {
            auto& texture = textures[t];
            auto  path    = VFSPath::Parse(texture.Path.c_str());
            if (path.Failed())
            {
                return VFSResult<void>::Fail(path.Error());
            }
            auto hash = Core::VFS::MetaFileIO::ComputeHash(*config.VFS, path.Value());
            if (hash.Failed())
            {
                return VFSResult<void>::Fail(hash.Error());
            }
            auto meta = Core::VFS::MetaFileIO::GetOrCreate(*config.VFS, path.Value(), importer, hash.Value());
            if (meta.Failed())
            {
                return VFSResult<void>::Fail(meta.Error());
            }

            const auto original_uuid = texture.TextureUUID;
            texture.TextureUUID      = meta.Value().AssetUUID;
            for (size_t m = 0; m < materials.size(); ++m)
            {
                auto& material = materials[m];
                auto  sync     = [&](uuids::uuid& id, String& destination) {
                    if (!original_uuid.is_nil() && id == original_uuid)
                    {
                        id = texture.TextureUUID;
                        destination.init(arena, texture.Path.c_str());
                    }
                };
                sync(material.AlbedoTexUUID, material.AlbedoTexPath);
                sync(material.EmissiveTexUUID, material.EmissiveTexPath);
                sync(material.NormalTexUUID, material.NormalTexPath);
                sync(material.OpacityTexUUID, material.OpacityTexPath);
                sync(material.SpecularTexUUID, material.SpecularTexPath);
            }
        }
        return VFSResult<void>::Ok();
    }

    VFSResult<AssetImporterOutput> SerializeMaterialAssetFile(Core::Memory::ArenaAllocator* /*arena*/, AssetMaterial& material, const ImportConfiguration& config, size_t material_index)
    {
        auto path = PrepareOutputPath(config.VFS, MaterialOutputPath(material, config, material_index));
        if (path.Failed())
        {
            return VFSResult<AssetImporterOutput>::Fail(path.Error());
        }
        const auto& mat_path = path.Value();

        auto        tex_obj  = [](const uuids::uuid& uuid, const Core::Containers::String& path) {
            nlohmann::json t;
            t["uuid"] = uuids::to_string(uuid);
            t["path"] = path.empty() ? "" : path.c_str();
            return t;
        };

        nlohmann::json j;
        j["material_version"] = MATERIAL_FILE_VERSION;
        if (config.MaterialSourcePath && config.MaterialSourceImporter)
        {
            j["source_material"] = {
                {    "path",     config.MaterialSourcePath},
                {"importer", config.MaterialSourceImporter},
                {   "index",                material_index}
            };
        }
        j["name"]                 = material.Name.empty() ? "" : material.Name.c_str();
        j["uuid"]                 = uuids::to_string(material.MaterialUUID);
        j["textures"]["albedo"]   = tex_obj(material.AlbedoTexUUID, material.AlbedoTexPath);
        j["textures"]["emissive"] = tex_obj(material.EmissiveTexUUID, material.EmissiveTexPath);
        j["textures"]["normal"]   = tex_obj(material.NormalTexUUID, material.NormalTexPath);
        j["textures"]["opacity"]  = tex_obj(material.OpacityTexUUID, material.OpacityTexPath);
        j["textures"]["specular"] = tex_obj(material.SpecularTexUUID, material.SpecularTexPath);
        j["ambient_color"]        = nlohmann::json::array({material.AmbientColor[0], material.AmbientColor[1], material.AmbientColor[2], material.AmbientColor[3]});
        j["albedo_color"]         = nlohmann::json::array({material.AlbedoColor[0], material.AlbedoColor[1], material.AlbedoColor[2], material.AlbedoColor[3]});
        j["emissive_color"]       = nlohmann::json::array({material.EmissiveColor[0], material.EmissiveColor[1], material.EmissiveColor[2], material.EmissiveColor[3]});
        j["roughness_color"]      = nlohmann::json::array({material.RoughnessColor[0], material.RoughnessColor[1], material.RoughnessColor[2], material.RoughnessColor[3]});
        j["specular_color"]       = nlohmann::json::array({material.SpecularColor[0], material.SpecularColor[1], material.SpecularColor[2], material.SpecularColor[3]});
        j["factors"]              = nlohmann::json::array({material.Factors[0], material.Factors[1], material.Factors[2], material.Factors[3]});
        j["alpha_mode"]           = Rendering::Materials::AlphaModeName(material.AlphaMode);
        j["alpha_cutoff"]         = material.Factors[2];
        if (material.Shading == Rendering::Materials::ShadingModel::Unlit)
        {
            j["shading_model"] = "UNLIT";
        }

        constexpr int MaterialJsonIndent = 4;
        auto          write              = WriteVFS(config.VFS, mat_path, j.dump(MaterialJsonIndent));
        if (write.Failed())
        {
            return VFSResult<AssetImporterOutput>::Fail(write.Error());
        }

        ReportPublishedArtifact(config, AssetFileType::MATERIAL, mat_path);

        return VFSResult<AssetImporterOutput>::Ok({.Type = AssetFileType::MATERIAL, .Path = mat_path.CStr(), .RootPath = config.OutputWorkingSpacePath.empty() ? "" : config.OutputWorkingSpacePath.c_str()});
    }

    VFSResult<AssetImporterOutput> SerializeTextureAssetFiles(Core::Memory::ArenaAllocator* /*arena*/, ArrayView<AssetTexture> textures, const ImportConfiguration& config)
    {
        if (config.AssetName.empty())
        {
            return VFSResult<AssetImporterOutput>::Fail(VFSError::InvalidPath);
        }
        std::string asset_tex_filename = fmt::format("{}.zetextures", config.AssetName.c_str());
        auto        path               = PrepareOutputPath(config.VFS, MakeOutputPath(config.OutputAssetsPath.c_str(), asset_tex_filename.c_str()));
        if (path.Failed())
        {
            return VFSResult<AssetImporterOutput>::Fail(path.Error());
        }
        const auto&        tex_path = path.Value();

        std::ostringstream buf(std::ios::binary);
        WriteBinary(buf, ZETEXTURES_MAGIC);
        WriteBinary(buf, ASSET_FILE_VERSION);
        uint32_t texture_count = static_cast<uint32_t>(textures.size());
        WriteBinary(buf, texture_count);
        for (uint32_t i = 0; i < texture_count; ++i)
        {
            WriteBinary(buf, textures[i].TextureUUID);
            WriteBinaryString(buf, textures[i].Path);
        }

        auto write = WriteVFS(config.VFS, tex_path, buf.str());
        if (write.Failed())
        {
            return VFSResult<AssetImporterOutput>::Fail(write.Error());
        }

        ReportPublishedArtifact(config, AssetFileType::TEXTURES, tex_path);

        return VFSResult<AssetImporterOutput>::Ok({.Type = AssetFileType::TEXTURES, .Path = tex_path.CStr(), .RootPath = config.OutputWorkingSpacePath.empty() ? "" : config.OutputWorkingSpacePath.c_str()});
    }

    void DeserializeMeshAssetFile(Core::Memory::ArenaAllocator* arena, const char* asset_file, AssetMesh& mesh, AssetNodeHierarchy& hierarchies)
    {
        const auto result = ReadMeshAssetFile(arena, asset_file, &mesh, &hierarchies);
        if (result.Failed())
        {
            ZENGINE_CORE_WARN("[AssetCodec] Mesh read failed (VFS error {}): {}", static_cast<uint32_t>(result.Error()), asset_file ? asset_file : "<null>")
        }
    }

    void DeserializeMaterialAssetFile(Core::Memory::ArenaAllocator* arena, const char* asset_file, AssetMaterial& material)
    {
        (void) TryDeserializeMaterialAssetFile(arena, asset_file, material);
    }

    VFSResult<void> TryDeserializeMaterialAssetFile(Core::Memory::ArenaAllocator* arena, const char* asset_file, AssetMaterial& material, const uuids::uuid& expected_uuid)
    {
        if (!arena || !asset_file || !*asset_file)
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        MaterialAssetReader          reader   = {};
        const MaterialAssetDocument* document = nullptr;
        {
            // Bound the byte snapshot before allocating it; no std::string/DOM.
            // Its lifetime ends before retained strings are allocated.
            Core::Memory::ArenaCheckpoint bytes_checkpoint(arena);
            std::ifstream                 in(asset_file, std::ios::binary | std::ios::ate);
            if (!in.is_open())
            {
                return VFSResult<void>::Fail(VFSError::NotFound);
            }
            const auto length = in.tellg();
            if (length < 0 || uint64_t(length) > ZMega(1))
            {
                return VFSResult<void>::Fail(VFSError::SizeLimitExceeded);
            }
            auto* bytes = static_cast<uint8_t*>(arena->AllocateNoZero(std::max(size_t(1), size_t(length)), alignof(uint8_t)));
            if (!bytes)
            {
                return VFSResult<void>::Fail(VFSError::OutOfMemory);
            }
            in.seekg(0);
            if (!in.read(reinterpret_cast<char*>(bytes), length) || in.peek() != std::char_traits<char>::eof())
            {
                return VFSResult<void>::Fail(VFSError::Corrupted);
            }
            const auto parsed = reader.Read({bytes, size_t(length)}, expected_uuid, ZMega(1), MaterialReadPolicy::SourceCompatible);
            if (parsed.Failed())
            {
                return VFSResult<void>::Fail(parsed.Error());
            }
            document = parsed.Value();
        }
        return MaterializeMaterialDocument(arena, *document, material);
    }

    VFSResult<void> ReadMaterialAssetBytes(Core::Memory::ArenaAllocator* arena, ArrayView<const uint8_t> bytes, AssetMaterial& material, const uuids::uuid& expected_uuid)
    {
        if (!arena || !arena->m_memory || !bytes.data())
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        MaterialAssetReader reader = {};
        const auto          parsed = reader.Read(bytes, expected_uuid, ZMega(1), MaterialReadPolicy::SourceCompatible);
        return parsed.Failed() ? VFSResult<void>::Fail(parsed.Error()) : MaterializeMaterialDocument(arena, *parsed.Value(), material);
    }

    void DeserializeTextureAssetFile(Core::Memory::ArenaAllocator* arena, const char* asset_file, Core::Containers::Array<AssetTexture>& textures)
    {
        if (!secure_strlen(asset_file))
        {
            return;
        }
        std::ifstream in(asset_file, std::ios::binary);
        if (!in.is_open())
        {
            in.close();
            return;
        }

        in.seekg(std::ios::beg);
        uint32_t scene_magic, scene_version;
        ReadBinary(in, scene_magic);
        ReadBinary(in, scene_version);
        if (scene_magic != ZETEXTURES_MAGIC && scene_version != ASSET_FILE_VERSION)
        {
            in.close();
            return;
        }

        uint32_t texture_count = 0;
        ReadBinary(in, texture_count);
        textures.init(arena, texture_count, texture_count);
        for (uint32_t i = 0; i < texture_count; ++i)
        {
            ReadBinary(in, textures[i].TextureUUID);
            ReadBinaryString(arena, in, textures[i].Path);
        }
        in.close();
    }

    bool ReadAssetMeshFileHeader(const char* asset_file, AssetMeshFileHeader& header)
    {
        if (!asset_file || !asset_file[0])
        {
            return false;
        }
        std::ifstream in(asset_file, std::ios::binary);
        if (!in.is_open())
        {
            in.close();
            return false;
        }

        AssetMeshFileHeader candidate = {};
        if (!ReadBinary(in, candidate.MagicNumber) || !ReadBinary(in, candidate.Version) || candidate.MagicNumber != ZEMESH_MAGIC || candidate.Version != ASSET_FILE_VERSION || !ReadBinary(in, candidate.Id) || candidate.Id.is_nil())
        {
            return false;
        }
        header = candidate;
        return true;
    }

    uint32_t GetEnvironmentMapFullMipCount(uint32_t face_size)
    {
        uint32_t mip_count = 1;
        while (face_size > 1)
        {
            face_size >>= 1;
            ++mip_count;
        }
        return mip_count;
    }

    bool IsEnvironmentMapFileHeaderValid(const EnvironmentMapFileHeader& header)
    {
        if (header.MagicNumber != ZENVMAP_MAGIC || header.Version != ENVIRONMENT_MAP_FILE_VERSION || header.HeaderByteSize != sizeof(EnvironmentMapFileHeader) || header.ImporterVersion == 0 || header.FaceWidth == 0 || header.FaceWidth != header.FaceHeight || header.FaceWidth > ENVIRONMENT_MAP_MAX_FACE_SIZE || header.Channel != 4 || header.LayerCount != 6 || header.MipCount != GetEnvironmentMapFullMipCount(header.FaceWidth) || header.ColorSpace != static_cast<uint32_t>(EnvironmentMapColorSpace::LinearScene) ||
            header.Orientation != static_cast<uint32_t>(EnvironmentMapOrientation::RendererCanonical) || header.MipPolicy != static_cast<uint32_t>(EnvironmentMapMipPolicy::GenerateOnGpu) || !std::isfinite(header.Exposure) || header.Exposure <= 0.0f)
        {
            return false;
        }

        constexpr uint64_t k_bytes_per_pixel = sizeof(float) * 4;
        const uint64_t     face_pixels       = static_cast<uint64_t>(header.FaceWidth) * static_cast<uint64_t>(header.FaceHeight);
        if (face_pixels > std::numeric_limits<uint64_t>::max() / header.LayerCount || face_pixels * header.LayerCount > std::numeric_limits<uint64_t>::max() / k_bytes_per_pixel)
        {
            return false;
        }
        return header.BufferByteSize == face_pixels * header.LayerCount * k_bytes_per_pixel;
    }

    bool DoesEnvironmentMapHeaderMatchSource(const EnvironmentMapFileHeader& header, uint64_t source_hash)
    {
        return IsEnvironmentMapFileHeaderValid(header) && header.SourceHash == source_hash;
    }

    bool DeserializeEnvironmentMapFile(const char* zenvmap_file, Rendering::Buffers::Bitmap& out_cubemap)
    {
        std::ifstream in(zenvmap_file, std::ios::binary);
        if (!in.is_open())
        {
            return false;
        }

        EnvironmentMapFileHeader header{};
        in.read(reinterpret_cast<char*>(&header), sizeof(header));
        if (!in.good() || !IsEnvironmentMapFileHeaderValid(header))
        {
            return false;
        }

        if (!HasExactEnvironmentMapFileSize(in, header))
        {
            return false;
        }

        in.seekg(static_cast<std::streamoff>(header.HeaderByteSize), std::ios::beg);
        Rendering::Buffers::Bitmap cubemap = Rendering::Buffers::Bitmap::Create(static_cast<int>(header.FaceWidth), static_cast<int>(header.FaceHeight), static_cast<int>(header.LayerCount), static_cast<int>(header.Channel), Rendering::Buffers::BitmapFormat::Float, Rendering::Buffers::BitmapType::CubeMap);
        if (!cubemap.Buffer)
        {
            return false;
        }
        in.read(reinterpret_cast<char*>(cubemap.Buffer), static_cast<std::streamsize>(header.BufferByteSize));
        if (!in.good())
        {
            return false;
        }

        out_cubemap = std::move(cubemap);
        return true;
    }

    bool ReadEnvironmentMapFileHeader(const char* zenvmap_file, EnvironmentMapFileHeader& out_header)
    {
        std::ifstream in(zenvmap_file, std::ios::binary);
        if (!in.is_open())
        {
            return false;
        }
        in.read(reinterpret_cast<char*>(&out_header), sizeof(EnvironmentMapFileHeader));
        return in.good() && IsEnvironmentMapFileHeaderValid(out_header) && HasExactEnvironmentMapFileSize(in, out_header);
    }

    Core::VFS::VFSResult<void> SerializeEnvironmentMapFileVFS(Core::VFS::IVFSContext& ctx, const Core::VFS::VFSPath& out_path, const Rendering::Buffers::Bitmap& cubemap, const EnvironmentMapCookMetadata& metadata)
    {
        if (cubemap.Type != Rendering::Buffers::BitmapType::CubeMap || cubemap.Width <= 0 || cubemap.Width != cubemap.Height || cubemap.Width > static_cast<int>(ENVIRONMENT_MAP_MAX_FACE_SIZE) || cubemap.Channel != 4 || cubemap.Layers != 6 || cubemap.Format != Rendering::Buffers::BitmapFormat::Float || !cubemap.Buffer || !std::isfinite(metadata.Exposure) || metadata.Exposure <= 0.0f || metadata.ImporterVersion == 0)
        {
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::InvalidPath);
        }

        // Build .tmp path for atomic write
        char        tmp_buf[MAX_FILE_PATH_COUNT] = {};
        const char* raw                          = out_path.CStr();
        size_t      len                          = secure_strlen(raw);
        size_t      copy                         = len < MAX_FILE_PATH_COUNT - 5 ? len : MAX_FILE_PATH_COUNT - 5;
        secure_memcpy(tmp_buf, MAX_FILE_PATH_COUNT, raw, copy);
        const char tmp_suffix[] = ".tmp";
        secure_memcpy(tmp_buf + copy, MAX_FILE_PATH_COUNT - copy, tmp_suffix, sizeof(tmp_suffix));
        Core::VFS::VFSPath tmp_path    = Core::VFS::VFSPath::Parse(tmp_buf).Value();

        auto               open_result = ctx.Open(tmp_path, Core::VFS::VFSOpenFlags::Write | Core::VFS::VFSOpenFlags::Create | Core::VFS::VFSOpenFlags::Truncate);
        if (open_result.Failed())
        {
            return Core::VFS::VFSResult<void>::Fail(open_result.Error());
        }

        Core::VFS::IVFSFile*     file = open_result.Value();

        EnvironmentMapFileHeader header{
            .MagicNumber     = ZENVMAP_MAGIC,
            .Version         = ENVIRONMENT_MAP_FILE_VERSION,
            .HeaderByteSize  = sizeof(EnvironmentMapFileHeader),
            .ImporterVersion = metadata.ImporterVersion,
            .SourceHash      = metadata.SourceHash,
            .FaceWidth       = static_cast<uint32_t>(cubemap.Width),
            .FaceHeight      = static_cast<uint32_t>(cubemap.Height),
            .Channel         = static_cast<uint32_t>(cubemap.Channel),
            .LayerCount      = static_cast<uint32_t>(cubemap.Layers),
            .MipCount        = GetEnvironmentMapFullMipCount(static_cast<uint32_t>(cubemap.Width)),
            .ColorSpace      = static_cast<uint32_t>(EnvironmentMapColorSpace::LinearScene),
            .Orientation     = static_cast<uint32_t>(EnvironmentMapOrientation::RendererCanonical),
            .MipPolicy       = static_cast<uint32_t>(EnvironmentMapMipPolicy::GenerateOnGpu),
            .Exposure        = metadata.Exposure,
            .BufferByteSize  = static_cast<uint64_t>(cubemap.BufferSize),
        };
        if (!IsEnvironmentMapFileHeaderValid(header))
        {
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::InvalidPath);
        }

        const auto* hdr_bytes  = reinterpret_cast<const uint8_t*>(&header);
        auto        w1         = file->Write({hdr_bytes, sizeof(header)}, 0);
        const auto* data_bytes = reinterpret_cast<const uint8_t*>(cubemap.Buffer);
        auto        w2         = file->Write({data_bytes, cubemap.BufferSize}, sizeof(header));
        auto        flush      = file->Flush();
        file->Close();
        ctx.Close(file);

        if (w1.Failed())
        {
            return Core::VFS::VFSResult<void>::Fail(w1.Error());
        }
        if (w2.Failed())
        {
            return Core::VFS::VFSResult<void>::Fail(w2.Error());
        }
        if (flush.Failed())
        {
            return Core::VFS::VFSResult<void>::Fail(flush.Error());
        }

        return ctx.Rename(tmp_path, out_path);
    }

} // namespace ZEngine::Importers::AssetCodec
