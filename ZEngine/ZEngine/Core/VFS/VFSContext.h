#pragma once
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/VFSDirectoryCache.h>
#include <ZEngine/Core/VFS/VFSFileWatcher.h>
#include <ZEngine/Core/VFS/VFSMountTable.h>
#include <atomic>
#include <mutex>

namespace ZEngine
{
    namespace Core
    {
        namespace VFS
        {
            class AssetRegistry;
        }
    } // namespace Core
} // namespace ZEngine
namespace ZEngine
{
    namespace Importers
    {
        class ImportCoordinator;
    }
} // namespace ZEngine

namespace ZEngine::Core::VFS
{
    struct VFSScanner;
    struct VFSContextTestAccess;
    struct VFSContext;

    // Captured on the context owner thread. The caller retains the inventory
    // unchanged while a worker compares it with this immutable path. A result
    // must be revalidated on the owner thread before it is used.
    class VFSRecoveryWatchPath final
    {
    public:
        [[nodiscard]] VFSResult<bool> MatchesInventory(const VFSProjectInventoryRoot&) const;
        void                          Reset() noexcept
        {
            m_context        = nullptr;
            m_observation    = 0;
            m_native_path[0] = '\0';
        }

    private:
        friend struct VFSContext;
        const VFSContext* m_context                          = nullptr;
        uint64_t          m_observation                      = 0;
        char              m_native_path[MAX_FILE_PATH_COUNT] = {};
    };

    using FileChangeListener = void (*)(void* context, const VFSPath& path, WatchEventKind kind);

    struct VFSContext : IVFSContext
    {
        /// Standalone source-independence probe: only the engine-owned VFS
        /// namespace remains readable through this context. The separately
        /// mounted cooked package uses its own context.
        void EnableEngineOnlyAudit() noexcept
        {
            m_engine_only_audit.store(true, std::memory_order_release);
        }
        [[nodiscard]] uint64_t DeniedSourceAccesses() const noexcept
        {
            return m_denied_source_accesses.load(std::memory_order_acquire);
        }
        void                                                    Initialize(Memory::ArenaAllocator* arena, size_t mount_table_capacity = 16);

        [[nodiscard]] VFSResult<VFSContextStorage>              NativeStorage() const noexcept override;

        [[nodiscard]] VFSResult<void>                           AcquirePublicationRoot(const VFSPath&, VFSPublicationRootLease*, IVFSWorkingMemoryBudget* = nullptr) override;
        [[nodiscard]] VFSResult<void>                           PreparePublicationDirectory(const VFSPath&, Helpers::Ref<VFSPublicationDirectory>*) override;
        [[nodiscard]] VFSResult<void>                           AcquireScratchRoot(const VFSPath&, VFSScratchRootLease*, IVFSWorkingMemoryBudget* = nullptr) override;
        [[nodiscard]] VFSResult<void>                           AcquireReadRoot(const VFSPath&, VFSReadRootLease*, IVFSWorkingMemoryBudget* = nullptr) override;
        [[nodiscard]] VFSResult<void>                           AcquireProjectInventoryRoot(IVFSBackend*, VFSProjectInventoryRoot*, std::span<VFSRelativePath>, IVFSWorkingMemoryBudget* = nullptr);
        // Owner-thread capture and revalidation around a worker-side disk
        // check. A matching path does not establish native watcher identity or
        // event continuity and cannot authorize clearing recovery by itself.
        [[nodiscard]] bool                                      CaptureRecoveryWatchPath(uint64_t observation, VFSRecoveryWatchPath*) const noexcept;
        [[nodiscard]] bool                                      IsRecoveryWatchPathCurrent(const VFSRecoveryWatchPath&) const noexcept;

        // Start the platform file watcher for the project root.
        // registry and coordinator are optional — pass nullptr if not yet available.
        // When a file is modified: registry->OnAssetModified + coordinator->Enqueue(Immediate)
        // When a file is deleted:  registry->OnAssetDeleted
        // When a file is renamed:  registry->OnAssetRenamed
        void                                                    InitWatcher(const char* project_root_native, VFSDirectoryCache* cache, VFSScanner* scanner, AssetRegistry* registry = nullptr, Importers::ImportCoordinator* coordinator = nullptr, FileChangeListener file_change_listener = nullptr, void* file_change_context = nullptr);

