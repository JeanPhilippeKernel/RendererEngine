#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/Registry/AssetIndex.h>
#include <ZEngine/Core/VFS/Registry/DependencyGraph.h>
#include <atomic>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

namespace ZEngine::Core::VFS
{
    class AssetRegistry
    {
    public:
        using AssetReadyCallback   = void (*)(void*, const uuids::uuid&, Managers::AssetHandle);
        using AssetStaleCallback   = void (*)(void*, const uuids::uuid&);
        using AssetRemovedCallback = void (*)(void*, const uuids::uuid&, Managers::AssetType);

        AssetRegistry()            = default;
        ~AssetRegistry()           = default;
        /// Exclusive mutation freeze. The registry must outlive its token.
        class Freeze final
        {
        public:
            Freeze() = default;
            ~Freeze()
            {
                Reset();
            }
            Freeze(const Freeze&)            = delete;
            Freeze& operator=(const Freeze&) = delete;
            Freeze(Freeze&& other) noexcept : m_registry(std::exchange(other.m_registry, nullptr)) {}
            Freeze& operator=(Freeze&& other) noexcept
            {
                if (this != &other)
                {
                    Reset();
                    m_registry = std::exchange(other.m_registry, nullptr);
                }
                return *this;
            }
            explicit operator bool() const noexcept
            {
                return m_registry != nullptr;
            }
            void Reset() noexcept;

        private:
            friend class AssetRegistry;
            AssetRegistry* m_registry = nullptr;
        };
        [[nodiscard]] bool TryFreeze(Freeze* token) noexcept;

        /// A recovery owner excludes ordinary registry mutations while applying
        /// snapshot-guarded changes. The registry must outlive the token, and
        /// the owner must serialize token use and destruction.
        class Recovery final
        {
        public:
            enum class ChangeKind : uint8_t
            {
                Refresh = 0,
                Rename,
                Remove,
            };
            struct Change
            {
                uint32_t           RecordIndex = UINT32_MAX;
                ChangeKind         Kind        = ChangeKind::Refresh;
                Core::VFS::VFSPath NewPath     = {};
            };
            enum BatchFlag : uint8_t
            {
                Affected = 1u << 0,
                Removed  = 1u << 1,
                Renamed  = 1u << 2,
            };
            struct BatchWorkspace
            {
                std::span<AssetRecordSnapshot> Current   = {};
                std::span<uint32_t>            UUIDOrder = {};
                std::span<uint8_t>             Flags     = {};
                std::span<uuids::uuid>         Cascade   = {};
                std::span<uuids::uuid>         Visited   = {};
            };
            Recovery() = default;
            ~Recovery()
            {
                Reset();
            }
            Recovery(const Recovery&)                = delete;
            Recovery& operator=(const Recovery&)     = delete;
            Recovery(Recovery&&)                     = delete;
            Recovery&          operator=(Recovery&&) = delete;

            /// A new loss or rejected ordinary mutation invalidates the lease.
            [[nodiscard]] bool IsCurrent() const noexcept;
            /// Renames and marks stale without cache or listener publication.
            /// The caller verifies filesystem identity and watcher continuity.
            /// An applied rename can race another loss. Check IsCurrent before
            /// further publication; an invalid lease requires reconciliation to
            /// restart and does not roll back already applied changes.
            [[nodiscard]] bool TryRename(const AssetRecordSnapshot&, const Core::VFS::VFSPath&);
            /// Worker-side bounded dependency traversal. A failed or invalidated
            /// attempt invalidates the output and leaves count unchanged.
            [[nodiscard]] bool TryCollectCascade(const AssetRecordSnapshot&, std::span<uuids::uuid> output, std::span<uuids::uuid> visited, uint32_t* count) const;
            /// Marks exactly one unchanged record stale without notifications.
            /// The caller also marks and publishes its dependent records.
            [[nodiscard]] bool TryMarkStale(const AssetRecordSnapshot&);
            /// Announces an already-stale record to cache and reload listeners.
            /// Callbacks run without the mutation mutex and can invalidate the
            /// lease. Failure may follow partial notifications and requires a
            /// fresh recovery attempt; the caller must not assume rollback.
            [[nodiscard]] bool TryPublishStale(const AssetRecordSnapshot&);
            /// Notify removal while the record is still readable. The caller
            /// publishes the affected dependency cascade separately. A loss
            /// can interrupt delivery after some notifications have run.
            [[nodiscard]] bool TryPublishRemoved(const AssetRecordSnapshot&);
            /// Worker-side removal after the latest successful removal
            /// notification for this record. This also removes dependency edges
            /// but does not wait for GPU retirement.
            /// A concurrent loss can invalidate the result after removal.
            [[nodiscard]] bool TryRemove(const AssetRecordSnapshot&);
            /// Apply an already verified set of source changes and its complete
            /// dependent closure. Run off the frame-critical thread. Records
            /// must be the complete, unchanged registry snapshot, and all
            /// buffers must be exclusive and non-overlapping. On success,
            /// Current and Flags are indexed like records; affected, nonremoved
            /// entries require downstream revalidation or rebuild. Callbacks
            /// must be safe on the worker running this operation. A failure
            /// invalidates the output and
            /// may follow partial mutation or notification; recovery must be
            /// restarted. The caller still owns filesystem/watcher verification,
            /// new-source registration, imports and GPU publication.
            [[nodiscard]] bool TryApplyBatch(std::span<const AssetRecordSnapshot> records, std::span<const Change> changes, BatchWorkspace workspace);
            void               Reset() noexcept;

