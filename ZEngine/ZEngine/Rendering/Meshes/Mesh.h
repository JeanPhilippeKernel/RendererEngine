#pragma once
#include <ZEngine/Core/Maths/Vec.h>
#include <ZEngine/Rendering/Materials/MaterialAlpha.h>
#include <ZEngine/Rendering/Materials/MaterialShading.h>
#include <ZEngine/ZEngineDef.h>

#define INVALID_MAP_HANDLE 0xFFFFFFFFu

namespace ZEngine::Rendering::Meshes
{

    enum class MeshType
    {
        CUSTOM = 0,
        CUBE   = 1,
        QUAD   = 2,
        SQUARE = 3
    };

    struct MeshAllocation
    {
        uint32_t VertexOffset           = 0;
        uint32_t VertexCount            = 0;
        uint32_t IndexOffset            = 0;
        uint32_t IndexCount             = 0;
        uint32_t SubMeshAllocationCount = 0;
        uint32_t InstanceCount          = 0;
    };

    struct SubMeshAllocation : public MeshAllocation
    {
        uint32_t TransformId = 0xFFFFFFFFu;
        uint32_t MaterialId  = 0xFFFFFFFFu;
        /// Per-frame object-selection token. Zero is the background/miss token.
        uint32_t PickToken   = 0;
    };

    static_assert(sizeof(SubMeshAllocation) == 36, "SubMeshAllocation must match DrawData std430 layout");

    struct MeshVNext
    {
        uint32_t VertexCount          = 0;
        uint32_t IndexCount           = 0;
        uint32_t VertexOffset         = 0;
        uint32_t IndexOffset          = 0;
        uint32_t StreamOffset         = 0;
        uint32_t IndexStreamOffset    = 0;
        uint32_t VertexUnitStreamSize = 0;
        uint32_t IndexUnitStreamSize  = 0;
        uint32_t TotalByteSize        = 0;
    };

    struct alignas(16) MeshMaterial
    {
        ZEngine::Core::Maths::Vec4f AmbientColor   = {1.f, 1.f, 1.f, 1.f};
        ZEngine::Core::Maths::Vec4f EmissiveColor  = {};
        ZEngine::Core::Maths::Vec4f AlbedoColor    = {1.f, 1.f, 1.f, 1.f};
        ZEngine::Core::Maths::Vec4f SpecularColor  = {1.f, 1.f, 1.f, 1.f};
        ZEngine::Core::Maths::Vec4f RoughnessColor = {1.f, 1.f, 1.f, 1.f};
        ZEngine::Core::Maths::Vec4f Factors        = {1.f, 1.f, 1.f, 1.f}; // {x : transparency, y : Metallic, z : AlphaTest, w : _padding}
        uint32_t                    EmissiveMap    = INVALID_MAP_HANDLE;
        uint32_t                    AlbedoMap      = INVALID_MAP_HANDLE;
        uint32_t                    SpecularMap    = INVALID_MAP_HANDLE;
        uint32_t                    NormalMap      = INVALID_MAP_HANDLE;
        uint32_t                    OpacityMap     = INVALID_MAP_HANDLE;
        Materials::AlphaMode        AlphaMode      = Materials::AlphaMode::Legacy;
        Materials::ShadingModel     Shading        = Materials::ShadingModel::Lit;
    };
    static_assert(sizeof(MeshMaterial) == 128, "Material arrays must match the std140 shader stride");

    struct MaterialFile
    {
        char AlbedoTexture[MAX_FILE_PATH_COUNT]   = {0};
        char EmissiveTexture[MAX_FILE_PATH_COUNT] = {0};
        char NormalTexture[MAX_FILE_PATH_COUNT]   = {0};
        char OpacityTexture[MAX_FILE_PATH_COUNT]  = {0};
        char SpecularTexture[MAX_FILE_PATH_COUNT] = {0};
    };
} // namespace ZEngine::Rendering::Meshes
