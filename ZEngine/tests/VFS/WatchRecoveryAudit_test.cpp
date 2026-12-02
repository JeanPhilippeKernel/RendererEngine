#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSDiskBackend.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Core/VFS/WatchRecoveryAudit.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include "../TemporaryDirectory.h"

using ZEngine::Core::Memory::MemoryManager;
using ZEngine::Core::VFS::AssetRecordSnapshot;
using ZEngine::Core::VFS::AssetRegistry;
using ZEngine::Core::VFS::AssetState;
using ZEngine::Core::VFS::MetaFileData;
using ZEngine::Core::VFS::MetaFileIO;
using ZEngine::Core::VFS::VFSContext;
using ZEngine::Core::VFS::VFSError;
using ZEngine::Core::VFS::VFSMemoryBackend;
using ZEngine::Core::VFS::VFSPath;
using ZEngine::Core::VFS::VFSProjectInventoryRoot;
using ZEngine::Core::VFS::VFSReadRootLease;
using ZEngine::Core::VFS::VFSRecoveryWatchPath;
using ZEngine::Core::VFS::VFSRelativePath;
using ZEngine::Core::VFS::VFSRootEntry;
using ZEngine::Core::VFS::WatchRecoveryAudit;
using ZEngine::Core::VFS::WatchRecoveryCandidate;
using ZEngine::Core::VFS::WatchRecoveryDifference;
using ZEngine::Core::VFS::WatchRecoveryPlanWorkspace;
using ZEngine::Core::VFS::WatchRecoveryTree;

namespace
{
    VFSPath Path(const char* value)
    {
        return VFSPath::Parse(value).Value();
    }
    uuids::uuid Id(const char* value)
    {
        return *uuids::uuid::from_string(value);
    }
    struct UnstableVFS : VFSContext
    {
        VFSPath                                                      Unstable         = {};
        VFSPath                                                      MutateOnOpen     = {};
        AssetRegistry*                                               RegistryToMutate = nullptr;
        uuids::uuid                                                  MutatedId        = {};
        bool                                                         Mutated          = false;
        VFSMemoryBackend*                                            ReplaceBackend   = nullptr;
        VFSPath                                                      ReplacePath      = {};
        uint32_t                                                     SourceOpens      = 0;
        ZEngine::Core::VFS::VFSResult<ZEngine::Core::VFS::IVFSFile*> Open(const VFSPath& path, ZEngine::Core::VFS::VFSOpenFlags flags) override
        {
            if (!Mutated && RegistryToMutate && path == MutateOnOpen)
            {
                Mutated = true;
                (void) RegistryToMutate->SetState(MutatedId, AssetState::Loaded);
            }
            if (ReplaceBackend && path == ReplacePath && ++SourceOpens == 2)
            {
                const uint8_t replacement[] = {1, 2, 3};
                (void) ReplaceBackend->Remove(path);
                (void) ReplaceBackend->WriteFile(path, {replacement, sizeof(replacement)});
            }
            return VFSContext::Open(path, flags);
        }
        ZEngine::Core::VFS::VFSResult<ZEngine::Core::VFS::VFSFileStat> Stat(const VFSPath& path) override
        {
            auto result = VFSContext::Stat(path);
            if (result.Succeeded() && path == Unstable)
            {
                ++result.Value().MTimeNs;
            }
            return result;
        }
    };
} // namespace

