#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Importers/ImportCoordinator.h>
#include <ZEngine/Importers/ImportQueue.h>
#include <ZEngine/Importers/RecoveryImportBatch.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <future>
#include <mutex>
#include <random>
#include <thread>

using namespace ZEngine;
using namespace ZEngine::Core::VFS;
using namespace ZEngine::Core::Memory;
using ZEngine::Importers::ImportJob;
using ZEngine::Importers::ImportPriority;
using ZEngine::Importers::ImportQueue;

namespace ZEngine::Importers
{
    struct RecoveryImportBatchTestAccess
    {
        struct Reply
        {
            uuids::uuid UUID    = {};
            bool        Invoke  = false;
            bool        Success = false;
        };
        static bool SubmitInline(RecoveryImportBatch& batch, uint32_t index, const uuids::uuid& expected, Reply& reply)
        {
            return batch.SubmitUsing(index, expected, &reply, [](void* context, void* callback_context, void (*callback)(void*, bool)) {
                const auto& result = *static_cast<Reply*>(context);
                if (result.Invoke)
                {
                    callback(callback_context, result.Success);
                }
                return result.UUID;
            });
        }
    };

    struct ImportCoordinatorTestAccess
    {
        static bool Pop(ImportCoordinator& coordinator, ImportJob& job)
        {
            return coordinator.m_queue.TryPop(job);
        }
        static void Requeue(ImportCoordinator& coordinator, const ImportJob& job)
        {
            coordinator.Requeue(job);
        }
        static bool RunQueued(ImportCoordinator& coordinator, IAssetImporter& importer)
        {
            ImportJob job  = {};
            uint32_t  slot = 0;
            if (!coordinator.m_queue.TryPop(job) || !coordinator.TryAcquireTask(slot))
            {
                return false;
            }
            auto& task    = coordinator.m_tasks[slot];
            task.Owner    = &coordinator;
            task.Job      = job;
            task.Importer = &importer;
            task.Slot     = slot;
            ImportCoordinator::RunImportTask(&task);
            return true;
        }
    };
} // namespace ZEngine::Importers

namespace
{
    uuids::uuid MakeUUID()
    {
        std::random_device           rd;
        std::mt19937                 gen(rd());
        uuids::uuid_random_generator ugen{gen};
        return ugen();
    }

    Core::VFS::VFSPath P(const char* s)
    {
        return Core::VFS::VFSPath::Parse(s).Value();
    }

    void Reg(AssetRegistry& r, uuids::uuid id, Managers::AssetType t, const char* path)
    {
        Core::VFS::MetaFileData meta{};
        meta.AssetUUID = id;
        r.Register(id, t, P(path), meta);
    }
} // namespace

class AssetRegistryTest : public ::testing::Test
{
protected:
    MemoryManager m_manager;
    AssetRegistry m_registry;

    void          SetUp() override
    {
        m_manager.Initialize(ZMega(64), {});
        m_registry.Initialize(&m_manager.MainArena);
    }

    void TearDown() override
    {
        m_manager.Shutdown();
    }
};

// Test 1 — UUID lookup returns correct record
TEST_F(AssetRegistryTest, UUIDLookupReturnsCorrectRecord)
{
    uuids::uuid uuid = MakeUUID();
    Reg(m_registry, uuid, Managers::AssetType::MESH, "/project/mesh.glb");

    const AssetRecord* rec = m_registry.FindByUUID(uuid);
    ASSERT_NE(rec, nullptr);
    EXPECT_EQ(rec->UUID, uuid);
    EXPECT_EQ(rec->Type, Managers::AssetType::MESH);
    EXPECT_STREQ(rec->Path.CStr(), "/project/mesh.glb");
}

TEST_F(AssetRegistryTest, SourceIndependenceAuditDeniesRegistryReadsAndImports)
{
    const auto id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::MESH, "/project/mesh.glb");
    AssetRecordSnapshot snapshot = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &snapshot));
    m_registry.EnableLookupDenialAudit();
    EXPECT_EQ(m_registry.FindByUUID(id), nullptr);
    EXPECT_EQ(m_registry.FindByPath(P("/project/mesh.glb")), nullptr);
    EXPECT_FALSE(m_registry.TryReadRecord(id, &snapshot));
    EXPECT_EQ(snapshot.Record.UUID, id); // denied reads preserve the caller's output
    EXPECT_EQ(m_registry.DeniedLookupCount(), 3u);

    ZEngine::Importers::ImportCoordinator imports = {};
    imports.EnableImportDenialAudit();
    EXPECT_TRUE(imports.Enqueue(P("/project/mesh.glb")).is_nil());
    EXPECT_EQ(imports.DeniedImportCount(), 1u);
}

TEST_F(AssetRegistryTest, ConflictingWatcherRenamePreservesBothAssetsAndRequiresRecovery)
{
    const auto first       = MakeUUID();
    const auto second      = MakeUUID();
    const auto first_path  = P("/first.png");
    const auto second_path = P("/second.png");
    Reg(m_registry, first, Managers::AssetType::TEXTURE, first_path.CStr());
    Reg(m_registry, second, Managers::AssetType::TEXTURE, second_path.CStr());
    m_registry.OnAssetRenamed(first_path, first_path);
    EXPECT_FALSE(m_registry.WatchRecoveryRequired());
    m_registry.OnAssetRenamed(first_path, second_path);
    AssetRecordSnapshot first_record  = {};
    AssetRecordSnapshot second_record = {};
    ASSERT_TRUE(m_registry.TryReadRecordByPath(first_path, &first_record));
    ASSERT_TRUE(m_registry.TryReadRecordByPath(second_path, &second_record));
    EXPECT_EQ(first_record.Record.UUID, first);
    EXPECT_EQ(second_record.Record.UUID, second);
    EXPECT_EQ(m_registry.RecordCount(), 2u);
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
}

TEST_F(AssetRegistryTest, RecoveryRenameRequiresTheCurrentRecordAndAnUnoccupiedPath)
{
    const auto   first         = MakeUUID();
    const auto   second        = MakeUUID();
    const auto   old_path      = P("/first.png");
    const auto   occupied_path = P("/second.png");
    const auto   new_path      = P("/renamed.png");
    MetaFileData meta          = {};
    meta.AssetUUID             = first;
    meta.SourceHash            = 42;
    ASSERT_EQ(Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "old"), Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(m_registry.RegisterLoaded(first, Managers::AssetType::TEXTURE, old_path, meta, 0x10000007u).IsOk());
    Reg(m_registry, second, Managers::AssetType::TEXTURE, occupied_path.CStr());
    AssetRecordSnapshot before = {};
    ASSERT_TRUE(m_registry.TryReadRecord(first, &before));
    ASSERT_EQ(Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "new"), Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(m_registry.UpdateMeta(first, meta, AssetState::Loaded));
    AssetRecordSnapshot current = {};
    ASSERT_TRUE(m_registry.TryReadRecord(first, &current));
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    EXPECT_FALSE(recovery.TryRename(current, occupied_path));
    EXPECT_FALSE(recovery.TryRename(current, {}));
    EXPECT_FALSE(recovery.TryRename(current, VFSPath::Root()));
    EXPECT_FALSE(recovery.TryRename(before, new_path));
    ASSERT_TRUE(recovery.TryRename(current, new_path));
    AssetRecordSnapshot moved = {};
    ASSERT_TRUE(m_registry.TryReadRecordByPath(new_path, &moved));
    EXPECT_EQ(moved.Handle, current.Handle);
    EXPECT_EQ(moved.Record.UUID, first);
    EXPECT_EQ(moved.Record.SlotHandle, current.Record.SlotHandle);
    EXPECT_EQ(moved.Record.State, AssetState::Stale);
    EXPECT_STREQ(moved.Record.Name, "renamed.png");
    EXPECT_FALSE(m_registry.TryReadRecordByPath(old_path, &before));
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
    EXPECT_FALSE(recovery.TryRename(current, old_path));
}

TEST_F(AssetRegistryTest, ImportSettingsChangesInvalidateRetainedRecordSnapshots)
{
    const auto   id    = MakeUUID();
    const auto   path  = P("/texture.png");
    MetaFileData meta  = {};
    meta.AssetUUID     = id;
    meta.SourceHash    = 42;
    meta.SettingsCount = 1;
    ASSERT_EQ(Helpers::secure_strcpy(meta.Settings[0].Key, sizeof(meta.Settings[0].Key), "quality"), Helpers::MEMORY_OP_SUCCESS);
    ASSERT_EQ(Helpers::secure_strcpy(meta.Settings[0].Value, sizeof(meta.Settings[0].Value), "high"), Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(m_registry.RegisterLoaded(id, Managers::AssetType::TEXTURE, path, meta, 0x10000007u).IsOk());
    AssetRecordSnapshot before = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &before));
    ASSERT_TRUE(before.Record.Meta.HasImportSettingsHash);

    ASSERT_EQ(Helpers::secure_strcpy(meta.Settings[0].Value, sizeof(meta.Settings[0].Value), "low"), Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(m_registry.UpdateMeta(id, meta, AssetState::Loaded));
    AssetRecordSnapshot current = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &current));
    EXPECT_NE(before.Record.Meta.ImportSettingsHash, current.Record.Meta.ImportSettingsHash);
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    EXPECT_FALSE(recovery.TryRename(before, P("/moved.png")));
    EXPECT_TRUE(recovery.TryRename(current, P("/moved.png")));
    recovery.Reset();

    meta.SettingsCount = META_MAX_SETTINGS + 1;
    ASSERT_TRUE(m_registry.UpdateMeta(id, meta, AssetState::Loaded));
    ASSERT_TRUE(m_registry.TryReadRecord(id, &current));
    EXPECT_FALSE(current.Record.Meta.HasImportSettingsHash);
}

TEST_F(AssetRegistryTest, RecoveryLeaseExcludesMutationsAndInvalidatesOnAnotherLoss)
{
    const auto id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::TEXTURE, "/texture.png");
    AssetRecordSnapshot original = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &original));

    AssetRegistry::Recovery recovery = {};
    EXPECT_FALSE(m_registry.TryBeginRecovery(0, &recovery));
    m_registry.MarkWatchRecoveryRequired();
    const uint64_t generation = m_registry.WatchRecoveryGeneration();
    EXPECT_FALSE(m_registry.TryBeginRecovery(generation + 1, &recovery));
    ASSERT_TRUE(m_registry.TryBeginRecovery(generation, &recovery));
    AssetRegistry::Recovery second = {};
    EXPECT_FALSE(m_registry.TryBeginRecovery(generation, &second));
    EXPECT_TRUE(recovery.IsCurrent());

    // A legacy mutation cannot silently disappear while recovery owns the
    // registry: rejection records a new loss and invalidates the lease.
    auto competing = std::async(std::launch::async, [this, id] { return m_registry.SetState(id, AssetState::Loaded); });
    EXPECT_FALSE(competing.get());
    EXPECT_FALSE(recovery.IsCurrent());
    EXPECT_FALSE(recovery.TryRename(original, P("/moved.png")));
    AssetRecordSnapshot after = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &after));
    EXPECT_EQ(after.Record.Path, original.Record.Path);
    EXPECT_EQ(after.Record.State, original.Record.State);

    recovery.Reset();
    EXPECT_FALSE(m_registry.TryBeginRecovery(generation, &recovery));
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    ASSERT_TRUE(recovery.TryRename(original, P("/moved.png")));
    m_registry.MarkWatchRecoveryRequired();
    EXPECT_FALSE(recovery.IsCurrent());
    EXPECT_FALSE(recovery.TryRename(original, P("/moved.png")));
    ASSERT_TRUE(m_registry.TryReadRecord(id, &after));
    EXPECT_EQ(after.Record.Path, P("/moved.png"));
    EXPECT_EQ(after.Record.State, AssetState::Stale);
    recovery.Reset();
    EXPECT_TRUE(m_registry.SetState(id, AssetState::Loaded));
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
}

