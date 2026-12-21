#include <ZEngine/Core/Coroutine.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Importers/AssetCodec.h>
#include <ZEngine/Importers/AssimpImporter.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Rendering/Meshes/Mesh.h>
#include <assimp/postprocess.h>
#include <fmt/format.h>
#include <algorithm>
#include <cstdio>
#include <limits>
#include <vector>

using namespace ZEngine::Helpers;
using ZEngine::Core::VFS::VFSPath;
using namespace ZEngine::Rendering::Meshes;
using namespace ZEngine::Core::Containers;
using namespace ZEngine::Core::Maths;
using namespace uuids;

namespace ZEngine::Importers
{
    static constexpr uint32_t kDefaultFlags = aiProcess_JoinIdenticalVertices | aiProcess_Triangulate | aiProcess_GenNormals | aiProcess_SortByPType;

    void                      AssimpImporter::Initialize(Core::Memory::ArenaAllocator* arena)
    {
        arena->CreateSubArena(ZMega(128), &Arena, "ImportPipeline/AssimpImporter");
    }

    bool AssimpImporter::CanImport(const char* extension) const
    {
        if (!extension)
        {
            return false;
        }
        return secure_strcmp(extension, "obj") == 0;
    }

    Core::VFS::VFSResult<void> AssimpImporter::Import(Core::VFS::IVFSContext& ctx, const Core::VFS::VFSPath& path, const Core::VFS::MetaFileData& meta)
    {
        std::lock_guard import_lock(m_import_mutex);
        // Resolve VFS path to native filesystem path for Assimp.
        // path is VFS-relative (e.g. /Assets/Lamp01.glb); Assimp needs the full native path.
        char            native[MAX_FILE_PATH_COUNT] = {};
        const char*     working_space               = Managers::AssetManager::Instance() ? Managers::AssetManager::Instance()->CurrentWorkingSpacePath : "";
        if (working_space && working_space[0] != '\0')
        {
            path.ResolveNative(working_space, native, sizeof(native));
        }
        else
        {
            path.ToNative(native, sizeof(native));
        }

        Assimp::Importer importer{};
        const aiScene*   scene = importer.ReadFile(native, kDefaultFlags);

        if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
        {
            ZENGINE_CORE_ERROR("[AssimpImporter] Failed to read '{}': {}", native, importer.GetErrorString())
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::IOError);
        }

        Core::Memory::ArenaAllocator scratch{};
        Arena.CreateSubArena(ZMega(64), &scratch, "ImportPipeline/AssimpImporter/RuntimeScratch");

        std::random_device    rd;
        std::mt19937          generator(rd());
        uuid_random_generator gen(&generator);

        AssetMesh             mesh        = {};
        AssetNodeHierarchy    hierarchies = {};
        Array<AssetMaterial>  materials   = {};
        Array<AssetTexture>   textures    = {};

        ExtractMeshes(&scratch, scene, gen, mesh);
        mesh.MeshUUID = meta.AssetUUID; // stable UUID from .meta