TEST(WatchRecoveryTreeTest, EnumeratesNewAndRenamedFilesWithoutTraversingGeneratedCache)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(1), 64).Succeeded());
    ASSERT_TRUE(backend.CreateDir(Path("/Assets/nested")).Succeeded());
    ASSERT_TRUE(backend.CreateDir(Path("/.zodiacengine/cache")).Succeeded());
    const uint8_t bytes[] = {1, 2};
    ASSERT_TRUE(backend.WriteFile(Path("/Assets/old.png"), bytes).Succeeded());
    ASSERT_TRUE(backend.Rename(Path("/Assets/old.png"), Path("/Assets/renamed.png")).Succeeded());
    ASSERT_TRUE(backend.WriteFile(Path("/Assets/nested/new.png"), bytes).Succeeded());
    ASSERT_TRUE(backend.WriteFile(Path("/.zodiacengine/cache/generated.png"), bytes).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    VFSReadRootLease root = {};
    ASSERT_TRUE(vfs.AcquireReadRoot(VFSPath::Root(), &root).Succeeded());
    std::array<VFSRootEntry, 8>   entries  = {};
    std::array<uint8_t, ZKilo(4)> scratch  = {};
    const auto                    excluded = VFSRelativePath::Parse(".zodiacengine").Value();
    WatchRecoveryTree             tree     = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}, &excluded).Succeeded());
    EXPECT_EQ(tree.Step(0).Error(), VFSError::InvalidPath);
    EXPECT_EQ(tree.GetState(), WatchRecoveryTree::State::Running);
    EXPECT_TRUE(tree.Entries().empty());
    while (tree.GetState() == WatchRecoveryTree::State::Running)
    {
        ASSERT_TRUE(tree.Step(1).Succeeded());
    }
    ASSERT_EQ(tree.GetState(), WatchRecoveryTree::State::Complete);
    ASSERT_EQ(tree.Entries().size(), 4u);
    const auto contains = [&](const char* path) {
        const auto target = VFSRelativePath::Parse(path).Value();
        return std::any_of(tree.Entries().begin(), tree.Entries().end(), [&](const VFSRootEntry& entry) { return entry.Path == target && entry.Identity.IsValid(); });
    };
    EXPECT_TRUE(contains("Assets"));
    EXPECT_TRUE(contains("Assets/nested"));
    EXPECT_TRUE(contains("Assets/renamed.png"));
    EXPECT_TRUE(contains("Assets/nested/new.png"));
    EXPECT_FALSE(contains("Assets/old.png"));
    EXPECT_FALSE(contains(".zodiacengine/cache/generated.png"));
    tree.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, ProjectInventoryPinsMountsAndExcludesShadowedSubtrees)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend project = {};
    VFSMemoryBackend engine  = {};
    VFSMemoryBackend cache   = {};
    ASSERT_TRUE(project.InitializeOwned(ZMega(1), 64).Succeeded());
    ASSERT_TRUE(engine.InitializeOwned(ZMega(1), 64).Succeeded());
    ASSERT_TRUE(cache.InitializeOwned(ZMega(1), 64).Succeeded());
    ASSERT_TRUE(project.CreateDir(Path("/Assets")).Succeeded());
    ASSERT_TRUE(project.CreateDir(Path("/ZodiacEngine")).Succeeded());
    ASSERT_TRUE(project.CreateDir(Path("/cache/pso")).Succeeded());
    ASSERT_TRUE(project.CreateDir(Path("/.zodiacengine")).Succeeded());
    const uint8_t bytes[] = {1};
    ASSERT_TRUE(project.WriteFile(Path("/Assets/visible.png"), bytes).Succeeded());
    ASSERT_TRUE(project.WriteFile(Path("/ZodiacEngine/masked.png"), bytes).Succeeded());
    ASSERT_TRUE(project.WriteFile(Path("/cache/pso/masked.png"), bytes).Succeeded());
    ASSERT_TRUE(project.WriteFile(Path("/cache/visible.png"), bytes).Succeeded());
    ASSERT_TRUE(project.WriteFile(Path("/.zodiacengine/generated.png"), bytes).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&project, VFSPath::Root(), 0).Succeeded());
    ASSERT_TRUE(vfs.Mount(&engine, Path("/ZodiacEngine"), 1).Succeeded());
    ASSERT_TRUE(vfs.Mount(&cache, Path("/cache/pso"), 1).Succeeded());
    VFSReadRootLease ordinary = {};
    EXPECT_EQ(vfs.AcquireReadRoot(VFSPath::Root(), &ordinary).Error(), VFSError::Unsupported);

    VFSProjectInventoryRoot        root    = {};
    std::array<VFSRelativePath, 2> shadows = {VFSRelativePath::Parse("sentinel").Value(), {}};
    EXPECT_EQ(vfs.AcquireProjectInventoryRoot(&engine, &root, shadows).Error(), VFSError::Unsupported);
    EXPECT_EQ(vfs.AcquireProjectInventoryRoot(&project, &root, {shadows.data(), 1}).Error(), VFSError::SizeLimitExceeded);
    EXPECT_EQ(shadows[0], VFSRelativePath::Parse("sentinel").Value());
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &root, shadows).Succeeded());
    EXPECT_EQ(vfs.Unmount(Path("/ZodiacEngine")).Error(), VFSError::AlreadyExists);
    EXPECT_TRUE(root.IsShadowed(VFSRelativePath::Parse("ZodiacEngine/masked.png").Value()));
    EXPECT_TRUE(root.IsShadowed(VFSRelativePath::Parse("cache/pso/masked.png").Value()));
    EXPECT_FALSE(root.IsShadowed(VFSRelativePath::Parse("cache/visible.png").Value()));
    EXPECT_FALSE(root.IsShadowed(VFSRelativePath::Parse("ZodiacEngine2/visible.png").Value()));

    std::array<VFSRootEntry, 16>  entries  = {};
    std::array<uint8_t, ZKilo(4)> scratch  = {};
    const auto                    excluded = VFSRelativePath::Parse(".zodiacengine").Value();
    WatchRecoveryTree             tree     = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}, &excluded).Succeeded());
    while (tree.GetState() == WatchRecoveryTree::State::Running)
    {
        ASSERT_TRUE(tree.Step(1).Succeeded());
    }
    const auto has_path = [&](const char* path) {
        const auto expected = VFSRelativePath::Parse(path).Value();
        return std::any_of(tree.Entries().begin(), tree.Entries().end(), [&](const VFSRootEntry& entry) { return entry.Path == expected; });
    };
    EXPECT_TRUE(has_path("Assets/visible.png"));
    EXPECT_TRUE(has_path("cache/visible.png"));
    EXPECT_FALSE(has_path("ZodiacEngine/masked.png"));
    EXPECT_FALSE(has_path("cache/pso/masked.png"));
    EXPECT_FALSE(has_path(".zodiacengine/generated.png"));
    VFSRootEntry shadowed = {};
    shadowed.Path         = VFSRelativePath::Parse("ZodiacEngine/masked.png").Value();
    EXPECT_EQ(ZEngine::Core::VFS::InspectWatchRecoverySidecar(root, shadowed, {scratch.data(), scratch.size()}).Error(), VFSError::PermissionDenied);

    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const auto   visible_id = Id("50000000-0000-4000-8000-000000000001");
    const auto   shadow_id  = Id("50000000-0000-4000-8000-000000000002");
    MetaFileData meta       = {};
    meta.AssetUUID          = visible_id;
    ASSERT_TRUE(registry.Register(visible_id, ZEngine::Managers::AssetType::TEXTURE, Path("/Assets/visible.png"), meta).IsOk());
    meta.AssetUUID = shadow_id;
    ASSERT_TRUE(registry.Register(shadow_id, ZEngine::Managers::AssetType::TEXTURE, Path("/ZodiacEngine/masked.png"), meta).IsOk());
    std::array<AssetRecordSnapshot, 2>             snapshots    = {};
    std::array<WatchRecoveryAudit::Observation, 2> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, snapshots, observations, 1024));
    ASSERT_TRUE(audit.Step(2));
    std::array<uint32_t, 16>                tree_order   = {};
    std::array<uint32_t, 2>                 record_order = {};
    std::array<WatchRecoveryDifference, 18> differences  = {};
    const auto                              compared     = ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, snapshots, observations, tree_order, record_order, differences);
    ASSERT_TRUE(compared.Succeeded());
    bool saw_visible = false;
    for (size_t i = 0; i < compared.Value(); ++i)
    {
        if (differences[i].RecordIndex != UINT32_MAX)
        {
            EXPECT_NE(snapshots[differences[i].RecordIndex].Record.UUID, shadow_id);
            saw_visible |= snapshots[differences[i].RecordIndex].Record.UUID == visible_id;
        }
    }
    EXPECT_TRUE(saw_visible);
    root.Reset();
    EXPECT_TRUE(tree.Entries().empty());
    EXPECT_EQ(ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, snapshots, observations, tree_order, record_order, differences).Error(), VFSError::InvalidPath);
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &root, shadows).Succeeded());
    EXPECT_TRUE(tree.Entries().empty());
    EXPECT_EQ(ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, snapshots, observations, tree_order, record_order, differences).Error(), VFSError::InvalidPath);
    tree.Reset();
    root.Reset();
    EXPECT_TRUE(vfs.Unmount(Path("/ZodiacEngine")).Succeeded());
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, RefusesReplacedDirectoryAndCapacityExhaustion)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(1), 64).Succeeded());
    ASSERT_TRUE(backend.CreateDir(Path("/assets")).Succeeded());
    const uint8_t bytes[] = {1};
    ASSERT_TRUE(backend.WriteFile(Path("/assets/first.png"), bytes).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    VFSReadRootLease root = {};
    ASSERT_TRUE(vfs.AcquireReadRoot(VFSPath::Root(), &root).Succeeded());
    std::array<VFSRootEntry, 4>   entries = {};
    std::array<uint8_t, ZKilo(4)> scratch = {};
    WatchRecoveryTree             tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(2).Succeeded());
    ASSERT_EQ(tree.GetState(), WatchRecoveryTree::State::Complete);
    ASSERT_EQ(tree.Entries().size(), 2u);
    tree.Reset();
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    EXPECT_EQ(tree.GetState(), WatchRecoveryTree::State::Running);
    ASSERT_TRUE(backend.Rename(Path("/assets"), Path("/moved")).Succeeded());
    ASSERT_TRUE(backend.CreateDir(Path("/assets")).Succeeded());
    EXPECT_EQ(tree.Step(1).Error(), VFSError::Corrupted);
    EXPECT_EQ(tree.GetState(), WatchRecoveryTree::State::Failed);
    EXPECT_TRUE(tree.Entries().empty());
    tree.Reset();
    ASSERT_TRUE(tree.Begin(root, {entries.data(), 1}, {scratch.data(), scratch.size()}).Succeeded());
    EXPECT_EQ(tree.Step(1).Error(), VFSError::SizeLimitExceeded);
    EXPECT_TRUE(tree.Entries().empty());
    tree.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, ProjectInventoryKeepsItsOriginalDiskRootAfterPathReplacement)
{
    ZEngine::Tests::TemporaryDirectory directory = {};
    std::error_code                    error     = {};
    ASSERT_TRUE(directory.Create("zengine_project_inventory", error));
    const auto project_path = directory.Path() / "project";
    const auto moved_path   = directory.Path() / "original";
    ASSERT_TRUE(std::filesystem::create_directory(project_path, error));
    ASSERT_FALSE(error);
    {
        std::ofstream file(project_path / "original.png");
        file << "original";
    }
    MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    ZEngine::Core::VFS::VFSDiskBackend project = {};
    const auto                         native  = project_path.generic_u8string();
    project.Initialize(reinterpret_cast<const char*>(native.c_str()), ZEngine::Core::VFS::VFSBackendCaps::Read | ZEngine::Core::VFS::VFSBackendCaps::List, &memory.MainArena);
    VFSMemoryBackend engine = {};
    ASSERT_TRUE(engine.InitializeOwned(ZMega(1), 32).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&project, VFSPath::Root(), 0).Succeeded());
    ASSERT_TRUE(vfs.Mount(&engine, Path("/ZodiacEngine"), 1).Succeeded());
    VFSProjectInventoryRoot        root    = {};
    std::array<VFSRelativePath, 1> shadows = {};
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &root, shadows).Succeeded());

    std::filesystem::rename(project_path, moved_path, error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(std::filesystem::create_directory(project_path, error));
    ASSERT_FALSE(error);
    {
        std::ofstream file(project_path / "replacement.png");
        file << "replacement";
    }
    std::array<VFSRootEntry, 4>   entries = {};
    std::array<uint8_t, ZKilo(4)> scratch = {};
    WatchRecoveryTree             tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    ASSERT_EQ(tree.Entries().size(), 1u);
    EXPECT_EQ(tree.Entries()[0].Path, VFSRelativePath::Parse("original.png").Value());
    tree.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, RecoveryRejectsInventoryFromAnotherDirectoryOrAReplacedWatchPath)
{
    ZEngine::Tests::TemporaryDirectory directory = {};
    std::error_code                    error     = {};
    ASSERT_TRUE(directory.Create("zengine_recovery_watch_root", error));
    const auto project_path = directory.Path() / "project";
    const auto other_path   = directory.Path() / "other";
    const auto moved_path   = directory.Path() / "original";
    ASSERT_TRUE(std::filesystem::create_directory(project_path, error));
    ASSERT_FALSE(error);
    ASSERT_TRUE(std::filesystem::create_directory(other_path, error));
    ASSERT_FALSE(error);

    MemoryManager memory = {};
    memory.Initialize(ZMega(16), {});
    ZEngine::Core::VFS::VFSDiskBackend project = {}, other = {};
    const auto                         native       = project_path.generic_u8string();
    const auto                         other_native = other_path.generic_u8string();
    const auto                         caps         = ZEngine::Core::VFS::VFSBackendCaps::Read | ZEngine::Core::VFS::VFSBackendCaps::List;
    project.Initialize(reinterpret_cast<const char*>(native.c_str()), caps, &memory.MainArena);
    other.Initialize(reinterpret_cast<const char*>(other_native.c_str()), caps, &memory.MainArena);
    VFSContext vfs = {}, other_vfs = {};
    vfs.Initialize(&memory.MainArena);
    other_vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&project, VFSPath::Root(), 0).Succeeded());
    ASSERT_TRUE(other_vfs.Mount(&other, VFSPath::Root(), 0).Succeeded());
    VFSProjectInventoryRoot project_root = {}, other_root = {};
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &project_root, {}).Succeeded());
    ASSERT_TRUE(other_vfs.AcquireProjectInventoryRoot(&other, &other_root, {}).Succeeded());

    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    vfs.InitWatcher(reinterpret_cast<const char*>(native.c_str()), nullptr, nullptr, &registry);
    registry.MarkWatchRecoveryRequired();
    uint64_t observation = 0;
    ASSERT_TRUE(vfs.TryBeginWatchRecoveryObservation(&observation));
    VFSRecoveryWatchPath watch_path = {};
    EXPECT_FALSE(vfs.CaptureRecoveryWatchPath(0, &watch_path));
    ASSERT_TRUE(vfs.CaptureRecoveryWatchPath(observation, &watch_path));
    EXPECT_FALSE(vfs.CaptureRecoveryWatchPath(observation, &watch_path));
    bool        worker_succeeded = false;
    bool        worker_matches   = false;
    std::thread worker([&] {
        const auto matches = watch_path.MatchesInventory(project_root);
        worker_succeeded   = matches.Succeeded();
        worker_matches     = matches.Succeeded() && matches.Value();
    });
    worker.join();
    EXPECT_TRUE(worker_succeeded);
    EXPECT_TRUE(worker_matches);
    EXPECT_TRUE(vfs.IsRecoveryWatchPathCurrent(watch_path));
    const auto mismatch = watch_path.MatchesInventory(other_root);
    ASSERT_TRUE(mismatch.Succeeded());
    EXPECT_FALSE(mismatch.Value());

    std::filesystem::rename(project_path, moved_path, error);
    ASSERT_FALSE(error);
    EXPECT_EQ(watch_path.MatchesInventory(project_root).Error(), VFSError::NotFound);
    ASSERT_TRUE(std::filesystem::create_directory(project_path, error));
    ASSERT_FALSE(error);
    const auto replaced = watch_path.MatchesInventory(project_root);
    ASSERT_TRUE(replaced.Succeeded());
    EXPECT_FALSE(replaced.Value());
    registry.MarkWatchRecoveryRequired();
    EXPECT_FALSE(vfs.IsRecoveryWatchPathCurrent(watch_path));
    vfs.EndWatchDeferral(observation);
    watch_path.Reset();
    EXPECT_EQ(watch_path.MatchesInventory(project_root).Error(), VFSError::InvalidPath);
    project_root.Reset();
    other_root.Reset();
    vfs.Shutdown();
    other_vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, RefusesDirectoryModifiedBetweenVisitsOnDisk)
{
    ZEngine::Tests::TemporaryDirectory directory = {};
    std::error_code                    error     = {};
    ASSERT_TRUE(directory.Create("zengine_watch_tree", error));
    ASSERT_TRUE(std::filesystem::create_directory(directory.Path() / "assets", error));
    const auto before = std::filesystem::last_write_time(directory.Path() / "assets", error);
    ASSERT_FALSE(error);
    MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    ZEngine::Core::VFS::VFSDiskBackend backend = {};
    const auto                         native  = directory.Path().generic_u8string();
    backend.Initialize(reinterpret_cast<const char*>(native.c_str()), ZEngine::Core::VFS::VFSBackendCaps::Read, &memory.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    VFSReadRootLease root = {};
    ASSERT_TRUE(vfs.AcquireReadRoot(VFSPath::Root(), &root).Succeeded());
    std::array<VFSRootEntry, 4>   entries = {};
    std::array<uint8_t, ZKilo(4)> scratch = {};
    WatchRecoveryTree             tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(2).Succeeded());
    ASSERT_EQ(tree.GetState(), WatchRecoveryTree::State::Complete);
    ASSERT_EQ(tree.Entries().size(), 1u);
    tree.Reset();
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    ASSERT_EQ(tree.GetState(), WatchRecoveryTree::State::Running);
    {
        std::ofstream added(directory.Path() / "assets" / "new.png");
        ASSERT_TRUE(added.good());
        added << "new";
    }
    std::filesystem::last_write_time(directory.Path() / "assets", before + std::chrono::seconds(10), error);
    ASSERT_FALSE(error);
    EXPECT_EQ(tree.Step(1).Error(), VFSError::Corrupted);
    EXPECT_TRUE(tree.Entries().empty());
    tree.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, ComparesRegistryObservationsWithDiscoveredFiles)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(16), {});
    VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(1), 64).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const std::array paths      = {Path("/same.png"), Path("/changed.png"), Path("/old.png")};
    const std::array ids        = {Id("50000000-0000-4000-8000-000000000001"), Id("50000000-0000-4000-8000-000000000002"), Id("50000000-0000-4000-8000-000000000003")};
    const uint8_t    original[] = {1, 2, 3};
    for (size_t i = 0; i < paths.size(); ++i)
    {
        ASSERT_TRUE(backend.WriteFile(paths[i], original).Succeeded());
        const auto hash = MetaFileIO::ComputeHash(vfs, paths[i]);
        ASSERT_TRUE(hash.Succeeded());
        MetaFileData meta = {};
        meta.AssetUUID    = ids[i];
        meta.SourceHash   = hash.Value();
        ASSERT_EQ(ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
        ASSERT_TRUE(MetaFileIO::Write(vfs, paths[i], meta).Succeeded());
        ASSERT_TRUE(registry.Register(ids[i], ZEngine::Managers::AssetType::TEXTURE, paths[i], meta).IsOk());
    }
    std::array<AssetRecordSnapshot, 3>             snapshots    = {};
    std::array<WatchRecoveryAudit::Observation, 3> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, snapshots, observations, 1024));
    auto settings = MetaFileIO::Read(vfs, paths[0]);
    ASSERT_TRUE(settings.Succeeded());
    settings.Value().SettingsCount = 1;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(settings.Value().Settings[0].Key, sizeof(settings.Value().Settings[0].Key), "quality"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(settings.Value().Settings[0].Value, sizeof(settings.Value().Settings[0].Value), "high"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(MetaFileIO::Write(vfs, paths[0], settings.Value()).Succeeded());
    const uint8_t changed[] = {3, 2, 1};
    ASSERT_TRUE(backend.WriteFile(paths[1], changed).Succeeded());
    auto conflicting = MetaFileIO::Read(vfs, paths[1]);
    ASSERT_TRUE(conflicting.Succeeded());
    conflicting.Value().AssetUUID = ids[0];
    ASSERT_TRUE(MetaFileIO::Write(vfs, paths[1], conflicting.Value()).Succeeded());
    ASSERT_TRUE(backend.Rename(paths[2], Path("/renamed.png")).Succeeded());
    ASSERT_TRUE(backend.Rename(Path("/old.png.meta"), Path("/renamed.png.meta")).Succeeded());
    ASSERT_TRUE(backend.WriteFile(Path("/new.png"), original).Succeeded());
    ASSERT_TRUE(backend.WriteFile(Path("/notes.txt"), original).Succeeded());
    while (audit.GetState() == WatchRecoveryAudit::State::Running)
    {
        ASSERT_TRUE(audit.Step(2));
    }
    VFSReadRootLease root = {};
    ASSERT_TRUE(vfs.AcquireReadRoot(VFSPath::Root(), &root).Succeeded());
    std::array<VFSRootEntry, 16>  entries = {};
    std::array<uint8_t, ZKilo(4)> scratch = {};
    WatchRecoveryTree             tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    ASSERT_EQ(tree.GetState(), WatchRecoveryTree::State::Complete);
    std::array<uint32_t, 16>                tree_order   = {};
    std::array<uint32_t, 3>                 record_order = {};
    std::array<WatchRecoveryDifference, 20> differences  = {};
    const auto                              unrelated    = snapshots;
    EXPECT_EQ(ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, unrelated, observations, tree_order, record_order, differences).Error(), VFSError::InvalidPath);
    EXPECT_EQ(ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, snapshots, observations, tree_order, record_order, {differences.data(), 1}).Error(), VFSError::SizeLimitExceeded);
    const auto result = ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, snapshots, observations, tree_order, record_order, differences);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_EQ(result.Value(), 5u);
    const auto span              = std::span<const WatchRecoveryDifference>(differences.data(), result.Value());
    const auto record_difference = [&](const VFSPath& path) -> const WatchRecoveryDifference* {
        for (const auto& difference : span)
        {
            if (difference.RecordIndex != UINT32_MAX && snapshots[difference.RecordIndex].Record.Path == path)
            {
                return &difference;
            }
        }
        return nullptr;
    };
    const auto new_difference = [&](const char* path) {
        const auto expected = VFSRelativePath::Parse(path).Value();
        return std::any_of(span.begin(), span.end(), [&](const WatchRecoveryDifference& difference) { return difference.TreeIndex != UINT32_MAX && (difference.Flags & WatchRecoveryDifference::Unregistered) && tree.Entries()[difference.TreeIndex].Path == expected; });
    };
    ASSERT_NE(record_difference(paths[0]), nullptr);
    EXPECT_NE(record_difference(paths[0])->AuditFlags & WatchRecoveryAudit::MetadataChanged, 0u);
    EXPECT_NE(record_difference(paths[0])->Flags & WatchRecoveryDifference::MetadataUnverified, 0u);
    ASSERT_NE(record_difference(paths[1]), nullptr);
    EXPECT_NE(record_difference(paths[1])->AuditFlags & WatchRecoveryAudit::SourceChanged, 0u);
    EXPECT_NE(record_difference(paths[1])->Flags & WatchRecoveryDifference::IdentityConflict, 0u);
    ASSERT_NE(record_difference(paths[2]), nullptr);
    EXPECT_NE(record_difference(paths[2])->Flags & WatchRecoveryDifference::MissingFromTree, 0u);
    EXPECT_TRUE(new_difference("new.png"));
    EXPECT_TRUE(new_difference("renamed.png"));
    EXPECT_FALSE(new_difference("notes.txt"));
    const auto find_tree = [&](const char* path) -> const VFSRootEntry* {
        const auto expected = VFSRelativePath::Parse(path).Value();
        for (const auto& entry : tree.Entries())
        {
            if (entry.Path == expected)
            {
                return &entry;
            }
        }
        return nullptr;
    };
    const auto* renamed = find_tree("renamed.png");
    const auto* added   = find_tree("new.png");
    ASSERT_NE(renamed, nullptr);
    ASSERT_NE(added, nullptr);
    const auto identity = ZEngine::Core::VFS::InspectWatchRecoverySidecar(root, *renamed, {scratch.data(), scratch.size()});
    ASSERT_TRUE(identity.Succeeded());
    EXPECT_EQ(identity.Value().UUID, ids[2]);
    EXPECT_TRUE(identity.Value().HasSourceHash);
    const auto original_record = std::find_if(snapshots.begin(), snapshots.end(), [&](const AssetRecordSnapshot& record) { return record.Record.UUID == ids[2]; });
    ASSERT_NE(original_record, snapshots.end());
    ASSERT_TRUE(original_record->Record.Meta.HasImportSettingsHash);
    EXPECT_EQ(identity.Value().ImportSettingsHash, original_record->Record.Meta.ImportSettingsHash);
    EXPECT_EQ(ZEngine::Core::VFS::InspectWatchRecoverySidecar(root, *renamed, {scratch.data(), 1}).Error(), VFSError::SizeLimitExceeded);
    EXPECT_EQ(ZEngine::Core::VFS::InspectWatchRecoverySidecar(root, *added, {scratch.data(), scratch.size()}).Error(), VFSError::NotFound);
    const uint8_t invalid_meta[] = {'{', '}'};
    ASSERT_TRUE(backend.WriteFile(Path("/new.png.meta"), invalid_meta).Succeeded());
    EXPECT_EQ(ZEngine::Core::VFS::InspectWatchRecoverySidecar(root, *added, {scratch.data(), scratch.size()}).Error(), VFSError::Corrupted);
    const uint8_t replacement[] = {7, 8, 9, 10};
    ASSERT_TRUE(backend.WriteFile(Path("/renamed.png"), replacement).Succeeded());
    EXPECT_EQ(ZEngine::Core::VFS::InspectWatchRecoverySidecar(root, *renamed, {scratch.data(), scratch.size()}).Error(), VFSError::Corrupted);
    tree.Reset();
    EXPECT_EQ(ZEngine::Core::VFS::CompareWatchRecovery(tree, audit, snapshots, observations, tree_order, record_order, differences).Error(), VFSError::InvalidPath);
    audit.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, RecoveryPlanDetectsRenamesDuplicatesAndUnusableSidecars)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend project = {};
    ASSERT_TRUE(project.InitializeOwned(ZMega(1), 64).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&project, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const auto    renamed_id   = Id("60000000-0000-4000-8000-000000000001");
    const auto    kept_id      = Id("60000000-0000-4000-8000-000000000002");
    const auto    duplicate_id = Id("60000000-0000-4000-8000-000000000003");
    const auto    clean_id     = Id("60000000-0000-4000-8000-000000000004");
    const uint8_t original[]   = {1, 2, 3};
    const auto    write_source = [&](const char* name, const uuids::uuid& id) {
        const auto path = Path(name);
        if (project.WriteFile(path, original).Failed())
        {
            return false;
        }
        const auto hash = MetaFileIO::ComputeHash(vfs, path);
        if (hash.Failed())
        {
            return false;
        }
        MetaFileData meta = {};
        meta.AssetUUID    = id;
        meta.SourceHash   = hash.Value();
        if (ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test") != ZEngine::Helpers::MEMORY_OP_SUCCESS)
        {
            return false;
        }
        return MetaFileIO::Write(vfs, path, meta).Succeeded();
    };
    ASSERT_TRUE(write_source("/old.png", renamed_id));
    ASSERT_TRUE(write_source("/keep.png", kept_id));
    ASSERT_TRUE(write_source("/old-clean.png", clean_id));
    auto original_meta = MetaFileIO::Read(vfs, Path("/old.png"));
    auto kept_meta     = MetaFileIO::Read(vfs, Path("/keep.png"));
    auto clean_meta    = MetaFileIO::Read(vfs, Path("/old-clean.png"));
    ASSERT_TRUE(original_meta.Succeeded());
    ASSERT_TRUE(kept_meta.Succeeded());
    ASSERT_TRUE(clean_meta.Succeeded());
    ASSERT_TRUE(registry.Register(renamed_id, ZEngine::Managers::AssetType::TEXTURE, Path("/old.png"), original_meta.Value()).IsOk());
    ASSERT_TRUE(registry.Register(kept_id, ZEngine::Managers::AssetType::TEXTURE, Path("/keep.png"), kept_meta.Value()).IsOk());
    ASSERT_TRUE(registry.Register(clean_id, ZEngine::Managers::AssetType::TEXTURE, Path("/old-clean.png"), clean_meta.Value()).IsOk());
    ASSERT_TRUE(project.Rename(Path("/old.png"), Path("/renamed.png")).Succeeded());
    ASSERT_TRUE(project.Rename(Path("/old.png.meta"), Path("/renamed.png.meta")).Succeeded());
    ASSERT_TRUE(project.Rename(Path("/old-clean.png"), Path("/clean.png")).Succeeded());
    ASSERT_TRUE(project.Rename(Path("/old-clean.png.meta"), Path("/clean.png.meta")).Succeeded());
    const uint8_t changed[] = {3, 2, 1, 0};
    ASSERT_TRUE(project.WriteFile(Path("/renamed.png"), changed).Succeeded());
    ASSERT_TRUE(write_source("/clash.png", kept_id));
    ASSERT_TRUE(write_source("/twins1.png", duplicate_id));
    ASSERT_TRUE(write_source("/twins2.png", duplicate_id));
    ASSERT_TRUE(project.WriteFile(Path("/plain.png"), original).Succeeded());
    ASSERT_TRUE(project.WriteFile(Path("/corrupt.png"), original).Succeeded());
    const uint8_t invalid[] = {'{', '}'};
    ASSERT_TRUE(project.WriteFile(Path("/corrupt.png.meta"), invalid).Succeeded());

    std::array<AssetRecordSnapshot, 3>             records      = {};
    std::array<WatchRecoveryAudit::Observation, 3> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, records, observations, 1024));
    ASSERT_TRUE(audit.Step(3));
    VFSProjectInventoryRoot root = {};
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &root, {}).Succeeded());
    std::array<VFSRootEntry, 32>   entries = {};
    std::array<uint8_t, ZKilo(64)> scratch = {};
    WatchRecoveryTree              tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    std::array<uint32_t, 32>                tree_order = {}, candidate_order = {};
    std::array<uint32_t, 3>                 path_order = {}, uuid_order = {}, record_differences = {};
    std::array<WatchRecoveryDifference, 35> differences = {};
    std::array<WatchRecoveryCandidate, 32>  candidates  = {};
    WatchRecoveryPlanWorkspace              workspace   = {
        .TreeOrder = tree_order, .PathOrder = path_order, .UUIDOrder = uuid_order, .RecordDifferences = record_differences, .CandidateOrder = candidate_order, .Differences = differences, .Candidates = candidates, .Scratch = {scratch.data(), scratch.size()}
    };
    const auto result = ZEngine::Core::VFS::BuildWatchRecoveryPlan(root, tree, audit, records, observations, 1024, workspace);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_EQ(result.Value().CandidateCount, 7u);
    ASSERT_EQ(result.Value().DifferenceCount, 10u);
    const auto candidate = [&](const char* name) -> const WatchRecoveryCandidate* {
        const auto path = VFSRelativePath::Parse(name).Value();
        for (uint32_t i = 0; i < result.Value().CandidateCount; ++i)
        {
            if (tree.Entries()[candidates[i].TreeIndex].Path == path)
            {
                return &candidates[i];
            }
        }
        return nullptr;
    };
    const auto* renamed = candidate("renamed.png");
    ASSERT_NE(renamed, nullptr);
    EXPECT_EQ(renamed->UUID, renamed_id);
    EXPECT_NE(renamed->Flags & WatchRecoveryCandidate::RenameCandidate, 0u);
    EXPECT_NE(renamed->Flags & WatchRecoveryCandidate::SourceChanged, 0u);
    EXPECT_NE(renamed->Flags & WatchRecoveryCandidate::ReceiptMismatch, 0u);
    EXPECT_NE(renamed->Flags & WatchRecoveryCandidate::NeedsImport, 0u);
    const auto* clean = candidate("clean.png");
    ASSERT_NE(clean, nullptr);
    EXPECT_EQ(clean->UUID, clean_id);
    EXPECT_NE(clean->Flags & WatchRecoveryCandidate::RenameCandidate, 0u);
    EXPECT_EQ(clean->Flags & (WatchRecoveryCandidate::IdentityConflict | WatchRecoveryCandidate::SourceChanged | WatchRecoveryCandidate::MetadataChanged | WatchRecoveryCandidate::ReceiptMismatch), 0u);
    EXPECT_NE(clean->Flags & WatchRecoveryCandidate::NeedsImport, 0u);
    ASSERT_NE(candidate("clash.png"), nullptr);
    EXPECT_NE(candidate("clash.png")->Flags & WatchRecoveryCandidate::IdentityConflict, 0u);
    ASSERT_NE(candidate("twins1.png"), nullptr);
    ASSERT_NE(candidate("twins2.png"), nullptr);
    EXPECT_NE(candidate("twins1.png")->Flags & WatchRecoveryCandidate::IdentityConflict, 0u);
    EXPECT_NE(candidate("twins2.png")->Flags & WatchRecoveryCandidate::IdentityConflict, 0u);
    ASSERT_NE(candidate("plain.png"), nullptr);
    EXPECT_NE(candidate("plain.png")->Flags & WatchRecoveryCandidate::SidecarMissing, 0u);
    ASSERT_NE(candidate("corrupt.png"), nullptr);
    EXPECT_NE(candidate("corrupt.png")->Flags & WatchRecoveryCandidate::SidecarUnreadable, 0u);
    const auto limited = ZEngine::Core::VFS::BuildWatchRecoveryPlan(root, tree, audit, records, observations, 1, workspace);
    ASSERT_TRUE(limited.Succeeded());
    ASSERT_NE(candidate("renamed.png"), nullptr);
    EXPECT_NE(candidate("renamed.png")->Flags & WatchRecoveryCandidate::SourceUnreadable, 0u);
    EXPECT_EQ(candidate("renamed.png")->Error, VFSError::SizeLimitExceeded);
    std::array<AssetRegistry::Recovery::Change, 3>             changes     = {};
    std::array<ZEngine::Core::VFS::WatchRecoveryNewSource, 32> new_sources = {};
    EXPECT_EQ(ZEngine::Core::VFS::BuildWatchRecoveryWork(root, tree, audit, records, observations, 1024, workspace, changes, new_sources).Error(), VFSError::Corrupted);
    EXPECT_EQ(registry.RecordCount(), 3u);
    root.Reset();
    EXPECT_EQ(ZEngine::Core::VFS::BuildWatchRecoveryPlan(root, tree, audit, records, observations, 1024, workspace).Error(), VFSError::InvalidPath);
    tree.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, RecoveryPlanAcceptsAnEmptyRegistryAndAnEmptyProject)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend project = {};
    ASSERT_TRUE(project.InitializeOwned(ZMega(1), 32).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&project, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const uint8_t data[] = {1};
    ASSERT_TRUE(project.WriteFile(Path("/new.png"), data).Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = Id("70000000-0000-4000-8000-000000000001");
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(MetaFileIO::Write(vfs, Path("/new.png"), meta).Succeeded());
    WatchRecoveryAudit audit = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, {}, {}, 1024));
    VFSProjectInventoryRoot root = {};
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &root, {}).Succeeded());
    std::array<VFSRootEntry, 4>    entries = {};
    std::array<uint8_t, ZKilo(64)> scratch = {};
    WatchRecoveryTree              tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    std::array<uint32_t, 4>                tree_order = {}, candidate_order = {};
    std::array<WatchRecoveryDifference, 4> differences = {};
    std::array<WatchRecoveryCandidate, 4>  candidates  = {};
    WatchRecoveryPlanWorkspace             workspace   = {
        .TreeOrder = tree_order, .CandidateOrder = candidate_order, .Differences = differences, .Candidates = candidates, .Scratch = {scratch.data(), scratch.size()}
    };
    const auto result = ZEngine::Core::VFS::BuildWatchRecoveryPlan(root, tree, audit, {}, {}, 1024, workspace);
    ASSERT_TRUE(result.Succeeded());
    ASSERT_EQ(result.Value().CandidateCount, 1u);
    ASSERT_EQ(result.Value().DifferenceCount, 1u);
    EXPECT_EQ(candidates[0].UUID, meta.AssetUUID);
    EXPECT_NE(candidates[0].Flags & WatchRecoveryCandidate::NewSource, 0u);
    tree.Reset();
    ASSERT_TRUE(project.Remove(Path("/new.png")).Succeeded());
    ASSERT_TRUE(project.Remove(Path("/new.png.meta")).Succeeded());
    ASSERT_TRUE(tree.Begin(root, {}, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(1).Succeeded());
    workspace.TreeOrder      = {};
    workspace.CandidateOrder = {};
    workspace.Differences    = {};
    workspace.Candidates     = {};
    const auto empty         = ZEngine::Core::VFS::BuildWatchRecoveryPlan(root, tree, audit, {}, {}, 1024, workspace);
    ASSERT_TRUE(empty.Succeeded());
    EXPECT_EQ(empty.Value().CandidateCount, 0u);
    EXPECT_EQ(empty.Value().DifferenceCount, 0u);
    tree.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryTreeTest, RecoveryWorkAppliesRenamesRemovalsAndFindsNewSources)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend project = {};
    ASSERT_TRUE(project.InitializeOwned(ZMega(1), 64).Succeeded());
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&project, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const auto    renamed_id = Id("70000000-0000-4000-8000-000000000001");
    const auto    removed_id = Id("70000000-0000-4000-8000-000000000002");
    const auto    kept_id    = Id("70000000-0000-4000-8000-000000000003");
    const uint8_t bytes[]    = {1, 2, 3};
    const auto    add        = [&](const char* name, const uuids::uuid& id) {
        const auto path = Path(name);
        if (project.WriteFile(path, bytes).Failed())
        {
            return false;
        }
        const auto hash = MetaFileIO::ComputeHash(vfs, path);
        if (hash.Failed())
        {
            return false;
        }
        MetaFileData meta = {};
        meta.AssetUUID    = id;
        meta.SourceHash   = hash.Value();
        if (ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test") != ZEngine::Helpers::MEMORY_OP_SUCCESS)
        {
            return false;
        }
        return MetaFileIO::Write(vfs, path, meta).Succeeded() && registry.Register(id, ZEngine::Managers::AssetType::TEXTURE, path, meta).IsOk();
    };
    ASSERT_TRUE(add("/old.png", renamed_id));
    ASSERT_TRUE(add("/removed.png", removed_id));
    ASSERT_TRUE(add("/kept.png", kept_id));
    ASSERT_TRUE(project.Rename(Path("/old.png"), Path("/renamed.png")).Succeeded());
    ASSERT_TRUE(project.Rename(Path("/old.png.meta"), Path("/renamed.png.meta")).Succeeded());
    ASSERT_TRUE(project.Remove(Path("/removed.png")).Succeeded());
    ASSERT_TRUE(project.Remove(Path("/removed.png.meta")).Succeeded());
    ASSERT_TRUE(project.WriteFile(Path("/new.png"), bytes).Succeeded());

    std::array<AssetRecordSnapshot, 3>             records = {}, current = {};
    std::array<WatchRecoveryAudit::Observation, 3> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, records, observations, 1024));
    ASSERT_TRUE(audit.Step(3));
    VFSProjectInventoryRoot root = {};
    ASSERT_TRUE(vfs.AcquireProjectInventoryRoot(&project, &root, {}).Succeeded());
    std::array<VFSRootEntry, 16>                 entries = {};
    std::array<uint8_t, MetaFileIO::MaxFileSize> scratch = {};
    WatchRecoveryTree                            tree    = {};
    ASSERT_TRUE(tree.Begin(root, entries, {scratch.data(), scratch.size()}).Succeeded());
    ASSERT_TRUE(tree.Step(16).Succeeded());
    std::array<uint32_t, 16>                tree_order = {}, candidate_order = {};
    std::array<uint32_t, 3>                 path_order = {}, uuid_order = {}, record_differences = {};
    std::array<WatchRecoveryDifference, 19> differences = {};
    std::array<WatchRecoveryCandidate, 16>  candidates  = {};
    WatchRecoveryPlanWorkspace              plan        = {
        .TreeOrder = tree_order, .PathOrder = path_order, .UUIDOrder = uuid_order, .RecordDifferences = record_differences, .CandidateOrder = candidate_order, .Differences = differences, .Candidates = candidates, .Scratch = {scratch.data(), scratch.size()}
    };
    using Recovery                                                         = AssetRegistry::Recovery;
    std::array<Recovery::Change, 3>                            changes     = {};
    std::array<ZEngine::Core::VFS::WatchRecoveryNewSource, 16> new_sources = {};
    const auto                                                 work        = ZEngine::Core::VFS::BuildWatchRecoveryWork(root, tree, audit, records, observations, 1024, plan, changes, new_sources);
    ASSERT_TRUE(work.Succeeded());
    ASSERT_EQ(work.Value().ChangeCount, 3u);
    ASSERT_EQ(work.Value().NewSourceCount, 1u);
    EXPECT_EQ(new_sources[0].Path, Path("/new.png"));
    EXPECT_TRUE(new_sources[0].UUID.is_nil());

    registry.MarkWatchRecoveryRequired();
    Recovery recovery = {};
    ASSERT_TRUE(registry.TryBeginRecovery(registry.WatchRecoveryGeneration(), &recovery));
    std::array<uint32_t, 3>    order   = {};
    std::array<uint8_t, 3>     flags   = {};
    std::array<uuids::uuid, 3> cascade = {};
    std::array<uuids::uuid, 6> visited = {};
    Recovery::BatchWorkspace   batch   = {.Current = current, .UUIDOrder = order, .Flags = flags, .Cascade = cascade, .Visited = visited};
    ASSERT_TRUE(recovery.TryApplyBatch(records, {changes.data(), work.Value().ChangeCount}, batch));
    AssetRecordSnapshot actual = {};
    ASSERT_TRUE(registry.TryReadRecord(renamed_id, &actual));
    EXPECT_EQ(actual.Record.Path, Path("/renamed.png"));
    EXPECT_EQ(actual.Record.State, AssetState::Stale);
    EXPECT_FALSE(registry.TryReadRecord(removed_id, &actual));
    ASSERT_TRUE(registry.TryReadRecord(kept_id, &actual));
    EXPECT_EQ(actual.Record.State, AssetState::Stale);
    EXPECT_TRUE(registry.WatchRecoveryRequired());
    recovery.Reset();
    tree.Reset();
    audit.Reset();
    root.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryAuditTest, DetectsRegistryReplacementDuringARead)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    UnstableVFS vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const auto    id       = Id("20000000-0000-4000-8000-000000000001");
    const auto    path     = Path("/texture.png");
    const uint8_t source[] = {1, 2, 3};
    ASSERT_TRUE(backend.WriteFile(path, {source, sizeof(source)}).Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    const auto hash   = MetaFileIO::ComputeHash(vfs, path);
    ASSERT_TRUE(hash.Succeeded());
    meta.SourceHash = hash.Value();
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(MetaFileIO::Write(vfs, path, meta).Succeeded());
    ASSERT_TRUE(registry.Register(id, ZEngine::Managers::AssetType::TEXTURE, path, meta).IsOk());
    std::array<AssetRecordSnapshot, 1>             snapshots    = {};
    std::array<WatchRecoveryAudit::Observation, 1> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, snapshots, observations, 16));
    vfs.RegistryToMutate = &registry;
    vfs.MutatedId        = id;
    vfs.MutateOnOpen     = path;
    ASSERT_TRUE(audit.Step(1));
    EXPECT_TRUE(vfs.Mutated);
    EXPECT_NE(observations[0].Flags & WatchRecoveryAudit::RegistryChanged, 0u);
    EXPECT_EQ(audit.GetState(), WatchRecoveryAudit::State::Complete);
    audit.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryAuditTest, ReportsSameSizedSourceReplacementAsUnstable)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    UnstableVFS vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const auto    id       = Id("30000000-0000-4000-8000-000000000001");
    const auto    path     = Path("/texture.png");
    const uint8_t source[] = {1, 2, 3};
    ASSERT_TRUE(backend.WriteFile(path, {source, sizeof(source)}).Succeeded());
    const auto hash = MetaFileIO::ComputeHash(vfs, path);
    ASSERT_TRUE(hash.Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    meta.SourceHash   = hash.Value();
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    ASSERT_TRUE(MetaFileIO::Write(vfs, path, meta).Succeeded());
    ASSERT_TRUE(registry.Register(id, ZEngine::Managers::AssetType::TEXTURE, path, meta).IsOk());
    std::array<AssetRecordSnapshot, 1>             snapshots    = {};
    std::array<WatchRecoveryAudit::Observation, 1> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, snapshots, observations, 16));
    vfs.ReplaceBackend = &backend;
    vfs.ReplacePath    = path;
    ASSERT_TRUE(audit.Step(1));
    EXPECT_EQ(vfs.SourceOpens, 2u);
    EXPECT_NE(observations[0].Flags & WatchRecoveryAudit::SourceUnstable, 0u);
    audit.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryAuditTest, MissingSidecarIsReportedWithoutRepair)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const auto    id      = Id("40000000-0000-4000-8000-000000000001");
    const auto    path    = Path("/texture.png");
    const uint8_t bytes[] = {7, 8};
    ASSERT_TRUE(backend.WriteFile(path, {bytes, sizeof(bytes)}).Succeeded());
    const auto hash = MetaFileIO::ComputeHash(vfs, path);
    ASSERT_TRUE(hash.Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = id;
    meta.SourceHash   = hash.Value();
    ASSERT_TRUE(registry.Register(id, ZEngine::Managers::AssetType::TEXTURE, path, meta).IsOk());
    std::array<AssetRecordSnapshot, 1>             snapshots    = {};
    std::array<WatchRecoveryAudit::Observation, 1> observations = {};
    WatchRecoveryAudit                             audit        = {};
    ASSERT_TRUE(audit.Capture(registry, vfs, snapshots, observations, 16));
    ASSERT_TRUE(audit.Step(1));
    EXPECT_NE(observations[0].Flags & WatchRecoveryAudit::MetadataMissing, 0u);
    EXPECT_EQ(observations[0].MetadataError, VFSError::NotFound);
    const auto sidecar = MetaFileIO::MetaPathFor(path);
    ASSERT_TRUE(sidecar.Succeeded());
    EXPECT_FALSE(backend.Exists(sidecar.Value()));
    EXPECT_EQ(registry.RecordCount(), 1u);
    audit.Reset();
    vfs.Shutdown();
}