        private:
            friend class AssetRegistry;
            [[nodiscard]] bool           MatchesExpected(const AssetRecordSnapshot&) const;
            [[nodiscard]] bool           PublishChange(const AssetRecordSnapshot&, bool removed);
            void                         ForgetRemoval() noexcept;
            AssetRegistry*               m_registry         = nullptr;
            uint64_t                     m_generation       = 0;
            uuids::uuid                  m_notified_removal = {};
            Helpers::Handle<AssetRecord> m_notified_handle  = {};
        };
        /// Expected generation must come from the observation being applied.
        /// Acquire before capturing the registry snapshot, or revalidate every
        /// observed record after acquisition before applying a recovery plan.
        [[nodiscard]] bool TryBeginRecovery(uint64_t expected_generation, Recovery*) noexcept;
        void               EnableLookupDenialAudit() noexcept
        {
            m_deny_lookup.store(true, std::memory_order_release);
        }
        [[nodiscard]] uint64_t DeniedLookupCount() const noexcept
        {
            return m_denied_lookups.load(std::memory_order_acquire);
        }

        /// Lost watcher events invalidate the registry's change history until a
        /// verified recovery replaces it. A plain rescan cannot clear this flag.
        void MarkWatchRecoveryRequired() noexcept
        {
            uint64_t generation = m_watch_recovery_generation.load(std::memory_order_relaxed);
            while (generation != UINT64_MAX && !m_watch_recovery_generation.compare_exchange_weak(generation, generation + 1, std::memory_order_release, std::memory_order_relaxed))
            {
            }
        }
        [[nodiscard]] bool WatchRecoveryRequired() const noexcept
        {
            return m_watch_recovery_generation.load(std::memory_order_acquire) != 0;
        }
        [[nodiscard]] uint64_t WatchRecoveryGeneration() const noexcept
        {
            return m_watch_recovery_generation.load(std::memory_order_acquire);
        }

        // arena: persistent arena. scratch_size: byte size of BFS scratch sub-arena.
        void               Initialize(Core::Memory::ArenaAllocator* arena, uint64_t scratch_size = 65536);

        // Registration
        RegisterResult     Register(const uuids::uuid& uuid, Managers::AssetType type, const Core::VFS::VFSPath& path, const Core::VFS::MetaFileData& meta);

