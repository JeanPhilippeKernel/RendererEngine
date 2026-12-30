#include <ZEngine/Core/Containers/UnorderedHashMap.h>
#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSDiskRoot.h>
#include <ZEngine/Core/VFS/VFSScanner.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Importers/ImportCoordinator.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <cstring>
#include <new>
#include <typeinfo>

#if defined(__APPLE__)
#include <ZEngine/Core/VFS/Platform/VFSFSEventsWatcher.h>
#include <limits.h>
#include <cstdlib>
#elif defined(__linux__)
#include <ZEngine/Core/VFS/Platform/VFSInotifyWatcher.h>
#elif defined(_WIN32)
#include <ZEngine/Core/VFS/Platform/VFSRDCWatcher.h>
#endif

namespace ZEngine::Core::VFS
{
    namespace
    {
        constexpr size_t PLATFORM_EVENT_CAPACITY = 1024;

        bool             IsEngineCachePath(const VFSPath& path)
        {
            return path.ComponentCount() > 0 && path.ComponentAt(0).Equals(".zodiacengine");
        }
    } // namespace

    void VFSContext::Initialize(Memory::ArenaAllocator* arena, size_t mount_table_capacity)
    {
        m_arena = arena;
        m_mount_table.Initialize(m_arena, mount_table_capacity);

        m_active_import_publication.Artifacts.init(m_arena, 16);
        m_active_import_publication.DirtyDirectories.init(m_arena, 8);
        m_active_import_publication.DeferredEvents.init(m_arena, 32);
        for (uint32_t i = 0; i < COMPLETED_IMPORT_PUBLICATION_COUNT; ++i)
        {
            m_completed_import_publications[i].Artifacts.init(m_arena, 16);
        }
    }

    VFSResult<VFSContextStorage> VFSContext::NativeStorage() const noexcept
    {
        // Inherited sizeof(base) is not a complete custom-facade contract.
        // Derived contexts must explicitly describe their complete storage.
        if (typeid(*this) != typeid(VFSContext) || !m_arena || m_platform_watcher || m_file_watcher || m_directory_cache || m_scanner || m_registry || m_coordinator || m_file_change_listener || m_file_change_context || m_active_import_publication.Publication.IsValid() || m_watch_deferral_id || m_deferred_watch_count || m_deferred_watch_overflow)
        {
            return VFSResult<VFSContextStorage>::Fail(VFSError::Unsupported);
        }
        Memory::ArenaRetainedStorage storage = {};
        if (!m_arena->RetainedStorage(&storage))
        {
            return VFSResult<VFSContextStorage>::Fail(VFSError::Unsupported);
        }
        return VFSResult<VFSContextStorage>::Ok({this, sizeof(*this), m_arena});
    }

    VFSResult<void> VFSContext::AcquirePublicationRoot(const VFSPath& root, VFSPublicationRootLease* output, IVFSWorkingMemoryBudget* budget)
    {
        if (DenySourceAccess(root))
        {
            return VFSResult<void>::Fail(VFSError::PermissionDenied);
        }
        return m_mount_table.AcquirePublicationRoot(root, output, budget);
    }

    VFSResult<void> VFSContext::PreparePublicationDirectory(const VFSPath& target, Helpers::Ref<VFSPublicationDirectory>* output)
    {
        if (DenySourceAccess(target))
        {
            return VFSResult<void>::Fail(VFSError::PermissionDenied);
        }
        return m_mount_table.PreparePublicationDirectory(target, output);
    }

    VFSResult<void> VFSContext::AcquireScratchRoot(const VFSPath& root, VFSScratchRootLease* output, IVFSWorkingMemoryBudget* budget)
    {
        if (DenySourceAccess(root))
        {
            return VFSResult<void>::Fail(VFSError::PermissionDenied);
        }
        return m_mount_table.AcquireScratchRoot(root, output, budget);
    }

    VFSResult<void> VFSContext::AcquireReadRoot(const VFSPath& root, VFSReadRootLease* output, IVFSWorkingMemoryBudget* budget)
    {
        if (DenySourceAccess(root))
        {
            return VFSResult<void>::Fail(VFSError::PermissionDenied);
        }
        return m_mount_table.AcquireReadRoot(root, output, budget);
    }

    VFSResult<void> VFSContext::AcquireProjectInventoryRoot(IVFSBackend* backend, VFSProjectInventoryRoot* output, std::span<VFSRelativePath> shadows, IVFSWorkingMemoryBudget* budget)
    {
        if (DenySourceAccess(VFSPath::Root()))
        {
            return VFSResult<void>::Fail(VFSError::PermissionDenied);
        }
        return m_mount_table.AcquireProjectInventoryRoot(backend, output, shadows, budget);
    }

    bool VFSContext::CaptureRecoveryWatchPath(uint64_t observation, VFSRecoveryWatchPath* output) const noexcept
    {
        if (!output || output->m_context || !m_file_watcher || !m_platform_watcher || !m_project_root_native[0] || WatchRecoveryObservationChanged(observation))
        {
            return false;
        }
        if (Helpers::secure_strcpy(output->m_native_path, sizeof(output->m_native_path), m_project_root_native) != Helpers::MEMORY_OP_SUCCESS)
        {
            return false;
        }
        output->m_context     = this;
        output->m_observation = observation;
        return true;
    }

    bool VFSContext::IsRecoveryWatchPathCurrent(const VFSRecoveryWatchPath& path) const noexcept
    {
        return path.m_context == this && m_file_watcher && m_platform_watcher && !WatchRecoveryObservationChanged(path.m_observation);
    }

