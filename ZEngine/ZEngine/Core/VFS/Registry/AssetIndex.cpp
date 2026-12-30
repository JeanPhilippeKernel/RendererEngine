#include <ZEngine/Core/VFS/Meta/AssetMetaFingerprint.h>
#include <ZEngine/Core/VFS/Registry/AssetIndex.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <cstring>

namespace ZEngine::Core::VFS
{
    namespace
    {
        void ApplyMetadata(AssetRecord& record, const Core::VFS::MetaFileData& meta, const std::array<uint8_t, 32>& settings_hash, bool settings_known, AssetState state)
        {
            record.Meta.SourceHash            = meta.SourceHash;
            record.Meta.ImportSettingsHash    = settings_hash;
            record.Meta.HasImportSettingsHash = settings_known;
            Helpers::secure_strcpy(record.Meta.ImporterName, sizeof(record.Meta.ImporterName), meta.ImporterName);
            Helpers::secure_strcpy(record.Meta.ArtifactPath, sizeof(record.Meta.ArtifactPath), meta.ArtifactPath);
            record.State = state;
        }
    } // namespace
    bool MatchesAssetRecordSnapshot(const Helpers::Handle<AssetRecord>* handle, const AssetRecord* record, const AssetRecordSnapshot& expected) noexcept
    {
        if (!handle || !record || handle->Index != expected.Handle.Index || handle->Generation != expected.Handle.Generation)
        {
            return false;
        }
        const auto& previous = expected.Record;
        return record->UUID == previous.UUID && record->Type == previous.Type && record->Path == previous.Path && record->State == previous.State && record->HasLoadedSlot == previous.HasLoadedSlot && record->SlotHandle == previous.SlotHandle && record->Meta.SourceHash == previous.Meta.SourceHash && record->Meta.HasImportSettingsHash == previous.Meta.HasImportSettingsHash && record->Meta.ImportSettingsHash == previous.Meta.ImportSettingsHash &&
               Helpers::secure_memcmp(record->Name, sizeof(record->Name), previous.Name, sizeof(previous.Name), sizeof(record->Name)) == 0 && Helpers::secure_memcmp(record->Meta.ImporterName, sizeof(record->Meta.ImporterName), previous.Meta.ImporterName, sizeof(previous.Meta.ImporterName), sizeof(record->Meta.ImporterName)) == 0 && Helpers::secure_memcmp(record->Meta.ArtifactPath, sizeof(record->Meta.ArtifactPath), previous.Meta.ArtifactPath, sizeof(previous.Meta.ArtifactPath), sizeof(record->Meta.ArtifactPath)) == 0;
    }

    void AssetIndex::Initialize(Core::Memory::ArenaAllocator* arena)
    {
        m_arena = arena;
        m_handles.Initialize(arena, MAX_ASSETS);
        // Every admitted record may belong to the same type. Reserve the full
        // profile, with hash load-factor headroom, before workers can register.
        m_by_uuid.init(arena, MAX_ASSETS * 2);
        m_by_path.init(arena, MAX_ASSETS * 2);
        for (uint8_t i = 0; i < ASSET_TYPE_COUNT; ++i)
        {
            m_by_type[i].init(arena, MAX_ASSETS);
        }
    }