TEST_F(AssetRegistryTest, RecoveryStalePublicationNotifiesConsumersAndRejectsReentrantMutation)
{
    const auto   id   = MakeUUID();
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    ASSERT_TRUE(m_registry.RegisterLoaded(id, Managers::AssetType::TEXTURE, P("/texture.png"), meta, 0x10000007u).IsOk());
    AssetRecordSnapshot loaded = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &loaded));
    struct Observer
    {
        AssetRegistry* Registry        = nullptr;
        uint32_t       Reloads         = 0;
        uint32_t       Primary         = 0;
        uint32_t       Listeners       = 0;
        bool           Reenter         = false;
        bool           ReentryAccepted = false;
    } observer = {.Registry = &m_registry};
    m_registry.SetHotReloadCallback(&observer, [](void* context, std::span<const uuids::uuid> changed) {
        auto& value = *static_cast<Observer*>(context);
        EXPECT_EQ(changed.size(), 1u);
        ++value.Reloads;
    });
    m_registry.SetOnStaleCallback(&observer, [](void* context, const uuids::uuid& uuid) {
        auto&               value   = *static_cast<Observer*>(context);
        AssetRecordSnapshot current = {};
        EXPECT_TRUE(value.Registry->TryReadRecord(uuid, &current));
        EXPECT_EQ(current.Record.State, AssetState::Stale);
        ++value.Primary;
        if (value.Reenter)
        {
            value.ReentryAccepted = value.Registry->SetState(uuid, AssetState::Loaded);
        }
    });
    ASSERT_TRUE(m_registry.AddOnStaleListener(&observer, [](void* context, const uuids::uuid&) { ++static_cast<Observer*>(context)->Listeners; }));
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    EXPECT_FALSE(recovery.TryPublishStale(loaded));
    ASSERT_TRUE(recovery.TryMarkStale(loaded));
    EXPECT_EQ(observer.Reloads, 0u);
    AssetRecordSnapshot stale = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &stale));
    EXPECT_EQ(stale.Record.SlotHandle, loaded.Record.SlotHandle);
    ASSERT_TRUE(recovery.TryPublishStale(stale));
    EXPECT_EQ(observer.Reloads, 1u);
    EXPECT_EQ(observer.Primary, 1u);
    EXPECT_EQ(observer.Listeners, 1u);

    observer.Reenter = true;
    EXPECT_FALSE(recovery.TryPublishStale(stale));
    EXPECT_FALSE(observer.ReentryAccepted);
    EXPECT_FALSE(recovery.IsCurrent());
    EXPECT_EQ(observer.Reloads, 2u);
    EXPECT_EQ(observer.Primary, 2u);
    EXPECT_EQ(observer.Listeners, 1u);
    recovery.Reset();
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
}

TEST_F(AssetRegistryTest, RecoveryCascadeIsBoundedAndHandlesSharedDependenciesAndCycles)
{
    const auto root      = MakeUUID();
    const auto left      = MakeUUID();
    const auto right     = MakeUUID();
    const auto dependent = MakeUUID();
    Reg(m_registry, root, Managers::AssetType::TEXTURE, "/root.png");
    Reg(m_registry, left, Managers::AssetType::MATERIAL, "/left.zematerial");
    Reg(m_registry, right, Managers::AssetType::MATERIAL, "/right.zematerial");
    Reg(m_registry, dependent, Managers::AssetType::MESH, "/mesh.zemesh");
    ASSERT_TRUE(m_registry.AddDependency(left, root));
    ASSERT_TRUE(m_registry.AddDependency(right, root));
    ASSERT_TRUE(m_registry.AddDependency(dependent, left));
    ASSERT_TRUE(m_registry.AddDependency(dependent, right));
    ASSERT_TRUE(m_registry.AddDependency(root, dependent));
    AssetRecordSnapshot snapshot = {};
    ASSERT_TRUE(m_registry.TryReadRecord(root, &snapshot));
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));

    std::array<uuids::uuid, 4> output  = {};
    std::array<uuids::uuid, 8> visited = {};
    uint32_t                   count   = 42;
    EXPECT_FALSE(recovery.TryCollectCascade(snapshot, {output.data(), 3}, visited, &count));
    EXPECT_EQ(count, 42u);
    ASSERT_TRUE(recovery.TryCollectCascade(snapshot, output, visited, &count));
    ASSERT_EQ(count, 4u);
    EXPECT_EQ(output[0], root);
    for (const auto id : {root, left, right, dependent})
    {
        EXPECT_EQ(std::count(output.begin(), output.end(), id), 1);
    }
    EXPECT_FALSE(recovery.TryCollectCascade(snapshot, output, {output.data(), output.size()}, &count));
    EXPECT_EQ(count, 4u);
    m_registry.MarkWatchRecoveryRequired();
    EXPECT_FALSE(recovery.TryCollectCascade(snapshot, output, visited, &count));
    EXPECT_EQ(count, 4u);
}

TEST_F(AssetRegistryTest, RecoveryRemovalRequiresNotificationAndPreservesDependentRecords)
{
    const auto root      = MakeUUID();
    const auto dependent = MakeUUID();
    Reg(m_registry, root, Managers::AssetType::TEXTURE, "/removed.png");
    Reg(m_registry, dependent, Managers::AssetType::MATERIAL, "/dependent.zematerial");
    ASSERT_TRUE(m_registry.AddDependency(dependent, root));
    AssetRecordSnapshot removed  = {};
    AssetRecordSnapshot retained = {};
    ASSERT_TRUE(m_registry.TryReadRecord(root, &removed));
    ASSERT_TRUE(m_registry.TryReadRecord(dependent, &retained));
    struct Observer
    {
        AssetRegistry* Registry = nullptr;
        uint32_t       Calls    = 0;
    } observer = {.Registry = &m_registry};
    m_registry.SetOnRemovedCallback(&observer, [](void* context, const uuids::uuid& id, Managers::AssetType type) {
        auto&               value   = *static_cast<Observer*>(context);
        AssetRecordSnapshot current = {};
        EXPECT_TRUE(value.Registry->TryReadRecord(id, &current));
        EXPECT_EQ(type, Managers::AssetType::TEXTURE);
        ++value.Calls;
    });
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    EXPECT_FALSE(recovery.TryRemove(removed));
    ASSERT_TRUE(recovery.TryPublishRemoved(removed));
    EXPECT_EQ(observer.Calls, 1u);
    EXPECT_FALSE(recovery.TryRemove(retained));
    m_registry.MarkWatchRecoveryRequired();
    EXPECT_FALSE(recovery.TryRemove(removed));
    AssetRecordSnapshot current = {};
    EXPECT_TRUE(m_registry.TryReadRecord(root, &current));
    recovery.Reset();
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    ASSERT_TRUE(recovery.TryPublishRemoved(removed));
    EXPECT_EQ(observer.Calls, 2u);
    ASSERT_TRUE(recovery.TryRemove(removed));
    EXPECT_FALSE(m_registry.TryReadRecord(root, &current));
    EXPECT_TRUE(m_registry.TryReadRecord(dependent, &current));
    EXPECT_EQ(m_registry.EdgeCount(), 0u);
    EXPECT_FALSE(recovery.TryRemove(removed));
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
}

TEST_F(AssetRegistryTest, RecoveryBatchAppliesChangesAndRefreshesSharedDependentsOnce)
{
    const auto texture = MakeUUID(), material = MakeUUID(), mesh = MakeUUID(), untouched = MakeUUID();
    Reg(m_registry, texture, Managers::AssetType::TEXTURE, "/removed.png");
    Reg(m_registry, material, Managers::AssetType::MATERIAL, "/old.zematerial");
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.glb");
    Reg(m_registry, untouched, Managers::AssetType::TEXTURE, "/other.png");
    ASSERT_TRUE(m_registry.AddDependency(material, texture));
    ASSERT_TRUE(m_registry.AddDependency(mesh, material));
    ASSERT_TRUE(m_registry.AddDependency(mesh, texture));
    const std::array                   ids     = {texture, material, mesh, untouched};
    std::array<AssetRecordSnapshot, 4> records = {}, current = {};
    for (size_t i = 0; i < ids.size(); ++i)
    {
        ASSERT_TRUE(m_registry.TryReadRecord(ids[i], &records[i]));
    }
    struct Observer
    {
        uint32_t Stale   = 0;
        uint32_t Removed = 0;
    } observer = {};
    m_registry.SetOnStaleCallback(&observer, [](void* context, const uuids::uuid&) { ++static_cast<Observer*>(context)->Stale; });
    m_registry.SetOnRemovedCallback(&observer, [](void* context, const uuids::uuid&, Managers::AssetType) { ++static_cast<Observer*>(context)->Removed; });
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    using Recovery           = AssetRegistry::Recovery;
    const std::array changes = {
        Recovery::Change{.RecordIndex = 0, .Kind = Recovery::ChangeKind::Remove},
        Recovery::Change{.RecordIndex = 1, .Kind = Recovery::ChangeKind::Rename, .NewPath = P("/new.zematerial")},
        Recovery::Change{.RecordIndex = 2, .Kind = Recovery::ChangeKind::Refresh},
    };
    std::array<uint32_t, 4>    order     = {};
    std::array<uint8_t, 4>     flags     = {};
    std::array<uuids::uuid, 4> cascade   = {};
    std::array<uuids::uuid, 8> visited   = {};
    Recovery::BatchWorkspace   workspace = {.Current = current, .UUIDOrder = order, .Flags = flags, .Cascade = cascade, .Visited = visited};
    ASSERT_TRUE(recovery.TryApplyBatch(records, changes, workspace));
    EXPECT_EQ(flags[0], Recovery::Affected | Recovery::Removed);
    EXPECT_EQ(flags[1], Recovery::Affected | Recovery::Renamed);
    EXPECT_EQ(flags[2], Recovery::Affected);
    EXPECT_EQ(flags[3], 0u);
    EXPECT_EQ(current[1].Record.Path, P("/new.zematerial"));
    EXPECT_EQ(current[1].Record.State, AssetState::Stale);
    EXPECT_EQ(current[2].Record.State, AssetState::Stale);
    EXPECT_EQ(current[3].Record.State, records[3].Record.State);
    AssetRecordSnapshot found = {};
    EXPECT_FALSE(m_registry.TryReadRecord(texture, &found));
    EXPECT_TRUE(m_registry.TryReadRecord(material, &found));
    EXPECT_EQ(found.Record.Path, P("/new.zematerial"));
    EXPECT_EQ(m_registry.EdgeCount(), 1u);
    EXPECT_EQ(observer.Stale, 2u);
    EXPECT_EQ(observer.Removed, 1u);
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
}