    VFSResult<bool> VFSRecoveryWatchPath::MatchesInventory(const VFSProjectInventoryRoot& inventory) const
    {
        using Result = VFSResult<bool>;
        if (!m_context || !m_native_path[0] || !inventory.IsValid())
        {
            return Result::Fail(VFSError::InvalidPath);
        }
        auto provider = CreateDiskRootProvider(m_native_path, VFSBackendCaps::Read);
        if (!provider)
        {
            return Result::Fail(VFSError::OutOfMemory);
        }
        auto root = provider->Acquire(VFSPath::Root(), VFSRootAccess::ReadOnly);
        if (root.Failed())
        {
            return Result::Fail(root.Error());
        }
        return inventory.SameRoot(*root.Value());
    }

    bool VFSContext::TryBeginWatchDeferral(uint64_t* output) noexcept
    {
        return BeginWatchDeferral(output, false);
    }

    bool VFSContext::TryBeginWatchRecoveryObservation(uint64_t* output) noexcept
    {
        return BeginWatchDeferral(output, true);
    }

    bool VFSContext::BeginWatchDeferral(uint64_t* output, bool recovery) noexcept
    {
        const bool     recovery_required   = WatchRecoveryRequired();
        const uint64_t registry_generation = m_registry ? m_registry->WatchRecoveryGeneration() : 0;
        if (!output || *output || !m_arena || m_watch_deferral_id || m_deferred_watch_count || m_deferred_watch_overflow || recovery_required != recovery || (recovery && (m_watch_recovery_generation == UINT64_MAX || registry_generation == UINT64_MAX)) || m_replaying_watch_events || m_rescan_requested || m_active_import_publication.Publication.IsValid() || (m_scanner && !m_scanner->IsQuiescent()) || (m_file_watcher && m_file_watcher->HasPendingEvents()) || !m_next_watch_deferral_id || m_next_watch_deferral_id == UINT64_MAX)
        {
            return false;
        }
        if (m_scanner && m_directory_cache)
        {
            for (const auto& publication : m_completed_import_publications)
            {
                if (publication.RequiresScan)
                {
                    return false;
                }
            }
        }
        if (!m_deferred_watch_events)
        {
            std::lock_guard lock(m_arena_mutex);
            auto*           events = static_cast<VFSWatchEvent*>(m_arena->AllocateNoZero(sizeof(VFSWatchEvent) * MAX_DEFERRED_WATCH_EVENTS, alignof(VFSWatchEvent)));
            if (!events)
            {
                return false;
            }
            for (uint32_t index = 0; index < MAX_DEFERRED_WATCH_EVENTS; ++index)
            {
                new (&events[index]) VFSWatchEvent{};
            }
            m_deferred_watch_events = events;
        }
        m_watch_deferral_changed       = false;
        m_deferred_watch_revision      = 1;
        m_observing_recovery           = recovery;
        m_recovery_observation_lost    = false;
        m_observed_recovery_generation = m_watch_recovery_generation;
        m_observed_recovery_registry   = m_registry;
        m_observed_registry_generation = registry_generation;
        m_watch_deferral_id            = m_next_watch_deferral_id++;
        *output                        = m_watch_deferral_id;
        return true;
    }

    bool VFSContext::WatchDeferralChanged(uint64_t id) const noexcept
    {
        return !id || id != m_watch_deferral_id || m_watch_deferral_changed || WatchRecoveryRequired();
    }

    bool VFSContext::WatchDeferralOverflowed(uint64_t id) const noexcept
    {
        return !id || id != m_watch_deferral_id || m_deferred_watch_overflow || WatchRecoveryRequired();
    }

    bool VFSContext::WatchDeferralRevision(uint64_t id, uint64_t* output) const noexcept
    {
        if (!output || !id || id != m_watch_deferral_id || m_observing_recovery || m_deferred_watch_overflow || WatchRecoveryRequired())
        {
            return false;
        }
        *output = m_deferred_watch_revision;
        return true;
    }

    bool VFSContext::WatchDeferralHasCoverage(uint64_t id) const noexcept
    {
        return id && id == m_watch_deferral_id && !m_observing_recovery && m_platform_watcher && m_file_watcher && m_project_root_native[0] && !m_file_watcher->HasPendingEvents() && !m_deferred_watch_overflow && !WatchRecoveryRequired();
    }

    bool VFSContext::WatchRecoveryObservationChanged(uint64_t id) const noexcept
    {
        return WatchRecoveryObservationOverflowed(id) || m_watch_deferral_changed;
    }

    bool VFSContext::WatchRecoveryObservationOverflowed(uint64_t id) const noexcept
    {
        return !id || id != m_watch_deferral_id || !m_observing_recovery || m_recovery_observation_lost || m_deferred_watch_overflow || m_watch_recovery_generation != m_observed_recovery_generation || m_registry != m_observed_recovery_registry || (m_registry && m_registry->WatchRecoveryGeneration() != m_observed_registry_generation);
    }

    bool VFSContext::WatchRecoveryRequired() const noexcept
    {
        return m_watch_recovery_required || (m_registry && m_registry->WatchRecoveryRequired());
    }

    void VFSContext::EndWatchDeferral(uint64_t id) noexcept
    {
        if (id && id == m_watch_deferral_id)
        {
            m_watch_deferral_id          = 0;
            m_observing_recovery         = false;
            m_observed_recovery_registry = nullptr;
        }
    }

    void VFSContext::InitWatcher(const char* project_root_native, VFSDirectoryCache* cache, VFSScanner* scanner, AssetRegistry* registry, Importers::ImportCoordinator* coordinator, FileChangeListener file_change_listener, void* file_change_context)
    {
        const auto fail_initialization = [this, registry]() {
            RequireWatchRecovery();
            if (registry && registry != m_registry)
            {
                registry->MarkWatchRecoveryRequired();
            }
        };
        if (!m_arena)
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: arena is null");
            fail_initialization();
            return;
        }
        if (!project_root_native || project_root_native[0] == '\0')
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: project_root_native is null or empty");
            fail_initialization();
            return;
        }
        const char* watcher_root = project_root_native;