        // Scan the whole project into the registry/directory cache. Call once, after the
        // project's own backend is mounted — InitWatcher's file watcher only reacts to
        // changes from that point forward, it doesn't enumerate what's already on disk.
        void                                                    ScanProject();

        // Pump the watcher — call once per frame from MainThreadRun.
        void                                                    Tick();

        void                                                    ShutdownWatcher();

        /// Main-thread deferral of watcher delivery and context-owned scans.
        /// Direct registry mutations and direct scanner calls are not covered.
        [[nodiscard]] bool                                      TryBeginWatchDeferral(uint64_t*) noexcept override;
        [[nodiscard]] bool                                      WatchDeferralChanged(uint64_t) const noexcept override;
        [[nodiscard]] bool                                      WatchDeferralOverflowed(uint64_t) const noexcept override;
        [[nodiscard]] bool                                      WatchDeferralRevision(uint64_t, uint64_t*) const noexcept override;
        [[nodiscard]] bool                                      WatchDeferralHasCoverage(uint64_t) const noexcept override;
        [[nodiscard]] bool                                      TryBeginWatchRecoveryObservation(uint64_t*) noexcept override;
        [[nodiscard]] bool                                      WatchRecoveryObservationChanged(uint64_t) const noexcept override;
        [[nodiscard]] bool                                      WatchRecoveryObservationOverflowed(uint64_t) const noexcept override;
        [[nodiscard]] bool                                      WatchRecoveryRequired() const noexcept override;
        void                                                    EndWatchDeferral(uint64_t) noexcept override;

        [[nodiscard]] VFSImportPublication                      BeginImportPublication() override;
        void                                                    RecordImportPublicationArtifact(VFSImportPublication publication, const VFSPath& path) override;
        void                                                    EndImportPublication(VFSImportPublication publication) override;

        [[nodiscard]] VFSResult<IVFSFile*>                      Open(const VFSPath& absolute_path, VFSOpenFlags flags) override;
        void                                                    Close(IVFSFile* file) override;
        [[nodiscard]] VFSResult<Containers::Array<VFSDirEntry>> List(const VFSPath& absolute_dir, Memory::ArenaAllocator* out_arena) override;
        [[nodiscard]] VFSResult<VFSFileStat>                    Stat(const VFSPath& absolute_path) override;
        [[nodiscard]] VFSResult<bool>                           Exists(const VFSPath& absolute_path) override;
        [[nodiscard]] VFSResult<void>                           Mount(IVFSBackend* backend, const VFSPath& logical_root, int priority) override;
        [[nodiscard]] VFSResult<void>                           Unmount(const VFSPath& logical_root) override;
        [[nodiscard]] VFSResult<void>                           CreateDir(const VFSPath& absolute_path) override;
        [[nodiscard]] VFSResult<void>                           CreateDirExclusive(const VFSPath& absolute_path) override;
        [[nodiscard]] VFSResult<void>                           Remove(const VFSPath& absolute_path) override;
        [[nodiscard]] VFSResult<void>                           RemoveAll(const VFSPath& absolute_path) override;
        [[nodiscard]] VFSResult<void>                           Rename(const VFSPath& src, const VFSPath& dst) override;
        [[nodiscard]] VFSResult<void>                           RenameNoReplace(const VFSPath& src, const VFSPath& dst) override;
        void                                                    Shutdown() override;