    RegisterResult AssetIndex::Register(const uuids::uuid& uuid, Managers::AssetType type, const Core::VFS::VFSPath& path, const Core::VFS::MetaFileData& meta)
    {
        std::array<uint8_t, 32> settings_hash  = {};
        const bool              settings_known = FingerprintAssetImportSettings(meta, &settings_hash);
        std::unique_lock        lock(m_mutex);

        if (m_by_uuid.contains(uuid))
        {
            return {.Error = RegisterError::DuplicateUUID};
        }

        // Only check path uniqueness when a real path is provided.
        if (path.IsValid() && m_by_path.contains(path.Hash()))
        {
            return {.Error = RegisterError::DuplicatePath};
        }

        const auto type_index = uint8_t(type);
        if (uuid.is_nil() || type_index >= ASSET_TYPE_COUNT || (m_by_uuid.size() + 1) * 4 > m_by_uuid.capacity() * 3 || (path.IsValid() && (m_by_path.size() + 1) * 4 > m_by_path.capacity() * 3) || m_by_type[type_index].size() == m_by_type[type_index].capacity())
        {
            return {.Error = RegisterError::SlotExhausted};
        }
        Helpers::Handle<AssetRecord> handle = m_handles.Create();
        if (!handle.Valid())
        {
            return {.Error = RegisterError::SlotExhausted};
        }

        AssetRecord& rec               = m_handles[handle];
        rec.UUID                       = uuid;
        rec.Type                       = type;
        rec.Path                       = path;
        rec.Meta.SourceHash            = meta.SourceHash;
        rec.Meta.ImportSettingsHash    = settings_hash;
        rec.Meta.HasImportSettingsHash = settings_known;
        Helpers::secure_strcpy(rec.Meta.ImporterName, sizeof(rec.Meta.ImporterName), meta.ImporterName);
        Helpers::secure_strcpy(rec.Meta.ArtifactPath, sizeof(rec.Meta.ArtifactPath), meta.ArtifactPath);
        rec.SlotHandle                 = 0;
        rec.HasLoadedSlot              = false;
        rec.State                      = AssetState::Registered;

        // Populate Name from path filename component
        Core::VFS::VFSPathComponent fn = path.Filename();
        if (!fn.Empty() && fn.Data != nullptr)
        {
            size_t n = fn.Length < MAX_ASSET_NAME_LEN - 1 ? fn.Length : MAX_ASSET_NAME_LEN - 1;
            Helpers::secure_memcpy(rec.Name, MAX_ASSET_NAME_LEN, fn.Data, n);
            rec.Name[n] = '\0';
        }

        m_by_uuid.insert(uuid, handle);
        if (path.IsValid())
        {
            m_by_path.insert(path.Hash(), handle);
        }

        uint8_t type_idx = static_cast<uint8_t>(type);
        if (type_idx < ASSET_TYPE_COUNT)
        {
            m_by_type[type_idx].push(handle);
        }

        return {handle, RegisterError::None};
    }

    bool AssetIndex::Update(Helpers::Handle<AssetRecord> handle, const Core::VFS::MetaFileData& new_meta, AssetState new_state)
    {
        std::array<uint8_t, 32> settings_hash  = {};
        const bool              settings_known = FingerprintAssetImportSettings(new_meta, &settings_hash);
        std::unique_lock        lock(m_mutex);
        AssetRecord*            rec = m_handles.Access(handle);
        if (!rec)
        {
            return false;
        }
        ApplyMetadata(*rec, new_meta, settings_hash, settings_known, new_state);
        return true;
    }

    bool AssetIndex::TryFinishImport(const AssetRecordSnapshot& expected, const Core::VFS::MetaFileData& meta, Managers::AssetHandle* slot)
    {
        std::array<uint8_t, 32> settings_hash = {};
        if (!slot || meta.AssetUUID != expected.Record.UUID || !FingerprintAssetImportSettings(meta, &settings_hash))
        {
            return false;
        }
        std::unique_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(expected.Record.UUID);
        auto*            record = handle ? m_handles.Access(*handle) : nullptr;
        if (!MatchesAssetRecordSnapshot(handle, record, expected))
        {
            return false;
        }
        ApplyMetadata(*record, meta, settings_hash, true, AssetState::Loaded);
        *slot = record->SlotHandle;
        return true;
    }