TEST(WatchRecoveryAuditTest, ObservesRegisteredChangesWithoutMutationOrClearingRecovery)
{
    MemoryManager memory = {};
    memory.Initialize(ZMega(64), {});
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    UnstableVFS vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    AssetRegistry registry = {};
    registry.Initialize(&memory.MainArena);
    const std::array ids        = {Id("10000000-0000-4000-8000-000000000001"), Id("10000000-0000-4000-8000-000000000002"), Id("10000000-0000-4000-8000-000000000003"), Id("10000000-0000-4000-8000-000000000004"), Id("10000000-0000-4000-8000-000000000005"), Id("10000000-0000-4000-8000-000000000006"), Id("10000000-0000-4000-8000-000000000007"), Id("10000000-0000-4000-8000-000000000008")};
    const std::array paths      = {Path("/same.png"), Path("/changed.png"), Path("/deleted.png"), Path("/metadata.png"), Path("/large.png"), Path("/unstable.png"), Path("/registry.png")};
    const uint8_t    original[] = {1, 2, 3, 4};
    for (size_t index = 0; index < paths.size(); ++index)
    {
        ASSERT_TRUE(backend.WriteFile(paths[index], {original, sizeof(original)}).Succeeded());
        const auto hash = MetaFileIO::ComputeHash(vfs, paths[index]);
        ASSERT_TRUE(hash.Succeeded());
        MetaFileData meta = {};
        meta.AssetUUID    = ids[index];
        meta.SourceHash   = hash.Value();
        ASSERT_EQ(ZEngine::Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "test"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
        ASSERT_TRUE(MetaFileIO::Write(vfs, paths[index], meta).Succeeded());
        ASSERT_TRUE(registry.Register(ids[index], ZEngine::Managers::AssetType::TEXTURE, paths[index], meta).IsOk());
    }
    MetaFileData hierarchy = {};
    hierarchy.AssetUUID    = ids[7];
    ASSERT_TRUE(registry.Register(ids[7], ZEngine::Managers::AssetType::MESH_HIERARCHY, {}, hierarchy).IsOk());
    const uint8_t changed[] = {4, 3, 2, 1};
    ASSERT_TRUE(backend.WriteFile(paths[1], {changed, sizeof(changed)}).Succeeded());
    ASSERT_TRUE(backend.Remove(paths[2]).Succeeded());
    auto altered = MetaFileIO::Read(vfs, paths[3]);
    ASSERT_TRUE(altered.Succeeded());
    altered.Value().AssetUUID = ids[0];
    ASSERT_TRUE(MetaFileIO::Write(vfs, paths[3], altered.Value()).Succeeded());
    const uint8_t large[16] = {};
    ASSERT_TRUE(backend.WriteFile(paths[4], {large, sizeof(large)}).Succeeded());
    vfs.Unstable = paths[5];
    registry.MarkWatchRecoveryRequired();

    std::array<AssetRecordSnapshot, 8>             snapshots    = {};
    std::array<WatchRecoveryAudit::Observation, 8> observations = {};
    snapshots[0].Record.UUID                                    = ids[7];
    uint32_t count                                              = 42;
    EXPECT_FALSE(registry.TryCopySnapshots({snapshots.data(), 1}, &count));
    EXPECT_EQ(count, 42u);
    EXPECT_EQ(snapshots[0].Record.UUID, ids[7]);
    WatchRecoveryAudit audit = {};
    EXPECT_FALSE(audit.Capture(registry, vfs, snapshots, {observations.data(), 1}, 8));
    EXPECT_EQ(snapshots[0].Record.UUID, ids[7]);
    ASSERT_TRUE(audit.Capture(registry, vfs, snapshots, observations, 8));
    ASSERT_EQ(audit.Count(), 8u);
    ASSERT_TRUE(registry.SetState(ids[6], AssetState::Loaded));
    while (audit.GetState() == WatchRecoveryAudit::State::Running)
    {
        const auto before = audit.Processed();
        ASSERT_TRUE(audit.Step(1));
        EXPECT_EQ(audit.Processed(), before + 1);
    }
    const auto find = [&](const uuids::uuid& id) -> const WatchRecoveryAudit::Observation* {
        for (size_t index = 0; index < audit.Count(); ++index)
        {
            if (snapshots[index].Record.UUID == id)
            {
                return &observations[index];
            }
        }
        return nullptr;
    };
    for (const auto& id : ids)
    {
        ASSERT_NE(find(id), nullptr);
    }
    EXPECT_EQ(find(ids[0])->Flags, WatchRecoveryAudit::None);
    EXPECT_NE(find(ids[1])->Flags & WatchRecoveryAudit::SourceChanged, 0u);
    EXPECT_NE(find(ids[2])->Flags & WatchRecoveryAudit::SourceMissing, 0u);
    EXPECT_NE(find(ids[3])->Flags & WatchRecoveryAudit::MetadataChanged, 0u);
    EXPECT_NE(find(ids[3])->Flags & WatchRecoveryAudit::MetadataIdentityChanged, 0u);
    EXPECT_NE(find(ids[4])->Flags & WatchRecoveryAudit::SourceUnreadable, 0u);
    EXPECT_EQ(find(ids[4])->SourceError, VFSError::SizeLimitExceeded);
    EXPECT_NE(find(ids[5])->Flags & WatchRecoveryAudit::SourceUnstable, 0u);
    EXPECT_NE(find(ids[6])->Flags & WatchRecoveryAudit::RegistryChanged, 0u);
    EXPECT_NE(find(ids[7])->Flags & WatchRecoveryAudit::NoSourcePath, 0u);
    EXPECT_TRUE(registry.WatchRecoveryRequired());
    EXPECT_EQ(registry.RecordCount(), ids.size());
    audit.Reset();
    vfs.Shutdown();
}