        ExtractMaterials(&scratch, scene, gen, materials, hierarchies);
        ExtractTextures(&scratch, scene, gen, materials, textures);
        if (!CreateHierarchy(&scratch, scene, gen, hierarchies, mesh, materials))
        {
            Arena.Clear();
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::Corrupted);
        }

        importer.FreeScene();

        // Ingest directly into AssetManager CPU buffers — no intermediate .zasset round-trip.
        // Textures before materials (so UUIDToTextureHandle is populated for material GPU maps).
        // Mesh+Hierarchy last (triggers AssetRegistry::OnAssetReady → hot-reload cascade).
        if (Managers::AssetManager::Instance())
        {
            Managers::AssetManager::IngestTextures(std::move(textures));
            for (size_t i = 0; i < materials.size(); ++i)
            {
                Managers::AssetManager::IngestMaterial(std::move(materials[i]));
            }
            if (!Managers::AssetManager::IngestMesh(std::move(mesh), std::move(hierarchies)))
            {
                Arena.Clear();
                return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::Cancelled);
            }
        }

        Arena.Clear();
        return Core::VFS::VFSResult<void>::Ok();
    }

    void AssimpImporter::ImportFile(const char* filename, const AssetCodec::ImportConfiguration& cfg, Core::Memory::ArenaAllocator* arena, void* context, ImportCompleteCallback on_complete, ImportProgressCallback on_progress, ImportErrorCallback on_error, ImportLogCallback on_log)
    {
        std::lock_guard import_lock(m_import_mutex);
        auto            mesh_path = AssetCodec::ValidateImportConfiguration(cfg);
        if (mesh_path.Failed() || !filename || !filename[0])
        {
            if (on_error)
            {
                on_error(context, fmt::format("Invalid import configuration (VFS error {})", static_cast<uint32_t>(mesh_path.Failed() ? mesh_path.Error() : Core::VFS::VFSError::InvalidPath)));
            }
            return;
        }
        // The caller's arena is sized only for a few short path strings (#760) — carve a
        // scratch sub-arena from this importer's own, generously-sized private Arena
        // instead, matching the pattern Import() already uses for hot-reload.
        Core::Memory::ArenaAllocator scratch{};
        Arena.CreateSubArena(ZMega(64), &scratch, "ImportPipeline/AssimpImporter/EditorScratch");
        arena                                  = &scratch;

        AssetCodec::ImportConfiguration config = {};
        config.OutputWorkingSpacePath.init(arena, cfg.OutputWorkingSpacePath.c_str());
        config.OutputTextureFilesPath.init(arena, cfg.OutputTextureFilesPath.c_str());
        config.OutputAssetsPath.init(arena, cfg.OutputAssetsPath.c_str());
        config.OutputMaterialPath.init(arena, cfg.OutputMaterialPath.c_str());
        config.AssetName.init(arena, cfg.AssetName.c_str());
        config.OutputAssetFile.init(arena, cfg.OutputAssetFile.c_str());
        config.InputBaseAssetFilePath.init(arena, cfg.InputBaseAssetFilePath.c_str());
        config.VFS                 = cfg.VFS;
        config.ArtifactContext     = cfg.ArtifactContext;
        config.OnArtifactPublished = cfg.OnArtifactPublished;
        config.Options             = cfg.Options;

        uint32_t flags             = aiProcess_Triangulate | aiProcess_SortByPType;
        if (config.Options.MergeVertices)
        {
            flags |= aiProcess_JoinIdenticalVertices;
        }
        if (config.Options.FlipUVs)
        {
            flags |= aiProcess_FlipUVs;
        }
        if (config.Options.NormalsMode == 1)
        {
            flags |= aiProcess_GenNormals;
        }
        else if (config.Options.NormalsMode == 2)
        {
            flags |= aiProcess_GenSmoothNormals;
        }

        Assimp::Importer importer{};
        const aiScene*   scene = importer.ReadFile(filename, flags);

        if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
        {
            if (on_error)
            {
                on_error(context, importer.GetErrorString());
            }
        }
        else
        {
            if (on_progress)
            {
                on_progress(context, 0.2f);
            }

            std::random_device    rd;
            std::mt19937          generator(rd());
            uuid_random_generator gen(&generator);

            AssetMesh             mesh        = {};
            AssetNodeHierarchy    hierarchies = {};
            Array<AssetMaterial>  materials   = {};
            Array<AssetTexture>   textures    = {};

            ExtractMeshes(arena, scene, gen, mesh);

            // Stabilize the mesh UUID (#762): re-importing the same destination path
            // must keep the same identity, or a hot-reload swap can never recognize
            // "this is an update to an existing mesh" — every re-cook would otherwise
            // mint a fresh random UUID and look like a brand new, unrelated asset.
            {
                auto identity = AssetCodec::RestoreAssetUUID(*config.VFS, mesh_path.Value(), mesh.MeshUUID);
                if (identity.Failed())
                {
                    if (on_error)
                    {
                        on_error(context, fmt::format("Failed to read mesh metadata (VFS error {})", static_cast<uint32_t>(identity.Error())));
                    }
                    Arena.Clear();
                    return;
                }
            }

            if (on_progress)
            {
                on_progress(context, 0.4f);
            }

            // Apply scale
            if (config.Options.UniformScale != 1.0f)
            {
                const float s = config.Options.UniformScale;
                for (size_t vi = 0; vi < mesh.Vertices.size(); vi += 8)
                {
                    mesh.Vertices[vi + 0] *= s;
                    mesh.Vertices[vi + 1] *= s;
                    mesh.Vertices[vi + 2] *= s;
                }
            }

            if (config.Options.ImportMaterials)
            {
                ExtractMaterials(arena, scene, gen, materials, hierarchies);

                // Stabilize material UUIDs (#762): re-importing the same source must
                // keep each material's identity, or hot-reload can never recognize it
                // as an update — every re-cook would otherwise mint a fresh random
                // UUID. Keyed by the same (stable, name-derived) destination path
                // SerializeMaterialAssetFile uses, so this stays in sync automatically.
                // Runs before CreateHierarchy below, which reads MaterialUUID by
                // reference off this same materials array for each SubMesh.
                for (size_t m = 0; m < materials.size(); ++m)
                {
                    std::string mat_filename = AssetCodec::MaterialOutputFilename(materials[m], m);
                    auto        mat_path     = AssetCodec::MaterialOutputPath(materials[m], config, m);
                    if (mat_path.Failed())
                    {
                        if (on_error)
                        {
                            on_error(context, fmt::format("Invalid material output '{}' (VFS error {})", mat_filename, static_cast<uint32_t>(mat_path.Error())));
                        }
                        Arena.Clear();
                        return;
                    }
                    auto identity = AssetCodec::RestoreAssetUUID(*config.VFS, mat_path.Value(), materials[m].MaterialUUID);
                    if (identity.Failed())
                    {
                        if (on_error)
                        {
                            on_error(context, fmt::format("Failed to read material metadata (VFS error {})", static_cast<uint32_t>(identity.Error())));
                        }
                        Arena.Clear();
                        return;
                    }
                }

                if (config.Options.ImportTextures)
                {
                    ExtractTextures(arena, scene, gen, materials, textures);
                    auto copy = AssetCodec::CopyTextureFiles(ArrayView{textures}, config);
                    if (copy.Failed())
                    {
                        if (on_error)
                        {
                            on_error(context, fmt::format("Failed to copy texture files (VFS error {})", static_cast<uint32_t>(copy.Error())));
                        }
                        Arena.Clear();
                        return;
                    }
                    auto metadata = AssetCodec::SynchronizeTextureMetadata(arena, ArrayView{textures}, ArrayView{materials}, config, "AssimpImporter");
                    if (metadata.Failed())
                    {
                        if (on_error)
                        {
                            on_error(context, fmt::format("Failed to persist texture metadata (VFS error {})", static_cast<uint32_t>(metadata.Error())));
                        }
                        Arena.Clear();
                        return;
                    }
                }
            }
            if (!CreateHierarchy(arena, scene, gen, hierarchies, mesh, materials))
            {
                if (on_error)
                {
                    on_error(context, "Invalid or oversized asset hierarchy");
                }
                Arena.Clear();
                return;
            }
            if (on_progress)
            {
                on_progress(context, 0.7f);
            }

            std::vector<AssetImporterOutput> outputs;
            outputs.reserve(1 + materials.size());
            auto append_output = [&](Core::VFS::VFSResult<AssetImporterOutput> result, const char* directory, const std::string& filename) {
                if (result.Failed())
                {
                    const auto message = fmt::format("Failed to write '{}/{}' (VFS error {})", directory, filename, static_cast<uint32_t>(result.Error()));
                    ZENGINE_CORE_ERROR("[AssimpImporter] {}", message)
                    if (on_error)
                    {
                        on_error(context, message);
                    }
                    return false;
                }
                outputs.push_back(std::move(result.Value()));
                return true;
            };
            bool serialized = true;
            if (config.Options.ImportMaterials)
            {
                for (size_t i = 0; i < materials.size(); ++i)
                {
                    if (!append_output(AssetCodec::SerializeMaterialAssetFile(arena, materials[i], config, i), config.OutputMaterialPath.c_str(), fmt::format("{}/{}", config.AssetName.c_str(), AssetCodec::MaterialOutputFilename(materials[i], i))))
                    {
                        serialized = false;
                        break;
                    }
                }
            }

            // The mesh is the last published artifact: failed dependencies leave
            // the previous mesh untouched, without a multi-file transaction layer.
            if (serialized)
            {
                serialized = append_output(AssetCodec::SerializeMeshAssetFile(arena, mesh, hierarchies, config), config.OutputAssetsPath.c_str(), config.OutputAssetFile.c_str());
            }
            if (serialized)
            {
                std::rotate(outputs.begin(), outputs.end() - 1, outputs.end());
                if (on_progress)
                {
                    on_progress(context, 1.0f);
                }
                if (on_complete)
                {
                    on_complete(context, {outputs.data(), outputs.size()});
                }
            }
        }

        importer.FreeScene();
        Arena.Clear();
    }

    void AssimpImporter::ExtractMeshes(Core::Memory::ArenaAllocator* arena, const aiScene* scene, uuids::uuid_random_generator& generator, AssetMesh& mesh)
    {
        if ((!scene) || (!scene->HasMeshes()))
        {
            return;
        }

        unsigned int t_vertices = 0;
        unsigned int t_indices  = 0;
        unsigned int t_meshes   = scene->mNumMeshes;

        for (unsigned int i = 0; i < t_meshes; ++i)
        {
            aiMesh* mesh  = scene->mMeshes[i];
            t_vertices   += mesh->mNumVertices;
            t_indices    += mesh->mNumFaces * 3; // assuming triangulated
        }

        mesh.MeshUUID = generator();
        mesh.SubMeshes.init(arena, t_meshes, t_meshes);
        mesh.Vertices.init(arena, t_vertices);
        mesh.Indices.init(arena, t_indices);

        uint32_t VertexOffset = 0;
        uint32_t IndexOffset  = 0;

        for (uint32_t m = 0; m < t_meshes; ++m)
        {
            ZENGINE_CORE_INFO("{}", fmt::format("Extrating Meshes : {0}/{1} ", (m + 1), t_meshes))

            aiMesh*  ai_mesh = scene->mMeshes[m];

            uint32_t vertex_count{0};

            /* Vertice processing */
            for (int v = 0; v < ai_mesh->mNumVertices; ++v)
            {
                const aiVector3D position = ai_mesh->mVertices[v];
                const aiVector3D normal   = ai_mesh->HasNormals() ? ai_mesh->mNormals[v] : aiVector3D{0, 1, 0};
                const aiVector3D texture  = ai_mesh->HasTextureCoords(0) ? ai_mesh->mTextureCoords[0][v] : aiVector3D{};

                mesh.Vertices.push(position.x);
                mesh.Vertices.push(position.y);
                mesh.Vertices.push(position.z);

                mesh.Vertices.push(normal.x);
                mesh.Vertices.push(normal.y);
                mesh.Vertices.push(normal.z);

                mesh.Vertices.push(texture.x);
                mesh.Vertices.push(texture.y);

                vertex_count++;
            }

            /* Face and Indices processing */
            uint32_t index_count{0};
            for (int f = 0; f < ai_mesh->mNumFaces; ++f)
            {
                aiFace ai_face = ai_mesh->mFaces[f];

                for (int fidx = 0; fidx < ai_face.mNumIndices; ++fidx)
                {
                    mesh.Indices.push(ai_face.mIndices[fidx]);

                    index_count++;
                }
            }

            auto& subMesh                 = mesh.SubMeshes[m];
            subMesh.VertexCount           = vertex_count;
            subMesh.VertexOffset          = VertexOffset;
            subMesh.VertexUnitStreamSize  = sizeof(float) * (3 + 3 + 2) /*pos-cmp + normal-cmp + tex-cmp*/;
            subMesh.StreamOffset          = (subMesh.VertexUnitStreamSize * subMesh.VertexOffset);
            subMesh.IndexOffset           = IndexOffset;
            subMesh.IndexCount            = index_count;
            subMesh.IndexUnitStreamSize   = sizeof(uint32_t);
            subMesh.IndexStreamOffset     = (subMesh.IndexUnitStreamSize * subMesh.IndexOffset);
            subMesh.TotalByteSize         = (subMesh.VertexCount * subMesh.VertexUnitStreamSize) + (subMesh.IndexCount * subMesh.IndexUnitStreamSize);

            /* Computing offset data */
            VertexOffset                 += ai_mesh->mNumVertices;
            IndexOffset                  += index_count;
        }
    }

    void AssimpImporter::ExtractMaterials(Core::Memory::ArenaAllocator* arena, const aiScene* scene, uuids::uuid_random_generator& generator, Core::Containers::Array<AssetMaterial>& materials, AssetNodeHierarchy& model)
    {
        if (!scene)
        {
            return;
        }

        uint32_t number_of_materials = scene->mNumMaterials;
        materials.init(arena, number_of_materials, number_of_materials);
        model.MaterialNames.init(arena, number_of_materials, number_of_materials);

        for (uint32_t m = 0; m < number_of_materials; ++m)
        {
            ZENGINE_CORE_INFO("{}", fmt::format("Extrating materials : {0}/{1}", (m + 1), number_of_materials))

            aiColor4D      color;
            aiMaterial*    ai_material = scene->mMaterials[m];
            aiString       mat_name    = ai_material->GetName();
            AssetMaterial& material    = materials[m];

            material.MaterialUUID      = generator();

            {
                std::stringstream ss;
                ss << material.MaterialUUID;
                auto mat_uuid = ss.str();
                material.Name.init(arena, (mat_name.C_Str() ? mat_name.C_Str() : mat_uuid.c_str()));
                ss.clear();
            }

            model.MaterialNames[m].init(arena, material.Name.c_str());

            if (aiGetMaterialColor(ai_material, AI_MATKEY_COLOR_AMBIENT, &color) == AI_SUCCESS)
            {
                material.AmbientColor[0] = color.r;
                material.AmbientColor[1] = color.g;
                material.AmbientColor[2] = color.b;
                material.AmbientColor[3] = color.a;
                material.AmbientColor[3] = min(material.AmbientColor[3], 1.0f);
            }

            if (aiGetMaterialColor(ai_material, AI_MATKEY_COLOR_DIFFUSE, &color) == AI_SUCCESS)
            {
                material.AlbedoColor[0] = color.r;
                material.AlbedoColor[1] = color.g;
                material.AlbedoColor[2] = color.b;
                material.AlbedoColor[3] = color.a;
                material.AlbedoColor[3] = min(material.AlbedoColor[3], 1.0f);
            }

            if (aiGetMaterialColor(ai_material, AI_MATKEY_COLOR_SPECULAR, &color) == AI_SUCCESS)
            {
                material.SpecularColor[0] = color.r;
                material.SpecularColor[1] = color.g;
                material.SpecularColor[2] = color.b;
                material.SpecularColor[3] = color.a;
                material.SpecularColor[3] = min(material.SpecularColor[3], 1.0f);
            }

            if (aiGetMaterialColor(ai_material, AI_MATKEY_COLOR_EMISSIVE, &color) == AI_SUCCESS)
            {
                material.EmissiveColor[0] = color.r;
                material.EmissiveColor[1] = color.g;
                material.EmissiveColor[2] = color.b;
                material.EmissiveColor[3] = color.a;
                material.EmissiveColor[3] = min(material.EmissiveColor[3], 1.0f);
            }

            float       opacity              = 1.0f;
            const float opaqueness_threshold = 0.05f;

            if (aiGetMaterialFloat(ai_material, AI_MATKEY_OPACITY, &opacity) == AI_SUCCESS)
            {
                material.Factors[0] = clamp(1.f - opacity, 0.0f, 1.0f);
                if (material.Factors[0] >= (1.0f - opaqueness_threshold))
                {
                    material.Factors[0] = 0.0f;
                }
            }

            if (aiGetMaterialColor(ai_material, AI_MATKEY_COLOR_TRANSPARENT, &color) == AI_SUCCESS)
            {
                const float component_as_opacity = std::max(std::max(color.r, color.g), color.b);
                material.Factors[0]              = clamp(component_as_opacity, 0.0f, 1.0f);
                if (material.Factors[0] >= (1.0f - opaqueness_threshold))
                {
                    material.Factors[0] = 0.0f;
                }
                material.Factors[2] = 0.5f;
            }
        }
    }

    void AssimpImporter::ExtractTextures(Core::Memory::ArenaAllocator* arena, const aiScene* scene, uuids::uuid_random_generator& generator, Core::Containers::Array<AssetMaterial>& materials, Core::Containers::Array<AssetTexture>& textures)
    {
        if (!scene)
        {
            return;
        }

        aiString         texture_filename;
        aiTextureMapping texture_mapping;
        uint32_t         uv_index;
        float            blend               = 1.0f;
        aiTextureOp      texture_operation   = aiTextureOp_Add;
        aiTextureMapMode texture_map_mode[]  = {aiTextureMapMode_Wrap, aiTextureMapMode_Wrap};
        uint32_t         texture_flags       = 0;

        uint32_t         number_of_materials = scene->mNumMaterials;

        textures.init(arena, number_of_materials);

        for (uint32_t m = 0; m < number_of_materials; ++m)
        {
            ZENGINE_CORE_INFO("{}", fmt::format("Extrating Material's textures:  {0}/{1} materials", (m + 1), number_of_materials))

            aiMaterial*    ai_material = scene->mMaterials[m];
            AssetMaterial& material    = materials[m];

            if (aiGetMaterialTexture(ai_material, aiTextureType_DIFFUSE, 0, &texture_filename, &texture_mapping, &uv_index, &blend, &texture_operation, texture_map_mode, &texture_flags) == AI_SUCCESS)
            {
                AssetTexture& texture  = textures.push_use({});
                texture.TextureUUID    = generator();
                material.AlbedoTexUUID = texture.TextureUUID;
                texture.Path.init(arena, texture_filename.C_Str());
            }

            if (aiGetMaterialTexture(ai_material, aiTextureType_SPECULAR, 0, &texture_filename, &texture_mapping, &uv_index, &blend, &texture_operation, texture_map_mode, &texture_flags) == AI_SUCCESS)
            {
                AssetTexture& texture    = textures.push_use({});
                texture.TextureUUID      = generator();
                material.SpecularTexUUID = texture.TextureUUID;
                texture.Path.init(arena, texture_filename.C_Str());
            }

            if (aiGetMaterialTexture(ai_material, aiTextureType_EMISSIVE, 0, &texture_filename, &texture_mapping, &uv_index, &blend, &texture_operation, texture_map_mode, &texture_flags) == AI_SUCCESS)
            {
                AssetTexture& texture    = textures.push_use({});
                texture.TextureUUID      = generator();
                material.EmissiveTexUUID = texture.TextureUUID;
                texture.Path.init(arena, texture_filename.C_Str());
            }

            if (aiGetMaterialTexture(ai_material, aiTextureType_NORMALS, 0, &texture_filename, &texture_mapping, &uv_index, &blend, &texture_operation, texture_map_mode, &texture_flags) == AI_SUCCESS)
            {
                AssetTexture& texture  = textures.push_use({});
                texture.TextureUUID    = generator();
                material.NormalTexUUID = texture.TextureUUID;
                texture.Path.init(arena, texture_filename.C_Str());
            }

            if (material.NormalTexUUID.is_nil())
            {
                if (aiGetMaterialTexture(ai_material, aiTextureType_HEIGHT, 0, &texture_filename, &texture_mapping, &uv_index, &blend, &texture_operation, texture_map_mode, &texture_flags) == AI_SUCCESS)
                {
                    AssetTexture& texture  = textures.push_use({});
                    texture.TextureUUID    = generator();
                    material.NormalTexUUID = texture.TextureUUID;
                    texture.Path.init(arena, texture_filename.C_Str());
                }
            }

            if (aiGetMaterialTexture(ai_material, aiTextureType_OPACITY, 0, &texture_filename, &texture_mapping, &uv_index, &blend, &texture_operation, texture_map_mode, &texture_flags) == AI_SUCCESS)
            {
                AssetTexture& texture   = textures.push_use({});
                texture.TextureUUID     = generator();
                material.OpacityTexUUID = texture.TextureUUID;
                texture.Path.init(arena, texture_filename.C_Str());
                material.Factors[2] = 0.5f;
            }
        }
    }

    bool AssimpImporter::CreateHierarchy(Core::Memory::ArenaAllocator* arena, const aiScene* scene, uuids::uuid_random_generator& generator, AssetNodeHierarchy& AssetNode, AssetMesh& asset_mesh, Core::Containers::Array<AssetMaterial>& materials)
    {
        if (!scene || !scene->mRootNode)
        {
            return false;
        }

        AssetNode.NodeHierarchyUUID = generator();
        AssetNode.MeshUUID          = asset_mesh.MeshUUID;

        AssetNode.Hierarchies.init(arena, 3000);
        AssetNode.LocalTransforms.init(arena, 3000);
        AssetNode.GlobalTransforms.init(arena, 3000);
        AssetNode.Names.init(arena, 3000);
        AssetNode.NodeNames.init(arena, 3000);
        AssetNode.NodeMeshes.init(arena, 3000);
        AssetNode.NodeMaterials.init(arena, 3000);

        return TraverseNode(arena, scene, scene->mRootNode, AssetNode, asset_mesh, materials, -1, 0);
    }

    bool AssimpImporter::TraverseNode(Core::Memory::ArenaAllocator* arena, const aiScene* ai_scene, const aiNode* node, AssetNodeHierarchy& hierarchy, AssetMesh& asset_mesh, Core::Containers::Array<AssetMaterial>& materials, int parent_node_id, int depth_level)
    {
        if (!node || hierarchy.Names.size() >= (std::numeric_limits<uint32_t>::max)() || (depth_level == (std::numeric_limits<int>::max)() && (node->mNumMeshes || node->mNumChildren)))
        {
            return false;
        }
        const auto node_id = AddNode(hierarchy, parent_node_id, depth_level);
        if (node_id < 0)
        {
            return false;
        }
        hierarchy.NodeNames[node_id] = static_cast<uint32_t>(hierarchy.Names.size());
        auto& name                   = hierarchy.Names.push_use({});
        name.init(arena, node->mName.C_Str() ? node->mName.C_Str() : "<unamed node>");

        hierarchy.GlobalTransforms[node_id] = Identity<Mat4f>();
        hierarchy.LocalTransforms[node_id]  = ConvertToMat4(node->mTransformation);

        for (uint32_t i = 0; i < node->mNumMeshes; ++i)
        {
            if (hierarchy.Names.size() >= (std::numeric_limits<uint32_t>::max)())
            {
                return false;
            }
            const auto sub_node_id = AddNode(hierarchy, node_id, depth_level + 1);
            if (sub_node_id < 0)
            {
                return false;
            }
            uint32_t mesh                    = node->mMeshes[i];
            uint32_t material_id             = ai_scene->mMeshes[mesh]->mMaterialIndex;

            hierarchy.NodeNames[sub_node_id] = static_cast<uint32_t>(hierarchy.Names.size());
            auto&    n                       = hierarchy.Names.push_use({});
            aiString mesh_name               = ai_scene->mMeshes[mesh]->mName;
            n.init(arena, mesh_name.C_Str() ? mesh_name.C_Str() : "<unamed node>");

            hierarchy.NodeMeshes[sub_node_id]       = mesh;
            hierarchy.GlobalTransforms[sub_node_id] = Identity<Mat4f>();
            hierarchy.LocalTransforms[sub_node_id]  = Identity<Mat4f>();

            auto& sub_mesh                          = asset_mesh.SubMeshes[mesh];
            if (material_id < materials.size())
            {
                hierarchy.NodeMaterials[sub_node_id] = material_id;
                sub_mesh.MaterialUUID                = materials[material_id].MaterialUUID;
            }
            else
            {
                sub_mesh.MaterialUUID = {};
            }
        }

        for (uint32_t child = 0; child < node->mNumChildren; ++child)
        {
            if (!TraverseNode(arena, ai_scene, node->mChildren[child], hierarchy, asset_mesh, materials, node_id, depth_level + 1))
            {
                return false;
            }
        }
        return true;
    }

    Mat4f AssimpImporter::ConvertToMat4(const aiMatrix4x4& m)
    {
        Mat4f mm;
        for (int i = 0; i < 4; i++)
        {
            for (int j = 0; j < 4; j++)
            {
                mm(i, j) = m[i][j];
            }
        }
        return mm;
    }

} // namespace ZEngine::Importers