#if defined(__APPLE__)
        // FSEvents reports resolved native paths, including for a project
        // opened through a symbolic link such as /var -> /private/var.
        char resolved_root[PATH_MAX] = {};
        if (!realpath(project_root_native, resolved_root))
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: could not resolve project root '{}'.", project_root_native);
            fail_initialization();
            return;
        }
        watcher_root = resolved_root;
#endif
        const size_t length = Helpers::secure_strlen(watcher_root);
        if (length >= MAX_FILE_PATH_COUNT)
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: project root exceeds the native watcher path limit");
            fail_initialization();
            return;
        }

        if (m_watch_deferral_id)
        {
            m_watch_deferral_changed     = true;
            m_recovery_observation_lost |= m_observing_recovery;
        }

        m_directory_cache = cache;
        m_scanner         = scanner;
        m_registry        = registry;
        if (m_registry && m_watch_recovery_required)
        {
            m_registry->MarkWatchRecoveryRequired();
        }
        m_coordinator          = coordinator;
        m_file_change_listener = file_change_listener;
        m_file_change_context  = file_change_context;

        Helpers::secure_strncpy(m_project_root_native, sizeof(m_project_root_native), watcher_root, length);

#if defined(_WIN32)
        // Match the native backslash-separated paths emitted by VFSRDCWatcher.
        for (char* c = m_project_root_native; *c != '\0'; ++c)
        {
            if (*c == '/')
            {
                *c = '\\';
            }
        }
#endif

#if defined(__APPLE__)
        {
            void* storage = ZAlloc(m_arena, sizeof(VFSFSEventsWatcher), ZAlignof<VFSFSEventsWatcher>());
            if (!storage)
            {
                ZENGINE_LOG_VFS_ERR("InitWatcher: arena allocation failed for VFSFSEventsWatcher");
                fail_initialization();
                return;
            }
            auto* fsevents = new (storage) VFSFSEventsWatcher();
            fsevents->Initialize(m_arena, 64, PLATFORM_EVENT_CAPACITY);
            if (!fsevents->IsValid())
            {
                ZENGINE_LOG_VFS_ERR("InitWatcher: VFSFSEventsWatcher failed to initialize");
                fsevents->~VFSFSEventsWatcher();
                fail_initialization();
                return;
            }
            m_platform_watcher = fsevents;
        }
#elif defined(__linux__)
        {
            void* storage = ZAlloc(m_arena, sizeof(VFSInotifyWatcher), ZAlignof<VFSInotifyWatcher>());
            if (!storage)
            {
                ZENGINE_LOG_VFS_ERR("InitWatcher: arena allocation failed for VFSInotifyWatcher");
                fail_initialization();
                return;
            }
            auto* inotify = new (storage) VFSInotifyWatcher();
            inotify->Initialize(m_arena, 64, PLATFORM_EVENT_CAPACITY);
            if (!inotify->IsValid())
            {
                ZENGINE_LOG_VFS_ERR("InitWatcher: VFSInotifyWatcher failed to initialize");
                inotify->~VFSInotifyWatcher();
                fail_initialization();
                return;
            }
            m_platform_watcher = inotify;
        }
#elif defined(_WIN32)
        {
            void* storage = ZAlloc(m_arena, sizeof(VFSRDCWatcher), ZAlignof<VFSRDCWatcher>());
            if (!storage)
            {
                ZENGINE_LOG_VFS_ERR("InitWatcher: arena allocation failed for VFSRDCWatcher");
                fail_initialization();
                return;
            }
            auto* rdc = new (storage) VFSRDCWatcher();
            rdc->Initialize(m_arena, 64, PLATFORM_EVENT_CAPACITY);
            if (!rdc->IsValid())
            {
                ZENGINE_LOG_VFS_ERR("InitWatcher: VFSRDCWatcher failed to initialize");
                rdc->~VFSRDCWatcher();
                fail_initialization();
                return;
            }
            m_platform_watcher = rdc;
        }
#else
        ZENGINE_LOG_VFS_ERR("InitWatcher: unsupported platform");
        fail_initialization();
        return;
#endif

        void* fw_storage = ZAlloc(m_arena, sizeof(VFSFileWatcher), ZAlignof<VFSFileWatcher>());
        if (!fw_storage)
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: arena allocation failed for VFSFileWatcher");
            m_platform_watcher->~IVFSPlatformWatcher();
            m_platform_watcher = nullptr;
            fail_initialization();
            return;
        }
        m_file_watcher = new (fw_storage) VFSFileWatcher(m_platform_watcher);
        // Default capacity (64) is too small for a single material-heavy import —
        // each material now also gets an explicit .meta write (#762), and a
        // multi-material GLB (mesh + N materials + N textures) can generate more
        // simultaneous pending debounce entries than that before any flush.
        m_file_watcher->Initialize(m_arena, 256);

        const WatchHandle root_handle = m_file_watcher->Watch(m_project_root_native, /*recursive=*/true, [this](const VFSWatchEvent& event) { HandleWatchEvent(event); });

        if (root_handle == INVALID_WATCH_HANDLE)
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: failed to watch root path '{}'", m_project_root_native);
            m_file_watcher->~VFSFileWatcher();
            m_file_watcher = nullptr;
            m_platform_watcher->~IVFSPlatformWatcher();
            m_platform_watcher = nullptr;
            fail_initialization();
            return;
        }

        m_platform_watcher->StartThread();
#if defined(__APPLE__)
        if (!static_cast<VFSFSEventsWatcher*>(m_platform_watcher)->IsOperational())
        {
            ZENGINE_LOG_VFS_ERR("InitWatcher: FSEvents stream failed to start");
            fail_initialization();
            ShutdownWatcher();
        }
