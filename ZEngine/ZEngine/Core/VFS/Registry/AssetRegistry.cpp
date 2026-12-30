#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/ZEngineDef.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace ZEngine::Core::VFS
{
    AssetRegistry::Mutation::Mutation(AssetRegistry& registry) noexcept
    {
        std::lock_guard lock(registry.m_mutation_mutex);
        if (registry.m_frozen)
        {
            // Callers of legacy void operations cannot retry. Preserve the fact
            // that the registry may no longer reflect the source project.
            registry.MarkWatchRecoveryRequired();
            return;
        }
        ++registry.m_active_mutations;
        m_registry = &registry;
    }

    AssetRegistry::Mutation::~Mutation()
    {
        if (m_registry)
        {
            std::lock_guard lock(m_registry->m_mutation_mutex);
            --m_registry->m_active_mutations;
        }
    }

    bool AssetRegistry::TryFreeze(Freeze* token) noexcept
    {
        if (!token || *token)
        {
            return false;
        }
        std::unique_lock lock(m_mutation_mutex, std::try_to_lock);
        if (!lock.owns_lock() || m_frozen || m_active_mutations || WatchRecoveryRequired())
        {
            return false;
        }
        m_frozen          = true;
        token->m_registry = this;
        return true;
    }

    void AssetRegistry::Freeze::Reset() noexcept
    {
        if (m_registry)
        {
            std::lock_guard lock(m_registry->m_mutation_mutex);
            m_registry->m_frozen = false;
            m_registry           = nullptr;
        }
    }

    bool AssetRegistry::TryBeginRecovery(uint64_t expected_generation, Recovery* token) noexcept
    {
        if (!token || token->m_registry || !expected_generation || expected_generation == UINT64_MAX)
        {
            return false;
        }
        std::unique_lock lock(m_mutation_mutex, std::try_to_lock);
        if (!lock.owns_lock() || m_frozen || m_active_mutations || !WatchRecoveryRequired() || WatchRecoveryGeneration() != expected_generation)
        {
            return false;
        }
        m_frozen            = true;
        token->m_registry   = this;
        token->m_generation = expected_generation;
        return true;
    }

    bool AssetRegistry::Recovery::IsCurrent() const noexcept
    {
        return m_registry && m_registry->WatchRecoveryGeneration() == m_generation;
    }

    bool AssetRegistry::Recovery::TryRename(const AssetRecordSnapshot& expected, const Core::VFS::VFSPath& new_path)
    {
        if (!m_registry)
        {
            return false;
        }
        std::lock_guard lock(m_registry->m_mutation_mutex);
        if (!IsCurrent() || m_registry->DenyLookup())
        {
            return false;
        }
        if (!m_registry->m_index.TryRenameStaleIfUnchanged(expected, new_path))
        {
            return false;
        }
        ForgetRemoval();
        return true;
    }

    bool AssetRegistry::Recovery::TryMarkStale(const AssetRecordSnapshot& expected)
    {
        if (!m_registry)
        {
            return false;
        }
        std::lock_guard lock(m_registry->m_mutation_mutex);
        if (!IsCurrent() || m_registry->DenyLookup())
        {
            return false;
        }
        if (!m_registry->m_index.TryMarkStaleIfUnchanged(expected))
        {
            return false;
        }
        ForgetRemoval();
        return true;
    }

    bool AssetRegistry::Recovery::TryCollectCascade(const AssetRecordSnapshot& expected, std::span<uuids::uuid> output, std::span<uuids::uuid> visited, uint32_t* count) const
    {
        if (!count || !MatchesExpected(expected))
        {
            return false;
        }
        const uint32_t previous_count = *count;
        if (!m_registry->m_graph.TryCollectCascade(expected.Record.UUID, output, visited, count))
        {
            return false;
        }
        if (!IsCurrent())
        {
            *count = previous_count;
            return false;
        }
        return true;
    }

    bool AssetRegistry::Recovery::MatchesExpected(const AssetRecordSnapshot& expected) const
    {
        AssetRecordSnapshot current = {};
        return m_registry && IsCurrent() && !m_registry->DenyLookup() && m_registry->m_index.TryReadRecord(expected.Record.UUID, &current) && MatchesAssetRecordSnapshot(&current.Handle, &current.Record, expected);
    }

    bool AssetRegistry::Recovery::TryPublishStale(const AssetRecordSnapshot& expected)
    {
        return PublishChange(expected, false);
    }

    bool AssetRegistry::Recovery::TryPublishRemoved(const AssetRecordSnapshot& expected)
    {
        return PublishChange(expected, true);
    }

    bool AssetRegistry::Recovery::PublishChange(const AssetRecordSnapshot& expected, bool removed)
    {
        ForgetRemoval();
        if (!m_registry || (!removed && expected.Record.State != AssetState::Stale))
        {
            return false;
        }
        {
            std::lock_guard lock(m_registry->m_mutation_mutex);
            if (!MatchesExpected(expected))
            {
                return false;
            }
        }
        const uuids::uuid id = expected.Record.UUID;
        if (m_registry->m_reload_cb)
        {
            m_registry->m_reload_cb(m_registry->m_reload_cb_ctx, std::span<const uuids::uuid>(&id, 1));
            if (!IsCurrent())
            {
                return false;
            }
        }
        if (removed && m_registry->m_removed_cb)
        {
            m_registry->m_removed_cb(m_registry->m_removed_cb_ctx, id, expected.Record.Type);
        }
        else if (!removed && m_registry->m_stale_cb)
        {
            m_registry->m_stale_cb(m_registry->m_stale_cb_ctx, id);
        }
        if (!IsCurrent())
        {
            return false;
        }
        if (removed)
        {
            m_registry->NotifyRemovedListeners(id, expected.Record.Type);
        }
        else
        {
            m_registry->NotifyStaleListeners(id);
        }
        if (!IsCurrent())
        {
            return false;
        }
        if (removed)
        {
            m_notified_removal = id;
            m_notified_handle  = expected.Handle;
        }
        return true;
    }

    bool AssetRegistry::Recovery::TryRemove(const AssetRecordSnapshot& expected)
    {
        if (!m_registry)
        {
            return false;
        }
        std::lock_guard lock(m_registry->m_mutation_mutex);
        if (m_notified_removal != expected.Record.UUID || m_notified_handle != expected.Handle || !MatchesExpected(expected))
        {
            return false;
        }
        ForgetRemoval();
        m_registry->m_graph.RemoveAsset(expected.Record.UUID);
        if (!m_registry->m_index.Remove(expected.Handle))
        {
            m_registry->MarkWatchRecoveryRequired();
            return false;
        }
        return IsCurrent();
    }

    bool AssetRegistry::Recovery::TryApplyBatch(std::span<const AssetRecordSnapshot> records, std::span<const Change> changes, BatchWorkspace workspace)
    {
        const size_t count = records.size();
        if (!IsCurrent() || count > AssetIndex::MAX_ASSETS || changes.size() > count || workspace.Current.size() < count || workspace.UUIDOrder.size() < count || workspace.Flags.size() < count || workspace.Cascade.size() < count || workspace.Visited.size() < count * 2 || m_registry->RecordCount() != count)
        {
            return false;
        }
        workspace.Current   = workspace.Current.first(count);
        workspace.UUIDOrder = workspace.UUIDOrder.first(count);
        workspace.Flags     = workspace.Flags.first(count);
        workspace.Cascade   = workspace.Cascade.first(count);
        workspace.Visited   = workspace.Visited.first(count * 2);

        struct Range
        {
            uintptr_t Begin = 0;
            uintptr_t End   = 0;
        };
        const auto range = [](const void* data, size_t count, size_t element_size, Range* output) {
            if (!count)
            {
                return true;
            }
            if (!data || count > UINTPTR_MAX / element_size)
            {
                return false;
            }
            const uintptr_t begin = reinterpret_cast<uintptr_t>(data);
            const uintptr_t bytes = count * element_size;
            if (begin > UINTPTR_MAX - bytes)
            {
                return false;
            }
            *output = {.Begin = begin, .End = begin + bytes};
            return true;
        };
        std::array<Range, 7> ranges = {};
        if (!range(records.data(), count, sizeof(AssetRecordSnapshot), &ranges[0]) || !range(changes.data(), changes.size(), sizeof(Change), &ranges[1]) || !range(workspace.Current.data(), count, sizeof(AssetRecordSnapshot), &ranges[2]) || !range(workspace.UUIDOrder.data(), count, sizeof(uint32_t), &ranges[3]) || !range(workspace.Flags.data(), count, sizeof(uint8_t), &ranges[4]) || !range(workspace.Cascade.data(), count, sizeof(uuids::uuid), &ranges[5]) || !range(workspace.Visited.data(), count * 2, sizeof(uuids::uuid), &ranges[6]))
        {
            return false;
        }
        for (size_t i = 0; i < ranges.size(); ++i)
        {
            for (size_t j = i + 1; j < ranges.size(); ++j)
            {
                if (ranges[i].Begin < ranges[j].End && ranges[j].Begin < ranges[i].End)
                {
                    return false;
                }
            }
        }

        constexpr uint8_t seed = 1u << 3;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (records[i].Record.UUID.is_nil() || !MatchesExpected(records[i]))
            {
                return false;
            }
            workspace.Current[i]   = records[i];
            workspace.UUIDOrder[i] = i;
            workspace.Flags[i]     = 0;
        }
        if (count > 1)
        {
            std::sort(workspace.UUIDOrder.begin(), workspace.UUIDOrder.end(), [&](uint32_t a, uint32_t b) { return records[a].Record.UUID < records[b].Record.UUID; });
        }
        for (size_t i = 1; i < count; ++i)
        {
            if (records[workspace.UUIDOrder[i - 1]].Record.UUID == records[workspace.UUIDOrder[i]].Record.UUID)
            {
                return false;
            }
        }
        for (size_t i = 0; i < changes.size(); ++i)
        {
            const auto& change = changes[i];
            if (change.RecordIndex >= count || change.Kind > ChangeKind::Remove || (workspace.Flags[change.RecordIndex] & seed))
            {
                return false;
            }
            workspace.Flags[change.RecordIndex] |= seed;
            if (change.Kind == ChangeKind::Remove)
            {
                workspace.Flags[change.RecordIndex] |= Removed;
            }
            else if (change.Kind == ChangeKind::Rename)
            {
                AssetRecordSnapshot occupied = {};
                if (!change.NewPath.IsValid() || change.NewPath.IsRoot() || change.NewPath == records[change.RecordIndex].Record.Path || m_registry->TryReadRecordByPath(change.NewPath, &occupied))
                {
                    return false;
                }
                for (size_t previous = 0; previous < i; ++previous)
                {
                    if (changes[previous].Kind == ChangeKind::Rename && changes[previous].NewPath.Hash() == change.NewPath.Hash())
                    {
                        return false;
                    }
                }
                workspace.Flags[change.RecordIndex] |= Renamed;
            }
        }

        // Collect every dependent before removing any graph edges. A seed
        // already reached by another traversal needs no second traversal.
        for (const auto& change : changes)
        {
            if (workspace.Flags[change.RecordIndex] & Affected)
            {
                continue;
            }
            uint32_t found = 0;
            if (!TryCollectCascade(records[change.RecordIndex], workspace.Cascade, workspace.Visited, &found))
            {
                return false;
            }
            for (uint32_t i = 0; i < found; ++i)
            {
                const auto position = std::lower_bound(workspace.UUIDOrder.begin(), workspace.UUIDOrder.end(), workspace.Cascade[i], [&](uint32_t index, const uuids::uuid& id) { return records[index].Record.UUID < id; });
                if (position == workspace.UUIDOrder.end() || records[*position].Record.UUID != workspace.Cascade[i])
                {
                    return false;
                }
                workspace.Flags[*position] |= Affected;
            }
        }
        for (size_t i = 0; i < count; ++i)
        {
            if ((workspace.Flags[i] & Affected) && !(workspace.Flags[i] & Removed) && !records[i].Record.Path.IsValid())
            {
                return false;
            }
        }

        for (const auto& change : changes)
        {
            if (change.Kind == ChangeKind::Rename && (!TryRename(records[change.RecordIndex], change.NewPath) || !m_registry->TryReadRecord(records[change.RecordIndex].Record.UUID, &workspace.Current[change.RecordIndex])))
            {
                return false;
            }
        }
        for (size_t i = 0; i < count; ++i)
        {
            if ((workspace.Flags[i] & Affected) && !(workspace.Flags[i] & (Removed | Renamed)))
            {
                if (!TryMarkStale(records[i]) || !m_registry->TryReadRecord(records[i].Record.UUID, &workspace.Current[i]))
                {
                    return false;
                }
            }
        }
        for (size_t i = 0; i < count; ++i)
        {
            workspace.Flags[i] &= ~seed;
            if ((workspace.Flags[i] & Affected) && !(workspace.Flags[i] & Removed) && !TryPublishStale(workspace.Current[i]))
            {
                return false;
            }
        }
        for (size_t i = 0; i < count; ++i)
        {
            if ((workspace.Flags[i] & Removed) && (!TryPublishRemoved(records[i]) || !TryRemove(records[i])))
            {
                return false;
            }
        }
        return IsCurrent();
    }

    void AssetRegistry::Recovery::Reset() noexcept
    {
        if (m_registry)
        {
            std::lock_guard lock(m_registry->m_mutation_mutex);
            m_registry->m_frozen = false;
            m_registry           = nullptr;
            m_generation         = 0;
            ForgetRemoval();
        }
    }

    void AssetRegistry::Recovery::ForgetRemoval() noexcept
    {
        m_notified_removal = {};
        m_notified_handle  = {};
    }

    void AssetRegistry::Initialize(Core::Memory::ArenaAllocator* arena, uint64_t scratch_size)
    {
        arena->CreateSubArena(scratch_size, &m_scratch, "AssetRegistryScratch");
        m_index.Initialize(arena);
        m_graph.Initialize(arena);
    }

    RegisterResult AssetRegistry::Register(const uuids::uuid& uuid, Managers::AssetType type, const Core::VFS::VFSPath& path, const Core::VFS::MetaFileData& meta)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return {.Error = RegisterError::Frozen};
        }
        return m_index.Register(uuid, type, path, meta);
    }

    RegisterResult AssetRegistry::RegisterLoaded(const uuids::uuid& uuid, Managers::AssetType type, const Core::VFS::VFSPath& path, const Core::VFS::MetaFileData& meta, Managers::AssetHandle slot_handle)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return {.Error = RegisterError::Frozen};
        }
        RegisterResult result = m_index.Register(uuid, type, path, meta);
        if (!result.IsOk())
        {
            // DuplicateUUID means VFSScanner pre-registered this file. Update the
            // existing record's SlotHandle so the RRM callback receives the correct slot.
            if (result.Error == RegisterError::DuplicateUUID)
            {
                Helpers::Handle<AssetRecord> h = m_index.FindByUUID(uuid);
                if (m_index.SetLoadedHandle(h, slot_handle))
                {
                    return RegisterResult{h};
                }
            }
            return result;
        }

        if (!m_index.SetLoadedHandle(result.Handle, slot_handle))
        {
            return {.Error = RegisterError::SlotExhausted};
        }
        return result;
    }

    bool AssetRegistry::TryReadRecord(const uuids::uuid& uuid, AssetRecordSnapshot* out) const
    {
        if (DenyLookup())
        {
            return false;
        }
        return m_index.TryReadRecord(uuid, out);
    }

    bool AssetRegistry::TryReadRecordByPath(const Core::VFS::VFSPath& path, AssetRecordSnapshot* out) const
    {
        if (DenyLookup())
        {
            return false;
        }
        return m_index.TryReadRecordByPath(path, out);
    }

    bool AssetRegistry::TryCopySnapshots(std::span<AssetRecordSnapshot> destination, uint32_t* count) const
    {
        return !DenyLookup() && m_index.TryCopySnapshots(destination, count);
    }

    bool AssetRegistry::TryReadSlot(const uuids::uuid& uuid, Managers::AssetType type, Managers::AssetHandle* out) const
    {
        if (DenyLookup())
        {
            return false;
        }
        return m_index.TryReadSlot(uuid, type, out);
    }

    bool AssetRegistry::TryBindLoadedAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        if (DenyLookup())
        {
            return false;
        }
        return m_index.TryBindLoadedAsset(expected, slot);
    }

    bool AssetRegistry::TryBindStaleAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot)
    {
        Mutation mutation(*this);
        return mutation && !DenyLookup() && m_index.TryBindStaleAsset(expected, slot);
    }

    bool AssetRegistry::TryBindStaleMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy)
    {
        Mutation mutation(*this);
        return mutation && !DenyLookup() && m_index.TryBindStaleMesh(expected, hierarchy, mesh_slot, hierarchy_slot, retained_hierarchy);
    }

    bool AssetRegistry::TryBindLoadedMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        if (DenyLookup())
        {
            return false;
        }
        return m_index.TryBindLoadedMesh(expected, hierarchy, mesh_slot, hierarchy_slot, retained_hierarchy);
    }

    bool AssetRegistry::Remove(const uuids::uuid& uuid)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        m_graph.RemoveAsset(uuid);
        Helpers::Handle<AssetRecord> h = m_index.FindByUUID(uuid);
        if (!h.Valid())
        {
            return false;
        }
        return m_index.Remove(h);
    }

    bool AssetRegistry::Remove(Helpers::Handle<AssetRecord> handle)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        AssetRecord* rec = m_index.Access(handle);
        if (!rec)
        {
            return false;
        }
        m_graph.RemoveAsset(rec->UUID);
        return m_index.Remove(handle);
    }

    bool AssetRegistry::AddDependency(const uuids::uuid& dependent, const uuids::uuid& dependency)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        return m_graph.AddEdge(dependent, dependency);
    }

    bool AssetRegistry::RemoveDependency(const uuids::uuid& dependent, const uuids::uuid& dependency)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        return m_graph.RemoveEdge(dependent, dependency);
    }

    bool AssetRegistry::SetState(const uuids::uuid& uuid, AssetState new_state)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        Helpers::Handle<AssetRecord> h = m_index.FindByUUID(uuid);
        if (!h.Valid())
        {
            return false;
        }
        bool ok = m_index.SetState(h, new_state);
        if (ok && new_state == AssetState::Loaded)
        {
            const AssetRecord* rec = m_index.Access(h);
            if (rec)
            {
                NotifyLoaded(uuid, rec->SlotHandle);
            }
        }
        return ok;
    }

    bool AssetRegistry::TryFinishImport(const AssetRecordSnapshot& expected, const Core::VFS::MetaFileData& meta)
    {
        Mutation              mutation(*this);
        Managers::AssetHandle slot       = 0;
        const uint64_t        generation = WatchRecoveryGeneration();
        if (!mutation || DenyLookup() || !m_index.TryFinishImport(expected, meta, &slot))
        {
            return false;
        }
        NotifyLoaded(expected.Record.UUID, slot);
        return WatchRecoveryGeneration() == generation;
    }

    bool AssetRegistry::TrySetStateIfUnchanged(const AssetRecordSnapshot& expected, AssetState new_state)
    {
        Mutation   mutation(*this);
        const bool loaded_to_stale = expected.Record.State == AssetState::Loaded && new_state == AssetState::Stale;
        const bool stale_to_loaded = expected.Record.State == AssetState::Stale && new_state == AssetState::Loaded;
        if (!mutation || DenyLookup() || !expected.Record.HasLoadedSlot || (!loaded_to_stale && !stale_to_loaded) || !m_index.TrySetStateIfUnchanged(expected, new_state))
        {
            return false;
        }
        if (new_state == AssetState::Loaded)
        {
            NotifyLoaded(expected.Record.UUID, expected.Record.SlotHandle);
        }
        else if (new_state == AssetState::Stale)
        {
            if (m_reload_cb)
            {
                m_reload_cb(m_reload_cb_ctx, std::span<const uuids::uuid>(&expected.Record.UUID, 1));
            }
            if (m_stale_cb)
            {
                m_stale_cb(m_stale_cb_ctx, expected.Record.UUID);
            }
            NotifyStaleListeners(expected.Record.UUID);
        }
        return true;
    }

    void AssetRegistry::NotifyLoaded(const uuids::uuid& uuid, Managers::AssetHandle handle)
    {
        if (m_reload_cb)
        {
            m_reload_cb(m_reload_cb_ctx, std::span<const uuids::uuid>(&uuid, 1));
        }
        if (m_ready_cb)
        {
            m_ready_cb(m_ready_cb_ctx, uuid, handle);
        }
        NotifyReadyListeners(uuid, handle);
    }

    bool AssetRegistry::UpdateMeta(const uuids::uuid& uuid, const Core::VFS::MetaFileData& new_meta, AssetState new_state)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return false;
        }
        Helpers::Handle<AssetRecord> h = m_index.FindByUUID(uuid);
        if (!h.Valid())
        {
            return false;
        }
        return m_index.Update(h, new_meta, new_state);
    }

    const AssetRecord* AssetRegistry::FindByUUID(const uuids::uuid& uuid) const
    {
        if (DenyLookup())
        {
            return nullptr;
        }
        Helpers::Handle<AssetRecord> h = m_index.FindByUUID(uuid);
        return h.Valid() ? m_index.Access(h) : nullptr;
    }

    const AssetRecord* AssetRegistry::FindByPath(const Core::VFS::VFSPath& path) const
    {
        if (DenyLookup())
        {
            return nullptr;
        }
        Helpers::Handle<AssetRecord> h = m_index.FindByPath(path);
        return h.Valid() ? m_index.Access(h) : nullptr;
    }

    const AssetRecord* AssetRegistry::Access(Helpers::Handle<AssetRecord> handle) const
    {
        if (DenyLookup())
        {
            return nullptr;
        }
        return handle.Valid() ? m_index.Access(handle) : nullptr;
    }

    void AssetRegistry::SetHotReloadCallback(void* ctx, void (*cb)(void*, std::span<const uuids::uuid>))
    {
        m_reload_cb_ctx = ctx;
        m_reload_cb     = cb;
    }

    void AssetRegistry::SetOnReadyCallback(void* ctx, AssetReadyCallback cb)
    {
        m_ready_cb_ctx = ctx;
        m_ready_cb     = cb;
    }

    void AssetRegistry::SetOnStaleCallback(void* ctx, AssetStaleCallback cb)
    {
        m_stale_cb_ctx = ctx;
        m_stale_cb     = cb;
    }

    void AssetRegistry::SetOnRemovedCallback(void* ctx, AssetRemovedCallback cb)
    {
        m_removed_cb_ctx = ctx;
        m_removed_cb     = cb;
    }

    bool AssetRegistry::AddOnReadyListener(void* ctx, AssetReadyCallback cb)
    {
        std::lock_guard lock(m_listener_mutex);
        if (!cb)
        {
            return false;
        }
        for (ReadyListener& listener : m_ready_listeners)
        {
            if (listener.Callback == cb && listener.Context == ctx)
            {
                return true;
            }
        }
        for (ReadyListener& listener : m_ready_listeners)
        {
            if (!listener.Callback)
            {
                listener = {ctx, cb};
                return true;
            }
        }
        return false;
    }

    bool AssetRegistry::AddOnStaleListener(void* ctx, AssetStaleCallback cb)
    {
        std::lock_guard lock(m_listener_mutex);
        if (!cb)
        {
            return false;
        }
        for (StaleListener& listener : m_stale_listeners)
        {
            if (listener.Callback == cb && listener.Context == ctx)
            {
                return true;
            }
        }
        for (StaleListener& listener : m_stale_listeners)
        {
            if (!listener.Callback)
            {
                listener = {ctx, cb};
                return true;
            }
        }
        return false;
    }

    bool AssetRegistry::AddOnRemovedListener(void* ctx, AssetRemovedCallback cb)
    {
        std::lock_guard lock(m_listener_mutex);
        if (!cb)
        {
            return false;
        }
        for (RemovedListener& listener : m_removed_listeners)
        {
            if (listener.Callback == cb && listener.Context == ctx)
            {
                return true;
            }
        }
        for (RemovedListener& listener : m_removed_listeners)
        {
            if (!listener.Callback)
            {
                listener = {ctx, cb};
                return true;
            }
        }
        return false;
    }

    bool AssetRegistry::RemoveOnReadyListener(void* ctx, AssetReadyCallback cb)
    {
        std::lock_guard lock(m_listener_mutex);
        for (ReadyListener& listener : m_ready_listeners)
        {
            if (listener.Callback == cb && listener.Context == ctx)
            {
                listener = {};
                return true;
            }
        }
        return false;
    }

    bool AssetRegistry::RemoveOnStaleListener(void* ctx, AssetStaleCallback cb)
    {
        std::lock_guard lock(m_listener_mutex);
        for (StaleListener& listener : m_stale_listeners)
        {
            if (listener.Callback == cb && listener.Context == ctx)
            {
                listener = {};
                return true;
            }
        }
        return false;
    }

    bool AssetRegistry::RemoveOnRemovedListener(void* ctx, AssetRemovedCallback cb)
    {
        std::lock_guard lock(m_listener_mutex);
        for (RemovedListener& listener : m_removed_listeners)
        {
            if (listener.Callback == cb && listener.Context == ctx)
            {
                listener = {};
                return true;
            }
        }
        return false;
    }

    void AssetRegistry::OnAssetModified(const Core::VFS::VFSPath& path)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return;
        }
        Helpers::Handle<AssetRecord> handle = m_index.FindByPath(path);
        if (!handle.Valid())
        {
            return;
        }

        AssetRecord* rec = m_index.Access(handle);
        if (!rec)
        {
            return;
        }

        m_index.SetState(handle, AssetState::Stale);

        m_scratch.Clear();
        Core::Containers::Array<uuids::uuid> cascade;
        cascade.init(&m_scratch, 64);

        m_graph.CollectCascade(rec->UUID, cascade, &m_scratch);

        // Mark all cascade members (skip index 0 — already marked above)
        for (uint32_t i = 1; i < cascade.size(); ++i)
        {
            Helpers::Handle<AssetRecord> dep_h = m_index.FindByUUID(cascade[i]);
            if (dep_h.Valid())
            {
                m_index.SetState(dep_h, AssetState::Stale);
            }
        }

        if (m_reload_cb)
        {
            m_reload_cb(m_reload_cb_ctx, std::span<const uuids::uuid>(cascade.data(), cascade.size()));
        }

        for (uint32_t i = 0; i < cascade.size(); ++i)
        {
            if (m_stale_cb)
            {
                m_stale_cb(m_stale_cb_ctx, cascade[i]);
            }
            NotifyStaleListeners(cascade[i]);
        }
    }

    void AssetRegistry::MarkStale(const uuids::uuid& uuid)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return;
        }
        Helpers::Handle<AssetRecord> handle = m_index.FindByUUID(uuid);
        if (!handle.Valid())
        {
            return;
        }

        m_index.SetState(handle, AssetState::Stale);

        if (m_reload_cb)
        {
            m_reload_cb(m_reload_cb_ctx, std::span<const uuids::uuid>(&uuid, 1));
        }
        if (m_stale_cb)
        {
            m_stale_cb(m_stale_cb_ctx, uuid);
        }
        NotifyStaleListeners(uuid);
    }

    void AssetRegistry::OnAssetDeleted(const Core::VFS::VFSPath& path)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return;
        }
        Helpers::Handle<AssetRecord> handle = m_index.FindByPath(path);
        if (!handle.Valid())
        {
            return;
        }

        AssetRecord* rec = m_index.Access(handle);
        if (!rec)
        {
            return;
        }

        m_scratch.Clear();
        Core::Containers::Array<uuids::uuid> cascade;
        cascade.init(&m_scratch, 16);
        m_graph.CollectCascade(rec->UUID, cascade, &m_scratch);

        if (m_reload_cb && !cascade.empty())
        {
            m_reload_cb(m_reload_cb_ctx, std::span<const uuids::uuid>(cascade.data(), cascade.size()));
        }

        for (uint32_t i = 0; i < cascade.size(); ++i)
        {
            const AssetRecord* cascade_rec = FindByUUID(cascade[i]);
            if (!cascade_rec)
            {
                continue;
            }
            if (m_removed_cb)
            {
                m_removed_cb(m_removed_cb_ctx, cascade[i], cascade_rec->Type);
            }
            NotifyRemovedListeners(cascade[i], cascade_rec->Type);
        }

        Remove(rec->UUID);
    }

    void AssetRegistry::NotifyReadyListeners(const uuids::uuid& uuid, Managers::AssetHandle handle)
    {
        std::lock_guard lock(m_listener_mutex);
        for (const ReadyListener& listener : m_ready_listeners)
        {
            if (listener.Callback)
            {
                listener.Callback(listener.Context, uuid, handle);
            }
        }
    }

    void AssetRegistry::NotifyStaleListeners(const uuids::uuid& uuid)
    {
        std::lock_guard lock(m_listener_mutex);
        for (const StaleListener& listener : m_stale_listeners)
        {
            if (listener.Callback)
            {
                listener.Callback(listener.Context, uuid);
            }
        }
    }

    void AssetRegistry::NotifyRemovedListeners(const uuids::uuid& uuid, Managers::AssetType type)
    {
        std::lock_guard lock(m_listener_mutex);
        for (const RemovedListener& listener : m_removed_listeners)
        {
            if (listener.Callback)
            {
                listener.Callback(listener.Context, uuid, type);
            }
        }
    }

    void AssetRegistry::OnAssetRenamed(const Core::VFS::VFSPath& old_path, const Core::VFS::VFSPath& new_path)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return;
        }
        Helpers::Handle<AssetRecord> handle = m_index.FindByPath(old_path);
        if (!handle.Valid())
        {
            return;
        }
        if (!m_index.Rename(handle, new_path))
        {
            MarkWatchRecoveryRequired();
        }
    }

    void AssetRegistry::OnScanFileDiscovered(Core::VFS::IVFSContext& ctx, const Core::VFS::VFSPath& path, Managers::AssetType type, uint64_t observed_hash)
    {
        Mutation mutation(*this);
        if (!mutation)
        {
            return;
        }
        auto meta_result = Core::VFS::MetaFileIO::Read(ctx, path);
        if (!meta_result.Succeeded())
        {
            return;
        }

        const Core::VFS::MetaFileData& meta     = meta_result.Value();

        AssetRecordSnapshot            existing = {};
        if (m_index.TryReadRecordByPath(path, &existing))
        {
            if (existing.Record.UUID != meta.AssetUUID)
            {
                MarkWatchRecoveryRequired();
                return;
            }
            if ((existing.Record.Meta.SourceHash != meta.SourceHash || meta.SourceHash != observed_hash) && !m_index.TryMarkStaleIfUnchanged(existing))
            {
                // A concurrent registry mutation invalidated this observation.
                // Do not overwrite a newer import with scanner metadata.
                MarkWatchRecoveryRequired();
            }
            return;
        }

        const auto registered = Register(meta.AssetUUID, type, path, meta);
        if (registered.IsOk() && meta.SourceHash != observed_hash)
        {
            AssetRecordSnapshot current = {};
            if (!m_index.TryReadRecord(meta.AssetUUID, &current) || (current.Record.Meta.SourceHash != observed_hash && !m_index.TryMarkStaleIfUnchanged(current)))
            {
                MarkWatchRecoveryRequired();
            }
        }
    }

    bool AssetRegistry::PassesFilter(const AssetRecord& rec, const QueryFilter& f) const
    {
        if (f.State.has_value() && rec.State != f.State.value())
        {
            return false;
        }
        if (f.NameLike != nullptr && f.NameLike[0] != '\0')
        {
            if (std::strstr(rec.Name, f.NameLike) == nullptr)
            {
                return false;
            }
        }
        if (f.Ext != nullptr && f.Ext[0] != '\0')
        {
            if (!ExtensionMatches(rec.Path, f.Ext))
            {
                return false;
            }
        }
        return true;
    }

    struct QueryCtx
    {
        const AssetRegistry*                                   registry;
        const AssetRegistry::QueryFilter*                      filter;
        Core::Containers::Array<Helpers::Handle<AssetRecord>>* out;
    };

    AssetRegistry::QueryResult AssetRegistry::Query(const QueryFilter& filter, Core::Memory::ArenaAllocator* arena) const
    {
        QueryResult result{};
        result.Handles.init(arena, 64);
        if (DenyLookup())
        {
            return result;
        }

        if (filter.Type.has_value())
        {
            auto                                                  type_span = m_index.FindByType(filter.Type.value());

            // Copy handles out before releasing the internal span
            Core::Containers::Array<Helpers::Handle<AssetRecord>> type_copy;
            type_copy.init(arena, static_cast<uint32_t>(type_span.size() ? type_span.size() : 1));
            for (auto& h : type_span)
            {
                type_copy.push(h);
            }

            for (uint32_t i = 0; i < type_copy.size(); ++i)
            {
                const AssetRecord* rec = m_index.Access(type_copy[i]);
                if (!rec)
                {
                    continue;
                }
                if (!PassesFilter(*rec, filter))
                {
                    continue;
                }
                result.Handles.push(type_copy[i]);
            }
        }
        else
        {
            struct ForEachCtx
            {
                const AssetRegistry*                                   self;
                const QueryFilter*                                     filter;
                Core::Containers::Array<Helpers::Handle<AssetRecord>>* out;
            };

            ForEachCtx fe_ctx{this, &filter, &result.Handles};
            m_index.ForEach(&fe_ctx, [](void* raw, Helpers::Handle<AssetRecord> h, const AssetRecord& rec) {
                auto* fc = static_cast<ForEachCtx*>(raw);
                if (!fc->self->PassesFilter(rec, *fc->filter))
                {
                    return;
                }
                fc->out->push(h); // handle passed directly — no re-entrant FindByUUID needed
            });
        }

        result.Count = static_cast<uint32_t>(result.Handles.size());
        return result;
    }

    uint32_t AssetRegistry::RecordCount() const
    {
        return m_index.Count();
    }
    uint32_t AssetRegistry::EdgeCount() const
    {
        return m_graph.EdgeCount();
    }

    uint32_t AssetRegistry::DumpGraphDOT(char* out_buf, uint32_t out_len) const
    {
        if (!out_buf || out_len < 16)
        {
            return 0;
        }
        int written = std::snprintf(out_buf, out_len, "digraph AssetDeps {\n");
        if (written < 0 || static_cast<uint32_t>(written) >= out_len)
        {
            return 0;
        }

        struct DotCtx
        {
            const AssetRegistry* self;
            char*                buf;
            uint32_t             len;
            uint32_t             pos;
        };

        DotCtx dot{this, out_buf, out_len, static_cast<uint32_t>(written)};
        m_index.ForEach(&dot, [](void* raw, Helpers::Handle<AssetRecord>, const AssetRecord& rec) {
            auto* dc = static_cast<DotCtx*>(raw);
            if (dc->pos >= dc->len)
            {
                return;
            }

            Core::Containers::Array<uuids::uuid> deps;
            dc->self->m_graph.CopyDependents(rec.UUID, deps);
        });

        int tail = std::snprintf(out_buf + dot.pos, out_len - dot.pos, "}\n");
        if (tail < 0)
        {
            return 0;
        }
        return dot.pos + static_cast<uint32_t>(tail);
    }

    Managers::AssetType AssetRegistry::InferTypeFromExtension(const Core::VFS::VFSPath& path)
    {
        Core::VFS::VFSPathComponent ext = path.Extension();
        if (ext.Empty() || !ext.Data)
        {
            return Managers::AssetType::MESH;
        }

        if (ext.Equals(".png") || ext.Equals(".jpg") || ext.Equals(".jpeg") || ext.Equals(".bmp") || ext.Equals(".tga") || ext.Equals(".gif") || ext.Equals(".psd") || ext.Equals(".pic") || ext.Equals(".hdr") || ext.Equals(".exr") || ext.Equals(".ktx") || ext.Equals(".ktx2"))
        {
            return Managers::AssetType::TEXTURE;
        }
        if (ext.Equals(".zematerial"))
        {
            return Managers::AssetType::MATERIAL;
        }
        if (ext.Equals(".zemesh"))
        {
            return Managers::AssetType::MESH;
        }

        return Managers::AssetType::MESH;
    }

    bool AssetRegistry::ExtensionMatches(const Core::VFS::VFSPath& path, const char* ext)
    {
        const char* raw  = path.CStr();
        size_t      rlen = std::strlen(raw);
        size_t      elen = std::strlen(ext);
        if (elen == 0 || rlen < elen)
        {
            return false;
        }
        const char* suffix = raw + rlen - elen;
        for (size_t i = 0; i < elen; ++i)
        {
            if (::tolower(static_cast<unsigned char>(suffix[i])) != ::tolower(static_cast<unsigned char>(ext[i])))
            {
                return false;
            }
        }
        return true;
    }

} // namespace ZEngine::Core::VFS