TEST_F(AssetRegistryTest, RecoveryBatchRejectsInvalidPlansAndStopsAfterConcurrentLoss)
{
    const auto source = MakeUUID(), dependent = MakeUUID();
    Reg(m_registry, source, Managers::AssetType::TEXTURE, "/source.png");
    Reg(m_registry, dependent, Managers::AssetType::MATERIAL, "/dependent.zematerial");
    ASSERT_TRUE(m_registry.AddDependency(dependent, source));
    std::array<AssetRecordSnapshot, 2> records = {}, current = {};
    ASSERT_TRUE(m_registry.TryReadRecord(source, &records[0]));
    ASSERT_TRUE(m_registry.TryReadRecord(dependent, &records[1]));
    m_registry.MarkWatchRecoveryRequired();
    AssetRegistry::Recovery recovery = {};
    ASSERT_TRUE(m_registry.TryBeginRecovery(m_registry.WatchRecoveryGeneration(), &recovery));
    using Recovery                       = AssetRegistry::Recovery;
    std::array<uint32_t, 2>    order     = {};
    std::array<uint8_t, 2>     flags     = {};
    std::array<uuids::uuid, 2> cascade   = {};
    std::array<uuids::uuid, 4> visited   = {};
    Recovery::BatchWorkspace   workspace = {.Current = current, .UUIDOrder = order, .Flags = flags, .Cascade = cascade, .Visited = visited};
    const Recovery::Change     refresh   = {.RecordIndex = 0, .Kind = Recovery::ChangeKind::Refresh};
    const std::array           duplicate = {refresh, refresh};
    EXPECT_FALSE(recovery.TryApplyBatch(records, duplicate, workspace));
    auto limited    = workspace;
    limited.Visited = {visited.data(), 2};
    EXPECT_FALSE(recovery.TryApplyBatch(records, {&refresh, 1}, limited));
    const Recovery::Change collision = {.RecordIndex = 0, .Kind = Recovery::ChangeKind::Rename, .NewPath = P("/dependent.zematerial")};
    EXPECT_FALSE(recovery.TryApplyBatch(records, {&collision, 1}, workspace));
    AssetRecordSnapshot unchanged = {};
    ASSERT_TRUE(m_registry.TryReadRecord(source, &unchanged));
    EXPECT_EQ(unchanged.Record.State, records[0].Record.State);
    EXPECT_EQ(unchanged.Record.Path, records[0].Record.Path);
    EXPECT_TRUE(recovery.IsCurrent());

    m_registry.SetOnStaleCallback(&m_registry, [](void* context, const uuids::uuid&) { static_cast<AssetRegistry*>(context)->MarkWatchRecoveryRequired(); });
    EXPECT_FALSE(recovery.TryApplyBatch(records, {&refresh, 1}, workspace));
    EXPECT_FALSE(recovery.IsCurrent());
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
}

TEST_F(AssetRegistryTest, ImportEnqueuePreservesSidecarsWhenSourceCannotBeHashed)
{
    struct FailingSourceVFS final : VFSContext
    {
        VFSPath              Denied = {};
        VFSResult<IVFSFile*> Open(const VFSPath& path, VFSOpenFlags flags) override
        {
            if (path == Denied && HasFlag(flags, VFSOpenFlags::Read))
            {
                return VFSResult<IVFSFile*>::Fail(VFSError::PermissionDenied);
            }
            return VFSContext::Open(path, flags);
        }
    } vfs                    = {};
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const auto    path     = P("/asset.png");
    const uint8_t source[] = {1, 2, 3};
    ASSERT_TRUE(backend.WriteFile(path, source).Succeeded());
    const auto hash = MetaFileIO::ComputeHash(vfs, path);
    ASSERT_TRUE(hash.Succeeded());
    MetaFileData expected = {};
    expected.AssetUUID    = MakeUUID();
    expected.SourceHash   = hash.Value();
    ASSERT_EQ(Helpers::secure_strcpy(expected.ImporterName, sizeof(expected.ImporterName), "test"), Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(MetaFileIO::Write(vfs, path, expected).Succeeded());
    vfs.Denied                                    = path;
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    EXPECT_TRUE(imports.Enqueue(path).is_nil());
    const auto retained = MetaFileIO::Read(vfs, path);
    ASSERT_TRUE(retained.Succeeded());
    EXPECT_EQ(retained.Value().AssetUUID, expected.AssetUUID);
    EXPECT_EQ(retained.Value().SourceHash, expected.SourceHash);
    EXPECT_STREQ(retained.Value().ImporterName, expected.ImporterName);
    EXPECT_TRUE(imports.Enqueue(P("/missing.png")).is_nil());
    EXPECT_FALSE(backend.Exists(P("/missing.png.meta")));
    EXPECT_EQ(imports.QueueSize(), 0u);
    const auto progress = imports.GetProgress();
    EXPECT_EQ(progress.Total, 0u);
    EXPECT_EQ(progress.Completed, 0u);
    EXPECT_EQ(progress.Failed, 0u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, ImportCompletionRequiresMatchingMetadataAndRegistryPublication)
{
    struct Importer final : ZEngine::Importers::IAssetImporter
    {
        uuids::uuid       Replacement   = {};
        AssetRegistry*    Registry      = nullptr;
        VFSMemoryBackend* Backend       = nullptr;
        bool              ReplaceRecord = false;
        bool              ChangeSource  = false;
        bool              ReportLoss    = false;
        bool              CanImport(const char*) const override
        {
            return true;
        }
        VFSResult<void> Import(IVFSContext& vfs, const VFSPath& path, const MetaFileData& input) override
        {
            if (ReportLoss)
            {
                Registry->MarkWatchRecoveryRequired();
            }
            if (ChangeSource)
            {
                const uint8_t replacement[] = {3, 2, 1};
                return Backend->WriteFile(path, replacement);
            }
            if (ReplaceRecord)
            {
                if (!Registry->Remove(input.AssetUUID) || !Registry->Register(input.AssetUUID, Managers::AssetType::TEXTURE, path, input).IsOk())
                {
                    return VFSResult<void>::Fail(VFSError::IOError);
                }
            }
            if (!Replacement.is_nil())
            {
                auto changed      = input;
                changed.AssetUUID = Replacement;
                return MetaFileIO::Write(vfs, path, changed);
            }
            return VFSResult<void>::Ok();
        }
    } importer        = {};
    importer.Registry = &m_registry;
    struct Completion
    {
        uint32_t Calls   = 0;
        bool     Success = false;
    } completion        = {};
    const auto callback = +[](void* context, bool success) {
        auto& result = *static_cast<Completion*>(context);
        ++result.Calls;
        result.Success = success;
    };
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    importer.Backend = &backend;
    VFSContext vfs   = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, &m_registry);
    const uint8_t data[] = {1, 2, 3};
    for (const auto path : {P("/first.test"), P("/second.test"), P("/third.test"), P("/fourth.test"), P("/fifth.test")})
    {
        ASSERT_TRUE(backend.WriteFile(path, data).Succeeded());
        const auto id = imports.Enqueue(path, ZEngine::Importers::ImportPriority::Normal, {&completion, callback});
        ASSERT_FALSE(id.is_nil());
        const auto meta = MetaFileIO::Read(vfs, path);
        ASSERT_TRUE(meta.Succeeded());
        ASSERT_TRUE(m_registry.Register(id, Managers::AssetType::TEXTURE, path, meta.Value()).IsOk());
        if (completion.Calls == 1)
        {
            importer.Replacement = MakeUUID();
        }
        else if (completion.Calls == 2)
        {
            importer.Replacement   = {};
            importer.ReplaceRecord = true;
        }
        else if (completion.Calls == 3)
        {
            importer.ReplaceRecord = false;
            importer.ChangeSource  = true;
        }
        else if (completion.Calls == 4)
        {
            importer.ChangeSource = false;
            importer.ReportLoss   = true;
        }
        const auto recovery_before = m_registry.WatchRecoveryGeneration();
        ASSERT_TRUE(ZEngine::Importers::ImportCoordinatorTestAccess::RunQueued(imports, importer));
        AssetRecordSnapshot record = {};
        ASSERT_TRUE(m_registry.TryReadRecord(id, &record));
        if (completion.Calls == 1)
        {
            EXPECT_TRUE(completion.Success);
            EXPECT_EQ(record.Record.State, AssetState::Loaded);
        }
        else
        {
            EXPECT_FALSE(completion.Success);
            EXPECT_NE(record.Record.State, AssetState::Loaded);
            EXPECT_TRUE(m_registry.WatchRecoveryRequired());
            EXPECT_GT(m_registry.WatchRecoveryGeneration(), recovery_before);
        }
    }
    EXPECT_EQ(completion.Calls, 5u);
    EXPECT_EQ(imports.GetProgress().Completed, 1u);
    EXPECT_EQ(imports.GetProgress().Failed, 4u);
    EXPECT_EQ(imports.GetProgress().Total, 0u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, ExpectedImportIdentityDoesNotRewriteDifferentOrMissingSidecars)
{
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[]  = {1, 2, 3};
    const auto    conflict = P("/conflict.test"), missing = P("/missing-meta.test");
    ASSERT_TRUE(backend.WriteFile(conflict, bytes).Succeeded());
    ASSERT_TRUE(backend.WriteFile(missing, bytes).Succeeded());
    MetaFileData original = {};
    original.AssetUUID    = MakeUUID();
    original.SourceHash   = 123;
    ASSERT_TRUE(MetaFileIO::Write(vfs, conflict, original).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    uint32_t                                 callbacks = 0;
    const ZEngine::Importers::ImportCallback callback  = {&callbacks, +[](void* context, bool) { ++*static_cast<uint32_t*>(context); }};
    EXPECT_TRUE(imports.EnqueueExpected(conflict, MakeUUID(), ZEngine::Importers::ImportPriority::Normal, callback).is_nil());
    EXPECT_TRUE(imports.EnqueueExpected(missing, original.AssetUUID, ZEngine::Importers::ImportPriority::Normal, callback).is_nil());
    const auto retained = MetaFileIO::Read(vfs, conflict);
    ASSERT_TRUE(retained.Succeeded());
    EXPECT_EQ(retained.Value().AssetUUID, original.AssetUUID);
    EXPECT_EQ(retained.Value().SourceHash, original.SourceHash);
    EXPECT_FALSE(backend.Exists(P("/missing-meta.test.meta")));
    EXPECT_EQ(imports.QueueSize(), 0u);
    EXPECT_EQ(callbacks, 0u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, ImportPublicationRejectsAChangedRecordWithoutAnnouncingReadiness)
{
    const auto   id   = MakeUUID();
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    ASSERT_TRUE(m_registry.Register(id, Managers::AssetType::TEXTURE, P("/asset.png"), meta).IsOk());
    AssetRecordSnapshot before = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &before));
    ASSERT_TRUE(m_registry.SetState(id, AssetState::Stale));
    uint32_t ready = 0;
    m_registry.SetOnReadyCallback(&ready, [](void* context, const uuids::uuid&, Managers::AssetHandle) { ++*static_cast<uint32_t*>(context); });
    EXPECT_FALSE(m_registry.TryFinishImport(before, meta));
    EXPECT_EQ(ready, 0u);
    AssetRecordSnapshot current = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &current));
    EXPECT_EQ(current.Record.State, AssetState::Stale);
    ASSERT_TRUE(m_registry.TryFinishImport(current, meta));
    EXPECT_EQ(ready, 1u);
}

TEST_F(AssetRegistryTest, ImportPublicationReportsAConsumerFailureAfterCommit)
{
    const auto   id   = MakeUUID();
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    ASSERT_TRUE(m_registry.Register(id, Managers::AssetType::TEXTURE, P("/asset.png"), meta).IsOk());
    AssetRecordSnapshot snapshot = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &snapshot));
    m_registry.SetOnReadyCallback(&m_registry, [](void* context, const uuids::uuid&, Managers::AssetHandle) { static_cast<AssetRegistry*>(context)->MarkWatchRecoveryRequired(); });
    EXPECT_FALSE(m_registry.TryFinishImport(snapshot, meta));
    EXPECT_TRUE(m_registry.WatchRecoveryRequired());
    ASSERT_TRUE(m_registry.TryReadRecord(id, &snapshot));
    EXPECT_EQ(snapshot.Record.State, AssetState::Loaded);
}