#endif
    }

    VFSImportPublication VFSContext::BeginImportPublication()
    {
        if (m_watch_deferral_id)
        {
            m_watch_deferral_changed = true;
        }
        if (m_active_import_publication.Publication.IsValid())
        {
            ++m_active_import_publication.Depth;
            return m_active_import_publication.Publication;
        }

        m_active_import_publication.Publication  = {.Id = m_next_import_publication_id++};
        m_active_import_publication.StartedAtNs  = VFSWatchTimestampNowNanoseconds();
        m_active_import_publication.Depth        = 1;
        m_active_import_publication.RequiresScan = false;
        m_active_import_publication.Artifacts.clear();
        m_active_import_publication.DirtyDirectories.clear();
        m_active_import_publication.DeferredEvents.clear();
        return m_active_import_publication.Publication;
    }

    void VFSContext::RecordImportPublicationArtifact(VFSImportPublication publication, const VFSPath& path)
    {
        if (!publication.IsValid() || publication.Id != m_active_import_publication.Publication.Id || !path.IsValid())
        {
            return;
        }

        for (size_t i = 0; i < m_active_import_publication.Artifacts.size(); ++i)
        {
            if (m_active_import_publication.Artifacts[i] == path)
            {
                return;
            }
        }

        m_active_import_publication.Artifacts.push(path);

        const VFSPath parent = path.Parent();
        for (size_t i = 0; i < m_active_import_publication.DirtyDirectories.size(); ++i)
        {
            if (m_active_import_publication.DirtyDirectories[i] == parent)
            {
                return;
            }
        }
        m_active_import_publication.DirtyDirectories.push(parent);
    }

    void VFSContext::EndImportPublication(VFSImportPublication publication)
    {
        if (!publication.IsValid() || publication.Id != m_active_import_publication.Publication.Id)
        {
            return;
        }
        if (m_active_import_publication.Depth > 1)
        {
            --m_active_import_publication.Depth;
            return;
        }

        const uint64_t ended_at_ns = VFSWatchTimestampNowNanoseconds();

        // Events arriving during a publication are held until all artifact paths are
        // known. Generated paths are coalesced into the deferred scan; unrelated
        // paths retain the normal registry/coordinator behavior.
        for (size_t i = 0; i < m_active_import_publication.DeferredEvents.size(); ++i)
        {
            const VFSWatchEvent& event = m_active_import_publication.DeferredEvents[i];
            if (event.Kind == WatchEventKind::Overflow || IsPublicationEvent(m_active_import_publication.StartedAtNs, m_active_import_publication.Artifacts, event))
            {
                m_active_import_publication.RequiresScan = true;
                continue;
            }
            DeliverWatchEvent(event);
        }
        m_active_import_publication.DeferredEvents.clear();

        if (!m_active_import_publication.Artifacts.empty())
        {
            for (size_t i = 0; i < m_active_import_publication.DirtyDirectories.size(); ++i)
            {
                if (m_directory_cache)
                {
                    m_directory_cache->Invalidate(m_active_import_publication.DirtyDirectories[i]);
                }
            }
            m_active_import_publication.RequiresScan = true;
        }

        // Retain the exact output set until watcher delivery has settled. A raw
        // inotify/FSEvents event may arrive after the importer returns, so using
        // EndImportPublication's timestamp as a causal boundary is not reliable.
        CompletedImportPublication& completed = m_completed_import_publications[m_next_completed_import_publication];
        completed.StartedAtNs                 = m_active_import_publication.StartedAtNs;
        completed.SettleUntilNs               = ended_at_ns + IMPORT_PUBLICATION_SETTLE_NS;
        completed.RequiresScan                = m_active_import_publication.RequiresScan;
        completed.Artifacts.clear();
        for (size_t i = 0; i < m_active_import_publication.Artifacts.size(); ++i)
        {
            completed.Artifacts.push(m_active_import_publication.Artifacts[i]);
        }
        m_next_completed_import_publication      = (m_next_completed_import_publication + 1) % COMPLETED_IMPORT_PUBLICATION_COUNT;

        m_active_import_publication.Publication  = {};
        m_active_import_publication.StartedAtNs  = 0;
        m_active_import_publication.Depth        = 0;
        m_active_import_publication.RequiresScan = false;
        m_active_import_publication.Artifacts.clear();
        m_active_import_publication.DirtyDirectories.clear();
    }

    VFSResult<VFSPath> VFSContext::ToRelativeVFSPath(cstring native) const
    {
        if (!native)
        {
            return VFSResult<VFSPath>::Fail(VFSError::InvalidPath);
        }

        const size_t root_len   = Helpers::secure_strlen(m_project_root_native);
        const size_t native_len = Helpers::secure_strlen(native);
        if (native_len >= root_len && strncmp(native, m_project_root_native, root_len) == 0 && (native[root_len] == '\0' || native[root_len] == PLATFORM_OS_BACKSLASH))
        {
            return VFSPath::Parse(native[root_len] != '\0' ? native + root_len : "/");
        }
        return VFSPath::FromNative(native);
    }

    bool VFSContext::IsPublicationArtifact(const Containers::Array<VFSPath>& artifacts, const VFSPath& path) const
    {
        for (size_t i = 0; i < artifacts.size(); ++i)
        {
            const VFSPath& artifact = artifacts[i];
            if (artifact == path)
            {
                return true;
            }
            // Metadata is stored beside its registered artifact as <artifact>.meta.
            if (path.Length() == artifact.Length() + 5 && strncmp(path.CStr(), artifact.CStr(), artifact.Length()) == 0 && strncmp(path.CStr() + artifact.Length(), ".meta", 5) == 0)
            {
                return true;
            }
        }
        return false;
    }

    bool VFSContext::IsPublicationEvent(uint64_t started_at_ns, const Containers::Array<VFSPath>& artifacts, const VFSWatchEvent& event) const
    {
        if (event.Kind == WatchEventKind::Overflow || event.ObservedAtNanoseconds == 0 || event.ObservedAtNanoseconds < started_at_ns)
        {
            return false;
        }

        VFSResult<VFSPath> path = ToRelativeVFSPath(event.Path);
        return path.Succeeded() && IsPublicationArtifact(artifacts, path.Value());
    }

    void VFSContext::RequireWatchRecovery() noexcept
    {
        m_watch_recovery_required = true;
        if (m_watch_recovery_generation != UINT64_MAX)
        {
            ++m_watch_recovery_generation;
        }
        if (m_registry)
        {
            m_registry->MarkWatchRecoveryRequired();
        }
    }

    void VFSContext::HandleWatchEvent(const VFSWatchEvent& event)
    {
        if (event.Kind == WatchEventKind::Overflow)
        {
            RequireWatchRecovery();
            m_watch_deferral_changed |= m_watch_deferral_id != 0;
        }
        if (m_active_import_publication.Publication.IsValid() && event.ObservedAtNanoseconds >= m_active_import_publication.StartedAtNs)
        {
            m_active_import_publication.DeferredEvents.push(event);
            return;
        }

        for (uint32_t i = 0; i < COMPLETED_IMPORT_PUBLICATION_COUNT; ++i)
        {
            CompletedImportPublication& completed = m_completed_import_publications[i];
            if (completed.SettleUntilNs != 0 && VFSWatchTimestampNowNanoseconds() <= completed.SettleUntilNs && IsPublicationEvent(completed.StartedAtNs, completed.Artifacts, event))
            {
                completed.RequiresScan = true;
                return;
            }
        }

        DeliverWatchEvent(event);
    }

    void VFSContext::DeliverWatchEvent(const VFSWatchEvent& event)
    {
        if (!m_watch_deferral_id && !m_deferred_watch_count && !m_deferred_watch_overflow && !m_replaying_watch_events)
        {
            ProcessWatchEvent(event);
            return;
        }
        if (event.Kind != WatchEventKind::Overflow)
        {
            const auto path = ToRelativeVFSPath(event.Path);
            if (path.Failed())
            {
                return;
            }
            if (IsEngineCachePath(path.Value()))
            {
                const auto old_path = event.Kind == WatchEventKind::Renamed && event.OldPath[0] ? ToRelativeVFSPath(event.OldPath) : VFSResult<VFSPath>::Fail(VFSError::InvalidPath);
                if (event.Kind != WatchEventKind::Renamed || old_path.Failed() || IsEngineCachePath(old_path.Value()))
                {
                    return;
                }
            }
        }
        m_watch_deferral_changed |= m_watch_deferral_id != 0;
        if (m_watch_deferral_id)
        {
            if (m_deferred_watch_revision == UINT64_MAX)
            {
                m_deferred_watch_overflow = true;
                RequireWatchRecovery();
                return;
            }
            ++m_deferred_watch_revision;
        }
        if (event.Kind == WatchEventKind::Overflow || m_deferred_watch_count == MAX_DEFERRED_WATCH_EVENTS)
        {
            m_deferred_watch_overflow = true;
            RequireWatchRecovery();
            return;
        }
        if (!m_deferred_watch_overflow)
        {
            const uint32_t tail           = (m_deferred_watch_head + m_deferred_watch_count) % MAX_DEFERRED_WATCH_EVENTS;
            m_deferred_watch_events[tail] = event;
            ++m_deferred_watch_count;
        }
    }

    void VFSContext::ReplayDeferredWatchEvents()
    {
        if (m_watch_deferral_id || m_replaying_watch_events)
        {
            return;
        }
        m_replaying_watch_events = true;
        uint32_t count           = 0;
        while (m_deferred_watch_count && count < WATCH_REPLAY_PER_TICK)
        {
            const auto event      = m_deferred_watch_events[m_deferred_watch_head];
            m_deferred_watch_head = (m_deferred_watch_head + 1) % MAX_DEFERRED_WATCH_EVENTS;
            --m_deferred_watch_count;
            ++count;
            ProcessWatchEvent(event);
        }
        if (!m_deferred_watch_count && m_deferred_watch_overflow && count < WATCH_REPLAY_PER_TICK)
        {
            m_deferred_watch_overflow = false;
            ZENGINE_LOG_VFS_WARN("Watcher changes exceeded deferred capacity; requesting a project rescan")
            ProcessWatchEvent({.Kind = WatchEventKind::Overflow});
        }
        m_replaying_watch_events = false;
    }

    void VFSContext::ProcessWatchEvent(const VFSWatchEvent& event)
    {
        const bool         full_rescan = (event.Kind == WatchEventKind::Overflow);
        VFSResult<VFSPath> path        = full_rescan ? ToRelativeVFSPath(m_project_root_native) : ToRelativeVFSPath(event.Path);
        if (path.Failed())
        {
            return;
        }
        if (event.Kind == WatchEventKind::Renamed && event.OldPath[0] != '\0')
        {
            const auto old_path = ToRelativeVFSPath(event.OldPath);
            if (old_path.Succeeded() && IsEngineCachePath(old_path.Value()) != IsEngineCachePath(path.Value()))
            {
                // A cache boundary is a removal/creation in the user asset tree,
                // never a rename that preserves a registered source in the cache.
                VFSWatchEvent boundary = event;
                if (IsEngineCachePath(path.Value()))
                {
                    Helpers::secure_strcpy(boundary.Path, sizeof(boundary.Path), event.OldPath);
                    boundary.Kind = WatchEventKind::Deleted;
                }
                else
                {
                    boundary.Kind = WatchEventKind::Created;
                }
                boundary.OldPath[0] = '\0';
                ProcessWatchEvent(boundary);
                return;
            }
        }
        if (IsEngineCachePath(path.Value()))
        {
            return;
        }

        const VFSPath target    = (event.IsDirectory || full_rescan) ? path.Value() : path.Value().Parent();
        const VFSPath file_path = path.Value();

        if (m_directory_cache)
        {
            m_directory_cache->Invalidate(target);
            if (event.Kind == WatchEventKind::Renamed && event.OldPath[0] != '\0')
            {
                VFSResult<VFSPath> old_path = ToRelativeVFSPath(event.OldPath);
                if (old_path.Succeeded())
                {
                    m_directory_cache->Invalidate(event.IsDirectory ? old_path.Value() : old_path.Value().Parent());
                }
            }
        }

        auto is_temporary = [](const VFSPath& path) -> bool {
            const VFSPathComponent extension = path.Extension();
            return extension.Data && extension.Length == 4 && extension.Data[0] == '.' && extension.Data[1] == 't' && extension.Data[2] == 'm' && extension.Data[3] == 'p';
        };
        auto is_meta = [](const VFSPath& path) -> bool {
            const VFSPathComponent extension = path.Extension();
            return extension.Data && extension.Length == 5 && extension.Data[0] == '.' && extension.Data[1] == 'm' && extension.Data[2] == 'e' && extension.Data[3] == 't' && extension.Data[4] == 'a';
        };

        if (!event.IsDirectory && !full_rescan && is_temporary(file_path))
        {
            return;
        }
        if (!event.IsDirectory && !full_rescan && !is_meta(file_path))
        {
            switch (event.Kind)
            {
                case WatchEventKind::Modified:
                {
                    if (m_registry)
                    {
                        m_registry->OnAssetModified(file_path);
                    }
                    // Gameplay and scene sources are read directly by their
                    // owners. Notify watchers, but only enqueue formats with
                    // registered binary importers.
                    const auto extension       = file_path.Extension();
                    const bool gameplay_source = (extension.Equals(".lua") || extension.Equals(".zegameplay")) && file_path.ComponentCount() == 3 && file_path.ComponentAt(0).Equals("Assets") && file_path.ComponentAt(1).Equals("Gameplay");
                    if (m_coordinator && !gameplay_source && m_coordinator->SupportsImport(file_path))
                    {
                        m_coordinator->Enqueue(file_path, Importers::ImportPriority::Immediate);
                    }
                    break;
                }

                case WatchEventKind::Deleted:
                    if (m_registry)
                    {
                        m_registry->OnAssetDeleted(file_path);
                    }
                    break;

                case WatchEventKind::Renamed:
                    if (m_registry && event.OldPath[0] != '\0')
                    {
                        VFSResult<VFSPath> old_path = ToRelativeVFSPath(event.OldPath);
                        if (old_path.Succeeded())
                        {
                            m_registry->OnAssetRenamed(old_path.Value(), file_path);
                        }
                    }
                    break;

                default:
                    break;
            }

            if (m_file_change_listener)
            {
                m_file_change_listener(m_file_change_context, file_path, event.Kind);
            }
        }

        if (m_replaying_watch_events && m_scanner && m_directory_cache)
        {
            m_rescan_requested = true;
        }
        else if (m_scanner && m_directory_cache && !m_scanner->IsScanning())
        {
            m_rescan_requested |= !m_scanner->Scan(this, target, m_directory_cache);
        }
    }

    void VFSContext::FlushDeferredImportScan()
    {
        if (!m_scanner || !m_directory_cache)
        {
            return;
        }

        const uint64_t now_ns      = VFSWatchTimestampNowNanoseconds();
        bool           should_scan = false;
        for (uint32_t i = 0; i < COMPLETED_IMPORT_PUBLICATION_COUNT; ++i)
        {
            const CompletedImportPublication& completed = m_completed_import_publications[i];
            if (completed.SettleUntilNs != 0 && completed.RequiresScan && now_ns >= completed.SettleUntilNs)
            {
                should_scan = true;
                break;
            }
        }
        if (!should_scan || m_scanner->IsScanning())
        {
            return;
        }

        // Start one scan for every completed publication whose watcher grace period
        // elapsed. The scan observes the final filesystem state, including a real
        // external edit that happened during the grace period.
        ScanProject();
        for (uint32_t i = 0; i < COMPLETED_IMPORT_PUBLICATION_COUNT; ++i)
        {
            CompletedImportPublication& completed = m_completed_import_publications[i];
            if (completed.SettleUntilNs != 0 && now_ns >= completed.SettleUntilNs)
            {
                completed.StartedAtNs   = 0;
                completed.SettleUntilNs = 0;
                completed.RequiresScan  = false;
                completed.Artifacts.clear();
            }
        }
    }

    void VFSContext::ScanProject()
    {
        if (m_watch_deferral_id || m_deferred_watch_count || m_deferred_watch_overflow || m_replaying_watch_events)
        {
            if (m_scanner && m_directory_cache)
            {
                m_rescan_requested        = true;
                m_watch_deferral_changed |= m_watch_deferral_id != 0;
            }
            return;
        }
        if (m_scanner && m_directory_cache)
        {
            m_rescan_requested = !m_scanner->Scan(this, VFSPath::Root(), m_directory_cache);
        }
    }

    void VFSContext::Tick()
    {
        ReplayDeferredWatchEvents();
        if (m_file_watcher)
        {
            m_file_watcher->Tick(m_watch_deferral_id != 0);
        }
        if (m_watch_deferral_id || m_deferred_watch_count || m_deferred_watch_overflow)
        {
            return;
        }
        FlushDeferredImportScan();
        if (m_rescan_requested && m_scanner && !m_scanner->IsScanning())
        {
            ScanProject();
        }
    }

    void VFSContext::ShutdownWatcher()
    {
        if (m_watch_deferral_id)
        {
            m_watch_deferral_changed     = true;
            m_recovery_observation_lost |= m_observing_recovery;
        }
        if (m_platform_watcher)
        {
            m_platform_watcher->StopThread();
        }
        if (m_file_watcher)
        {
            m_file_watcher->~VFSFileWatcher();
            m_file_watcher = nullptr;
        }
        if (m_platform_watcher)
        {
            m_platform_watcher->~IVFSPlatformWatcher();
            m_platform_watcher = nullptr;
        }
        m_directory_cache                       = nullptr;
        m_scanner                               = nullptr;
        m_rescan_requested                      = false;
        m_active_import_publication.Publication = {};
        m_active_import_publication.Artifacts.clear();
        m_active_import_publication.DirtyDirectories.clear();
        m_active_import_publication.DeferredEvents.clear();
        for (uint32_t i = 0; i < COMPLETED_IMPORT_PUBLICATION_COUNT; ++i)
        {
            m_completed_import_publications[i].StartedAtNs   = 0;
            m_completed_import_publications[i].SettleUntilNs = 0;
            m_completed_import_publications[i].RequiresScan  = false;
            m_completed_import_publications[i].Artifacts.clear();
        }
    }

    VFSResult<IVFSFile*> VFSContext::Open(const VFSPath& absolute_path, VFSOpenFlags flags)
    {
        if (DenySourceAccess(absolute_path))
        {
            return VFSResult<IVFSFile*>::Fail(VFSError::PermissionDenied);
        }
        VFSResult<ResolveResult> resolved = m_mount_table.Resolve(absolute_path);
        if (resolved.Failed())
        {
            return VFSResult<IVFSFile*>::Fail(resolved.Error());
        }

        const ResolveResult& hit = resolved.Value();
        return hit.Backend->Open(hit.RelativePath, flags);
    }

    void VFSContext::Close(IVFSFile* file)
    {
        if (!file)
        {
            return;
        }

        if (file->Owner)
        {
            file->Owner->Close(file);
        }
    }

    VFSResult<VFSFileStat> VFSContext::Stat(const VFSPath& absolute_path)
    {
        if (DenySourceAccess(absolute_path))
        {
            return VFSResult<VFSFileStat>::Fail(VFSError::PermissionDenied);
        }
        VFSResult<ResolveResult> resolved = m_mount_table.Resolve(absolute_path);
        if (resolved.Failed())
        {
            return VFSResult<VFSFileStat>::Fail(resolved.Error());
        }

        const ResolveResult& hit = resolved.Value();
        return hit.Backend->Stat(hit.RelativePath);
    }

    VFSResult<bool> VFSContext::Exists(const VFSPath& absolute_path)
    {
        if (DenySourceAccess(absolute_path))
        {
            return VFSResult<bool>::Fail(VFSError::PermissionDenied);
        }
        VFSResult<ResolveResult> resolved = m_mount_table.Resolve(absolute_path);
        if (resolved.Failed())
        {
            return VFSResult<bool>::Fail(resolved.Error());
        }

        const ResolveResult& hit = resolved.Value();
        return VFSResult<bool>::Ok(hit.Backend->Exists(hit.RelativePath));
    }

    VFSResult<Containers::Array<VFSDirEntry>> VFSContext::List(const VFSPath& absolute_dir, Memory::ArenaAllocator* out_arena)
    {
        using ResultT = VFSResult<Containers::Array<VFSDirEntry>>;
        if (DenySourceAccess(absolute_dir))
        {
            return ResultT::Fail(VFSError::PermissionDenied);
        }

        std::lock_guard<std::mutex>      arena_lock(m_arena_mutex);
        auto                             scratch = ZGetScratch(m_arena);

        Containers::Array<ResolveResult> matches;
        matches.init(scratch.Arena, 8);

        VFSResult<void> resolved = m_mount_table.ResolveAll(absolute_dir, matches);
        if (resolved.Failed())
        {
            ZReleaseScratch(scratch);
            return ResultT::Fail(resolved.Error());
        }
        if (matches.empty())
        {
            ZReleaseScratch(scratch);
            return ResultT::Fail(VFSError::NotFound);
        }

        Containers::Array<VFSDirEntry> merged;
        merged.init(out_arena, 16);
        // Content-hashed strings, not the padded VFSPath representation. Keys
        // live in scratch rather than the growing output array. Hash collisions
        // still compare the complete canonical path; first mount/entry wins.
        Containers::UnorderedHashMap<cstring, bool> seen{};
        seen.init(scratch.Arena, 16);

        bool     listed_any = false;
        VFSError absent     = VFSError::NotFound;
        for (size_t m = 0; m < matches.size(); ++m)
        {
            VFSResult<Containers::Array<VFSDirEntry>> sub = matches[m].Backend->List(scratch.Arena, matches[m].RelativePath);
            if (sub.Failed())
            {
                // An overlay may not contain this directory. Other failures
                // mean the merged listing is incomplete and must not look like
                // a successful empty or partial directory to the scanner.
                if (sub.Error() != VFSError::NotFound && sub.Error() != VFSError::NotADirectory)
                {
                    const VFSError error = sub.Error();
                    ZReleaseScratch(scratch);
                    return ResultT::Fail(error);
                }
                if (sub.Error() == VFSError::NotADirectory)
                {
                    absent = VFSError::NotADirectory;
                }
                continue;
            }
            listed_any                              = true;

            Containers::Array<VFSDirEntry>& entries = sub.Value();
            seen.reserve((merged.size() + entries.size()) * 2 + 16);
            for (size_t e = 0; e < entries.size(); ++e)
            {
                VFSPathComponent name                   = entries[e].Path.Filename();

                char             filename[VFS_MAX_PATH] = {};
                if (!name.Data || !name.Length || name.Length >= sizeof(filename))
                {
                    ZReleaseScratch(scratch);
                    return ResultT::Fail(VFSError::InvalidPath);
                }
                Helpers::secure_memcpy(filename, sizeof(filename), name.Data, name.Length);
                filename[name.Length]    = '\0';

                VFSResult<VFSPath> child = absolute_dir.Append(filename);
                if (child.Failed())
                {
                    const VFSError error = child.Error();
                    ZReleaseScratch(scratch);
                    return ResultT::Fail(error);
                }

                if (seen.contains(child.Value().CStr()))
                {
                    continue;
                }

                const size_t key_size = child.Value().Length() + 1;
                auto*        key      = static_cast<char*>(scratch.Arena->AllocateNoZero(key_size, alignof(char)));
                if (!key)
                {
                    ZReleaseScratch(scratch);
                    return ResultT::Fail(VFSError::OutOfMemory);
                }
                Helpers::secure_memcpy(key, key_size, child.Value().CStr(), key_size);
                seen.insert(key, true);

                VFSDirEntry entry = entries[e];
                entry.Path        = child.Value();
                merged.push(entry);
            }
        }

        ZReleaseScratch(scratch);
        if (!listed_any)
        {
            return ResultT::Fail(absent);
        }
        return ResultT::Ok(std::move(merged));
    }

    VFSResult<void> VFSContext::Mount(IVFSBackend* backend, const VFSPath& logical_root, int priority)
    {
        return m_mount_table.Mount(backend, logical_root, priority);
    }

    VFSResult<void> VFSContext::Unmount(const VFSPath& logical_root)
    {
        return m_mount_table.Unmount(logical_root);
    }

    VFSResult<void> VFSContext::CreateDir(const VFSPath& absolute_path)
    {
        VFSResult<ResolveResult> writable = ResolveWritable(absolute_path);
        if (writable.Failed())
        {
            return VFSResult<void>::Fail(writable.Error());
        }

        const ResolveResult& hit = writable.Value();
        return hit.Backend->CreateDir(hit.RelativePath);
    }

    VFSResult<void> VFSContext::CreateDirExclusive(const VFSPath& absolute_path)
    {
        const auto writable = ResolveWritable(absolute_path);
        if (writable.Failed())
        {
            return VFSResult<void>::Fail(writable.Error());
        }
        const auto& hit = writable.Value();
        return hit.Backend->CreateDirExclusive(hit.RelativePath);
    }

    VFSResult<void> VFSContext::Remove(const VFSPath& absolute_path)
    {
        VFSResult<ResolveResult> writable = ResolveWritable(absolute_path);
        if (writable.Failed())
        {
            return VFSResult<void>::Fail(writable.Error());
        }

        const ResolveResult& hit = writable.Value();
        return hit.Backend->Remove(hit.RelativePath);
    }

    VFSResult<void> VFSContext::RemoveAll(const VFSPath& absolute_path)
    {
        VFSResult<ResolveResult> writable = ResolveWritable(absolute_path);
        if (writable.Failed())
        {
            return VFSResult<void>::Fail(writable.Error());
        }
        const ResolveResult& hit = writable.Value();
        return hit.Backend->RemoveAll(hit.RelativePath);
    }

    VFSResult<void> VFSContext::Rename(const VFSPath& src, const VFSPath& dst)
    {
        VFSResult<ResolveResult> src_hit = ResolveWritable(src);
        if (src_hit.Failed())
        {
            return VFSResult<void>::Fail(src_hit.Error());
        }

        VFSResult<ResolveResult> dst_hit = ResolveWritable(dst);
        if (dst_hit.Failed())
        {
            return VFSResult<void>::Fail(dst_hit.Error());
        }

        if (src_hit.Value().Backend != dst_hit.Value().Backend)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }

        return src_hit.Value().Backend->Rename(src_hit.Value().RelativePath, dst_hit.Value().RelativePath);
    }

    VFSResult<void> VFSContext::RenameNoReplace(const VFSPath& src, const VFSPath& dst)
    {
        if (!src.IsValid() || !dst.IsValid() || src.IsRoot() || dst.IsRoot() || src.IsPrefixOf(dst))
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        // Resolve the actual owning mounts, not a less-specific writable fallback.
        // A read-only mounted asset must never rename an unrelated shadowed file.
        const auto source = m_mount_table.Resolve(src);
        if (source.Failed())
        {
            return VFSResult<void>::Fail(source.Error());
        }
        const auto destination = m_mount_table.Resolve(dst);
        if (destination.Failed())
        {
            return VFSResult<void>::Fail(destination.Error());
        }
        if (source.Value().Backend != destination.Value().Backend)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        if (!HasCap(source.Value().Backend->Capabilities(), VFSBackendCaps::Write))
        {
            return VFSResult<void>::Fail(VFSError::PermissionDenied);
        }
        return source.Value().Backend->RenameNoReplace(source.Value().RelativePath, destination.Value().RelativePath);
    }

    void VFSContext::Shutdown()
    {
        ShutdownWatcher();
        m_mount_table.Clear();
        m_watch_deferral_id          = 0;
        m_deferred_watch_events      = nullptr;
        m_deferred_watch_head        = 0;
        m_deferred_watch_count       = 0;
        m_deferred_watch_overflow    = false;
        m_watch_deferral_changed     = false;
        m_observing_recovery         = false;
        m_observed_recovery_registry = nullptr;
        m_recovery_observation_lost  = false;
        m_replaying_watch_events     = false;
        m_arena                      = nullptr;
    }

    VFSResult<ResolveResult> VFSContext::ResolveWritable(const VFSPath& path) const
    {
        if (!path.IsValid())
        {
            return VFSResult<ResolveResult>::Fail(VFSError::InvalidPath);
        }
        // Mutations must use the same owning mount as Open/Stat. Falling through
        // a read-only mount can delete or create an unrelated shadowed asset.
        // A single resolution also avoids scratch allocations and the arena lock.
        const auto resolved = m_mount_table.Resolve(path);
        if (resolved.Failed())
        {
            return VFSResult<ResolveResult>::Fail(resolved.Error());
        }
        if (!HasCap(resolved.Value().Backend->Capabilities(), VFSBackendCaps::Write))
        {
            return VFSResult<ResolveResult>::Fail(VFSError::PermissionDenied);
        }
        return resolved;
    }

} // namespace ZEngine::Core::VFS