    bool AssetIndex::TryReadRecord(const uuids::uuid& uuid, AssetRecordSnapshot* out) const
    {
        if (!out)
        {
            return false;
        }
        std::shared_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(uuid);
        const auto*      record = handle ? const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles).Access(*handle) : nullptr;
        if (!record)
        {
            return false;
        }
        *out = {.Handle = *handle, .Record = *record};
        return true;
    }

    bool AssetIndex::TryCopySnapshots(std::span<AssetRecordSnapshot> destination, uint32_t* count) const
    {
        if (!count || !m_arena)
        {
            return false;
        }
        std::shared_lock lock(m_mutex);
        auto&            handles = const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles);
        if (handles.Size() > destination.size())
        {
            return false;
        }
        uint32_t copied = 0;
        for (uint32_t index = 0; index < handles.Head(); ++index)
        {
            const auto  handle = handles.ToHandle(index);
            const auto* record = handle.Valid() ? handles.Access(handle) : nullptr;
            if (record)
            {
                destination[copied++] = {handle, *record};
            }
        }
        *count = copied;
        return true;
    }

    bool AssetIndex::TryReadRecordByPath(const Core::VFS::VFSPath& path, AssetRecordSnapshot* out) const
    {
        if (!out || !path.IsValid())
        {
            return false;
        }
        std::shared_lock lock(m_mutex);
        const auto*      handle = m_by_path.find(path.Hash());
        const auto*      record = handle ? const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles).Access(*handle) : nullptr;
        if (!record)
        {
            return false;
        }
        *out = {.Handle = *handle, .Record = *record};
        return true;
    }

    bool AssetIndex::SetLoadedHandle(Helpers::Handle<AssetRecord> handle, Managers::AssetHandle slot)
    {
        std::unique_lock lock(m_mutex);
        auto*            record = m_handles.Access(handle);
        if (!record)
        {
            return false;
        }
        record->SlotHandle    = slot;
        record->HasLoadedSlot = true;
        record->State         = AssetState::Loaded;
        return true;
    }

    bool AssetIndex::TryReadSlot(const uuids::uuid& uuid, Managers::AssetType type, Managers::AssetHandle* out) const
    {
        if (!out)
        {
            return false;
        }
        std::shared_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(uuid);
        const auto*      record = handle ? const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles).Access(*handle) : nullptr;
        if (!record || record->Type != type || !record->HasLoadedSlot)
        {
            return false;
        }
        *out = record->SlotHandle;
        return true;
    }

    bool AssetIndex::TryBindLoadedAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot)
    {
        return TryBindAsset(expected, slot, AssetState::Loaded);
    }

    bool AssetIndex::TryBindStaleAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot)
    {
        return expected.Record.State == AssetState::Stale && TryBindAsset(expected, slot, AssetState::Stale);
    }

    bool AssetIndex::TryBindAsset(const AssetRecordSnapshot& expected, Managers::AssetHandle slot, AssetState state)
    {
        std::unique_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(expected.Record.UUID);
        auto*            record = handle ? m_handles.Access(*handle) : nullptr;
        if (!MatchesAssetRecordSnapshot(handle, record, expected) || (slot >> 28) != uint32_t(record->Type) || (record->HasLoadedSlot && record->SlotHandle != slot))
        {
            return false;
        }
        record->SlotHandle    = slot;
        record->HasLoadedSlot = true;
        record->State         = state;
        return true;
    }

    bool AssetIndex::TryBindLoadedMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy)
    {
        return TryBindMesh(expected, hierarchy, mesh_slot, hierarchy_slot, retained_hierarchy, AssetState::Loaded);
    }

    bool AssetIndex::TryBindStaleMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy)
    {
        return expected.Record.State == AssetState::Stale && TryBindMesh(expected, hierarchy, mesh_slot, hierarchy_slot, retained_hierarchy, AssetState::Stale);
    }

    bool AssetIndex::TryBindMesh(const AssetRecordSnapshot& expected, const uuids::uuid& hierarchy, Managers::AssetHandle mesh_slot, Managers::AssetHandle hierarchy_slot, const AssetRecordSnapshot* retained_hierarchy, AssetState state)
    {
        std::unique_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(expected.Record.UUID);
        auto*            mesh   = handle ? m_handles.Access(*handle) : nullptr;
        if (!MatchesAssetRecordSnapshot(handle, mesh, expected) || mesh->Type != Managers::AssetType::MESH)
        {
            return false;
        }
        const bool valid_slot_types = (mesh_slot >> 28) == uint32_t(Managers::AssetType::MESH) && (hierarchy_slot >> 28) == uint32_t(Managers::AssetType::MESH_HIERARCHY);
        if (!valid_slot_types || (mesh->HasLoadedSlot && mesh->SlotHandle != mesh_slot) || hierarchy.is_nil() || hierarchy == mesh->UUID)
        {
            return false;
        }
        const auto* existing_handle = m_by_uuid.find(hierarchy);
        auto*       existing        = existing_handle ? m_handles.Access(*existing_handle) : nullptr;
        if (existing || retained_hierarchy)
        {
            if (!retained_hierarchy || !MatchesAssetRecordSnapshot(existing_handle, existing, *retained_hierarchy))
            {
                return false;
            }
            if (existing->UUID != hierarchy || existing->Type != Managers::AssetType::MESH_HIERARCHY || !existing->HasLoadedSlot || existing->SlotHandle != hierarchy_slot)
            {
                return false;
            }
            // Both snapshots have been checked under the same lock. No partial
            // publication if deletion/re-registration raced the decode.
            existing->State     = state;
            mesh->SlotHandle    = mesh_slot;
            mesh->HasLoadedSlot = true;
            mesh->State         = state;
            return true;
        }
        auto& by_type = m_by_type[uint8_t(Managers::AssetType::MESH_HIERARCHY)];
        // No growth here: the fixed index/handle storage was reserved at initialization.
        // In particular, do not assert or allocate from a shared arena under asset load.
        if ((m_by_uuid.size() + 1) * 4 > m_by_uuid.capacity() * 3 || by_type.size() == by_type.capacity())
        {
            return false;
        }
        const auto hierarchy_handle = m_handles.Create();
        if (!hierarchy_handle.Valid())
        {
            return false;
        }
        auto& record         = m_handles[hierarchy_handle];
        record               = {};
        record.UUID          = hierarchy;
        record.Type          = Managers::AssetType::MESH_HIERARCHY;
        record.SlotHandle    = hierarchy_slot;
        record.HasLoadedSlot = true;
        record.State         = state;
        m_by_uuid.insert(hierarchy, hierarchy_handle);
        by_type.push(hierarchy_handle);
        mesh->SlotHandle    = mesh_slot;
        mesh->HasLoadedSlot = true;
        mesh->State         = state;
        return true;
    }

    bool AssetIndex::SetState(Helpers::Handle<AssetRecord> handle, AssetState new_state)
    {
        std::unique_lock lock(m_mutex);
        AssetRecord*     rec = m_handles.Access(handle);
        if (!rec)
        {
            return false;
        }
        rec->State = new_state;
        return true;
    }

    bool AssetIndex::TrySetStateIfUnchanged(const AssetRecordSnapshot& expected, AssetState new_state)
    {
        std::unique_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(expected.Record.UUID);
        auto*            record = handle ? m_handles.Access(*handle) : nullptr;
        if (!MatchesAssetRecordSnapshot(handle, record, expected))
        {
            return false;
        }
        record->State = new_state;
        return true;
    }

    bool AssetIndex::Remove(Helpers::Handle<AssetRecord> handle)
    {
        std::unique_lock lock(m_mutex);
        AssetRecord*     rec = m_handles.Access(handle);
        if (!rec)
        {
            return false;
        }

        m_by_uuid.remove(rec->UUID);
        if (rec->Path.IsValid())
        {
            m_by_path.remove(rec->Path.Hash());
        }

        uint8_t type_idx = static_cast<uint8_t>(rec->Type);
        if (type_idx < ASSET_TYPE_COUNT)
        {
            auto& bucket = m_by_type[type_idx];
            for (size_t i = 0; i < bucket.size(); ++i)
            {
                if (bucket[i].Index == handle.Index && bucket[i].Generation == handle.Generation)
                {
                    bucket[i] = bucket[bucket.size() - 1];
                    bucket.pop();
                    break;
                }
            }
        }

        m_handles.Remove(handle);
        return true;
    }

    bool AssetIndex::Rename(Helpers::Handle<AssetRecord> handle, const Core::VFS::VFSPath& new_path)
    {
        std::unique_lock lock(m_mutex);
        return RenameLocked(handle, new_path);
    }

    bool AssetIndex::TryRenameStaleIfUnchanged(const AssetRecordSnapshot& expected, const Core::VFS::VFSPath& new_path)
    {
        std::unique_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(expected.Record.UUID);
        auto*            record = handle ? m_handles.Access(*handle) : nullptr;
        if (!MatchesAssetRecordSnapshot(handle, record, expected) || !RenameLocked(*handle, new_path))
        {
            return false;
        }
        record->State = AssetState::Stale;
        return true;
    }

    bool AssetIndex::TryMarkStaleIfUnchanged(const AssetRecordSnapshot& expected)
    {
        std::unique_lock lock(m_mutex);
        const auto*      handle = m_by_uuid.find(expected.Record.UUID);
        auto*            record = handle ? m_handles.Access(*handle) : nullptr;
        if (!MatchesAssetRecordSnapshot(handle, record, expected))
        {
            return false;
        }
        record->State = AssetState::Stale;
        return true;
    }

    bool AssetIndex::RenameLocked(Helpers::Handle<AssetRecord> handle, const Core::VFS::VFSPath& new_path)
    {
        AssetRecord* rec = m_handles.Access(handle);
        if (!rec || !new_path.IsValid() || new_path.IsRoot() || !rec->Path.IsValid())
        {
            return false;
        }

        if (rec->Path == new_path)
        {
            return true;
        }
        // The path index is keyed by hash. A collision must fail closed as
        // well as an occupied destination; overwriting it would orphan an asset.
        if (m_by_path.contains(new_path.Hash()))
        {
            return false;
        }

        m_by_path.remove(rec->Path.Hash());
        rec->Path = new_path;
        m_by_path.insert(new_path.Hash(), handle);

        Core::VFS::VFSPathComponent fn = new_path.Filename();
        if (!fn.Empty() && fn.Data != nullptr)
        {
            size_t n = fn.Length < MAX_ASSET_NAME_LEN - 1 ? fn.Length : MAX_ASSET_NAME_LEN - 1;
            Helpers::secure_memcpy(rec->Name, MAX_ASSET_NAME_LEN, fn.Data, n);
            rec->Name[n] = '\0';
        }

        return true;
    }

    AssetRecord* AssetIndex::Access(Helpers::Handle<AssetRecord> handle)
    {
        std::shared_lock lock(m_mutex);
        return m_handles.Access(handle);
    }

    const AssetRecord* AssetIndex::Access(Helpers::Handle<AssetRecord> handle) const
    {
        std::shared_lock lock(m_mutex);
        // HandleManager::Access is not const — safe to cast since we hold a shared lock
        // and the access is read-only.
        return const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles).Access(handle);
    }

    Helpers::Handle<AssetRecord> AssetIndex::FindByUUID(const uuids::uuid& uuid) const
    {
        std::shared_lock                    lock(m_mutex);
        const Helpers::Handle<AssetRecord>* h = m_by_uuid.find(uuid);
        return h ? *h : Helpers::Handle<AssetRecord>{};
    }

    Helpers::Handle<AssetRecord> AssetIndex::FindByPath(const Core::VFS::VFSPath& path) const
    {
        std::shared_lock                    lock(m_mutex);
        const Helpers::Handle<AssetRecord>* h = m_by_path.find(path.Hash());
        return h ? *h : Helpers::Handle<AssetRecord>{};
    }

    std::span<const Helpers::Handle<AssetRecord>> AssetIndex::FindByType(Managers::AssetType type) const
    {
        uint8_t idx = static_cast<uint8_t>(type);
        if (idx >= ASSET_TYPE_COUNT)
        {
            return {};
        }
        std::shared_lock lock(m_mutex);
        const auto&      bucket = m_by_type[idx];
        return std::span<const Helpers::Handle<AssetRecord>>(bucket.data(), bucket.size());
    }

    uint32_t AssetIndex::FindByNameSubstring(const char* substr, Core::Containers::Array<Helpers::Handle<AssetRecord>>& out) const
    {
        if (!substr || substr[0] == '\0')
        {
            return 0;
        }

        uint32_t         count = 0;
        auto&            hm    = const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles);
        std::shared_lock lock(m_mutex);

        uint32_t         head = hm.Head();
        for (uint32_t i = 0; i < head; ++i)
        {
            Helpers::Handle<AssetRecord> h = hm.ToHandle(i);
            if (!h.Valid())
            {
                continue;
            }
            const AssetRecord* rec = hm.Access(h);
            if (!rec)
            {
                continue;
            }
            if (std::strstr(rec->Name, substr) != nullptr)
            {
                out.push(h);
                ++count;
            }
        }
        return count;
    }

    bool AssetIndex::IsLive(Helpers::Handle<AssetRecord> handle) const
    {
        std::shared_lock lock(m_mutex);
        return m_handles.IsLive(handle);
    }

    void AssetIndex::ForEach(void* ctx, void (*visitor)(void*, Helpers::Handle<AssetRecord>, const AssetRecord&)) const
    {
        auto&            hm = const_cast<Helpers::HandleManager<AssetRecord>&>(m_handles);
        std::shared_lock lock(m_mutex);
        uint32_t         head = hm.Head();
        for (uint32_t i = 0; i < head; ++i)
        {
            Helpers::Handle<AssetRecord> h = hm.ToHandle(i);
            if (!h.Valid())
            {
                continue;
            }
            const AssetRecord* rec = hm.Access(h);
            if (rec)
            {
                visitor(ctx, h, *rec);
            }
        }
    }

    uint32_t AssetIndex::Count() const
    {
        return static_cast<uint32_t>(m_handles.Size());
    }

    uint32_t AssetIndex::Capacity() const
    {
        return MAX_ASSETS;
    }

} // namespace ZEngine::Core::VFS