TEST_F(AssetRegistryTest, ConditionalStateRollbackDoesNotOverwriteANewerRecord)
{
    const auto   id                      = MakeUUID();
    MetaFileData meta                    = {};
    meta.AssetUUID                       = id;
    constexpr Managers::AssetHandle Slot = 0x10000007u;
    ASSERT_TRUE(m_registry.RegisterLoaded(id, Managers::AssetType::TEXTURE, P("/asset.png"), meta, Slot).IsOk());
    AssetRecordSnapshot loaded = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &loaded));
    ASSERT_TRUE(m_registry.TrySetStateIfUnchanged(loaded, AssetState::Stale));
    auto stale         = loaded;
    stale.Record.State = AssetState::Stale;
    ASSERT_TRUE(m_registry.TrySetStateIfUnchanged(stale, AssetState::Loaded));
    ASSERT_TRUE(m_registry.TrySetStateIfUnchanged(loaded, AssetState::Stale));
    constexpr uint64_t ChangedHash = 42;
    meta.SourceHash                = ChangedHash;
    ASSERT_TRUE(m_registry.UpdateMeta(id, meta, AssetState::Stale));
    EXPECT_FALSE(m_registry.TrySetStateIfUnchanged(stale, AssetState::Loaded));
    AssetRecordSnapshot changed = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &changed));
    EXPECT_EQ(changed.Record.State, AssetState::Stale);
    EXPECT_EQ(changed.Record.Meta.SourceHash, meta.SourceHash);
}

