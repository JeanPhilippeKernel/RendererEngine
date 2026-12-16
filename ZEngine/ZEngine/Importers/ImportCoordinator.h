#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <ZEngine/Importers/IAssetImporter.h>
#include <ZEngine/Importers/ImportJob.h>
#include <ZEngine/Importers/ImportQueue.h>
#include <ZEngine/ZEngineDef.h>
#include <uuid.h>
#include <atomic>
#include <mutex>

namespace ZEngine::Importers
{
    struct ImportProgress
    {
        uint32_t Total     = 0;
        uint32_t Completed = 0;
        uint32_t Failed    = 0;
    };

    class ImportCoordinator
    {
    public:
        /// Exclusive pause of coordinator dispatch. The coordinator must outlive
        /// the lease. Queued jobs remain queued and resume after Reset(). This
        /// does not stop direct importer calls or file-watcher registry changes.
        class DispatchPause final
        {
        public:
            DispatchPause() = default;
            ~DispatchPause();
            DispatchPause(const DispatchPause&)            = delete;
            DispatchPause& operator=(const DispatchPause&) = delete;
            DispatchPause(DispatchPause&& other) noexcept;
            DispatchPause& operator=(DispatchPause&& other) noexcept;
            explicit       operator bool() const noexcept
            {
                return m_owner != nullptr;
            }
            void Reset() noexcept;

        private:
            friend class ImportCoordinator;
            ImportCoordinator* m_owner = nullptr;
        };

        /// Nonblocking: succeeds only between dispatch ticks and after every
        /// accepted worker, callback and enqueue operation has returned. New
        /// enqueue requests are rejected while paused. Failure preserves
        /// output; an existing pause, if any, remains in effect.
        [[nodiscard]] bool TryPauseDispatch(DispatchPause* output) noexcept;
        void               EnableImportDenialAudit() noexcept
        {
            m_deny_import.store(true, std::memory_order_release);
        }
        [[nodiscard]] uint64_t DeniedImportCount() const noexcept
        {
            return m_denied_imports.load(std::memory_order_acquire);
        }
        static constexpr uint32_t MAX_IMPORTERS      = 16;
        static constexpr uint32_t JOBS_PER_TICK      = 4;
        static constexpr uint32_t MAX_REQUEUE_COUNT  = 3;
        static constexpr uint32_t MAX_IN_FLIGHT_JOBS = 64;

        void                      Initialize(Core::Memory::ArenaAllocator* arena, Core::VFS::IVFSContext* vfs_ctx, Core::VFS::AssetRegistry* registry);

        // Register a concrete importer. Ownership is not transferred; caller ensures lifetime.
        void                      RegisterImporter(IAssetImporter* importer);
        /// Call only after importer registration is complete. No source or
        /// sidecar is read or changed by this routing query.
        [[nodiscard]] bool        SupportsImport(const Core::VFS::VFSPath& path) const;

        // Enqueue a single asset. Returns the asset UUID from the meta file so callers
        // can act immediately (e.g. create a scene instance) regardless of whether the
        // import runs now or was already cached. Returns a null UUID on failure;
        // a rejected request does not invoke its callback.
        uuids::uuid               Enqueue(Core::VFS::VFSPath path, ImportPriority priority = ImportPriority::Normal, ImportCallback cb = {});
        /// Require an existing sidecar with this identity before enqueueing.
        /// A refusal never invokes the callback or rewrites a different sidecar.
        uuids::uuid               EnqueueExpected(Core::VFS::VFSPath path, const uuids::uuid& expected, ImportPriority priority = ImportPriority::Normal, ImportCallback cb = {});

        // Enqueue multiple paths at Normal priority (scanner batch).
        void                      EnqueueBatch(const Core::Containers::Array<Core::VFS::VFSPath>& paths);

        // Called once per render frame from MainThreadRun.
        // Pops up to JOBS_PER_TICK jobs and dispatches them to ThreadPoolHelper.
        // Jobs whose dependencies are not satisfied are requeued with RequeueCount++.
        void                      Tick();

        /// Owner-thread teardown: close admission and wait for current enqueue
        /// and dispatch calls to return. Do not call from an import callback.
        void                      BeginShutdown();
        /// After worker tasks have drained, fail all remaining queued jobs and
        /// deliver their callbacks before callback owners are destroyed. False
        /// means workers or another drain are still active; retry after they end.
        [[nodiscard]] bool        FinishShutdown();

        // Thread-safe snapshot of import counters.
        ImportProgress            GetProgress() const;

        uint32_t                  QueueSize() const
        {
            return m_queue.Size();
        }

    private:
        uuids::uuid EnqueueInternal(Core::VFS::VFSPath, ImportPriority, ImportCallback, const uuids::uuid* expected);
        friend struct ImportCoordinatorTestAccess;
        enum class DispatchState : uint8_t
        {
            Idle,
            Dispatching,
            Paused
        };
        std::atomic<DispatchState> m_dispatch_state{DispatchState::Idle};
        std::mutex                 m_enqueue_mutex     = {};
        uint32_t                   m_active_enqueues   = 0;
        std::atomic<bool>          m_deny_import       = false;
        std::atomic<bool>          m_shutdown          = false;
        std::atomic<bool>          m_shutdown_draining = false;
        std::atomic<uint64_t>      m_denied_imports    = 0;
        struct ImportTask
        {
            ImportCoordinator* Owner    = nullptr;
            ImportJob          Job      = {};
            IAssetImporter*    Importer = nullptr;
            uint32_t           Slot     = 0;
        };

        Core::Containers::Array<IAssetImporter*> m_importers;
        ImportQueue                              m_queue;
        Core::VFS::IVFSContext*                  m_vfs_ctx  = nullptr;
        Core::VFS::AssetRegistry*                m_registry = nullptr;
        Core::Memory::ArenaAllocator*            m_arena    = nullptr;

        PaddedAtomic<uint32_t>                   m_total{};
        PaddedAtomic<uint32_t>                   m_completed{};
        PaddedAtomic<uint32_t>                   m_failed{};
        ImportTask                               m_tasks[MAX_IN_FLIGHT_JOBS]       = {};
        PaddedAtomic<bool>                       m_task_in_use[MAX_IN_FLIGHT_JOBS] = {};

        IAssetImporter*                          Route(const char* ext) const;
        bool                                     DependenciesSatisfied(const Core::VFS::VFSPath& path) const;
        bool                                     TryAcquireTask(uint32_t& out_slot);
        void                                     ReleaseTask(uint32_t slot);
        void                                     Requeue(const ImportJob& job);
        static void                              RunImportTask(void* context);
        static void                              ExtractExtension(const Core::VFS::VFSPath& path, char out_ext[16]);
    };
} // namespace ZEngine::Importers
