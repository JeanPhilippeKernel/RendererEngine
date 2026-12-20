#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/ECS/ComponentTypeID.h>
#include <ZEngine/ECS/EntityID.h>
#include <ZEngine/ECS/SceneDiagnostics.h>
#include <ZEngine/ZEngineDef.h>
#include <uuid.h>
#include <cstdint>

namespace ZEngine::ECS
{
    namespace SceneYAML
    {
        class Node;
    }
    class Scene;

    class SceneValue;
    class SceneValueWriter;
    class SceneBinaryReader;
    class SceneBinaryWriter;

    enum class SceneFieldClass : uint8_t
    {
        Authored       = 0,
        RuntimeDerived = 1,
        EditorOnly     = 2,
        Forbidden      = 3,
    };

    enum class SceneReferenceKind : uint8_t
    {
        Entity = 0,
        Asset  = 1,
    };

    struct SceneFieldSchema
    {
        cstring         Key   = nullptr;
        SceneFieldClass Class = SceneFieldClass::Authored;
    };

    struct SceneReference
    {
        SceneReferenceKind           Kind                   = SceneReferenceKind::Entity;
        uuids::uuid                  UUID                   = {};
        // Schema-owned descriptors, borrowed for the reference visitor call.
        // Legacy consumers may omit them; typed asset consumers validate both.
        cstring                      FieldKey               = nullptr;
        cstring                      AssetKindKey           = nullptr;
        // Optional named dependency of the referenced asset, borrowed during the visitor.
        Core::Containers::StringView RequiredDependencySlot = {};
    };

    struct SceneReferenceOccurrence
    {
        SceneReference Reference  = {};
        uuids::uuid    EntityUUID = {};
        cstring        SchemaKey  = nullptr;
    };

    using SceneReferenceOccurrenceVisitorFn = bool (*)(void* visitor_context, const SceneReferenceOccurrence& occurrence);

    // Returning false stops the walk.
    using SceneReferenceVisitorFn           = bool (*)(void* visitor_context, const SceneReference& reference);

    struct SceneUUIDRemap
    {
        void* Context                                                                       = nullptr;
        bool (*Find)(void* context, const uuids::uuid& old_uuid, uuids::uuid* out_new_uuid) = nullptr;
    };

    struct SceneReferenceFns
    {
        void* Context                                                                                                                                      = nullptr;
        bool (*Enumerate)(void* context, const SceneValue& payload, SceneReferenceVisitorFn visitor, void* visitor_context, SceneDiagnostics* diagnostics) = nullptr;
        bool (*Remap)(void* context, const SceneValue& payload, const SceneUUIDRemap& remap, SceneValueWriter* out_payload, SceneDiagnostics* diagnostics) = nullptr;
    };

    struct SceneComponentCodecFns
    {
        void* Context                                                                                                                                                                              = nullptr;
        bool (*Capture)(void* context, EntityID entity, const Scene& scene, SceneValueWriter* out_payload, SceneDiagnostics* diagnostics)                                                          = nullptr;
        bool (*PopulateCandidate)(void* context, EntityID entity, Scene& candidate, const SceneValue& payload, SceneDiagnostics* diagnostics)                                                      = nullptr;
        bool (*EncodeBinary)(void* context, const SceneValue& payload, SceneBinaryWriter* writer, SceneDiagnostics* diagnostics)                                                                   = nullptr;
        bool (*DecodeBinary)(void* context, uint32_t encoded_version, SceneBinaryReader* reader, SceneValueWriter* out_payload, SceneDiagnostics* diagnostics)                                     = nullptr;
        bool (*EncodeYAML)(void* context, const SceneValue& payload, SceneYAML::Node* out_payload, SceneDiagnostics* diagnostics)                                                                  = nullptr;
        bool (*DecodeYAML)(void* context, uint32_t encoded_version, const SceneYAML::Node& payload, SceneValueWriter* out_payload, SceneDiagnostics* diagnostics)                                  = nullptr;
        // Optional second stage, after every candidate UUID has a runtime entity.
        bool (*ResolveCandidateReferences)(void* context, EntityID entity, Scene& candidate, const SceneValue& payload, const struct SceneEntityResolver& resolver, SceneDiagnostics* diagnostics) = nullptr;
        // Conservative arena storage/growth bound, not a persisted native-layout contract.
        size_t (*CandidateMemoryBound)(uint32_t component_count)                                                                                                                                   = nullptr;
    };

    struct SceneEntityResolver
    {
        void* Context                                            = nullptr;
        EntityID (*Find)(void* context, const uuids::uuid& uuid) = nullptr;
    };

    struct SceneComponentSchemaDesc
    {
        cstring                 Key                = nullptr;
        uint32_t                Version            = 0;
        ComponentTypeID         RuntimeType        = {};
        const SceneFieldSchema* Fields             = nullptr;
        uint32_t                FieldCount         = 0;
        SceneComponentCodecFns  Codecs             = {};
        SceneReferenceFns       References         = {};
        // Explicit opt-in for every codec/reference callback, including source
        // parse validation. Context must stay immutable/alive until readers join.
        bool                    PureCandidateLocal = false;
    };

    struct SceneComponentSchema
    {
        cstring                 Key                = nullptr;
        uint32_t                Version            = 0;
        ComponentTypeID         RuntimeType        = {};
        const SceneFieldSchema* Fields             = nullptr;
        uint32_t                FieldCount         = 0;
        SceneComponentCodecFns  Codecs             = {};
        SceneReferenceFns       References         = {};
        bool                    PureCandidateLocal = false;
    };

    using SceneSchemaVisitorFn = void (*)(void* ctx, const SceneComponentSchema& schema);

    class SceneComponentSchemaRegistry
    {
    public:
        void               Initialize(Core::Memory::ArenaAllocator* arena, uint32_t capacity = 64);
        [[nodiscard]] bool IsInitialized() const;

        // Copies Key and every field key into the registry arena
        [[nodiscard]] bool Register(const SceneComponentSchemaDesc& schema, SceneDiagnostics* diagnostics);
        /// Startup/main-thread operation before dispatch. Conservative registry-wide
        /// admission: unused custom schemas also need explicit pure-codec opt-in.
        /// Failure neither freezes registration nor executes any callback.
        [[nodiscard]] bool FreezeForWorker(SceneDiagnostics* diagnostics);
        [[nodiscard]] bool Frozen() const noexcept
        {
            return m_frozen;
        }

        const SceneComponentSchema*                       FindByKey(cstring key) const;
        const SceneComponentSchema*                       FindByRuntimeType(ComponentTypeID type) const;

        void                                              ForEachCanonical(SceneSchemaVisitorFn visitor, void* ctx) const;

        [[nodiscard]] uint32_t                            Count() const;
        // Registry/arena family and callback contexts remain stable for readers.
        // This is a const storage view, not permission to rewind or allocate.
        [[nodiscard]] const Core::Memory::ArenaAllocator* StorageArena() const noexcept
        {
            return m_arena;
        }

    private:
        cstring                                       CopyKey(cstring key);

        Core::Containers::Array<SceneComponentSchema> m_schemas   = {};
        Core::Containers::Array<uint32_t>             m_canonical = {};
        Core::Memory::ArenaAllocator*                 m_arena     = nullptr;
        bool                                          m_frozen    = false;
    };
} // namespace ZEngine::ECS