TEST_F(AssetRegistryTest, ImportShutdownCancelsQueuedCallbacksEvenWhenDispatchIsPaused)
{
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {1, 2, 3};
    const auto    first = P("/first.test"), second = P("/second.test");
    ASSERT_TRUE(backend.WriteFile(first, bytes).Succeeded());
    ASSERT_TRUE(backend.WriteFile(second, bytes).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    struct CallbackState
    {
        ZEngine::Importers::ImportCoordinator* Imports       = nullptr;
        VFSPath                                Retry         = {};
        uint32_t                               Calls         = 0;
        uint32_t                               Failures      = 0;
        bool                                   RetryRejected = true;
    } state                                           = {.Imports = &imports, .Retry = first};
    const ZEngine::Importers::ImportCallback callback = {&state, +[](void* context, bool success) {
                                                             auto& value = *static_cast<CallbackState*>(context);
                                                             ++value.Calls;
                                                             value.Failures      += !success;
                                                             value.RetryRejected &= value.Imports->Enqueue(value.Retry).is_nil();
                                                         }};
    ASSERT_FALSE(imports.Enqueue(first, ZEngine::Importers::ImportPriority::Normal, callback).is_nil());
    ASSERT_FALSE(imports.Enqueue(first, ZEngine::Importers::ImportPriority::Normal, callback).is_nil());
    ASSERT_FALSE(imports.Enqueue(second, ZEngine::Importers::ImportPriority::Normal, callback).is_nil());
    ASSERT_EQ(imports.QueueSize(), 2u);
    ZEngine::Importers::ImportCoordinator::DispatchPause pause = {};
    ASSERT_TRUE(imports.TryPauseDispatch(&pause));
    imports.BeginShutdown();
    imports.Tick();
    EXPECT_TRUE(imports.Enqueue(first).is_nil());
    EXPECT_TRUE(imports.FinishShutdown());
    EXPECT_EQ(state.Calls, 3u);
    EXPECT_EQ(state.Failures, 3u);
    EXPECT_TRUE(state.RetryRejected);
    EXPECT_EQ(imports.GetProgress().Total, 0u);
    EXPECT_EQ(imports.GetProgress().Failed, 2u);
    pause.Reset();
    EXPECT_TRUE(imports.Enqueue(first).is_nil());
    EXPECT_TRUE(imports.FinishShutdown());
    EXPECT_EQ(state.Calls, 3u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, ImportShutdownWaitsForActiveImportCallbacks)
{
    struct BlockingImporter final : ZEngine::Importers::IAssetImporter
    {
        std::atomic<bool> Started = false;
        std::atomic<bool> Release = false;
        bool              CanImport(const char*) const override
        {
            return true;
        }
        VFSResult<void> Import(IVFSContext&, const VFSPath&, const MetaFileData&) override
        {
            Started.store(true, std::memory_order_release);
            while (!Release.load(std::memory_order_acquire))
            {
                std::this_thread::yield();
            }
            return VFSResult<void>::Ok();
        }
    } importer               = {};
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {1};
    ASSERT_TRUE(backend.WriteFile(P("/active.test"), bytes).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    std::atomic<uint32_t>                    completed = 0;
    const ZEngine::Importers::ImportCallback callback  = {&completed, +[](void* context, bool success) {
                                                             if (success)
                                                             {
                                                                 static_cast<std::atomic<uint32_t>*>(context)->fetch_add(1, std::memory_order_release);
                                                             }
                                                          }};
    ASSERT_FALSE(imports.Enqueue(P("/active.test"), ZEngine::Importers::ImportPriority::Normal, callback).is_nil());
    std::thread worker([&] { (void) ZEngine::Importers::ImportCoordinatorTestAccess::RunQueued(imports, importer); });
    const auto  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!importer.Started.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }
    EXPECT_TRUE(importer.Started.load(std::memory_order_acquire));
    imports.BeginShutdown();
    EXPECT_FALSE(imports.FinishShutdown());
    importer.Release.store(true, std::memory_order_release);
    worker.join();
    EXPECT_TRUE(imports.FinishShutdown());
    EXPECT_EQ(completed.load(std::memory_order_acquire), 1u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, RecoveryImportBatchTracksMergedImportsAndFailures)
{
    struct Importer final : ZEngine::Importers::IAssetImporter
    {
        bool CanImport(const char* extension) const override
        {
            return std::strcmp(extension, "test") == 0;
        }
        VFSResult<void> Import(IVFSContext&, const VFSPath&, const MetaFileData&) override
        {
            return VFSResult<void>::Ok();
        }
    } importer               = {};
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {1, 2, 3};
    const auto    source = P("/source.test"), unsupported = P("/material.zematerial");
    ASSERT_TRUE(backend.WriteFile(source, bytes).Succeeded());
    ASSERT_TRUE(backend.WriteFile(unsupported, bytes).Succeeded());
    const auto hash = MetaFileIO::ComputeHash(vfs, source);
    ASSERT_TRUE(hash.Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = MakeUUID();
    meta.SourceHash   = hash.Value();
    ASSERT_TRUE(MetaFileIO::Write(vfs, source, meta).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    imports.RegisterImporter(&importer);
    using Batch = ZEngine::Importers::RecoveryImportBatch;
    Batch batch = {};
    EXPECT_GT(Batch::RequiredBytes(), 0u);
    EXPECT_FALSE(batch.Initialize(0));
    EXPECT_FALSE(batch.Initialize(Batch::MaxImports + 1));
    ASSERT_TRUE(batch.Initialize(5));
    ASSERT_TRUE(batch.Submit(0, imports, source, meta.AssetUUID));
    ASSERT_TRUE(batch.Submit(1, imports, source, meta.AssetUUID));
    EXPECT_FALSE(batch.Submit(2, imports, source, MakeUUID()));
    EXPECT_FALSE(batch.Submit(3, imports, unsupported, {}));
    EXPECT_EQ(batch.GetStatus(3), Batch::Status::Unsupported);
    EXPECT_FALSE(backend.Exists(P("/material.zematerial.meta")));
    EXPECT_FALSE(batch.Submit(4, imports, P("/missing.test"), {}));
    EXPECT_EQ(batch.GetStatus(4), Batch::Status::Rejected);
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_FALSE(batch.AllComplete());
    ASSERT_TRUE(ZEngine::Importers::ImportCoordinatorTestAccess::RunQueued(imports, importer));
    EXPECT_TRUE(batch.AllComplete());
    EXPECT_FALSE(batch.AllSucceeded());
    EXPECT_EQ(batch.GetStatus(0), Batch::Status::Succeeded);
    EXPECT_EQ(batch.GetStatus(1), Batch::Status::Succeeded);
    EXPECT_EQ(batch.GetStatus(2), Batch::Status::Rejected);
    EXPECT_FALSE(batch.Submit(0, imports, source, {}));
    imports.BeginShutdown();
    EXPECT_TRUE(imports.FinishShutdown());
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, RecoveryImportBatchRetainsCallbacksAfterOwnerReset)
{
    struct Importer final : ZEngine::Importers::IAssetImporter
    {
        bool CanImport(const char* extension) const override
        {
            return std::strcmp(extension, "test") == 0;
        }
        VFSResult<void> Import(IVFSContext&, const VFSPath&, const MetaFileData&) override
        {
            return VFSResult<void>::Ok();
        }
    } importer               = {};
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {7};
    ASSERT_TRUE(backend.WriteFile(P("/source.test"), bytes).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    imports.RegisterImporter(&importer);
    ZEngine::Importers::RecoveryImportBatch batch = {};
    ASSERT_TRUE(batch.Initialize(1));
    ASSERT_TRUE(batch.Submit(0, imports, P("/source.test"), {}));
    batch.Reset();
    EXPECT_FALSE(batch.AllComplete());
    ASSERT_TRUE(batch.Initialize(1));
    imports.BeginShutdown();
    EXPECT_TRUE(imports.FinishShutdown());
    EXPECT_EQ(batch.GetStatus(0), ZEngine::Importers::RecoveryImportBatch::Status::Empty);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, RecoveryImportBatchPreservesInlineCompletionDuringSubmission)
{
    using Batch         = ZEngine::Importers::RecoveryImportBatch;
    using Access        = ZEngine::Importers::RecoveryImportBatchTestAccess;
    const auto expected = MakeUUID();
    Batch      batch    = {};
    ASSERT_TRUE(batch.Initialize(4));
    Access::Reply success  = {.UUID = expected, .Invoke = true, .Success = true};
    Access::Reply failed   = {.UUID = expected, .Invoke = true, .Success = false};
    Access::Reply mismatch = {.UUID = MakeUUID(), .Invoke = true, .Success = true};
    Access::Reply rejected = {};
    EXPECT_TRUE(Access::SubmitInline(batch, 0, expected, success));
    EXPECT_TRUE(Access::SubmitInline(batch, 1, expected, failed));
    EXPECT_TRUE(Access::SubmitInline(batch, 2, expected, mismatch));
    EXPECT_FALSE(Access::SubmitInline(batch, 3, expected, rejected));
    EXPECT_EQ(batch.GetStatus(0), Batch::Status::Succeeded);
    EXPECT_EQ(batch.GetStatus(1), Batch::Status::Failed);
    EXPECT_EQ(batch.GetStatus(2), Batch::Status::IdentityMismatch);
    EXPECT_EQ(batch.GetStatus(3), Batch::Status::Rejected);
    EXPECT_TRUE(batch.AllComplete());
    EXPECT_FALSE(batch.AllSucceeded());
    Batch success_only = {};
    ASSERT_TRUE(success_only.Initialize(1));
    ASSERT_TRUE(Access::SubmitInline(success_only, 0, expected, success));
    EXPECT_TRUE(success_only.AllComplete());
    EXPECT_TRUE(success_only.AllSucceeded());
}

TEST_F(AssetRegistryTest, ImportDispatchPauseWaitsForCallbacksAndPreservesQueuedJobs)
{
    struct Importer final : ZEngine::Importers::IAssetImporter
    {
        std::atomic<uint32_t> Calls{0};
        bool                  CanImport(const char* extension) const override
        {
            return std::strcmp(extension, "test") == 0;
        }
        VFSResult<void> Import(IVFSContext&, const VFSPath&, const MetaFileData&) override
        {
            Calls.fetch_add(1, std::memory_order_release);
            return VFSResult<void>::Ok();
        }
    } importer;
    struct CallbackGate
    {
        std::mutex              Mutex   = {};
        std::condition_variable Changed = {};
        bool                    Entered = false;
        bool                    Release = false;
        static void             Invoke(void* context, bool success)
        {
            auto&            gate = *static_cast<CallbackGate*>(context);
            std::unique_lock lock(gate.Mutex);
            gate.Entered = success;
            gate.Changed.notify_all();
            gate.Changed.wait(lock, [&] { return gate.Release; });
        }
    } gate;
    std::atomic<uint32_t> duplicate_calls = 0;
    VFSMemoryBackend      backend         = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {42};
    ASSERT_TRUE(backend.WriteFile(P("/first.test"), {bytes, sizeof(bytes)}).Succeeded());
    ASSERT_TRUE(backend.WriteFile(P("/second.test"), {bytes, sizeof(bytes)}).Succeeded());
    ASSERT_TRUE(backend.WriteFile(P("/third.test"), {bytes, sizeof(bytes)}).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    imports.RegisterImporter(&importer);
    const bool owns_pool = !ZEngine::Helpers::ThreadPoolHelper::IsInitialized();
    ZEngine::Helpers::ThreadPoolHelper::Initialize();
    struct Drain
    {
        CallbackGate&                          Gate;
        VFSContext&                            VFS;
        ZEngine::Importers::ImportCoordinator& Imports;
        bool                                   OwnsPool;
        ~Drain()
        {
            {
                std::lock_guard lock(Gate.Mutex);
                Gate.Release = true;
                Gate.Changed.notify_all();
            }
            if (OwnsPool)
            {
                ZEngine::Helpers::ThreadPoolHelper::Shutdown();
            }
            else
            {
                ZEngine::Importers::ImportCoordinator::DispatchPause pause = {};
                while (!Imports.TryPauseDispatch(&pause))
                {
                    std::this_thread::yield();
                }
            }
            VFS.Shutdown();
        }
    } drain{gate, vfs, imports, owns_pool};
    const auto first_id = imports.Enqueue(P("/first.test"), ZEngine::Importers::ImportPriority::Normal, {&gate, &CallbackGate::Invoke});
    ASSERT_FALSE(first_id.is_nil());
    const auto duplicate_callback = +[](void* context, bool success) {
        if (success)
        {
            static_cast<std::atomic<uint32_t>*>(context)->fetch_add(1, std::memory_order_release);
        }
    };
    EXPECT_EQ(imports.Enqueue(P("/first.test"), ZEngine::Importers::ImportPriority::Immediate, {&duplicate_calls, duplicate_callback}), first_id);
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_EQ(imports.GetProgress().Total, 1u);
    imports.Tick();
    {
        std::unique_lock lock(gate.Mutex);
        ASSERT_TRUE(gate.Changed.wait_for(lock, std::chrono::seconds(5), [&] { return gate.Entered; }));
    }
    ZEngine::Importers::ImportCoordinator::DispatchPause pause = {};
    EXPECT_FALSE(imports.TryPauseDispatch(&pause));
    ASSERT_FALSE(imports.Enqueue(P("/second.test")).is_nil());
    {
        std::lock_guard lock(gate.Mutex);
        gate.Release = true;
        gate.Changed.notify_all();
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!imports.TryPauseDispatch(&pause) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(pause);
    EXPECT_EQ(duplicate_calls.load(std::memory_order_acquire), 1u);
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_TRUE(imports.Enqueue(P("/third.test")).is_nil());
    EXPECT_FALSE(backend.Exists(P("/third.test.meta")));
    imports.Tick();
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_EQ(importer.Calls.load(std::memory_order_acquire), 1u);
    ZEngine::Importers::ImportCoordinator::DispatchPause moved = std::move(pause);
    EXPECT_FALSE(pause);
    EXPECT_FALSE(imports.TryPauseDispatch(&pause));
    moved.Reset();
    imports.Tick();
    while (importer.Calls.load(std::memory_order_acquire) != 2 && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }
    EXPECT_EQ(importer.Calls.load(std::memory_order_acquire), 2u);
    const auto completion_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!imports.TryPauseDispatch(&pause) && std::chrono::steady_clock::now() < completion_deadline)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(pause);
}

TEST_F(AssetRegistryTest, ImportPauseWaitsForAnEnqueueReadingSource)
{
    struct Gate
    {
        std::mutex              Mutex   = {};
        std::condition_variable Changed = {};
        bool                    Entered = false;
        bool                    Release = false;
    } gate;
    struct BlockingVFS final : VFSContext
    {
        Gate*                Barrier = nullptr;
        VFSPath              Source  = {};
        VFSResult<IVFSFile*> Open(const VFSPath& path, VFSOpenFlags flags) override
        {
            if (path == Source && HasFlag(flags, VFSOpenFlags::Read))
            {
                std::unique_lock lock(Barrier->Mutex);
                Barrier->Entered = true;
                Barrier->Changed.notify_all();
                Barrier->Changed.wait(lock, [&] { return Barrier->Release; });
            }
            return VFSContext::Open(path, flags);
        }
    } vfs;
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    vfs.Initialize(&m_manager.MainArena);
    vfs.Barrier = &gate;
    vfs.Source  = P("/blocked.test");
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {42};
    ASSERT_TRUE(backend.WriteFile(vfs.Source, bytes).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    uuids::uuid result = {};
    std::thread worker([&] { result = imports.Enqueue(vfs.Source); });
    struct Join
    {
        Gate&        Barrier;
        std::thread& Worker;
        ~Join()
        {
            {
                std::lock_guard lock(Barrier.Mutex);
                Barrier.Release = true;
                Barrier.Changed.notify_all();
            }
            if (Worker.joinable())
            {
                Worker.join();
            }
        }
    } join{gate, worker};
    {
        std::unique_lock lock(gate.Mutex);
        ASSERT_TRUE(gate.Changed.wait_for(lock, std::chrono::seconds(5), [&] { return gate.Entered; }));
    }
    ZEngine::Importers::ImportCoordinator::DispatchPause pause = {};
    EXPECT_FALSE(imports.TryPauseDispatch(&pause));
    {
        std::lock_guard lock(gate.Mutex);
        gate.Release = true;
        gate.Changed.notify_all();
    }
    worker.join();
    EXPECT_FALSE(result.is_nil());
    ASSERT_TRUE(imports.TryPauseDispatch(&pause));
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_TRUE(imports.Enqueue(vfs.Source).is_nil());
    pause.Reset();
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, DuplicateImportRequestsCompleteEveryAcceptedCallbackOnce)
{
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const uint8_t bytes[] = {42};
    const auto    path    = P("/asset.unknown");
    ASSERT_TRUE(backend.WriteFile(path, bytes).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    std::array<uint32_t, 2> calls    = {};
    const auto              callback = +[](void* context, bool success) {
        if (!success)
        {
            ++*static_cast<uint32_t*>(context);
        }
    };
    const auto first  = imports.Enqueue(path, ZEngine::Importers::ImportPriority::Normal, {&calls[0], callback});
    const auto second = imports.Enqueue(path, ZEngine::Importers::ImportPriority::Immediate, {&calls[1], callback});
    ASSERT_FALSE(first.is_nil());
    EXPECT_EQ(first, second);
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_EQ(imports.GetProgress().Total, 1u);
    imports.Tick(); // No importer is registered, so the shared job fails.
    EXPECT_EQ(calls[0], 1u);
    EXPECT_EQ(calls[1], 1u);
    EXPECT_EQ(imports.GetProgress().Total, 0u);
    EXPECT_EQ(imports.GetProgress().Failed, 1u);
    EXPECT_EQ(imports.QueueSize(), 0u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, ImportQueueBoundsAndCoalescesCallbacksWithoutLosingJobs)
{
    ImportQueue queue = {};
    queue.Initialize(&m_manager.MainArena);
    const auto                                        id       = MakeUUID();
    std::array<uint32_t, ImportJob::MaxCallbacks + 1> calls    = {};
    const auto                                        callback = +[](void* context, bool success) {
        if (success)
        {
            ++*static_cast<uint32_t*>(context);
        }
    };
    ImportJob job      = {};
    job.Meta.AssetUUID = id;
    for (uint32_t i = 0; i < 192; ++i)
    {
        char name[32] = {};
        std::snprintf(name, sizeof(name), "/asset-%u.test", i);
        job.Path     = P(name);
        job.Callback = i == 191 ? ZEngine::Importers::ImportCallback{&calls[0], callback} : ZEngine::Importers::ImportCallback{};
        ASSERT_EQ(queue.Enqueue(job), ImportQueue::EnqueueResult::Inserted);
    }
    ImportJob overflow = job;
    overflow.Path      = P("/overflow.test");
    EXPECT_EQ(queue.Enqueue(overflow), ImportQueue::EnqueueResult::Rejected);
    job.Priority = ImportPriority::Immediate;
    for (uint32_t i = 1; i < ImportJob::MaxCallbacks; ++i)
    {
        job.Callback = {&calls[i], callback};
        ASSERT_EQ(queue.Enqueue(job), ImportQueue::EnqueueResult::Merged);
    }
    job.Callback = {&calls.back(), callback};
    EXPECT_EQ(queue.Enqueue(job), ImportQueue::EnqueueResult::Rejected);
    job.Callback = {};
    ++job.Meta.SourceHash;
    EXPECT_EQ(queue.Enqueue(job), ImportQueue::EnqueueResult::Rejected);
    EXPECT_EQ(queue.Size(), 192u);
    ImportJob popped = {};
    ASSERT_TRUE(queue.TryPop(popped));
    EXPECT_EQ(popped.Path, P("/asset-191.test"));
    popped.InvokeCallbacks(true);
    for (uint32_t i = 0; i < ImportJob::MaxCallbacks; ++i)
    {
        EXPECT_EQ(calls[i], 1u);
    }
    EXPECT_EQ(calls.back(), 0u);
}

TEST_F(AssetRegistryTest, RequeuedImportPreservesBothSubscriberCallbacks)
{
    ImportQueue queue = {};
    queue.Initialize(&m_manager.MainArena);
    std::array<uint32_t, 2> calls    = {};
    const auto              callback = +[](void* context, bool success) {
        if (success)
        {
            ++*static_cast<uint32_t*>(context);
        }
    };
    ImportJob first      = {};
    first.Path           = P("/asset.test");
    first.Meta.AssetUUID = MakeUUID();
    first.Callback       = {&calls[0], callback};
    ASSERT_EQ(queue.Enqueue(first), ImportQueue::EnqueueResult::Inserted);
    ImportJob retry = {};
    ASSERT_TRUE(queue.TryPop(retry));
    retry.RequeueCount = 1;
    ImportJob second   = first;
    second.Callback    = {&calls[1], callback};
    ASSERT_EQ(queue.Enqueue(second), ImportQueue::EnqueueResult::Inserted);
    ASSERT_EQ(queue.Enqueue(retry), ImportQueue::EnqueueResult::Merged);
    EXPECT_EQ(queue.Size(), 1u);
    ImportJob merged = {};
    ASSERT_TRUE(queue.TryPop(merged));
    EXPECT_EQ(merged.RequeueCount, 1u);
    merged.InvokeCallbacks(true);
    EXPECT_EQ(calls[0], 1u);
    EXPECT_EQ(calls[1], 1u);
}

TEST_F(AssetRegistryTest, DuplicateBetweenPopAndRequeueKeepsProgressAndCallbacks)
{
    VFSMemoryBackend backend = {};
    backend.Initialize(&m_manager.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&m_manager.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const auto    path    = P("/asset.unknown");
    const uint8_t bytes[] = {42};
    ASSERT_TRUE(backend.WriteFile(path, bytes).Succeeded());
    ZEngine::Importers::ImportCoordinator imports = {};
    imports.Initialize(&m_manager.MainArena, &vfs, nullptr);
    std::array<uint32_t, 2> calls    = {};
    const auto              callback = +[](void* context, bool success) {
        if (!success)
        {
            ++*static_cast<uint32_t*>(context);
        }
    };
    const auto first = imports.Enqueue(path, ZEngine::Importers::ImportPriority::Normal, {&calls[0], callback});
    ASSERT_FALSE(first.is_nil());
    ZEngine::Importers::ImportJob retry = {};
    ASSERT_TRUE(ZEngine::Importers::ImportCoordinatorTestAccess::Pop(imports, retry));
    EXPECT_EQ(imports.GetProgress().Total, 1u);
    EXPECT_EQ(imports.Enqueue(path, ZEngine::Importers::ImportPriority::Normal, {&calls[1], callback}), first);
    EXPECT_EQ(imports.GetProgress().Total, 2u);
    ZEngine::Importers::ImportCoordinatorTestAccess::Requeue(imports, retry);
    EXPECT_EQ(imports.QueueSize(), 1u);
    EXPECT_EQ(imports.GetProgress().Total, 1u);
    imports.Tick();
    EXPECT_EQ(calls[0], 1u);
    EXPECT_EQ(calls[1], 1u);
    EXPECT_EQ(imports.GetProgress().Total, 0u);
    EXPECT_EQ(imports.GetProgress().Failed, 1u);
    vfs.Shutdown();
}

TEST_F(AssetRegistryTest, OneAssetTypeCanUseTheEntireDeclaredCapacityWithoutGrowingTheSharedArena)
{
    const auto cursor = m_manager.MainArena.m_current_offset;
    for (uint32_t index = 1; index <= AssetIndex::MAX_ASSETS; ++index)
    {
        std::array<uint8_t, 16> bytes = {};
        bytes[0]                      = uint8_t(index);
        bytes[1]                      = uint8_t(index >> 8);
        const uuids::uuid id(bytes.begin(), bytes.end());
        ASSERT_TRUE(m_registry.Register(id, Managers::AssetType::MATERIAL, {}, {}).IsOk()) << index;
    }
    EXPECT_EQ(m_manager.MainArena.m_current_offset, cursor);
    EXPECT_EQ(m_registry.Register(MakeUUID(), Managers::AssetType::MATERIAL, {}, {}).Error, RegisterError::SlotExhausted);
    EXPECT_EQ(m_manager.MainArena.m_current_offset, cursor);
}

TEST_F(AssetRegistryTest, GenericLoadedBindingRejectsChangedIdentityAndTypeWithoutPublishingOrNotifying)
{
    const auto id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::MATERIAL, "/material.zematerial");
    AssetRecordSnapshot expected = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &expected));
    const auto cursor = m_manager.MainArena.m_current_offset;
    EXPECT_FALSE(m_registry.TryBindLoadedAsset(expected, 0x20000001u));
    auto changed = expected;
    ++changed.Handle.Generation;
    EXPECT_FALSE(m_registry.TryBindLoadedAsset(changed, 0x10000001u));
    changed = expected;
    ++changed.Record.Meta.SourceHash;
    EXPECT_FALSE(m_registry.TryBindLoadedAsset(changed, 0x10000001u));
    AssetRecordSnapshot after = {};
    ASSERT_TRUE(m_registry.TryReadRecord(id, &after));
    EXPECT_FALSE(after.Record.HasLoadedSlot);
    ASSERT_TRUE(m_registry.TryBindLoadedAsset(expected, 0x10000001u));
    ASSERT_TRUE(m_registry.TryReadRecord(id, &after));
    EXPECT_TRUE(after.Record.HasLoadedSlot);
    EXPECT_EQ(after.Record.SlotHandle, 0x10000001u);
    EXPECT_FALSE(m_registry.TryBindLoadedAsset(expected, 0x10000002u));
    EXPECT_EQ(m_manager.MainArena.m_current_offset, cursor);
}

TEST_F(AssetRegistryTest, WorkerSnapshotIsOwnedAndRejectsRenamedOrRecycledMeshIdentity)
{
    const auto mesh      = MakeUUID();
    const auto hierarchy = MakeUUID();
    const auto path      = P("/mesh.zemesh");
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    AssetRecordSnapshot snapshot = {};
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &snapshot));
    m_registry.OnAssetRenamed(path, P("/renamed.zemesh"));
    EXPECT_EQ(snapshot.Record.Path, path);
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(snapshot, hierarchy, 0u, 0x30000000u));
    EXPECT_EQ(m_registry.FindByUUID(hierarchy), nullptr);
    ASSERT_TRUE(m_registry.Remove(mesh));
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(snapshot, hierarchy, 0u, 0x30000000u));
    EXPECT_EQ(m_registry.FindByUUID(hierarchy), nullptr);
    EXPECT_EQ(m_registry.FindByUUID(mesh)->State, AssetState::Registered);
}

TEST_F(AssetRegistryTest, CheckedMeshPairBindingUpdatesNeitherRecordOnMismatchAndPreservesSourceMetadata)
{
    const auto   mesh      = MakeUUID();
    const auto   hierarchy = MakeUUID();
    MetaFileData meta      = {};
    meta.AssetUUID         = mesh;
    meta.SourceHash        = 73;
    const auto path        = P("/mesh.zemesh");
    ASSERT_TRUE(m_registry.Register(mesh, Managers::AssetType::MESH, path, meta).IsOk());
    AssetRecordSnapshot snapshot = {};
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &snapshot));
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(snapshot, hierarchy, 0x10000000u, 0x30000000u));
    EXPECT_EQ(m_registry.FindByUUID(hierarchy), nullptr);
    EXPECT_EQ(m_registry.FindByUUID(mesh)->State, AssetState::Registered);
    EXPECT_FALSE(m_registry.TryReadRecord(mesh, nullptr));
    ASSERT_TRUE(m_registry.TryBindLoadedMesh(snapshot, hierarchy, 4u, 0x30000007u));
    AssetRecordSnapshot loaded = {};
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &loaded));
    EXPECT_EQ(loaded.Record.Path, path);
    EXPECT_EQ(loaded.Record.Meta.SourceHash, 73u);
    EXPECT_EQ(loaded.Record.SlotHandle, 4u);
    EXPECT_EQ(loaded.Record.State, AssetState::Loaded);
    Managers::AssetHandle slot = 99;
    EXPECT_FALSE(m_registry.TryReadSlot(mesh, Managers::AssetType::MATERIAL, &slot));
    EXPECT_EQ(slot, 99u);
    EXPECT_FALSE(m_registry.TryReadSlot(mesh, Managers::AssetType::MESH, nullptr));
    EXPECT_TRUE(m_registry.TryReadSlot(mesh, Managers::AssetType::MESH, &slot));
    EXPECT_EQ(slot, 4u);
    ASSERT_NE(m_registry.FindByUUID(hierarchy), nullptr);
    EXPECT_EQ(m_registry.FindByUUID(hierarchy)->SlotHandle, 0x30000007u);
    EXPECT_EQ(m_registry.FindByUUID(hierarchy)->Type, Managers::AssetType::MESH_HIERARCHY);
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(snapshot, MakeUUID(), 5u, 0x30000008u));
    EXPECT_EQ(m_registry.RecordCount(), 2u);
}

