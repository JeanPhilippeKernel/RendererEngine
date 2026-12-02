#pragma once
#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/Core/Memory/SlabAllocationRoute.h>
#include <ZEngine/ECS/ActorManager.h>
#include <ZEngine/ECS/Scene.h>
#include <ZEngine/ECS/SceneDocument.h>
#include <ZEngine/ECS/SceneStorage.h>
#include <ZEngine/ECS/WorldCommands.h>
#include <ZEngine/ECS/WorldTick.h>
#include <ZEngine/Managers/AssetCacheLease.h>
#include <ZEngine/Managers/CookedObjectSnapshot.h>
#include <memory>

namespace ZEngine::Managers
{
    class CookedPackageSnapshot;
}

namespace ZEngine::ECS
{
    /// Stable-address engine owner, transferable through unique ownership. No
    /// editor path, UI policy, active engine binding or GPU residency is implied.
    /// The storage lease outlives actors, ECS, document and their borrowed views.
    class SceneInstance final : public Core::Memory::NativePageObject<SceneInstance>
    {
    public:
        ~SceneInstance();
        SceneInstance(const SceneInstance&)                       = delete;
        SceneInstance&            operator=(const SceneInstance&) = delete;

        /// Creates an initialized empty world and bound, empty actor manager.
        /// Failure preserves both the supplied lease and the output owner.
        [[nodiscard]] static bool Create(SceneStorageLease&& storage, std::unique_ptr<SceneInstance>* out, SceneDiagnostics* diagnostics);

        /// One reconstruction attempt, reusing SceneDocument's population path.
        /// Success takes the document; failure preserves it and requires discard
        /// of this unpublished instance. Never fabricates actors or invokes OnCreate.
        [[nodiscard]] bool        Populate(SceneDocument&& document, const SceneComponentSchemaRegistry& schemas, SceneDiagnostics* diagnostics);

        /// @brief Capture an independent in-memory authoring snapshot into this owner.
        /// @details The caller must freeze authoring while this synchronous capture
        /// runs. The finite workspace is reserved inside this instance's storage;
        /// failure requires discarding the unpublished instance.
        [[nodiscard]] bool        CaptureAuthoring(const Scene& source, const SceneDocumentSettingsView& settings, const SceneComponentSchemaRegistry& schemas, size_t working_bytes, SceneDiagnostics* diagnostics, const SceneDocumentLimits& limits = {});

        /// Exclusive unpublished-owner path. Input, libyaml, migrations, decoded
        /// tree and fixed codec scratch share one slab carved from the lease.
        /// Failure requires discarding this instance; no document escapes it.
        [[nodiscard]] bool        ReadSource(Core::VFS::IVFSContext& vfs, const Core::VFS::VFSPath& path, const SceneComponentSchemaRegistry& schemas, size_t working_bytes, SceneDiagnostics* diagnostics, const SceneDocumentLimits& limits = {}, const SceneMigrationRegistry* migrations = nullptr);
        [[nodiscard]] bool        PopulateSource(const SceneComponentSchemaRegistry& schemas, SceneDiagnostics* diagnostics);

        /// Decode an already verified private object snapshot into this owner's
        /// bounded document route. This alone does not authorize population.
        [[nodiscard]] bool        ReadCooked(const Managers::CookedObjectSnapshot& object, const SceneComponentSchemaRegistry& schemas, size_t working_bytes, SceneDiagnostics* diagnostics, const SceneDocumentLimits& limits = {});
        /// Require the selected manifest object and its complete typed scene
        /// references before allowing population of the unpublished world.
        [[nodiscard]] bool        ReadVerifiedCooked(const Managers::CookedPackageSnapshot& package, const Managers::CookedObjectSnapshot& object, const SceneComponentSchemaRegistry& schemas, size_t working_bytes, SceneDiagnostics* diagnostics, const SceneDocumentLimits& limits = {}, const std::atomic<bool>* cancelled = nullptr);
        [[nodiscard]] bool        PopulateCooked(const SceneComponentSchemaRegistry& schemas, SceneDiagnostics* diagnostics);
        /// True only for the manifest and selected scene that authorized this
        /// owner's cooked reconstruction.
        [[nodiscard]] bool        MatchesCookedClosure(const Core::Hash::Digest256& manifest, const uuids::uuid& scene) const noexcept;

        /// Adapter rollback only: return the input snapshot before immediately
        /// discarding an unpublished instance whose later preparation failed.
        /// Internally routed documents cannot escape their storage owner.
        [[nodiscard]] bool        TryReleaseDocumentForDiscard(SceneDocument* out) noexcept;

        struct DocumentMemoryUsage
        {
            size_t Capacity  = 0;
            size_t Allocated = 0;
            size_t Working   = 0;
            size_t Peak      = 0;
        };
        /// Query on the exclusive owner thread, or after worker Ready/join.
        [[nodiscard]] DocumentMemoryUsage DocumentMemory() const noexcept
        {
            return {m_document_route.Capacity(), m_document_route.AllocatedBytes(), m_document_route.WorkingBytes(), m_document_route.PeakBytes()};
        }
        /// Allocation-free diagnostics, called only by the exclusive owner.
        /// Arena charges include nested document/editor reservations; document
        /// charge peaks are a breakdown, not additional arena backing or RSS.
        void                 RecordMemoryUsage() const noexcept;

        [[nodiscard]] Scene& World() noexcept
        {
            return m_world;
        }
        [[nodiscard]] const Scene& World() const noexcept
        {
            return m_world;
        }
        [[nodiscard]] ActorManager& Actors() noexcept
        {
            return m_actors;
        }
        [[nodiscard]] const ActorManager& Actors() const noexcept
        {
            return m_actors;
        }
        [[nodiscard]] const SceneDocument& Document() const noexcept
        {
            return m_document;
        }
        [[nodiscard]] WorldCommands& Commands() noexcept
        {
            return m_commands;
        }
        [[nodiscard]] const WorldCommands& Commands() const noexcept
        {
            return m_commands;
        }
        [[nodiscard]] WorldTick& Tick() noexcept
        {
            return m_tick;
        }
        [[nodiscard]] const WorldTick& Tick() const noexcept
        {
            return m_tick;
        }
        [[nodiscard]] Core::Memory::ArenaAllocator* Arena() const noexcept
        {
            return m_storage.Arena();
        }
        [[nodiscard]] Managers::AssetCacheLease& SourceAssets() noexcept
        {
            return m_source_assets;
        }
        [[nodiscard]] const Managers::AssetCacheLease& SourceAssets() const noexcept
        {
            return m_source_assets;
        }

    private:
        enum class OwnedDocumentKind : uint8_t
        {
            None,
            Source,
            Cooked,
            Captured,
        };
        SceneInstance() = default;
        [[nodiscard]] bool                PopulateDocument(const SceneDocument& document, const SceneComponentSchemaRegistry& schemas, SceneDiagnostics* diagnostics);

        SceneStorageLease                 m_storage              = {};
        Managers::AssetCacheLease         m_source_assets        = {};
        Core::Memory::SlabAllocationRoute m_document_route       = {};
        SceneDocument                     m_document             = {};
        Scene                             m_world                = {};
        ActorManager                      m_actors               = {};
        WorldCommands                     m_commands             = {};
        WorldTick                         m_tick                 = {};
        bool                              m_initialized          = false;
        bool                              m_population_attempted = false;
        bool                              m_cooked_validated     = false;
        Core::Hash::Digest256             m_cooked_manifest      = {};
        OwnedDocumentKind                 m_owned_document_kind  = OwnedDocumentKind::None;
    };
} // namespace ZEngine::ECS