    private:
        [[nodiscard]] bool DenySourceAccess(const VFSPath& path) const noexcept
        {
            if (!m_engine_only_audit.load(std::memory_order_acquire) || (path.ComponentCount() && path.ComponentAt(0).Equals("ZodiacEngine")))
            {
                return false;
            }
            m_denied_source_accesses.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        std::atomic<bool>             m_engine_only_audit      = false;
        mutable std::atomic<uint64_t> m_denied_source_accesses = 0;
        friend struct VFSContextTestAccess;

        struct ImportPublicationState
        {
            VFSImportPublication             Publication      = {};
            uint64_t                         StartedAtNs      = 0;
            uint32_t                         Depth            = 0;
            bool                             RequiresScan     = false;
            Containers::Array<VFSPath>       Artifacts        = {};
            Containers::Array<VFSPath>       DirtyDirectories = {};
            Containers::Array<VFSWatchEvent> DeferredEvents   = {};
        };

        struct CompletedImportPublication
        {
            uint64_t                   StartedAtNs   = 0;
            uint64_t                   SettleUntilNs = 0;
            bool                       RequiresScan  = false;
            Containers::Array<VFSPath> Artifacts     = {};
        };

        [[nodiscard]] VFSResult<ResolveResult> ResolveWritable(const VFSPath& path) const;
        [[nodiscard]] VFSResult<VFSPath>       ToRelativeVFSPath(cstring native) const;
        [[nodiscard]] bool                     IsPublicationEvent(uint64_t started_at_ns, const Containers::Array<VFSPath>& artifacts, const VFSWatchEvent& event) const;
        [[nodiscard]] bool                     IsPublicationArtifact(const Containers::Array<VFSPath>& artifacts, const VFSPath& path) const;
        void                                   HandleWatchEvent(const VFSWatchEvent& event);
        void                                   RequireWatchRecovery() noexcept;
        [[nodiscard]] bool                     BeginWatchDeferral(uint64_t*, bool recovery) noexcept;
        void                                   DeliverWatchEvent(const VFSWatchEvent& event);
        void                                   ReplayDeferredWatchEvents();
        void                                   ProcessWatchEvent(const VFSWatchEvent& event);
        void                                   FlushDeferredImportScan();

        VFSMountTable                          m_mount_table = {};
        Memory::ArenaAllocator*                m_arena       = nullptr;
        mutable std::mutex                     m_arena_mutex;

        IVFSPlatformWatcher*                   m_platform_watcher                                                  = nullptr;
        VFSFileWatcher*                        m_file_watcher                                                      = nullptr;
        VFSDirectoryCache*                     m_directory_cache                                                   = nullptr;
        VFSScanner*                            m_scanner                                                           = nullptr;
        bool                                   m_rescan_requested                                                  = false;
        AssetRegistry*                         m_registry                                                          = nullptr;
        Importers::ImportCoordinator*          m_coordinator                                                       = nullptr;
        FileChangeListener                     m_file_change_listener                                              = nullptr;
        void*                                  m_file_change_context                                               = nullptr;
        char                                   m_project_root_native[MAX_FILE_PATH_COUNT]                          = {};

        // Native watchers observe filesystem changes asynchronously. Keep each
        // completed publication long enough for the raw event and its debounce
        // window to drain before a single reconciliation scan is allowed through.
        static constexpr uint64_t              IMPORT_PUBLICATION_SETTLE_NS                                        = 500'000'000ULL;
        static constexpr uint32_t              COMPLETED_IMPORT_PUBLICATION_COUNT                                  = 8;

        ImportPublicationState                 m_active_import_publication                                         = {};
        CompletedImportPublication             m_completed_import_publications[COMPLETED_IMPORT_PUBLICATION_COUNT] = {};
        uint32_t                               m_next_completed_import_publication                                 = 0;
        uint64_t                               m_next_import_publication_id                                        = 1;
        static constexpr uint32_t              MAX_DEFERRED_WATCH_EVENTS                                           = 64;
        static constexpr uint32_t              WATCH_REPLAY_PER_TICK                                               = 16;
        VFSWatchEvent*                         m_deferred_watch_events                                             = nullptr;
        uint32_t                               m_deferred_watch_head                                               = 0;
        uint32_t                               m_deferred_watch_count                                              = 0;
        uint64_t                               m_watch_deferral_id                                                 = 0;
        uint64_t                               m_deferred_watch_revision                                           = 0;
        uint64_t                               m_next_watch_deferral_id                                            = 1;
        bool                                   m_watch_deferral_changed                                            = false;
        bool                                   m_deferred_watch_overflow                                           = false;
        bool                                   m_watch_recovery_required                                           = false;
        uint64_t                               m_watch_recovery_generation                                         = 0;
        uint64_t                               m_observed_recovery_generation                                      = 0;
        uint64_t                               m_observed_registry_generation                                      = 0;
        AssetRegistry*                         m_observed_recovery_registry                                        = nullptr;
        bool                                   m_observing_recovery                                                = false;
        bool                                   m_recovery_observation_lost                                         = false;
        bool                                   m_replaying_watch_events                                            = false;
    };

} // namespace ZEngine::Core::VFS