TEST_F(AssetRegistryTest, ScannerPlaceholderIsNotALoadedSlotEvenWhenItsImportStateIsLoaded)
{
    const auto mesh = MakeUUID();
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    Managers::AssetHandle slot = 91;
    EXPECT_FALSE(m_registry.TryReadSlot(mesh, Managers::AssetType::MESH, &slot));
    ASSERT_TRUE(m_registry.SetState(mesh, AssetState::Loaded));
    EXPECT_FALSE(m_registry.TryReadSlot(mesh, Managers::AssetType::MESH, &slot));
    EXPECT_EQ(slot, 91u);
    ASSERT_TRUE(m_registry.RegisterLoaded(mesh, Managers::AssetType::MESH, {}, {}, 0).IsOk());
    EXPECT_TRUE(m_registry.TryReadSlot(mesh, Managers::AssetType::MESH, &slot));
    EXPECT_EQ(slot, 0u);
    ASSERT_TRUE(m_registry.Remove(mesh));
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    EXPECT_FALSE(m_registry.FindByUUID(mesh)->HasLoadedSlot);
    EXPECT_FALSE(m_registry.TryReadSlot(mesh, Managers::AssetType::MESH, &slot));
}

TEST_F(AssetRegistryTest, RetainedHierarchyRebindRequiresItsExactGenerationAndSlot)
{
    const auto mesh = MakeUUID(), hierarchy = MakeUUID();
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    AssetRecordSnapshot source = {}, retained = {};
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &source));
    ASSERT_TRUE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u));
    ASSERT_TRUE(m_registry.TryReadRecord(hierarchy, &retained));
    ASSERT_TRUE(m_registry.Remove(mesh));
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &source));
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u));
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000008u, &retained));
    EXPECT_FALSE(m_registry.FindByUUID(mesh)->HasLoadedSlot);
    ASSERT_TRUE(m_registry.Remove(hierarchy));
    ASSERT_TRUE(m_registry.RegisterLoaded(hierarchy, Managers::AssetType::MESH_HIERARCHY, {}, {}, 0x30000007u).IsOk());
    EXPECT_FALSE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u, &retained));
    EXPECT_FALSE(m_registry.FindByUUID(mesh)->HasLoadedSlot);
    ASSERT_TRUE(m_registry.TryReadRecord(hierarchy, &retained));
    ASSERT_TRUE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u, &retained));
    EXPECT_TRUE(m_registry.FindByUUID(mesh)->HasLoadedSlot);
    EXPECT_EQ(m_registry.FindByUUID(mesh)->SlotHandle, 4u);
    EXPECT_EQ(m_registry.RecordCount(), 2u);
}

