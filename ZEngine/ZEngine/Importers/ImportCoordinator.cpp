#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/Registry/AssetRecord.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Importers/ImportCoordinator.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <ZEngine/ZEngineDef.h>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

namespace ZEngine::Importers
{
    ImportCoordinator::DispatchPause::~DispatchPause()
    {
        Reset();
    }

    ImportCoordinator::DispatchPause::DispatchPause(DispatchPause&& other) noexcept : m_owner(std::exchange(other.m_owner, nullptr)) {}

    ImportCoordinator::DispatchPause& ImportCoordinator::DispatchPause::operator=(DispatchPause&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_owner = std::exchange(other.m_owner, nullptr);
        }
        return *this;
    }

    void ImportCoordinator::DispatchPause::Reset() noexcept
    {
        if (m_owner)
        {
            m_owner->m_dispatch_state.store(DispatchState::Idle, std::memory_order_release);
            m_owner = nullptr;
        }
    }

    bool ImportCoordinator::TryPauseDispatch(DispatchPause* output) noexcept
    {
        if (!output || *output || !m_vfs_ctx)
        {
            return false;
        }
        std::unique_lock admission_lock(m_enqueue_mutex, std::try_to_lock);
        if (!admission_lock.owns_lock())
        {
            return false;
        }
        if (m_shutdown.load(std::memory_order_acquire))
        {
            return false;
        }
        DispatchState expected = DispatchState::Idle;
        if (!m_dispatch_state.compare_exchange_strong(expected, DispatchState::Paused, std::memory_order_acq_rel))
        {
            return false;
        }
        // Dispatch cannot acquire another slot while paused. Workers release
        // their slot only after publishing their result and invoking callbacks.
        if (m_active_enqueues)
        {
            m_dispatch_state.store(DispatchState::Idle, std::memory_order_release);
            return false;
        }
        for (const auto& active : m_task_in_use)
        {
            if (active.value.load(std::memory_order_acquire))
            {
                m_dispatch_state.store(DispatchState::Idle, std::memory_order_release);
                return false;
            }
        }
        output->m_owner = this;
        return true;
    }

    void ImportCoordinator::Initialize(Core::Memory::ArenaAllocator* arena, Core::VFS::IVFSContext* vfs_ctx, Core::VFS::AssetRegistry* registry)
    {
        m_arena    = arena;
        m_vfs_ctx  = vfs_ctx;
        m_registry = registry;
        m_importers.init(arena, MAX_IMPORTERS);
        m_queue.Initialize(arena);
        m_total.value.store(0, std::memory_order_relaxed);
        m_completed.value.store(0, std::memory_order_relaxed);
        m_failed.value.store(0, std::memory_order_relaxed);
        m_shutdown.store(false, std::memory_order_relaxed);
        m_shutdown_draining.store(false, std::memory_order_relaxed);
        for (uint32_t i = 0; i < MAX_IN_FLIGHT_JOBS; ++i)
        {
            m_task_in_use[i].value.store(false, std::memory_order_relaxed);
        }
    }

    void ImportCoordinator::RegisterImporter(IAssetImporter* importer)
    {
        ZENGINE_VALIDATE_ASSERT(importer != nullptr, "ImportCoordinator::RegisterImporter: null importer")
        ZENGINE_VALIDATE_ASSERT(m_importers.size() < MAX_IMPORTERS, "ImportCoordinator::RegisterImporter: MAX_IMPORTERS reached")
        m_importers.push(importer);
    }

    bool ImportCoordinator::SupportsImport(const Core::VFS::VFSPath& path) const
    {
        if (!path.IsValid() || path.IsRoot())
        {
            return false;
        }
        char extension[16] = {};
        ExtractExtension(path, extension);
        return extension[0] && Route(extension);
    }

    uuids::uuid ImportCoordinator::Enqueue(Core::VFS::VFSPath path, ImportPriority priority, ImportCallback cb)
    {
        return EnqueueInternal(path, priority, cb, nullptr);
    }

    uuids::uuid ImportCoordinator::EnqueueExpected(Core::VFS::VFSPath path, const uuids::uuid& expected, ImportPriority priority, ImportCallback cb)
    {
        return expected.is_nil() ? uuids::uuid{} : EnqueueInternal(path, priority, cb, &expected);
    }

    uuids::uuid ImportCoordinator::EnqueueInternal(Core::VFS::VFSPath path, ImportPriority priority, ImportCallback cb, const uuids::uuid* expected)
    {
        if (m_deny_import.load(std::memory_order_acquire))
        {
            m_denied_imports.fetch_add(1, std::memory_order_relaxed);
            return {};
        }
        if (!m_vfs_ctx)
        {
            return {};
        }
        {
            std::lock_guard lock(m_enqueue_mutex);
            if (m_shutdown.load(std::memory_order_acquire) || m_dispatch_state.load(std::memory_order_acquire) == DispatchState::Paused || m_active_enqueues == UINT32_MAX)
            {
                return {};
            }
            ++m_active_enqueues;
        }
        struct EnqueueGuard
        {
            std::mutex& Mutex;
            uint32_t&   Count;
            ~EnqueueGuard()
            {
                std::lock_guard lock(Mutex);
                --Count;
            }
        } enqueue_guard{m_enqueue_mutex, m_active_enqueues};

        // Compute source hash and read/create .meta
        auto hash_result = Core::VFS::MetaFileIO::ComputeHash(*m_vfs_ctx, path);
        if (hash_result.Failed())
        {
            ZENGINE_CORE_ERROR("[ImportCoordinator] Enqueue: could not hash '{}' (VFS error {})", path.CStr(), static_cast<uint32_t>(hash_result.Error()))
            return {};
        }
        auto meta_result = Core::VFS::MetaFileIO::GetOrCreate(*m_vfs_ctx, path, "ImportCoordinator", hash_result.Value(), false, expected);
        if (!meta_result.Succeeded())
        {
            ZENGINE_CORE_ERROR("[ImportCoordinator] Enqueue: MetaFileIO::GetOrCreate failed for '{}' (VFS write permission?)", path.CStr())
            return {};
        }

        ImportJob job          = {};
        job.Path               = path;
        job.Meta               = meta_result.Value();
        job.Priority           = priority;
        job.Callback           = cb;

        uuids::uuid asset_uuid = job.Meta.AssetUUID;

        // Count before publishing the job: a concurrent Tick may dispatch and
        // finish it as soon as the queue lock is released.
        m_total.value.fetch_add(1, std::memory_order_relaxed);
        const auto queued = m_queue.Enqueue(job);
        if (queued != ImportQueue::EnqueueResult::Inserted)
        {
            m_total.value.fetch_sub(1, std::memory_order_relaxed);
        }
        if (queued == ImportQueue::EnqueueResult::Rejected)
        {
            return {};
        }

        return asset_uuid;
    }

    void ImportCoordinator::EnqueueBatch(const Core::Containers::Array<Core::VFS::VFSPath>& paths)
    {
        for (size_t i = 0; i < paths.size(); ++i)
        {
            Enqueue(paths[i], ImportPriority::Normal);
        }
    }

    IAssetImporter* ImportCoordinator::Route(const char* ext) const
    {
        for (size_t i = 0; i < m_importers.size(); ++i)
        {
            if (m_importers[i]->CanImport(ext))
            {
                return m_importers[i];
            }
        }
        return nullptr;
    }

    bool ImportCoordinator::DependenciesSatisfied(const Core::VFS::VFSPath& path) const
    {
        if (!m_registry)
        {
            return true;
        }

        const Core::VFS::AssetRecord* rec = m_registry->FindByPath(path);
        if (!rec)
        {
            return true; // not yet registered — no known deps, allow
        }

        Core::Containers::Array<uuids::uuid> deps = {};
        deps.init(m_arena, 8);
        m_registry->GetGraph().CopyDependencies(rec->UUID, deps);

        for (size_t i = 0; i < deps.size(); ++i)
        {
            const Core::VFS::AssetRecord* dep = m_registry->FindByUUID(deps[i]);
            if (!dep || dep->State != Core::VFS::AssetState::Loaded)
            {
                return false;
            }
        }
        return true;
    }

    void ImportCoordinator::ExtractExtension(const Core::VFS::VFSPath& path, char out_ext[16])
    {
        out_ext[0]                      = '\0';
        Core::VFS::VFSPathComponent ext = path.Extension();
        if (ext.Empty() || !ext.Data)
        {
            return;
        }
        // Skip leading dot
        const char* src = ext.Data;
        size_t      len = ext.Length;
        if (len > 0 && src[0] == '.')
        {
            ++src;
            --len;
        }
        size_t copy = len < 15 ? len : 15;
        Helpers::secure_memcpy(out_ext, 16, src, copy);
        out_ext[copy] = '\0';
    }

    bool ImportCoordinator::TryAcquireTask(uint32_t& out_slot)
    {
        for (uint32_t i = 0; i < MAX_IN_FLIGHT_JOBS; ++i)
        {
            bool available = false;
            if (m_task_in_use[i].value.compare_exchange_strong(available, true, std::memory_order_acq_rel))
            {
                out_slot = i;
                return true;
            }
        }
        return false;
    }

    void ImportCoordinator::ReleaseTask(uint32_t slot)
    {
        ZENGINE_VALIDATE_ASSERT(slot < MAX_IN_FLIGHT_JOBS, "ImportCoordinator::ReleaseTask: invalid task slot")
        m_task_in_use[slot].value.store(false, std::memory_order_release);
    }

    void ImportCoordinator::Requeue(const ImportJob& job)
    {
        const auto queued = m_queue.Enqueue(job);
        if (queued == ImportQueue::EnqueueResult::Inserted)
        {
            return;
        }
        // A merged queued job already contributes its own pending count.
        m_total.value.fetch_sub(1, std::memory_order_relaxed);
        if (queued == ImportQueue::EnqueueResult::Rejected)
        {
            if (m_registry && !m_queue.Contains(job.Path))
            {
                m_registry->SetState(job.Meta.AssetUUID, Core::VFS::AssetState::Failed);
            }
            m_failed.value.fetch_add(1, std::memory_order_relaxed);
            job.InvokeCallbacks(false);
        }
    }

    void ImportCoordinator::RunImportTask(void* context)
    {
        ImportTask*                    task                = static_cast<ImportTask*>(context);
        ImportCoordinator*             coordinator         = task->Owner;
        ImportJob&                     job                 = task->Job;

        Core::VFS::AssetRecordSnapshot before              = {};
        const bool                     existed_before      = coordinator->m_registry && coordinator->m_registry->TryReadRecord(job.Meta.AssetUUID, &before);
        const uint64_t                 recovery_generation = coordinator->m_registry ? coordinator->m_registry->WatchRecoveryGeneration() : 0;
        auto                           result              = task->Importer->Import(*coordinator->m_vfs_ctx, job.Path, job.Meta);
        bool                           succeeded           = result.Succeeded();

        if (succeeded && coordinator->m_registry)
        {
            // A successful decoder is not sufficient: the sidecar and the
            // registry must still describe this job before readiness is sent.
            const auto                     updated_meta = Core::VFS::MetaFileIO::Read(*coordinator->m_vfs_ctx, job.Path);
            // The source can change after enqueue or while the importer reads
            // it. Never publish the old receipt as loaded when the bytes now
            // disagree with the job's source hash.
            const auto                     source_hash  = Core::VFS::MetaFileIO::ComputeHash(*coordinator->m_vfs_ctx, job.Path);
            Core::VFS::AssetRecordSnapshot record       = {};
            succeeded                                   = updated_meta.Succeeded() && updated_meta.Value().AssetUUID == job.Meta.AssetUUID && updated_meta.Value().SourceHash == job.Meta.SourceHash && source_hash.Succeeded() && source_hash.Value() == job.Meta.SourceHash && coordinator->m_registry->WatchRecoveryGeneration() == recovery_generation && coordinator->m_registry->TryReadRecord(job.Meta.AssetUUID, &record) && (!existed_before || record.Handle == before.Handle) && (!record.Record.Path.IsValid() || record.Record.Path == job.Path) &&
                                                          coordinator->m_registry->TryFinishImport(record, updated_meta.Value()) && coordinator->m_registry->WatchRecoveryGeneration() == recovery_generation;
            if (!succeeded)
            {
                // Importers can have changed CPU/GPU state before publication
                // failed. Do not report success or overwrite a newer record.
                coordinator->m_registry->MarkWatchRecoveryRequired();
            }
        }
        if (succeeded)
        {
            ZENGINE_CORE_INFO("[ImportCoordinator] Imported '{}'", job.Path.CStr())
            job.InvokeCallbacks(true);
            coordinator->m_completed.value.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            std::snprintf(job.DiagnosticMessage, sizeof(job.DiagnosticMessage), "Import failed");
            ZENGINE_CORE_ERROR("[ImportCoordinator] Failed to import '{}' — {}", job.Path.CStr(), job.DiagnosticMessage)
            if (coordinator->m_registry && result.Failed())
            {
                coordinator->m_registry->SetState(job.Meta.AssetUUID, Core::VFS::AssetState::Failed);
            }
            job.InvokeCallbacks(false);
            coordinator->m_failed.value.fetch_add(1, std::memory_order_relaxed);
        }
        coordinator->m_total.value.fetch_sub(1, std::memory_order_relaxed);
        coordinator->ReleaseTask(task->Slot);
    }

    void ImportCoordinator::Tick()
    {
        if (!m_vfs_ctx || m_shutdown.load(std::memory_order_acquire))
        {
            return;
        }

        {
            std::lock_guard admission_lock(m_enqueue_mutex);
            DispatchState   expected = DispatchState::Idle;
            if (m_shutdown.load(std::memory_order_acquire) || !m_dispatch_state.compare_exchange_strong(expected, DispatchState::Dispatching, std::memory_order_acq_rel))
            {
                return;
            }
        }
        struct DispatchGuard
        {
            std::atomic<DispatchState>& State;
            ~DispatchGuard()
            {
                State.store(DispatchState::Idle, std::memory_order_release);
            }
        } guard{m_dispatch_state};

        if (m_shutdown.load(std::memory_order_acquire))
        {
            return;
        }

        for (uint32_t i = 0; i < JOBS_PER_TICK; ++i)
        {
            ImportJob job = {};
            if (!m_queue.TryPop(job))
            {
                break;
            }

            // Dependency check
            if (!DependenciesSatisfied(job.Path))
            {
                if (job.RequeueCount >= MAX_REQUEUE_COUNT)
                {
                    std::snprintf(job.DiagnosticMessage, sizeof(job.DiagnosticMessage), "Dependency cycle or unresolvable upstream asset");
                    ZENGINE_CORE_ERROR("[ImportCoordinator] {} — {}", job.Path.CStr(), job.DiagnosticMessage)
                    if (m_registry)
                    {
                        m_registry->SetState(job.Meta.AssetUUID, Core::VFS::AssetState::Failed);
                    }
                    job.InvokeCallbacks(false);
                    m_failed.value.fetch_add(1, std::memory_order_relaxed);
                    m_total.value.fetch_sub(1, std::memory_order_relaxed);
                }
                else
                {
                    job.RequeueCount++;
                    Requeue(job);
                }
                continue;
            }

            // Route to importer
            char ext[16] = {};
            ExtractExtension(job.Path, ext);
            IAssetImporter* importer = Route(ext);

            if (!importer)
            {
                std::snprintf(job.DiagnosticMessage, sizeof(job.DiagnosticMessage), "No importer registered for extension: %s", ext);
                ZENGINE_CORE_WARN("[ImportCoordinator] {} — {}", job.Path.CStr(), job.DiagnosticMessage)
                if (m_registry)
                {
                    m_registry->SetState(job.Meta.AssetUUID, Core::VFS::AssetState::Failed);
                }
                job.InvokeCallbacks(false);
                m_failed.value.fetch_add(1, std::memory_order_relaxed);
                m_total.value.fetch_sub(1, std::memory_order_relaxed);
                continue;
            }

            // Mark as importing
            if (m_registry)
            {
                m_registry->SetState(job.Meta.AssetUUID, Core::VFS::AssetState::Importing);
            }

            uint32_t task_slot = 0;
            if (!TryAcquireTask(task_slot))
            {
                // Preserve the job and apply backpressure instead of allocating an
                // unbounded closure while existing imports are still in flight.
                Requeue(job);
                break;
            }

            ImportTask& task = m_tasks[task_slot];
            task.Owner       = this;
            task.Job         = job;
            task.Importer    = importer;
            task.Slot        = task_slot;
            if (!Helpers::ThreadPoolHelper::Submit(&task, &ImportCoordinator::RunImportTask))
            {
                ReleaseTask(task_slot);
                Requeue(job);
                break;
            }
        }
    }

    void ImportCoordinator::BeginShutdown()
    {
        {
            std::lock_guard lock(m_enqueue_mutex);
            m_shutdown.store(true, std::memory_order_release);
        }
        for (;;)
        {
            bool enqueues_drained = false;
            {
                std::lock_guard lock(m_enqueue_mutex);
                enqueues_drained = m_active_enqueues == 0;
            }
            if (enqueues_drained && m_dispatch_state.load(std::memory_order_acquire) != DispatchState::Dispatching)
            {
                return;
            }
            std::this_thread::yield();
        }
    }

    bool ImportCoordinator::FinishShutdown()
    {
        if (!m_shutdown.load(std::memory_order_acquire) || m_dispatch_state.load(std::memory_order_acquire) == DispatchState::Dispatching)
        {
            return false;
        }
        {
            std::lock_guard lock(m_enqueue_mutex);
            if (m_active_enqueues)
            {
                return false;
            }
        }
        for (const auto& active : m_task_in_use)
        {
            if (active.value.load(std::memory_order_acquire))
            {
                return false;
            }
        }
        bool expected = false;
        if (!m_shutdown_draining.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        {
            return false;
        }
        ImportJob job = {};
        while (m_queue.TryPop(job))
        {
            m_total.value.fetch_sub(1, std::memory_order_relaxed);
            m_failed.value.fetch_add(1, std::memory_order_relaxed);
            job.InvokeCallbacks(false);
        }
        m_shutdown_draining.store(false, std::memory_order_release);
        return true;
    }

    ImportProgress ImportCoordinator::GetProgress() const
    {
        return {
            m_total.value.load(std::memory_order_relaxed),
            m_completed.value.load(std::memory_order_relaxed),
            m_failed.value.load(std::memory_order_relaxed),
        };
    }
} // namespace ZEngine::Importers