        RegisterResult     RegisterLoaded(const uuids::uuid& uuid, Managers::AssetType type, const Core::VFS::VFSPath& path, const Core::VFS::MetaFileData& meta, Managers::AssetHandle slot_handle);
        [[nodiscard]] bool TryReadRecord(const uuids::uuid& uuid, AssetRecordSnapshot* out) const;
        [[nodiscard]] bool TryReadRecordByPath(const Core::VFS::VFSPath& path, AssetRecordSnapshot* out) const;
        [[nodiscard]] bool TryCopySnapshots(std::span<AssetRecordSnapshot> destination, uint32_t* count) const;
        [[nodiscard]] bool TryReadSlot(const uuids::uuid& uuid, Managers::AssetType type, Managers::AssetHandle* out) const;
        /// No callbacks are fired until the cache owner has published complete CPU data
        /// and calls SetState(Loaded). Failure changes neither record.
        [[nodiscard]] bool TryBindLoadedMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy = nullptr);
        // Snapshot-guarded, allocation/callback-free binding. Caller commits CPU
        // data before announcing readiness through SetState.
        [[nodiscard]] bool TryBindLoadedAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot);
        /// Recovery staging binds complete CPU data while keeping readiness
        /// stale until source metadata and GPU publication are verified.
        [[nodiscard]] bool TryBindStaleAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot);
        [[nodiscard]] bool TryBindStaleMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy = nullptr);
        /// Publish metadata and Loaded state only for the exact retained record.
        /// A listener can report a new loss after publication, in which case
        /// false requires recovery and does not roll the committed state back.
        [[nodiscard]] bool TryFinishImport(const AssetRecordSnapshot& expected, const Core::VFS::MetaFileData& meta);
        bool               Remove(const uuids::uuid& uuid);
        bool               Remove(Helpers::Handle<AssetRecord> handle);

        // Dependency management
        bool               AddDependency(const uuids::uuid& dependent, const uuids::uuid& dependency);
        bool               RemoveDependency(const uuids::uuid& dependent, const uuids::uuid& dependency);

        // State transitions
        bool               SetState(const uuids::uuid& uuid, AssetState new_state);
        [[nodiscard]] bool TrySetStateIfUnchanged(const AssetRecordSnapshot& expected, AssetState new_state);
        bool               UpdateMeta(const uuids::uuid& uuid, const Core::VFS::MetaFileData& new_meta, AssetState new_state = AssetState::Loaded);

        // Lookup
        const AssetRecord* FindByUUID(const uuids::uuid& uuid) const;
        const AssetRecord* FindByPath(const Core::VFS::VFSPath& path) const;
        const AssetRecord* Access(Helpers::Handle<AssetRecord> handle) const;

        // Query
        struct QueryFilter
        {
            std::optional<Managers::AssetType> Type     = std::nullopt;
            const char*                        NameLike = nullptr;
            const char*                        Ext      = nullptr;
            std::optional<AssetState>          State    = std::nullopt;
        };

        struct QueryResult
        {
            Core::Containers::Array<Helpers::Handle<AssetRecord>> Handles;
            uint32_t                                              Count = 0;
        };

        QueryResult            Query(const QueryFilter& filter, Core::Memory::ArenaAllocator* arena) const;

        // Hot-reload callback: void(*)(void* ctx, span<const uuid> cascade)
        // Fired when any asset transitions to Loaded (first-time or re-import).
        void                   SetHotReloadCallback(void* ctx, void (*cb)(void*, std::span<const uuids::uuid>));

        // RRM callbacks — separate from the hot-reload callback so RRM can distinguish
        // first-time upload (OnReady) from hot-reload swap (OnStale).
        //
        // OnReady:  fired when SetState transitions an asset to Loaded.
        //           Signature: void(void* ctx, const uuids::uuid& uuid, Managers::AssetHandle slot_handle)
        // OnStale:  fired when OnAssetModified marks an asset Stale.
        //           Signature: void(void* ctx, const uuids::uuid& uuid)
        void                   SetOnReadyCallback(void* ctx, AssetReadyCallback cb);
        void                   SetOnStaleCallback(void* ctx, AssetStaleCallback cb);

        /// @brief Register a callback fired once per cascade UUID from OnAssetDeleted,
        ///        before each record is erased (so it can still read the record's Type).
        void                   SetOnRemovedCallback(void* ctx, AssetRemovedCallback cb);

        /// @brief Adds an observer without replacing the RRM's primary callback.
        /// @details Observer lifecycle is serialized with delivery. Removing an observer
        ///          waits for concurrent delivery; callbacks must return promptly.
        [[nodiscard]] bool     AddOnReadyListener(void* ctx, AssetReadyCallback cb);
        [[nodiscard]] bool     AddOnStaleListener(void* ctx, AssetStaleCallback cb);
        [[nodiscard]] bool     AddOnRemovedListener(void* ctx, AssetRemovedCallback cb);
        bool                   RemoveOnReadyListener(void* ctx, AssetReadyCallback cb);
        bool                   RemoveOnStaleListener(void* ctx, AssetStaleCallback cb);
        bool                   RemoveOnRemovedListener(void* ctx, AssetRemovedCallback cb);

        void                   OnAssetModified(const Core::VFS::VFSPath& path);
        void                   OnAssetDeleted(const Core::VFS::VFSPath& path);

        /// @brief UUID-based equivalent of OnAssetModified's stale-marking, for callers
        ///        (e.g. AssetManager::IngestMesh re-ingesting an in-memory asset) that
        ///        have no VFSPath to look up. No dependency cascade — fires OnStale for
        ///        this UUID only.
        void                   MarkStale(const uuids::uuid& uuid);
        void                   OnAssetRenamed(const Core::VFS::VFSPath& old_path, const Core::VFS::VFSPath& new_path);

        // Called per-file from the scanner's ScanComplete callback.
        void                   OnScanFileDiscovered(Core::VFS::IVFSContext& ctx, const Core::VFS::VFSPath& path, Managers::AssetType type, uint64_t observed_hash);

        uint32_t               RecordCount() const;
        uint32_t               EdgeCount() const;
        const DependencyGraph& GetGraph() const
        {
            return m_graph;
        }

        // Write DOT-format graph to out_buf. Returns bytes written (0 if buffer too small).
        uint32_t                   DumpGraphDOT(char* out_buf, uint32_t out_len) const;

        static Managers::AssetType InferTypeFromExtension(const Core::VFS::VFSPath& path);
        static bool                ExtensionMatches(const Core::VFS::VFSPath& path, const char* ext);

    private:
        class Mutation final
        {
        public:
            explicit Mutation(AssetRegistry& registry) noexcept;
            ~Mutation();
            Mutation(const Mutation&)            = delete;
            Mutation& operator=(const Mutation&) = delete;
            explicit  operator bool() const noexcept
            {
                return m_registry != nullptr;
            }

        private:
            AssetRegistry* m_registry = nullptr;
        };
        std::mutex         m_mutation_mutex   = {};
        uint32_t           m_active_mutations = 0;
        bool               m_frozen           = false;
        [[nodiscard]] bool DenyLookup() const noexcept
        {
            if (!m_deny_lookup.load(std::memory_order_acquire))
            {
                return false;
            }
            m_denied_lookups.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        std::atomic<bool>             m_deny_lookup               = false;
        std::atomic<uint64_t>         m_watch_recovery_generation = 0;
        mutable std::atomic<uint64_t> m_denied_lookups            = 0;
        AssetIndex                    m_index                     = {};
        DependencyGraph               m_graph                     = {};
        void*                         m_reload_cb_ctx             = nullptr;
        void (*m_reload_cb)(void*, std::span<const uuids::uuid>)  = nullptr;

        void*                     m_ready_cb_ctx                  = nullptr;
        AssetReadyCallback        m_ready_cb                      = nullptr;
        void*                     m_stale_cb_ctx                  = nullptr;
        AssetStaleCallback        m_stale_cb                      = nullptr;
        void*                     m_removed_cb_ctx                = nullptr;
        AssetRemovedCallback      m_removed_cb                    = nullptr;

        static constexpr uint32_t kMaxEventListeners              = 4;
        struct ReadyListener
        {
            void*              Context  = nullptr;
            AssetReadyCallback Callback = nullptr;
        };
        struct StaleListener
        {
            void*              Context  = nullptr;
            AssetStaleCallback Callback = nullptr;
        };
        struct RemovedListener
        {
            void*                Context  = nullptr;
            AssetRemovedCallback Callback = nullptr;
        };
        ReadyListener                m_ready_listeners[kMaxEventListeners]   = {};
        StaleListener                m_stale_listeners[kMaxEventListeners]   = {};
        RemovedListener              m_removed_listeners[kMaxEventListeners] = {};
        std::recursive_mutex         m_listener_mutex                        = {};

        void                         NotifyReadyListeners(const uuids::uuid& uuid, Managers::AssetHandle handle);
        void                         NotifyLoaded(const uuids::uuid& uuid, Managers::AssetHandle handle);
        void                         NotifyStaleListeners(const uuids::uuid& uuid);
        void                         NotifyRemovedListeners(const uuids::uuid& uuid, Managers::AssetType type);

        Core::Memory::ArenaAllocator m_scratch = {};

        bool                         PassesFilter(const AssetRecord& rec, const QueryFilter& f) const;
    };

} // namespace ZEngine::Core::VFS