TEST_F(AssetRegistryTest, PairedRebindRejectsEveryChangedSnapshotFieldWithoutPartialPublication)
{
    const auto mesh = MakeUUID(), hierarchy = MakeUUID();
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    AssetRecordSnapshot source = {}, retained = {};
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &source));
    ASSERT_TRUE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u));
    ASSERT_TRUE(m_registry.TryReadRecord(hierarchy, &retained));
    ASSERT_TRUE(m_registry.Remove(mesh));
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/mesh.zemesh");
    ASSERT_TRUE(m_registry.TryReadRecord(mesh, &source));
    using Change           = void (*)(AssetRecordSnapshot&);
    const Change changes[] = {
        [](AssetRecordSnapshot& snapshot) { ++snapshot.Handle.Index; },
        [](AssetRecordSnapshot& snapshot) { ++snapshot.Handle.Generation; },
        [](AssetRecordSnapshot& snapshot) { snapshot.Record.UUID = {}; },
        [](AssetRecordSnapshot& snapshot) { snapshot.Record.Type = Managers::AssetType::MATERIAL; },
        [](AssetRecordSnapshot& snapshot) { snapshot.Record.Path = P("/different.zemesh"); },
        [](AssetRecordSnapshot& snapshot) { snapshot.Record.State = AssetState::Unregistered; },
        [](AssetRecordSnapshot& snapshot) { snapshot.Record.HasLoadedSlot = !snapshot.Record.HasLoadedSlot; },
        [](AssetRecordSnapshot& snapshot) { ++snapshot.Record.SlotHandle; },
        [](AssetRecordSnapshot& snapshot) { ++snapshot.Record.Meta.SourceHash; },
        [](AssetRecordSnapshot& snapshot) { snapshot.Record.Meta.HasImportSettingsHash = !snapshot.Record.Meta.HasImportSettingsHash; },
        [](AssetRecordSnapshot& snapshot) { ++snapshot.Record.Meta.ImportSettingsHash[0]; },
    };
    for (size_t i = 0; i < std::size(changes); ++i)
    {
        SCOPED_TRACE(i);
        auto changed_mesh = source, changed_hierarchy = retained;
        changes[i](changed_mesh);
        changes[i](changed_hierarchy);
        EXPECT_FALSE(m_registry.TryBindLoadedMesh(changed_mesh, hierarchy, 4u, 0x30000007u, &retained));
        EXPECT_FALSE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u, &changed_hierarchy));
        EXPECT_FALSE(m_registry.FindByUUID(mesh)->HasLoadedSlot);
        EXPECT_EQ(m_registry.RecordCount(), 2u);
    }
    EXPECT_TRUE(m_registry.TryBindLoadedMesh(source, hierarchy, 4u, 0x30000007u, &retained));
}

// Test 2 — VFSPath lookup returns correct record
TEST_F(AssetRegistryTest, PathLookupReturnsCorrectRecord)
{
    uuids::uuid             uuid = MakeUUID();
    Core::VFS::VFSPath      path = P("/project/textures/diffuse.png");
    Core::VFS::MetaFileData meta{};
    meta.AssetUUID = uuid;
    m_registry.Register(uuid, Managers::AssetType::TEXTURE, path, meta);

    const AssetRecord* rec = m_registry.FindByPath(path);
    ASSERT_NE(rec, nullptr);
    EXPECT_EQ(rec->UUID, uuid);
    EXPECT_EQ(rec->Type, Managers::AssetType::TEXTURE);

    AssetRecordSnapshot snapshot = {};
    ASSERT_TRUE(m_registry.TryReadRecordByPath(path, &snapshot));
    EXPECT_EQ(snapshot.Record.UUID, uuid);
    EXPECT_EQ(snapshot.Record.Path, path);
}

// Test 3 — Type query returns only matching records
TEST_F(AssetRegistryTest, TypeQueryReturnsOnlyMatchingType)
{
    for (int i = 0; i < 2; ++i)
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "/p/mesh%d.glb", i);
        Reg(m_registry, MakeUUID(), Managers::AssetType::MESH, buf);
    }
    Reg(m_registry, MakeUUID(), Managers::AssetType::TEXTURE, "/p/tex.png");

    AssetRegistry::QueryResult meshes = m_registry.Query({.Type = Managers::AssetType::MESH}, &m_manager.MainArena);
    EXPECT_EQ(meshes.Count, 2u);

    AssetRegistry::QueryResult textures = m_registry.Query({.Type = Managers::AssetType::TEXTURE}, &m_manager.MainArena);
    EXPECT_EQ(textures.Count, 1u);
}

// Test 4 — Dependency registration triggers hot-reload cascade
TEST_F(AssetRegistryTest, DependencyRegistrationTriggersHotReload)
{
    uuids::uuid mesh = MakeUUID(), mat = MakeUUID(), tex = MakeUUID();
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/p/mesh.glb");
    Reg(m_registry, mat, Managers::AssetType::MATERIAL, "/p/mat.glb");
    Reg(m_registry, tex, Managers::AssetType::TEXTURE, "/p/tex.png");

    // mesh → mat → tex
    ASSERT_TRUE(m_registry.AddDependency(mesh, mat));
    ASSERT_TRUE(m_registry.AddDependency(mat, tex));

    struct Capture
    {
        uuids::uuid data[16];
        uint32_t    count;
    };
    Capture cap{};
    m_registry.SetHotReloadCallback(&cap, [](void* ctx, std::span<const uuids::uuid> c) {
        auto* p  = static_cast<Capture*>(ctx);
        p->count = 0;
        for (auto& u : c)
            if (p->count < 16)
                p->data[p->count++] = u;
    });

    m_registry.OnAssetModified(P("/p/tex.png"));

    ASSERT_EQ(cap.count, 3u);
    EXPECT_EQ(cap.data[0], tex); // root first
    bool found_mat = false, found_mesh = false;
    for (uint32_t i = 1; i < cap.count; ++i)
    {
        if (cap.data[i] == mat)
            found_mat = true;
        if (cap.data[i] == mesh)
            found_mesh = true;
    }
    EXPECT_TRUE(found_mat);
    EXPECT_TRUE(found_mesh);
}

// Test 5 — Diamond dependency produces each node exactly once
TEST_F(AssetRegistryTest, CascadeDiamondNoDuplicates)
{
    uuids::uuid tex  = MakeUUID();
    uuids::uuid matA = MakeUUID();
    uuids::uuid matB = MakeUUID();
    uuids::uuid mesh = MakeUUID();

    Reg(m_registry, tex, Managers::AssetType::TEXTURE, "/p/tex.png");
    Reg(m_registry, matA, Managers::AssetType::MATERIAL, "/p/matA.glb");
    Reg(m_registry, matB, Managers::AssetType::MATERIAL, "/p/matB.glb");
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/p/mesh.glb");

    m_registry.AddDependency(matA, tex);
    m_registry.AddDependency(matB, tex);
    m_registry.AddDependency(mesh, matA);
    m_registry.AddDependency(mesh, matB);

    struct Capture
    {
        uuids::uuid data[16];
        uint32_t    count;
    };
    Capture cap{};
    m_registry.SetHotReloadCallback(&cap, [](void* ctx, std::span<const uuids::uuid> c) {
        auto* p  = static_cast<Capture*>(ctx);
        p->count = 0;
        for (auto& u : c)
            if (p->count < 16)
                p->data[p->count++] = u;
    });

    m_registry.OnAssetModified(P("/p/tex.png"));

    ASSERT_EQ(cap.count, 4u);
    // No duplicates
    for (uint32_t i = 0; i < cap.count; ++i)
        for (uint32_t j = i + 1; j < cap.count; ++j)
            EXPECT_NE(cap.data[i], cap.data[j]);
}

// Test 6 — Duplicate registration returns correct error codes
TEST_F(AssetRegistryTest, DuplicateRegistrationFails)
{
    uuids::uuid uuid = MakeUUID();
    Reg(m_registry, uuid, Managers::AssetType::MESH, "/p/mesh.glb");

    // Same UUID, different path
    Core::VFS::MetaFileData meta{};
    meta.AssetUUID = uuid;
    auto r2        = m_registry.Register(uuid, Managers::AssetType::MESH, P("/p/other.glb"), meta);
    EXPECT_FALSE(r2.IsOk());
    EXPECT_EQ(r2.Error, RegisterError::DuplicateUUID);

    // Same path, different UUID
    uuids::uuid             uuid2 = MakeUUID();
    Core::VFS::MetaFileData meta2{};
    meta2.AssetUUID = uuid2;
    auto r3         = m_registry.Register(uuid2, Managers::AssetType::MESH, P("/p/mesh.glb"), meta2);
    EXPECT_FALSE(r3.IsOk());
    EXPECT_EQ(r3.Error, RegisterError::DuplicatePath);

    EXPECT_EQ(m_registry.RecordCount(), 1u);
}

// Test 7 — Remove purges all indices and dependency edges
TEST_F(AssetRegistryTest, RemovePurgesAllIndices)
{
    uuids::uuid mesh = MakeUUID(), mat = MakeUUID();
    Reg(m_registry, mesh, Managers::AssetType::MESH, "/p/mesh.glb");
    Reg(m_registry, mat, Managers::AssetType::MATERIAL, "/p/mat.glb");
    m_registry.AddDependency(mesh, mat);

    EXPECT_EQ(m_registry.RecordCount(), 2u);
    EXPECT_EQ(m_registry.EdgeCount(), 1u);

    m_registry.Remove(mat);

    EXPECT_EQ(m_registry.RecordCount(), 1u);
    EXPECT_EQ(m_registry.EdgeCount(), 0u);
    EXPECT_EQ(m_registry.FindByUUID(mat), nullptr);
    EXPECT_EQ(m_registry.FindByPath(P("/p/mat.glb")), nullptr);

    auto mats = m_registry.Query({.Type = Managers::AssetType::MATERIAL}, &m_manager.MainArena);
    EXPECT_EQ(mats.Count, 0u);
}

// Test 8 — Query by name substring
TEST_F(AssetRegistryTest, QueryByNameSubstring)
{
    Reg(m_registry, MakeUUID(), Managers::AssetType::MESH, "/p/tank_body.glb");
    Reg(m_registry, MakeUUID(), Managers::AssetType::MESH, "/p/tank_turret.glb");
    Reg(m_registry, MakeUUID(), Managers::AssetType::MESH, "/p/jeep.glb");
    Reg(m_registry, MakeUUID(), Managers::AssetType::TEXTURE, "/p/tank_albedo.png");

    auto all_tank = m_registry.Query({.NameLike = "tank"}, &m_manager.MainArena);
    EXPECT_EQ(all_tank.Count, 3u);

    auto mesh_tank = m_registry.Query({.Type = Managers::AssetType::MESH, .NameLike = "tank"}, &m_manager.MainArena);
    EXPECT_EQ(mesh_tank.Count, 2u);

    auto none = m_registry.Query({.NameLike = "helicopter"}, &m_manager.MainArena);
    EXPECT_EQ(none.Count, 0u);
}

// Test 9 — Query by extension (case-insensitive)
TEST_F(AssetRegistryTest, QueryByExtension)
{
    Reg(m_registry, MakeUUID(), Managers::AssetType::MESH, "/p/a.glb");
    Reg(m_registry, MakeUUID(), Managers::AssetType::MESH, "/p/b.gltf");
    Reg(m_registry, MakeUUID(), Managers::AssetType::TEXTURE, "/p/c.png");
    Reg(m_registry, MakeUUID(), Managers::AssetType::TEXTURE, "/p/d.PNG");

    EXPECT_EQ(m_registry.Query({.Ext = ".glb"}, &m_manager.MainArena).Count, 1u);
    EXPECT_EQ(m_registry.Query({.Ext = ".gltf"}, &m_manager.MainArena).Count, 1u);
    EXPECT_EQ(m_registry.Query({.Ext = ".png"}, &m_manager.MainArena).Count, 2u); // case-insensitive
}

