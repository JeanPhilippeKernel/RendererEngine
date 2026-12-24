#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Core/Containers/UnorderedHashMap.h>
#include <ZEngine/Core/Maths/Matrix.h>
#include <ZEngine/Helpers/NodeHierarchyHelper.h>
#include <ZEngine/Rendering/Materials/MaterialAlpha.h>
#include <ZEngine/Rendering/Materials/MaterialShading.h>
#include <ZEngine/Rendering/Textures/Texture.h>
#include <uuid.h>
#include <string>
#include <string_view>

namespace ZEngine::Importers
{
    enum AssetFileType : uint8_t
    {
        UNKNOWN = 0,
        MESH,
        MATERIAL,
        TEXTURES,
        ENVIRONMENT_MAP
    };

    struct AssetSubMesh
    {
        uuids::uuid MaterialUUID         = {};
        uint32_t    VertexCount          = 0;
        uint32_t    IndexCount           = 0;
        uint32_t    VertexOffset         = 0;
        uint32_t    IndexOffset          = 0;
        uint32_t    StreamOffset         = 0;
        uint32_t    IndexStreamOffset    = 0;
        uint32_t    VertexUnitStreamSize = 0;
        uint32_t    IndexUnitStreamSize  = 0;
        uint32_t    TotalByteSize        = 0;
    };

    struct AssetMesh
    {
        uuids::uuid                           MeshUUID     = {};
        Core::Containers::Array<float>        Vertices     = {};
        Core::Containers::Array<uint32_t>     Indices      = {};
        Core::Containers::Array<AssetSubMesh> SubMeshes    = {};
        Core::Maths::Vec3f                    BoundsCenter = {};
        float                                 BoundsRadius = 0.f;
        // Runtime-only, in the same flattened mesh space as the vertex positions.
        // A point/planar mesh is valid; an empty or non-finite stream is not.
        Core::Maths::Vec3f                    BoundsMin    = {};
        Core::Maths::Vec3f                    BoundsMax    = {};
        bool                                  BoundsValid  = false;
    };

    struct AssetMaterial
    {
        Core::Containers::String           Name              = {};
        uuids::uuid                        MaterialUUID      = {};
        // Texture UUIDs — runtime lookup key into AssetManager
        uuids::uuid                        AlbedoTexUUID     = {};
        uuids::uuid                        EmissiveTexUUID   = {};
        uuids::uuid                        NormalTexUUID     = {};
        uuids::uuid                        OpacityTexUUID    = {};
        uuids::uuid                        SpecularTexUUID   = {};
        // Texture paths — project-relative VFS path to the extracted image file
        // Stored in .zematerial so no separate .zetextures file is needed
        Core::Containers::String           AlbedoTexPath     = {};
        Core::Containers::String           EmissiveTexPath   = {};
        Core::Containers::String           NormalTexPath     = {};
        Core::Containers::String           OpacityTexPath    = {};
        Core::Containers::String           SpecularTexPath   = {};
        float                              AmbientColor[4]   = {0};
        float                              AlbedoColor[4]    = {0};
        float                              EmissiveColor[4]  = {0};
        float                              RoughnessColor[4] = {0};
        float                              SpecularColor[4]  = {0};
        float                              Factors[4]        = {0};
        Rendering::Materials::AlphaMode    AlphaMode         = Rendering::Materials::AlphaMode::Legacy;
        Rendering::Materials::ShadingModel Shading           = Rendering::Materials::ShadingModel::Lit;

        // Copy string storage as well as values when crossing an arena lifetime boundary.
        [[nodiscard]] AssetMaterial        Clone(Core::Memory::ArenaAllocator* arena) const
        {
            AssetMaterial copy = *this;
            copy.Name.init(arena, Name.c_str());
            copy.AlbedoTexPath.init(arena, AlbedoTexPath.c_str());
            copy.EmissiveTexPath.init(arena, EmissiveTexPath.c_str());
            copy.NormalTexPath.init(arena, NormalTexPath.c_str());
            copy.OpacityTexPath.init(arena, OpacityTexPath.c_str());
            copy.SpecularTexPath.init(arena, SpecularTexPath.c_str());
            return copy;
        }
    };

    struct AssetTexture
    {
        Rendering::Textures::TextureHandle Handle      = {};
        uuids::uuid                        TextureUUID = {};
        Core::Containers::String           Path        = {};
    };

    struct AssetNodeHierarchy
    {
        uuids::uuid                                            NodeHierarchyUUID = {};
        uuids::uuid                                            MeshUUID          = {};
        Core::Containers::Array<Helpers::NodeHierarchy>        Hierarchies       = {};
        Core::Containers::Array<Core::Maths::Mat4f>            LocalTransforms   = {};
        Core::Containers::Array<Core::Maths::Mat4f>            GlobalTransforms  = {};
        Core::Containers::Array<Core::Containers::String>      Names             = {};
        Core::Containers::Array<Core::Containers::String>      MaterialNames     = {};
        Core::Containers::UnorderedHashMap<uint32_t, uint32_t> NodeNames         = {};
        Core::Containers::UnorderedHashMap<uint32_t, uint32_t> NodeMeshes        = {};
        Core::Containers::UnorderedHashMap<uint32_t, uint32_t> NodeMaterials     = {};
    };

    struct AssetNodeRef
    {
        int         NodeHierarchyIndex = -1;
        uint32_t    AssetNodeHandle    = 0xFFFFFFFF;
        cstring     Name               = nullptr;
        uuids::uuid AssetMeshUUID      = {};

        bool        IsValid() const
        {
            return (AssetNodeHandle != 0xFFFFFFFF) && (NodeHierarchyIndex != -1);
        }
    };

    struct AssetFile
    {
        const char*                            Name      = nullptr;
        AssetNodeHierarchy                     Hierarchy = {};
        AssetMesh                              Mesh      = {};
        Core::Containers::Array<AssetMaterial> Materials = {};
        Core::Containers::Array<AssetTexture>  Textures  = {};
    };
    struct AssetImporterOutput
    {
        AssetFileType Type     = AssetFileType::UNKNOWN;
        std::string   Path     = "";
        std::string   RootPath = "";
    };

    // ImportFile cooks artifacts without ingesting live runtime assets. Callbacks
    // run synchronously; do not re-enter the same importer.
    // The output view is borrowed for the duration of the callback; copy it before deferring work.
    using ImportCompleteCallback = void (*)(void* ctx, Core::Containers::ArrayView<AssetImporterOutput> outputs);
    using ImportProgressCallback = void (*)(void* ctx, float progress);
    using ImportErrorCallback    = void (*)(void* ctx, std::string_view message);
    using ImportLogCallback      = void (*)(void* ctx, std::string_view message);

} // namespace ZEngine::Importers