// Test 10 — State transitions propagate; cascade marks all dependents Stale
TEST_F(AssetRegistryTest, StateTransitionAndCascadeMarksStale)
{
    uuids::uuid tex = MakeUUID(), mat = MakeUUID();
    Reg(m_registry, tex, Managers::AssetType::TEXTURE, "/p/tex.png");
    Reg(m_registry, mat, Managers::AssetType::MATERIAL, "/p/mat.glb");
    m_registry.AddDependency(mat, tex);

    EXPECT_EQ(m_registry.FindByUUID(tex)->State, AssetState::Registered);
    EXPECT_EQ(m_registry.FindByUUID(mat)->State, AssetState::Registered);

    m_registry.SetState(tex, AssetState::Loaded);
    m_registry.SetState(mat, AssetState::Loaded);

    int cb_count = 0;
    m_registry.SetHotReloadCallback(&cb_count, [](void* ctx, std::span<const uuids::uuid>) { ++(*static_cast<int*>(ctx)); });

    m_registry.OnAssetModified(P("/p/tex.png"));
    EXPECT_EQ(cb_count, 1);

    EXPECT_EQ(m_registry.FindByUUID(tex)->State, AssetState::Stale);
    EXPECT_EQ(m_registry.FindByUUID(mat)->State, AssetState::Stale);
}

// InferTypeFromExtension — texture pipeline redesign: TextureImporter claims 8 raster
// formats (png/jpg/jpeg/bmp/tga/gif/psd/pic); this must classify all of them (plus the
// pre-existing hdr/exr/ktx/ktx2) as TEXTURE, or a file gets silently misrouted as MESH
// (AssetRegistry.cpp's fallback default) and hits type-confused handle access downstream.
TEST_F(AssetRegistryTest, InferTypeFromExtensionRecognizesAllRasterFormats)
{
    const char* texture_exts[] = {"/a.png", "/a.jpg", "/a.jpeg", "/a.bmp", "/a.tga", "/a.gif", "/a.psd", "/a.pic", "/a.hdr", "/a.exr", "/a.ktx", "/a.ktx2"};
    for (const char* p : texture_exts)
        EXPECT_EQ(AssetRegistry::InferTypeFromExtension(P(p)), Managers::AssetType::TEXTURE) << p;

    EXPECT_EQ(AssetRegistry::InferTypeFromExtension(P("/a.zematerial")), Managers::AssetType::MATERIAL);
    EXPECT_EQ(AssetRegistry::InferTypeFromExtension(P("/a.zemesh")), Managers::AssetType::MESH);
}

// OnRemoved callback — fired by OnAssetDeleted, the trigger RenderResourceManager::ReleaseTexture
// is wired to for AssetType::TEXTURE. Mirrors OnStaleFiredByOnAssetModified's pattern.
TEST_F(AssetRegistryTest, OnAssetDeletedFiresRemovedCallbackWithType)
{
    struct Ctx
    {
        uuids::uuid         uuid;
        Managers::AssetType type  = Managers::AssetType::MESH;
        int                 count = 0;
    };
    Ctx ctx{};

    m_registry.SetOnRemovedCallback(&ctx, [](void* raw, const uuids::uuid& uuid, Managers::AssetType type) {
        auto* c = static_cast<Ctx*>(raw);
        c->uuid = uuid;
        c->type = type;
        c->count++;
    });

    uuids::uuid uuid = MakeUUID();
    Reg(m_registry, uuid, Managers::AssetType::TEXTURE, "/p/removed.png");

    m_registry.OnAssetDeleted(P("/p/removed.png"));

    EXPECT_EQ(ctx.count, 1);
    EXPECT_EQ(ctx.uuid, uuid);
    EXPECT_EQ(ctx.type, Managers::AssetType::TEXTURE);
    EXPECT_EQ(m_registry.FindByUUID(uuid), nullptr) << "root record must be removed";
}

TEST_F(AssetRegistryTest, AdditionalListenersReceiveEventsWithoutReplacingPrimaryHandlers)
{
    struct Counts
    {
        int Ready   = 0;
        int Stale   = 0;
        int Removed = 0;
    } primary{}, listener{};

    m_registry.SetOnReadyCallback(&primary, [](void* context, const uuids::uuid&, Managers::AssetHandle) { ++static_cast<Counts*>(context)->Ready; });
    m_registry.SetOnStaleCallback(&primary, [](void* context, const uuids::uuid&) { ++static_cast<Counts*>(context)->Stale; });
    m_registry.SetOnRemovedCallback(&primary, [](void* context, const uuids::uuid&, Managers::AssetType) { ++static_cast<Counts*>(context)->Removed; });
    ASSERT_TRUE(m_registry.AddOnReadyListener(&listener, [](void* context, const uuids::uuid&, Managers::AssetHandle) { ++static_cast<Counts*>(context)->Ready; }));
    ASSERT_TRUE(m_registry.AddOnStaleListener(&listener, [](void* context, const uuids::uuid&) { ++static_cast<Counts*>(context)->Stale; }));
    ASSERT_TRUE(m_registry.AddOnRemovedListener(&listener, [](void* context, const uuids::uuid&, Managers::AssetType) { ++static_cast<Counts*>(context)->Removed; }));

    const uuids::uuid id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::TEXTURE, "/p/listener.png");
    ASSERT_TRUE(m_registry.SetState(id, AssetState::Loaded));
    m_registry.MarkStale(id);
    m_registry.OnAssetDeleted(P("/p/listener.png"));

    EXPECT_EQ(primary.Ready, 1);
    EXPECT_EQ(primary.Stale, 1);
    EXPECT_EQ(primary.Removed, 1);
    EXPECT_EQ(listener.Ready, 1);
    EXPECT_EQ(listener.Stale, 1);
    EXPECT_EQ(listener.Removed, 1);
}

TEST_F(AssetRegistryTest, ListenerDeduplicationSurvivesAnEarlierEmptySlot)
{
    int        first = 0, second = 0;
    const auto ready   = +[](void* context, const uuids::uuid&, Managers::AssetHandle) { ++*static_cast<int*>(context); };
    const auto stale   = +[](void* context, const uuids::uuid&) { ++*static_cast<int*>(context); };
    const auto removed = +[](void* context, const uuids::uuid&, Managers::AssetType) { ++*static_cast<int*>(context); };
    ASSERT_TRUE(m_registry.AddOnReadyListener(&first, ready));
    ASSERT_TRUE(m_registry.AddOnReadyListener(&second, ready));
    ASSERT_TRUE(m_registry.RemoveOnReadyListener(&first, ready));
    ASSERT_TRUE(m_registry.AddOnReadyListener(&second, ready));
    ASSERT_TRUE(m_registry.AddOnStaleListener(&first, stale));
    ASSERT_TRUE(m_registry.AddOnStaleListener(&second, stale));
    ASSERT_TRUE(m_registry.RemoveOnStaleListener(&first, stale));
    ASSERT_TRUE(m_registry.AddOnStaleListener(&second, stale));
    ASSERT_TRUE(m_registry.AddOnRemovedListener(&first, removed));
    ASSERT_TRUE(m_registry.AddOnRemovedListener(&second, removed));
    ASSERT_TRUE(m_registry.RemoveOnRemovedListener(&first, removed));
    ASSERT_TRUE(m_registry.AddOnRemovedListener(&second, removed));

    const auto id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::TEXTURE, "/p/listener.png");
    ASSERT_TRUE(m_registry.SetState(id, AssetState::Loaded));
    m_registry.MarkStale(id);
    m_registry.OnAssetDeleted(P("/p/listener.png"));
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 3);
}

TEST_F(AssetRegistryTest, RemovingAnObserverWaitsForInFlightDelivery)
{
    struct Observer
    {
        std::promise<void>       Entered{};
        std::shared_future<void> Resume{};
        uint32_t                 Calls = 0;
    } observer{};
    std::promise<void> resume{};
    observer.Resume     = resume.get_future().share();
    auto       entered  = observer.Entered.get_future();
    const auto callback = +[](void* context, const uuids::uuid&) {
        auto& capture = *static_cast<Observer*>(context);
        ++capture.Calls;
        capture.Entered.set_value();
        capture.Resume.wait();
    };
    ASSERT_TRUE(m_registry.AddOnStaleListener(&observer, callback));
    const auto id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::TEXTURE, "/p/listener.png");
    std::thread delivery([&] { m_registry.MarkStale(id); });
    EXPECT_EQ(entered.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    std::promise<void> removing{};
    auto               started = removing.get_future();
    auto               removed = std::async(std::launch::async, [&] {
        removing.set_value();
        return m_registry.RemoveOnStaleListener(&observer, callback);
    });
    started.wait();
    EXPECT_EQ(removed.wait_for(std::chrono::milliseconds(25)), std::future_status::timeout);
    resume.set_value();
    delivery.join();
    EXPECT_TRUE(removed.get());
    m_registry.MarkStale(id);
    EXPECT_EQ(observer.Calls, 1u);
}

TEST_F(AssetRegistryTest, ObserversCanUnsubscribeDuringDelivery)
{
    struct Observer
    {
        AssetRegistry* Registry;
        uint32_t       Calls = 0;
        static void    OnStale(void* context, const uuids::uuid&)
        {
            auto& capture = *static_cast<Observer*>(context);
            ++capture.Calls;
            EXPECT_TRUE(capture.Registry->RemoveOnStaleListener(context, &OnStale));
        }
    } observer{&m_registry};
    ASSERT_TRUE(m_registry.AddOnStaleListener(&observer, &Observer::OnStale));
    const auto id = MakeUUID();
    Reg(m_registry, id, Managers::AssetType::TEXTURE, "/p/listener.png");
    m_registry.MarkStale(id);
    m_registry.MarkStale(id);
    EXPECT_EQ(observer.Calls, 1u);
}

// Test 11 — Registry initialises within the AssetManager budget (100 MB).
// Regression guard: AssetRecord was once ~7 KB (full MetaFileData embedded),
// making 4096 slots cost ~27 MB. Now AssetMetaSnapshot keeps it ~1.2 KB
// per record (~5 MB total). This test fails if AssetRecord grows beyond budget.
TEST(AssetRegistryBudget, InitialisesWithinAssetManagerBudget)
{
    constexpr uint64_t ASSET_MANAGER_BUDGET = ZMega(100);

    MemoryManager      mgr;
    mgr.Initialize(ASSET_MANAGER_BUDGET, {});

    // Carve the same sub-arenas AssetManager::Initialize carves (20 + 78 = 98 MB).
    ArenaAllocator thread_local_arena{};
    ArenaAllocator asset_arena{};
    mgr.MainArena.CreateSubArena(ZMega(20), &thread_local_arena);
    mgr.MainArena.CreateSubArena(ZMega(78), &asset_arena);

    AssetRegistry registry;
    registry.Initialize(&asset_arena);

    EXPECT_EQ(registry.RecordCount(), 0u);

    // Verify headroom: the remaining 2 MB in the parent arena must still be allocatable.
    // If registry had overflowed its 78 MB sub-arena, CreateSubArena would have asserted
    // before reaching this line.
    ArenaAllocator headroom{};
    mgr.MainArena.CreateSubArena(ZMega(2), &headroom);

    mgr.Shutdown();
}

// Test 12 — REMOVED.
// OverflowTriggersAssertion used EXPECT_DEATH, but on macOS the crash handler pumps
// the Cocoa run loop waiting for a GUI dialog that never appears in CI (headless).
// This caused the child process to hang indefinitely on the release CI build.
// Budget enforcement is already validated by InitialisesWithinAssetManagerBudget:
// if the registry overflows its sub-arena, CreateSubArena asserts and that test
// itself fails — which CI reports as a test failure.
